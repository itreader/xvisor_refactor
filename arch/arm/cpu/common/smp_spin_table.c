/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file smp_spin_table.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Spin Table SMP operations
 *
 * Adapted from linux/arch/arm64/kernel/smp_spin_table.c
 *
 * Copyright (C) 2013 ARM Ltd.
 *
 * The original source is licensed under GPL.
 */

#include <arch_barrier.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>

#include <cpu_defines.h>
#include <smp_ops.h>

static physical_addr_t clear_addr[CONFIG_CPU_COUNT];
static physical_addr_t release_addr[CONFIG_CPU_COUNT];

/**
 * @brief spin-table 启动方式的 SMP 操作集初始化
 *
 * @details 当前为空实现：spin-table 的 release/clear 地址在 CPU 初始化阶段
 *          按设备树逐个解析，无需全局预初始化。
 */
static void __init smp_spin_table_ops_init(void)
{
    /* For now nothing to do here. */
}

/**
 * @brief 从设备树读取 spin-table 所需的 release/clear 地址
 *
 * @param node 待启动 CPU 的设备树节点
 * @param cpu 该 CPU 的逻辑编号，用于索引 clear_addr[] 与 release_addr[]
 * @return 总是返回 VMM_OK（属性读取失败不会作为错误返回）
 *
 * @details 依次解析 "cpu-release-addr" 与 "cpu-clear-addr" 属性；属性缺失或
 *          读取失败时把对应地址记为 0，后续启动步骤会跳过对它的写操作。
 */
static int __init smp_spin_table_cpu_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    int             rc;
    physical_addr_t pa;

    /* Map release address */
    rc = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_CPU_RELEASE_ADDR_ATTR_NAME, &pa);

    if (rc) {
        release_addr[cpu] = 0x0;
    } else {
        release_addr[cpu] = pa;
    }

    /* Map clear address */
    rc = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_CPU_CLEAR_ADDR_ATTR_NAME, &pa);

    if (rc) {
        clear_addr[cpu] = 0x0;
    } else {
        clear_addr[cpu] = pa;
    }

    return VMM_OK;
}

extern uint8_t _start_secondary;

/**
 * @brief 启动前一次性准备：写入二级 CPU 的入口地址并唤醒它
 *
 * @param cpu 待启动 CPU 的逻辑编号
 * @return 二级启动代码物理地址转换失败时返回该错误码，否则返回 VMM_OK
 *
 * @details 先取 _start_secondary 的物理地址；若 clear_addr[cpu] 非 0 则先写
 *          全 1 以抢占该地址（避免其它启动器同时操作），再向
 *          release_addr[cpu] 写入入口物理地址。ARM64 用 sev 指令唤醒自旋等待
 *          的从 CPU；AArch32 则通过向目标 CPU 发送 IPI 使其退出 wfe/wfi。
 */
static int __init smp_spin_table_cpu_prepare(uint32_t cpu)
{
    int rc;
#ifdef CONFIG_ARM64
    uint64_t val = 0;
#else
    uint32_t val = 0;
#endif
    physical_addr_t _start_secondary_pa;
#ifndef CONFIG_ARM64
    const vmm_cpumask_t *mask = get_cpu_mask(cpu);
#endif

    /* Get physical address secondary startup code */
    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)&_start_secondary, &_start_secondary_pa);

    if (rc) {
        return rc;
    }

    /* Write to clear address */
    if (clear_addr[cpu]) {
        arch_wmb();
        val = ~0x0;
        vmm_host_memory_write(clear_addr[cpu], &val, sizeof(val), FALSE);
    }

    /* Write to release address */
    if (release_addr[cpu]) {
        arch_wmb();
        val = _start_secondary_pa;
        vmm_host_memory_write(release_addr[cpu], &val, sizeof(val), FALSE);
    }

#ifdef CONFIG_ARM64
    /* Send an event to wake up the secondary CPU. */
    asm volatile("sev");
#else
    /* Wakeup target cpu from wfe/wfi by sending an IPI */
    vmm_host_irq_raise(0, mask);
#endif

    return VMM_OK;
}

/**
 * @brief 通过 pen_release 标志把 CPU 引导进入运行状态
 *
 * @param cpu 待启动 CPU 的逻辑编号，经 smp_logical_map() 换取其硬件 ID
 * @return 启动成功返回 VMM_OK；从 CPU 未在超时前把 pen_release 置回
 *         MPIDR_INVALID 时返回 VMM_ERR_NOSYS
 *
 * @details 写入 pen_release 后执行 sev 唤醒从 CPU，再延时 100ms 等待其认领；
 *          pen_release 由从 CPU 在 cpu_postboot 中清除，因此非空即表示启动失败。
 */
static int __init smp_spin_table_cpu_boot(uint32_t cpu)
{
    /* Update the pen release flag. */
    smp_write_pen_release(smp_logical_map(cpu));

    /* Send an event to wake up the secondary CPU. */
    asm volatile("sev");

    /* Wait for some-time */
    vmm_udelay(100000);

    /* Check pen value */
    if (smp_read_pen_release() != MPIDR_INVALID) {
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

/**
 * @brief 从 CPU 启动后的 spin-table 收尾处理
 *
 * @details 把 pen_release 写为 MPIDR_INVALID，告知主 CPU 本 CPU 已离开
 *          pen（启动等待点），主 CPU 据此判定启动成功。
 */
static void __cpuinit smp_spin_table_cpu_postboot(void)
{
    /* Let the primary processor know we're out of the pen. */
    smp_write_pen_release(MPIDR_INVALID);
}

static struct smp_operations smp_spin_table_ops = {
    .name         = "spin-table",
    .ops_init     = smp_spin_table_ops_init,
    .cpu_init     = smp_spin_table_cpu_init,
    .cpu_prepare  = smp_spin_table_cpu_prepare,
    .cpu_boot     = smp_spin_table_cpu_boot,
    .cpu_postboot = smp_spin_table_cpu_postboot,
};
SMP_OPS_DECLARE(smp_spin_table, &smp_spin_table_ops);
