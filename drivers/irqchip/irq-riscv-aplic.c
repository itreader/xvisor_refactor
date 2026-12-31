/**
 * Copyright (c) 2022 Anup Patel.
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
 * @file irq-riscv-aplic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Advanced Platform Level Interrupt Controller (APLIC) driver
 */

#include <cpu_hwcap.h>
#include <drv/irqchip/riscv-aplic.h>
#include <drv/irqchip/riscv-imsic.h>
#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_msi.h>
#include <vmm_per_cpu.h>
#include <vmm_resource.h>
#include <vmm_smp.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#define MODULE_DESC              "RISC-V APLIC Driver"
#define MODULE_AUTHOR            "Anup Patel"
#define MODULE_LICENSE           "GPL"
#define MODULE_IPRIORITY         0
#define MODULE_INIT              aplic_init
#define MODULE_EXIT              aplic_exit

#define APLIC_DEFAULT_PRIORITY   1
#define APLIC_DISABLE_IDELIVERY  0
#define APLIC_ENABLE_IDELIVERY   1
#define APLIC_DISABLE_ITHRESHOLD 1
#define APLIC_ENABLE_ITHRESHOLD  0

struct aplic_msi {
    uint32_t        hw_irq;
    uint32_t        parent_irq;
    physical_addr_t msg_addr;
    uint32_t        msg_data;
    struct aplic_priv *private;
};

struct aplic_msicfg {
    physical_addr_t base_ppn;
    uint32_t        hhxs;
    uint32_t        hhxw;
    uint32_t        lhxs;
    uint32_t        lhxw;
};

struct aplic_idc {
    uint32_t hart_index;
    void    *regs;
    struct aplic_priv *private;
};

struct aplic_priv {
    vmm_device_t               *dev;
    uint32_t                    nr_irqs;
    uint32_t                    nr_idcs;
    void                       *regs;
    struct vmm_host_irq_domain *irq_domain;
    struct aplic_msi           *msis;
    struct aplic_msicfg         msicfg;
    vmm_cpumask_t               lmask;
};

static uint32_t aplic_idc_parent_irq;
static DEFINE_PER_CPU(struct aplic_idc, aplic_idcs);

/**
 * @brief 使能 APLIC 中断源
 *
 * @details 向 APLIC_SETIENUM 写入硬件中断号，硬件据此在使能位图中
 *          置位对应中断。仅对直接模式（IDC）有效，MSI 模式不使用该
 *          回调。
 *
 * @param[in] d 主机中断描述符
 */
static void aplic_irq_unmask(vmm_host_irq_t *d)
{
    struct aplic_priv *private = vmm_host_irq_get_chip_data(d);

    vmm_writel(d->hw_irq_num, private->regs + APLIC_SETIENUM);
}

/**
 * @brief 屏蔽 APLIC 中断源
 *
 * @details 向 APLIC_CLRIENUM 写入硬件中断号以清除使能位。
 *
 * @param[in] d 主机中断描述符
 */
static void aplic_irq_mask(vmm_host_irq_t *d)
{
    struct aplic_priv *private = vmm_host_irq_get_chip_data(d);

    vmm_writel(d->hw_irq_num, private->regs + APLIC_CLRIENUM);
}

/**
 * @brief 设置 APLIC 中断源的触发方式
 *
 * @details 把通用触发类型翻译为 SOURCECFG 中的 SM 字段：NONE 对应
 *          INACTIVE，支持电平低/高与下降沿/上升沿；其他类型返回
 *          VMM_ERR_INVALID。1 号中断源对应 SOURCECFG_BASE 的第 0 项，
 *          故按 hw_irq_num - 1 定位。
 *
 * @param[in] d 主机中断描述符
 * @param[in] type 目标触发类型
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示类型不受支持
 */
