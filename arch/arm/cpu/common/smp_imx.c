/**
 * Copyright (c) 2016 Jean-Christophe Dubois.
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
 * @file smp_imx.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief i.MX SMP boot support
 *
 * Adapted from arch/arm/mach-imx/platsmp.c
 *
 *  Copyright 2011 Freescale Semiconductor, Inc.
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

#define SCU_PM_NORMAL           0
#define SCU_PM_EINVAL           1
#define SCU_PM_DORMANT          2
#define SCU_PM_POWEROFF         3

#define SCU_CTRL                0x00
#define SCU_CONFIG              0x04
#define SCU_CPU_STATUS          0x08
#define SCU_INVALIDATE          0x0c
#define SCU_FPGA_REVISION       0x10

#define SRC_SCR                 0x000
#define SRC_GPR1                0x020
#define BP_SRC_SCR_CORE1_RST    14
#define BP_SRC_SCR_CORE1_ENABLE 22

/**
 * @brief 从 SCU 配置寄存器读取 CPU 核心总数
 *
 * @param[in] scu_base SCU 寄存器组的虚拟地址
 *
 * @return SCU_CONFIG[1:0] 加 1，即簇内核心数量
 */
static uint32_t scu_get_core_count(void *scu_base)
{
    return (vmm_readl(scu_base + SCU_CONFIG) & 0x03) + 1;
}

/**
 * @brief 判断指定核心是否属于支持硬件协同的 SMP 核心
 *
 * @param[in] scu_base SCU 寄存器组的虚拟地址
 * @param[in] cpu      待检查核心的索引
 *
 * @return SCU_CONFIG 的第 (4 + cpu) 位，非 0 表示该核心为 SMP 核心
 */
static bool smp_imx_core_is_smp(void *scu_base, uint32_t cpu)
{
    return (vmm_readl(scu_base + SCU_CONFIG) >> (4 + cpu)) & 0x01;
}

/**
 * @brief 使能 SCU（snooping 与分布式内存控制器）
 *
 * @param[in] scu_base SCU 寄存器组的虚拟地址
 *
 * @note 若 SCU 已使能则直接返回；使能后刷新整个缓存，
 *       以保证 CPU0 在 SCU 初始化前访问的数据对其他核心可见
 * @note CONFIG_ARM_ERRATA_764369 分支仅针对 Cortex-A9（Tegra 2/3），
 *       Xvisor 中未启用也未验证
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

static virtual_addr_t scu_base;

static const struct vmm_device_tree_nodeid scu_matches[] = {
    {.compatible = "arm,arm11mp-scu"},
    {.compatible = "arm,cortex-a9-scu"},
    {/* end of list */},
};

static virtual_addr_t src_base;

static const struct vmm_device_tree_nodeid src_matches[] = {{.compatible = "fsl,imx51-src"}, {.compatible = "fsl,imx6-src"}, {/* sentinel */}};

/**
 * @brief 初始化 i.MX SMP 操作所需的寄存器基址
 *
 * @note 通过设备树查找并映射 SCU 与 SRC 寄存器组，结果分别保存在
 *       静态变量 scu_base 与 src_base 中；任一步失败则提前返回，
 *       后续 cpu_init 会因基址为空返回 VMM_ERR_NODEV
 */
static void __init smp_imx_ops_init(void)
{
    int                     rc;
    vmm_device_tree_node_t *scu_node;
    vmm_device_tree_node_t *src_node;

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

    src_node = vmm_device_tree_find_matching(NULL, src_matches);

    if (!src_node) {
        return;
    }

    rc = vmm_device_tree_regmap(src_node, &src_base, 0);
    vmm_device_tree_dref_node(src_node);

    if (rc) {
        vmm_printf("%s: failed to map SRC registers\n", __func__);
        return;
    }
}

/**
 * @brief 检查设备树 CPU 节点对应的核心能否由 i.MX SMP 逻辑启动
 *
 * @param[in] node 设备树中的 CPU 节点（本函数未使用，由通用框架传入）
 * @param[in] cpu  该节点将要使用的逻辑 CPU 编号
 *
 * @return 核心可启动返回 VMM_OK；SCU 或 SRC 未映射返回 VMM_ERR_NODEV；
 *         编号超出 SCU 核心数或该核心非 SMP 核心返回 VMM_ERR_NOSYS
 */
