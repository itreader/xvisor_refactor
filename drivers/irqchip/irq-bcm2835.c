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
 * @file irq-bcm2835.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief BCM2835/BCM2836 SOC intc driver
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-bcm2835.c
 *
 * The original code is licensed under the GPL.
 *
 * Copyright 2010 Broadcom
 * Copyright 2012 Simon Arlott, Chris Boot, Stephen Warren
 *
 * Quirk 1: Shortcut interrupts don't set the bank 1/2 register pending bits
 *
 * If an interrupt fires on bank 1 that isn't in the shortcuts list, bit 8
 * on bank 0 is set to signify that an interrupt in bank 1 has fired, and
 * to look in the bank 1 status register for more information.
 *
 * If an interrupt fires on bank 1 that _is_ in the shortcuts list, its
 * shortcut bit in bank 0 is set as well as its interrupt bit in the bank 1
 * status register, but bank 0 bit 8 is _not_ set.
 *
 * Quirk 2: You can't mask the register 1/2 pending interrupts
 *
 * In a proper cascaded interrupt controller, the interrupt lines with
 * cascaded interrupt controllers on them are just normal interrupt lines.
 * You can mask the interrupts and get on with things. With this controller
 * you can't do that.
 *
 * Quirk 3: The shortcut interrupts can't be (un)masked in bank 0
 *
 * Those interrupts that have shortcuts can only be masked/unmasked in
 * their respective banks' enable/disable registers. Doing so in the bank 0
 * enable/disable registers has no effect.
 *
 * The FIQ control register:
 *  Bits 0-6: IRQ (index in order of interrupts from banks 1, 2, then 0)
 *  Bit    7: Enable FIQ generation
 *  Bits  8+: Unused
 *
 * An interrupt must be disabled before configuring it for FIQ generation
 * otherwise both handlers will fire at the same time!
 */

#include <libs/bitops.h>
#include <vmm_compiler.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

/* Put the bank and irq (32 bits) into the hw_irq_num */
#define MAKE_HWIRQ(b, n) (((b) << 5) | (n))
#define HWIRQ_BANK(i)    ((i) >> 5)
#define HWIRQ_BIT(i)     (1UL << ((i) & 0x1f))

#define NR_IRQS_BANK0    8
#define BANK0_HWIRQ_MASK 0xff
/* Shortcuts can't be disabled so any unknown new ones need to be masked */
#define SHORTCUT1_MASK   0x00007c00
#define SHORTCUT2_MASK   0x001f8000
#define SHORTCUT_SHIFT   10
#define BANK1_HWIRQ      BIT(8)
#define BANK2_HWIRQ      BIT(9)
#define BANK0_VALID_MASK (BANK0_HWIRQ_MASK | BANK1_HWIRQ | BANK2_HWIRQ | SHORTCUT1_MASK | SHORTCUT2_MASK)

#define REG_FIQ_CONTROL  0x0c

#define NR_BANKS         3
#define IRQS_PER_BANK    32
#define NR_IRQS          (NR_BANKS * IRQS_PER_BANK)

static int reg_pending[] __initconst = {0x00, 0x04, 0x08};
static int reg_enable[] __initconst  = {0x18, 0x10, 0x14};
static int reg_disable[] __initconst = {0x24, 0x1c, 0x20};
static int bank_irqs[] __initconst   = {8, 32, 32};

static const int shortcuts[]         = {
    7,  9,  10, 18, 19,    /* Bank 1 */
    21, 22, 23, 24, 25, 30 /* Bank 2 */
};

struct armctrl_ic {
    uint32_t                    parent_irq;
    struct vmm_host_irq_domain *domain;
    virtual_addr_t              base_va;
    void                       *base;
    void                       *pending[NR_BANKS];
    void                       *enable[NR_BANKS];
    void                       *disable[NR_BANKS];
    int                         irqs[NR_BANKS];
};

static struct armctrl_ic intc __read_mostly;