static int aplic_set_type(vmm_host_irq_t *d, uint32_t type)
{
    uint32_t val = 0;
    void    *sourcecfg;
    struct aplic_priv *private = vmm_host_irq_get_chip_data(d);

    switch (type) {
        case VMM_IRQ_TYPE_NONE:
            val = APLIC_SOURCECFG_SM_INACTIVE;
            break;

        case VMM_IRQ_TYPE_LEVEL_LOW:
            val = APLIC_SOURCECFG_SM_LEVEL_LOW;
            break;

        case VMM_IRQ_TYPE_LEVEL_HIGH:
            val = APLIC_SOURCECFG_SM_LEVEL_HIGH;
            break;

        case VMM_IRQ_TYPE_EDGE_FALLING:
            val = APLIC_SOURCECFG_SM_EDGE_FALL;
            break;

        case VMM_IRQ_TYPE_EDGE_RISING:
            val = APLIC_SOURCECFG_SM_EDGE_RISE;
            break;

        default:
            return VMM_ERR_INVALID;
    }

    sourcecfg = private->regs + APLIC_SOURCECFG_BASE;
    sourcecfg += (d->hw_irq_num - 1) * sizeof(uint32_t);
    vmm_writel(val, sourcecfg);

    return 0;
}

#ifdef CONFIG_SMP
/**
 * @brief 设置 APLIC 中断的目标 CPU
 *
 * @details 先求 private->lmask 与 mask_val 的交集；force 为真时取交集
 *          中第一个 CPU，否则取其中任一在线 CPU，越界即失败。直接模式
 *          下把该 CPU 的 hart_index 与默认优先级写入该中断的 TARGET
 *          寄存器；MSI 模式下改为调整对应父 MSI 中断的亲和性。仅在
 *          CONFIG_SMP 下编译。
 *
 * @param[in] d 主机中断描述符
 * @param[in] mask_val 目标 CPU 位图
 * @param[in] force 是否强制使用指定掩码中的第一个 CPU
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示没有可用 CPU，MSI 路径返回
 *         父中断设置亲和性的结果
 */
static int aplic_set_affinity(vmm_host_irq_t *d, const vmm_cpumask_t *mask_val, bool force)
{
    struct aplic_priv *private = vmm_host_irq_get_chip_data(d);
    struct aplic_idc *idc;
    struct aplic_msi *msi;
    uint32_t          cpu, val;
    vmm_cpumask_t     amask;
    void             *target;

    vmm_cpumask_and(&amask, &private->lmask, mask_val);

    if (force) {
        cpu = vmm_cpumask_first(&amask);
    } else {
        cpu = vmm_cpumask_any_and(&amask, cpu_online_mask);
    }

    if (cpu >= vmm_cpu_count) {
        return VMM_ERR_INVALID;
    }

    if (private->nr_idcs) {
        idc    = &per_cpu(aplic_idcs, cpu);
        target = private->regs + APLIC_TARGET_BASE;
        target += (d->hw_irq_num - 1) * sizeof(uint32_t);
        val = idc->hart_index & APLIC_TARGET_HART_IDX_MASK;
        val <<= APLIC_TARGET_HART_IDX_SHIFT;
        val |= APLIC_DEFAULT_PRIORITY;
        vmm_writel(val, target);
    } else {
        msi = &private->msis[d->hw_irq_num];
        return vmm_host_irq_set_affinity(msi->parent_irq, vmm_cpumask_of(cpu), force);
    }

    return 0;
}
#endif

static vmm_host_irq_chip_t aplic_chip = {
    .name         = "riscv-aplic",
    .irq_mask     = aplic_irq_mask,
    .irq_unmask   = aplic_irq_unmask,
    .irq_set_type = aplic_set_type,
#ifdef CONFIG_SMP
    .irq_set_affinity = aplic_set_affinity,
#endif
};

