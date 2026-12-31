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
 * @file smp_ops.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Common SMP operations
 *
 *
 * Adapted from linux/arch/arm64/kernel/cpu_ops.c
 *
 * Copyright (C) 2013 ARM Ltd.
 *
 * The original source is licensed under GPL.
 *
 *
 * Adapted from linux/arch/arm64/kernel/smp.c
 *
 * Copyright (C) 2012 ARM Ltd.
 *
 * The original source is licensed under GPL.
 */

#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_compiler.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#include <cpu_defines.h>
#include <cpu_inline_asm.h>
#include <smp_ops.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

volatile uint64_t start_secondary_pen_release         = MPIDR_INVALID;
volatile uint64_t start_secondary_smp_id              = 0x0;
physical_addr_t   __smp_logical_map[CONFIG_CPU_COUNT] = {[0 ... CONFIG_CPU_COUNT - 1] = MPIDR_INVALID};

static LIST_HEAD(smp_ops_list);
static const struct smp_operations *smp_cpu_ops[CONFIG_CPU_COUNT];

/**
 * @brief 写入 start_secondary_pen_release 并保证其全局可见
 *
 * 以刷缓存的方式写入，使所有观察者无论是否参与缓存一致性都能看到
 * 该值，这是热插拔（hotplug）代码可靠工作所必需的。
 *
 * @param val 要写入的 pen release 值
 */
void smp_write_pen_release(uint64_t val)
{
    virtual_addr_t start        = (virtual_addr_t)&start_secondary_pen_release;
    uint64_t       size         = sizeof(start_secondary_pen_release);

    start_secondary_pen_release = val;
    vmm_flush_dcache_range(start, start + size);
}

/**
 * @brief 读取 start_secondary_pen_release 的当前值
 *
 * @return 返回 pen release 的当前值（初始为 MPIDR_INVALID）
 */
uint64_t smp_read_pen_release(void)
{
    return start_secondary_pen_release;
}

/**
 * @brief 写入 start_secondary_smp_id 并保证其全局可见
 *
 * 写入后刷新对应 DCache 范围，使不参与一致性的观察者也能读到新值。
 *
 * @param val 要写入的逻辑 CPU ID（secondary SMP id）值
 */
void smp_write_logical_id(uint64_t val)
{
    virtual_addr_t start   = (virtual_addr_t)&start_secondary_smp_id;
    uint64_t       size    = sizeof(start_secondary_smp_id);

    start_secondary_smp_id = val;
    vmm_flush_dcache_range(start, start + size);
}

/**
 * @brief 读取 start_secondary_smp_id 的当前值
 *
 * @return 返回逻辑 CPU ID 的当前值（初始为 0）
 */
uint64_t smp_read_logical_id(void)
{
    return start_secondary_smp_id;
}

/**
 * @brief 按名称在设备树 nidtable 中查找 SMP 操作集
 *
 * 遍历所有子系统为 "smp_ops" 的注册项，逐一比较名称后返回匹配项。
 *
 * @param name 期望的 SMP 操作集名称（即 enable-method 字符串）
 * @return 找到返回对应的 smp_operations 指针；未找到返回 NULL
 */
static const struct smp_operations *__init smp_get_ops(const char *name)
{
    uint32_t                               i, count;
    const struct smp_operations           *ops;
    struct vmm_device_tree_nidtable_entry *nide;

    count = vmm_device_tree_nidtable_count();

    for (i = 0; i < count; i++) {
        nide = vmm_device_tree_nidtable_get(i);

        if (strcmp(nide->subsys, "smp_ops")) {
            continue;
        }

        ops = nide->nodeid.data;

        if (!strcmp(name, ops->name)) {
            return ops;
        }
    }

    return NULL;
}

/**
 * @brief 从设备树读取指定 CPU 的 enable-method 并记录到 smp_cpu_ops
 *
 * 启动 CPU（cpu 0）可能没有 enable-method（例如次级核使用 spin-table
 * 唤醒），此时不做告警以免误导。
 *
 * @param dn 该 CPU 对应的设备树节点
 * @param cpu 逻辑 CPU 编号
 * @return 成功返回 0；读取属性失败返回相应错误码，
 *         enable-method 无对应操作集时返回 VMM_ERR_NOTAVAIL
 */
static int __init smp_read_ops(vmm_device_tree_node_t *dn, int cpu)
{
    int         rc;
    const char *enable_method;

    rc = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_ENABLE_METHOD_ATTR_NAME, &enable_method);

    if (rc) {
        /*
         * The boot CPU may not have an enable method (e.g. when
         * spin-table is used for secondaries). Don't warn spuriously.
         */
        if (cpu != 0) {
            vmm_printf("%s: missing enable-method property\n", dn->name);
        }

        return rc;
    }

    smp_cpu_ops[cpu] = smp_get_ops(enable_method);

    if (!smp_cpu_ops[cpu]) {
        vmm_printf("%s: unsupported enable-method property: %s\n", dn->name, enable_method);
        return VMM_ERR_NOTAVAIL;
    }

    return 0;
}

