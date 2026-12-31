/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file generic_timer.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief API implementation for ARM architecture generic timers
 */

#include <cpu_generic_timer.h>
#include <generic_timer.h>
#include <libs/mathlib.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_irq.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

enum gen_timer_type {
    GENERIC_SPHYSICAL_TIMER,
    GENERIC_PHYSICAL_TIMER,
    GENERIC_VIRTUAL_TIMER,
    GENERIC_HYPERVISOR_TIMER,
};

static uint32_t generic_timer_hz    = 0;
static uint32_t generic_timer_mult  = 0;
static uint32_t generic_timer_shift = 0;

/**
 * @brief 获取通用定时器频率
 *
 * @param node 通用定时器的设备树节点
 *
 * @details 频率尚未缓存时优先从设备树读取计数器频率；读取失败则回退到
 *          预配置的计数器频率寄存器。若频率可写且来自设备树，则把该频率
 *          写回寄存器。
 */
static void generic_timer_get_freq(vmm_device_tree_node_t *node)
{
    int rc;

    if (generic_timer_hz == 0) {
        rc = vmm_device_tree_clock_frequency(node, &generic_timer_hz);

        if (rc) {
            /* Use preconfigured counter frequency
             * in absence of dts node
             */
            generic_timer_hz = generic_timer_reg_read(GENERIC_TIMER_REG_FREQ);
        } else {
            if (generic_timer_freq_writeable()) {
                /* Program the counter frequency
                 * as per the dts node
                 */
                generic_timer_reg_write(GENERIC_TIMER_REG_FREQ, generic_timer_hz);
            }
        }
    }
}

/**
 * @brief 读取通用定时器物理计数器的当前值
 *
 * @param cs 时钟源实例（未使用）
 * @return 物理计数器当前值（以周期为单位）
 */
static uint64_t generic_counter_read(vmm_clocksource_t *cs)
{
    return generic_timer_pcounter_read();
}

/**
 * @brief 初始化并注册通用定时器时钟源
 *
 * @param node 通用定时器的设备树节点
 * @return 频率为 0 或内存分配失败时返回 VMM_ERR_FAIL，否则返回时钟源注册结果
 */
static int __init generic_timer_clocksource_init(vmm_device_tree_node_t *node)
{
    vmm_clocksource_t *cs;

    generic_timer_get_freq(node);

    if (generic_timer_hz == 0) {
        return VMM_ERR_FAIL;
    }

    cs = vmm_zalloc(sizeof(vmm_clocksource_t));

    if (!cs) {
        return VMM_ERR_FAIL;
    }

    cs->name   = "gen-timer";
    cs->rating = 400;
    cs->read   = &generic_counter_read;
    cs->mask   = VMM_CLOCKSOURCE_MASK(56);
    cs->freq   = generic_timer_hz;
    vmm_clocks_calc_mult_shift(&cs->mult, &cs->shift, generic_timer_hz, VMM_NSEC_PER_SEC, 10);
    generic_timer_mult  = cs->mult;
    generic_timer_shift = cs->shift;
    cs->private         = NULL;

    return vmm_clocksource_register(cs);
}

VMM_CLOCKSOURCE_INIT_DECLARE(gtv7clock_src, "arm,armv7-timer", generic_timer_clocksource_init);
VMM_CLOCKSOURCE_INIT_DECLARE(gtv8clock_src, "arm,armv8-timer", generic_timer_clocksource_init);

/**
 * @brief 通用定时器 hypervisor 定时器的中断处理函数
 *
 * @param irq hypervisor 定时器的主机侧中断号
 * @param dev 注册时绑定的时钟芯片设备
 * @return 中断已处理返回 VMM_IRQ_HANDLED，中断状态位未置位返回 VMM_IRQ_NONE
 */
static vmm_irq_return_t generic_hyp_timer_handler(int irq, void *dev)
{
    vmm_clock_chip_t *cc = dev;
    uint64_t          ctrl;

    ctrl = generic_timer_reg_read(GENERIC_TIMER_REG_HYP_CTRL);

    if (ctrl & GENERIC_TIMER_CTRL_IT_STAT) {
        ctrl |= GENERIC_TIMER_CTRL_IT_MASK;
        ctrl &= ~GENERIC_TIMER_CTRL_ENABLE;
        generic_timer_reg_write(GENERIC_TIMER_REG_HYP_CTRL, ctrl);
        cc->event_handler(cc);
        return VMM_IRQ_HANDLED;
    }

    return VMM_IRQ_NONE;
}

