/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_timer.c
 * @author Atish Patra (atish.patra@wdc.com)
 * @brief RISC-V 虚拟 CPU 的定时器事件
 *
 * @details 在未启用 Sstc 扩展时用 vmm_timer 软件事件模拟 S 模式定时器
 *          中断；启用 Sstc 后直接操作 vstimecmp CSR。同时维护 nested
 *          虚拟化下客户机可见的时间偏移（htimedelta）与虚拟 VS 定时器。
 */

#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_limits.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_timer.h>
#include <cpu_vcpu_trap.h>
#include <riscv_encoding.h>

/** @brief 每个虚拟 CPU 的定时器私有状态 */
struct cpu_vcpu_timer {
    /* 虚拟 VS 模式状态 */
    uint64_t          vs_next_cycle; /**< 虚拟 VS 定时器的下一次到期周期 */
    vmm_timer_event_t vs_time_ev;    /**< 虚拟 VS 模式定时器软件事件 */
    /* S 模式状态 */
    uint64_t          next_cycle;     /**< S 模式定时器的下一次到期周期 */
    vmm_timer_event_t time_nested_ev; /**< nested 虚拟化下跟踪 vstimecmp 的软件事件 */
    vmm_timer_event_t time_ev;        /**< 未启用 Sstc 时模拟 S 模式定时器的软件事件 */
};

/**
 * @brief 计算客户机时间相对主机时间的偏移量
 *
 * @param vcpu 虚拟 CPU
 * @param nested_virt 为 TRUE 时把客户机自己维护的 htimedelta 一并计入
 * @return 时间偏移量（以周期为单位）
 */
static inline uint64_t cpu_vcpu_timer_delta(vmm_vcpu_t *vcpu, bool nested_virt)
{
    uint64_t ndelta = 0;

    if (nested_virt) {
        ndelta = riscv_nested_private(vcpu)->htimedelta;
#ifdef CONFIG_32BIT
        ndelta |= ((uint64_t)riscv_nested_private(vcpu)->htimedeltah) << 32;
#endif
    }

    return riscv_guest_private(vcpu->guest)->time_delta + ndelta;
}

/**
 * @brief 判断虚拟 VS 定时器中断是否已经到期
 *
 * @param vcpu 虚拟 CPU
 * @return 已到期返回 TRUE，否则返回 FALSE
 */
bool cpu_vcpu_timer_vs_irq(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    return t->vs_next_cycle <= (csr_read(CSR_TIME) + cpu_vcpu_timer_delta(vcpu, TRUE));
}

/**
 * @brief 获取虚拟 VS 定时器的下一次到期周期
 *
 * @param vcpu 虚拟 CPU
 * @return 下一次到期周期值
 */
uint64_t cpu_vcpu_timer_vs_cycle(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    return t->vs_next_cycle;
}

/**
 * @brief 虚拟 VS 模式定时器事件到期时的回调
 *
 * @param ev 到期的定时器事件，其 private 字段保存对应的虚拟 CPU
 */
static void cpu_vcpu_timer_vs_expired(vmm_timer_event_t *ev)
{
    vmm_vcpu_t *vcpu = ev->private;

    if (cpu_vcpu_timer_vs_irq(vcpu)) {
        vmm_vcpu_irq_wait_resume(vcpu);
    } else {
        cpu_vcpu_timer_vs_restart(vcpu);
    }
}

/**
 * @brief 重新装载虚拟 VS 模式定时器事件
 *
 * @param vcpu 虚拟 CPU
 */
void cpu_vcpu_timer_vs_restart(vmm_vcpu_t *vcpu)
{
    uint64_t               vs_delta_ns, vs_next_cycle;
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    /* 下一次定时器周期为 U64_MAX 时停止 VS 定时器 */
    if (t->vs_next_cycle == U64_MAX) {
        vmm_timer_event_stop(&t->vs_time_ev);
        return;
    }

    /* 虚拟 VS 模式中断已挂起时无需处理 */
    if (cpu_vcpu_timer_vs_irq(vcpu)) {
        vmm_timer_event_stop(&t->vs_time_ev);
        return;
    }

    /* 启动 VS 定时器事件 */
    vs_next_cycle = t->vs_next_cycle - cpu_vcpu_timer_delta(vcpu, TRUE);
    vs_delta_ns   = vmm_timer_delta_cycles_to_ns(vs_next_cycle);
    vmm_timer_event_start(&t->vs_time_ev, vs_delta_ns);
}

/**
 * @brief 设置并启动虚拟 VS 模式定时器
 *
 * @param vcpu 虚拟 CPU
 * @param vs_next_cycle 下一次到期的周期值
 */
void cpu_vcpu_timer_vs_start(vmm_vcpu_t *vcpu, uint64_t vs_next_cycle)
{
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    /* 保存下一次 VS 定时器周期值 */
    t->vs_next_cycle         = vs_next_cycle;

    /* 重新启动 VS 定时器 */
    cpu_vcpu_timer_vs_restart(vcpu);
}

