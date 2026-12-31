/**
 * Copyright (c) 2013 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file vmm_smp.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 对称多处理器（SMP）管理实现
 */

#include <libs/fifo.h>
#include <vmm_completion.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_limits.h>
#include <vmm_manager.h>
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

/* 引导 CPU 的 SMP 处理器 ID */
static uint32_t smp_bootcpu_id = UINT_MAX;

/**
 * @brief          根据硬件 ID 查找对应的 CPU ID
 *
 * @param[in]      hwid 硬件 ID
 * @param[out]     cpu  查找结果 CPU ID 的存储位置
 *
 * @return         VMM_OK 表示映射成功；VMM_ERR_INVALID 表示 cpu
 *                 为空；VMM_ERR_NOENT 表示未找到匹配的 CPU
 */
int vmm_smp_map_cpuid(uint64_t hwid, uint32_t *cpu)
{
    uint32_t c;
    int      rc;
    uint64_t thwid;

    if (!cpu) {
        return VMM_ERR_INVALID;
    }

    for_each_possible_cpu(c)
    {
        rc = vmm_smp_map_hwid(c, &thwid);

        if (rc) {
            return rc;
        }

        if (thwid == hwid) {
            *cpu = c;
            return VMM_OK;
        }
    }

    return VMM_ERR_NOENT;
}

/**
 * @brief          获取引导 CPU 的 ID
 *
 * @return         引导 CPU 的 ID；未设置时返回 UINT_MAX
 */
uint32_t vmm_smp_bootcpu_id(void)
{
    return smp_bootcpu_id;
}

/**
 * @brief          将当前 CPU 注册为引导 CPU
 *
 * @note           仅在尚未设置过引导 CPU 且当前 CPU 编号合法时
 *                 生效，重复调用不会改变已有值
 */
void vmm_smp_set_bootcpu(void)
{
    uint32_t cpu = vmm_smp_processor_id();

    if ((smp_bootcpu_id == UINT_MAX) && (cpu < CONFIG_CPU_COUNT)) {
        smp_bootcpu_id = cpu;
    }
}

/**
 * @brief          检查当前 CPU 是否为引导 CPU
 *
 * @return         TRUE 表示当前 CPU 是引导 CPU；否则返回 FALSE
 */
bool vmm_smp_is_bootcpu(void)
{
    if (smp_bootcpu_id == UINT_MAX) {
        return FALSE;
    }

    return (smp_bootcpu_id == vmm_smp_processor_id()) ? TRUE : FALSE;
}

/* 理论上同时向一个主机 CPU 发起同步 IPI 的主机 CPU
 * 数量不会超过硬件 CPU 上限，但这里把每个主机 CPU
 * 的同步 IPI 容量下限取为最大可能 VCPU 数。
 */
#define SMP_IPI_MAX_SYNC_PER_CPU  (CONFIG_MAX_VCPU_COUNT)

/* 多次试验表明每个主机 CPU 至少 64 个异步 IPI 槽位
 * 已经足够；若日后需要提高该上限，应改为配置选项。
 */
#define SMP_IPI_MAX_ASYNC_PER_CPU (64)

#define SMP_IPI_WAIT_TRY_COUNT    100
#define SMP_IPI_WAIT_UDELAY       1000

#define IPI_VCPU_STACK_SZ         CONFIG_THREAD_STACK_SIZE
#define IPI_VCPU_PRIORITY         VMM_VCPU_MAX_PRIORITY
#define IPI_VCPU_TIMESLICE        VMM_VCPU_DEF_TIME_SLICE
#define IPI_VCPU_DEADLINE         VMM_VCPU_DEF_DEADLINE
#define IPI_VCPU_PERIODICITY      VMM_VCPU_DEF_PERIODICITY

/**
 * @brief IPI 调用描述结构，保存跨 CPU 函数调用的方向与参数
 */
struct smp_ipi_call {
    uint32_t src_cpu;                     /**< 发起调用的源 CPU 编号 */
    uint32_t dst_cpu;                     /**< 目标 CPU 编号 */
    void (*func)(void *, void *, void *); /**< 待调用的函数指针 */
    void *arg0;                           /**< 函数第一个参数 */
    void *arg1;                           /**< 函数第二个参数 */
    void *arg2;                           /**< 函数第三个参数 */
};

/**
 * @brief 每个主机 CPU 的 IPI 控制结构
 */
