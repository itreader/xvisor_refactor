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
 * @file cpu_smp_ops.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用的 RISC-V SMP 操作
 *
 * @details 维护 pen release / 逻辑编号握手变量和 SMP 操作集注册表，
 *          并根据设备树构建逻辑 CPU 编号到 HARTID 的映射。
 */

#include <arch_barrier.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_compiler.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#include <cpu_smp_ops.h>
#include <riscv_csr.h>

/* 关闭本文件的调试输出 */
#undef DEBUG

/** @brief 调试输出宏：定义 DEBUG 时输出日志，否则展开为空 */
#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/** @brief 引导 CPU 在设备树中的 reg 值（由启动代码保存） */
extern uint64_t _bootcpu_reg0;

/** @brief 从属 CPU 的放行标志，写入目标 HARTID 后放行对应从属 CPU */
volatile uint64_t start_secondary_pen_release         = HARTID_INVALID;
/** @brief 从属 CPU 启动时使用的逻辑 CPU 编号 */
volatile uint64_t start_secondary_smp_id              = 0x0;
/** @brief 逻辑 CPU 编号到 HARTID 的映射表，未使用的表项为 HARTID_INVALID */
physical_addr_t   __smp_logical_map[CONFIG_CPU_COUNT] = {[0 ... CONFIG_CPU_COUNT - 1] = HARTID_INVALID};

/** @brief SMP 操作集链表（当前未使用） */
static LIST_HEAD(smp_ops_list);
/** @brief 每个逻辑 CPU 所绑定的 SMP 操作集 */
static const struct smp_operations *smp_cpu_ops[CONFIG_CPU_COUNT];

/*
 * 以对所有观察者（无论是否参与缓存一致性）都保证可见的方式写入
 * start_secondary_pen_release 和 start_secondary_smp_id。热插拔代码
 * 依赖这一点才能可靠工作。
 */

/**
 * @brief 写入从属 CPU 的放行标志
 *
 * @param val 要写入的值，等于目标 HARTID 时放行对应从属 CPU
 *
 * @details 写入前执行 SMP 内存屏障，写入后刷新数据缓存，保证从属 CPU 可见。
 */
void smp_write_pen_release(uint64_t val)
{
    arch_smp_mb();
    start_secondary_pen_release = val;
    vmm_flush_dcache_range(
        (virtual_addr_t)&start_secondary_pen_release, (virtual_addr_t)&start_secondary_pen_release + sizeof(start_secondary_pen_release));
}

/**
 * @brief 读取从属 CPU 的放行标志
 *
 * @return 当前放行标志的值
 */
uint64_t smp_read_pen_release(void)
{
    return start_secondary_pen_release;
}

/**
 * @brief 写入从属 CPU 使用的逻辑 CPU 编号
 *
 * @param val 要写入的逻辑 CPU 编号
 *
 * @details 写入前执行 SMP 内存屏障，写入后刷新数据缓存，保证从属 CPU 可见。
 */
void smp_write_logical_id(uint64_t val)
{
    arch_smp_mb();
    start_secondary_smp_id = val;
    vmm_flush_dcache_range((virtual_addr_t)&start_secondary_smp_id, (virtual_addr_t)&start_secondary_smp_id + sizeof(start_secondary_smp_id));
}

/**
 * @brief 读取从属 CPU 使用的逻辑 CPU 编号
 *
 * @return 当前逻辑 CPU 编号
 */
uint64_t smp_read_logical_id(void)
{
    return start_secondary_smp_id;
}

/**
 * @brief 为指定逻辑 CPU 选择并记录 SMP 操作集
 *
 * @param dn 该 CPU 对应的设备树节点（当前未使用）
 * @param cpu 逻辑 CPU 编号
 * @return 固定返回 0
 */
static int __init smp_read_ops(vmm_device_tree_node_t *dn, int cpu)
{
    /* 与 ARM 不同，RISC-V 设备树中没有 enable-method 属性 */
    if (smp_sbi_ops_available()) {
        if (cpu == 0) {
            vmm_init_printf("using SBI SMP operations\n");
        }

        smp_cpu_ops[cpu] = &smp_sbi_ops;
    } else {
        if (cpu == 0) {
            vmm_init_printf("using default SMP operations\n");
        }

        smp_cpu_ops[cpu] = &smp_default_ops;
    }

    return 0;
}

