/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file irq-gic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic Interrupt Controller Implementation
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-gic.c
 *
 * The original code is licensed under the GPL.
 *
 *  Copyright (C) 2002 ARM Limited, All Rights Reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * Interrupt architecture for the GIC:
 *
 * o There is one Interrupt Distributor, which receives interrupts
 *   from system devices and sends them to the Interrupt Controllers.
 *
 * o There is one CPU Interface per CPU, which sends interrupts sent
 *   by the Distributor, and interrupts generated locally, to the
 *   associated CPU. The base address of the CPU interface is usually
 *   aliased so that the same address points to different chips depending
 *   on the CPU it is accessed from.
 *
 * Note that IRQs 0-31 are special - they are local to each CPU.
 * As such, the enable set/clear, pending set/clear and active bit
 * registers are banked per-cpu for these sources.
 */

#include <arch_barrier.h>
#include <drv/irqchip/arm-gic.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_macros.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

struct gic_chip_data {
    bool                        eoimode;    /* EOImode state */
    uint32_t                    hwirq_base; /* Starting physical IRQ number */
    uint32_t                    max_irqs;   /* Total IRQs */
    virtual_addr_t              dist_base;
    virtual_addr_t              cpu_base;
    virtual_addr_t              cpu2_base;
    struct vmm_host_irq_domain *domain;
};

#ifndef GIC_MAX_NR
#define GIC_MAX_NR 2
#endif

static int                  gic_cnt = 0;
static struct gic_chip_data gic_data[GIC_MAX_NR];

#define gic_write(val, addr) vmm_writel_relaxed((val), (void *)(addr))
#define gic_read(addr)       vmm_readl_relaxed((void *)(addr))

/**
 * @brief 在分发器位图寄存器中置位某中断对应的位
 *
 * @details GIC 分发器中同类寄存器按 32 个中断一个字组织：用中断号除以
 *          32 定位字偏移，用中断号对 32 取模定位位号，然后把该位写入
 *          dist_base + offset 处。写入采用 relaxed 语义。offset 通常为
 *          GICD_ENABLE_SET/CLEAR 或 ACTIVE_SET/CLEAR。
 *
 * @param[in] gic GIC 实例
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 * @param[in] offset 寄存器组相对分发器基址的偏移
 */
static void gic_poke_irq(struct gic_chip_data *gic, vmm_host_irq_t *d, uint32_t offset)
{
    uint32_t mask = 1 << (d->hw_irq_num % 32);
    gic_write(mask, gic->dist_base + offset + (d->hw_irq_num / 32) * 4);
}

/**
 * @brief 读取分发器位图寄存器中某中断对应的位
 *
 * @details 与 gic_poke_irq 相同的定位方式，读出后只返回目标位。
 *
 * @param[in] gic GIC 实例
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 * @param[in] offset 寄存器组相对分发器基址的偏移
 *
 * @return 该位为 1 时返回 1，否则返回 0
 */
static int gic_peek_irq(struct gic_chip_data *gic, vmm_host_irq_t *d, uint32_t offset)
{
    uint32_t mask = 1 << (d->hw_irq_num % 32);
    return !!(gic_read(gic->dist_base + offset + (d->hw_irq_num / 32) * 4) & mask);
}

/**
 * @brief 从 CPU 接口读取并应答当前最高优先级中断
 *
 * @details 读 GICC_INTACK 并取低 10 位得到中断号；小于 1021 的中断号
 *          经 IRQ 域换算为主机中断号，1021..1023 属于特殊/虚假中断，
 *          映射为 UINT_MAX。固定使用 gic_data[0] 的 CPU 接口。
 *
 * @param[in] cpu_irq_nr 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；无有效中断时返回 UINT_MAX
 */
static uint32_t gic_active_irq(uint32_t cpu_irq_nr, uint32_t prev_irq)
{
    uint32_t ret = gic_read(gic_data[0].cpu_base + GICC_INTACK) & 0x3FF;

    if (ret < 1021) {
        ret = vmm_host_irq_domain_find_mapping(gic_data[0].domain, ret);
    } else {
        ret = UINT_MAX;
    }

    return ret;
}

/**
 * @brief 屏蔽 GIC 中断
 *
 * @details 向 GICD_ENABLE_CLEAR 的对应位写 1，由分发器关闭该中断。
 *
 * @param[in] d 主机中断描述符
 */