/**
 * @brief 停止 hypervisor 物理定时器（CNTHP）
 *
 * @details 读 CNTHP_CTL 控制寄存器，置位中断屏蔽位 IT_MASK 并清除 ENABLE 位后
 *          写回，使定时器停止计数且不再向 hypervisor 上报中断。
 */
static void generic_timer_stop(void)
{
    uint64_t ctrl;

    ctrl = generic_timer_reg_read(GENERIC_TIMER_REG_HYP_CTRL);
    ctrl |= GENERIC_TIMER_CTRL_IT_MASK;
    ctrl &= ~GENERIC_TIMER_CTRL_ENABLE;
    generic_timer_reg_write(GENERIC_TIMER_REG_HYP_CTRL, ctrl);
}

/**
 * @brief 设置通用定时器时钟芯片的工作模式
 *
 * @param mode 目标时钟芯片模式
 * @param cc 时钟芯片设备（未使用）
 *
 * @details 仅在 UNUSED 或 SHUTDOWN 模式下停止 hypervisor 定时器，其余模式不做处理。
 */
static void generic_timer_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{
    switch (mode) {
        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
            generic_timer_stop();
            break;

        default:
            break;
    }
}

/**
 * @brief 设置 hypervisor 定时器的下一次到期时间
 *
 * @param evt 写入 TVAL 寄存器的定时器值（距到期的周期数）
 * @param unused 时钟芯片设备（未使用）
 * @return 始终返回 0 表示成功
 */
static int generic_timer_set_next_event(uint64_t evt, vmm_clock_chip_t *unused)
{
    uint64_t ctrl;

    ctrl = generic_timer_reg_read(GENERIC_TIMER_REG_HYP_CTRL);
    ctrl |= GENERIC_TIMER_CTRL_ENABLE;
    ctrl &= ~GENERIC_TIMER_CTRL_IT_MASK;

    generic_timer_reg_write(GENERIC_TIMER_REG_HYP_TVAL, evt);
    generic_timer_reg_write(GENERIC_TIMER_REG_HYP_CTRL, ctrl);

    return 0;
}

/**
 * @brief 向虚拟 CPU 注入物理定时器中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param cntx 虚拟 CPU 的通用定时器上下文，提供物理定时器中断号
 *
 * @details 中断号无效时打印错误；模拟电平从 0 拉高到 1 触发中断，失败时打印错误。
 */
static void generic_phys_irq_inject(vmm_vcpu_t *vcpu, struct generic_timer_context *cntx)
{
    int      rc;
    uint32_t pirq;

    pirq = cntx->phys_timer_irq;

    if (pirq == 0) {
        vmm_printf("%s: Physical timer irq not available (VCPU=%s)\n", __func__, vcpu->name);
        return;
    }

    rc = vmm_device_emulate_emulate_per_cpu_irq2(vcpu->guest, pirq, vcpu->subid, 0, 1);

    if (rc) {
        vmm_printf(
            "%s: Emulate VCPU=%s irq=%d "
            "level0=0 level1=1 failed (error %d)\n",
            __func__, vcpu->name, pirq, rc);
    }
}

/**
 * @brief 通用定时器物理定时器的中断处理函数
 *
 * @param irq 物理定时器的主机侧中断号
 * @param dev 注册时绑定的私有数据（未使用）
 * @return 已注入虚拟 CPU 返回 VMM_IRQ_HANDLED；伪中断、孤儿上下文或无效上下文返回 VMM_IRQ_NONE
 */
