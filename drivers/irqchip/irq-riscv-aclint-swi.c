/**
 * Copyright (c) 2021 Anup Patel.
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
 * @file irq-riscv-aclint-swi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V advanced core local interruptor driver
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-riscv-aclint-swi.c
 *
 * Copyright (C) 2021 Western Digital Corporation or its affiliates.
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
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <riscv_csr.h>
#include <riscv_encoding.h>

static DEFINE_PER_CPU(void *, aclint_swi_reg);
static struct vmm_host_irq_domain *aclint_swi_domain __read_mostly;

/**
 * @brief 软件中断域 mask/unmask 的占位回调（空实现）
 *
 * @details ACLINT 的软件中断只用于产生 IPI，无法单独屏蔽，故两个钩子共用本函数。
 *
 * @param[in] d 宿主中断描述符，未使用
 */
static void aclint_swi_dummy(vmm_host_irq_t *d) {}

/**
 * @brief 向目标 CPU 集合发送 ACLINT 软件中断（IPI）
 *
 * @details 遍历 mask 中的每个 CPU，取出该 CPU 在初始化时记录的
 *          per-CPU SWI 寄存器地址并写入 1，硬件随即在对应 HART 上
 *          产生软件中断。未在 mask 内或未初始化的 CPU 不会被访问。
 *
 * @param[in] d 主机中断描述符（本实现未使用）
 * @param[in] mask 需要接收 IPI 的 CPU 位图
 */
static void aclint_swi_raise(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    uint32_t cpu;
    void    *swi_reg;

    for_each_cpu(cpu, mask)
    {
        swi_reg = per_cpu(aclint_swi_reg, cpu);
        vmm_writel(1, swi_reg);
    }
}

static vmm_host_irq_chip_t aclint_swi_irqchip = {
    .name = "riscv-aclint-swi", .irq_mask = aclint_swi_dummy, .irq_unmask = aclint_swi_dummy, .irq_raise = aclint_swi_raise};

/**
 * @brief ACLINT 软件中断的顶层处理函数
 *
 * @details 先清除 sip 中的 SSIP 位以撤销中断源，再查找域中 0 号映射
 *          得到主机中断号，交给通用中断执行框架分发到已注册的处理
 *          函数。固定使用 0 号映射，因为该域只为 IPI 建立了一个映射。
 *
 * @param[in] irq 触发处理的 CPU 中断号（本实现未使用）
 * @param[in] dev 注册时传入的设备私有数据（未使用）
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t aclint_swi_handler(int irq, void *dev)
{
    int hirq;

    csr_clear(sip, SIP_SSIP);
    hirq = vmm_host_irq_domain_find_mapping(aclint_swi_domain, 0);
    vmm_host_generic_irq_exec(hirq);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief CPU 上线时注册软件中断处理函数
 *
 * @details 以 IRQ_S_SOFT（S 模式软件中断）为中断号注册处理函数，
 *          使每个上线的 CPU 都能接收 IPI。重复注册会在中断框架中
 *          产生共享中断条目。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 上线的 CPU 编号（未使用）
 *
 * @return vmm_host_irq_register 的返回值，VMM_OK 表示成功
 */
static int aclint_swi_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    /* Register irq handler for RISC-V ACLINT SWI */
    return vmm_host_irq_register(IRQ_S_SOFT, "riscv-aclint-swi", &aclint_swi_handler, NULL);
}

static vmm_cpu_hotplug_notify_t aclint_swi_cpu_hotplug = {
    .name    = "RISCV_ACLINT_SWI",
    .state   = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup = aclint_swi_startup,
};

/**
 * @brief 探测并注册 RISC-V ACLINT 软件中断控制器
 *
 * @details 映射 ACLINT SWI 寄存器后，逐条解析节点的中断描述，用父节点
 *          的 reg 属性取得 HART id，再与各 possible CPU 的硬件 id 比对，
 *          为匹配到的 CPU 记录其专属 SSWI 寄存器地址（基址 + 4*i）。
 *          域只在首次探测时创建：登记 0 号映射并标记为 per-CPU 与 IPI
 *          中断，最后注册 CPU 热插拔通知。
 *
 * @param[in] node 设备树中 "riscv,aclint-sswi" 节点
 *
 * @return VMM_OK 表示成功；寄存器映射失败、域创建或映射失败、
 *         热插拔注册失败时返回相应错误码
 *
 * @note 解析某条中断失败只记录日志并继续处理后续中断，不影响整体成功。
 */
