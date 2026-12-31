/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file smp_scu.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief SCU API code
 *
 * Adapted from linux/arch/arm/kernel/smp_scu.c
 *
 *  Copyright (C) 2002 ARM Ltd.
 *  All Rights Reserved
 *
 * The original source is licensed under GPL.
 */

#include <arch_barrier.h>
#include <vmm_cache.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <smp_ops.h>

#define SCU_PM_NORMAL     0
#define SCU_PM_EINVAL     1
#define SCU_PM_DORMANT    2
#define SCU_PM_POWEROFF   3

#define SCU_CTRL          0x00
#define SCU_CONFIG        0x04
#define SCU_CPU_STATUS    0x08
#define SCU_INVALIDATE    0x0c
#define SCU_FPGA_REVISION 0x10

/**
 * @brief 从 SCU 配置寄存器读取 CPU 核心数量
 *
 * @param scu_base SCU 寄存器基地址
 * @return 核心数量，即 SCU_CONFIG 低 2 位（编码值）加 1
 */
static uint32_t scu_get_core_count(void *scu_base)
{
    return (vmm_readl(scu_base + SCU_CONFIG) & 0x03) + 1;
}

/**
 * @brief 查询指定核心在 SCU 配置中是否为使能的 SMP 核心
 *
 * @param scu_base SCU 寄存器基地址
 * @param cpu 核心编号
 * @return SCU_CONFIG 的第 (4+cpu) 位为 1（该核心参与 SMP）时返回 TRUE，否则返回 FALSE
 */
static bool scu_cpu_core_is_smp(void *scu_base, uint32_t cpu)
{
    return (vmm_readl(scu_base + SCU_CONFIG) >> (4 + cpu)) & 0x01;
}

/**
 * @brief 使能 SCU（协同处理单元）
 *
 * @param scu_base SCU 寄存器基地址
 *
 * @details 若 SCU_CTRL 使能位已置起则直接返回；否则置起使能位并回写，
 *          最后刷新全部缓存，确保 CPU0 在 SCU 初始化前写入的数据对其余
 *          核心可见。启用 CONFIG_ARM_ERRATA_764369 时还会先处理
 *          Cortex-A9（Tegra 2/3）的勘误寄存器（当前未启用、未测试）。
 */
static void scu_enable(void *scu_base)
{
    uint32_t scu_ctrl;

#ifdef CONFIG_ARM_ERRATA_764369

    /*
     * This code is mostly for TEGRA 2 and 3 processors.
     * This in not enabled or tested on Xvisor for now.
     * We keep it as we might have to enable it someday.
     */
    /* Cortex-A9 only */
    if ((read_cpuid(CPUID_ID) & 0xff0ffff0) == 0x410fc090) {

        scu_ctrl = vmm_readl(scu_base + 0x30);

        if (!(scu_ctrl & 1)) {
            vmm_writel(scu_ctrl | 0x1, scu_base + 0x30);
        }
    }

#endif

    scu_ctrl = vmm_readl(scu_base + SCU_CTRL);

    /* already enabled? */
    if (scu_ctrl & 1) {
        return;
    }

    scu_ctrl |= 1;
    vmm_writel(scu_ctrl, scu_base + SCU_CTRL);

    /*
     * Ensure that the data accessed by CPU0 before the SCU was
     * initialised is visible to the other CPUs.
     */
    vmm_flush_cache_all();
}

static virtual_addr_t  scu_base;
static physical_addr_t clear_addr[CONFIG_CPU_COUNT];
static physical_addr_t release_addr[CONFIG_CPU_COUNT];

static struct vmm_device_tree_nodeid scu_matches[] = {
    {.compatible = "arm,arm11mp-scu"},
    {.compatible = "arm,cortex-a9-scu"},
    {/* end of list */},
};

/**
 * @brief SCU 平台操作初始化（smp_ops 的 ops_init 回调）
 *
 * @details 在设备树中查找匹配的 SCU 节点（arm,arm11mp-scu 或
 *          arm,cortex-a9-scu），将其第 0 个 reg 区间映射到全局 scu_base；
 *          未找到节点或映射失败时打印错误并直接返回，映射失败不会
 *          阻止后续启动流程。
 */