/**
 * @brief 初始化所有已注册的 SMP 操作集
 *
 * @details 遍历设备树节点 ID 表，对 subsys 为 "smp_ops" 的条目取出其
 *          struct smp_operations 并调用 ops_init()，完成各启动方式（如 PSCI、
 *          spin-table）自身的初始化。
 */
static void __init smp_init_ops(void)
{
    uint32_t                               i, count;
    const struct smp_operations           *ops;
    struct vmm_device_tree_nidtable_entry *nide;

    count = vmm_device_tree_nidtable_count();

    for (i = 0; i < count; i++) {
        nide = vmm_device_tree_nidtable_get(i);

        if (strcmp(nide->subsys, "smp_ops")) {
            continue;
        }

        ops = nide->nodeid.data;
        ops->ops_init();
    }
}

/**
 * @brief 将逻辑 CPU 编号映射为硬件 ID（MPIDR 值）
 *
 * @param cpu 逻辑 CPU 编号
 * @param hwid 输出参数，写入 smp_logical_map[cpu] 对应的硬件 ID
 * @return 恒返回 VMM_OK
 */
int arch_smp_map_hwid(uint32_t cpu, uint64_t *hwid)
{
    *hwid = smp_logical_map(cpu);
    return VMM_OK;
}

/**
 * @brief 依据设备树初始化所有 CPU 的逻辑-硬件 ID 映射
 *
 * 初始化全部 SMP 操作集后扫描 cpus 节点：先定位启动 CPU 并建立其
 * 映射，再为其余 CPU 校验 reg 属性（去重、掩码），读取 enable-method
 * 并调用 cpu_init 回调填入 smp_logical_map，最后将有效 CPU 标记为
 * possible。核心数超过 CONFIG_CPU_COUNT 时截断。
 *
 * @return 成功返回 VMM_OK；找不到 cpus 节点返回 VMM_ERR_NOTAVAIL；
 *         找不到启动 CPU 或设备树缺少启动 CPU MPIDR 返回 VMM_ERR_NODEV
 */
int __init arch_smp_init_cpus(void)
{
    int                     rc;
    const char             *str;
    physical_addr_t         hwid;
    uint32_t                i, cpus_count = 0, cpu = 1;
    bool                    bootcpu_valid = false;
    vmm_device_tree_node_t *dn, *cpus;

    smp_init_ops();

    cpus = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING "cpus");

    if (!cpus) {
        vmm_printf("%s: Failed to find cpus node\n", __func__);
        return VMM_ERR_NOTAVAIL;
    }

    dn = NULL;
    vmm_device_tree_for_each_child(dn, cpus)
    {
        str = NULL;
        rc  = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME, &str);

        if (rc || !str) {
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU)) {
            continue;
        }

        cpus_count++;
    }

    dn = NULL;
    vmm_device_tree_for_each_child(dn, cpus)
    {
        str = NULL;
        rc  = vmm_device_tree_read_string(dn, VMM_DEVICE_TREE_DEVICE_TYPE_ATTR_NAME, &str);

        if (rc || !str) {
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU)) {
            continue;
        }

        rc = vmm_device_tree_read_physaddr(dn, VMM_DEVICE_TREE_REG_ATTR_NAME, &hwid);

        if ((rc == VMM_OK) && ((cpus_count < 2) || (hwid == (read_mpidr() & MPIDR_HWID_BITMASK)))) {
            smp_logical_map(0) = hwid;
            break;
        }
    }

    if (!dn) {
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

        if (rc || !str) {
            continue;
        }

        if (strcmp(str, VMM_DEVICE_TREE_DEVICE_TYPE_VAL_CPU)) {
            continue;
        }

        /*
         * A cpu node with missing "reg" property is
         * considered invalid to build a smp_logical_map
         * entry.
         */
        rc = vmm_device_tree_read_physaddr(dn, VMM_DEVICE_TREE_REG_ATTR_NAME, &hwid);

        if (rc) {
            vmm_printf("%s: missing reg property\n", dn->name);
            goto next;
        }

        /*
         * Non affinity bits must be set to 0 in the DT
         */
        if (hwid & ~MPIDR_HWID_BITMASK) {
            vmm_printf("%s: invalid reg property\n", dn->name);
            goto next;
        }

        /*
         * Duplicate MPIDRs are a recipe for disaster. Scan
         * all initialized entries and check for
         * duplicates. If any is found just ignore the cpu.
         * smp_logical_map was initialized to MPIDR_INVALID to
         * avoid matching valid MPIDR values.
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
         * The numbering scheme requires that the boot CPU
         * must be assigned logical id 0. Record it so that
         * the logical map built from DT is validated and can
         * be used.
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
             * smp_logical_map has already been
             * initialized and the boot cpu doesn't need
             * the enable-method so continue without
             * incrementing cpu.
             */
            continue;
        }

        if (cpu >= CONFIG_CPU_COUNT) {
            goto next;
        }

        if (smp_read_ops(dn, cpu) != 0) {
            goto next;
        }

        if (smp_cpu_ops[cpu]->cpu_init(dn, cpu)) {
            goto next;
        }

        DPRINTF("%s: smp logical map CPU%0 -> HWID 0x%llx\n", __func__, cpu, hwid);
        smp_logical_map(cpu) = hwid;
    next:
        cpu++;
    }

    /* De-reference cpus node */
    vmm_device_tree_dref_node(cpus);

    /* sanity check */
    if (cpu > CONFIG_CPU_COUNT) {
        vmm_printf(
            "%s: no. of cores (%d) greater than configured"
            " maximum of %d - clipping\n",
            __func__, cpu, CONFIG_CPU_COUNT);
    }

    if (!bootcpu_valid) {
        vmm_printf(
            "%s: DT missing boot CPU MPIDR, not enabling"
            " secondaries\n",
            __func__);
        return VMM_ERR_NODEV;
    }

    /*
     * All the cpus that made it to the smp_logical_map have been
     * validated so set them as possible cpus.
     */
    for (i = 0; i < CONFIG_CPU_COUNT; i++) {
        if (smp_logical_map(i) != MPIDR_INVALID) {
            vmm_set_cpu_possible(i, TRUE);
        }
    }

    return VMM_OK;
}

