/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file irq-versatile-fpga.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Support for Versatile FPGA-based IRQ controllers
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-versatile-fpga.c
 *
 * The original code is licensed under the GPL.
 *
 * Support for Versatile FPGA-based IRQ controllers
 */

#include <libs/stringlib.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#define NR_IRQS          32
#define IRQ_STATUS       0x00
#define IRQ_RAW_STATUS   0x04
#define IRQ_ENABLE_SET   0x08
#define IRQ_ENABLE_CLEAR 0x0c
#define INT_SOFT_SET     0x10
#define INT_SOFT_CLEAR   0x14
#define FIQ_STATUS       0x20
#define FIQ_RAW_STATUS   0x24
#define FIQ_ENABLE       0x28
#define FIQ_ENABLE_SET   0x28
#define FIQ_ENABLE_CLEAR 0x2C
#define PICEN_STATUS     0x20
#define PICEN_SET        0x20
#define PCIEN_CLEAR      0x24

/**
 * @brief FPGA IRQ 控制器实例的数据容器
 *
 * @details 字段含义：domain 为该实例的 IRQ 域；node 为设备树节点；
 *          base 为寄存器虚拟基址；chip 为本实例的中断控制器回调；
 *          valid 为有效中断位掩码；used_irqs 为已建立映射的中断数量。
 */
struct fpga_irq_data {
    struct vmm_host_irq_domain *domain;
    vmm_device_tree_node_t     *node;
    void                       *base;
    vmm_host_irq_chip_t         chip;
    uint32_t                    valid;
    uint8_t                     used_irqs;
};

#ifndef CONFIG_VERSATILE_FPGA_IRQ_NR
#define CONFIG_VERSATILE_FPGA_IRQ_NR 4
#endif

/* we cannot allocate memory when the controllers are initially registered */
static struct fpga_irq_data fpga_irq_devices[CONFIG_VERSATILE_FPGA_IRQ_NR];
static int                  fpga_irq_id = 0;

/**
 * @brief 屏蔽单个 FPGA IRQ 控制器中断
 *
 * @details 由 chip_data 取得控制器实例，向 IRQ_ENABLE_CLEAR 写入该
 *          中断对应的位以清除使能。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 与 chip_data
 */
static void fpga_irq_mask(vmm_host_irq_t *d)
{
    struct fpga_irq_data *f    = vmm_host_irq_get_chip_data(d);
    uint32_t              mask = 1 << d->hw_irq_num;

    vmm_writel(mask, f->base + IRQ_ENABLE_CLEAR);
}

/**
 * @brief 使能单个 FPGA IRQ 控制器中断
 *
 * @details 向 IRQ_ENABLE_SET 写入该中断对应的位以置位使能。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 与 chip_data
 */
static void fpga_irq_unmask(vmm_host_irq_t *d)
{
    struct fpga_irq_data *f    = vmm_host_irq_get_chip_data(d);
    uint32_t              mask = 1 << d->hw_irq_num;

    vmm_writel(mask, f->base + IRQ_ENABLE_SET);
}

/**
 * @brief 在指定控制器实例上查找最低位的待处理中断
 *
 * @details 读 IRQ_STATUS，为 0 时直接返回 UINT_MAX；否则从 0 号位
 *          向上找到第一个置位，经 IRQ 域换算为主机中断号返回。只返回
 *          一个中断，其余挂起中断由后续再次进入时处理。
 *
 * @param[in] f FPGA IRQ 控制器实例
 *
 * @return 主机中断号；该实例无挂起中断时返回 UINT_MAX
 */
static uint32_t fpga_find_active_irq(struct fpga_irq_data *f)
{
    uint32_t ret = UINT_MAX;
    uint32_t hw_irq_num, int_status;

    int_status = vmm_readl(f->base + IRQ_STATUS);

    if (!int_status) {
        goto done;
    }

    for (hw_irq_num = 0; hw_irq_num < NR_IRQS; hw_irq_num++) {
        if (!(int_status & (1 << hw_irq_num))) {
            continue;
        }

        ret = vmm_host_irq_domain_find_mapping(f->domain, hw_irq_num);
        goto done;
    }

done:
    return ret;
}

