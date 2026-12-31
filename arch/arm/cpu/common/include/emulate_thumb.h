/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file emulate_thumb.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief header file to emulate Thumb instructions
 */
#ifndef _EMULATE_THUMB_H__
#define _EMULATE_THUMB_H__

#include <vmm_types.h>

/**
 * @brief 模拟 Thumb 指令（尚未实现，直接挂起虚拟 CPU）
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 的寄存器上下文
 * @param inst 待模拟的 Thumb 指令编码
 * @return vcpu 为空或不是普通 VCPU 时返回 VMM_ERR_FAIL；
 *         否则挂起该 VCPU 后返回 VMM_OK
 */
int emulate_thumb_inst(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t inst);

#endif
