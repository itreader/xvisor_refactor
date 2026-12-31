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
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>

#include <cpu_inline_asm.h>
#include <cpu_vcpu_emulate.h>
#include <cpu_vcpu_excep.h>
#include <cpu_vcpu_helper.h>
#include <emulate_arm.h>
#include <emulate_thumb.h>

/**
 * @brief 为客户机故障 IPA 建立 Stage-2 按需映射
 *
 * @param vcpu 触发 Stage-2 转换故障的虚拟 CPU，用于取得其 Guest 与 Stage-2 页表
 * @param regs 虚拟 CPU 的通用寄存器上下文（本函数未使用）
 * @param fipa 由 HPFAR_EL2 与 FAR_EL2 组合得到的故障 IPA
 *
 * @details 先按 L3 块大小在 Guest 内存区域中查找 fipa 对应的宿主物理地址，
 *          并要求可用长度不小于 L3 块大小；若命中区域为 RAM/ROM，则继续尝试
 *          L2、L1 的更大块映射，以便用更少页表项覆盖更大区域。随后由区域
 *          标志推导 Stage-2 页属性并调用 mmu_map_page() 建页。SMP 客户机中
 *          多个 VCPU 可能同时映射同一区域导致建页失败，此时用 mmu_get_page()
 *          复查该页，若已被映射则同样视为成功。
 * @return 建页成功（或已被其它 VCPU 建好）返回 VMM_OK；区域查找失败返回底层
 *         错误码，覆盖长度不足返回 VMM_ERR_FAIL，复查失败返回复查错误码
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
        vmm_printf("%s: IPA=0x%lx size=0x%lx map failed\n", __func__, inaddr, size);
        return rc;
    }

    if (availsz < TTBL_L3_BLOCK_SIZE) {
        vmm_printf("%s: availsz=0x%lx insufficent for IPA=0x%lx\n", __func__, availsz, inaddr);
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
         * mmu_lpae_map_page() to fail for one of the Guest VCPUs.
         *
         * To take care of this situation, we recheck Stage2 mapping
         * when mmu_lpae_map_page() fails.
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
 * @brief 处理 Stage-2 指令中止异常
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 虚拟 CPU 的通用寄存器上下文
 * @param il 触发异常的指令长度标志（本函数未使用）
 * @param iss ESR_EL2 的 ISS 字段，取其 FSC 判断故障类型
 * @param fipa 硬件捕获的故障 IPA
 *
 * @details ISS 的 FSC 为 Level1/2/3 转换故障时调用 cpu_vcpu_stage2_map()
 *          为该 IPA 建立 Stage-2 映射，其余故障类型不做处理。
 * @return 转换故障返回 Stage-2 建页结果；其它故障类型返回 VMM_ERR_FAIL
 */
int cpu_vcpu_inst_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t fipa)
{
    switch (iss & ISS_ABORT_FSC_MASK) {
        case FSC_TRANS_FAULT_LEVEL1:
        case FSC_TRANS_FAULT_LEVEL2:
        case FSC_TRANS_FAULT_LEVEL3:
            return cpu_vcpu_stage2_map(vcpu, regs, fipa);

        default:
            break;
    };

    return VMM_ERR_FAIL;
}

/**
 * @brief 处理 Stage-2 数据中止异常
 *
 * @param vcpu 触发异常的虚拟 CPU
 * @param regs 虚拟 CPU 的通用寄存器上下文，提供 pc 与 pstate 用于取指和判断指令集
 * @param il 触发异常的指令长度标志，传递给 load/store 模拟例程
 * @param iss ESR_EL2 的 ISS 字段，其 FSC 判断故障类型，ISV/WNR 判断访问方向
 * @param fipa 硬件捕获的故障 IPA
 *
 * @details Level1/2/3 转换故障走 cpu_vcpu_stage2_map() 建页；Level1/2/3 访问
 *          故障中若 ISV 为 0（硬件未给出有效指令信息），先用
 *          virtualAddr_to_physicalAddr_at() 对 regs->pc 做 Stage1/2 翻译，
 *          从 PAR_EL1 取回指令物理地址并读出该指令，按 pstate 的 Thumb 标志
 *          交给 emulate_thumb_inst()/emulate_arm_inst() 模拟；ISV 有效时按
 *          WNR 位分别转调 cpu_vcpu_emulate_store()/cpu_vcpu_emulate_load()。
 *          其它故障类型打印未处理的 FSC 后返回失败。
 * @return 处理成功返回被转调例程的结果（通常为 VMM_OK）；指令读取失败、
 *         建页失败或故障类型未处理返回 VMM_ERR_FAIL 或底层错误码
 */
int cpu_vcpu_data_abort(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t il, uint32_t iss, physical_addr_t fipa)
{
    uint32_t        read_count, inst;
    physical_addr_t inst_pa;

    switch (iss & ISS_ABORT_FSC_MASK) {
        case FSC_TRANS_FAULT_LEVEL1:
        case FSC_TRANS_FAULT_LEVEL2:
        case FSC_TRANS_FAULT_LEVEL3:
            return cpu_vcpu_stage2_map(vcpu, regs, fipa);

        case FSC_ACCESS_FAULT_LEVEL1:
        case FSC_ACCESS_FAULT_LEVEL2:
        case FSC_ACCESS_FAULT_LEVEL3:
            if (!(iss & ISS_ABORT_ISV_MASK)) {
                /* Determine instruction physical address */
                virtualAddr_to_physicalAddr_at(VA2PA_STAGE12, VA2PA_EL1, VA2PA_RD, regs->pc);
                inst_pa = mrs(par_el1);
                inst_pa &= PAR_PA_MASK;
                inst_pa |= (regs->pc & 0x00000FFF);

                /* Read the faulting instruction */
                /* FIXME: Should this be cacheable memory access ? */
                read_count = vmm_host_memory_read(inst_pa, &inst, sizeof(inst), TRUE);

                if (read_count != sizeof(inst)) {
                    return VMM_ERR_FAIL;
                }

                if (regs->pstate & PSR_THUMB_ENABLED) {
                    return emulate_thumb_inst(vcpu, regs, inst);
                } else {
                    return emulate_arm_inst(vcpu, regs, inst);
                }
            }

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

        default:
            vmm_printf("%s: Unhandled FSC=0x%x\n", __func__, iss & ISS_ABORT_FSC_MASK);
            break;
    };

    return VMM_ERR_FAIL;
}
