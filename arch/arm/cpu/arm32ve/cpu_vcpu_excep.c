/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file cpu_vcpu_excep.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Source file for VCPU exception handling
 */

#include <generic_mmu.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>

#include <cpu_inline_asm.h>
#include <cpu_vcpu_emulate.h>
#include <cpu_vcpu_excep.h>
#include <emulate_arm.h>
#include <emulate_thumb.h>

/**
 * @brief 处理 Stage2 转换缺失：为陷入的客户机物理地址建立映射
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 该虚拟 CPU 的寄存器组（未使用）
 * @param fipa 陷入的客户机物理地址（faulting intermediate physical address）
 *
 * @return 成功返回 VMM_OK；guest 物理映射失败、可用尺寸不足或
 *         重新检查映射失败时返回相应错误码
 *
 * @details 先按 L3 块大小请求映射；若区域为 RAM/ROM，则尝试提升为
 *          L2、L1 大块映射。随后写入 Stage2 页表；并发 SMP 客户机上
 *          mmu_map_page() 失败时重新查询该页，若已被其他 VCPU 映射
 *          则视为成功。
 */
static int cpu_vcpu_stage2_map(vmm_vcpu_t *vcpu, arch_regs_t *regs, physical_addr_t fipa)
{
    int             rc, rc1;
    uint32_t        reg_flags = 0x0, pg_reg_flags = 0x0;
    struct mmu_page pg;
    physical_addr_t inaddr, outaddr;
    physical_size_t size, availsz;

    memset(&pg, 0, sizeof(pg));

    inaddr = fipa & TTBL_L3_MAP_MASK;
    size   = TTBL_L3_BLOCK_SIZE;

    rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

    if (rc) {
        return rc;
    }

    if (availsz < TTBL_L3_BLOCK_SIZE) {
        return VMM_ERR_FAIL;
    }

    pg.ia        = inaddr;
    pg.size      = size;
    pg.oa        = outaddr;
    pg_reg_flags = reg_flags;

    if (reg_flags & (VMM_REGION_IS_RAM | VMM_REGION_IS_ROM)) {
        inaddr = fipa & TTBL_L2_MAP_MASK;
        size   = TTBL_L2_BLOCK_SIZE;
        rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

        if (!rc && (availsz >= TTBL_L2_BLOCK_SIZE)) {
            pg.ia        = inaddr;
            pg.size      = size;
            pg.oa        = outaddr;
            pg_reg_flags = reg_flags;
        }

        inaddr = fipa & TTBL_L1_MAP_MASK;
        size   = TTBL_L1_BLOCK_SIZE;
        rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

        if (!rc && (availsz >= TTBL_L1_BLOCK_SIZE)) {
            pg.ia        = inaddr;
            pg.size      = size;
            pg.oa        = outaddr;
            pg_reg_flags = reg_flags;
        }
    }

    arch_mmu_pgflags_set(&pg.flags, MMU_STAGE2, pg_reg_flags);

    /* Try to map the page in Stage2 */
    rc = mmu_map_page(arm_guest_private(vcpu->guest)->ttbl, &pg);

    if (rc) {
        /* On SMP Guest, two different VCPUs may try to map same
         * Guest region in Stage2 at the same time. This may cause
         * mmu_map_page() to fail for one of the Guest VCPUs.
         *
         * To take care of this situation, we recheck Stage2 mapping
         * when mmu_map_page() fails.
         */
        memset(&pg, 0, sizeof(pg));
        rc1 = mmu_get_page(arm_guest_private(vcpu->guest)->ttbl, fipa, &pg);

        if (rc1) {
            return rc1;
        }

        rc = VMM_OK;
    }

    return rc;
}

/**
 * @brief 处理虚拟 CPU 的取指异常（instruction abort）
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 该虚拟 CPU 的寄存器组
 * @param il 指令长度字段（未使用）
 * @param iss 异常综合征字段，用于判别故障类型
 * @param ifar 陷入的虚拟地址（未使用）
 * @param fipa 陷入的客户机物理地址
 *
 * @return 转换故障时返回 Stage2 建映射的结果；其他故障类型
 *         返回 VMM_ERR_FAIL
 */
int cpu_vcpu_inst_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, virtual_addr_t ifar, physical_addr_t fipa)
{
    switch (iss & ISS_ABORT_FSR_MASK) {
        case FSR_TRANS_FAULT_LEVEL1:
        case FSR_TRANS_FAULT_LEVEL2:
        case FSR_TRANS_FAULT_LEVEL3:
            return cpu_vcpu_stage2_map(vcpu, regs, fipa);

        default:
            break;
    };

    return VMM_ERR_FAIL;
}

/**
 * @brief 处理虚拟 CPU 的数据异常（data abort）
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 该虚拟 CPU 的寄存器组（用于取 PC 与 CPSR）
 * @param il 指令长度字段，传给 load/store 模拟例程
 * @param iss 异常综合征字段，用于判别故障类型与读写方向
 * @param dfar 陷入的虚拟地址（未使用）
 * @param fipa 陷入的客户机物理地址
 *
 * @return 转换故障时返回 Stage2 建映射的结果；访问故障时返回指令
 *         模拟（emulate_arm_inst/emulate_thumb_inst）或
 *         load/store 模拟的结果；读取指令失败或其他故障类型
 *         返回 VMM_ERR_FAIL
 */
int cpu_vcpu_data_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, virtual_addr_t dfar, physical_addr_t fipa)
{
    uint32_t        read_count, inst;
    physical_addr_t inst_pa;

    switch (iss & ISS_ABORT_FSR_MASK) {
        case FSR_TRANS_FAULT_LEVEL1:
        case FSR_TRANS_FAULT_LEVEL2:
        case FSR_TRANS_FAULT_LEVEL3:
            return cpu_vcpu_stage2_map(vcpu, regs, fipa);

        case FSR_ACCESS_FAULT_LEVEL1:
        case FSR_ACCESS_FAULT_LEVEL2:
        case FSR_ACCESS_FAULT_LEVEL3:
            if (!(iss & ISS_ABORT_ISV_MASK)) {
                /* Determine instruction physical address */
                virtualAddr_to_physicalAddr_ns_pr(regs->pc);
                inst_pa = read_par64();
                inst_pa &= PAR64_PA_MASK;
                inst_pa |= (regs->pc & 0x00000FFF);

                /* Read the faulting instruction */
                /* FIXME: Should this be cacheable memory access ? */
                read_count = vmm_host_memory_read(inst_pa, &inst, sizeof(inst), TRUE);

                if (read_count != sizeof(inst)) {
                    return VMM_ERR_FAIL;
                }

                if (regs->cpsr & CPSR_THUMB_ENABLED) {
                    return emulate_thumb_inst(vcpu, regs, inst);
                } else {
                    return emulate_arm_inst(vcpu, regs, inst);
                }
            } else {
                /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (iss & ISS_ABORT_WNR_MASK) {
                    return cpu_vcpu_emulate_store(vcpu, regs, il, iss, fipa);
                } else {
                    return cpu_vcpu_emulate_load(vcpu, regs, il, iss, fipa);
                }
            }

        default:
            break;
    };

    return VMM_ERR_FAIL;
}
