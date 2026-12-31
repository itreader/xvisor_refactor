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
 * @file irq-riscv-intc.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V local intc driver
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-riscv-intc.c
 *
 * Copyright (C) 2012 Regents of the University of California
 * Copyright (C) 2017 SiFive
 *
 * The original code is licensed under the GPL.
 */

#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <cpu_hwcap.h>
#include <riscv_csr.h>
#include <riscv_encoding.h>

#define RISCV_IRQ_COUNT __riscv_xlen

static struct vmm_host_irq_domain *intc_domain __read_mostly;

/**
 * @brief 屏蔽指定 RISC-V 本机中断
 *
 * @details 按硬件中断号选择操作哪个 CSR：小于 BITS_PER_LONG 的号位落在
 *          CSR_SIE，其余落在 CSR_SIEH（高位寄存器），写 1 到对应位即清除
 *          该中断的使能位。调用者需保证 hw_irq_num 不超过域分配的范围。
 *
 * @param[in] d 主机中断描述符，使用其中的 hw_irq_num 字段
 */
static void riscv_irqchip_mask_irq(vmm_host_irq_t *d)
{
    if (d->hw_irq_num < BITS_PER_LONG) {
        csr_clear(CSR_SIE, BIT(d->hw_irq_num));
    } else {
        csr_clear(CSR_SIEH, BIT(d->hw_irq_num - BITS_PER_LONG));
    }
}

/**
 * @brief 使能（解除屏蔽）指定 RISC-V 本机中断
 *
 * @details 与屏蔽操作对称：小于 BITS_PER_LONG 的中断号置位 CSR_SIE，
 *          否则置位 CSR_SIEH 中偏移后的位。只修改单个位，不影响其他中断。
 *
 * @param[in] d 主机中断描述符，使用其中的 hw_irq_num 字段
 */
static void riscv_irqchip_unmask_irq(vmm_host_irq_t *d)
{
    if (d->hw_irq_num < BITS_PER_LONG) {
        csr_set(CSR_SIE, BIT(d->hw_irq_num));
    } else {
        csr_set(CSR_SIEH, BIT(d->hw_irq_num - BITS_PER_LONG));
    }
}

static vmm_host_irq_chip_t riscv_irqchip = {
    .name       = "riscv-intc",
    .irq_mask   = riscv_irqchip_mask_irq,
    .irq_unmask = riscv_irqchip_unmask_irq,
};

/**
 * @brief 在启用 AIA 扩展时获取当前待处理的中断号
 *
 * @details 读取 CSR_STOPI 的最高中断标识字段（右移 TOPI_IID_SHIFT），
 *          该值为 0 表示没有待处理中断。函数忽略传入的 cpu_irq_no 与
 *          prev_irq，因为 AIA 由硬件给出优先级最高的中断号。
 *
 * @param[in] cpu_irq_no 平台传入的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次已处理的中断号（本实现未使用）
 *
 * @return 待处理中断号；无中断时返回 UINT_MAX
 */
static uint32_t riscv_intc_aia_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    uint64_t topi = csr_read(CSR_STOPI);
    return (topi) ? topi >> TOPI_IID_SHIFT : UINT_MAX;
}

/**
 * @brief 在未启用 AIA 时推断当前中断号
 *
 * @details 无 AIA 时硬件不提供“最高优先级中断”寄存器，只能依赖平台
 *          传入的 cpu_irq_no：仅当它与上次处理的中断号不同且落在
 *          RISCV_IRQ_COUNT 范围内时，才认为出现了新的中断。
 *
 * @param[in] cpu_irq_no 平台给出的当前 CPU 中断号
 * @param[in] prev_irq 上一次已处理的中断号
 *
 * @return 有效的中断号；无新中断或越界时返回 UINT_MAX
 */
static uint32_t riscv_intc_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    if (cpu_irq_no != prev_irq) {
        return (cpu_irq_no < RISCV_IRQ_COUNT) ? cpu_irq_no : UINT_MAX;
    }

    return UINT_MAX;
}

