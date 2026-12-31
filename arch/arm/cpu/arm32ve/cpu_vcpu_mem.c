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
 * @brief 模拟虚拟 CPU 对客户机内存的读访问
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组；依据 CPSR.BE 位决定数据端序
 * @param addr 客户机虚拟地址，经硬件页表转换为客户机物理地址
 * @param dst 输出缓冲区；读取失败时填 0（长度非法时不写入）
 * @param dst_len 读取长度，仅支持 1、2、4 字节
 * @param force_unprivate 是否强制非私有访问（未使用）
 * @return 成功返回 0；长度非法返回 VMM_ERR_FAIL；否则返回设备模拟读取的结果
 *
 * @details 先用 virtualAddr_to_physicalAddr 转换地址并从 PAR 寄存器取物理基址，
 *          保留虚拟地址低 12 位偏移，再按长度调用 vmm_device_emulate_emulate_read。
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
    if (regs->cpsr & CPSR_BE_ENABLED) {
        data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
    } else {
        data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
    }

    /* Determine guest physical address */
    virtualAddr_to_physicalAddr_c_pr(addr);
    guest_pa = read_par64();
    guest_pa &= PAR64_PA_MASK;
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
 * @brief 模拟虚拟 CPU 对客户机内存的写访问
 *
 * @param vcpu 虚拟 CPU 指针
 * @param regs 虚拟 CPU 当前寄存器组；依据 CPSR.BE 位决定数据端序
 * @param addr 客户机虚拟地址，经硬件页表转换为客户机物理地址
 * @param src 输入缓冲区，按长度取其首地址处的数据
 * @param src_len 写入长度，仅支持 1、2、4 字节
 * @param force_unprivate 是否强制非私有访问（未使用）
 * @return 成功返回 0；长度非法返回 VMM_ERR_FAIL；否则返回设备模拟写入的结果
 *
 * @details 地址转换方式与 cpu_vcpu_mem_read 相同，随后按长度调用
 *          vmm_device_emulate_emulate_write 完成写入。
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
    if (regs->cpsr & CPSR_BE_ENABLED) {
        data_endian = VMM_DEVICE_EMULATE_BIG_ENDIAN;
    } else {
        data_endian = VMM_DEVICE_EMULATE_LITTLE_ENDIAN;
    }

    /* Determine guest physical address */
    virtualAddr_to_physicalAddr_c_pr(addr);
    guest_pa = read_par64();
    guest_pa &= PAR64_PA_MASK;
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
 * @brief 带排他语义的客户机内存读模拟（ARM32-VE 不支持）
 *
 * @param vcpu 虚拟 CPU 指针（未使用）
 * @param regs 虚拟 CPU 当前寄存器组（未使用）
 * @param addr 客户机虚拟地址（未使用）
 * @param dst 输出缓冲区（未使用）
 * @param dst_len 读取长度（未使用）
 * @param force_unprivate 是否强制非私有访问（未使用）
 * @return 始终返回 VMM_ERR_FAIL
 */
int cpu_vcpu_mem_readex(vmm_vcpu_t *vcpu, arch_regs_t *regs, virtual_addr_t addr, void *dst, uint32_t dst_len, bool force_unprivate)
{
    /* Not supported */
    return VMM_ERR_FAIL;
}

/**
 * @brief 带排他语义的客户机内存写模拟（ARM32-VE 不支持）
 *
 * @param vcpu 虚拟 CPU 指针（未使用）
 * @param regs 虚拟 CPU 当前寄存器组（未使用）
 * @param addr 客户机虚拟地址（未使用）
 * @param src 输入缓冲区（未使用）
 * @param src_len 写入长度（未使用）
 * @param force_unprivate 是否强制非私有访问（未使用）
 * @return 始终返回 VMM_ERR_FAIL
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
