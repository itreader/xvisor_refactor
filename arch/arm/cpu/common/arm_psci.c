/**
 * Copyright (c) 2020 Anup Patel.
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
 * @file arm_psci.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM32, ARM32ve and ARM64 PSCI host calls
 *
 * Adapted from arch/arm/kernel/psci.c
 *
 * Copyright (C) 2012 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 */

#include <libs/stringlib.h>
#include <vmm_compiler.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_stdio.h>

#include <arm_psci.h>

static bool psci_avail = FALSE;

/*
 * While a 64-bit OS can make calls with SMC32 calling conventions, for some
 * calls it is necessary to use SMC64 to pass or return 64-bit values.
 * For such calls PSCI_FN_NATIVE(version, name) will choose the appropriate
 * (native-width) function ID.
 */
#ifdef CONFIG_ARM64
#define PSCI_FN_NATIVE(version, name) PSCI_##version##_FN64_##name
#else
#define PSCI_FN_NATIVE(version, name) PSCI_##version##_FN_##name
#endif

enum psci_function {
    PSCI_FN_CPU_SUSPEND,
    PSCI_FN_CPU_ON,
    PSCI_FN_CPU_OFF,
    PSCI_FN_MIGRATE,
    PSCI_FN_MAX,
};

static uint32_t psci_function_id[PSCI_FN_MAX];

/**
 * @brief 将 PSCI 固件返回值转换为 Xvisor 错误码
 *
 * @param errno PSCI 返回值（PSCI_RET_* 常量）
 * @return 对应的 Xvisor 错误码；未知返回值转换为 VMM_ERR_FAIL
 */
static int psci_to_xvisor_errno(long errno)
{
    switch (errno) {
        case PSCI_RET_SUCCESS:
            return VMM_OK;

        case PSCI_RET_NOT_SUPPORTED:
            return VMM_ERR_OPNOTSUPP;

        case PSCI_RET_INVALID_PARAMS:
            return VMM_ERR_INVALID;

        case PSCI_RET_DENIED:
            return VMM_ERR_ACCESS;

        default:
            return VMM_ERR_FAIL;
    };
}

/**
 * @brief 通过 SMC 指令直接调用 PSCI 固件函数（不做可用性检查与错误码转换）
 *
 * @param func PSCI 功能号
 * @param arg0 第一个参数
 * @param arg1 第二个参数
 * @param arg2 第三个参数
 * @return 固件返回的原始 PSCI 返回值（未经转换）
 */
static int __noinline invoke_psci_fn_smc_raw(uint64_t func, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    long ret;

#ifdef CONFIG_ARM64
    asm volatile("mov    x0, %1\n\t"
                 "mov    x1, %2\n\t"
                 "mov    x2, %3\n\t"
                 "mov    x3, %4\n\t"
                 "smc    #0    \n\t"
                 "mov    %0, x0\n\t"
                 : "=r"(ret)
                 : "r"(func), "r"(arg0), "r"(arg1), "r"(arg2)
                 : "x0", "x1", "x2", "x3", "cc", "memory");
#else
    asm volatile(".arch_extension sec\n\t"
                 "mov    r0, %1\n\t"
                 "mov    r1, %2\n\t"
                 "mov    r2, %3\n\t"
                 "mov    r3, %4\n\t"
                 "smc    #0    \n\t"
                 "mov    %0, r0\n\t"
                 : "=r"(ret)
                 : "r"(func), "r"(arg0), "r"(arg1), "r"(arg2)
                 : "r0", "r1", "r2", "r3", "cc", "memory");
#endif

    return ret;
}

/**
 * @brief 通过 SMC 指令调用 PSCI 固件函数（带可用性与错误码转换）
 *
 * @param func PSCI 功能号
 * @param arg0 第一个参数
 * @param arg1 第二个参数
 * @param arg2 第三个参数
 * @return PSCI 可用时返回转换后的 Xvisor 错误码；不可用时返回 VMM_ERR_NOSYS
 */
static int __noinline invoke_psci_fn_smc(uint64_t func, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    long ret;

    if (!psci_avail) {
        return VMM_ERR_NOSYS;
    }

    ret = invoke_psci_fn_smc_raw(func, arg0, arg1, arg2);

    return psci_to_xvisor_errno(ret);
}

