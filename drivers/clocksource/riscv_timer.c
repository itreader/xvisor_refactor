/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file riscv_timer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V timer clocksource and clockchips
 */

#include <libs/mathlib.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <cpu_hwcap.h>
#include <cpu_sbi.h>
#include <riscv_csr.h>
#include <riscv_encoding.h>
#include <riscv_timex.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/**
 * @brief 读取 RISC-V 时间计数器
 *
 * @details 直接返回 get_cycles64()，即 time/timeh CSR 组成的 64 位计数，
 *          不依赖 clocksource 的 private 数据。
 *
 * @param[in] cs 时钟源描述符（未使用）
 *
 * @return 64 位时间计数值
 */

static uint64_t riscv_timer_read(vmm_clocksource_t *cs)
{
    return get_cycles64();
}

/**
 * @brief 初始化 RISC-V 时间计数器时钟源
 *
 * @details 实现要点：
 *          - 把当前 CPU 硬件 ID 映射为 hart ID，并从设备树节点解析目标 hart ID；
 *          - 只有当前 hart 与节点 hart 一致时才继续，其余 hart 直接返回 VMM_OK
 *            （由真正的目标 hart 完成注册）；
 *          - 分配 64 位、rating 400 的时钟源，频率取 riscv_timer_hz，
 *            按 10 秒跨度换算 mult/shift，private 为空；
 *          - 注册失败时释放内存；成功后打印频率及是否使用 Sstc 扩展。
 *
 * @param[in] node 设备树节点（compatible 为 "riscv"）
 *
 * @return VMM_OK 表示成功或本 hart 无需处理，否则为映射、解析、内存或注册错误码
 */

static int __init riscv_timer_clocksource_init(vmm_device_tree_node_t *node)
{
    int                rc;
    uint32_t           hart_id = 0;
    uint64_t           current_hart_id;
    vmm_clocksource_t *cs;

    rc = vmm_smp_map_hwid(vmm_smp_processor_id(), &current_hart_id);

    if (rc) {
        vmm_lerror("riscv-timer-clocksource", "failed to get current hart id\n");
        return rc;
    }

    rc = riscv_node_to_hartid(node, &hart_id);

    if (rc) {
        vmm_lerror("riscv-timer-clocksource", "failed to get node %s hart id\n", node->name);
        return rc;
    }

    if (current_hart_id != hart_id) {
        return VMM_OK;
    }

    /* Create riscv timer clocksource */
    cs = vmm_zalloc(sizeof(vmm_clocksource_t));

    if (!cs) {
        vmm_lerror("riscv-timer-clocksource", "failed to allocate clocksource\n");
        return VMM_ERR_NOMEM;
    }

    cs->name   = "riscv-timer";
    cs->rating = 400;
    cs->read   = &riscv_timer_read;
    cs->mask   = VMM_CLOCKSOURCE_MASK(64);
    cs->freq   = riscv_timer_hz;
    vmm_clocks_calc_mult_shift(&cs->mult, &cs->shift, riscv_timer_hz, VMM_NSEC_PER_SEC, 10);
    cs->private = NULL;

    /* Register riscv timer clocksource */
    rc          = vmm_clocksource_register(cs);

    if (rc) {
        vmm_lerror("riscv-timer-clocksource", "failed to register clocksource\n");
        vmm_free(cs);
        return rc;
    }

    vmm_init_printf(
        "riscv-timer: registered clocksource @ %ldHz%s\n", riscv_timer_hz, (riscv_isa_extension_available(NULL, SSTC)) ? " using Sstc" : "");
    return VMM_OK;
}

VMM_CLOCKSOURCE_INIT_DECLARE(riscvclock_src, "riscv", riscv_timer_clocksource_init);

/**
 * @brief 设置 RISC-V 定时器工作模式
 *
 * @details SBI/Sstc 定时器本身只有“下一次事件”语义，模式切换无需编程，
 *          因此本函数对任何模式都不做操作，由 set_next_event 完成重新设定。
 *
 * @param[in] mode 目标时钟芯片模式（未使用）
 * @param[in] cc 时钟芯片描述符（未使用）
 */

static void riscv_timer_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{
    /* For now, nothing to do here. */
}

