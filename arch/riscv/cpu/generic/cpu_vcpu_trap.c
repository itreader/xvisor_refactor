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
 * @file cpu_vcpu_trap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU 陷入处理的实现
 *
 * @details 实现陷入重定向、G 阶段页表按需映射、客户机 load/store 指令
 *          模拟、页故障/一般故障/非法指令/虚拟指令故障处理，以及 CSR、
 *          SRET、WFI、HFENCE、HLV/HSV 等特权指令的模拟。
 */

#include <libs/stringlib.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_trap.h>
#include <cpu_vcpu_unpriv.h>
#include <generic_mmu.h>

/**
 * @brief 将陷入重定向到客户机 S 模式
 *
 * @param regs 当前的架构寄存器集合
 * @param trap 要注入的陷入信息
 * @param prev_spp 陷入前的 sstatus.SPP 值
 *
 * @details 更新客户机的 sstatus、scause、stval 与 sepc，并把 PC 指向
 *          客户机 S 模式的异常向量。
 */
void cpu_vcpu_redirect_smode_trap(arch_regs_t *regs, struct cpu_vcpu_trap *trap, bool prev_spp)
{
    /* 读取客户机 sstatus */
    uint64_t vsstatus = csr_read(CSR_VSSTATUS);

    /* 修改客户机 sstatus.SPP 位 */
    vsstatus &= ~SSTATUS_SPP;

    if (prev_spp) {
        vsstatus |= SSTATUS_SPP;
    }

    /* 修改客户机 sstatus.SPIE 位 */
    vsstatus &= ~SSTATUS_SPIE;

    if ((vsstatus & SSTATUS_SIE) != 0U) {
        vsstatus |= SSTATUS_SPIE;
    }

    /* 清除客户机 sstatus.SIE 位 */
    vsstatus &= ~SSTATUS_SIE;

    /* 更新客户机 sstatus */
    csr_write(CSR_VSSTATUS, vsstatus);

    /* 更新客户机的 scause、stval 与 sepc */
    csr_write(CSR_VSCAUSE, trap->scause);
    csr_write(CSR_VSTVAL, trap->stval);
    csr_write(CSR_VSEPC, trap->sepc);

    /* 将下一 PC 设置为异常向量 */
    regs->sepc = csr_read(CSR_VSTVEC);

    /* 将下一特权模式设置为 S 模式 */
    regs->sstatus |= SSTATUS_SPP;
}

/**
 * @brief 将陷入重定向到客户机的虚拟 HS 模式
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 要注入的陷入信息
 *
 * @details 根据陷入原因设置 hstatus.GVA，保存 htval/htinst，关闭嵌套
 *          虚拟化状态，再把陷入重定向到客户机 S 模式。
 */
void cpu_vcpu_redirect_trap(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap)
{
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);
    bool                      prev_spp = ((regs->sstatus & SSTATUS_SPP) != 0) ? TRUE : FALSE;
    bool                      gva      = FALSE;

    /* 确定 GVA 位的状态 */
    switch (trap->scause) {
        case CAUSE_MISALIGNED_FETCH:
        case CAUSE_FETCH_ACCESS:
        case CAUSE_MISALIGNED_LOAD:
        case CAUSE_LOAD_ACCESS:
        case CAUSE_MISALIGNED_STORE:
        case CAUSE_STORE_ACCESS:
        case CAUSE_FETCH_PAGE_FAULT:
        case CAUSE_LOAD_PAGE_FAULT:
        case CAUSE_STORE_PAGE_FAULT:
        case CAUSE_FETCH_GUEST_PAGE_FAULT:
        case CAUSE_LOAD_GUEST_PAGE_FAULT:
        case CAUSE_STORE_GUEST_PAGE_FAULT:
            gva = TRUE;
            break;

        default:
            break;
    }

    /* 更新客户机的 HTVAL 与 HTINST */
    nprivate->htval  = trap->htval;
    nprivate->htinst = trap->htinst;

    /* 关闭嵌套虚拟化，回到虚拟 HS 模式 */
    cpu_vcpu_nested_set_virt(vcpu, regs, NESTED_SET_VIRT_EVENT_TRAP, FALSE, prev_spp, gva);

    /* 更新客户机 S 模式的陷入状态 */
    cpu_vcpu_redirect_smode_trap(regs, trap, prev_spp);
}

/**
 * @brief 为客户机页故障地址建立 G 阶段映射
 *
 * @param vcpu 目标虚拟 CPU
 * @param fault_addr 发生故障的客户机物理地址
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 *
 * @details 先按 L0 块尝试映射，若落在 RAM/ROM 区域再依次尝试更大的
 *          L1/L2 块，以减少页表项数量。
 */