static int __init aclint_swi_init(vmm_device_tree_node_t *node)
{
    int                                 hirq, rc;
    virtual_addr_t                      va;
    uint32_t                            i, cpu, nr_irqs, nr_cpus = 0;
    physical_addr_t                     hart_id, thart_id;
    struct vmm_device_tree_phandle_args oirq;

    /* Map ACLINT SWI registers */
    rc = vmm_device_tree_request_regmap(node, &va, 0, "RISC-V ACLINT SWI");

    if (rc) {
        vmm_lerror("aclint-swi", "%s: failed to map registers\n", node->name);
        return rc;
    }

    /* Update per-CPU ACLINT SWI base addresses */
    nr_irqs = vmm_device_tree_irq_count(node);

    for (i = 0; i < nr_irqs; i++) {
        rc = vmm_device_tree_irq_parse_one(node, i, &oirq);

        if (rc || !oirq.np || !oirq.np->parent || !oirq.args_count) {
            vmm_lerror("aclint-swi", "%s: failed to parse irq%d\n", node->name, i);
            continue;
        }

        rc = vmm_device_tree_regaddr(oirq.np->parent, &hart_id, 0);
        vmm_device_tree_dref_node(oirq.np);

        if (rc) {
            vmm_lerror("aclint-swi", "%s: failed to get hart_id for irq%d\n", node->name, i);
            continue;
        }

        for_each_possible_cpu(cpu)
        {
            vmm_smp_map_hwid(cpu, &thart_id);

            /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (thart_id != hart_id) {
                continue;
            }

            per_cpu(aclint_swi_reg, cpu) = (void *)(va + sizeof(uint32_t) * i);
            nr_cpus++;
            break;
        }
    }

    /* If ACLINT SWI domain already registered then skip */
    if (aclint_swi_domain) {
        goto done;
    }

    /* Register ACLINT_SWI domain */
    aclint_swi_domain = vmm_host_irq_domain_add(NULL, BITS_PER_LONG * 3, 1, &irq_domain_ops, NULL);

    if (!aclint_swi_domain) {
        vmm_lerror("aclint-swi", "%s: failed to add irq domain\n", node->name);
        vmm_device_tree_regunmap_release(node, va, 0);
        return VMM_ERR_NOMEM;
    }

    /* Setup ACLINT SWI domain interrupts */
    hirq = vmm_host_irq_domain_create_mapping(aclint_swi_domain, 0);

    if (hirq < 0) {
        vmm_lerror("aclint-swi", "%s: failed to create irq mapping\n", node->name);
        vmm_host_irq_domain_remove(aclint_swi_domain);
        aclint_swi_domain = NULL;
        vmm_device_tree_regunmap_release(node, va, 0);
        return hirq;
    }

    vmm_host_irq_mark_per_cpu(hirq);
    vmm_host_irq_mark_ipi(hirq);
    vmm_host_irq_set_chip(hirq, &aclint_swi_irqchip);
    vmm_host_irq_set_handler(hirq, vmm_handle_per_cpu_irq);

    /* Setup cpu_hotplug notifier */
    rc = vmm_cpu_hotplug_register(&aclint_swi_cpu_hotplug, TRUE);

    if (rc) {
        vmm_lerror("aclint-swi", "%s: failed to register cpu_hotplug\n", node->name);
        vmm_host_irq_domain_remove(aclint_swi_domain);
        aclint_swi_domain = NULL;
        vmm_device_tree_regunmap_release(node, va, 0);
        return rc;
    }

done:
    /* Announce the ACLINT SWI device */
    vmm_init_printf("aclint-swi: %s: providing IPIs for %d CPUs\n", node->name, nr_cpus);
    return VMM_OK;
}

VMM_HOST_IRQ_INIT_DECLARE(aclint_swi, "riscv,aclint-sswi", aclint_swi_init);
