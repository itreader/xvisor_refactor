/**
 * Copyright (c) 2014 Jean-Christophe Dubois.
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
 * @file smp_psci.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief PSCI CPU management support
 *
 * Adapted from arch/arm/kernel/psci.c
 *
 * Copyright (C) 2012 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 */

#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>

#include <arm_psci.h>
#include <smp_ops.h>

/**
 * @brief PSCI SMP 操作集初始化
 *
 * @details PSCI 由固件提供，无需额外初始化，空实现。
 */
static void __init psci_smp_ops_init(void)
{
    /* Nothing to do here. */
}

/**
 * @brief 针对 CPU 设备树节点读取 PSCI 启动所需数据
 *
 * @param node CPU 设备树节点（未使用）
 * @param cpu 逻辑 CPU 编号（未使用）
 * @return 始终返回 VMM_OK
 */
static int __init psci_smp_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    /* Nothing to do here. */
    return VMM_OK;
}

/**
 * @brief CPU 启动前的早期一次性准备
 *
 * @param cpu 逻辑 CPU 编号（未使用）
 * @return 始终返回 VMM_OK
 */
static int __init psci_smp_prepare(uint32_t cpu)
{
    /* Nothing to do here. */
    return VMM_OK;
}

extern uint8_t _start_secondary_nopen;

/**
 * @brief 通过 PSCI CPU_ON 调用启动指定的次级 CPU
 *
 * @param cpu 待启动的逻辑 CPU 编号
 * @return 成功返回 psci_cpu_on 的结果；获取入口物理地址失败时返回其错误码
 *
 * @details 先取次级核启动代码 _start_secondary_nopen 的物理地址作为入口点，
 *          再以逻辑 CPU 对应的硬件 ID（smp_logical_map）调用 psci_cpu_on。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static int __init psci_smp_boot(uint32_t cpu)
{
    int             rc;
    physical_addr_t _start_secondary_pa;

    /* Get physical address secondary startup code */
    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)&_start_secondary_nopen, &_start_secondary_pa);

    if (rc) {
        vmm_printf("%s: failed to get phys addr for entry point\n", __func__);
        return rc;
    }

    return psci_cpu_on(smp_logical_map(cpu), _start_secondary_pa);
}

static struct smp_operations psci_smp_ops = {
    .name        = "psci",
    .ops_init    = psci_smp_ops_init,
    .cpu_init    = psci_smp_init,
    .cpu_prepare = psci_smp_prepare,
    .cpu_boot    = psci_smp_boot,
};
SMP_OPS_DECLARE(psci_smp, &psci_smp_ops);