static int cpu_vcpu_stage2_map(vmm_vcpu_t *vcpu, physical_addr_t fault_addr)
{
    int             rc, rc1;
    uint32_t        reg_flags = 0x0, pg_reg_flags = 0x0;
    struct mmu_page pg;
    physical_addr_t inaddr, outaddr;
    physical_size_t size, availsz;

    memset(&pg, 0, sizeof(pg));

    inaddr = fault_addr & PAGE_TABLE_L0_MAP_MASK;
    size   = PAGE_TABLE_L0_BLOCK_SIZE;

    rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

    if (rc != 0) {
        vmm_printf("%s: guest_phys=0x%" PRIPADDR " size=0x%" PRIPSIZE " map failed\n", __func__, inaddr, size);
        return rc;
    }

    if (availsz < PAGE_TABLE_L0_BLOCK_SIZE) {
        vmm_printf(
            "%s: availsz=0x%" PRIPSIZE " insufficent for "
            "guest_phys=0x%" PRIPADDR "\n",
            __func__, availsz, inaddr);
        return VMM_ERR_NOSPC;
    }

    pg.ia        = inaddr;
    pg.size      = size;
    pg.oa        = outaddr;
    pg_reg_flags = reg_flags;

    if (reg_flags & (VMM_REGION_IS_RAM | VMM_REGION_IS_ROM)) {
        inaddr = fault_addr & PAGE_TABLE_L1_MAP_MASK;
        size   = PAGE_TABLE_L1_BLOCK_SIZE;
        rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

        if ((rc == 0) && (availsz >= PAGE_TABLE_L1_BLOCK_SIZE)) {
            pg.ia        = inaddr;
            pg.size      = size;
            pg.oa        = outaddr;
            pg_reg_flags = reg_flags;
        }

#ifdef CONFIG_64BIT
        inaddr = fault_addr & PAGE_TABLE_L2_MAP_MASK;
        size   = PAGE_TABLE_L2_BLOCK_SIZE;
        rc     = vmm_guest_physical_map(vcpu->guest, inaddr, size, &outaddr, &availsz, &reg_flags);

        if ((rc == 0) && (availsz >= PAGE_TABLE_L2_BLOCK_SIZE)) {
            pg.ia        = inaddr;
            pg.size      = size;
            pg.oa        = outaddr;
            pg_reg_flags = reg_flags;
        }

#endif
    }

    arch_mmu_pgflags_set(&pg.flags, MMU_STAGE2, pg_reg_flags);

    /* 尝试在 G 阶段建立映射 */
    rc = mmu_map_page(riscv_guest_private(vcpu->guest)->page_table, &pg);

    if (rc != 0) {
        /* 在 SMP 客户机中，两个不同的 VCPU 可能同时尝试把同一客户机
         * 区域映射到 G 阶段，这会导致其中一个 VCPU 的 mmu_map_page()
         * 失败。
         *
         * 为处理这种情况，在 mmu_map_page() 失败后重新检查 G 阶段映射。
         */
        memset(&pg, 0, sizeof(pg));
        rc1 = mmu_get_page(riscv_guest_private(vcpu->guest)->page_table, fault_addr, &pg);

        if (rc1 != 0) {
            return rc1;
        }

        rc = VMM_OK;
    }

    return rc;
}

/**
 * @brief 模拟客户机的 load 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param fault_addr 发生故障的客户机物理地址
 * @param htinst 触发陷入的指令转换信息
 * @return 成功返回 VMM_OK，指令不支持返回 VMM_ERR_NOTSUPP，地址未对齐
 *         返回 VMM_ERR_IO，设备模拟失败时返回对应错误码
 *
 * @details 从 htinst 或客户机内存中取回指令编码，按访存宽度通过设备模拟
 *          框架读取数据并写回目标寄存器，成功后递增 sepc。
 */