static vmm_irq_return_t generic_phys_timer_handler(int irq, void *dev)
{
    uint32_t                      ctl;
    vmm_vcpu_t                   *vcpu;
    struct generic_timer_context *cntx;

    ctl = generic_timer_reg_read(GENERIC_TIMER_REG_PHYS_CTRL);

    if (!(ctl & GENERIC_TIMER_CTRL_IT_STAT)) {
        /* We got interrupt without status bit set.
         * Looks like we are running on buggy hardware.
         */
        DPRINTF("%s: suprious interrupt\n", __func__);
        return VMM_IRQ_NONE;
    }

    ctl |= GENERIC_TIMER_CTRL_IT_MASK;
    generic_timer_reg_write(GENERIC_TIMER_REG_PHYS_CTRL, ctl);

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu->is_normal) {
        /* We accidently got an interrupt meant for normal VCPU
         * that was previously running on this host CPU.
         */
        DPRINTF("%s: In orphan context (current VCPU=%s)\n", __func__, vcpu->name);
        return VMM_IRQ_NONE;
    }

    cntx = arm_gentimer_context(vcpu);

    if (!cntx) {
        /* We accidently got an interrupt meant another normal VCPU */
        DPRINTF("%s: Invalid normal context (current VCPU=%s)\n", __func__, vcpu->name);
        return VMM_IRQ_NONE;
    }

    generic_phys_irq_inject(vcpu, cntx);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 向虚拟 CPU 注入虚拟定时器中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param cntx 虚拟 CPU 的通用定时器上下文，提供虚拟定时器中断号
 *
 * @details 中断号无效时打印错误；模拟电平从 0 拉高到 1 触发中断，失败时打印错误。
 */
static void generic_virt_irq_inject(vmm_vcpu_t *vcpu, struct generic_timer_context *cntx)
{
    int      rc;
    uint32_t virq;

    virq = cntx->virt_timer_irq;

    if (virq == 0) {
        vmm_printf("%s: Virtual timer irq not available (VCPU=%s)\n", __func__, vcpu->name);
        return;
    }

    rc = vmm_device_emulate_emulate_per_cpu_irq2(vcpu->guest, virq, vcpu->subid, 0, 1);

    if (rc) {
        vmm_printf(
            "%s: Emulate VCPU=%s irq=%d "
            "level0=0 level1=1 failed (error %d)\n",
            __func__, vcpu->name, virq, rc);
    }
}

/**
 * @brief 通用定时器虚拟定时器的中断处理函数
 *
 * @param irq 虚拟定时器的主机侧中断号
 * @param dev 注册时绑定的私有数据（未使用）
 * @return 已注入虚拟 CPU 返回 VMM_IRQ_HANDLED；伪中断、孤儿上下文或无效上下文返回 VMM_IRQ_NONE
 */
static vmm_irq_return_t generic_virt_timer_handler(int irq, void *dev)
{
    uint32_t                      ctl;
    vmm_vcpu_t                   *vcpu;
    struct generic_timer_context *cntx;

    ctl = generic_timer_reg_read(GENERIC_TIMER_REG_VIRT_CTRL);

    if (!(ctl & GENERIC_TIMER_CTRL_IT_STAT)) {
        /* We got interrupt without status bit set.
         * Looks like we are running on buggy hardware.
         */
        DPRINTF("%s: suprious interrupt\n", __func__);
        return VMM_IRQ_NONE;
    }

    ctl |= GENERIC_TIMER_CTRL_IT_MASK;
    generic_timer_reg_write(GENERIC_TIMER_REG_VIRT_CTRL, ctl);

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu->is_normal) {
        /* We accidently got an interrupt meant for normal VCPU
         * that was previously running on this host CPU.
         */
        DPRINTF("%s: In orphan context (current VCPU=%s)\n", __func__, vcpu->name);
        return VMM_IRQ_NONE;
    }

    cntx = arm_gentimer_context(vcpu);

    if (!cntx) {
        /* We accidently got an interrupt meant another normal VCPU */
        DPRINTF("%s: Invalid normal context (current VCPU=%s)\n", __func__, vcpu->name);
        return VMM_IRQ_NONE;
    }

    generic_virt_irq_inject(vcpu, cntx);

    return VMM_IRQ_HANDLED;
}

static uint32_t timer_irq[4], timer_num_irqs;

/**
 * @brief CPU 上线时的通用定时器启动回调
 *
 * @param cpu_hotplug 触发本回调的 CPU 热插拔通知块（未使用）
 * @param cpu 当前上线的 CPU 标识（未使用）
 * @return 成功返回 VMM_OK；内存分配失败返回 VMM_ERR_FAIL，否则返回时钟芯片或中断注册失败的错误码
 *
 * @details 停止 hypervisor 定时器后创建并注册 "gen-hyp-timer" 时钟芯片，
 *          再按中断数量注册 hypervisor/物理/虚拟定时器中断处理函数，最后
 *          按需使能内核态物理计数器与物理定时器访问。失败时逐级回滚。
 */
