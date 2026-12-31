/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file hpet.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief Definitions related to HPET.
 *
 * This file has been adapted for Xvisor
 * from Qemu/include/hw/timer/hpet.h
 *
 * Original Copyright:
 * Copyright IBM, Corp. 2008
 *
 * Authors:
 *  Beth Kon   <bkon@us.ibm.com>
 *
 */
#ifndef __HPET_EMUL_H
#define __HPET_EMUL_H

#include <vmm_types.h>

/**
 * @name HPET MMIO 基地址与计时粒度
 * @{
 */
#define HPET_BASE                             0xfed00000 /**< HPET 寄存器窗口基地址 */
#define HPET_CLK_PERIOD                       10000000ULL /* 10000000 femtoseconds == 10ns*/ /**< HPET 计数时钟周期（飞秒，即 10ns/100MHz） */

#define FS_PER_NS                             1000000 /**< 每纳秒包含的飞秒数，用于单位换算 */
#define HPET_MIN_TIMERS                       3 /**< 规范要求的最小比较器数量 */
#define HPET_MAX_TIMERS                       32 /**< 本实现支持的最大比较器数量 */

#define HPET_NUM_IRQ_ROUTES                   32 /**< 路由表可承载的 IRQ 数量 */

#define HPET_LEGACY_PIT_INT                   0 /**< LEGACY 路由位：把 PIT 中断交给 HPET */
#define HPET_LEGACY_RTC_INT                   1 /**< LEGACY 路由位：把 RTC 中断交给 HPET */
/** @} */

/**
 * @name HPET 全局寄存器偏移与通用配置位
 * @{
 */
#define HPET_CFG_ENABLE                       0x001 /**< 全局使能位 */
#define HPET_CFG_LEGACY                       0x002 /**< 遗留 IRQ 路由位 */

#define HPET_ID                               0x000 /**< ID 寄存器（厂商/型号/版本/比较器数） */
#define HPET_PERIOD                           0x004 /**< 计数时钟周期寄存器（飞秒） */
#define HPET_CFG                              0x010 /**< 全局配置寄存器 */
#define HPET_STATUS                           0x020 /**< 全局状态寄存器 */
#define HPET_COUNTER                          0x0f0 /**< 主计数器（64 位） */
#define HPET_TN_CFG                           0x000 /**< 第 n 个比较器配置寄存器相对偏移 */
#define HPET_TN_CMP                           0x008 /**< 第 n 个比较器值寄存器相对偏移 */
#define HPET_TN_ROUTE                         0x010 /**< 第 n 个比较器 IRQ 路由寄存器相对偏移 */
#define HPET_CFG_WRITE_MASK                   0x3 /**< 全局配置寄存器可写位掩码 */
/** @} */

/**
 * @name HPET ID 寄存器中比较器数量字段
 * @{
 */
#define HPET_ID_NUM_TIM_SHIFT                 8 /**< 比较器数量字段起始位 */
#define HPET_ID_NUM_TIM_MASK                  0x1f00 /**< 比较器数量字段掩码（实际数量为该值加 1） */
/** @} */

/**
 * @name 比较器配置寄存器位定义
 * @{
 */
#define HPET_TN_TYPE_LEVEL                    0x002 /**< 电平触发中断 */
#define HPET_TN_ENABLE                        0x004 /**< 比较器中断使能 */
#define HPET_TN_PERIODIC                      0x008 /**< 周期模式（需能力位支持） */
#define HPET_TN_PERIODIC_CAP                  0x010 /**< 支持周期模式能力位 */
#define HPET_TN_SIZE_CAP                      0x020 /**< 支持 64 位比较器能力位 */
#define HPET_TN_SETVAL                        0x040 /**< 周期模式下按 FSB 地址装载初值 */
#define HPET_TN_32BIT                         0x100 /**< 比较器按 32 位回卷 */
#define HPET_TN_INT_ROUTE_MASK                0x3e00 /**< IRQ 路由字段掩码 */
#define HPET_TN_FSB_ENABLE                    0x4000 /**< 定向（FSB）中断投递使能 */
#define HPET_TN_FSB_CAP                       0x8000 /**< 支持定向中断能力位 */
#define HPET_TN_CFG_WRITE_MASK                0x7f4e /**< 比较器配置寄存器可写位掩码 */
#define HPET_TN_INT_ROUTE_SHIFT               9 /**< IRQ 路由字段起始位 */
#define HPET_TN_INT_ROUTE_CAP_SHIFT           32 /**< 路由能力字段在 64 位寄存器中的起始位 */
#define HPET_TN_CFG_BITS_READONLY_OR_RESERVED 0xffff80b1U /**< 只读能力位与保留位合集，写入需屏蔽 */
/** @} */

/**
 * @brief          单个 HPET 事件定时器块（ACPI HPET 表项）
 *
 * @details        用于向游客描述固件可见的 HPET 硬件块信息。
 */
struct hpet_fw_entry {
    uint32_t event_timer_block_id; /**< 事件定时器块编号 */
    uint64_t address; /**< 该定时器块 MMIO 基地址 */
    uint16_t min_tick; /**< 最小计数周期（定时器能力计数器） */
    uint8_t  page_prot; /**< 页面保护属性（ACPI HPET 表定义） */
} __packed;

/**
 * @brief          固件层 HPET 配置表
 *
 * @details        由模拟器在设备探测阶段填写，供 ACPI/固件代码生成 HPET 表。
 */
struct hpet_fw_config {
    uint8_t              count; /**< 有效 HPET 块数量 */
    struct hpet_fw_entry hpet[8]; /**< 各 HPET 块描述项 */
} __packed;

/** @brief 全局 HPET 固件配置实例 */
extern struct hpet_fw_config hpet_cfg;

#endif