static int cpu_vcpu_emulate_load(vmm_vcpu_t *vcpu, arch_regs_t *regs, physical_addr_t fault_addr, uint64_t htinst)
{
    uint8_t              data8;
    uint16_t             data16;
    uint32_t             data32;
    uint64_t             data64;
    struct cpu_vcpu_trap trap;
    uint64_t             insn, insn_len;
    int                  rc = VMM_OK, shift = 0, len = 0;

    if ((htinst & 0x1) != 0) {
        /*
         * Bit[0] == 1 表示陷入指令值是转换后的指令或自定义指令。
         */
        insn     = htinst | INSN_16BIT_MASK;
        insn_len = ((htinst & 0x2) != 0) ? INSN_LEN(insn) : 2;
    } else {
        /*
         * Bit[0] == 0 表示陷入指令值为 0 或特殊值。
         */
        trap.sepc   = 0;
        trap.scause = 0;
        trap.stval  = 0;
        trap.htval  = 0;
        trap.htinst = 0;
        insn        = __cpu_vcpu_unpriv_read_insn(regs->sepc, &trap);

        if (trap.scause != 0U) {
            if (trap.scause == CAUSE_LOAD_PAGE_FAULT) {
                trap.scause = CAUSE_FETCH_PAGE_FAULT;
            }

            trap.sepc  = regs->sepc;
            trap.stval = regs->sepc;
            cpu_vcpu_redirect_trap(vcpu, regs, &trap);
            return VMM_OK;
        }

        insn_len = INSN_LEN(insn);
    }

    if ((insn & INSN_MASK_LW) == INSN_MATCH_LW) {
        len   = 4;
        shift = 8 * (sizeof(ulong) - len);
    } else if ((insn & INSN_MASK_LB) == INSN_MATCH_LB) {
        len   = 1;
        shift = 8 * (sizeof(ulong) - len);
    } else if ((insn & INSN_MASK_LBU) == INSN_MATCH_LBU) {
        len   = 1;
        shift = 8 * (sizeof(ulong) - len);
#if defined(CONFIG_64BIT)
    } else if ((insn & INSN_MASK_LD) == INSN_MATCH_LD) {
        len   = 8;
        shift = 8 * (sizeof(ulong) - len);
    } else if ((insn & INSN_MASK_LWU) == INSN_MATCH_LWU) {
        len = 4;
#endif
    } else if ((insn & INSN_MASK_LH) == INSN_MATCH_LH) {
        len   = 2;
        shift = 8 * (sizeof(ulong) - len);
    } else if ((insn & INSN_MASK_LHU) == INSN_MATCH_LHU) {
        len = 2;
#if defined(CONFIG_64BIT)
    } else if ((insn & INSN_MASK_C_LD) == INSN_MATCH_C_LD) {
        len   = 8;
        shift = 8 * (sizeof(ulong) - len);
        insn  = RVC_RS2S(insn) << SH_RD;
    } else if (((insn & INSN_MASK_C_LDSP) == INSN_MATCH_C_LDSP) && (((insn >> SH_RD) & 0x1f) != 0)) {
        len   = 8;
        shift = 8 * (sizeof(ulong) - len);
#endif
    } else if ((insn & INSN_MASK_C_LW) == INSN_MATCH_C_LW) {
        len   = 4;
        shift = 8 * (sizeof(ulong) - len);
        insn  = RVC_RS2S(insn) << SH_RD;
    } else if (((insn & INSN_MASK_C_LWSP) == INSN_MATCH_C_LWSP) && (((insn >> SH_RD) & 0x1f) != 0)) {
        len   = 4;
        shift = 8 * (sizeof(ulong) - len);
    } else {
        return VMM_ERR_NOTSUPP;
    }

    if ((fault_addr & (len - 1)) != 0) {
        return VMM_ERR_IO;
    }

    switch (len) {
        case 1:
            rc = vmm_device_emulate_emulate_read(vcpu, fault_addr, &data8, sizeof(data8), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);

            if (rc == 0) {
                SET_RD(insn, regs, (ulong)data8 << shift >> shift);
            }

            break;

        case 2:
            rc = vmm_device_emulate_emulate_read(vcpu, fault_addr, &data16, sizeof(data16), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);

            if (rc == 0) {
                SET_RD(insn, regs, (ulong)data16 << shift >> shift);
            }

            break;

        case 4:
            rc = vmm_device_emulate_emulate_read(vcpu, fault_addr, &data32, sizeof(data32), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);

            if (rc == 0) {
                SET_RD(insn, regs, (ulong)data32 << shift >> shift);
            }

            break;

        case 8:
            rc = vmm_device_emulate_emulate_read(vcpu, fault_addr, &data64, sizeof(data64), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);

            if (rc == 0) {
                SET_RD(insn, regs, (ulong)data64 << shift >> shift);
            }

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    if (rc == 0) {
        regs->sepc += insn_len;
    }

    return rc;
}

/**
 * @brief 模拟客户机的 store 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param fault_addr 发生故障的客户机物理地址
 * @param htinst 触发陷入的指令转换信息
 * @return 成功返回 VMM_OK，指令不支持返回 VMM_ERR_NOTSUPP，地址未对齐
 *         返回 VMM_ERR_IO，设备模拟失败时返回对应错误码
 *
 * @details 从 htinst 或客户机内存中取回指令编码，按访存宽度通过设备模拟
 *          框架将源寄存器数据写入目标地址，成功后递增 sepc。
 */
static int cpu_vcpu_emulate_store(vmm_vcpu_t *vcpu, arch_regs_t *regs, physical_addr_t fault_addr, uint64_t htinst)
{
    uint8_t              data8;
    uint16_t             data16;
    uint32_t             data32;
    uint64_t             data64;
    int                  rc = VMM_OK, len = 0;
    struct cpu_vcpu_trap trap;
    uint64_t             data, insn, insn_len;

    if ((htinst & 0x1) != 0) {
        /*
         * Bit[0] == 1 表示陷入指令值是转换后的指令或自定义指令。
         */
        insn     = htinst | INSN_16BIT_MASK;
        insn_len = ((htinst & 0x2) != 0) ? INSN_LEN(insn) : 2;
    } else {
        /*
         * Bit[0] == 0 表示陷入指令值为 0 或特殊值。
         */
        trap.sepc   = 0;
        trap.scause = 0;
        trap.stval  = 0;
        trap.htval  = 0;
        trap.htinst = 0;
        insn        = __cpu_vcpu_unpriv_read_insn(regs->sepc, &trap);

        if (trap.scause != 0U) {
            if (trap.scause == CAUSE_LOAD_PAGE_FAULT) {
                trap.scause = CAUSE_FETCH_PAGE_FAULT;
            }

            trap.sepc  = regs->sepc;
            trap.stval = regs->sepc;
            cpu_vcpu_redirect_trap(vcpu, regs, &trap);
            return VMM_OK;
        }

        insn_len = INSN_LEN(insn);
    }

    data8 = data16 = data32 = data64 = data = GET_RS2(insn, regs);

    if ((insn & INSN_MASK_SW) == INSN_MATCH_SW) {
        len = 4;
    } else if ((insn & INSN_MASK_SB) == INSN_MATCH_SB) {
        len = 1;
#if defined(CONFIG_64BIT)
    } else if ((insn & INSN_MASK_SD) == INSN_MATCH_SD) {
        len = 8;
#endif
    } else if ((insn & INSN_MASK_SH) == INSN_MATCH_SH) {
        len = 2;
#if defined(CONFIG_64BIT)
    } else if ((insn & INSN_MASK_C_SD) == INSN_MATCH_C_SD) {
        len    = 8;
        data64 = GET_RS2S(insn, regs);
    } else if (((insn & INSN_MASK_C_SDSP) == INSN_MATCH_C_SDSP) && (((insn >> SH_RD) & 0x1f) != 0)) {
        len    = 8;
        data64 = GET_RS2C(insn, regs);
#endif
    } else if ((insn & INSN_MASK_C_SW) == INSN_MATCH_C_SW) {
        len    = 4;
        data32 = GET_RS2S(insn, regs);
    } else if (((insn & INSN_MASK_C_SWSP) == INSN_MATCH_C_SWSP) && (((insn >> SH_RD) & 0x1f) != 0)) {
        len    = 4;
        data32 = GET_RS2C(insn, regs);
    } else {
        return VMM_ERR_NOTSUPP;
    }

    if ((fault_addr & (len - 1)) != 0) {
        return VMM_ERR_IO;
    }

    switch (len) {
        case 1:
            rc = vmm_device_emulate_emulate_write(vcpu, fault_addr, &data8, sizeof(data8), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);
            break;

        case 2:
            rc = vmm_device_emulate_emulate_write(vcpu, fault_addr, &data16, sizeof(data16), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);
            break;

        case 4:
            rc = vmm_device_emulate_emulate_write(vcpu, fault_addr, &data32, sizeof(data32), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);
            break;

        case 8:
            rc = vmm_device_emulate_emulate_write(vcpu, fault_addr, &data64, sizeof(data64), VMM_DEVICE_EMULATE_LITTLE_ENDIAN);

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    if (rc == 0) {
        regs->sepc += insn_len;
    }

    return rc;
}

/**
 * @brief 处理客户机页故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 页故障陷入信息
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 *
 * @details 嵌套虚拟化时交给嵌套页故障处理逻辑；否则对虚拟设备区域
 *          模拟 load/store 指令，对普通区域按需建立 G 阶段映射。
 */
int cpu_vcpu_page_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap)
{
    int                  rc;
    struct vmm_region   *reg;
    struct cpu_vcpu_trap otrap;
    physical_addr_t      fault_addr;

    if (riscv_nested_virt(vcpu)) {
        otrap.sepc   = 0;
        otrap.scause = 0;
        otrap.stval  = 0;
        otrap.htval  = 0;
        otrap.htinst = 0;
        rc           = cpu_vcpu_nested_page_fault(vcpu, ((regs->hstatus & HSTATUS_SPVP) != 0U) ? TRUE : FALSE, trap, &otrap);

        if (rc != 0) {
            return rc;
        }

        if (otrap.scause != 0U) {
            cpu_vcpu_redirect_trap(vcpu, regs, &otrap);
        }

        return VMM_OK;
    }

    fault_addr = ((physical_addr_t)trap->htval << 2);
    fault_addr |= ((physical_addr_t)trap->stval & 0x3);

    reg = vmm_guest_find_region(vcpu->guest, fault_addr, VMM_REGION_VIRTUAL | VMM_REGION_MEMORY, FALSE);

    if (reg != NULL) {
        /* 对虚拟设备模拟 load/store 指令 */
        switch (trap->scause) {
            case CAUSE_LOAD_GUEST_PAGE_FAULT:
                return cpu_vcpu_emulate_load(vcpu, regs, fault_addr, trap->htinst);

            case CAUSE_STORE_GUEST_PAGE_FAULT:
                return cpu_vcpu_emulate_store(vcpu, regs, fault_addr, trap->htinst);

            default:
                return VMM_ERR_NOTSUPP;
        };
    }

    /* 映射不存在，因此创建一个 */
    return cpu_vcpu_stage2_map(vcpu, fault_addr);
}

/**
 * @brief 向客户机注入非法指令异常
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 触发异常的指令编码
 * @return 成功返回 VMM_OK
 */
static int truly_illegal_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    struct cpu_vcpu_trap trap;

    /* 将陷入重定向到客户机 VCPU */
    trap.sepc   = regs->sepc;
    trap.scause = CAUSE_ILLEGAL_INSTRUCTION;
    trap.stval  = insn;
    trap.htval  = 0;
    trap.htinst = 0;
    cpu_vcpu_redirect_trap(vcpu, regs, &trap);

    return VMM_OK;
}