static int generic_timer_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int               rc;
    uint32_t          val;
    vmm_clock_chip_t *cc;

    /* Ensure hypervisor timer is stopped */
    generic_timer_stop();

    /* Create generic hypervisor timer clockchip */
    cc = vmm_zalloc(sizeof(vmm_clock_chip_t));

    if (!cc) {
        return VMM_ERR_FAIL;
    }

    cc->name     = "gen-hyp-timer";
    cc->hirq     = timer_irq[GENERIC_HYPERVISOR_TIMER];
    cc->rating   = 400;
    cc->cpumask  = vmm_cpumask_of(vmm_smp_processor_id());
    cc->features = VMM_CLOCKCHIP_FEAT_ONESHOT;
    cc->freq     = generic_timer_hz;
    vmm_clocks_calc_mult_shift(&cc->mult, &cc->shift, VMM_NSEC_PER_SEC, generic_timer_hz, 10);
    cc->min_delta_ns   = vmm_clock_chip_delta2ns(0xF, cc);
    cc->max_delta_ns   = vmm_clock_chip_delta2ns(0x7FFFFFFF, cc);
    cc->set_mode       = &generic_timer_set_mode;
    cc->set_next_event = &generic_timer_set_next_event;
    cc->private        = NULL;

    /* Register hypervisor timer clockchip */
    rc                 = vmm_clock_chip_register(cc);

    if (rc) {
        goto fail_free_cc;
    }

    /* Register irq handler for hypervisor timer */
    rc = vmm_host_irq_register(timer_irq[GENERIC_HYPERVISOR_TIMER], "gen-hyp-timer", &generic_hyp_timer_handler, cc);

    if (rc) {
        goto fail_unreg_cc;
    }

    if (timer_num_irqs > 1) {
        /* Register irq handler for physical timer */
        rc = vmm_host_irq_register(timer_irq[GENERIC_PHYSICAL_TIMER], "gen-phys-timer", &generic_phys_timer_handler, NULL);

        if (rc) {
            goto fail_unreg_htimer;
        }
    }

    if (timer_num_irqs > 2) {
        /* Register irq handler for virtual timer */
        rc = vmm_host_irq_register(timer_irq[GENERIC_VIRTUAL_TIMER], "gen-virt-timer", &generic_virt_timer_handler, NULL);

        if (rc) {
            goto fail_unreg_ptimer;
        }
    }

    if (timer_num_irqs > 1) {
        val = generic_timer_reg_read(GENERIC_TIMER_REG_HCTL);
        val |= GENERIC_TIMER_HCTL_KERN_PCNT_EN;
        val |= GENERIC_TIMER_HCTL_KERN_PTMR_EN;
        generic_timer_reg_write(GENERIC_TIMER_REG_HCTL, val);
    }

    return VMM_OK;

fail_unreg_ptimer:

    if (timer_num_irqs > 1) {
        vmm_host_irq_unregister(timer_irq[GENERIC_PHYSICAL_TIMER], &generic_phys_timer_handler);
    }

fail_unreg_htimer:
    vmm_host_irq_unregister(timer_irq[GENERIC_HYPERVISOR_TIMER], &generic_hyp_timer_handler);
fail_unreg_cc:
    vmm_clock_chip_unregister(cc);
fail_free_cc:
    vmm_free(cc);
    return rc;
}

static vmm_cpu_hotplug_notify_t generic_timer_cpu_hotplug = {
    .name    = "GENERIC_TIMER",
    .state   = VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,
    .startup = generic_timer_startup,
};

/**
 * @brief 通用定时器时钟芯片初始化
 *
 * @param node 通用定时器的设备树节点
 * @return 频率为 0 或中断数为 0 时返回 VMM_ERR_FAIL，缺少中断号时返回 VMM_ERR_NODEV，成功时返回热插拔通知块注册结果
 *
 * @details 解析并校验 hypervisor/物理/虚拟定时器中断号与中断总数，
 *          随后注册 CPU 热插拔通知块以在每个 CPU 上线时启动时钟芯片。
 */