/**
 * @brief 通过 SBI 设置下一次定时器事件
 *
 * @details 先置位 sie 的 STIE 打开 S 态定时器中断，再调用
 *          sbi_set_timer(当前计数 + evt) 由固件（M 态）设定比较值。
 *
 * @param[in] evt 距当前时刻的延迟（时间计数单位）
 * @param[in] unused 时钟芯片描述符（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int riscv_timer_set_next_event(uint64_t evt, vmm_clock_chip_t *unused)
{
    csr_set(sie, SIE_STIE);
    sbi_set_timer(get_cycles64() + evt);

    return VMM_OK;
}

/**
 * @brief 通过 Sstc 扩展直接写比较寄存器设置下一次事件
 *
 * @details 先置位 sie 的 STIE，然后把“当前计数 + evt”写入 stimecmp；
 *          32 位配置下分别写低 32 位 stimecmp 与高 32 位 stimecmph。
 *
 * @param[in] evt 距当前时刻的延迟（时间计数单位）
 * @param[in] unused 时钟芯片描述符（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int riscv_timer_sstc_set_next_event(uint64_t evt, vmm_clock_chip_t *unused)
{
    uint64_t next = get_cycles64() + evt;

    csr_set(sie, SIE_STIE);
#ifdef CONFIG_32BIT
    csr_write(CSR_STIMECMP, (uint32_t)next);
    csr_write(CSR_STIMECMPH, (uint32_t)(next >> 32));
#else
    csr_write(CSR_STIMECMP, next);
#endif

    return VMM_OK;
}

/**
 * @brief RISC-V S 态定时器中断处理
 *
 * @details 由于没有直接清除挂起定时器中断位的 SBI 调用，处理函数先清除
 *          sie 的 STIE 关闭定时器中断，以屏蔽未清除的挂起位，直到下次
 *          设置事件时重新打开；随后调用 clockchip 的 event_handler。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev 注册时传入的 vmm_clock_chip_t 指针
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t riscv_timer_handler(int irq, void *dev)
{
    vmm_clock_chip_t *cc = dev;

    /*
     * There are no direct SBI calls to clear pending timer interrupt bit.
     * Disable timer interrupt to ignore pending interrupt until next
     * interrupt.
     */
    csr_clear(sie, SIE_STIE);
    cc->event_handler(cc);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 为指定 CPU 建立 RISC-V 定时器时钟芯片（热插拔回调）
 *
 * @details 实现要点：
 *          - 分配每 CPU 的 clockchip：名称 "riscv-timer"、中断 IRQ_S_TIMER、
 *            rating 400、CPU 掩码仅含本 CPU、仅支持单次模式；
 *          - 依据 Sstc 扩展选择 set_next_event 实现；
 *          - 注册 clockchip 后把比较值设为最大值（stimecmp=-1 或 SBI 传 U64_MAX），
 *            以清除可能挂起的定时器中断；
 *          - 最后注册中断处理，失败时依次注销 clockchip 并释放内存。
 *
 * @param[in] cpu_hotplug 热插拔通知描述符（未使用）
 * @param[in] cpu 正在启动的 CPU 编号
 *
 * @return VMM_OK 表示成功，否则为内存、clockchip 或中断注册错误码
 */

static int riscv_timer_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int               rc;
    vmm_clock_chip_t *cc;

    /* Create riscv timer clockchip */
    cc = vmm_zalloc(sizeof(vmm_clock_chip_t));

    if (!cc) {
        return VMM_ERR_FAIL;
    }

    cc->name     = "riscv-timer";
    cc->hirq     = IRQ_S_TIMER;
    cc->rating   = 400;
    cc->cpumask  = vmm_cpumask_of(cpu);
    cc->features = VMM_CLOCKCHIP_FEAT_ONESHOT;
    cc->freq     = riscv_timer_hz;
    vmm_clocks_calc_mult_shift(&cc->mult, &cc->shift, VMM_NSEC_PER_SEC, riscv_timer_hz, 10);
    cc->min_delta_ns = vmm_clock_chip_delta2ns(0xF, cc);
    cc->max_delta_ns = vmm_clock_chip_delta2ns(0x7FFFFFFF, cc);
    cc->set_mode     = &riscv_timer_set_mode;

    if (riscv_isa_extension_available(NULL, SSTC)) {
        cc->set_next_event = &riscv_timer_sstc_set_next_event;
    } else {
        cc->set_next_event = &riscv_timer_set_next_event;
    }

    cc->private = NULL;

    /* Register riscv timer clockchip */
    rc          = vmm_clock_chip_register(cc);

    if (rc) {
        goto fail_free_cc;
    }

    /* Ensure that timer interrupt bit zero in the sip CSR */
    if (riscv_isa_extension_available(NULL, SSTC)) {
        csr_write(CSR_STIMECMP, -1UL);
#ifdef CONFIG_32BIT
        csr_write(CSR_STIMECMPH, -1UL);
#endif
    } else {
        sbi_set_timer(U64_MAX);
    }

    /* Register irq handler for riscv timer */
    rc = vmm_host_irq_register(IRQ_S_TIMER, "riscv-timer", &riscv_timer_handler, cc);

    if (rc) {
        goto fail_unreg_cc;
    }

    return VMM_OK;

fail_unreg_cc:
    vmm_clock_chip_unregister(cc);
fail_free_cc:
    vmm_free(cc);
    return rc;
}

static vmm_cpu_hotplug_notify_t riscv_timer_cpu_hotplug = {
    .name    = "RISCV_TIMER",
    .state   = VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,
    .startup = riscv_timer_startup,
};

/**
 * @brief 初始化 RISC-V 定时器 clockchip 驱动
 *
 * @details 先映射当前 CPU 的 hart ID 并与设备树节点 hart ID 比较，
 *          仅由匹配的 hart 注册 CPU 热插拔通知（立即回调已上线 CPU），
 *          由 riscv_timer_startup 完成每 CPU 时钟芯片的建立。
 *
 * @param[in] node 设备树节点（compatible 为 "riscv"）
 *
 * @return VMM_OK 表示成功或本 hart 无需处理，否则为映射、解析或热插拔注册错误码
 */

static int __init riscv_timer_clock_chip_init(vmm_device_tree_node_t *node)
{
    int      rc;
    uint32_t hart_id;
    uint64_t current_hart_id;

    rc = vmm_smp_map_hwid(vmm_smp_processor_id(), &current_hart_id);

    if (rc) {
        vmm_lerror("riscv-timer-clockchip", "failed to get current hart id\n");
        return rc;
    }

    rc = riscv_node_to_hartid(node, &hart_id);

    if (rc) {
        vmm_lerror("riscv-timer-clockchip", "failed to get node %s hart id\n", node->name);
        return rc;
    }

    if (current_hart_id != hart_id) {
        return VMM_OK;
    }

    rc = vmm_cpu_hotplug_register(&riscv_timer_cpu_hotplug, TRUE);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
        vmm_lerror("riscv-timer-clockchip", "failed to register cpu_hotplug\n");
        return rc;
    }

    return VMM_OK;
}

VMM_CLOCKCHIP_INIT_DECLARE(riscvclock_chip, "riscv", riscv_timer_clock_chip_init);