/**
 * @brief nested 虚拟化下 VS 定时器事件到期时的回调
 *
 * @param ev 到期的定时器事件，其 private 字段保存对应的虚拟 CPU
 */
static void cpu_vcpu_timer_nested_expired(vmm_timer_event_t *ev)
{
    int         rc;
    vmm_vcpu_t *vcpu = ev->private;

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        return;
    }

    /* 重定向陷入，触发 nested 世界切换 */
    rc = cpu_vcpu_redirect_vsirq(vcpu, vmm_scheduler_irq_regs(), IRQ_VS_TIMER);
    BUG_ON(rc);
}

/**
 * @brief S 模式定时器软件事件到期时的回调
 *
 * @param ev 到期的定时器事件，其 private 字段保存对应的虚拟 CPU
 */
static void cpu_vcpu_timer_expired(vmm_timer_event_t *ev)
{
    vmm_vcpu_t            *vcpu = ev->private;
    struct cpu_vcpu_timer *t    = riscv_timer_private(vcpu);

    BUG_ON(!t);

    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        vmm_vcpu_irq_wait_resume(vcpu);
    } else {
        vmm_vcpu_irq_assert(vcpu, IRQ_VS_TIMER, 0x0);
    }
}

/**
 * @brief 设置虚拟 CPU 的 S 模式定时器
 *
 * @param vcpu 虚拟 CPU
 * @param next_cycle 下一次到期的周期值
 *
 * @details 支持 Sstc 时直接写 vstimecmp CSR，否则启动软件定时器事件。
 */
void cpu_vcpu_timer_start(vmm_vcpu_t *vcpu, uint64_t next_cycle)
{
    uint64_t               delta_ns;
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    /* 本函数只应在 nested 虚拟化关闭时调用 */
    BUG_ON(riscv_nested_virt(vcpu));

    /* 保存下一次定时器周期值 */
    t->next_cycle = next_cycle;

    /* 若支持 Sstc，直接更新 vstimecmp CSR 即可 */
    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
#ifdef CONFIG_32BIT
        csr_write(CSR_VSTIMECMP, (uint32_t)t->next_cycle);
        csr_write(CSR_VSTIMECMPH, (uint32_t)(t->next_cycle >> 32));
#else
        csr_write(CSR_VSTIMECMP, t->next_cycle);
#endif
        return;
    }

    /* 下一次定时器周期为 U64_MAX 时停止定时器 */
    if (next_cycle == U64_MAX) {
        vmm_timer_event_stop(&t->time_ev);
        vmm_vcpu_irq_clear(vcpu, IRQ_VS_TIMER);
        return;
    }

    /*
     * 在 RISC-V 上，必须在编程下一个定时器之前清除定时器挂起位。
     */
    vmm_vcpu_irq_clear(vcpu, IRQ_VS_TIMER);

    /* 启动定时器事件 */
    next_cycle -= cpu_vcpu_timer_delta(vcpu, FALSE);
    delta_ns = vmm_timer_delta_cycles_to_ns(next_cycle);
    vmm_timer_event_start(&t->time_ev, delta_ns);
}

/**
 * @brief 更新客户机时间偏移并同步 htimedelta / vstimecmp
 *
 * @param vcpu 虚拟 CPU
 * @param nested_virt 是否处于 nested 虚拟化场景
 */
void cpu_vcpu_timer_delta_update(vmm_vcpu_t *vcpu, bool nested_virt)
{
    uint64_t               delta_ns, new_delta;
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    new_delta                = cpu_vcpu_timer_delta(vcpu, nested_virt);
#ifdef CONFIG_32BIT
    csr_write(CSR_HTIMEDELTA, (uint32_t)new_delta);
    csr_write(CSR_HTIMEDELTAH, (uint32_t)(new_delta >> 32));
#else
    csr_write(CSR_HTIMEDELTA, new_delta);
#endif

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        return;
    }

    if (nested_virt) {
#ifdef CONFIG_32BIT
        t->next_cycle = csr_swap(CSR_VSTIMECMP, -1UL);
        t->next_cycle |= (uint64_t)csr_swap(CSR_VSTIMECMPH, -1UL) << 32;
#else
        t->next_cycle = csr_swap(CSR_VSTIMECMP, -1UL);
#endif

        if (t->next_cycle != U64_MAX) {
            delta_ns = t->next_cycle - cpu_vcpu_timer_delta(vcpu, FALSE);
            delta_ns = vmm_timer_delta_cycles_to_ns(delta_ns);
            vmm_timer_event_start(&t->time_nested_ev, delta_ns);
        }
    } else {
        vmm_timer_event_stop(&t->time_nested_ev);

#ifdef CONFIG_32BIT
        csr_write(CSR_VSTIMECMP, (uint32_t)t->next_cycle);
        csr_write(CSR_VSTIMECMPH, (uint32_t)(t->next_cycle >> 32));
#else
        csr_write(CSR_VSTIMECMP, t->next_cycle);
#endif
    }
}