static int __init smp_imx_cpu_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    uint32_t ncores;

    /* Check SCU base and SRC base */
    if (!scu_base || !src_base) {
        return VMM_ERR_NODEV;
    }

    /* Check core count from SCU */
    ncores = scu_get_core_count((void *)scu_base);

    if (ncores <= cpu) {
        return VMM_ERR_NOSYS;
    }

    /* Check SCU status */
    if (!smp_imx_core_is_smp((void *)scu_base, cpu)) {
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

/**
 * @brief 设置次级核心复位向量（跳转地址）
 *
 * @param[in] cpu       待启动的逻辑 CPU 编号
 * @param[in] jump_addr 次级核心启动入口的虚拟地址，写入前会转换为物理地址
 *
 * @note 转换失败时只打印告警，仍会把未转换的地址值写入 SRC_GPR1
 */
static void smp_imx_set_cpu_jump(int cpu, void *jump_addr)
{
    physical_addr_t paddr;

    if (VMM_OK != vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)jump_addr, &paddr)) {
        vmm_printf(
            "Failed to get cpu jump physical address "
            "(0x%p)\n",
            jump_addr);
    }

    vmm_writel(paddr, (void *)src_base + SRC_GPR1 + cpu * 8);
}

/**
 * @brief 设置次级核心跳转时携带的参数
 *
 * @param[in] cpu 待启动的逻辑 CPU 编号
 * @param[in] arg 写入的参数值
 *
 * @note 参数寄存器紧跟跳转地址寄存器，故偏移为 cpu * 8 + 4
 */
static void smp_imx_set_cpu_arg(int cpu, uint32_t arg)
{
    vmm_writel(arg, (void *)src_base + SRC_GPR1 + cpu * 8 + 4);
}

extern uint8_t _start_secondary_nopen;

/**
 * @brief 启动前准备指定次级核心
 *
 * @param[in] cpu 待启动的逻辑 CPU 编号
 *
 * @return 始终返回 VMM_OK
 *
 * @note 使能 SCU snooping（若已映射 SCU），把次级核心入口
 *       _start_secondary_nopen 写入跳转寄存器并将参数清零
 */
static int __init smp_imx_cpu_prepare(uint32_t cpu)
{
    /* Enable snooping through SCU */
    if (scu_base) {
        scu_enable((void *)scu_base);
    }

    smp_imx_set_cpu_jump(cpu, (void *)&_start_secondary_nopen);

    smp_imx_set_cpu_arg(cpu, 0);

    return VMM_OK;
}

/**
 * @brief 通过 SRC 使能或禁用指定核心的唤醒
 *
 * @param[in] cpu    待操作的逻辑 CPU 编号
 * @param[in] enable TRUE 置位该核心的使能位，FALSE 清除该位
 *
 * @note 使能位与复位位均以 CORE1 的位偏移为基准按 cpu 编号推算；
 *       无论 enable 取值如何都会同时置位该核心的软件复位请求位
 */
static void smp_imx_enable_cpu(int cpu, bool enable)
{
    uint32_t mask, val;

    mask = 1 << (BP_SRC_SCR_CORE1_ENABLE + cpu - 1);
    val  = vmm_readl((void *)src_base + SRC_SCR);
    val  = enable ? val | mask : val & ~mask;
    val |= 1 << (BP_SRC_SCR_CORE1_RST + cpu - 1);
    vmm_writel(val, (void *)src_base + SRC_SCR);
}

/**
 * @brief 唤醒并启动指定次级核心
 *
 * @param[in] cpu 待启动的逻辑 CPU 编号
 *
 * @return 始终返回 VMM_OK
 *
 * @note 核心入口与参数已由 cpu_prepare 写入 SRC_GPR 寄存器，
 *       此处仅通过 SRC 置位唤醒
 */
static int __init smp_imx_cpu_boot(uint32_t cpu)
{
    /* Wake up the core through the SRC device */
    smp_imx_enable_cpu(cpu, true);

    return VMM_OK;
}

static struct smp_operations smp_imx_ops = {
    .name        = "smp-imx",
    .ops_init    = smp_imx_ops_init,
    .cpu_init    = smp_imx_cpu_init,
    .cpu_prepare = smp_imx_cpu_prepare,
    .cpu_boot    = smp_imx_cpu_boot,
};

SMP_OPS_DECLARE(smp_imx, &smp_imx_ops);