/**
 * @brief APLIC 中断域映射回调
 *
 * @details 为新映射的主机中断绑定 aplic_chip、以 aplic_priv 作为
 *          chip_data，并采用 simple 处理方式（中断确认由 APLIC 的
 *          claim/complete 或 MSI 机制完成）。
 *
 * @param[in] dom IRQ 域，host_data 指向 aplic_priv
 * @param[in] hirq 主机中断号
 * @param[in] hw_irq_num 硬件中断号（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int aplic_irq_domain_map(struct vmm_host_irq_domain *dom, uint32_t hirq, uint32_t hw_irq_num)
{
    struct aplic_priv *private = dom->host_data;

    vmm_host_irq_set_chip(hirq, &aplic_chip);
    vmm_host_irq_set_chip_data(hirq, private);
    vmm_host_irq_set_handler(hirq, vmm_handle_simple_irq);

    return VMM_OK;
}

static const struct vmm_host_irq_domain_ops aplic_irq_domain_ops = {
    .xlate = vmm_host_irq_domain_xlate_twocells,
    .map   = aplic_irq_domain_map,
};

/**
 * @brief 把 APLIC 中断源复位为默认状态
 *
 * @details 按 32 个一组向 APLIC_CLRIE_BASE 写全 1，关闭全部中断使能；
 *          再对 1..nr_irqs 每个中断源写 SOURCECFG 为 0（非活动）与
 *          TARGET 为默认优先级；最后清零 DOMAINCFG。
 *
 * @param[in] private APLIC 私有数据
 */
static void aplic_init_hw_irqs(struct aplic_priv *private)
{
    int i;

    /* Disable all interrupts */
    for (i = 0; i <= private->nr_irqs; i += 32) {
        vmm_writel(-1U, private->regs + APLIC_CLRIE_BASE + (i / 32) * sizeof(uint32_t));
    }

    /* Set interrupt type and default priority for all interrupts */
    for (i = 1; i <= private->nr_irqs; i++) {
        vmm_writel(0, private->regs + APLIC_SOURCECFG_BASE + (i - 1) * sizeof(uint32_t));
        vmm_writel(APLIC_DEFAULT_PRIORITY, private->regs + APLIC_TARGET_BASE + (i - 1) * sizeof(uint32_t));
    }

    /* Clear APLIC domaincfg */
    vmm_writel(0, private->regs + APLIC_DOMAINCFG);
}

/**
 * @brief 打开 APLIC 全局中断投递
 *
 * @details 读 DOMAINCFG 后置 IE 位；若无 IDC（即 MSI 模式）再置 DM 位
 *          切到投递模式，写回后回读校验，若写入未生效则输出警告。
 *
 * @param[in] private APLIC 私有数据
 */
static void aplic_init_hw_global(struct aplic_priv *private)
{
    uint32_t val;

    /* Setup APLIC domaincfg register */
    val = vmm_readl(private->regs + APLIC_DOMAINCFG);
    val |= APLIC_DOMAINCFG_IE;

    if (!private->nr_idcs) {
        val |= APLIC_DOMAINCFG_DM;
    }

    vmm_writel(val, private->regs + APLIC_DOMAINCFG);

    if (vmm_readl(private->regs + APLIC_DOMAINCFG) != val) {
        vmm_lwarning(private->dev->name, "unable to write 0x%x in domaincfg\n", val);
    }
}

/**
 * @brief APLIC MSI 模式的父中断处理函数
 *
 * @details 由 dev 取得对应的 aplic_msi，查出其硬件中断号映射的主机
 *          中断号并分发执行；查不到有效映射时只打印警告。按 AIA 规范，
 *          APLIC 在发出 MSI 后会自动清除挂起位，因此无需软件清除。
 *
 * @param[in] irq 父 MSI 中断号（被覆盖为查出的主机中断号）
 * @param[in] dev 注册时传入的 aplic_msi 指针
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t aplic_msi_handle_irq(int irq, void *dev)
{
    struct aplic_msi *msi      = dev;
    struct aplic_priv *private = msi->private;

    irq                        = vmm_host_irq_domain_find_mapping(private->irq_domain, msi->hw_irq);

    if (unlikely(irq <= 0)) {
        vmm_lwarning(private->dev->name, "can't find mapping for hw_irq_num %u\n", msi->hw_irq);
    } else {
        vmm_host_generic_irq_exec(irq);
    }

    /*
     * We don't need to explicitly clear APLIC IRQ pending bit
     * because as-per RISC-V AIA specification the APLIC hardware
     * state machine will auto-clear the IRQ pending bit after
     * MSI write has been sent-out.
     */

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 释放平台 MSI 资源
 *
 * @details 作为 devm 动作回调，释放该设备在平台 MSI 域中分配的
 *          全部中断。
 *
 * @param[in] data 设备指针
 */