static void __init scu_ops_init(void)
{
    int                     rc;
    vmm_device_tree_node_t *scu_node;

    scu_node = vmm_device_tree_find_matching(NULL, scu_matches);

    if (!scu_node) {
        return;
    }

    rc = vmm_device_tree_regmap(scu_node, &scu_base, 0);
    vmm_device_tree_dref_node(scu_node);

    if (rc) {
        vmm_printf("%s: failed to map SCU registers\n", __func__);
        return;
    }
}

/**
 * @brief 按设备树 CPU 节点初始化指定核心的 SCU 启动信息
 *
 * @param node 该 CPU 对应的设备树节点
 * @param cpu 核心编号
 * @return 成功返回 VMM_OK；SCU 未映射返回 VMM_ERR_NODEV；
 *         核心编号超出 SCU 核心数或该核心未使能 SMP 返回 VMM_ERR_NOSYS
 *
 * @details 从节点读取 cpu-clear-addr 与 cpu-release-addr 地址属性，分别记录
 *          到 clear_addr[] 与 release_addr[]（缺失时记 0），随后校验
 *          SCU 核心数量与核心 SMP 使能状态。
 */
static int __init scu_cpu_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    int             rc;
    uint32_t        ncores;
    physical_addr_t pa;

    /* Check SCU base */
    if (!scu_base) {
        return VMM_ERR_NODEV;
    }

    /* Map clear address */
    rc = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_CPU_CLEAR_ADDR_ATTR_NAME, &pa);

    if (rc) {
        clear_addr[cpu] = 0x0;
    } else {
        clear_addr[cpu] = pa;
    }

    /* Map release address */
    rc = vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_CPU_RELEASE_ADDR_ATTR_NAME, &pa);

    if (rc) {
        release_addr[cpu] = 0x0;
    } else {
        release_addr[cpu] = pa;
    }

    /* Check core count from SCU */
    ncores = scu_get_core_count((void *)scu_base);

    if (ncores <= cpu) {
        return VMM_ERR_NOSYS;
    }

    /* Check SCU status */
    if (!scu_cpu_core_is_smp((void *)scu_base, cpu)) {
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

extern uint8_t _start_secondary_nopen;

/**
 * @brief 启动指定次级核心前的准备工作（smp_ops 的 cpu_prepare 回调）
 *
 * @param cpu 待启动的核心编号
 * @return 成功返回 VMM_OK；次级启动代码物理地址转换失败时返回其错误码
 *
 * @details 取得 _start_secondary_nopen 的物理地址；若 SCU 已映射则先使能
 *          SCU 监听（snooping）；随后写全 1 到该核心的 clear 地址、写
 *          次级启动代码物理地址到 release 地址，每次写入前执行写内存屏障。
 */
static int __init scu_cpu_prepare(uint32_t cpu)
{
    int             rc;
    uint32_t        val = 0;
    physical_addr_t _start_secondary_pa;

    /* Get physical address secondary startup code */
    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)&_start_secondary_nopen, &_start_secondary_pa);

    if (rc) {
        return rc;
    }

    /* Enable snooping through SCU */
    if (scu_base) {
        scu_enable((void *)scu_base);
    }

    /* Write to clear address */
    if (clear_addr[cpu]) {
        arch_wmb();
        val = ~0x0;
        vmm_host_memory_write(clear_addr[cpu], &val, sizeof(uint32_t), FALSE);
    }

    /* Write to release address */
    if (release_addr[cpu]) {
        arch_wmb();
        val = _start_secondary_pa;
        vmm_host_memory_write(release_addr[cpu], &val, sizeof(uint32_t), FALSE);
    }

    return VMM_OK;
}

/**
 * @brief 启动指定次级核心（smp_ops 的 cpu_boot 回调）
 *
 * @param cpu 待启动的核心编号
 * @return 恒返回 VMM_OK
 *
 * @details 向目标核心的掩码发送 0 号 IPI，将其从 wfe/wfi 等待中唤醒。
 */
static int __init scu_cpu_boot(uint32_t cpu)
{
    const vmm_cpumask_t *mask = get_cpu_mask(cpu);

    /* Wakeup target cpu from wfe/wfi by sending an IPI */
    vmm_host_irq_raise(0, mask);

    return VMM_OK;
}

static struct smp_operations smp_scu_ops = {
    .name        = "smp-scu",
    .ops_init    = scu_ops_init,
    .cpu_init    = scu_cpu_init,
    .cpu_prepare = scu_cpu_prepare,
    .cpu_boot    = scu_cpu_boot,
};
SMP_OPS_DECLARE(smp_scu, &smp_scu_ops);
