/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_vcpu_irq.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU 中断（IRQ）处理实现
 */

#include <arch_vcpu.h>
#include <libs/stringlib.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#define DEASSERTED          0
#define ASSERTED            1
#define PENDING             2

#define WFI_YIELD_THRESHOLD 100

/**
 * @brief          尝试处理 VCPU 的一个待处理中断
 *
 * @param[in]      vcpu VCPU 结构体指针
 * @param[in]      regs VCPU 寄存器上下文指针
 *
 * @return         TRUE 表示消费了一次中断执行机会（可能实际
 *                 执行或回退）；FALSE 表示没有待处理的中断执行
 */
static bool vcpu_irq_process_one(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* 仅当有待执行的中断时才继续 */
    if (arch_atomic_dec_if_positive(&vcpu->irqs.execute_pending) >= 0) {
        int      irq_no = -1;
        uint32_t i;
        uint32_t tmp_prio;
        uint32_t irq_count = vcpu->irqs.irq_count;
        uint32_t irq_prio  = 0;

        /* 查找需要处理的中断号 */
        for (i = 0; i < irq_count; i++) {
            if (arch_atomic_read(&vcpu->irqs.irq[i].assert) == ASSERTED) {
                tmp_prio = arch_vcpu_irq_priority(vcpu, i);

                if (tmp_prio > irq_prio) {
                    irq_no   = i;
                    irq_prio = tmp_prio;
                }
            }
        }

        if (irq_no == -1) {
            return FALSE;
        }

        /* 找到中断号后执行该中断 */
        if (arch_atomic_cmpxchg(&vcpu->irqs.irq[irq_no].assert, ASSERTED, PENDING) == ASSERTED) {
            if (arch_vcpu_irq_execute(vcpu, regs, irq_no, vcpu->irqs.irq[irq_no].reason) == VMM_OK) {
                arch_atomic_write(&vcpu->irqs.irq[irq_no].assert, DEASSERTED);
                arch_atomic64_inc(&vcpu->irqs.execute_count);
            } else {
                /* arch_vcpu_irq_execute 失败可能是因为
                 * VCPU 正在处理其他中断，因此增加待执行
                 * 计数以便下次重试
                 */
                arch_atomic_inc(&vcpu->irqs.execute_pending);
                arch_atomic_write(&vcpu->irqs.irq[irq_no].assert, ASSERTED);
            }
        }

        return TRUE;
    }

    return FALSE;
}

/**
 * @brief          处理 VCPU 的待处理中断
 *
 * @param[in]      vcpu VCPU 结构体指针
 * @param[in]      regs VCPU 寄存器上下文指针
 *
 * @note           仅对处于可中断状态的普通 VCPU 有效；若架构支持
 *                 一次执行多个中断则循环处理直到无待处理中断
 */