static void gic_mask_irq(vmm_host_irq_t *d)
{
    gic_poke_irq(vmm_host_irq_get_chip_data(d), d, GICD_ENABLE_CLEAR);
}

/**
 * @brief 使能 GIC 中断
 *
 * @details 向 GICD_ENABLE_SET 的对应位写 1。
 *
 * @param[in] d 主机中断描述符
 */
static void gic_unmask_irq(vmm_host_irq_t *d)
{
    gic_poke_irq(vmm_host_irq_get_chip_data(d), d, GICD_ENABLE_SET);
}

/**
 * @brief GIC 中断处理结束
 *
 * @details 把硬件中断号写入 GICC_EOI 完成第一级应答。若实例处于
 *          EOImode=1（拆分优先级下降与去激活），且该中断未路由给客户
 *          机，则再写 GICC2_DIR 完成去激活。路由给客户机的中断由客户
 *          机负责后续去激活。
 *
 * @param[in] d 主机中断描述符
 */
static void gic_eoi_irq(vmm_host_irq_t *d)
{
    struct gic_chip_data *gic = vmm_host_irq_get_chip_data(d);

    gic_write(d->hw_irq_num, gic->cpu_base + GICC_EOI);

    if (gic->eoimode && !vmm_host_irq_is_routed(d)) {
        gic_write(d->hw_irq_num, gic->cpu2_base + GICC2_DIR);
    }
}

/**
 * @brief 设置 GIC 中断的触发方式
 *
 * @details SGU（中断号小于 16）的配置不可改，直接返回错误；仅支持
 *          电平高有效与上升沿两种类型。按规范要求，若该中断当前已
 *          使能则先通过 ENABLE_CLEAR 关闭，修改 GICD_CONFIG 中 2 位
 *          配置字段（每 16 个中断一个字），再恢复使能。
 *
 * @param[in] d 主机中断描述符
 * @param[in] type 目标触发类型
 *
 * @return 0 表示成功；SGI 或类型不受支持时返回 VMM_ERR_INVALID
 */
static int gic_set_type(vmm_host_irq_t *d, uint32_t type)
{
    struct gic_chip_data *gic        = vmm_host_irq_get_chip_data(d);
    virtual_addr_t        base       = gic->dist_base;
    uint32_t              enablemask = 1 << (d->hw_irq_num % 32);
    uint32_t              enableoff  = (d->hw_irq_num / 32) * 4;
    uint32_t              confmask   = 0x2 << ((d->hw_irq_num % 16) * 2);
    uint32_t              confoff    = (d->hw_irq_num / 16) * 4;
    bool                  enabled    = FALSE;
    uint32_t              val;

    /* Interrupt configuration for SGIs can't be changed */
    if (d->hw_irq_num < 16) {
        return VMM_ERR_INVALID;
    }

    if (type != VMM_IRQ_TYPE_LEVEL_HIGH && type != VMM_IRQ_TYPE_EDGE_RISING) {
        return VMM_ERR_INVALID;
    }

    val = gic_read(base + GICD_CONFIG + confoff);

    if (type == VMM_IRQ_TYPE_LEVEL_HIGH) {
        val &= ~confmask;
    } else if (type == VMM_IRQ_TYPE_EDGE_RISING) {
        val |= confmask;
    }

    /*
     * As recommended by the spec, disable the interrupt before changing
     * the configuration
     */
    if (gic_read(base + GICD_ENABLE_SET + enableoff) & enablemask) {
        gic_write(enablemask, base + GICD_ENABLE_CLEAR + enableoff);
        enabled = TRUE;
    }

    gic_write(val, base + GICD_CONFIG + confoff);

    if (enabled) {
        gic_write(enablemask, base + GICD_ENABLE_SET + enableoff);
    }

    return 0;
}

#ifdef CONFIG_SMP
/**
 * @brief 发送软件生成中断（SGI）作为 IPI
 *
 * @details 取 CPU 位图的第一个机器字，先执行 arch_wmb 保证此前对普通
 *          内存的写入对其他 CPU 可见，然后向 GIC0 的 GICD_SOFTINT 写入
 *          “目标 CPU 位图左移 16 位 | 中断号”。仅支持单字（最多 8 个
 *          CPU）的位图。仅在 CONFIG_SMP 下编译。
 *
 * @param[in] d 主机中断描述符，hw_irq_num 为 SGI 号
 * @param[in] mask 目标 CPU 位图
 */