/**
 * @brief 向客户机注入虚拟指令异常
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 触发异常的指令编码
 * @return 成功返回 VMM_OK
 */
static int truly_virtual_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    struct cpu_vcpu_trap trap;

    /* 将陷入重定向到客户机 VCPU */
    trap.sepc   = regs->sepc;
    trap.scause = CAUSE_VIRTUAL_INST_FAULT;
    trap.stval  = insn;
    trap.htval  = 0;
    trap.htinst = 0;
    cpu_vcpu_redirect_trap(vcpu, regs, &trap);

    return VMM_OK;
}

/** @brief system opcode 指令的匹配表项 */
struct system_opcode_func {
    ulong mask;  /**< 指令匹配掩码 */
    ulong match; /**< 指令匹配值 */
    /*
     * 返回值约定如下：
     * 1) 小于 0 表示出错
     * 2) 等于 0 表示递增 PC 后继续执行
     * 3) 等于 1 表示注入非法指令异常后继续执行
     * 4) 等于 2 表示注入虚拟指令异常后继续执行
     * 5) 等于 3 表示不做任何处理直接继续执行
     */
    int (*func)(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn); /**< 指令模拟函数 */
};

/** @brief CSR 访问指令的处理表项 */
struct csr_func {
    uint32_t csr_num; /**< CSR 编号 */
    /*
     * 返回值约定如下：
     * 1) 小于 0 表示出错
     * 2) 等于 0 表示递增 PC 后继续执行
     * 3) 等于 1 表示注入非法指令异常后继续执行
     * 4) 等于 2 表示注入虚拟指令异常后继续执行
     * 5) 等于 3 表示不做任何处理直接继续执行
     */
    int (*rmw_func)(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask); /**< CSR 读改写函数 */
};