/**
 * @brief 请求固件挂起当前 CPU（CPU_SUSPEND）
 *
 * @param power_state 电源状态掩码与要求
 * @param entry_point 唤醒后的入口地址
 * @return 转换后的 PSCI 调用结果错误码
 */
int psci_cpu_suspend(uint64_t power_state, uint64_t entry_point)
{
    return invoke_psci_fn_smc(psci_function_id[PSCI_FN_CPU_SUSPEND], power_state, entry_point, 0);
}

/**
 * @brief 请求固件关闭当前 CPU（CPU_OFF）
 *
 * @param power_state 电源状态参数（PSCI 0.1 需要，0.2 起忽略）
 * @return 转换后的 PSCI 调用结果错误码
 */
int psci_cpu_off(uint64_t power_state)
{
    return invoke_psci_fn_smc(psci_function_id[PSCI_FN_CPU_OFF], power_state, 0, 0);
}

/**
 * @brief 请求固件启动指定 CPU（CPU_ON）
 *
 * @param cpuid 目标 CPU 标识
 * @param entry_point 目标 CPU 启动入口地址
 * @return 转换后的 PSCI 调用结果错误码
 */
int psci_cpu_on(uint64_t cpuid, uint64_t entry_point)
{
    return invoke_psci_fn_smc(psci_function_id[PSCI_FN_CPU_ON], cpuid, entry_point, 0);
}

/**
 * @brief 请求固件将当前调用迁移到指定 CPU（MIGRATE）
 *
 * @param cpuid 目标 CPU 标识
 * @return 转换后的 PSCI 调用结果错误码
 */
int psci_migrate(uint64_t cpuid)
{
    return invoke_psci_fn_smc(psci_function_id[PSCI_FN_MIGRATE], cpuid, 0, 0);
}

/**
 * @brief 读取固件上报的 PSCI 版本（PSCI_VERSION）
 *
 * @return PSCI 版本号（高 16 位为主版本号，低 16 位为次版本号）
 */
uint32_t psci_get_version(void)
{
    return invoke_psci_fn_smc_raw(PSCI_0_2_FN_PSCI_VERSION, 0, 0, 0);
}

/**
 * @brief 填充 PSCI 0.2 的功能号表
 *
 * @details 把 CPU_SUSPEND、CPU_ON、MIGRATE 转换为本平台约定的原生调用号
 *          （PSCI_FN_NATIVE，SMC 或 HVC），CPU_OFF 则直接使用标准的
 *          PSCI_0_2_FN_CPU_OFF，供 psci_cpu_* 系列函数间接调用固件。
 */
static void psci_0_2_set_functions(void)
{
    psci_function_id[PSCI_FN_CPU_SUSPEND] = PSCI_FN_NATIVE(0_2, CPU_SUSPEND);
    psci_function_id[PSCI_FN_CPU_ON]      = PSCI_FN_NATIVE(0_2, CPU_ON);
    psci_function_id[PSCI_FN_CPU_OFF]     = PSCI_0_2_FN_CPU_OFF;
    psci_function_id[PSCI_FN_MIGRATE]     = PSCI_FN_NATIVE(0_2, MIGRATE);
}

/**
 * @brief PSCI 0.2 系统复位处理器（注册为系统复位回调）
 *
 * @return 转换后的 PSCI SYSTEM_RESET 调用结果错误码
 */
static int psci_0_2_sys_reset(void)
{
    return invoke_psci_fn_smc(PSCI_0_2_FN_SYSTEM_RESET, 0, 0, 0);
}

/**
 * @brief PSCI 0.2 系统关机处理器（注册为系统关机回调）
 *
 * @return 转换后的 PSCI SYSTEM_OFF 调用结果错误码
 */
static int psci_0_2_sys_poweroff(void)
{
    return invoke_psci_fn_smc(PSCI_0_2_FN_SYSTEM_OFF, 0, 0, 0);
}

/**
 * @brief PSCI 0.2 初始化：检测版本、填充功能号表并注册复位/关机回调
 *
 * @param psci PSCI 设备树节点（当前未读取其属性，未使用）
 * @return 成功返回 VMM_OK；检测到大版本不为 0.2（冲突版本）时返回 VMM_ERR_INVALID
 */