/**
 * @brief 依次查询所有已注册控制器，返回第一个待处理中断
 *
 * @details 按注册顺序遍历 fpga_irq_devices 中前 fpga_irq_id 个实例，
 *          返回首个非 UINT_MAX 的结果。用于控制器直连 CPU（未级联到
 *          父中断控制器）的场景。
 *
 * @param[in] cpu_nr 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；所有实例均无挂起中断时返回 UINT_MAX
 */
static uint32_t fpga_active_irq(uint32_t cpu_nr, uint32_t prev_irq)
{
    uint32_t i, ret;

    for (i = 0; i < fpga_irq_id; i++) {
        ret = fpga_find_active_irq(&fpga_irq_devices[i]);

        if (ret != UINT_MAX) {
            return ret;
        }
    }

    return UINT_MAX;
}

/**
 * @brief 级联中断的父中断处理函数
 *
 * @details dev 即所属 fpga_irq_data；查出该实例当前最低位的待处理
 *          中断后交给通用中断执行框架分发。若查询结果为 UINT_MAX
 *          （伪中断），仍会以该值调用 exec，由框架判定忽略。
 *
 * @param[in] irq 父控制器上的中断号（本实现未使用）
 * @param[in] dev 注册时传入的 fpga_irq_data 指针
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t fpga_handle_cascade_irq(int irq, void *dev)
{
    vmm_host_generic_irq_exec(fpga_find_active_irq(dev));

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 把 FPGA 控制器挂到父中断号上
 *
 * @details 以 fpga_handle_cascade_irq 为处理函数、f 为私有数据，
 *          在 parent_irq 上注册。注册失败视为不可恢复的配置错误，
 *          直接 BUG()。
 *
 * @param[in] f FPGA IRQ 控制器实例
 * @param[in] name 注册到父控制器时使用的中断名
 * @param[in] parent_irq 父控制器上的中断号
 */
static void __init fpga_cascade_irq(struct fpga_irq_data *f, const char *name, uint32_t parent_irq)
{
    if (vmm_host_irq_register(parent_irq, name, fpga_handle_cascade_irq, f)) {
        BUG();
    }
}

static struct vmm_host_irq_domain_ops fpga_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief 注册一个 FPGA IRQ 控制器实例
 *
 * @details 实例数量受 CONFIG_VERSATILE_FPGA_IRQ_NR 限制，超限只打印
 *          提示并返回。创建 32 路中断域后填充 chip 回调（ack 与 mask
 *          共用 fpga_irq_mask），再按 parent_irq 是否为 UINT_MAX 决定
 *          是级联到父控制器还是注册全局 active IRQ 回调。最后只为
 *          valid 掩码中置位的中断建立映射，并统计 used_irqs。
 *
 * @param[in] base 控制器寄存器虚拟基址
 * @param[in] name 控制器名称，同时作为级联中断名
 * @param[in] irq_start IRQ 域的起始号
 * @param[in] parent_irq 父控制器中断号；UINT_MAX 表示直连 CPU
 * @param[in] valid 有效中断位掩码
 * @param[in] node 对应的设备树节点，可为 NULL
 */