struct smp_ipi_ctrl {
    struct fifo     *sync_fifo;   /**< 同步 IPI 调用 FIFO */
    struct fifo     *async_fifo;  /**< 异步 IPI 调用 FIFO */
    vmm_completion_t async_avail; /**< 异步 IPI 可用事件 */
    vmm_vcpu_t      *async_vcpu;  /**< 处理异步 IPI 的孤儿 VCPU */
};

static DEFINE_PER_CPU(struct smp_ipi_ctrl, ictl);

/**
 * @brief          提交一个同步 IPI 调用到目标 CPU 的 FIFO
 *
 * @param[in]      ictlp 目标 CPU 的 IPI 控制结构体指针
 * @param[in]      ipic  待提交的 IPI 调用描述
 *
 * @note           FIFO 满时先触发 IPI 并等待重试，最多
 *                 SMP_IPI_WAIT_TRY_COUNT 次（每次间隔
 *                 SMP_IPI_WAIT_UDELAY 微秒）；仍未成功则触发
 *                 内核异常
 */
static void smp_ipi_sync_submit(struct smp_ipi_ctrl *ictlp, struct smp_ipi_call *ipic)
{

    int try;

    if (!ipic || !ipic->func) {
        return;
    }

    try = SMP_IPI_WAIT_TRY_COUNT;

    while (!fifo_enqueue(ictlp->sync_fifo, ipic, FALSE) && try) {
        arch_smp_ipi_trigger(vmm_cpumask_of(ipic->dst_cpu));
        vmm_udelay(SMP_IPI_WAIT_UDELAY);

        try--;
    }

    if (!try) {
        vmm_panic("CPU%d: IPI sync fifo full\n", ipic->dst_cpu);
    }

    arch_smp_ipi_trigger(vmm_cpumask_of(ipic->dst_cpu));
}

/**
 * @brief          提交一个异步 IPI 调用到目标 CPU 的 FIFO
 *
 * @param[in]      ictlp 目标 CPU 的 IPI 控制结构体指针
 * @param[in]      ipic  待提交的 IPI 调用描述
 *
 * @note           FIFO 满时先触发 IPI 并等待重试，最多
 *                 SMP_IPI_WAIT_TRY_COUNT 次（每次间隔
 *                 SMP_IPI_WAIT_UDELAY 微秒）；仍未成功则触发
 *                 内核异常
 */
static void smp_ipi_async_submit(struct smp_ipi_ctrl *ictlp, struct smp_ipi_call *ipic)
{

    int try;

    if (!ipic || !ipic->func) {
        return;
    }

    try = SMP_IPI_WAIT_TRY_COUNT;

    while (!fifo_enqueue(ictlp->async_fifo, ipic, FALSE) && try) {
        arch_smp_ipi_trigger(vmm_cpumask_of(ipic->dst_cpu));
        vmm_udelay(SMP_IPI_WAIT_UDELAY);

        try--;
    }

    if (!try) {
        vmm_panic("CPU%d: IPI async fifo full\n", ipic->dst_cpu);
    }

    arch_smp_ipi_trigger(vmm_cpumask_of(ipic->dst_cpu));
}

/**
 * @brief          异步 IPI 处理主循环（运行在孤儿 VCPU 上下文）
 *
 * @note           作为每个主机 CPU 的异步 IPI 底部半部线程，
 *                 等待 async_avail 事件后逐条执行异步 IPI 回调，
 *                 循环永不退出
 */
static void smp_ipi_main(void)
{
    struct smp_ipi_call  ipic;
    struct smp_ipi_ctrl *ictlp = &this_cpu(ictl);

    for (;;) {
        /* 等待有新的 IPI 待处理 */
        vmm_completion_wait(&ictlp->async_avail);

        /* 处理异步 IPI */
        while (fifo_dequeue(ictlp->async_fifo, &ipic)) {
            if (ipic.func) {
                ipic.func(ipic.arg0, ipic.arg1, ipic.arg2);
            }
        }
    }
}

/**
 * @brief          执行当前 CPU 上待处理的 IPI 调用
 *
 * @note           在中断上下文中调用：先同步执行全部同步 IPI
 *                 回调，再唤醒异步 IPI 孤儿 VCPU
 */
void vmm_smp_ipi_exec(void)
{
    struct smp_ipi_call  ipic;
    struct smp_ipi_ctrl *ictlp = &this_cpu(ictl);

    /* 处理同步 IPI */
    while (fifo_dequeue(ictlp->sync_fifo, &ipic)) {
        if (ipic.func) {
            ipic.func(ipic.arg0, ipic.arg1, ipic.arg2);
        }
    }

    /* 通知异步 IPI 可用事件 */
    if (!fifo_isempty(ictlp->async_fifo)) {
        vmm_completion_complete(&ictlp->async_avail);
    }
}