static int psci_0_2_init(vmm_device_tree_node_t *psci)
{
    uint32_t ver = psci_get_version();

    vmm_init_printf("PSCI v%d.%d detected in firmware.\n", PSCI_VERSION_MAJOR(ver), PSCI_VERSION_MINOR(ver));

    if (PSCI_VERSION_MAJOR(ver) == 0 && PSCI_VERSION_MINOR(ver) < 2) {
        vmm_lerror("psci", "Conflicting PSCI version detected.\n");
        return VMM_ERR_INVALID;
    }

    psci_0_2_set_functions();

    vmm_register_system_reset(psci_0_2_sys_reset);
    vmm_register_system_shutdown(psci_0_2_sys_poweroff);

    return VMM_OK;
}

/**
 * @brief PSCI 0.1 初始化：从设备树节点读取各功能号并填充功能号表
 *
 * @param psci PSCI 设备树节点，提供 cpu_on/cpu_suspend/cpu_off/migrate 属性
 * @return 成功返回 VMM_OK；任一属性缺失时返回 VMM_ERR_NOSYS
 */
static int psci_0_1_init(vmm_device_tree_node_t *psci)
{
    int rc;

    vmm_init_printf("PSCI v0.1 detected in firmware.\n");

    /* Retrieve the "cpu_on" attribute */
    rc = vmm_device_tree_read_u32(psci, "cpu_on", &psci_function_id[PSCI_FN_CPU_ON]);

    if (rc) {
        vmm_printf("%s: Can't find 'cpu_on' attribute\n", __func__);
        return VMM_ERR_NOSYS;
    }

    /* Retrieve the "cpu_suspend" attribute */
    rc = vmm_device_tree_read_u32(psci, "cpu_suspend", &psci_function_id[PSCI_FN_CPU_SUSPEND]);

    if (rc) {
        vmm_printf("%s: Can't find 'cpu_suspend' attribute\n", __func__);
        return VMM_ERR_NOSYS;
    }

    /* Retrieve the "cpu_off" attribute */
    rc = vmm_device_tree_read_u32(psci, "cpu_off", &psci_function_id[PSCI_FN_CPU_OFF]);

    if (rc) {
        vmm_printf("%s: Can't find 'cpu_off' attribute\n", __func__);
        return VMM_ERR_NOSYS;
    }

    /* Retrieve the "migrate" attribute */
    rc = vmm_device_tree_read_u32(psci, "migrate", &psci_function_id[PSCI_FN_MIGRATE]);

    if (rc) {
        vmm_printf("%s: Can't find 'migrate' attribute\n", __func__);
        return VMM_ERR_NOSYS;
    }

    return VMM_OK;
}

static struct vmm_device_tree_nodeid psci_matches[] = {
    {.compatible = "arm,psci-0.2", .data = psci_0_2_init},
    {.compatible = "arm,psci", .data = psci_0_1_init},
    {/* end of list */},
};

/**
 * @brief 查询 PSCI 是否可用
 *
 * @return 可用返回 TRUE，否则返回 FALSE
 */
bool psci_available(void)
{
    return psci_avail;
}

/**
 * @brief PSCI 初始化入口：匹配设备树节点、校验 method 为 smc 并按版本初始化
 *
 * 初始化成功后置位 psci_avail；任何一步失败则保持不可用并释放节点引用。
 */
void __init psci_init(void)
{
    int                                  rc;
    const char                          *method;
    vmm_device_tree_node_t              *psci;
    const struct vmm_device_tree_nodeid *id;
    int (*psci_init)(vmm_device_tree_node_t *);

    /* Look for node with PSCI compatible string */
    psci = vmm_device_tree_find_matching(NULL, psci_matches);

    if (!psci) {
        /* Skip if no PSCI node available */
        return;
    }

    id        = vmm_device_tree_match_node(psci_matches, psci);
    psci_init = id->data;

    /* It should have a "method" attibute equal to "smc" */
    rc        = vmm_device_tree_read_string(psci, "method", &method);

    if (rc) {
        vmm_lerror("psci", "Can't find 'method' attribute\n");
        goto done;
    }

    /* Check method attribute */
    if (method && strcmp(method, "smc")) {
        vmm_printf("%s: 'method' is not 'smc'\n", __func__);
        goto done;
    }

    /* Do PSCI version specific init */
    rc = psci_init(psci);

    if (rc) {
        vmm_lerror("psci", "init failed error %d\n", rc);
        goto done;
    }

    /* Mark PSCI available */
    psci_avail = TRUE;

done:
    vmm_device_tree_dref_node(psci);
}