/**
 * @brief 屏蔽 BCM283x 中断控制器的一个中断
 *
 * @details 硬件中断号高 5 位是 bank 号，低 5 位是 bank 内位号；据此
 *          选取该 bank 的 disable 寄存器并写入对应位。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm283x_intc_irq_mask(vmm_host_irq_t *d)
{
    vmm_writel(HWIRQ_BIT(d->hw_irq_num), intc.disable[HWIRQ_BANK(d->hw_irq_num)]);
}

/**
 * @brief 使能 BCM283x 中断控制器的一个中断
 *
 * @details 按 bank 号选取 enable 寄存器，写入该中断对应的位。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm283x_intc_irq_unmask(vmm_host_irq_t *d)
{
    vmm_writel(HWIRQ_BIT(d->hw_irq_num), intc.enable[HWIRQ_BANK(d->hw_irq_num)]);
}

static vmm_host_irq_chip_t bcm283x_intc_chip = {
    .name       = "INTC",
    .irq_mask   = bcm283x_intc_irq_mask,
    .irq_unmask = bcm283x_intc_irq_unmask,
};

/**
 * @brief 解析 BCM283x 中断控制器当前待处理的中断
 *
 * @details 先读 bank0 挂起寄存器：若其低 8 位有效则直接取最低位为
 *          bank0 中断；否则依次判断 shortcut1/shortcut2 掩码，通过
 *          shortcuts 表把快捷位映射回 bank1/bank2 的真实位号；再否则
 *          由 bank0 的第 8/9 位得知 bank1/bank2 有中断，读取对应 bank
 *          挂起寄存器取最低位。若出现无法识别的置位则 BUG()。
 *
 * @param[in] cpu_irq_no 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；无挂起中断时返回 UINT_MAX 对应的查询结果
 *
 * @note 无挂起时仍会以 UINT_MAX 调用域查询，依赖域层原样返回。
 */
static uint32_t bcm283x_intc_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    register uint32_t stat, hw_irq_num;

    if ((stat = vmm_readl(intc.pending[0]))) {
        if (stat & BANK0_HWIRQ_MASK) {
            stat       = stat & BANK0_HWIRQ_MASK;
            hw_irq_num = MAKE_HWIRQ(0, ffs(stat) - 1);
        } else if (stat & SHORTCUT1_MASK) {
            stat       = (stat & SHORTCUT1_MASK) >> SHORTCUT_SHIFT;
            hw_irq_num = MAKE_HWIRQ(1, shortcuts[ffs(stat) - 1]);
        } else if (stat & SHORTCUT2_MASK) {
            stat       = (stat & SHORTCUT2_MASK) >> SHORTCUT_SHIFT;
            hw_irq_num = MAKE_HWIRQ(2, shortcuts[ffs(stat) - 1]);
        } else if (stat & BANK1_HWIRQ) {
            stat       = vmm_readl(intc.pending[1]);
            hw_irq_num = MAKE_HWIRQ(1, ffs(stat) - 1);
        } else if (stat & BANK2_HWIRQ) {
            stat       = vmm_readl(intc.pending[2]);
            hw_irq_num = MAKE_HWIRQ(2, ffs(stat) - 1);
        } else {
            BUG();
        }
    } else {
        hw_irq_num = UINT_MAX;
    }

    return vmm_host_irq_domain_find_mapping(intc.domain, hw_irq_num);
}

/**
 * @brief BCM2836 本地中断级联处理函数
 *
 * @details 父控制器中断到来后，调用 active IRQ 解析出实际中断号并
 *          交给通用中断执行框架分发。
 *
 * @param[in] irq 父控制器上的中断号（本实现未使用）
 * @param[in] dev 注册时传入的私有数据（未使用）
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t bcm2836_intc_cascade_irq(int irq, void *dev)
{
    vmm_host_generic_irq_exec(bcm283x_intc_active_irq(0, 0));

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 解析设备树中断描述（两单元格式）
 *
 * @details 要求 intsize 为 2，第一个单元为 bank 号（0..2），第二个
 *          为 bank 内位号；bank0 只有 8 个有效中断（低 8 位），因此
 *          bank 0 的位号上限为 NR_IRQS_BANK0。任何校验失败都通过
 *          WARN_ON 记录并返回 VMM_ERR_INVALID。成功后把 bank 与位号
 *          拼成硬件中断号，类型置为 VMM_IRQ_TYPE_NONE。
 *
 * @param[in] d 目标 IRQ 域（未使用）
 * @param[in] ctrlr 中断控制器节点（未使用）
 * @param[in] intspec 中断描述数组
 * @param[in] intsize 描述单元个数
 * @param[out] out_hw_irq 计算出的硬件中断号
 * @param[out] out_type 中断触发类型
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示描述非法
 */
static int bcm283x_intc_xlate(
    struct vmm_host_irq_domain *d, vmm_device_tree_node_t *ctrlr, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq, uint32_t *out_type)
{
    if (WARN_ON(intsize != 2)) {
        return VMM_ERR_INVALID;
    }

    if (WARN_ON(intspec[0] >= NR_BANKS)) {
        return VMM_ERR_INVALID;
    }

