/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file arm_mptimer_emulator.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM MP 私有定时器/看门狗模拟器导出 API
 */
#ifndef __ARM_MPTIMER_EMULATOR_H__
#define __ARM_MPTIMER_EMULATOR_H__
#include "arch_types.h"
#include "vmm_manager.h"
#include "vmm_types.h"

/** 状态结构体对模拟器内部私有，此处仅作前向声明 */
struct mptimer_state;
struct vmm_emulate_device;
typedef struct vmm_emulate_device vmm_emulate_device_t;

/**
 * @brief 写入 MPTimer 私有外设寄存器
 *
 * @note   依据当前调度上下文中的 vCPU 选择对应 CPU 的定时器/看门狗实例
 */
int mptimer_reg_write(struct mptimer_state *s, uint32_t offset, uint32_t src_mask, uint32_t src);

/**
 * @brief 读取 MPTimer 私有外设寄存器
 *
 *
 */
int mptimer_reg_read(struct mptimer_state *s, uint32_t offset, uint32_t *dst);

/**
 * @brief 复位 MPTimer 状态
 *
 * @note   停止全部定时器/看门狗宿主事件并清零寄存器状态，
 *         复位后把客户机中断电平降为 0
 */
int mptimer_state_reset(struct mptimer_state *mpt);

/**
 * @brief 分配并初始化 MPTimer 状态
 *
 * @note  形参与返回值语义见 arm_mptimer.c 中该函数定义处的注释
 */
struct mptimer_state *mptimer_state_alloc(
    struct vmm_guest *guest, vmm_emulate_device_t *edev, uint32_t num_cpu, uint32_t periphclk, uint32_t timer_irq, uint32_t wdt_irq);

/**
 * @brief 释放 MPTimer 状态
 *
 */
int mptimer_state_free(struct mptimer_state *s);

#endif /* __ARM_MPTIMER_EMULATOR_H__ */
