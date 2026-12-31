/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_switch.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief RISC-V 底层 VCPU 浮点与向量上下文保存/恢复接口
 *
 * @details 这些接口由汇编实现，直接操作 F/D 扩展浮点寄存器与 RVV 向量
 *          寄存器，供 VCPU 浮点/向量状态的保存与恢复路径调用。
 */

#ifndef _CPU_VCPU_SWITCH_H__
#define _CPU_VCPU_SWITCH_H__

#include <vmm_types.h>

struct riscv_priv_fp_f;

/**
 * @brief 保存 F 扩展浮点上下文
 *
 * @param f 指向 F 扩展浮点私有区的指针
 */
void __cpu_vcpu_fp_f_save(struct riscv_priv_fp_f *f);

/**
 * @brief 恢复 F 扩展浮点上下文
 *
 * @param f 指向 F 扩展浮点私有区的指针
 */
void __cpu_vcpu_fp_f_restore(struct riscv_priv_fp_f *f);

struct riscv_priv_fp_d;

/**
 * @brief 保存 D 扩展浮点上下文
 *
 * @param d 指向 D 扩展浮点私有区的指针
 */
void __cpu_vcpu_fp_d_save(struct riscv_priv_fp_d *d);

/**
 * @brief 恢复 D 扩展浮点上下文
 *
 * @param d 指向 D 扩展浮点私有区的指针
 */
void __cpu_vcpu_fp_d_restore(struct riscv_priv_fp_d *d);

struct riscv_priv_rvv;

/**
 * @brief 保存 RVV 向量上下文
 *
 * @param rvv 指向 RVV 私有区的指针
 */
void __cpu_vcpu_rvv_save(struct riscv_priv_rvv *rvv);

/**
 * @brief 恢复 RVV 向量上下文
 *
 * @param rvv 指向 RVV 私有区的指针
 */
void __cpu_vcpu_rvv_restore(struct riscv_priv_rvv *rvv);

#endif
