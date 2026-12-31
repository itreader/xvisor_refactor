/**
 * Copyright (c) 2020 Western Digital Corporation or its affiliates.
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
 * @file cpu_smp_ops_sbi.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 基于 SBI HSM 扩展的 SMP 操作
 *
 * @details 通过 SBI HSM 扩展的 HART_START 调用启动从属 HART，
 *          并提供探测 HSM 扩展是否可用的接口。
 */

#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <cpu_sbi.h>
#include <cpu_smp_ops.h>
#include <riscv_sbi.h>

/**
 * @brief 通过 SBI HSM 扩展启动指定 HART
 *
 * @param hartid 目标 HART 的硬件 ID
 * @param saddr 从属 HART 启动入口的物理地址
 * @param private 传递给启动入口的私有参数
 * @return 成功返回 0，失败返回转换后的 xvisor 错误码
 */
static int sbi_hart_start(uint64_t hartid, uint64_t saddr, uint64_t private)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_HSM, SBI_EXT_HSM_HART_START, hartid, saddr, private, 0, 0, 0);

    if (ret.error != 0) {
        return sbi_err_map_xvisor_errno(ret.error);
    } else {
        return 0;
    }
}

/**
 * @brief 探测 SBI HSM 扩展是否可用
 *
 * @return 可用返回 TRUE，否则返回 FALSE
 */
bool smp_sbi_ops_available(void)
{
    bool ret = FALSE;

    if (sbi_probe_extension(SBI_EXT_HSM) > 0) {
        ret = TRUE;
    }

    return ret;
}

/**
 * @brief SMP 操作的初始化回调
 *
 * @details 当前无需任何初始化动作。
 */
static void __init smp_sbi_ops_init(void)
{
    /* 当前无需任何操作。 */
}

/**
 * @brief 读取指定 CPU 的设备树配置
 *
 * @param node 该 CPU 对应的设备树节点（当前未使用）
 * @param cpu 逻辑 CPU 编号（当前未使用）
 * @return 固定返回 VMM_OK
 *
 * @details SBI HSM 方式不需要从设备树读取额外的启动参数。
 */
static int __init smp_sbi_cpu_init(vmm_device_tree_node_t *node, uint32_t cpu)
{
    /* 当前无需任何操作。 */
    return VMM_OK;
}

/**
 * @brief 启动前准备指定 CPU
 *
 * @param cpu 逻辑 CPU 编号（当前未使用）
 * @return 固定返回 VMM_OK
 *
 * @details SBI HSM 方式不需要提前探测 CPU 是否可启动。
 */
static int __init smp_sbi_cpu_prepare(uint32_t cpu)
{
    /* 当前无需任何操作。 */
    return VMM_OK;
}

/** @brief 从属 CPU 的启动入口符号（定义于启动汇编） */
extern uint8_t _start_secondary_nopen;

/**
 * @brief 启动指定逻辑 CPU
 *
 * @param cpu 逻辑 CPU 编号
 * @return 成功返回 VMM_OK，获取入口物理地址或启动 HART 失败时返回错误码
 */
static int __init smp_sbi_cpu_boot(uint32_t cpu)
{
    int             rc;
    physical_addr_t _start_secondary_nopen_pa;

    /* 获取从属 CPU 启动代码的物理地址 */
    rc = vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)&_start_secondary_nopen, &_start_secondary_nopen_pa);

    if (rc != 0) {
        vmm_printf("%s: failed to get phys addr for entry point\n", __func__);
        return rc;
    }

    /* 发起 SBI 调用 */
    rc = sbi_hart_start(smp_logical_map(cpu), _start_secondary_nopen_pa, 0);

    if (rc != 0) {
        vmm_printf("%s: failed to start HART\n", __func__);
        return rc;
    }

    /* 等待一段时间，让从属 HART 完成启动 */
    vmm_udelay(100000);

    return VMM_OK;
}

/**
 * @brief CPU 启动完成后的回调
 *
 * @details 当前无需任何后启动处理。
 */
static void __cpuinit smp_sbi_cpu_postboot(void)
{
    /* 当前无需任何操作。 */
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










struct smp_operations smp_sbi_ops = {
    .name         = "sbi",
    .ops_init     = smp_sbi_ops_init,
    .cpu_init     = smp_sbi_cpu_init,
    .cpu_prepare  = smp_sbi_cpu_prepare,
    .cpu_boot     = smp_sbi_cpu_boot,
    .cpu_postboot = smp_sbi_cpu_postboot,
};
