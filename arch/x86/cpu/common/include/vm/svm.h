/**
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @file amd_svm.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Header file for SVM's definition.
 */

#ifndef _AMD_SVM_H__
#define _AMD_SVM_H__

#include <cpu_features.h>
#include <cpu_vm.h>
#include <vm/vmcb.h>
#include <vmm_types.h>

#ifndef __ASSEMBLY__

static inline void clgi(void)
{
    asm volatile("clgi\n\t");
}

static inline void stgi(void)
{
    asm volatile("stgi\n\t");
}

/**
 * @brief 为虚拟 CPU 建立并配置 AMD SVM 运行环境
 *
 * 分配 VMCB 并换算其物理地址，填好拦截位图与 IOBM 基址，把客户机
 * 置为上电状态，登记 svm_run / handle_vcpuexit 运行与退出回调，并对
 * 0x80 端口开启 I/O 拦截以监视 coreboot 调试输出。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，写入 vmcb、vmcb_pa 等字段
 * @return 配置成功返回 VMM_OK；VMCB 地址转换失败时 vmm_panic() 不返回
 */
extern int amd_setup_vm_control(struct vcpu_hw_context *context);

/**
 * @brief 初始化 AMD 平台的 SVM 硬件虚拟化能力
 *
 * 调用 enable_svm() 开启当前 CPU 的 SVM（设置 CR4.SMEPE 并写入
 * MSR_K8_VM_CR、准备好宿主保存区）。
 *
 * @param cpuinfo 当前宿主 CPU 的特性信息，传递给 enable_svm()
 * @return 启用成功返回 VMM_OK；失败记录错误并返回 VMM_ERR_FAIL
 */
extern int amd_init(struct cpuinfo_x86 *cpuinfo);

#endif

#endif /* _AMD_SVM_H__ */