/**
 * @brief          向目标 CPU 集合异步发起函数调用
 *
 * @param[in]      dest 目标 CPU 掩码
 * @param[in]      func 待调用的函数指针
 * @param[in]      arg0 函数第一个参数
 * @param[in]      arg1 函数第二个参数
 * @param[in]      arg2 函数第三个参数
 *
 * @note           若掩码包含当前 CPU 则就地同步调用；已离线的
 *                 CPU 会被跳过，函数在目标的异步孤儿 VCPU 上下文
 *                 中执行
 */
void vmm_smp_ipi_async_call(const vmm_cpumask_t *dest, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2)
{
    uint32_t            c, cpu = vmm_smp_processor_id();
    struct smp_ipi_call ipic;

    if (!dest || !func) {
        return;
    }

    for_each_cpu(c, dest)
    {
        if (c == cpu) {
            func(arg0, arg1, arg2);
        } else {
            if (!vmm_cpu_online(c)) {
                continue;
            }

            ipic.src_cpu = cpu;
            ipic.dst_cpu = c;
            ipic.func    = func;
            ipic.arg0    = arg0;
            ipic.arg1    = arg1;
            ipic.arg2    = arg2;
            smp_ipi_async_submit(&per_cpu(ictl, c), &ipic);
        }
    }
}

/**
 * @brief          向目标 CPU 集合同步发起函数调用并等待完成
 *
 * @param[in]      dest         目标 CPU 掩码
 * @param[in]      timeout_msecs 等待超时时间（毫秒）
 * @param[in]      func         待调用的函数指针
 * @param[in]      arg0         函数第一个参数
 * @param[in]      arg1         函数第二个参数
 * @param[in]      arg2         函数第三个参数
 *
 * @return         VMM_OK 表示全部目标 CPU 执行完成；
 *                 VMM_ERR_TIMEDOUT 表示等待超过 timeout_msecs；
 *                 VMM_ERR_FAIL 表示参数非法
 *
 * @note           掩码包含当前 CPU 时就地同步调用；timeout_msecs
 *                 为 0 时提交后立即返回 VMM_OK 不等待；回调在
 *                 各目标 CPU 的中断上下文中执行
 */
int vmm_smp_ipi_sync_call(const vmm_cpumask_t *dest, uint32_t timeout_msecs, void (*func)(void *, void *, void *), void *arg0, void *arg1, void *arg2)
{
    int                  rc = VMM_OK;
    uint64_t             timeout_tstamp;
    uint32_t             c, trig_count, cpu = vmm_smp_processor_id();
    vmm_cpumask_t        trig_mask = VMM_CPU_MASK_NONE;
    struct smp_ipi_call  ipic;
    struct smp_ipi_ctrl *ictlp;

    if (!dest || !func) {
        return VMM_ERR_FAIL;
    }

    trig_count = 0;
    for_each_cpu(c, dest)
    {
        if (c == cpu) {
            func(arg0, arg1, arg2);
        } else {
            if (!vmm_cpu_online(c)) {
                continue;
            }

            ipic.src_cpu = cpu;
            ipic.dst_cpu = c;
            ipic.func    = func;
            ipic.arg0    = arg0;
            ipic.arg1    = arg1;
            ipic.arg2    = arg2;
            smp_ipi_sync_submit(&per_cpu(ictl, c), &ipic);
            vmm_cpumask_set_cpu(c, &trig_mask);
            trig_count++;
        }
    }

    if (trig_count && timeout_msecs) {
        rc             = VMM_ERR_TIMEDOUT;
        timeout_tstamp = vmm_timer_timestamp();
        timeout_tstamp += (uint64_t)timeout_msecs * 1000000ULL;

        while (vmm_timer_timestamp() < timeout_tstamp) {
            for_each_cpu(c, &trig_mask)
            {
                ictlp = &per_cpu(ictl, c);

                if (!fifo_avail(ictlp->sync_fifo)) {
                    vmm_cpumask_clear_cpu(c, &trig_mask);
                    trig_count--;
                }
            }

            if (!trig_count) {
                rc = VMM_OK;
                break;
            }

            vmm_udelay(SMP_IPI_WAIT_UDELAY);
        }
    }

    return rc;
}

/**
 * @brief          CPU 热插拔启动回调：初始化目标 CPU 的同步 IPI 资源
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知器指针
 * @param[in]      cpu         正在启动的 CPU 编号
 *
 * @return         VMM_OK 表示成功；VMM_ERR_NOMEM 表示 FIFO 分配
 *                 失败；否则返回架构 IPI 初始化错误码
 */