static struct vmm_host_irq_domain_ops riscv_intc_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief CPU 上线时清空本机中断使能与挂起状态
 *
 * @details 作为 CPU 热插拔的 startup 回调，直接写 CSR 将 sie 与 sip
 *          清零，避免新上线的 CPU 继承到残留的中断状态。函数不使用
 *          回调参数。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 上线的 CPU 编号（未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int riscv_intc_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    /* Disable and clear all per-CPU interupts */
    csr_write(sie, 0UL);
    csr_write(sip, 0UL);

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t riscv_intc_cpu_hotplug = {
    .name    = "RISCV_INTC",
    .state   = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup = riscv_intc_startup,
};

/**
 * @brief 探测并注册 RISC-V 本机中断控制器
 *
 * @details 流程：由父节点解析 hart id；仅 boot HART 执行注册，其余
 *          HART 直接返回 VMM_OK（本机中断按 CPU 属性在各 CPU 上生效）。
 *          中断数量取 BITS_PER_LONG，若支持 SxAIA 且为 32 位则翻倍。
 *          随后建立 IRQ 域，为每个 RISCV_IRQ_COUNT 内的号建立映射并
 *          标记为 per-CPU 中断；注册 CPU 热插拔通知；最后按是否支持
 *          AIA 选择 active IRQ 回调。
 *
 * @param[in] node 设备树中 "riscv,cpu-intc" 节点
 *
 * @return VMM_OK 表示成功；hart id 解析失败或 IRQ 域创建失败时返回错误码
 *
 * @note 在非 boot HART 上返回 VMM_OK 而不做任何注册，属于预期行为。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init riscv_intc_init(vmm_device_tree_node_t *node)
{
    int      i, irq, rc;
    uint32_t nr_irqs, hart_id = 0;

    /* Get hart_id of associated HART */
    rc = riscv_node_to_hartid(node->parent, &hart_id);

    if (rc) {
        vmm_lerror("riscv-intc", "can't find hart_id of asociated HART\n");
        return rc;
    }

    /* Do nothing if associated HART is not boot HART */
    if (vmm_smp_processor_id() != hart_id) {
        return VMM_OK;
    }

    /* Determine number of IRQs */
    nr_irqs = BITS_PER_LONG;

    if (riscv_isa_extension_available(NULL, SxAIA) && BITS_PER_LONG == 32) {
        nr_irqs = nr_irqs * 2;
    }

    /* Register IRQ domain */
    intc_domain = vmm_host_irq_domain_add(node, 0, nr_irqs, &riscv_intc_ops, NULL);

    if (!intc_domain) {
        vmm_lerror("riscv-intc", "failed to add irq domain\n");
        return VMM_ERR_FAIL;
    }

    /* Create IRQ mappings */
    for (i = 0; i < RISCV_IRQ_COUNT; i++) {
        irq = vmm_host_irq_domain_create_mapping(intc_domain, i);

        if (irq < 0) {
            continue;
        }

        vmm_host_irq_mark_per_cpu(irq);
        vmm_host_irq_set_chip(irq, &riscv_irqchip);
        vmm_host_irq_set_handler(irq, vmm_handle_per_cpu_irq);
    }

    /* Register CPU hotplug notifier */
    rc = vmm_cpu_hotplug_register(&riscv_intc_cpu_hotplug, TRUE);

    if (rc) {
        vmm_lerror("riscv-intc", "failed to register cpu_hotplug\n");
        vmm_host_irq_domain_remove(intc_domain);
        intc_domain = NULL;
        return rc;
    }

    /* Register active IRQ callback */
    if (riscv_isa_extension_available(NULL, SxAIA)) {
        vmm_host_irq_set_active_callback(riscv_intc_aia_active_irq);
    } else {
        vmm_host_irq_set_active_callback(riscv_intc_active_irq);
    }

    /* Announce RISC-V INTC */
    vmm_init_printf("riscv-intc: registered %d local interrupts%s\n", nr_irqs, (riscv_isa_extension_available(NULL, SxAIA)) ? " with AIA" : "");
    return VMM_OK;
}

VMM_HOST_IRQ_INIT_DECLARE(riscvintc, "riscv,cpu-intc", riscv_intc_init);