void vmm_vcpu_irq_process(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* 非普通 VCPU 不做任何处理 */
    if (!vcpu || !vcpu->is_normal) {
        return;
    }

    /* VCPU 不在可中断状态时不做任何处理 */
    if (!(vmm_manager_vcpu_get_state(vcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
        return;
    }

    /* 处理 VCPU 中断 */
    if (arch_vcpu_irq_can_execute_multiple(vcpu, regs)) {
        while (vcpu_irq_process_one(vcpu, regs))
            ;
    } else {
        vcpu_irq_process_one(vcpu, regs);
    }
}

/**
 * @brief          VCPU WFI 等待的恢复回调
 *
 * @param[in]      vcpu VCPU 结构体指针
 * @param[in]      data 触发源数据；为 NULL 表示由唤醒事件触发，
 *                      非 NULL 表示由 WFI 超时事件触发
 *
 * @note           由 vmm_manager_vcpu_hcpu_func 在目标 CPU 上调用；
 *                 若 VCPU 正处于 WFI 状态则停止超时事件并将其
 *                 恢复为可运行状态
 */
static void vcpu_irq_wfi_resume(vmm_vcpu_t *vcpu, void *data)
{
    irq_flags_t flags;
    bool        try_vcpu_resume = FALSE;

    /* 加锁 VCPU WFI */
    vmm_spin_lock_irq_save_lite(&vcpu->irqs.wfi.lock, flags);

    /*
     * data == NULL 表示本次调用由唤醒事件触发，
     * 需要清零 yield_count
     */
    if (!data) {
        vcpu->irqs.wfi.yield_count = 0;
    }

    /* VCPU 处于 WFI 状态时更新状态 */
    if (vcpu->irqs.wfi.state) {
        try_vcpu_resume      = TRUE;

        /* 清除等待中断状态 */
        vcpu->irqs.wfi.state = FALSE;

        /* 停止等待中断的超时事件 */
        vmm_timer_event_stop(vcpu->irqs.wfi.private);
    }

    /* 解锁 VCPU WFI */
    vmm_spin_unlock_irq_restore_lite(&vcpu->irqs.wfi.lock, flags);

    /* 情形 1：try_vcpu_resume == TRUE
     *   直接通过 vmm_manager_vcpu_resume() 恢复 VCPU；
     *   若 VCPU 处于 READY 或 RUNNING 状态则可能失败。
     * 情形 2：try_vcpu_resume == FALSE
     *   不做任何处理。
     */
    if (try_vcpu_resume) {
        vmm_manager_vcpu_resume(vcpu);
    }
}

/**
 * @brief          VCPU WFI 超时事件处理函数
 *
 * @param[in]      ev 定时器事件指针
 *
 * @note           在 VCPU 所在 CPU 上调用恢复回调，data 非 NULL
 *                 表示由超时触发
 */
static void vcpu_irq_wfi_timeout(vmm_timer_event_t *ev)
{
    vmm_manager_vcpu_hcpu_func(ev->private, VMM_VCPU_STATE_INTERRUPTIBLE, vcpu_irq_wfi_resume, ev, FALSE);
}

/**
 * @brief          断言（触发）VCPU 的指定中断
 *
 * @param[in]      vcpu   VCPU 结构体指针
 * @param[in]      irq_no 中断号
 * @param[in]      reason 中断触发原因，供 VCPU 读取
 *
 * @note           仅对可中断状态的普通 VCPU 生效；断言状态从
 *                 DEASSERTED 原子转换为 ASSERTED 成功后增加
 *                 待执行计数并唤醒处于 WFI 中的 VCPU
 */
void vmm_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason)
{
    bool asserted = FALSE;

    /* 非普通 VCPU 不做任何处理 */
    if (!vcpu || !vcpu->is_normal) {
        return;
    }

    /* VCPU 不在可中断状态时不做任何处理 */
    if (!(vmm_manager_vcpu_get_state(vcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
        return;
    }

    /* 检查中断号 */
    if (irq_no > vcpu->irqs.irq_count) {
        return;
    }

    /* 断言该中断 */
    if (arch_atomic_cmpxchg(&vcpu->irqs.irq[irq_no].assert, DEASSERTED, ASSERTED) == DEASSERTED) {
        if (arch_vcpu_irq_assert(vcpu, irq_no, reason) == VMM_OK) {
            vcpu->irqs.irq[irq_no].reason = reason;
            arch_atomic_inc(&vcpu->irqs.execute_pending);
            arch_atomic64_inc(&vcpu->irqs.assert_count);
            asserted = TRUE;
        } else {
            arch_atomic_write(&vcpu->irqs.irq[irq_no].assert, DEASSERTED);
        }
    }

    /* 将 VCPU 从 WFI 中唤醒 */
    if (asserted) {
        vmm_manager_vcpu_hcpu_func(vcpu, VMM_VCPU_STATE_INTERRUPTIBLE, vcpu_irq_wfi_resume, NULL, FALSE);
    }
}

/**
 * @brief          清除 VCPU 的指定中断
 *
 * @param[in]      vcpu   VCPU 结构体指针
 * @param[in]      irq_no 中断号
 *
 * @note           必须在当前 VCPU 上下文中调用；携带当前记录的
 *                 原因调用架构清除接口，随后把断言状态与原因清零
 */
void vmm_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no)
{
    /* 非普通 VCPU 不做任何处理 */
    if (!vcpu || !vcpu->is_normal) {
        return;
    }

    /* 检查中断号 */
    if (irq_no > vcpu->irqs.irq_count) {
        return;
    }

    /* 确保给定 VCPU 为当前 VCPU */
    BUG_ON(vmm_scheduler_current_vcpu() != vcpu);

    /* 调用架构相关的清除接口 */
    if (arch_vcpu_irq_clear(vcpu, irq_no, vcpu->irqs.irq[irq_no].reason) == VMM_OK) {
        arch_atomic64_inc(&vcpu->irqs.clear_count);
    }

    /* 重置 VCPU 中断断言状态 */
    arch_atomic_write(&vcpu->irqs.irq[irq_no].assert, DEASSERTED);

    /* 确保中断 reason 被清零 */
    vcpu->irqs.irq[irq_no].reason = 0x0;
}

/**
 * @brief          去断言 VCPU 的指定中断
 *
 * @param[in]      vcpu   VCPU 结构体指针
 * @param[in]      irq_no 中断号
 *
 * @note           与 vmm_vcpu_irq_clear() 不同，调用后不会把中断
 *                 转入待执行状态，仅解除断言并清零原因
 */
void vmm_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no)
{
    /* 非普通 VCPU 不做任何处理 */
    if (!vcpu || !vcpu->is_normal) {
        return;
    }

    /* 检查中断号 */
    if (irq_no > vcpu->irqs.irq_count) {
        return;
    }

    /* 调用架构相关的去断言接口 */
    if (arch_vcpu_irq_deassert(vcpu, irq_no, vcpu->irqs.irq[irq_no].reason) == VMM_OK) {
        arch_atomic64_inc(&vcpu->irqs.deassert_count);
    }

    /* 重置 VCPU 中断断言状态 */
    arch_atomic_write(&vcpu->irqs.irq[irq_no].assert, DEASSERTED);

    /* 确保中断 reason 被清零 */
    vcpu->irqs.irq[irq_no].reason = 0x0;
}

/**
 * @brief          唤醒处于中断等待（WFI）状态的 VCPU
 *
 * @param[in]      vcpu VCPU 结构体指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法；
 *                 否则返回状态转换回调的错误码
 */
int vmm_vcpu_irq_wait_resume(vmm_vcpu_t *vcpu)
{
    /* 合法性检查 */
    if (!vcpu || !vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    /* 从 WFI 中唤醒 VCPU */
    return vmm_manager_vcpu_hcpu_func(vcpu, VMM_VCPU_STATE_INTERRUPTIBLE, vcpu_irq_wfi_resume, NULL, FALSE);
}

/**
 * @brief          VCPU 进入中断等待（WFI）状态并启动超时
 *
 * @param[in]      vcpu  VCPU 结构体指针（必须为当前 VCPU）
 * @param[in]      nsecs 等待超时时间（纳秒）；为 0 时使用默认值
 *                       CONFIG_WFI_TIMEOUT_MSECS
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 *
 * @note           有中断待处理时清零让步计数；让步次数未达
 *                 WFI_YIELD_THRESHOLD 时先让步调度；随后进入
 *                 WFI 等待状态，超时事件到期后自动恢复
 */
int vmm_vcpu_irq_wait_timeout(vmm_vcpu_t *vcpu, uint64_t nsecs)
{
    irq_flags_t flags;
    bool        have_irq;
    bool        try_vcpu_yield = FALSE;
    bool        try_vcpu_pause = FALSE;

    /* 合法性检查 */
    if (!vcpu || !vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    /* 确保给定 VCPU 为当前 VCPU */
    BUG_ON(vmm_scheduler_current_vcpu() != vcpu);

    /* 检查是否有待处理中断 */
    have_irq = arch_atomic_read(&vcpu->irqs.execute_pending) || arch_vcpu_irq_pending(vcpu);

    /* 加锁 VCPU WFI */
    vmm_spin_lock_irq_save_lite(&vcpu->irqs.wfi.lock, flags);

    /* 先尝试让步几次 */
    if (have_irq) {
        vcpu->irqs.wfi.yield_count = 0;
        goto done;
    } else if (vcpu->irqs.wfi.yield_count < WFI_YIELD_THRESHOLD) {
        vcpu->irqs.wfi.yield_count++;
        try_vcpu_yield = TRUE;
        goto done;
    } else {
    }

    if (!vcpu->irqs.wfi.state) {
        try_vcpu_pause       = TRUE;

        /* 设置等待中断状态 */
        vcpu->irqs.wfi.state = TRUE;

        /* 启动等待中断的超时事件 */
        if (!nsecs) {
            nsecs = CONFIG_WFI_TIMEOUT_MSECS * 1000000ULL;
        }

        vmm_timer_event_start(vcpu->irqs.wfi.private, nsecs);
    }

done:
    /* 解锁 VCPU WFI */
    vmm_spin_unlock_irq_restore_lite(&vcpu->irqs.wfi.lock, flags);

    /* 尝试让步 VCPU */
    if (try_vcpu_yield) {
        vmm_scheduler_yield();
    }

    /* 尝试暂停 VCPU */
    if (try_vcpu_pause) {
        /* 再次检查是否有待处理中断 */
        have_irq = arch_atomic_read(&vcpu->irqs.execute_pending) || arch_vcpu_irq_pending(vcpu);

        if (!have_irq) {
            /* 因 WFI 暂停 VCPU */
            vmm_manager_vcpu_pause(vcpu);
        } else {
            vmm_spin_lock_irq_save_lite(&vcpu->irqs.wfi.lock, flags);

            /* 清零 WFI 让步计数 */
            vcpu->irqs.wfi.yield_count = 0;

            /* 清除等待中断状态 */
            vcpu->irqs.wfi.state       = FALSE;

            /* 停止等待中断的超时事件 */
            vmm_timer_event_stop(vcpu->irqs.wfi.private);

            vmm_spin_unlock_irq_restore_lite(&vcpu->irqs.wfi.lock, flags);
        }
    }

    return VMM_OK;
}

/**
 * @brief          查询 VCPU 是否处于中断等待（WFI）状态
 *
 * @param[in]      vcpu VCPU 结构体指针
 *
 * @return         TRUE 表示 VCPU 正在等待中断；参数非法时返回
 *                 FALSE
 */
bool vmm_vcpu_irq_wait_state(vmm_vcpu_t *vcpu)
{
    bool        ret = FALSE;
    irq_flags_t flags;

    /* 合法性检查 */
    if (!vcpu || !vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    /* 加锁 VCPU WFI */
    vmm_spin_lock_irq_save_lite(&vcpu->irqs.wfi.lock, flags);

    /* 读取 VCPU WFI 状态 */
    ret = vcpu->irqs.wfi.state;

    /* 解锁 VCPU WFI */
    vmm_spin_unlock_irq_restore_lite(&vcpu->irqs.wfi.lock, flags);

    return ret;
}

/**
 * @brief          初始化 VCPU 的中断子系统
 *
 * @param[in]      vcpu VCPU 结构体指针
 *
 * @return         VMM_OK 表示成功（孤儿 VCPU 直接成功）；
 *                 VMM_ERR_FAIL 表示 vcpu 为空；VMM_ERR_NOMEM 表示
 *                 内存分配失败；否则返回超时事件停止的错误码
 *
 * @note           仅有普通 VCPU 需要初始化；首次初始化时分配中断
 *                 描述数组和 WFI 超时事件，重复初始化仅重置状态
 */
int vmm_vcpu_irq_init(vmm_vcpu_t *vcpu)
{
    int                rc;
    uint32_t           ite;
    uint32_t           irq_count;
    vmm_timer_event_t *ev;

    /* 合法性检查 */
    if (!vcpu) {
        return VMM_ERR_FAIL;
    }

    /* 孤儿 VCPU 直接返回 */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* 获取中断数量 */
    irq_count = arch_vcpu_irq_count(vcpu);

    /* 仅首次初始化 */
    if (!vcpu->reset_count) {
        /* 清空中断相关内存 */
        memset(&vcpu->irqs, 0, sizeof(struct vmm_vcpu_irqs));

        /* 为中断描述数组分配内存 */
        vcpu->irqs.irq = vmm_zalloc(sizeof(struct vmm_vcpu_irq) * irq_count);

        if (!vcpu->irqs.irq) {
            return VMM_ERR_NOMEM;
        }

        /* 创建 WFI 超时事件 */
        ev = vmm_zalloc(sizeof(vmm_timer_event_t));

        if (!ev) {
            vmm_free(vcpu->irqs.irq);
            vcpu->irqs.irq = NULL;
            return VMM_ERR_NOMEM;
        }

        vcpu->irqs.wfi.private = ev;

        /* 初始化 WFI 锁 */
        INIT_SPIN_LOCK(&vcpu->irqs.wfi.lock);

        /* 初始化 WFI 超时事件 */
        INIT_TIMER_EVENT(ev, vcpu_irq_wfi_timeout, vcpu);
    }

    /* 保存中断数量 */
    vcpu->irqs.irq_count = irq_count;

    /* 清零待执行计数 */
    arch_atomic_write(&vcpu->irqs.execute_pending, 0);

    /* 重置断言与去断言计数 */
    arch_atomic64_write(&vcpu->irqs.assert_count, 0);
    arch_atomic64_write(&vcpu->irqs.execute_count, 0);
    arch_atomic64_write(&vcpu->irqs.clear_count, 0);
    arch_atomic64_write(&vcpu->irqs.deassert_count, 0);

    /* 重置 VCPU 的中断处理数据结构 */
    for (ite = 0; ite < irq_count; ite++) {
        vcpu->irqs.irq[ite].reason = 0;
        arch_atomic_write(&vcpu->irqs.irq[ite].assert, DEASSERTED);
    }

    /* 设置等待中断上下文 */
    vcpu->irqs.wfi.yield_count = 0;
    vcpu->irqs.wfi.state       = FALSE;
    rc                         = vmm_timer_event_stop(vcpu->irqs.wfi.private);

    if (rc != VMM_OK) {
        vmm_free(vcpu->irqs.irq);
        vcpu->irqs.irq = NULL;
        vmm_free(vcpu->irqs.wfi.private);
        vcpu->irqs.wfi.private = NULL;
    }

    return rc;
}

/**
 * @brief          反初始化 VCPU 的中断子系统
 *
 * @param[in]      vcpu VCPU 结构体指针
 *
 * @return         VMM_OK 表示成功（孤儿 VCPU 直接成功）；
 *                 VMM_ERR_FAIL 表示 vcpu 为空
 *
 * @note           停止并释放 WFI 超时事件以及中断描述数组
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int vmm_vcpu_irq_deinit(vmm_vcpu_t *vcpu)
{
    /* 合法性检查 */
    if (!vcpu) {
        return VMM_ERR_FAIL;
    }

    /* 孤儿 VCPU 直接返回 */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* 停止 WFI 超时事件 */
    vmm_timer_event_stop(vcpu->irqs.wfi.private);

    /* 释放 WFI 超时事件 */
    vmm_free(vcpu->irqs.wfi.private);
    vcpu->irqs.wfi.private = NULL;

    /* 释放中断描述数组 */
    vmm_free(vcpu->irqs.irq);
    vcpu->irqs.irq = NULL;

    return VMM_OK;
}