static int smp_sync_ipi_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int                  rc    = VMM_ERR_FAIL;
    struct smp_ipi_ctrl *ictlp = &per_cpu(ictl, cpu);

    /* 初始化同步 IPI FIFO */
    ictlp->sync_fifo           = fifo_alloc(sizeof(struct smp_ipi_call), SMP_IPI_MAX_SYNC_PER_CPU);

    if (!ictlp->sync_fifo) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    /* 初始化异步 IPI FIFO */
    ictlp->async_fifo = fifo_alloc(sizeof(struct smp_ipi_call), SMP_IPI_MAX_ASYNC_PER_CPU);

    if (!ictlp->async_fifo) {
        rc = VMM_ERR_NOMEM;
        goto fail_free_sync;
    }

    /* 初始化 IPI 可用事件 */
    INIT_COMPLETION(&ictlp->async_avail);

    /* 清空异步 VCPU 指针 */
    ictlp->async_vcpu = NULL;

    /* 架构相关的 IPI 初始化 */
    if ((rc = arch_smp_ipi_init())) {
        goto fail_free_async;
    }

    return VMM_OK;

fail_free_async:
    fifo_free(ictlp->async_fifo);
fail_free_sync:
    fifo_free(ictlp->sync_fifo);
fail:
    return rc;
}

static vmm_cpu_hotplug_notify_t smp_sync_ipi_cpu_hotplug = {
    .name    = "SMP_SYNC_IPI",
    .state   = VMM_CPU_HOTPLUG_STATE_SMP_SYNC_IPI,
    .startup = smp_sync_ipi_startup,
};

/**
 * @brief          初始化同步 IPI 子系统
 *
 * @return         VMM_OK 表示注册成功；否则返回 CPU 热插拔
 *                 通知器注册的错误码
 */
int __init vmm_smp_sync_ipi_init(void)
{
    /* 注册 CPU 热插拔通知器 */
    return vmm_cpu_hotplug_register(&smp_sync_ipi_cpu_hotplug, TRUE);
}

/**
 * @brief          CPU 热插拔启动回调：创建目标 CPU 的异步 IPI 孤儿 VCPU
 *
 * @param[in]      cpu_hotplug CPU 热插拔通知器指针
 * @param[in]      cpu         正在启动的 CPU 编号
 *
 * @return         VMM_OK 表示成功；否则返回 VCPU 创建或启动错误码
 */
static int smp_async_ipi_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int                  rc = VMM_ERR_FAIL;
    char                 vcpu_name[VMM_FIELD_NAME_SIZE];
    struct smp_ipi_ctrl *ictlp = &per_cpu(ictl, cpu);

    /* 创建（每个主机 CPU 一个）IPI 底部半部 VCPU */
    vmm_snprintf(vcpu_name, sizeof(vcpu_name), "ipi/%d", cpu);
    ictlp->async_vcpu = vmm_manager_vcpu_orphan_create(
        vcpu_name, (virtual_addr_t)&smp_ipi_main, IPI_VCPU_STACK_SZ, IPI_VCPU_PRIORITY, IPI_VCPU_TIMESLICE, IPI_VCPU_DEADLINE, IPI_VCPU_PERIODICITY,
        vmm_cpumask_of(cpu));

    if (!ictlp->async_vcpu) {
        rc = VMM_ERR_FAIL;
        goto fail;
    }

    /* 启动 IPI 孤儿 VCPU */
    if ((rc = vmm_manager_vcpu_kick(ictlp->async_vcpu))) {
        goto fail_free_vcpu;
    }

    return VMM_OK;

fail_free_vcpu:
    vmm_manager_vcpu_orphan_destroy(ictlp->async_vcpu);
fail:
    return rc;
}

static vmm_cpu_hotplug_notify_t smp_async_ipi_cpu_hotplug = {
    .name    = "SMP_ASYNC_IPI",
    .state   = VMM_CPU_HOTPLUG_STATE_SMP_ASYNC_IPI,
    .startup = smp_async_ipi_startup,
};

/**
 * @brief          初始化异步 IPI 子系统
 *
 * @return         VMM_OK 表示注册成功；否则返回 CPU 热插拔
 *                 通知器注册的错误码
 */
int __init vmm_smp_async_ipi_init(void)
{
    /* 注册 CPU 热插拔通知器 */
    return vmm_cpu_hotplug_register(&smp_async_ipi_cpu_hotplug, TRUE);
}
