/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file gpio_sync.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief GPIO emulator sync interface header
 */
#ifndef __GPIO_SYNC_H__
#define __GPIO_SYNC_H__

#include <vmm_types.h>

/**
 * @brief          GPIO 模拟器与前级驱动之间的同步类型
 *
 * @details        作为 gpio_sync 消息的类型字段，决定同步的是方向还是数值。
 */
enum gpio_emu_sync_types {
    GPIO_EMU_SYNC_DIRECTION_IN = 0, /**< 同步为输入方向 */
    GPIO_EMU_SYNC_DIRECTION_OUT, /**< 同步为输出方向 */
    GPIO_EMU_SYNC_VALUE, /**< 同步引脚电平数值 */
};

/**
 * @brief          一路 GPIO 同步通道描述
 *
 * @details        记录触发同步所用的中断号，供 GPIO 模拟器与外部
 *                 （宿主或另一模拟器）交换引脚状态。
 */
struct gpio_emu_sync {
    uint32_t irq; /**< 状态变化时触发的中断号 */
};

#endif