static void gic_raise(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    uint64_t map = *vmm_cpumask_bits(mask);

    /*
     * Ensure that stores to Normal memory are visible to the
     * other CPUs before issuing the IPI.
     */
    arch_wmb();

    /* This always happens on GIC0 */
    gic_write(map << 16 | d->hw_irq_num, gic_data[0].dist_base + GICD_SOFTINT);
}

/**
 * @brief 设置中断的目标 CPU
 *
 * @details 取掩码中的第一个 CPU 作为目标，GICv2 每个目标寄存器容纳
 *          4 个中断、每个中断 8 位，因此按 hw_irq_num & ~3 定位寄存器、
 *          按 (hw_irq_num % 4) * 8 定位字节，先清除该字节再写入目标
 *          CPU 位。CPU 编号须小于 8。force 参数被忽略，且不支持多于
 *          一个目标 CPU。仅在 CONFIG_SMP 下编译。
 *
 * @param[in] d 主机中断描述符
 * @param[in] mask_val 目标 CPU 位图
 * @param[in] force 是否强制设置（本实现未使用）
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示目标 CPU 编号超出 8
 */
static int gic_set_affinity(vmm_host_irq_t *d, const vmm_cpumask_t *mask_val, bool force)
{
    virtual_addr_t        reg;
    uint32_t              shift = (d->hw_irq_num % 4) * 8;
    uint32_t              cpu   = vmm_cpumask_first(mask_val);
    uint32_t              val, mask, bit;
    struct gic_chip_data *gic = vmm_host_irq_get_chip_data(d);

    if (cpu >= 8) {
        return VMM_ERR_INVALID;
    }

    reg  = gic->dist_base + GICD_TARGET + (d->hw_irq_num & ~3);
    mask = 0xff << shift;
    bit  = 1 << (cpu + shift);

    val  = gic_read(reg) & ~mask;
    gic_write(val | bit, reg);

    return 0;
}
#endif

/**
 * @brief 查询路由中断在物理 GIC 上的状态
 *
 * @details 按 mask 逐项检查：PENDING 读 GICD_ENABLE_SET 对应位，
 *          ACTIVE 读 GICD_ACTIVE_SET 对应位，MASKED 则取
 *          GICD_ENABLE_SET 对应位的反。返回实际成立的状态位集合。
 *
 * @param[in] d 主机中断描述符
 * @param[in] mask 需要查询的状态位组合
 *
 * @return 由 VMM_ROUTED_IRQ_STATE_* 组成的已成立状态
 *
 * @note 查询 PENDING 时读取的是使能寄存器而不是 GICD_PENDING_SET；
 *       属代码现状，本批仅登记不改。
 */
static uint32_t gic_irq_get_routed_state(vmm_host_irq_t *d, uint32_t mask)
{
    uint32_t              val = 0;
    struct gic_chip_data *gic = vmm_host_irq_get_chip_data(d);

    if ((mask & VMM_ROUTED_IRQ_STATE_PENDING) && gic_peek_irq(gic, d, GICD_ENABLE_SET)) {
        val |= VMM_ROUTED_IRQ_STATE_PENDING;
    }

    if ((mask & VMM_ROUTED_IRQ_STATE_ACTIVE) && gic_peek_irq(gic, d, GICD_ACTIVE_SET)) {
        val |= VMM_ROUTED_IRQ_STATE_ACTIVE;
    }

    if ((mask & VMM_ROUTED_IRQ_STATE_MASKED) && !gic_peek_irq(gic, d, GICD_ENABLE_SET)) {
        val |= VMM_ROUTED_IRQ_STATE_MASKED;
    }

    return val;
}

/**
 * @brief 设置路由中断在物理 GIC 上的状态
 *
 * @details 按 mask 逐项处理：PENDING 依据 val 置位或清除 ENABLE 位，
 *          ACTIVE 依据 val 置位或清除 ACTIVE 位，MASKED 则以相反方式
 *          操作 ENABLE 位（要求屏蔽则清除使能）。
 *
 * @param[in] d 主机中断描述符
 * @param[in] val 目标状态位集合
 * @param[in] mask 需要修改的状态位组合
 *
 * @note 设置 PENDING 时操作的是使能寄存器而不是 GICD_PENDING_SET；
 *       属代码现状，本批仅登记不改。
 */
