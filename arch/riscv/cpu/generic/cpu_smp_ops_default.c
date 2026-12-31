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
 * @file cpu_smp_ops_default.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 默认 SMP 启动操作
 *
 * @details 通过“pen release”标志完成从处理器的唤醒：主处理器写入目标
 *          HART ID，从处理器轮询该标志并跳转到启动流程，启动完成后
 *          再将其恢复为 HARTID_INVALID。
 */

#include <arch_barrier.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>

#include <cpu_smp_ops.h>

/**
 * @brief 初始化默认 SMP 操作
 */
static void __init smp_default_ops_init(void)
{
    /* 当前无需执行任何操作。 */
}

/**
 * @brief 使用默认方式初始化指定 CPU
 *
 * @param node 设备树中描述该 CPU 的节点（当前未使用）
 * @param cpu CPU 逻辑编号（当前未使用）
 * @return 恒返回 VMM_OK
 */
static int __init smp_default_cpu_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    /* 当前无需执行任何操作。 */
    return VMM_OK;
}

/**
 * @brief 使用默认方式准备指定 CPU 的启动
 *
 * @param cpu CPU 逻辑编号（当前未使用）
 * @return 恒返回 VMM_OK
 */
static int __init smp_default_cpu_prepare(uint32_t cpu)
{
    /* 当前无需执行任何操作。 */
    return VMM_OK;
}

/**
 * @brief 使用默认方式启动指定 CPU
 *
 * @param cpu CPU 逻辑编号
 * @return 启动成功返回 VMM_OK，从处理器未响应时返回 VMM_ERR_NOSYS
 */
static int __init smp_default_cpu_boot(uint32_t cpu)
{
    /* 更新 pen release 标志，唤醒目标 HART。 */
    smp_write_pen_release(smp_logical_map(cpu));

    /* 等待一段时间，给从处理器留出启动时间。 */
    vmm_udelay(100000);

    /* 检查 pen 标志是否已被从处理器清除。 */
    if (smp_read_pen_release() != HARTID_INVALID) {
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

/**
 * @brief 从处理器完成启动后的收尾操作
 *
 * @details 将 pen release 标志恢复为 HARTID_INVALID，通知主处理器
 *          从处理器已经离开等待循环。
 */
static void __cpuinit smp_default_cpu_postboot(void)
{
    /* 通知主处理器：从处理器已经退出 pen 等待。 */
    smp_write_pen_release(HARTID_INVALID);
}

/** @brief RISC-V 默认 SMP 操作集 */
struct smp_operations smp_default_ops = {
    .name         = "default",
    .ops_init     = smp_default_ops_init,
    .cpu_init     = smp_default_cpu_init,
    .cpu_prepare  = smp_default_cpu_prepare,
    .cpu_boot     = smp_default_cpu_boot,
    .cpu_postboot = smp_default_cpu_postboot,
};