static void aplic_msi_free(void *data)
{
    vmm_device_t *dev = data;

    vmm_platform_msi_domain_free_irqs(dev);
}

/**
 * @brief 把 MSI 消息写入 APLIC 的 TARGET 寄存器
 *
 * @details 保存消息地址与数据后，按 IMSIC 全局配置从消息地址中解析
 *          目标 HART 的 PPN，验证其基址与配置一致，再拆分出 group、
 *          hart、guest 索引；最后把这些索引与 EIID 组合写入该中断源
 *          的 TARGET 寄存器。任何越界或不一致仅用 WARN_ON 提示。
 *
 * @param[in] desc MSI 描述符，msi_index 用于定位 aplic_msi
 * @param[in] msg 待写入的 MSI 消息
 */
static void aplic_msi_write_msg(struct vmm_msi_descriptor *desc, struct vmm_msi_msg *msg)
{
    uint32_t      group_index, hart_index, guest_index, val;
    vmm_device_t *dev          = msi_desc_to_dev(desc);
    struct aplic_priv *private = dev->private;
    struct aplic_msi    *msi   = &private->msis[desc->msi_index + 1];
    struct aplic_msicfg *mc    = &private->msicfg;
    physical_addr_t      tppn, tbppn;
    void                *target;

    /* Save the MSI address and data */
    msi->msg_addr = (((uint64_t)msg->address_hi) << 32) | msg->address_lo;
    msi->msg_data = msg->data;
    WARN_ON(msi->msg_data > APLIC_TARGET_EIID_MASK);

    /* Compute target HART PPN */
    tppn  = msi->msg_addr >> APLIC_xMSICFGADDR_PPN_SHIFT;

    /* Compute target HART Base PPN */
    tbppn = tppn;
    tbppn &= ~APLIC_xMSICFGADDR_PPN_HART(mc->lhxs);
    tbppn &= ~APLIC_xMSICFGADDR_PPN_LHX(mc->lhxw, mc->lhxs);
    tbppn &= ~APLIC_xMSICFGADDR_PPN_HHX(mc->hhxw, mc->hhxs);
    WARN_ON(tbppn != mc->base_ppn);

    /* Compute target group and hart indexes */
    group_index = (tppn >> APLIC_xMSICFGADDR_PPN_HHX_SHIFT(mc->hhxs)) & APLIC_xMSICFGADDR_PPN_HHX_MASK(mc->hhxw);
    hart_index  = (tppn >> APLIC_xMSICFGADDR_PPN_LHX_SHIFT(mc->lhxs)) & APLIC_xMSICFGADDR_PPN_LHX_MASK(mc->lhxw);
    hart_index |= (group_index << mc->lhxw);
    WARN_ON(hart_index > APLIC_TARGET_HART_IDX_MASK);

    /* Compute target guest index */
    guest_index = tppn & APLIC_xMSICFGADDR_PPN_HART(mc->lhxs);
    WARN_ON(guest_index > APLIC_TARGET_GUEST_IDX_MASK);

    /* Update IRQ TARGET register */
    target = private->regs + APLIC_TARGET_BASE;
    target += (msi->hw_irq - 1) * sizeof(uint32_t);
    val = (hart_index & APLIC_TARGET_HART_IDX_MASK) << APLIC_TARGET_HART_IDX_SHIFT;
    val |= (guest_index & APLIC_TARGET_GUEST_IDX_MASK) << APLIC_TARGET_GUEST_IDX_SHIFT;
    val |= (msi->msg_data & APLIC_TARGET_EIID_MASK);
    vmm_writel(val, target);
}

