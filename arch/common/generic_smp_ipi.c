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
 * @file generic_smp_ipi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic IPI implementation
 */

#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_types.h>

static bool     smp_ipi_available = FALSE;
static uint32_t smp_ipi_irq       = 0;

/**
 * @brief 宿主 IPI 中断处理函数
 *
 * @param irq_no 触发的宿主中断号（未使用）
 * @param dev 注册中断时传入的设备数据（未使用）
 * @return 始终返回 VMM_IRQ_HANDLED，表示中断已被处理
 *
 * @details 仅负责转交核心层 vmm_smp_ipi_exec() 执行已排队的 IPI 回调。
 */
static vmm_irq_return_t smp_ipi_handler(int irq_no, void *dev)
{
    /* Call core code to handle IPI */
    vmm_smp_ipi_exec();

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 向目标 CPU 集合触发 IPI
 *
 * @param dest 目标 CPU 掩码
 *
 * @details 宿主未提供 IPI（smp_ipi_available 为 FALSE）时不做任何操作。
 */
void arch_smp_ipi_trigger(const vmm_cpumask_t *dest)
{
    /* Raise IPI to other cores */
    if (smp_ipi_available) {
        vmm_host_irq_raise(smp_ipi_irq, dest);
    }
}

/**
 * @brief 初始化本 CPU 的 IPI 支持
 *
 * @return 成功或未找到 IPI 中断时返回 VMM_OK；中断注册失败返回对应错误码
 *
 * @details 查找同时标记为 per-CPU 与 IPI 的宿主中断并注册处理函数；
 *          宿主不存在此类中断时清空状态并视为成功（单核或无 IPI 场景）。
 */
int __cpuinit arch_smp_ipi_init(void)
{
    int rc;

    /* Find host irq which is marked as per-CPU and IPI */
    rc = vmm_host_irq_find(0, VMM_IRQ_STATE_IPI | VMM_IRQ_STATE_PER_CPU, &smp_ipi_irq);

    if (rc) {
        /* If no IPI found then we don't have IPIs
         * on underlying host hence do nothing.
         */
        smp_ipi_available = FALSE;
        smp_ipi_irq       = 0;
        return VMM_OK;
    }

    /* Register IPI interrupt handler */
    rc = vmm_host_irq_register(smp_ipi_irq, "IPI", &smp_ipi_handler, NULL);

    if (rc) {
        return rc;
    }

    /* We are all set for IPIs so mark this. */
    smp_ipi_available = TRUE;

    return VMM_OK;
}