/** @brief 需要由虚拟 HS 模式接管的 CSR 处理表 */
static const struct csr_func csr_funcs[] = {
    {
     .csr_num  = CSR_SIE,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_SIEH,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_SIP,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_SIPH,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_STIMECMP,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_STIMECMPH,
     .rmw_func = cpu_vcpu_nested_smode_csr_rmw,
     },
    {
     .csr_num  = CSR_HSTATUS,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HEDELEG,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HIDELEG,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HVIP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HIE,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HIP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HGEIP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HGEIE,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HCOUNTEREN,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HTIMEDELTA,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HTIMEDELTAH,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HTVAL,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HTINST,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HGATP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HENVCFG,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_HENVCFGH,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSSTATUS,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSIP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSIE,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSTVEC,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSSCRATCH,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSEPC,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSCAUSE,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSTVAL,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSATP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSTIMECMP,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
    {
     .csr_num  = CSR_VSTIMECMPH,
     .rmw_func = cpu_vcpu_nested_hext_csr_rmw,
     },
};

/**
 * @brief 模拟客户机的 CSR 访问指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return 0 表示递增 PC 后继续执行，TRAP_RETURN_ILLEGAL_INSN 表示注入
 *         非法指令异常，其他负值表示错误码
 *
 * @details 根据 CSRRW/S/C/I 形式计算写入掩码与新值，交给对应的 CSR 读改写
 *          函数处理，最后按需把读值写回目标寄存器。
 */
static int csr_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    int                    i, rc = TRAP_RETURN_ILLEGAL_INSN;
    uint32_t               csr_num = insn >> SH_RS2;
    uint32_t               rs1_num = (insn >> SH_RS1) & MASK_RX;
    ulong                  rs1_val = GET_RS1(insn, regs);
    const struct csr_func *tcfn, *cfn = NULL;
    ulong                  val = 0, wr_mask = 0, new_val = 0;

    /* 解码 CSR 指令 */
    switch (GET_RM(insn)) {
        case 1:
            wr_mask = -1UL;
            new_val = rs1_val;
            break;

        case 2:
            wr_mask = rs1_val;
            new_val = -1UL;
            break;

        case 3:
            wr_mask = rs1_val;
            new_val = 0;
            break;

        case 5:
            wr_mask = -1UL;
            new_val = rs1_num;
            break;

        case 6:
            wr_mask = rs1_num;
            new_val = -1UL;
            break;

        case 7:
            wr_mask = rs1_num;
            new_val = 0;
            break;

        default:
            return rc;
    }

    /* 查找对应的 CSR 处理函数 */
    for (i = 0; i < array_size(csr_funcs); i++) {
        tcfn = &csr_funcs[i];

        if (tcfn->csr_num == csr_num) {
            cfn = tcfn;
            break;
        }
    }

    if ((cfn == NULL) || (cfn->rmw_func == NULL)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /* 执行 CSR 模拟 */
    rc = cfn->rmw_func(vcpu, regs, csr_num, &val, new_val, wr_mask);

    if (rc != 0) {
        return rc;
    }

    /* 对 CSR 读操作更新目标寄存器 */
    if (((insn >> SH_RD) & MASK_RX) != 0) {
        SET_RD(insn, regs, val);
    }

    return VMM_OK;
}

/**
 * @brief 模拟客户机的 SRET 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码（当前未使用）
 * @return TRAP_RETURN_VIRTUAL_INSN 表示注入虚拟指令异常，
 *         TRAP_RETURN_ILLEGAL_INSN 表示注入非法指令异常，
 *         TRAP_RETURN_CONTINUE 表示已更新返回现场并继续执行
 *
 * @details 依据客户机 hstatus.SPV 与 sstatus 恢复返回地址、特权模式与
 *          中断使能状态，并更新嵌套虚拟化状态。
 */
int cpu_vcpu_sret_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    bool     next_virt;
    uint64_t vsstatus, next_sepc, next_spp;

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 来自虚拟 U 模式的陷入应作为非法指令异常转发给虚拟 HS 模式。
     */
    if ((regs->hstatus & HSTATUS_SPVP) == 0U) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    vsstatus  = csr_read(CSR_VSSTATUS);

    /*
     * 计算下一嵌套虚拟化模式、下一特权模式与下一 sepc
     */
    next_virt = ((riscv_nested_private(vcpu)->hstatus & HSTATUS_SPV) != 0) ? TRUE : FALSE;
    next_sepc = csr_read(CSR_VSEPC);
    next_spp  = vsstatus & SSTATUS_SPP;

    /* 更新客户机 sstatus.sie */
    vsstatus &= ~SSTATUS_SIE;
    vsstatus |= ((vsstatus & SSTATUS_SPIE) != 0U) ? SSTATUS_SIE : 0;
    csr_write(CSR_VSSTATUS, vsstatus);

    /* 更新返回地址与返回特权模式 */
    regs->sepc = next_sepc;
    regs->sstatus &= ~SSTATUS_SPP;
    regs->sstatus |= next_spp;

    /* 依据客户机 hstatus.SPV 设置嵌套虚拟化状态 */
    cpu_vcpu_nested_set_virt(vcpu, regs, NESTED_SET_VIRT_EVENT_SRET, next_virt, FALSE, FALSE);

    return TRAP_RETURN_CONTINUE;
}

/**
 * @brief 模拟客户机的 WFI 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码（当前未使用）
 * @return TRAP_RETURN_VIRTUAL_INSN 表示注入虚拟指令异常，
 *         TRAP_RETURN_ILLEGAL_INSN 表示注入非法指令异常，成功返回 VMM_OK
 *
 * @details 虚拟化模式下 WFI 表现为等待中断，使用默认超时让出 CPU。
 */
static int wfi_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 来自虚拟 U 模式的陷入应作为非法指令异常转发给虚拟 HS 模式。
     */
    if ((regs->hstatus & HSTATUS_SPVP) == 0U) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /* 以默认超时等待中断 */
    vmm_vcpu_irq_wait_timeout(vcpu, 0);
    return VMM_OK;
}

/**
 * @brief 模拟客户机的 HFENCE.VVMA 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return TRAP_RETURN_xxx 返回码或 VMM_OK
 *
 * @details 根据 rs1/rs2 是否为零决定按虚拟地址、ASID 或全部刷新 VS 阶段
 *          TLB；仅在 H 扩展可用且未处于嵌套虚拟化时生效。
 */
static int hfence_vvma_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    uint32_t rs1_num = (insn >> SH_RS1) & MASK_RX;
    uint32_t rs2_num = (insn >> SH_RS2) & MASK_RX;
    uint64_t vaddr   = GET_RS1(insn, regs);
    uint32_t asid    = GET_RS2(insn, regs);

    /*
     * 如果 VCPU 不支持 H 扩展，则作为非法指令异常转发给虚拟 HS 模式。
     */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 来自虚拟 U 模式的陷入应作为非法指令异常转发给虚拟 HS 模式。
     */
    if ((regs->hstatus & HSTATUS_SPVP) == 0U) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    if ((rs1_num == 0U) && (rs2_num == 0U)) {
        cpu_vcpu_nested_hfence_vvma(vcpu, NULL, NULL);
    } else if ((rs1_num == 0U) && (rs2_num != 0U)) {
        cpu_vcpu_nested_hfence_vvma(vcpu, NULL, &asid);
    } else if ((rs1_num != 0U) && (rs2_num == 0U)) {
        cpu_vcpu_nested_hfence_vvma(vcpu, &vaddr, NULL);
    } else {
        cpu_vcpu_nested_hfence_vvma(vcpu, &vaddr, &asid);
    }

    return VMM_OK;
}