/**
 * @brief 初始化所有已注册的 SMP 操作集
 *
 * @details 遍历设备树 nidtable 中子系统名为 "smp_ops" 的节点，
 *          调用每个操作集注册的初始化回调。
 */
static void __init smp_init_ops(void)
{
    uint32_t                               i, count;
    const struct smp_operations           *ops;
    struct vmm_device_tree_nidtable_entry *nide;

    count = vmm_device_tree_nidtable_count();

    for (i = 0; i < count; i++) {
        nide = vmm_device_tree_nidtable_get(i);

        if (strcmp(nide->subsys, "smp_ops") != 0) {
            continue;
        }

        ops = nide->nodeid.data;
        ops->ops_init();
    }
}

/**
 * @brief 查询逻辑 CPU 对应的硬件 ID
 *
 * @param cpu 逻辑 CPU 编号
 * @param hwid 输出参数，返回该 CPU 的 HARTID
 * @return 固定返回 VMM_OK
 */
int arch_smp_map_hwid(uint32_t cpu, uint64_t *hwid)
{
    *hwid = smp_logical_map(cpu);
    return VMM_OK;
}

/**
 * @brief 依据设备树初始化 CPU 的逻辑映射
 *
 * @return 成功返回 VMM_OK，找不到 cpus 节点或引导 CPU 时返回错误码
 *
 * @details 第一次遍历定位引导 CPU 并为其选择 SMP 操作集；第二次遍历
 *          为其余 CPU 建立逻辑编号到 HARTID 的映射，并调用各自的
 *          cpu_init 回调。
 */
int __init arch_smp_init_cpus(void)
{
    int                     rc;
    const char             *str;
    uint32_t                i, cpu = 1;
    bool                    bootcpu_valid = false;
    physical_addr_t         hwid;
    vmm_device_tree_node_t *dn, *cpus;

    smp_init_ops();

    cpus = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING "cpus");

    if (cpus == NULL) {
        vmm_printf("%s: Failed to find cpus node\n", __func__);
        return VMM_ERR_NOTAVAIL;
    }

    dn = NULL;
    vmm_device_tree_for_each_child(dn, cpus)
    {
        str = NULL;
        rc  = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME, &str);

        if ((rc != 0) || (str == NULL)) {
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU) != 0) {
            continue;
        }

        rc = vmm_device_tree_read_physaddr(dn, VMM_DEVICE_TREE_REG_ATTR_NAME, &hwid);

        if ((rc == VMM_OK) && (hwid == _bootcpu_reg0)) {
            smp_logical_map(0) = hwid;
            break;
        }
    }

    if (dn == NULL) {
        vmm_printf("%s: Failed to find node for boot cpu\n", __func__);
        vmm_device_tree_dref_node(cpus);
        return VMM_ERR_NODEV;
    }

    smp_read_ops(dn, 0);
    vmm_device_tree_dref_node(dn);

    dn = NULL;
    vmm_device_tree_for_each_child(dn, cpus)
    {
        str = NULL;
        rc  = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME, &str);

        if ((rc != 0) || (str == NULL)) {
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU) != 0) {
            continue;
        }

        /*
         * 缺少 "reg" 属性的 CPU 节点被视为无效，不能为其建立
         * smp_logical_map 表项。
         */
        rc = vmm_device_tree_read_physaddr(dn, VMM_DEVICE_TREE_REG_ATTR_NAME, &hwid);

        if (rc != 0) {
            vmm_printf("%s: missing reg property\n", dn->name);
            goto next;
        }

        /*
         * 设备树中非亲和性位必须为 0
         */
        if ((hwid & ~HARTID_HWID_BITMASK) != 0) {
            vmm_printf("%s: invalid reg property\n", dn->name);
            goto next;
        }

        /*
         * 重复的 HARTID 会带来灾难性后果。扫描所有已初始化的表项
         * 检查重复，发现重复时直接忽略该 CPU。smp_logical_map 已被
         * 初始化为 HARTID_INVALID，因此不会与合法的 HARTID 匹配。
         */
        for (i = 1; (i < cpu) && (i < CONFIG_CPU_COUNT); i++) {
            if (smp_logical_map(i) == hwid) {
                vmm_printf(
                    "%s: duplicate cpu reg properties"
                    " in the DT\n",
                    dn->name);
                goto next;
            }
        }

        /*
         * 编号方案要求引导 CPU 必须被分配逻辑编号 0。记录该信息，
         * 以便校验由设备树建立的逻辑映射可以使用。
         */
        if (hwid == smp_logical_map(0)) {
            if (bootcpu_valid) {
                vmm_printf(
                    "%s: duplicate boot cpu reg property"
                    " in DT\n",
                    dn->name);
                goto next;
            }

            bootcpu_valid = TRUE;

            /*
             * smp_logical_map 已经初始化，且引导 CPU 不需要
             * enable-method，因此直接继续而不递增 cpu。
             */
            continue;
        }

        if (cpu >= CONFIG_CPU_COUNT) {
            goto next;
        }

        if (smp_read_ops(dn, cpu) != 0) {
            goto next;
        }

        if (smp_cpu_ops[cpu]->cpu_init(dn, cpu) != 0) {
            goto next;
        }

        DPRINTF("%s: smp logical map CPU%0 -> HWID 0x%llx\n", __func__, cpu, hwid);
        smp_logical_map(cpu) = hwid;
    next:
        cpu++;
    }

    /* 释放 cpus 节点引用 */
    vmm_device_tree_dref_node(cpus);

    /* 合理性检查 */
    if (cpu > CONFIG_CPU_COUNT) {
        vmm_printf(
            "%s: no. of cores (%d) greater than configured"
            " maximum of %d - clipping\n",
            __func__, cpu, CONFIG_CPU_COUNT);
    }

    if (!bootcpu_valid) {
        vmm_printf(
            "%s: DT missing boot CPU HARTID, not enabling"
            " secondaries\n",
            __func__);
        return VMM_ERR_NODEV;
    }

    /*
     * 所有进入 smp_logical_map 的 CPU 都已通过校验，把它们标记为
     * 可能的 CPU。
     */
    for (i = 0; i < CONFIG_CPU_COUNT; i++) {
        if (smp_logical_map(i) != HARTID_INVALID) {
            vmm_set_cpu_possible(i, TRUE);
        }
    }

    return VMM_OK;
}

