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
 * @file cpu_smp_ops.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用 RISC-V SMP 操作接口
 */
#ifndef __CPU_SMP_OPS_H__
#define __CPU_SMP_OPS_H__

#include <vmm_device_tree.h>

/** @brief 逻辑 CPU 号到 HART ID（硬件 ID）的映射表 */
extern physical_addr_t __smp_logical_map[];
/**
 * @brief 查询指定逻辑 CPU 号对应的 HART ID
 *
 * @param cpu 逻辑 CPU 号
 */
#define smp_logical_map(cpu) __smp_logical_map[(cpu)]

/** @brief 无效的 HART ID，用于标记逻辑映射表项尚未填充 */
#define HARTID_INVALID       -1
/** @brief HART ID 有效位掩码（32 位硬件 ID） */
#define HARTID_HWID_BITMASK  0xffffffffU

/**
 * @brief SMP CPU 启动方式的操作回调集合
 *
 * @details 每种 SMP 启动方式（如默认的 pen release 唤醒、SBI HSM）提供
 * 一套回调，由通用 SMP 代码在枚举/启动 CPU 时调用。
 */
struct smp_operations {
    /** @brief SMP 操作集合的名称 */
    const char *name;
    /** @brief SMP 操作初始化 */
    void (*ops_init)(void);
    /** @brief 从设备树中读取指定启动方式所需的数据，参数为 CPU 节点与拟分配的逻辑 ID */
    int (*cpu_init)(vmm_device_tree_node_t *, uint32_t);
    /** @brief 早期一次性准备工作，判断指定 CPU 是否可以被启动 */
    int (*cpu_prepare)(uint32_t);
    /** @brief 启动指定 CPU 并使其进入本虚拟机监控器 */
    int (*cpu_boot)(uint32_t);
    /** @brief 可选：在被启动的 CPU 上执行启动后清理或必要的同步 */
    void (*cpu_postboot)(void);
};

/** @brief 默认的 SMP 操作集合（通过 pen release 标志唤醒从处理器） */
extern struct smp_operations smp_default_ops;
/** @brief 基于 SBI HSM 扩展的 SMP 操作集合 */
extern struct smp_operations smp_sbi_ops;

/**
 * @brief 判断当前平台是否支持基于 SBI 的 SMP 启动
 *
 * @return 支持返回 TRUE，否则返回 FALSE
 */
bool smp_sbi_ops_available(void);

/**
 * @brief 写入从 CPU 释放（pen release）标志
 *
 * @param val 待写入的值，通常为目标 HART ID 或 HARTID_INVALID
 */
void     smp_write_pen_release(uint64_t val);
/**
 * @brief 读取从 CPU 释放（pen release）标志
 *
 * @return 当前的 pen release 标志值
 */
uint64_t smp_read_pen_release(void);

/**
 * @brief 写入当前 CPU 的逻辑 ID
 *
 * @param val 逻辑 CPU 号
 */
void     smp_write_logical_id(uint64_t val);
/**
 * @brief 读取当前 CPU 的逻辑 ID
 *
 * @return 逻辑 CPU 号
 */
uint64_t smp_read_logical_id(void);

#endif
