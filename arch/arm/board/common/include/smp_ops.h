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
 * @file smp_ops.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Common SMP operations interface
 */
#ifndef __SMP_OPS_H_
#define __SMP_OPS_H_

#include <vmm_device_tree.h>

extern physical_addr_t __smp_logical_map[];
#define smp_logical_map(cpu) __smp_logical_map[(cpu)]

/**
 * Callback operations for SMP CPUs.
 *
 * @name:   Name of the property as appears in a devicetree cpu node's
 *      enable-method property.
 * @ops_init:   Initialization for SMP OPS.
 * @cpu_init:   Reads any data necessary for a specific enable-method from the
 *      devicetree, for a given cpu node and proposed logical id.
 * @cpu_prepare: Early one-time preparation step for a cpu. If there is a
 *      mechanism for doing so, tests whether it is possible to boot
 *      the given CPU.
 * @cpu_boot:   Boots a cpu into the kernel.
 * @cpu_postboot: Optionally, perform any post-boot cleanup or necesary
 *      synchronisation. Called from the cpu being booted.
 */
struct smp_operations {
    const char *name;
    void (*ops_init)(void);
    int (*cpu_init)(vmm_device_tree_node_t *, uint32_t);
    int (*cpu_prepare)(uint32_t);
    int (*cpu_boot)(uint32_t);
    void (*cpu_postboot)(void);
};

#define SMP_OPS_DECLARE(name, ops) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "smp_ops", "", "", "", ops)

/**
 * @brief 写入 start_secondary_pen_release 并保证其全局可见
 *
 * @param val 要写入的 pen release 值
 */
void     smp_write_pen_release(uint64_t val);

/**
 * @brief 读取 start_secondary_pen_release 的当前值
 *
 * @return 返回 pen release 的当前值（初始为 MPIDR_INVALID）
 */
uint64_t smp_read_pen_release(void);

/**
 * @brief 写入 start_secondary_smp_id 并保证其全局可见
 *
 * @param val 要写入的逻辑 CPU ID（secondary SMP id）值
 */
void     smp_write_logical_id(uint64_t val);

/**
 * @brief 读取 start_secondary_smp_id 的当前值
 *
 * @return 返回逻辑 CPU ID 的当前值（初始为 0）
 */
uint64_t smp_read_logical_id(void);

#endif