/**
 * @brief 模拟客户机的 HFENCE.GVMA 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return TRAP_RETURN_xxx 返回码或 VMM_OK
 *
 * @details 根据 rs1/rs2 是否为零决定按客户机物理地址、VMID 或全部刷新
 *          G 阶段 TLB；仅在 H 扩展可用且未处于嵌套虚拟化时生效。
 */
static int hfence_gvma_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    uint32_t        rs1_num = (insn >> SH_RS1) & MASK_RX;
    uint32_t        rs2_num = (insn >> SH_RS2) & MASK_RX;
    physical_addr_t gaddr   = GET_RS1(insn, regs) << 2;
    uint32_t        vmid    = GET_RS2(insn, regs);

    /*
     * 如果 VCPU 不支持 H 扩展，则作为非法指令异常转发给虚拟 HS 模式。
     */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 来自虚拟 U 模式的陷入应作为非法指令异常转发给虚拟 HS 模式。
     */
    if ((regs->hstatus & HSTATUS_SPVP) == 0U) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    if ((rs1_num == 0U) && (rs2_num == 0U)) {
        cpu_vcpu_nested_hfence_gvma(vcpu, NULL, NULL);
    } else if ((rs1_num == 0U) && (rs2_num != 0U)) {
        cpu_vcpu_nested_hfence_gvma(vcpu, NULL, &vmid);
    } else if ((rs1_num != 0U) && (rs2_num == 0U)) {
        cpu_vcpu_nested_hfence_gvma(vcpu, &gaddr, NULL);
    } else {
        cpu_vcpu_nested_hfence_gvma(vcpu, &gaddr, &vmid);
    }

    return VMM_OK;
}

/** @brief HLV/HSV 指令模拟使用的寄存器数据缓冲区 */
union hxv_reg_data {
    ulong    data_ulong; /**< 按机器字访问 */
    uint64_t data_u64;   /**< 按 64 位访问 */
    uint32_t data_u32;   /**< 按 32 位访问 */
    uint16_t data_u16;   /**< 按 16 位访问 */
    uint8_t  data_u8;    /**< 按 8 位访问 */
};

/**
 * @brief 模拟客户机的 HLV/HLVX 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return TRAP_RETURN_xxx 返回码、VMM_OK 或嵌套访问失败的负错误码
 *
 * @details 按指令编码确定访存宽度与符号扩展方式，通过嵌套虚拟化接口从
 *          客户机虚拟地址读取数据；若访问失败则把陷入重定向给客户机。
 */