/**
 * @brief 为 MSI 模式建立中断转发
 *
 * @details 从 IMSIC 全局配置推导 guest/hart/group 索引位宽与 group 位移
 *          （需扣除 PPN 位移的两倍），并据此计算 PPN 基址；以全部可能
 *          CPU 作为 lmask。随后为每个中断源分配 aplic_msi，向平台 MSI
 *          域申请 nr_irqs 个中断并注册释放动作，再逐个取出描述符记录
 *          父中断号、标记为 chained 并注册 MSI 处理函数。
 *
 * @param[in] private APLIC 私有数据
 *
 * @return VMM_OK 表示成功；缺少 IMSIC 配置、位宽/位移非法或 MSI 分配
 *         失败时返回相应错误码
 */
static int aplic_setup_lmask_msis(struct aplic_priv *private)
{
    int                               i, rc;
    struct aplic_msi                 *msi;
    struct vmm_msi_descriptor        *desc;
    vmm_device_t                     *dev = private->dev;
    struct aplic_msicfg              *mc  = &private->msicfg;
    const struct imsic_global_config *imsic_global;

    /*
     * The APLIC outgoing MSI config registers assume target MSI
     * controller to be RISC-V AIA IMSIC controller.
     */
    imsic_global = imsic_get_global_config();

    if (!imsic_global) {
        vmm_lerror(dev->name, "IMSIC global config not found\n");
        return VMM_ERR_NODEV;
    }

    /* Find number of guest index bits (LHXS) */
    mc->lhxs = imsic_global->guest_index_bits;

    if (APLIC_xMSICFGADDRH_LHXS_MASK < mc->lhxs) {
        vmm_lerror(dev->name, "IMSIC guest index bits big for APLIC LHXS\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of HART index bits (LHXW) */
    mc->lhxw = imsic_global->hart_index_bits;

    if (APLIC_xMSICFGADDRH_LHXW_MASK < mc->lhxw) {
        vmm_lerror(dev->name, "IMSIC hart index bits big for APLIC LHXW\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of group index bits (HHXW) */
    mc->hhxw = imsic_global->group_index_bits;

    if (APLIC_xMSICFGADDRH_HHXW_MASK < mc->hhxw) {
        vmm_lerror(dev->name, "IMSIC group index bits big for APLIC HHXW\n");
        return VMM_ERR_INVALID;
    }

    /* Find first bit position of group index (HHXS) */
    mc->hhxs = imsic_global->group_index_shift;

    if (mc->hhxs < (2 * APLIC_xMSICFGADDR_PPN_SHIFT)) {
        vmm_lerror(dev->name, "IMSIC group index shift should be >= %d\n", (2 * APLIC_xMSICFGADDR_PPN_SHIFT));
        return VMM_ERR_INVALID;
    }

    mc->hhxs -= (2 * APLIC_xMSICFGADDR_PPN_SHIFT);

    if (APLIC_xMSICFGADDRH_HHXS_MASK < mc->hhxs) {
        vmm_lerror(dev->name, "IMSIC group index shift big for APLIC HHXS\n");
        return VMM_ERR_INVALID;
    }

    /* Compute PPN base */
    mc->base_ppn = imsic_global->base_addr >> APLIC_xMSICFGADDR_PPN_SHIFT;
    mc->base_ppn &= ~APLIC_xMSICFGADDR_PPN_HART(mc->lhxs);
    mc->base_ppn &= ~APLIC_xMSICFGADDR_PPN_LHX(mc->lhxw, mc->lhxs);
    mc->base_ppn &= ~APLIC_xMSICFGADDR_PPN_HHX(mc->hhxw, mc->hhxs);

    /* Use all possible CPUs as lmask */
    vmm_cpumask_copy(&private->lmask, cpu_possible_mask);

    /* Allocate one APLIC MSI for every IRQ line */
    private->msis = vmm_devm_calloc(dev, private->nr_irqs + 1, sizeof(*msi));

    if (!private->msis) {
        return VMM_ERR_NOMEM;
    }

    for (i = 0; i <= private->nr_irqs; i++) {
        private->msis[i].hw_irq  = i;
        private->msis[i].private = private;
    }

    /* Allocate platform MSIs from parent */
    rc = vmm_platform_msi_domain_alloc_irqs(dev, private->nr_irqs, aplic_msi_write_msg);

    if (rc) {
        vmm_lerror(dev->name, "failed to allocate MSIs\n");
        return rc;
    }

    /* Register callback to free-up MSIs */
    vmm_devm_add_action(dev, aplic_msi_free, dev);

    /* Configure chained handler for each APLIC MSI */
    for_each_msi_entry(desc, dev)
    {
        msi             = &private->msis[desc->msi_index + 1];
        msi->parent_irq = desc->hirq;

        vmm_host_irq_mark_chained(msi->parent_irq);
        vmm_host_irq_register(msi->parent_irq, "riscv-aplic", aplic_msi_handle_irq, msi);
    }

    return VMM_OK;
}

/**
 * @brief APLIC 直接模式（IDC）中断处理函数
 *
 * @details 循环读取 APLIC_IDC_CLAIMI，非 0 时右移 TOPI 位移得到硬件
 *          中断号，查出主机中断号并分发执行；直到读到 0 表示处理完。
 *          APLIC 在 claim 时自动完成应答。
 *
 * @param[in] irq 父中断号（本实现未使用）
 * @param[in] dev 注册时传入的 aplic_idc 指针
 *
 * @return 至少处理过一个中断返回 VMM_IRQ_HANDLED，否则 VMM_IRQ_NONE
 */
static vmm_irq_return_t aplic_idc_handle_irq(int irq, void *dev)
{
    uint32_t          hw_irq, hirq;
    bool              have_irq = FALSE;
    struct aplic_idc *idc      = dev;

    while ((hw_irq = vmm_readl(idc->regs + APLIC_IDC_CLAIMI))) {
        hw_irq = hw_irq >> APLIC_IDC_TOPI_ID_SHIFT;
        hirq   = vmm_host_irq_domain_find_mapping(idc->private->irq_domain, hw_irq);
        vmm_host_generic_irq_exec(hirq);
        have_irq = TRUE;
    }

    return (have_irq) ? VMM_IRQ_HANDLED : VMM_IRQ_NONE;
}

/**
 * @brief 开关某个 IDC 的中断投递
 *
 * @details 关闭时把门限写 1、投递使能写 0；打开时门限写 0（优先级需
 *          大于门限才能触发）、投递使能写 1。先写门限再写使能，避免
 *          短暂误触发。
 *
 * @param[in] idc APLIC IDC 上下文
 * @param[in] en true 表示打开投递
 */
static void aplic_idc_set_delivery(struct aplic_idc *idc, bool en)
{
    uint32_t de = (en) ? APLIC_ENABLE_IDELIVERY : APLIC_DISABLE_IDELIVERY;
    uint32_t th = (en) ? APLIC_ENABLE_ITHRESHOLD : APLIC_DISABLE_ITHRESHOLD;

    /* Priority must be less than threshold for interrupt triggering */
    vmm_writel(th, idc->regs + APLIC_IDC_ITHRESHOLD);

    /* Delivery must be set to 1 for interrupt triggering */
    vmm_writel(de, idc->regs + APLIC_IDC_IDELIVERY);
}

/**
 * @brief CPU 下线时的 APLIC 处理
 *
 * @details 当前为空实现，未关闭该 CPU 的 IDC 投递也未注销中断。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 下线的 CPU 编号（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int aplic_idc_dying_cpu(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    return VMM_OK;
}

/**
 * @brief CPU 上线时注册本 CPU 的 IDC 中断处理
 *
 * @details 当存在 IDC 父中断时，以该 CPU 的 per-CPU aplic_idc 为私有
 *          数据在父中断上注册 aplic_idc_handle_irq；否则什么也不做。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 上线的 CPU 编号
 *
 * @return 恒返回 VMM_OK
 */
static int aplic_idc_starting_cpu(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    struct aplic_idc *idc = &per_cpu(aplic_idcs, cpu);

    if (aplic_idc_parent_irq) {
        vmm_host_irq_register(aplic_idc_parent_irq, "riscv-aplic", aplic_idc_handle_irq, idc);
    }

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t aplic_cpu_hotplug = {
    .name     = "APLIC",
    .state    = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup  = aplic_idc_starting_cpu,
    .teardown = aplic_idc_dying_cpu,
};

/**
 * @brief 为直接模式建立 per-CPU IDC
 *
 * @details 遍历设备的 nr_idcs 条中断描述，解析其父节点 HART id 并换算
 *          为 CPU 号，设置 lmask 中对应位；把该 CPU 的 per-CPU idc 指向
 *          本实例的 IDC 寄存器区并记录 hart_index，然后打开该 IDC 的
 *          中断投递。首次遇到有效父中断域时解析父中断号并注册 CPU
 *          热插拔通知。
 *
 * @param[in] private APLIC 私有数据
 *
 * @return 0 表示至少成功建立了一个 IDC；解析失败返回对应错误码，一个
 *         都未建立时返回 VMM_ERR_NODEV
 */
static int aplic_setup_lmask_idcs(struct aplic_priv *private)
{
    vmm_device_tree_node_t             *node = private->dev->of_node;
    struct vmm_device_tree_phandle_args parent;
    vmm_device_t                       *dev = private->dev;
    uint32_t                            i, hartid, cpu, setup_count = 0;
    struct aplic_idc                   *idc;
    int                                 rc;

    /* Setup per-CPU IDC and target CPU mask */
    for (i = 0; i < private->nr_idcs; i++) {
        rc = vmm_device_tree_irq_parse_one(node, i, &parent);

        if (rc || !parent.np || !parent.np->parent) {
            vmm_lerror(dev->name, "failed to parse irq for IDC%d\n", i);
            return rc;
        }

        rc = riscv_node_to_hartid(parent.np->parent, &hartid);

        if (rc) {
            vmm_lerror(dev->name, "failed to parse hart ID for IDC%d.\n", i);
            return rc;
        }

        rc = vmm_smp_map_cpuid(hartid, &cpu);

        if (rc) {
            vmm_lerror(dev->name, "invalid cpuid for IDC%d\n", i);
            return rc;
        }

        /* Find parent domain and register chained handler */
        if (!aplic_idc_parent_irq && vmm_device_tree_irq_domain_find(parent.np)) {
            aplic_idc_parent_irq = vmm_device_tree_irq_parse_map(node, i);

            if (aplic_idc_parent_irq) {
                vmm_cpu_hotplug_register(&aplic_cpu_hotplug, TRUE);
            }
        }

        vmm_cpumask_set_cpu(cpu, &private->lmask);

        idc = &per_cpu(aplic_idcs, cpu);
        WARN_ON(idc->private);

        idc->hart_index = i;
        idc->regs       = private->regs + APLIC_IDC_BASE + i * APLIC_IDC_SIZE;
        idc->private    = private;

        aplic_idc_set_delivery(idc, true);

        setup_count++;
    }

    /* Fail if we were not able to setup IDC for any CPU */
    return (setup_count) ? 0 : VMM_ERR_NODEV;
}

/**
 * @brief 探测并注册 RISC-V APLIC
 *
 * @details 分配私有数据，读取 "riscv,num-sources" 得到中断源数量并映射
 *          寄存器；先把硬件中断源复位，再按设备树中断条数决定走 IDC
 *          模式还是 MSI 模式建立 lmask 与转发路径。随后打开全局投递，
 *          创建覆盖 nr_irqs+1 个中断号的域，并打印连接方式摘要。
 *
 * @param[in] dev 匹配 "riscv,aplic" 的设备
 *
 * @return VMM_OK 表示成功；分配、读取属性、映射、转发建立或域创建
 *         失败时返回相应错误码
 */
static int aplic_probe(vmm_device_t *dev)
{
    vmm_device_tree_node_t *node = dev->of_node;
    struct aplic_priv *private;
    virtual_addr_t  base;
    physical_addr_t pa;
    int             rc;

    private = vmm_zalloc(sizeof(*private));

    if (!private) {
        return VMM_ERR_NOMEM;
    }

    dev->private = private;
    private->dev = dev;

    rc           = vmm_device_tree_read_u32(node, "riscv,num-sources", &private->nr_irqs);

    if (rc) {
        vmm_lerror(dev->name, "failed to get number of interrupt sources\n");
        goto free_priv;
    }

    rc = vmm_device_tree_request_regmap(node, &base, 0, "RISC-V APLIC");

    if (rc) {
        vmm_lerror(dev->name, "failed map registers\n");
        goto free_priv;
    }

    private->regs = (void *)base;

    /* Setup initial state APLIC interrupts */
    aplic_init_hw_irqs(private);

    /* Setup IDCs or MSIs based on parent interrupts in DT node */
    private->nr_idcs = vmm_device_tree_irq_count(node);

    if (private->nr_idcs) {
        rc = aplic_setup_lmask_idcs(private);
    } else {
        rc = aplic_setup_lmask_msis(private);
    }

    if (rc) {
        vmm_lerror(dev->name, "failed to setup lmask and %s\n", (private->nr_idcs) ? "idcs" : "msis");
        goto free_regmap;
    }

    /* Setup global config and interrupt delivery */
    aplic_init_hw_global(private);

    /* Add irq domain instance for the APLIC */
    private->irq_domain = vmm_host_irq_domain_add(node, -1, private->nr_irqs + 1, &aplic_irq_domain_ops, private);

    if (!private->irq_domain) {
        vmm_lerror(dev->name, "failed to add irq_domain\n");
        rc = VMM_ERR_NOMEM;
        goto free_regmap;
    }

    if (private->nr_idcs) {
        vmm_linfo(dev->name, "%d interrupts directly connected to %d CPUs\n", private->nr_irqs, private->nr_idcs);
    } else {
        pa = private->msicfg.base_ppn << APLIC_xMSICFGADDR_PPN_SHIFT;
        vmm_linfo(dev->name, "%d interrupts forwared to MSI base 0x%" PRIPADDR "\n", private->nr_irqs, pa);
    }

    return VMM_OK;

free_regmap:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t) private->regs, 0);
free_priv:
    vmm_free(private);
    return rc;
}

/**
 * @brief 卸载 RISC-V APLIC 实例
 *
 * @details 私有数据为空时返回 VMM_ERR_FAIL；否则移除 IRQ 域、释放
 *          寄存器映射与私有数据，并清空 dev->private。
 *
 * @param[in] dev 已绑定的设备
 *
 * @return VMM_OK 表示成功，VMM_ERR_FAIL 表示设备未初始化
 */
static int aplic_remove(vmm_device_t *dev)
{
    struct aplic_priv *private = dev->private;

    if (!private) {
        return VMM_ERR_FAIL;
    }

    vmm_host_irq_domain_remove(private->irq_domain);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t) private->regs, 0);
    vmm_free(private);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid aplic_devid_table[] = {
    {.compatible = "riscv,aplic"},
    {/* end of list */},
};

static vmm_driver_t aplic_driver = {
    .name        = "riscv_aplic",
    .match_table = aplic_devid_table,
    .probe       = aplic_probe,
    .remove      = aplic_remove,
};

/**
 * @brief 驱动模块初始化入口
 *
 * @details 向设备模型注册 aplic_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */
static int __init aplic_init(void)
{
    return vmm_device_driver_register_driver(&aplic_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit aplic_exit(void)
{
    vmm_device_driver_unregister_driver(&aplic_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