/**
 * @brief 准备次级 CPU（上线前的初始化）
 *
 * 对每个 possible CPU（跳过自身与无操作集者）调用 cpu_prepare 回调，
 * 成功则标记为 present；最多上线 max_cpus - 1 个额外 CPU。
 * max_cpus <= 1（等效单核）时直接返回。
 *
 * @param max_cpus 允许上线的最大 CPU 数（含启动 CPU）
 * @return 恒返回 VMM_OK
 */
int __init arch_smp_prepare_cpus(uint32_t max_cpus)
{
    int      err;
    uint32_t cpu;

    /* Don't bother if we're effectively UP */
    if (max_cpus <= 1) {
        return VMM_OK;
    }

    /*
     * Initialise the present map (which describes the set of CPUs
     * actually populated at the present time) and release the
     * secondaries from the bootloader.
     *
     * Make sure we online at most (max_cpus - 1) additional CPUs.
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

        if (!smp_cpu_ops[cpu]) {
            continue;
        }

        err = smp_cpu_ops[cpu]->cpu_prepare(cpu);

        if (err) {
            continue;
        }

        vmm_set_cpu_present(cpu, TRUE);
        max_cpus--;
    }

    return VMM_OK;
}

/**
 * @brief 启动指定的次级 CPU
 *
 * 先写入逻辑 CPU ID 供次级核读取，再调用其 cpu_boot 回调；
 * 等待 10ms 后将逻辑 ID 恢复为无效值（CONFIG_CPU_COUNT）。
 *
 * @param cpu 待启动的逻辑 CPU 编号
 * @return 返回 cpu_boot 回调的结果；操作集无 cpu_boot 回调时返回 VMM_ERR_NOSYS
 */
int __init arch_smp_start_cpu(uint32_t cpu)
{
    int rc;

    /* Update logical ID */
    smp_write_logical_id(cpu);

    /* Boot SMP callback */
    if (smp_cpu_ops[cpu]->cpu_boot) {
        rc = smp_cpu_ops[cpu]->cpu_boot(cpu);
    } else {
        rc = VMM_ERR_NOSYS;
    }

    /* Wait 10ms before setting logical ID invalid */
    vmm_udelay(10000);

    /* Set logical ID to invalid value */
    smp_write_logical_id(CONFIG_CPU_COUNT);

    return rc;
}

/**
 * @brief 当前 CPU 启动完成后的 SMP 收尾回调
 *
 * @details 取当前逻辑 CPU 编号，若其 SMP 操作集提供 cpu_postboot 回调则调用，
 *          典型用途是清除 pen_release 等启动握手标志。
 */
void __cpuinit arch_smp_postboot(void)
{
    uint32_t cpu = vmm_smp_processor_id();

    /* Postboot SMP callback */
    if (smp_cpu_ops[cpu]->cpu_postboot) {
        smp_cpu_ops[cpu]->cpu_postboot();
    }
}
