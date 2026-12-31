/**
 * Copyright (c) 2021 Western Digital Corporation or its affiliates.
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
 * @file cpu_sbi_ipi.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 基于 SBI 的处理器间中断（IPI）驱动
 *
 * @details 通过 SBI IPI 扩展向其他 HART 发送核间中断，并注册主机 IRQ
 *          domain、每 CPU 的软件中断处理函数以及 CPU 热插拔回调，使
 *          Xvisor 的通用 IPI 框架可以复用底层 SBI 实现。
 */

#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <cpu_sbi.h>
#include <riscv_csr.h>
#include <riscv_encoding.h>
#include <riscv_sbi.h>

/** @brief SBI IPI 使用的主机 IRQ domain */
static struct vmm_host_irq_domain *sbi_ipi_domain;

/**
 * @brief SBI IPI 中断芯片的空实现
 *
 * @param d 主机中断描述符（当前未使用）
 */
static void sbi_ipi_dummy(vmm_host_irq_t *d) {}

/**
 * @brief 向指定 CPU 掩码发送 SBI IPI
 *
 * @param d 主机中断描述符（当前未使用）
 * @param mask 目标 CPU 掩码
 *
 * @details 先把逻辑 CPU 掩码转换为 HART 掩码，再调用 SBI IPI 扩展
 *          发送核间中断。
 */
static void sbi_ipi_raise(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    vmm_cpumask_t tmask;

    sbi_cpumask_to_hartmask(mask, &tmask);
    sbi_send_ipi(vmm_cpumask_bits(&tmask));
}

/** @brief SBI IPI 中断芯片操作集 */
static vmm_host_irq_chip_t sbi_ipi_irqchip = {
    .name = "riscv-sbi-ipi", .irq_mask = sbi_ipi_dummy, .irq_unmask = sbi_ipi_dummy, .irq_raise = sbi_ipi_raise};

/**
 * @brief 处理 SBI IPI 中断
 *
 * @param irq 主机中断号（当前未使用）
 * @param dev 中断处理私有数据（当前未使用）
 * @return 恒返回 VMM_IRQ_HANDLED
 *
 * @details 清除 SIP 中的软件中断挂起位，然后查找 IPI domain 中映射的
 *          主机中断并执行其通用中断处理流程。
 */
static vmm_irq_return_t sbi_ipi_handler(int irq, void *dev)
{
    int hirq;

    csr_clear(sip, SIP_SSIP);
    hirq = vmm_host_irq_domain_find_mapping(sbi_ipi_domain, 0);
    vmm_host_generic_irq_exec(hirq);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief CPU 上线时注册 SBI IPI 中断处理函数
 *
 * @param cpu_hotplug CPU 热插拔通知器（当前未使用）
 * @param cpu 上线的 CPU 逻辑编号（当前未使用）
 * @return 成功返回 VMM_OK，失败返回注册中断时的错误码
 */
static int sbi_ipi_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    /* 为 RISC-V SBI IPI 注册中断处理函数 */
    return vmm_host_irq_register(IRQ_S_SOFT, "riscv-sbi-ipi", &sbi_ipi_handler, NULL);
}

/** @brief SBI IPI 的 CPU 热插拔通知器 */
static vmm_cpu_hotplug_notify_t sbi_ipi_cpu_hotplug = {
    .name    = "RISCV_SBI_IPI",
    .state   = VMM_CPU_HOTPLUG_STATE_SMP_SYNC_IPI,
    .startup = sbi_ipi_startup,
};

/**
 * @brief 初始化基于 SBI 的 IPI 驱动
 *
 * @return 成功返回 VMM_OK，失败返回相应的错误码
 *
 * @details 若系统中已存在 IPI，则直接返回；否则创建 IPI domain 和
 *          中断映射，配置中断芯片与处理函数，并注册 CPU 热插拔
 *          回调。
 */
int __init sbi_ipi_init(void)
{
    int      rc, hirq;
    uint32_t ipi_irq;

    /* 若 IPI 已注册则直接返回 */
    rc = vmm_host_irq_find(0, VMM_IRQ_STATE_IPI | VMM_IRQ_STATE_PER_CPU, &ipi_irq);

    if (!rc) {
        return VMM_OK;
    }

    /* 注册 IPI domain */
    sbi_ipi_domain = vmm_host_irq_domain_add(NULL, BITS_PER_LONG * 2, 1, &irq_domain_ops, NULL);

    if (!sbi_ipi_domain) {
        vmm_lerror("riscv-sbi-ipi", "failed to add irq domain\n");
        return VMM_ERR_NOMEM;
    }

    /* 建立 IPI domain 的中断映射 */
    hirq = vmm_host_irq_domain_create_mapping(sbi_ipi_domain, 0);

    if (hirq < 0) {
        vmm_lerror("riscv-sbi-ipi", "failed to create irq mapping\n");
        vmm_host_irq_domain_remove(sbi_ipi_domain);
        sbi_ipi_domain = NULL;
        return hirq;
    }

    vmm_host_irq_mark_per_cpu(hirq);
    vmm_host_irq_mark_ipi(hirq);
    vmm_host_irq_set_chip(hirq, &sbi_ipi_irqchip);
    vmm_host_irq_set_handler(hirq, vmm_handle_per_cpu_irq);

    /* 注册 CPU 热插拔通知器 */
    rc = vmm_cpu_hotplug_register(&sbi_ipi_cpu_hotplug, TRUE);

    if (rc != 0) {
        vmm_lerror("riscv-sbi-ipi", "failed to register cpu_hotplug\n");
        vmm_host_irq_domain_remove(sbi_ipi_domain);
        sbi_ipi_domain = NULL;
        return rc;
    }

    /* 宣告 SBI IPI 支持已就绪 */
    vmm_init_printf("riscv-sbi-ipi: registered IPI domain\n");
    return VMM_OK;
}
