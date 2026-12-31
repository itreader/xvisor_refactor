/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file cpu_vcpu_ptrauth.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Header file for VCPU Pointer Authentication
 */
#ifndef _CPU_VCPU_PTRAUTH_H__
#define _CPU_VCPU_PTRAUTH_H__

#include <vmm_char_device.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 保存指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，密钥值写入其私有 ptrauth 区域；
 *             未开启 ARM_FEATURE_PTRAUTH 特性时不做任何操作
 */
void cpu_vcpu_ptrauth_save(vmm_vcpu_t *vcpu);

/**
 * @brief 恢复指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，从其私有 ptrauth 区域取回密钥值写回硬件；
 *             未开启 ARM_FEATURE_PTRAUTH 特性时不做任何操作
 */
void cpu_vcpu_ptrauth_restore(vmm_vcpu_t *vcpu);

/**
 * @brief 打印指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param cdev 输出寄存器表格的字符设备（终端）
 * @param vcpu 目标虚拟 CPU，输出其私有 ptrauth 区域中缓存的 EL1 密钥
 *             寄存器值；未开启 ARM_FEATURE_PTRAUTH 特性时无任何输出
 */
void cpu_vcpu_ptrauth_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu);

/**
 * @brief 初始化指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU，其私有 ptrauth 区域被清零，并可能在 HCR
 *             中置起 HCR_APL、HCR_APK 位；宿主硬件不支持地址认证时
 *             会清除该 VCPU 的 ARM_FEATURE_PTRAUTH 特性
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_ptrauth_init(vmm_vcpu_t *vcpu);

/**
 * @brief 反初始化指定虚拟 CPU 的指针认证（PTRAUTH）上下文
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @return 固定返回 VMM_OK
 */
int cpu_vcpu_ptrauth_deinit(vmm_vcpu_t *vcpu);

#endif /* _CPU_VCPU_PTRAUTH_H__ */