static int __init generic_timer_clock_chip_init(vmm_device_tree_node_t *node)
{
    /* Get and Check generic timer frequency */
    generic_timer_get_freq(node);

    if (generic_timer_hz == 0) {
        return VMM_ERR_FAIL;
    }

    /* Get hypervisor timer irq number */
    timer_irq[GENERIC_HYPERVISOR_TIMER] = vmm_device_tree_irq_parse_map(node, GENERIC_HYPERVISOR_TIMER);

    if (!timer_irq[GENERIC_HYPERVISOR_TIMER]) {
        return VMM_ERR_NODEV;
    }

    /* Get physical timer irq number */
    timer_irq[GENERIC_PHYSICAL_TIMER] = vmm_device_tree_irq_parse_map(node, GENERIC_PHYSICAL_TIMER);

    if (!timer_irq[GENERIC_PHYSICAL_TIMER]) {
        return VMM_ERR_NODEV;
    }

    /* Get virtual timer irq number */
    timer_irq[GENERIC_VIRTUAL_TIMER] = vmm_device_tree_irq_parse_map(node, GENERIC_VIRTUAL_TIMER);

    if (!timer_irq[GENERIC_VIRTUAL_TIMER]) {
        return VMM_ERR_NODEV;
    }

    /* Number of generic timer irqs */
    timer_num_irqs = vmm_device_tree_irq_count(node);

    if (!timer_num_irqs) {
        return VMM_ERR_FAIL;
    }

    return vmm_cpu_hotplug_register(&generic_timer_cpu_hotplug, TRUE);
}

VMM_CLOCKCHIP_INIT_DECLARE(gtv7clock_chip, "arm,armv7-timer", generic_timer_clock_chip_init);
VMM_CLOCKCHIP_INIT_DECLARE(gtv8clock_chip, "arm,armv8-timer", generic_timer_clock_chip_init);

/**
 * @brief 物理定时器软件事件到期回调
 *
 * @param ev 到期的定时器事件，其 private 字段保存对应的虚拟 CPU
 *
 * @details 置位上下文 CNTP_CTL 的中断屏蔽位后，向虚拟 CPU 注入物理定时器中断。
 */
static void generic_phys_timer_expired(vmm_timer_event_t *ev)
{
    vmm_vcpu_t                   *vcpu = ev->private;
    struct generic_timer_context *cntx = arm_gentimer_context(vcpu);

    BUG_ON(!cntx);

    cntx->cntpctl |= GENERIC_TIMER_CTRL_IT_MASK;

    generic_phys_irq_inject(vcpu, cntx);
}

/**
 * @brief 虚拟定时器软件事件到期回调
 *
 * @param ev 到期的定时器事件，其 private 字段保存对应的虚拟 CPU
 *
 * @details 置位上下文 CNTV_CTL 的中断屏蔽位后，向虚拟 CPU 注入虚拟定时器中断。
 */
static void generic_virt_timer_expired(vmm_timer_event_t *ev)
{
    vmm_vcpu_t                   *vcpu = ev->private;
    struct generic_timer_context *cntx = arm_gentimer_context(vcpu);

    BUG_ON(!cntx);

    cntx->cntvctl |= GENERIC_TIMER_CTRL_IT_MASK;

    generic_virt_irq_inject(vcpu, cntx);
}

/**
 * @brief 初始化虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针的地址；为空时分配并回填
 * @param phys_irq 物理定时器虚拟中断号
 * @param virt_irq 虚拟定时器虚拟中断号
 * @return 成功返回 VMM_OK；参数为空返回 VMM_ERR_INVALID；分配失败返回 VMM_ERR_NOMEM
 *
 * @details 首次调用时分配上下文并初始化物理/虚拟定时器软件事件；随后复位
 *          控制、比较值、偏移等字段为默认值并停止相关定时器事件。
 */
int generic_timer_vcpu_context_init(void *vcpu_ptr, void **context, uint32_t phys_irq, uint32_t virt_irq)