/**
 * @brief 保存虚拟 CPU 的 S 模式定时器状态
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 仅在支持 Sstc 时有效：nested 模式下停止跟踪用的事件；否则
 *          读出并清除 vstimecmp，并在存在下一次到期时启动软件定时器
 *          事件，保证虚拟 CPU 被调度出去后仍能按时唤醒。
 */
void cpu_vcpu_timer_save(vmm_vcpu_t *vcpu)
{
    uint64_t               delta_ns;
    struct cpu_vcpu_timer *t;

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        return;
    }

    t = riscv_timer_private(vcpu);

    if (riscv_nested_virt(vcpu)) {
        vmm_timer_event_stop(&t->time_nested_ev);
    } else {
#ifdef CONFIG_32BIT
        t->next_cycle = csr_swap(CSR_VSTIMECMP, -1UL);
        t->next_cycle |= (uint64_t)csr_swap(CSR_VSTIMECMPH, -1UL) << 32;
#else
        t->next_cycle = csr_swap(CSR_VSTIMECMP, -1UL);
#endif
    }

    if (t->next_cycle != U64_MAX) {
        delta_ns = t->next_cycle - cpu_vcpu_timer_delta(vcpu, FALSE);
        delta_ns = vmm_timer_delta_cycles_to_ns(delta_ns);
        vmm_timer_event_start(&t->time_ev, delta_ns);
    }
}

/**
 * @brief 恢复虚拟 CPU 的 S 模式定时器状态
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 更新 htimedelta 后，根据是否处于 nested 虚拟化重新装载
 *          软件事件或直接写回 vstimecmp。
 */
void cpu_vcpu_timer_restore(vmm_vcpu_t *vcpu)
{
    uint64_t               delta_ns, time_delta;
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    time_delta               = cpu_vcpu_timer_delta(vcpu, riscv_nested_virt(vcpu));
#ifdef CONFIG_32BIT
    csr_write(CSR_HTIMEDELTA, (uint32_t)time_delta);
    csr_write(CSR_HTIMEDELTAH, (uint32_t)(time_delta >> 32));
#else
    csr_write(CSR_HTIMEDELTA, time_delta);
#endif

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        return;
    }

    vmm_timer_event_stop(&t->time_ev);

    if (riscv_nested_virt(vcpu)) {
        if (t->next_cycle != U64_MAX) {
            delta_ns = t->next_cycle - cpu_vcpu_timer_delta(vcpu, FALSE);
            delta_ns = vmm_timer_delta_cycles_to_ns(delta_ns);
            vmm_timer_event_start(&t->time_nested_ev, delta_ns);
        }
    } else {
#ifdef CONFIG_32BIT
        csr_write(CSR_VSTIMECMP, (uint32_t)t->next_cycle);
        csr_write(CSR_VSTIMECMPH, (uint32_t)(t->next_cycle >> 32));
#else
        csr_write(CSR_VSTIMECMP, t->next_cycle);
#endif
    }
}

/**
 * @brief 复位虚拟 CPU 的定时器状态
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 停止所有定时器事件，并把下一次到期周期置为 U64_MAX；
 *          支持 Sstc 时在 henvcfg 中打开 STCE 位。
 */
void cpu_vcpu_timer_reset(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_timer *t = riscv_timer_private(vcpu);

    t->vs_next_cycle         = U64_MAX;
    vmm_timer_event_stop(&t->vs_time_ev);

    t->next_cycle = U64_MAX;
    vmm_timer_event_stop(&t->time_nested_ev);
    vmm_timer_event_stop(&t->time_ev);

    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
        riscv_private(vcpu)->henvcfg |= ENVCFG_STCE;
    }
}

/**
 * @brief 初始化虚拟 CPU 的定时器私有数据
 *
 * @param vcpu 虚拟 CPU
 * @return 成功返回 VMM_OK，参数非法返回 VMM_ERR_INVALID，内存不足返回 VMM_ERR_NOMEM
 */
int cpu_vcpu_timer_init(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_timer *t;

    if (vcpu == NULL) {
        return VMM_ERR_INVALID;
    }

    t = vmm_zalloc(sizeof(struct cpu_vcpu_timer));

    if (t == NULL) {
        return VMM_ERR_NOMEM;
    }

    riscv_timer_private(vcpu) = t;

    INIT_TIMER_EVENT(&t->vs_time_ev, cpu_vcpu_timer_vs_expired, vcpu);
    INIT_TIMER_EVENT(&t->time_nested_ev, cpu_vcpu_timer_nested_expired, vcpu);
    INIT_TIMER_EVENT(&t->time_ev, cpu_vcpu_timer_expired, vcpu);

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void cpu_vcpu_timer_deinit(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_timer *t;

    if (vcpu == NULL) {
        return;
    }

    t = riscv_timer_private(vcpu);

    vmm_timer_event_stop(&t->vs_time_ev);
    vmm_timer_event_stop(&t->time_nested_ev);
    vmm_timer_event_stop(&t->time_ev);
    vmm_free(t);
}