static void gic_irq_set_routed_state(vmm_host_irq_t *d, uint32_t val, uint32_t mask)
{
    struct gic_chip_data *gic = vmm_host_irq_get_chip_data(d);

    if (mask & VMM_ROUTED_IRQ_STATE_PENDING) {
        gic_poke_irq(gic, d, (val & VMM_ROUTED_IRQ_STATE_PENDING) ? GICD_ENABLE_SET : GICD_ENABLE_CLEAR);
    }

    if (mask & VMM_ROUTED_IRQ_STATE_ACTIVE) {
        gic_poke_irq(gic, d, (val & VMM_ROUTED_IRQ_STATE_ACTIVE) ? GICD_ACTIVE_SET : GICD_ACTIVE_CLEAR);
    }

    if (mask & VMM_ROUTED_IRQ_STATE_MASKED) {
        gic_poke_irq(gic, d, (val & VMM_ROUTED_IRQ_STATE_MASKED) ? GICD_ENABLE_CLEAR : GICD_ENABLE_SET);
    }
}

/**
 * @brief 级联 GIC 的父中断处理函数
 *
 * @details 从 CPU 接口读取中断号：1023 表示虚假中断，直接返回
 *          VMM_IRQ_NONE；否则换算为主机中断号，仅当硬件中断号位于
 *          32..1020（SPI 范围）时调用通用中断执行框架分发，SGI/PPI
 *          不由级联路径处理。
 *
 * @param[in] irq 父控制器中断号（本实现未使用）
 * @param[in] dev 注册时传入的 gic_chip_data 指针
 *
 * @return 虚假中断返回 VMM_IRQ_NONE，其余返回 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t gic_handle_cascade_irq(int irq, void *dev)
{
    struct gic_chip_data *gic = dev;
    uint32_t              cascade_irq, gic_irq;

    gic_irq = gic_read(gic->cpu_base + GICC_INTACK) & 0x3FF;

    if (gic_irq == 1023) {
        return VMM_IRQ_NONE;
    }

    cascade_irq = vmm_host_irq_domain_find_mapping(gic->domain, gic_irq);

    if (likely((32 <= gic_irq) && (gic_irq <= 1020))) {
        vmm_host_generic_irq_exec(cascade_irq);
    }

    return VMM_IRQ_HANDLED;
}

static vmm_host_irq_chip_t gic_chip = {
    .name         = "GIC",
    .irq_mask     = gic_mask_irq,
    .irq_unmask   = gic_unmask_irq,
    .irq_eoi      = gic_eoi_irq,
    .irq_set_type = gic_set_type,
#ifdef CONFIG_SMP
    .irq_set_affinity = gic_set_affinity,
    .irq_raise        = gic_raise,
#endif
    .irq_get_routed_state = gic_irq_get_routed_state,
    .irq_set_routed_state = gic_irq_set_routed_state,
};

/**
 * @brief 把从 GIC 级联到父中断
 *
 * @details 以对应 gic_chip_data 为私有数据在 irq 上注册级联处理函数；
 *          实例号越界或注册失败都视为不可恢复错误，直接 BUG()。
 *
 * @param[in] gic_nr GIC 实例编号
 * @param[in] irq 父控制器上的中断号
 */
static void __init gic_cascade_irq(uint32_t gic_nr, uint32_t irq)
{
    if (gic_nr >= GIC_MAX_NR) {
        BUG();
    }

    if (vmm_host_irq_register(irq, "GIC-CHILD", gic_handle_cascade_irq, &gic_data[gic_nr])) {
        BUG();
    }
}

/**
 * @brief 初始化 GIC 分发器
 *
 * @details 先关闭中断分发，然后把 32 号以上的 SPI 全部配置为电平
 *          高有效、目标 CPU 为当前 CPU（8 位掩码按字节复制），所有
 *          中断优先级设为 0xa0，并关闭全部中断。随后为全部中断号建立
 *          域映射：小于 32 的 SGI/PPI 使用 per-CPU 处理方式，其中
 *          小于 16 的 SGI 额外标记为 IPI；SPI 使用 fast-EOI 方式。
 *          最后重新打开中断分发。
 *
 * @param[in] gic GIC 实例
 */