{
    struct generic_timer_context *cntx;

    if (!context || !vcpu_ptr) {
        return VMM_ERR_INVALID;
    }

    if (!(*context)) {
        *context = vmm_zalloc(sizeof(*cntx));

        if (!(*context)) {
            return VMM_ERR_NOMEM;
        }

        cntx = *context;
        INIT_TIMER_EVENT(&cntx->phys_ev, generic_phys_timer_expired, vcpu_ptr);
        INIT_TIMER_EVENT(&cntx->virt_ev, generic_virt_timer_expired, vcpu_ptr);
    } else {
        cntx = *context;
    }

    cntx->cntpctl        = GENERIC_TIMER_CTRL_IT_MASK;
    cntx->cntvctl        = GENERIC_TIMER_CTRL_IT_MASK;
    cntx->cntpcval       = 0;
    cntx->cntvcval       = 0;
    cntx->cntkctl        = 0;
    cntx->cntvoff        = 0;
    cntx->phys_timer_irq = phys_irq;
    cntx->virt_timer_irq = virt_irq;

    vmm_timer_event_stop(&cntx->phys_ev);
    vmm_timer_event_stop(&cntx->virt_ev);

    return VMM_OK;
}

/**
 * @brief 反初始化并释放虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针的地址
 * @return 成功返回 VMM_OK；参数为空或上下文为空返回 VMM_ERR_INVALID
 */
int generic_timer_vcpu_context_deinit(void *vcpu_ptr, void **context)
{
    struct generic_timer_context *cntx;

    if (!context || !vcpu_ptr) {
        return VMM_ERR_INVALID;
    }

    if (!(*context)) {
        return VMM_ERR_INVALID;
    }

    cntx = *context;

    vmm_timer_event_stop(&cntx->phys_ev);
    vmm_timer_event_stop(&cntx->virt_ev);

    vmm_free(cntx);

    return VMM_OK;
}

/**
 * @brief 保存虚拟 CPU 的通用定时器上下文
 *
 * @param vcpu_ptr 虚拟 CPU 指针（未使用）
 * @param context 通用定时器上下文指针
 *
 * @details 读出控制、比较值等寄存器保存到上下文并屏蔽硬件定时器中断；对已使能
 *          且未到期屏蔽的定时器，把剩余周期换算为纳秒后启动软件定时器事件接管，
 *          已溢出（比较值不大于当前计数器值）则立即到期。
 */
void generic_timer_vcpu_context_save(void *vcpu_ptr, void *context)
{
    uint64_t                      ev_nsecs;
    struct generic_timer_context *cntx = context;

    if (!cntx) {
        return;
    }

#ifdef HAVE_GENERIC_TIMER_REGS_SAVE
    generic_timer_regs_save(cntx);
#else
    cntx->cntpctl  = generic_timer_reg_read(GENERIC_TIMER_REG_PHYS_CTRL);
    cntx->cntvctl  = generic_timer_reg_read(GENERIC_TIMER_REG_VIRT_CTRL);
    cntx->cntpcval = generic_timer_reg_read64(GENERIC_TIMER_REG_PHYS_CVAL);
    cntx->cntvcval = generic_timer_reg_read64(GENERIC_TIMER_REG_VIRT_CVAL);
    cntx->cntkctl  = generic_timer_reg_read(GENERIC_TIMER_REG_KCTL);
    generic_timer_reg_write(GENERIC_TIMER_REG_PHYS_CTRL, GENERIC_TIMER_CTRL_IT_MASK);
    generic_timer_reg_write(GENERIC_TIMER_REG_VIRT_CTRL, GENERIC_TIMER_CTRL_IT_MASK);
#endif

    if ((cntx->cntpctl & GENERIC_TIMER_CTRL_ENABLE) && !(cntx->cntpctl & GENERIC_TIMER_CTRL_IT_MASK)) {
        ev_nsecs = generic_timer_pcounter_read();

        /* Check if timer already expired while saving the context */
        if (cntx->cntpcval <= ev_nsecs) {
            /* Immediate expiry */
            ev_nsecs = 0;
        } else {
            ev_nsecs = cntx->cntpcval - ev_nsecs;
            ev_nsecs = vmm_clocksource_delta2nsecs(ev_nsecs, generic_timer_mult, generic_timer_shift);
        }

        vmm_timer_event_start(&cntx->phys_ev, ev_nsecs);
    }

    if ((cntx->cntvctl & GENERIC_TIMER_CTRL_ENABLE) && !(cntx->cntvctl & GENERIC_TIMER_CTRL_IT_MASK)) {
        ev_nsecs = generic_timer_pcounter_read();

        /* Check if timer already expired while saving the context */
        if ((cntx->cntvcval + cntx->cntvoff) <= ev_nsecs) {
            /* Immediate expiry */
            ev_nsecs = 0;
        } else {
            ev_nsecs = (cntx->cntvcval + cntx->cntvoff) - ev_nsecs;
            ev_nsecs = vmm_clocksource_delta2nsecs(ev_nsecs, generic_timer_mult, generic_timer_shift);
        }

        vmm_timer_event_start(&cntx->virt_ev, ev_nsecs);
    }
}