static int hlv_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    int                  rc;
    void                *data;
    bool                 hlvx = FALSE;
    union hxv_reg_data   v;
    struct cpu_vcpu_trap trap;
    uint64_t             shift = 0, len, vaddr;

    /*
     * 如果 VCPU 不支持 H 扩展，则作为非法指令异常转发给虚拟 HS 模式。
     */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 当客户机 hstatus.HU == 0 时，来自虚拟 U 模式的陷入应作为
     * 非法指令异常转发给虚拟 HS 模式。
     */
    if (((regs->hstatus & HSTATUS_SPVP) == 0U) && ((riscv_nested_private(vcpu)->hstatus & HSTATUS_HU) == 0U)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    vaddr      = GET_RS1(insn, regs);
    v.data_u64 = 0;

    if ((insn & INSN_MASK_HLV_B) == INSN_MATCH_HLV_B) {
        data  = &v.data_u8;
        len   = 1;
        shift = (sizeof(long) - 1) * 8;
    } else if ((insn & INSN_MASK_HLV_BU) == INSN_MATCH_HLV_BU) {
        data = &v.data_u8;
        len  = 1;
    } else if ((insn & INSN_MASK_HLV_H) == INSN_MATCH_HLV_H) {
        data  = &v.data_u16;
        len   = 2;
        shift = (sizeof(long) - 2) * 8;
    } else if ((insn & INSN_MASK_HLV_HU) == INSN_MATCH_HLV_HU) {
        data = &v.data_u16;
        len  = 2;
    } else if ((insn & INSN_MASK_HLVX_HU) == INSN_MATCH_HLVX_HU) {
        data = &v.data_u16;
        len  = 2;
        hlvx = TRUE;
    } else if ((insn & INSN_MASK_HLV_W) == INSN_MATCH_HLV_W) {
        data  = &v.data_u32;
        len   = 4;
        shift = (sizeof(long) - 4) * 8;
    } else if ((insn & INSN_MASK_HLV_WU) == INSN_MATCH_HLV_WU) {
        data = &v.data_u32;
        len  = 4;
    } else if ((insn & INSN_MASK_HLVX_WU) == INSN_MATCH_HLVX_WU) {
        data = &v.data_u32;
        len  = 4;
        hlvx = TRUE;
    } else if ((insn & INSN_MASK_HLV_D) == INSN_MATCH_HLV_D) {
        data = &v.data_u64;
        len  = 8;
    } else {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    trap.sepc   = regs->sepc;
    trap.scause = 0;
    trap.stval  = 0;
    trap.htval  = 0;
    trap.htinst = insn;

    rc          = cpu_vcpu_nested_hlv(vcpu, vaddr, hlvx, data, len, &trap.scause, &trap.stval, &trap.htval);

    if (rc != 0) {
        return rc;
    }

    if (trap.scause != 0U) {
        cpu_vcpu_redirect_trap(vcpu, regs, &trap);
        return TRAP_RETURN_CONTINUE;
    } else {
        SET_RD(insn, regs, ((long)(v.data_ulong << shift)) >> shift);
    }

    return VMM_OK;
}

/**
 * @brief 模拟客户机的 HSV 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return TRAP_RETURN_xxx 返回码、VMM_OK 或嵌套访问失败的负错误码
 *
 * @details 按指令编码确定访存宽度，通过嵌套虚拟化接口把源寄存器数据写入
 *          客户机虚拟地址；若访问失败则把陷入重定向给客户机。
 */
static int hsv_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    int                  rc;
    void                *data;
    union hxv_reg_data   v;
    uint64_t             len, vaddr;
    struct cpu_vcpu_trap trap;

    /*
     * 如果 VCPU 不支持 H 扩展，则作为非法指令异常转发给虚拟 HS 模式。
     */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为虚拟指令异常
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return TRAP_RETURN_VIRTUAL_INSN;
    }

    /*
     * 当客户机 hstatus.HU == 0 时，来自虚拟 U 模式的陷入应作为
     * 非法指令异常转发给虚拟 HS 模式。
     */
    if (((regs->hstatus & HSTATUS_SPVP) == 0U) && ((riscv_nested_private(vcpu)->hstatus & HSTATUS_HU) == 0U)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    vaddr        = GET_RS1(insn, regs);
    v.data_ulong = GET_RS2(insn, regs);

    if ((insn & INSN_MASK_HSV_B) == INSN_MATCH_HSV_B) {
        data = &v.data_u8;
        len  = 1;
    } else if ((insn & INSN_MASK_HSV_H) == INSN_MATCH_HSV_H) {
        data = &v.data_u16;
        len  = 2;
    } else if ((insn & INSN_MASK_HSV_W) == INSN_MATCH_HSV_W) {
        data = &v.data_u32;
        len  = 4;
    } else if ((insn & INSN_MASK_HSV_D) == INSN_MATCH_HSV_D) {
        data = &v.data_u64;
        len  = 8;
    } else {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    trap.sepc   = regs->sepc;
    trap.scause = 0;
    trap.stval  = 0;
    trap.htval  = 0;
    trap.htinst = insn;

    rc          = cpu_vcpu_nested_hsv(vcpu, vaddr, data, len, &trap.scause, &trap.stval, &trap.htval);

    if (rc != 0) {
        return rc;
    }

    if (trap.scause != 0U) {
        cpu_vcpu_redirect_trap(vcpu, regs, &trap);
        return TRAP_RETURN_CONTINUE;
    }

    return VMM_OK;
}

/** @brief SYSTEM opcode 指令的模拟函数匹配表 */
static const struct system_opcode_func system_opcode_funcs[] = {
    {
     .mask  = INSN_MASK_CSRRW,
     .match = INSN_MATCH_CSRRW,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_CSRRS,
     .match = INSN_MATCH_CSRRS,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_CSRRC,
     .match = INSN_MATCH_CSRRC,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_CSRRWI,
     .match = INSN_MATCH_CSRRWI,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_CSRRSI,
     .match = INSN_MATCH_CSRRSI,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_CSRRCI,
     .match = INSN_MATCH_CSRRCI,
     .func  = csr_insn,
     },
    {
     .mask  = INSN_MASK_SRET,
     .match = INSN_MATCH_SRET,
     .func  = cpu_vcpu_sret_insn,
     },
    {
     .mask  = INSN_MASK_WFI,
     .match = INSN_MATCH_WFI,
     .func  = wfi_insn,
     },
    {
     .mask  = INSN_MASK_HFENCE_VVMA,
     .match = INSN_MATCH_HFENCE_VVMA,
     .func  = hfence_vvma_insn,
     },
    {
     .mask  = INSN_MASK_HFENCE_GVMA,
     .match = INSN_MATCH_HFENCE_GVMA,
     .func  = hfence_gvma_insn,
     },
    {
     .mask  = INSN_MASK_HLV_B,
     .match = INSN_MATCH_HLV_B,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_BU,
     .match = INSN_MATCH_HLV_BU,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_H,
     .match = INSN_MATCH_HLV_H,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_HU,
     .match = INSN_MATCH_HLV_HU,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLVX_HU,
     .match = INSN_MATCH_HLVX_HU,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_W,
     .match = INSN_MATCH_HLV_W,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_WU,
     .match = INSN_MATCH_HLV_WU,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLVX_WU,
     .match = INSN_MATCH_HLVX_WU,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HLV_D,
     .match = INSN_MATCH_HLV_D,
     .func  = hlv_insn,
     },
    {
     .mask  = INSN_MASK_HSV_B,
     .match = INSN_MATCH_HSV_B,
     .func  = hsv_insn,
     },
    {
     .mask  = INSN_MASK_HSV_H,
     .match = INSN_MATCH_HSV_H,
     .func  = hsv_insn,
     },
    {
     .mask  = INSN_MASK_HSV_W,
     .match = INSN_MATCH_HSV_W,
     .func  = hsv_insn,
     },
    {
     .mask  = INSN_MASK_HSV_D,
     .match = INSN_MATCH_HSV_D,
     .func  = hsv_insn,
     },
};

/**
 * @brief 模拟 SYSTEM opcode 类指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param insn 指令编码
 * @return 成功返回 VMM_OK，出错返回负错误码
 *
 * @details 在匹配表中查找对应的模拟函数并执行；未匹配或要求注入非法/
 *          虚拟指令异常时转向相应的 truly_xxx 处理，成功后递增 sepc。
 */
static int system_opcode_insn(vmm_vcpu_t *vcpu, arch_regs_t *regs, ulong insn)
{
    int                              i, rc = TRAP_RETURN_ILLEGAL_INSN;
    const struct system_opcode_func *ifn;

    for (i = 0; i < array_size(system_opcode_funcs); i++) {
        ifn = &system_opcode_funcs[i];

        if ((insn & ifn->mask) == ifn->match) {
            rc = ifn->func(vcpu, regs, insn);
            break;
        }
    }

    if (rc == TRAP_RETURN_ILLEGAL_INSN) {
        return truly_illegal_insn(vcpu, regs, insn);
    } else if (rc == TRAP_RETURN_VIRTUAL_INSN) {
        return truly_virtual_insn(vcpu, regs, insn);
    } else {
        /* 其余返回值在下方统一处理 */
    }

    if (rc == 0) {
        regs->sepc += INSN_LEN(insn);
    }

    return (rc < 0) ? rc : VMM_OK;
}

/**
 * @brief 处理一般陷入
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param trap 一般陷入信息
 * @return 成功返回 VMM_OK，未处于嵌套虚拟化时返回 VMM_ERR_INVALID
 *
 * @details 非嵌套虚拟化时直接返回错误；否则把除非法指令异常之外的
 *          所有一般陷入转发给虚拟 HS 模式。
 */
int cpu_vcpu_general_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, struct cpu_vcpu_trap *trap)
{
    struct cpu_vcpu_trap itrap = {0};

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应转发给虚拟 HS 模式。
     */

    if (!riscv_nested_virt(vcpu)) {
        return VMM_ERR_INVALID;
    }

    /*
     * 除非法指令异常外，把所有一般陷入直接转发给虚拟 HS 模式
     */
    if (trap->scause != CAUSE_ILLEGAL_INSTRUCTION) {
        cpu_vcpu_redirect_trap(vcpu, regs, trap);
        return VMM_OK;
    }

    /* 为非法指令异常更新 trap->stval */
    if (unlikely((trap->stval & INSN_16BIT_MASK) != INSN_16BIT_MASK)) {
        if (trap->stval == 0) {
            trap->stval = __cpu_vcpu_unpriv_read_insn(regs->sepc, &itrap);

            if (itrap.scause != 0U) {
                if (itrap.scause == CAUSE_LOAD_PAGE_FAULT) {
                    itrap.scause = CAUSE_FETCH_PAGE_FAULT;
                }

                itrap.stval = regs->sepc;
                itrap.sepc  = regs->sepc;
                cpu_vcpu_redirect_trap(vcpu, regs, &itrap);
                return VMM_OK;
            }
        }
    }

    /* 转发非法指令异常 */
    return truly_illegal_insn(vcpu, regs, trap->stval);
}