static void __init gic_dist_init(struct gic_chip_data *gic)
{
    int            hirq;
    uint32_t       i;
    uint32_t       cpumask = 1 << vmm_smp_processor_id();
    virtual_addr_t base    = gic->dist_base;

    cpumask |= cpumask << 8;
    cpumask |= cpumask << 16;

    /* Disable IRQ distribution */
    gic_write(0, base + GICD_CTRL);

    /*
     * Set all global interrupts to be level triggered, active low.
     */
    for (i = 32; i < gic->max_irqs; i += 16) {
        gic_write(0, base + GICD_CONFIG + i * 4 / 16);
    }

    /*
     * Set all global interrupts to this CPU only.
     */
    for (i = 32; i < gic->max_irqs; i += 4) {
        gic_write(cpumask, base + GICD_TARGET + i * 4 / 4);
    }

    /*
     * Set priority on all interrupts.
     */
    for (i = 0; i < gic->max_irqs; i += 4) {
        gic_write(0xa0a0a0a0, base + GICD_PRI + i * 4 / 4);
    }

    /*
     * Disable all interrupts.
     */
    for (i = 0; i < gic->max_irqs; i += 32) {
        gic_write(0xffffffff, base + GICD_ENABLE_CLEAR + i * 4 / 32);
    }

    /*
     * Setup the Host IRQ subsystem.
     * Note: We handle all interrupts including SGIs and PPIs via C code.
     * The Linux kernel handles pheripheral interrupts via C code and
     * SGI/PPI via assembly code.
     */
    for (i = 0; i < gic->max_irqs; i++) {
        hirq = vmm_host_irq_domain_create_mapping(gic->domain, i);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &gic_chip);
        vmm_host_irq_set_chip_data(hirq, gic);

        if (hirq < 32) {
            vmm_host_irq_set_handler(hirq, vmm_handle_per_cpu_irq);

            if (hirq < 16) {
                /* Mark SGIs as IPIs */
                vmm_host_irq_mark_ipi(hirq);
            }

            /* Mark SGIs and PPIs as per-CPU IRQs */
            vmm_host_irq_mark_per_cpu(hirq);
        } else {
            vmm_host_irq_set_handler(hirq, vmm_handle_fast_eoi);
        }
    }

    /* Enable IRQ distribution */
    gic_write(1, base + GICD_CTRL);
}

/**
 * @brief 初始化当前 CPU 的 GIC CPU 接口
 *
 * @details 关闭本 CPU 上全部 banked 的 SGI/PPI 中断，把 PPI/SGI 优先级
 *          设为 0xa0，设置优先级掩码 GICC_PRIMASK 为 0xf0，最后打开
 *          CPU 接口：eoimode 为真时同时置位 bit0 与 bit9（拆分 EOI），
 *          否则只置位 bit0。
 *
 * @param[in] gic GIC 实例
 */
static void gic_cpu_init(struct gic_chip_data *gic)
{
    int i;

    /*
     * Deal with the banked PPI and SGI interrupts - disable all
     * PPI and SGI interrupts.
     */
    gic_write(0xfffffff, gic->dist_base + GICD_ENABLE_CLEAR);

    /*
     * Set priority on PPI and SGI interrupts
     */
    for (i = 0; i < 32; i += 4) {
        gic_write(0xa0a0a0a0, gic->dist_base + GICD_PRI + i * 4 / 4);
    }

    gic_write(0xf0, gic->cpu_base + GICC_PRIMASK);

    if (gic->eoimode) {
        gic_write(1 | (1 << 9), gic->cpu_base + GICC_CTRL);
    } else {
        gic_write(1, gic->cpu_base + GICC_CTRL);
    }
}

/**
 * @brief 解析 GIC 设备树的三单元中断描述
 *
 * @details 要求描述属于本域节点且单元数不少于 3。第一单元为类型
 *          （0 表示 SPI，1 表示 PPI），第二单元为类型内序号，第三单元
 *          为触发类型。硬件中断号先加 16 跳过 SGI，SPI 还要再加 16
 *          跳过 PPI，从而得到 GIC 中断 ID。输出类型只保留
 *          VMM_IRQ_TYPE_SENSE_MASK 内的位。
 *
 * @param[in] d 目标 IRQ 域
 * @param[in] controller 中断控制器节点
 * @param[in] intspec 中断描述数组
 * @param[in] intsize 描述单元个数
 * @param[out] out_hw_irq 计算出的硬件中断号
 * @param[out] out_type 中断触发类型
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示节点或单元数不合法
 */