/**
 * @brief 恢复虚拟 CPU 的通用定时器上下文（前置阶段）
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针
 *
 * @details 停止物理/虚拟定时器软件事件；若虚拟计数器偏移 CNTVOFF 为 0，
 *          则按客户机复位时间戳换算出以周期为单位的偏移量。
 */
void generic_timer_vcpu_context_restore(void *vcpu_ptr, void *context)
{
    vmm_vcpu_t                   *vcpu = vcpu_ptr;
    struct generic_timer_context *cntx = context;

    if (!cntx) {
        return;
    }

    vmm_timer_event_stop(&cntx->phys_ev);
    vmm_timer_event_stop(&cntx->virt_ev);

    if (!cntx->cntvoff) {
        cntx->cntvoff = vmm_manager_guest_reset_timestamp(vcpu->guest);
        cntx->cntvoff = cntx->cntvoff * generic_timer_hz;
        cntx->cntvoff = udiv64(cntx->cntvoff, 1000000000ULL);
    }
}

/**
 * @brief 恢复虚拟 CPU 通用定时器上下文的后续处理
 *
 * @param vcpu_ptr 虚拟 CPU 指针
 * @param context 通用定时器上下文指针
 *
 * @details 对已使能、未屏蔽且比较值不大于当前物理计数器值的定时器判定为已溢出，
 *          置中断屏蔽位并向虚拟 CPU 注入对应的物理/虚拟定时器中断；
 *          最后把上下文中的偏移、控制与比较值写回硬件寄存器。
 */
void generic_timer_vcpu_context_post_restore(void *vcpu_ptr, void *context)
{
    uint64_t                      pcnt;
    vmm_vcpu_t                   *vcpu = vcpu_ptr;
    struct generic_timer_context *cntx = context;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!cntx) {
        return;
    }

    pcnt = generic_timer_pcounter_read();

    if ((cntx->cntpctl & GENERIC_TIMER_CTRL_ENABLE) && !(cntx->cntpctl & GENERIC_TIMER_CTRL_IT_MASK) && (cntx->cntpcval <= pcnt)) {
        cntx->cntpctl |= GENERIC_TIMER_CTRL_IT_MASK;
        generic_phys_irq_inject(vcpu, cntx);
    }

    if ((cntx->cntvctl & GENERIC_TIMER_CTRL_ENABLE) && !(cntx->cntvctl & GENERIC_TIMER_CTRL_IT_MASK) && ((cntx->cntvoff + cntx->cntvcval) <= pcnt)) {
        cntx->cntvctl |= GENERIC_TIMER_CTRL_IT_MASK;
        generic_virt_irq_inject(vcpu, cntx);
    }

#ifdef HAVE_GENERIC_TIMER_REGS_RESTORE
    generic_timer_regs_restore(cntx);
#else
    generic_timer_reg_write64(GENERIC_TIMER_REG_VIRT_OFF, cntx->cntvoff);
    generic_timer_reg_write(GENERIC_TIMER_REG_KCTL, cntx->cntkctl);
    generic_timer_reg_write64(GENERIC_TIMER_REG_PHYS_CVAL, cntx->cntpcval);
    generic_timer_reg_write64(GENERIC_TIMER_REG_VIRT_CVAL, cntx->cntvcval);
    generic_timer_reg_write(GENERIC_TIMER_REG_PHYS_CTRL, cntx->cntpctl);
    generic_timer_reg_write(GENERIC_TIMER_REG_VIRT_CTRL, cntx->cntvctl);
#endif
}
