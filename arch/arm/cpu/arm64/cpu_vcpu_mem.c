/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file cpu_vcpu_mem.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief This source file is for VCPU memory read/write emulation
 */

#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_mem.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>

/**
 * @brief 读取 VCPU 客户机内存（按字节宽度仿存）
 *
 * @param vcpu 发起访存的 VCPU
 * @param regs 该 VCPU 的寄存器组，用于判定 AArch32/AArch64 及访存端序
 * @param addr 客户机虚拟地址，先经 AT 指令转换为客户机物理地址再仿存
 * @param dst 读取结果落地缓冲区；转换或仿存失败时按宽度填 0
 * @param dst_len 读取字节数，仅支持 1/2/4，其它长度返回失败
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return VMM_OK 读取成功；其它值为设备仿存或长度非法返回的错误码
 */
int cpu_vcpu_mem_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *dst, uint32_t dst_len, bool force_unprivate)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32;
    physical_addr_t                    guest_pa;
    enum vmm_device_emulate_endianness data_endian;

    /* Determine data endianness */
    if (regs->pstate & PSR_MODE32) { /* Aarch32 VCPU */
        if (regs->pstate & CPSR_BE_ENABLED) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    } else { /* Aarch64 VCPU */
        if (arm_private(vcpu)->sysregs.sctlr_el1 & SCTLR_EE_MASK) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    }

    /* Determine guest physical address */
    virtualAddr_to_physicalAddr_at(VA2PA_STAGE1, VA2PA_EL1, VA2PA_RD, addr);
    guest_pa = mrs(par_el1);
    guest_pa &= PAR_PA_MASK;
    guest_pa |= (addr & 0x00000FFF);

    /* Do guest memory read */
    switch (dst_len) {
        case 1:
            rc                = vmm_device_emulate_emulate_read(vcpu, guest_pa, &data8, sizeof(data8), data_endian);
            *((uint8_t *)dst) = (!rc) ? data8 : 0;
            break;

        case 2:
            rc                 = vmm_device_emulate_emulate_read(vcpu, guest_pa, &data16, sizeof(data16), data_endian);
            *((uint16_t *)dst) = (!rc) ? data16 : 0;
            break;

        case 4:
            rc                 = vmm_device_emulate_emulate_read(vcpu, guest_pa, &data32, sizeof(data32), data_endian);
            *((uint32_t *)dst) = (!rc) ? data32 : 0;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    return rc;
}

/**
 * @brief 写入 VCPU 客户机内存（按字节宽度仿存）
 *
 * @param vcpu 发起访存的 VCPU
 * @param regs 该 VCPU 的寄存器组，用于判定 AArch32/AArch64 及访存端序
 * @param addr 客户机虚拟地址，先经 AT 指令转换为客户机物理地址再仿存
 * @param src 待写入数据的来源缓冲区
 * @param src_len 写入字节数，仅支持 1/2/4，其它长度返回失败
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return VMM_OK 写入成功；其它值为设备仿存或长度非法返回的错误码
 */
int cpu_vcpu_mem_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *src, uint32_t src_len, bool force_unprivate)
{
    int                                rc;
    uint8_t                            data8;
    uint16_t                           data16;
    uint32_t                           data32;
    physical_addr_t                    guest_pa;
    enum vmm_device_emulate_endianness data_endian;

    /* Determine data endianness */
    if (regs->pstate & PSR_MODE32) { /* Aarch32 VCPU */
        if (regs->pstate & CPSR_BE_ENABLED) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    } else { /* Aarch64 VCPU */
        if (arm_private(vcpu)->sysregs.sctlr_el1 & SCTLR_EE_MASK) {
            data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
        } else {
            data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
        }
    }

    /* Determine guest physical address */
    virtualAddr_to_physicalAddr_at(VA2PA_STAGE1, VA2PA_EL1, VA2PA_WR, addr);
    guest_pa = mrs(par_el1);
    guest_pa &= PAR_PA_MASK;
    guest_pa |= (addr & 0x00000FFF);

    /* Do guest memory read */
    switch (src_len) {
        case 1:
            data8 = *((uint8_t *)src);
            rc    = vmm_device_emulate_emulate_write(vcpu, guest_pa, &data8, sizeof(data8), data_endian);
            break;

        case 2:
            data16 = *((uint16_t *)src);
            rc     = vmm_device_emulate_emulate_write(vcpu, guest_pa, &data16, sizeof(data16), data_endian);
            break;

        case 4:
            data32 = *((uint32_t *)src);
            rc     = vmm_device_emulate_emulate_write(vcpu, guest_pa, &data32, sizeof(data32), data_endian);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    return rc;
}

/**
 * @brief 独占读取（Read-Exclusive）VCPU 客户机内存
 *
 * @param vcpu 发起访存的 VCPU（当前实现未使用）
 * @param regs 该 VCPU 的寄存器组（当前实现未使用）
 * @param addr 客户机虚拟地址（当前实现未使用）
 * @param dst 读取结果落地缓冲区（当前实现未使用）
 * @param dst_len 读取字节数（当前实现未使用）
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return 固定返回 VMM_ERR_FAIL（本架构未实现独占读）
 */
int cpu_vcpu_mem_readex(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *dst, uint32_t dst_len, bool force_unprivate)
{
    /* Not supported */
    return VMM_ERR_FAIL;
}

/**
 * @brief 独占写入（Write-Exclusive）VCPU 客户机内存
 *
 * @param vcpu 发起访存的 VCPU（当前实现未使用）
 * @param regs 该 VCPU 的寄存器组（当前实现未使用）
 * @param addr 客户机虚拟地址（当前实现未使用）
 * @param src 待写入数据的来源缓冲区（当前实现未使用）
 * @param src_len 写入字节数（当前实现未使用）
 * @param force_unprivate 是否强制按非私有内存处理（当前实现未使用）
 * @return 固定返回 VMM_ERR_FAIL（本架构未实现独占写）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int cpu_vcpu_mem_writeex(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *src, uint32_t src_len, bool force_unprivate)
{
    /* Not supported */
    return VMM_ERR_FAIL;
}