static int gic_of_xlate(
    struct vmm_host_irq_domain *d, vmm_device_tree_node_t *controller, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq,
    uint32_t *out_type)
{
    if (d->of_node != controller) {
        return VMM_ERR_INVALID;
    }

    if (intsize < 3) {
        return VMM_ERR_INVALID;
    }

    /* Get the interrupt number and add 16 to skip over SGIs */
    *out_hw_irq = intspec[1] + 16;

    /* For SPIs, we need to add 16 more to get the GIC irq ID number */
    if (!intspec[0]) {
        *out_hw_irq += 16;
    }

    *out_type = intspec[2] & VMM_IRQ_TYPE_SENSE_MASK;

    return VMM_OK;
}

static struct vmm_host_irq_domain_ops gic_ops = {
    .xlate = gic_of_xlate,
};

/**
 * @brief CPU 上线时初始化其 GIC CPU 接口
 *
 * @details 对 gic_data[0] 调用 gic_cpu_init，使新上线 CPU 的 SGI/PPI
 *          处于已知状态并打开 CPU 接口。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 上线的 CPU 编号（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int gic_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    gic_cpu_init(&gic_data[0]);

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t gic_cpu_hotplug = {
    .name    = "GIC",
    .state   = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup = gic_startup,
};

/**
 * @brief 初始化一个 GIC 实例的基址与中断域
 *
 * @details 实例号越界为致命错误。主 GIC（0 号）的硬件中断基址跳过
 *          16 个 SGI，次级 GIC 再跳过 16 个 PPI。读取 GICD_CTR 低 5 位
 *          得到中断行数并换算为 (n+1)*32，上限 1020。随后创建域并依次
 *          初始化分发器与 CPU 接口。
 *
 * @param[in] node 设备树节点
 * @param[in] gic_nr GIC 实例编号
 * @param[in] eoimode 是否使用拆分 EOI 模式
 * @param[in] irq_start IRQ 域起始号
 * @param[in] cpu_base CPU 接口虚拟基址
 * @param[in] cpu2_base 虚拟 CPU 接口（去激活寄存器）基址
 * @param[in] dist_base 分发器虚拟基址
 *
 * @return VMM_OK 表示成功，VMM_ERR_FAIL 表示域创建失败
 */
static int __init gic_init_bases(
    vmm_device_tree_node_t *node, uint32_t gic_nr, bool eoimode, uint32_t irq_start, virtual_addr_t cpu_base, virtual_addr_t cpu2_base,
    virtual_addr_t dist_base)
{
    uint32_t              max_irqs;
    struct gic_chip_data *gic;

    BUG_ON(gic_nr >= GIC_MAX_NR);

    gic             = &gic_data[gic_nr];

    gic->eoimode    = eoimode;
    /* For primary GICs, skip over SGIs.
     * For secondary GICs, skip over PPIs, too.
     */
    gic->hwirq_base = (gic_nr == 0) ? 16 : 32;
    gic->dist_base  = dist_base;
    gic->cpu_base   = cpu_base;
    gic->cpu2_base  = cpu2_base;

    /*
     * Find out how many interrupts are supported.
     * The GIC only supports up to 1020 interrupt sources.
     */
    max_irqs        = gic_read(gic->dist_base + GICD_CTR) & 0x1f;
    max_irqs        = (max_irqs + 1) * 32;

    if (max_irqs > 1020) {
        max_irqs = 1020;
    }

    gic->max_irqs = max_irqs;

    gic->domain   = vmm_host_irq_domain_add(node, (int)irq_start, max_irqs, &gic_ops, gic);

    if (!gic->domain) {
        return VMM_ERR_FAIL;
    }

    gic_dist_init(gic);
    gic_cpu_init(gic);

    return VMM_OK;
}