/**
 * @brief 处理非法指令故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param stval 触发故障的 stval 值
 * @return 成功返回 VMM_OK，未处于嵌套虚拟化时返回 VMM_ERR_INVALID
 *
 * @details stval 中不含完整指令编码时从客户机内存读取指令，随后统一
 *          向客户机注入非法指令异常。
 */
int cpu_vcpu_illegal_insn_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t stval)
{
    uint64_t             insn = stval;
    struct cpu_vcpu_trap trap = {0};

    /*
     * 来自虚拟 VS 模式与虚拟 VU 模式的陷入应作为非法指令异常
     * 转发给虚拟 HS 模式。
     */

    if (!riscv_nested_virt(vcpu)) {
        return VMM_ERR_INVALID;
    }

    if (unlikely((insn & INSN_16BIT_MASK) != INSN_16BIT_MASK)) {
        if (insn == 0) {
            insn = __cpu_vcpu_unpriv_read_insn(regs->sepc, &trap);

            if (trap.scause != 0U) {
                if (trap.scause == CAUSE_LOAD_PAGE_FAULT) {
                    trap.scause = CAUSE_FETCH_PAGE_FAULT;
                }

                trap.stval = regs->sepc;
                trap.sepc  = regs->sepc;
                cpu_vcpu_redirect_trap(vcpu, regs, &trap);
                return VMM_OK;
            }
        }
    }

    return truly_illegal_insn(vcpu, regs, insn);
}

/**
 * @brief 处理虚拟指令故障
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param stval 触发故障的 stval 值
 * @return 成功返回 VMM_OK，出错返回负错误码
 *
 * @details stval 中不含完整指令编码时从客户机内存读取指令；SYSTEM opcode
 *          类指令交给 system_opcode_insn() 模拟，其余注入非法指令异常。
 */
int cpu_vcpu_virtual_insn_fault(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t stval)
{
    uint64_t             insn = stval;
    struct cpu_vcpu_trap trap = {0};

    if (unlikely((insn & INSN_16BIT_MASK) != INSN_16BIT_MASK)) {
        if (insn == 0) {
            insn = __cpu_vcpu_unpriv_read_insn(regs->sepc, &trap);

            if (trap.scause != 0U) {
                if (trap.scause == CAUSE_LOAD_PAGE_FAULT) {
                    trap.scause = CAUSE_FETCH_PAGE_FAULT;
                }

                trap.stval = regs->sepc;
                trap.sepc  = regs->sepc;
                cpu_vcpu_redirect_trap(vcpu, regs, &trap);
                return VMM_OK;
            }
        }

        if ((insn & INSN_16BIT_MASK) != INSN_16BIT_MASK) {
            return truly_illegal_insn(vcpu, regs, insn);
        }
    }

    switch ((insn & INSN_OPCODE_MASK) >> INSN_OPCODE_SHIFT) {
        case INSN_OPCODE_SYSTEM:
            return system_opcode_insn(vcpu, regs, insn);

        default:
            return truly_illegal_insn(vcpu, regs, insn);
    };
}

/**
 * @brief 将虚拟中断以陷入形式重定向到客户机
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 当前的架构寄存器集合
 * @param irq 中断编号
 * @return 成功返回 VMM_OK，VCPU 非法或未处于嵌套虚拟化时返回 VMM_ERR_FAIL
 *
 * @details 构造中断类型的 scause 并重定向到客户机，虚拟 HS 模式将看到
 *          对应的虚拟中断。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int cpu_vcpu_redirect_vsirq(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t irq)
{
    struct cpu_vcpu_trap trap = {0};

    if ((vcpu == NULL) || (!vcpu->is_normal) || (!riscv_nested_virt(vcpu))) {
        return VMM_ERR_FAIL;
    }

    trap.sepc   = regs->sepc;
    trap.scause = SCAUSE_INTERRUPT_MASK | (irq - 1);
    cpu_vcpu_redirect_trap(vcpu, regs, &trap);

    return VMM_OK;
}
