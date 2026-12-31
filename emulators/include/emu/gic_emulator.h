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
 * @file gic_emulator.h
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 通用中断控制器（GIC）模拟器导出 API
 */
#ifndef __GIC_EMULATOR_H__
#define __GIC_EMULATOR_H__
#include "arch_types.h"
#include "vmm_manager.h"
#include "vmm_types.h"

/** 状态结构体对模拟器内部私有，此处仅作前向声明 */
struct gic_state;

/**
 * @brief GIC 硬件版本类型
 *
 * @note 不同版本决定寄存器布局及 distributor/CPU 接口区域偏移
 */
enum gic_type {
    GIC_TYPE_ARM11MPCORE,   /**< ARM11 MPCore 私有外设 GIC */
    GIC_TYPE_REALVIEW,      /**< RealView 平台 GIC */
    GIC_TYPE_VEXPRESS,      /**< Versatile Express 平台 GIC */
    GIC_TYPE_VEXPRESS_V2,   /**< Versatile Express 平台 GIC v2 */
    GIC_TYPE_VIRT,          /**< virt 虚拟平台 GIC */
};

/**
 * @brief 写入 GIC 寄存器
 *
 */
int gic_reg_write(struct gic_state *s, physical_addr_t offset, uint32_t src_mask, uint32_t src);

/**
 * @brief 读取 GIC 寄存器
 *
 *
 */
int gic_reg_read(struct gic_state *s, physical_addr_t offset, uint32_t *dst);

/**
 * @brief 复位 GIC 状态
 *
 * @note   清除所有中断的使能/挂起/活跃/模式/触发标记（不重置电平），
 *         按 GIC 类型重置各 CPU 优先级屏蔽与运行状态，SGI（0~15）
 *         重新置为使能且电平触发，最后关闭 distributor 全局使能
 */
int gic_state_reset(struct gic_state *s);

/**
 * @brief 分配并初始化 GIC 状态
 *
 * @note  形参与返回值语义见 gic.c 中该函数定义处的注释
 */
struct gic_state *gic_state_alloc(
    const char *name, struct vmm_guest *guest, enum gic_type type, uint32_t num_cpu, bool is_child_pic, uint32_t base_irq, uint32_t num_irq,
    uint32_t parent_irq);

/**
 * @brief 释放 GIC 状态
 *
 * @note 先注销本 GIC 占用的全部 IRQ chip 再释放状态内存
 */
int gic_state_free(struct gic_state *s);

#endif