    if (WARN_ON(intspec[1] >= IRQS_PER_BANK)) {
        return VMM_ERR_INVALID;
    }

    if (WARN_ON(intspec[0] == 0 && intspec[1] >= NR_IRQS_BANK0)) {
        return VMM_ERR_INVALID;
    }

    *out_hw_irq = MAKE_HWIRQ(intspec[0], intspec[1]);
    *out_type   = VMM_IRQ_TYPE_NONE;

    return 0;
}

static struct vmm_host_irq_domain_ops bcm283x_intc_ops = {
    .xlate = bcm283x_intc_xlate,
};

/**
 * @brief 初始化 BCM283x 中断控制器
 *
 * @details 解析第 0 条中断作为父中断（解析不到时置 UINT_MAX 表示
 *          直连 CPU），读取可选 "irq_start" 作为域起始号并创建 96 路
 *          中断域；映射寄存器后按 bank 表设置各 bank 的挂起/使能/禁用
 *          寄存器指针与中断数量，并为每个有效中断建立映射，统一绑定
 *          bcm283x_intc_chip 与电平中断处理。最后根据是否存在父中断
 *          选择级联注册或全局 active IRQ 回调。
 *
 * @param[in] node 设备树中断控制器节点
 * @param[in] is_bcm2836 是否为 BCM2836 版本（本实现未使用）
 *
 * @return 0 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射失败
 *         返回该错误码并回滚已创建的域
 */
static int __init bcm283x_intc_init(vmm_device_tree_node_t *node, bool is_bcm2836)
{
    int      rc, irq;
    uint32_t b, i = 0, irq_start = 0;

    intc.parent_irq = vmm_device_tree_irq_parse_map(node, 0);

    if (!intc.parent_irq) {
        intc.parent_irq = UINT_MAX;
    }

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    intc.domain = vmm_host_irq_domain_add(node, (int)irq_start, NR_IRQS, &bcm283x_intc_ops, NULL);

    if (!intc.domain) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_request_regmap(node, &intc.base_va, 0, "BCM2835 INTC");

    if (rc) {
        vmm_host_irq_domain_remove(intc.domain);
        return rc;
    }

    intc.base = (void *)intc.base_va;

    for (b = 0; b < NR_BANKS; b++) {
        intc.pending[b] = intc.base + reg_pending[b];
        intc.enable[b]  = intc.base + reg_enable[b];
        intc.disable[b] = intc.base + reg_disable[b];
        intc.irqs[b]    = bank_irqs[b];

        for (i = 0; i < intc.irqs[b]; i++) {
            irq = vmm_host_irq_domain_create_mapping(intc.domain, MAKE_HWIRQ(b, i));
            BUG_ON(irq < 0);
            vmm_host_irq_set_chip(irq, &bcm283x_intc_chip);
            vmm_host_irq_set_handler(irq, vmm_handle_level_irq);
        }
    }

    if (intc.parent_irq != UINT_MAX) {
        if (vmm_host_irq_register(intc.parent_irq, "BCM2836 INTC", bcm2836_intc_cascade_irq, &intc)) {
            BUG();
        }
    } else {
        vmm_host_irq_set_active_callback(bcm283x_intc_active_irq);
    }

    return 0;
}

/**
 * @brief BCM2835 中断控制器探测入口
 *
 * @details 以 is_bcm2836 为 FALSE 调用 bcm283x_intc_init。
 *
 * @param[in] node "brcm,bcm2835-armctrl-ic" 节点
 *
 * @return 同 bcm283x_intc_init 的返回值
 */
static int __init bcm2835_intc_init(vmm_device_tree_node_t *node)
{
    return bcm283x_intc_init(node, FALSE);
}

VMM_HOST_IRQ_INIT_DECLARE(bcm2835intc, "brcm,bcm2835-armctrl-ic", bcm2835_intc_init);

/**
 * @brief BCM2836 中断控制器探测入口
 *
 * @details 以 is_bcm2836 为 TRUE 调用 bcm283x_intc_init。
 *
 * @param[in] node "brcm,bcm2836-armctrl-ic" 节点
 *
 * @return 同 bcm283x_intc_init 的返回值
 */
static int __init bcm2836_intc_init(vmm_device_tree_node_t *node)
{
    return bcm283x_intc_init(node, TRUE);
}

VMM_HOST_IRQ_INIT_DECLARE(bcm2836intc, "brcm,bcm2836-armctrl-ic", bcm2836_intc_init);