void __init fpga_irq_init(void *base, const char *name, uint32_t irq_start, uint32_t parent_irq, uint32_t valid, vmm_device_tree_node_t *node)
{
    int                   hirq;
    uint32_t              hw_irq_num;
    struct fpga_irq_data *f;

    if (fpga_irq_id >= array_size(fpga_irq_devices)) {
        vmm_printf(
            "%s: too few FPGA IRQ controllers, "
            "increase CONFIG_VERSATILE_FPGA_IRQ_NR\n",
            __func__);
        return;
    }

    f         = &fpga_irq_devices[fpga_irq_id];

    f->domain = vmm_host_irq_domain_add(node, (int)irq_start, NR_IRQS, &fpga_ops, NULL);

    if (!f->domain) {
        vmm_printf("%s: failed to add vmm_host_irq_domain\n", __func__);
        return;
    }

    f->node            = node;
    f->base            = base;
    f->chip.name       = name;
    f->chip.irq_ack    = fpga_irq_mask;
    f->chip.irq_mask   = fpga_irq_mask;
    f->chip.irq_unmask = fpga_irq_unmask;
    f->valid           = valid;
    f->used_irqs       = 0;

    if (parent_irq != UINT_MAX) {
        fpga_cascade_irq(f, name, parent_irq);
    } else {
        vmm_host_irq_set_active_callback(fpga_active_irq);
    }

    /* This will allocate all valid descriptors in the linear case */
    for (hw_irq_num = 0; hw_irq_num < NR_IRQS; hw_irq_num++) {
        if (!(valid & (1 << hw_irq_num))) {
            continue;
        }

        hirq = vmm_host_irq_domain_create_mapping(f->domain, hw_irq_num);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &f->chip);
        vmm_host_irq_set_chip_data(hirq, f);
        vmm_host_irq_set_handler(hirq, vmm_handle_level_irq);

        f->used_irqs++;
    }

    fpga_irq_id++;
}

/**
 * @brief 探测并初始化 Versatile SIC 控制器
 *
 * @details 映射寄存器后读取可选的 irq_start、clear-mask、valid-mask
 *          属性（缺省为 0）；解析第 0 条中断作为级联父中断，解析不到
 *          时置为 UINT_MAX 表示直连 CPU。随后调用 fpga_irq_init 建立
 *          域与映射，按 clear_mask 清除 IRQ/FIQ 使能位，若存在
 *          "picen-mask" 属性则设置对应中断直通父控制器的使能位。
 *
 * @param[in] node 设备树中 "arm,versatile-sic" 节点
 *
 * @return 恒返回 0
 *
 * @note 寄存器映射失败时仅 WARN 而不返回错误，随后仍使用 base 访问
 *       寄存器；属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init fpga_init(vmm_device_tree_node_t *node)
{
    int            rc;
    virtual_addr_t base;
    uint32_t       clear_mask;
    uint32_t       valid_mask;
    uint32_t       picen_mask;
    uint32_t       irq_start;
    uint32_t       parent_irq;

    rc = vmm_device_tree_request_regmap(node, &base, 0, "Versatile SIC");
    WARN(rc, "unable to map fpga irq registers\n");

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    if (vmm_device_tree_read_u32(node, "clear-mask", &clear_mask)) {
        clear_mask = 0;
    }

    if (vmm_device_tree_read_u32(node, "valid-mask", &valid_mask)) {
        valid_mask = 0;
    }

    /* Some chips are cascaded from a parent IRQ */
    parent_irq = vmm_device_tree_irq_parse_map(node, 0);

    if (!parent_irq) {
        parent_irq = UINT_MAX;
    }

    fpga_irq_init((void *)base, "FPGA", irq_start, parent_irq, valid_mask, node);

    vmm_writel(clear_mask, (void *)base + IRQ_ENABLE_CLEAR);
    vmm_writel(clear_mask, (void *)base + FIQ_ENABLE_CLEAR);

    /* For VersatilePB, we have interrupts from 21 to 31 capable
     * of being routed directly to the parent interrupt controller
     * (i.e. VIC). This is controlled by setting PIC_ENABLEx.
     */
    if (!vmm_device_tree_read_u32(node, "picen-mask", &picen_mask)) {
        vmm_writel(picen_mask, (void *)base + PICEN_SET);
    }

    return 0;
}

VMM_HOST_IRQ_INIT_DECLARE(vfpga, "arm,versatile-sic", fpga_init);