/**
 * @brief 由设备树初始化一个 GIC 实例
 *
 * @details 映射分发器（reg 0）与 CPU 接口（reg 1）；再尝试映射 reg 4
 *          作为虚拟 CPU 接口，失败时按 CPU 接口区域大小推断偏移
 *          （>=0x20000 加 0x10000，>=0x2000 加 0x1000，否则为 0）。
 *          读取可选 "irq_start" 后调用 gic_init_bases。存在父节点时按
 *          "parent_irq"（缺省 1020）级联，否则注册全局 active IRQ 回调；
 *          最后注册 CPU 热插拔通知。
 *
 * @param[in] node 设备树节点
 * @param[in] parent 父中断控制器节点，NULL 表示根控制器
 * @param[in] eoimode 是否使用拆分 EOI 模式
 *
 * @return VMM_OK 表示成功；节点为空、映射或解析失败、域创建失败、
 *         热插拔注册失败时返回相应错误码
 *
 * @note 前两次 request_regmap 失败只 WARN 不返回，仍会继续使用可能
 *       无效的基址；属代码现状，本批仅登记不改。
 */
static int __init gic_device_tree_init(vmm_device_tree_node_t *node, vmm_device_tree_node_t *parent, bool eoimode)
{
    int             rc;
    uint32_t        irq, irq_start = 0;
    physical_size_t cpu_sz;
    virtual_addr_t  cpu_base;
    virtual_addr_t  cpu2_base;
    virtual_addr_t  dist_base;

    if (WARN_ON(!node)) {
        return VMM_ERR_NODEV;
    }

    rc = vmm_device_tree_request_regmap(node, &dist_base, 0, "GIC Dist");
    WARN(rc, "unable to map gic dist registers\n");

    rc = vmm_device_tree_request_regmap(node, &cpu_base, 1, "GIC CPU");
    WARN(rc, "unable to map gic cpu registers\n");

    rc = vmm_device_tree_request_regmap(node, &cpu2_base, 4, "GIC CPU2");

    if (rc) {
        rc = vmm_device_tree_regsize(node, &cpu_sz, 1);

        if (rc) {
            return rc;
        }

        if (cpu_sz >= 0x20000) {
            cpu2_base = cpu_base + 0x10000;
        } else if (cpu_sz >= 0x2000) {
            cpu2_base = cpu_base + 0x1000;
        } else {
            cpu2_base = 0x0;
        }
    }

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    rc = gic_init_bases(node, gic_cnt, eoimode, irq_start, cpu_base, cpu2_base, dist_base);

    if (rc) {
        return rc;
    }

    if (parent) {
        if (vmm_device_tree_read_u32(node, "parent_irq", &irq)) {
            irq = 1020;
        }

        gic_cascade_irq(gic_cnt, irq);
    } else {
        vmm_host_irq_set_active_callback(gic_active_irq);
    }

    gic_cnt++;

    return vmm_cpu_hotplug_register(&gic_cpu_hotplug, FALSE);
}

/**
 * @brief GIC（非拆分 EOI）探测入口
 *
 * @details 以 parent 为 NULL、eoimode 为 FALSE 调用 gic_device_tree_init。
 *
 * @param[in] node 设备树节点
 *
 * @return 同 gic_device_tree_init 的返回值
 */
static int __init gic_init(vmm_device_tree_node_t *node)
{
    return gic_device_tree_init(node, NULL, FALSE);
}

/**
 * @brief GIC（拆分 EOI 模式）探测入口
 *
 * @details 以 parent 为 NULL、eoimode 为 TRUE 调用 gic_device_tree_init，
 *          适用于 Cortex-A15/GIC-400 这类支持 EOImode 的控制器。
 *
 * @param[in] node 设备树节点
 *
 * @return 同 gic_device_tree_init 的返回值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init gic_eoimode_init(vmm_device_tree_node_t *node)
{
    return gic_device_tree_init(node, NULL, TRUE);
}

VMM_HOST_IRQ_INIT_DECLARE(rvgic, "arm,realview-gic", gic_init);
VMM_HOST_IRQ_INIT_DECLARE(ca9gic, "arm,cortex-a9-gic", gic_init);
VMM_HOST_IRQ_INIT_DECLARE(ca15gic, "arm,cortex-a15-gic", gic_eoimode_init);
VMM_HOST_IRQ_INIT_DECLARE(gic400, "arm,gic-400", gic_eoimode_init);