/**
 * @brief 准备最多 max_cpus 个从属 CPU
 *
 * @param max_cpus 系统允许在线的最大 CPU 数（含引导 CPU）
 * @return 固定返回 VMM_OK
 */
int __init arch_smp_prepare_cpus(uint32_t max_cpus)
{
    int      err;
    uint32_t cpu;

    /* 实际只有一个 CPU 时无需处理 */
    if (max_cpus <= 1) {
        return VMM_OK;
    }

    /*
     * 初始化 present 位图（描述当前实际存在的 CPU 集合），并让
     * 引导加载程序放行的从属 CPU 上线。
     *
     * 确保最多让 (max_cpus - 1) 个额外的 CPU 上线。
     */
    max_cpus--;
    for_each_possible_cpu(cpu)
    {
        if (max_cpus == 0) {
            break;
        }

        if (cpu == vmm_smp_processor_id()) {
            continue;
        }

        if (smp_cpu_ops[cpu] == NULL) {
            continue;
        }

        err = smp_cpu_ops[cpu]->cpu_prepare(cpu);

        if (err != 0) {
            continue;
        }

        vmm_set_cpu_present(cpu, TRUE);
        max_cpus--;
    }

    return VMM_OK;
}

/**
 * @brief 启动指定逻辑 CPU
 *
 * @param cpu 逻辑 CPU 编号
 * @return 成功返回 0，失败返回底层启动回调的错误码
 */
int __init arch_smp_start_cpu(uint32_t cpu)
{
    int rc;

    /* 更新逻辑编号 */
    smp_write_logical_id(cpu);

    /* 调用 SMP 启动回调 */
    if (smp_cpu_ops[cpu]->cpu_boot != NULL) {
        rc = smp_cpu_ops[cpu]->cpu_boot(cpu);
    } else {
        rc = VMM_ERR_NOSYS;
    }

    /* 等待 10ms 后再把逻辑编号置为无效 */
    vmm_udelay(10000);

    /* 把逻辑编号置为无效值 */
    smp_write_logical_id(CONFIG_CPU_COUNT);

    return rc;
}

/**
 * @brief CPU 启动完成后的钩子
 *
 * @details 调用该 CPU 绑定的 SMP 操作集的 postboot 回调。
 */
void __cpuinit arch_smp_postboot(void)
{
    uint32_t cpu = vmm_smp_processor_id();

    /* 调用 SMP 后启动回调 */
    if (smp_cpu_ops[cpu]->cpu_postboot != NULL) {
        smp_cpu_ops[cpu]->cpu_postboot();
    }
}
