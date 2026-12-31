/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file cpu_vcpu_helper.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM64 VCPU 辅助函数的实现
 *
 * @details 实现客户机架构私有数据的建立与销毁、VCPU 的初始化与反初始化、
 *          上下文切换时的寄存器与各类私有上下文保存恢复、AArch32/AArch64
 *          通用寄存器的读写，以及寄存器和统计信息的转储。
 */

#include <arch_barrier.h>
#include <generic_mmu.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <arch_cache.h>
#include <arm_features.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_ptrauth.h>
#include <cpu_vcpu_sysregs.h>
#include <cpu_vcpu_vfp.h>
#include <generic_timer.h>

/**
 * @brief 终止虚拟 CPU 的运行
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 *
 * @details 仅当 VCPU 尚未处于 HALTED 状态时执行：先转储其用户寄存器便于
 *          定位问题，再调用 vmm_manager_vcpu_halt() 将 VCPU 置为停止状态。
 */
void cpu_vcpu_halt(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (vmm_manager_vcpu_get_state(vcpu) != VMM_VCPU_STATE_HALTED) {
        vmm_printf("\n");
        cpu_vcpu_dump_user_reg(regs);
        vmm_manager_vcpu_halt(vcpu);
    }
}

/**
 * @brief 更新 AArch32 模式 VCPU 指定处理器模式下的 SPSR
 *
 * @param vcpu 目标虚拟 CPU
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param new_spsr 要写入的新 SPSR 值
 *
 * @details 按 mode 选出对应的银行化 SPSR，同时写入硬件寄存器和 VCPU 私有的
 *          系统寄存器上下文。CPSR_MODE_HYPERVISOR 只写 spsr_el2，其余未列出
 *          的模式不做任何处理。
 */
void cpu_vcpu_spsr32_update(vmm_vcpu_t *vcpu, uint32_t mode, uint32_t new_spsr)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    switch (mode) {
        case CPSR_MODE_ABORT:
            msr(spsr_abt, new_spsr);
            s->spsr_abt = new_spsr;
            break;

        case CPSR_MODE_UNDEFINED:
            msr(spsr_und, new_spsr);
            s->spsr_und = new_spsr;
            break;

        case CPSR_MODE_SUPERVISOR:
            msr(spsr_el1, new_spsr);
            s->spsr_el1 = new_spsr;
            break;

        case CPSR_MODE_IRQ:
            msr(spsr_irq, new_spsr);
            s->spsr_irq = new_spsr;
            break;

        case CPSR_MODE_FIQ:
            msr(spsr_fiq, new_spsr);
            s->spsr_fiq = new_spsr;
            break;

        case CPSR_MODE_HYPERVISOR:
            msr(spsr_el2, new_spsr);
            break;

        default:
            break;
    };
}

/**
 * @brief 读取 AArch32 模式 VCPU 指定处理器模式下的通用寄存器
 *
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param reg AArch32 寄存器编号（0 - 15，13 为 SP、14 为 LR、15 为 PC）
 * @return 寄存器的当前值；编号或模式不合法时返回 0
 *
 * @details r0 - r7 与模式无关；r8 - r12 仅在 FIQ 模式下访问银行化副本；
 *          r13、r14 按 mode 映射到对应模式的银行化 SP 与 LR。
 */
uint32_t cpu_vcpu_regmode32_read(arch_regs_t *regs, uint32_t mode, uint32_t reg)
{
    switch (reg) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
            return regs->gpr[reg];

        case 8:
        case 9:
        case 10:
        case 11:
        case 12:
            if (mode == CPSR_MODE_FIQ) {
                return regs->gpr[16 + reg];
            } else {
                return regs->gpr[reg];
            }

        case 13:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    return regs->gpr[13];

                case CPSR_MODE_FIQ:
                    return regs->gpr[29];

                case CPSR_MODE_IRQ:
                    return regs->gpr[17];

                case CPSR_MODE_SUPERVISOR:
                    return regs->gpr[19];

                case CPSR_MODE_ABORT:
                    return regs->gpr[21];

                case CPSR_MODE_UNDEFINED:
                    return regs->gpr[23];

                case CPSR_MODE_HYPERVISOR:
                    return regs->gpr[15];

                default:
                    break;
            };

            break;

        case 14:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    return regs->gpr[14];

                case CPSR_MODE_FIQ:
                    return regs->lr;

                case CPSR_MODE_IRQ:
                    return regs->gpr[16];

                case CPSR_MODE_SUPERVISOR:
                    return regs->gpr[18];

                case CPSR_MODE_ABORT:
                    return regs->gpr[20];

                case CPSR_MODE_UNDEFINED:
                    return regs->gpr[22];

                case CPSR_MODE_HYPERVISOR:
                    return regs->gpr[14];

                default:
                    break;
            };

            break;

        case 15:
            return regs->pc;

        default:
            break;
    };

    return 0x0;
}

/**
 * @brief 写入 AArch32 模式 VCPU 指定处理器模式下的通用寄存器
 *
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param mode CPSR 处理器模式（CPSR_MODE_xxx）
 * @param reg AArch32 寄存器编号（0 - 15，13 为 SP、14 为 LR、15 为 PC）
 * @param val 要写入的寄存器值
 *
 * @details 寄存器选择规则与 cpu_vcpu_regmode32_read() 一致。注意：当前实现中
 *          编号 14 的模式分支缺少 break，写入 r14 时 val 会依次落入其后的
 *          所有银行化 LR 分支；编号或模式不合法时不做任何写入。
 */
void cpu_vcpu_regmode32_write(arch_regs_t *regs, uint32_t mode, uint32_t reg, uint32_t val)
{
    switch (reg) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
            regs->gpr[reg] = val;
            break;

        case 8:
        case 9:
        case 10:
        case 11:
        case 12:
            if (mode == CPSR_MODE_FIQ) {
                regs->gpr[16 + reg] = val;
            } else {
                regs->gpr[reg] = val;
            }

            break;

        case 13:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    regs->gpr[13] = val;
                    break;

                case CPSR_MODE_FIQ:
                    regs->gpr[29] = val;
                    break;

                case CPSR_MODE_IRQ:
                    regs->gpr[17] = val;
                    break;

                case CPSR_MODE_SUPERVISOR:
                    regs->gpr[19] = val;
                    break;

                case CPSR_MODE_ABORT:
                    regs->gpr[21] = val;
                    break;

                case CPSR_MODE_UNDEFINED:
                    regs->gpr[23] = val;
                    break;

                case CPSR_MODE_HYPERVISOR:
                    regs->gpr[15] = val;
                    break;

                default:
                    break;
            };

            break;

        case 14:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    regs->gpr[14] = val;

                case CPSR_MODE_FIQ:
                    regs->lr = val;

                case CPSR_MODE_IRQ:
                    regs->gpr[16] = val;

                case CPSR_MODE_SUPERVISOR:
                    regs->gpr[18] = val;

                case CPSR_MODE_ABORT:
                    regs->gpr[20] = val;

                case CPSR_MODE_UNDEFINED:
                    regs->gpr[22] = val;

                case CPSR_MODE_HYPERVISOR:
                    regs->gpr[14] = val;

                default:
                    break;
            };

            break;

        case 15:
            regs->pc = val;
            break;

        default:
            break;
    };
}

/**
 * @brief 读取 VCPU 的 64 位通用寄存器
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg 寄存器编号（0 - 30，30 为 LR）
 * @return 寄存器值；编号超出范围时返回 0；AArch32 模式下高 32 位恒为 0
 *
 * @details 供硬件辅助仿真 ARM 指令时使用，不考虑银行化寄存器。
 */
uint64_t cpu_vcpu_reg64_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg)
{
    uint64_t ret;

    if (reg < CPU_GPR_COUNT) {
        ret = regs->gpr[reg];
    } else if (reg == 30) {
        ret = regs->lr;
    } else {
        /* No such GPR */
        ret = 0;
    }

    /* Truncate bits[63:32] for AArch32 mode */
    if (regs->pstate & PSR_MODE32) {
        ret = ret & 0xFFFFFFFFULL;
    }

    return ret;
}

/**
 * @brief 写入 VCPU 的 64 位通用寄存器
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg 寄存器编号（0 - 30，30 为 LR）
 * @param val 要写入的寄存器值；AArch32 模式下仅低 32 位有效
 *
 * @details 编号超出范围时不做任何写入。供硬件辅助仿真 ARM 指令时使用。
 */
void cpu_vcpu_reg64_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg, uint64_t val)
{
    /* Truncate bits[63:32] for AArch32 mode */
    if (regs->pstate & PSR_MODE32) {
        val = val & 0xFFFFFFFFULL;
    }

    if (reg < CPU_GPR_COUNT) {
        regs->gpr[reg] = val;
    } else if (reg == 30) {
        regs->lr = val;
    } else {
        /* No such GPR */
    }
}

/**
 * @brief 按 VCPU 当前执行模式读取通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg 寄存器编号（AArch64 为 0 - 30；AArch32 仅低 4 位有效）
 * @return 读取到的寄存器值
 *
 * @details 由 pstate 的 PSR_MODE32 位判定模式：AArch32 下把 pstate 的模式字段
 *          和 reg 低 4 位交给 cpu_vcpu_regmode32_read()；否则交给
 *          cpu_vcpu_reg64_read()。供软件仿真 ARM 指令时使用。
 */
uint64_t cpu_vcpu_reg_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg)
{
    if (regs->pstate & PSR_MODE32) {
        return cpu_vcpu_regmode32_read(regs, regs->pstate & PSR_MODE32_MASK, reg & 0xF);
    } else {
        return cpu_vcpu_reg64_read(vcpu, regs, reg);
    }
}

/**
 * @brief 按 VCPU 当前执行模式写入通用寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 当前的架构寄存器集合
 * @param reg 寄存器编号（AArch64 为 0 - 30；AArch32 仅低 4 位有效）
 * @param val 要写入的寄存器值
 *
 * @details 模式判定方式与 cpu_vcpu_reg_read() 相同：AArch32 下调用
 *          cpu_vcpu_regmode32_write()，否则调用 cpu_vcpu_reg64_write()。
 *          供软件仿真 ARM 指令时使用。
 */
void cpu_vcpu_reg_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg, uint64_t val)
{
    if (regs->pstate & PSR_MODE32) {
        cpu_vcpu_regmode32_write(regs, regs->pstate & PSR_MODE32_MASK, reg & 0xF, val);
    } else {
        cpu_vcpu_reg64_write(vcpu, regs, reg, val);
    }
}

/**
 * @brief 初始化客户机的架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK，私有数据或 Stage2 页表分配失败返回 VMM_ERR_NOMEM
 *
 * @details 仅在首次复位（reset_count 为 0）时执行：分配
 *          struct arm_guest_private，按客户机 id 建立带远程 TLB 刷新属性的
 *          Stage2 页表，并从设备树读取 psci_version（缺省按 PSCI v0.1 处理）。
 */
int arch_guest_init(struct vmm_guest *guest)
{
    uint32_t page_table_attr;

    if (!guest->reset_count) {
        guest->arch_private = vmm_malloc(sizeof(struct arm_guest_private));

        if (!guest->arch_private) {
            return VMM_ERR_NOMEM;
        }

        page_table_attr = MMU_ATTR_REMOTE_TLB_FLUSH;
        page_table_attr |= MMU_ATTR_HW_TAG_VALID;
        arm_guest_private(guest)->ttbl = mmu_page_table_alloc(MMU_STAGE2, -1, page_table_attr, guest->id);

        if (!arm_guest_private(guest)->ttbl) {
            vmm_free(guest->arch_private);
            guest->arch_private = NULL;
            return VMM_ERR_NOMEM;
        }

        if (vmm_device_tree_read_u32(guest->node, "psci_version", &arm_guest_private(guest)->psci_version)) {
            /* By default, assume PSCI v0.1 */
            arm_guest_private(guest)->psci_version = 1;
        }
    }

    return VMM_OK;
}

/**
 * @brief 释放客户机的架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK，Stage2 页表释放失败时返回其错误码
 *
 * @details 私有数据存在时先释放 Stage2 页表，再释放 struct arm_guest_private；
 *          页表释放失败则直接返回，不释放私有数据。
 */
int arch_guest_deinit(struct vmm_guest *guest)
{
    int rc;

    if (guest->arch_private) {
        if ((rc = mmu_page_table_free(arm_guest_private(guest)->ttbl))) {
            return rc;
        }

        vmm_free(guest->arch_private);
    }

    return VMM_OK;
}

/**
 * @brief 客户机添加内存区域时的架构回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 新增的内存区域（当前未使用）
 * @return 固定返回 VMM_OK
 */
int arch_guest_add_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 客户机删除内存区域时的架构回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 被删除的内存区域（当前未使用）
 * @return 固定返回 VMM_OK
 */
int arch_guest_del_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 初始化虚拟 CPU
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_NOMEM、VMM_ERR_INVALID、
 *         VMM_ERR_NOTAVAIL 或子模块初始化的错误码
 *
 * @details 对孤儿与普通 VCPU 都会清零架构寄存器并设置初始 pc、按 8 字节对齐的
 *          sp；孤儿 VCPU 直接以 EL2h 模式返回。普通 VCPU 先临时关闭 CPTR_EL2
 *          与 HSTR_EL2 的协处理器/系统寄存器陷入，再解析设备树 compatible
 *          字符串确定 cpuid 与起始模式（AArch32 需宿主支持 EL1 A32）；首次复位
 *          时分配私有上下文、按 cpuid 设置 ARM_FEATURE_* 特性及其隐含特性，并
 *          初始化 HCR/CPTR/HSTR、VGIC、系统寄存器、VFP、PTRAUTH 与通用定时器
 *          上下文，任一步失败会回滚已分配的资源。最后清除 HCR 中的虚拟异常位、
 *          复位 last_hcpu，并恢复 CPTR_EL2 与 HSTR_EL2。
 */
int arch_vcpu_init(vmm_vcpu_t *vcpu)
{
    int         rc    = VMM_OK;
    uint32_t    cpuid = 0;
    const char *attr;
    irq_flags_t flags;
    uint32_t    saved_cptr_el2, saved_hstr_el2;
    uint32_t    phys_timer_irq, virt_timer_irq;

    /* For both Orphan & Normal VCPUs */
    memset(arm_regs(vcpu), 0, sizeof(arch_regs_t));
    arm_regs(vcpu)->pc = vcpu->start_pc;
    arm_regs(vcpu)->sp = vcpu->stack_virtual_address + (vcpu->stack_size - ARCH_CACHE_LINE_SIZE);
    arm_regs(vcpu)->sp = arm_regs(vcpu)->sp & ~0x7;

    if (!vcpu->is_normal) {
        arm_regs(vcpu)->pstate = PSR_MODE64_EL2h;
        arm_regs(vcpu)->pstate |= PSR_ASYNC_ABORT_DISABLED;
        return VMM_OK;
    }

    /* Save CPTR_EL2 and HSTR_EL2 */
    saved_cptr_el2 = mrs(cptr_el2);
    saved_hstr_el2 = mrs(hstr_el2);

    /* A VCPU running on different host CPU can be resetted
     * using sync IPI. This means we can reach here while VCPU
     * is running and coprocessor/system traps are enabled.
     *
     * We force disable coprocessor and system traps to ensure
     * that we don't touch coprocessor and system registers
     * while traps are enabled.
     */
    msr(cptr_el2, 0x0);
    msr(hstr_el2, 0x0);

    /* Following initialization for normal VCPUs only */
    rc = vmm_device_tree_read_string(vcpu->node, VMM_DEVICE_TREE_COMPATIBLE_ATTR_NAME, &attr);

    if (rc) {
        goto done;
    }

    if (strcmp(attr, "armv7a,cortex-a8") == 0) {
        cpuid                  = ARM_CPUID_CORTEXA8;
        arm_regs(vcpu)->pstate = PSR_MODE32;
    } else if (strcmp(attr, "armv7a,cortex-a9") == 0) {
        cpuid                  = ARM_CPUID_CORTEXA9;
        arm_regs(vcpu)->pstate = PSR_MODE32;
    } else if (strcmp(attr, "armv7a,cortex-a15") == 0) {
        cpuid                  = ARM_CPUID_CORTEXA15;
        arm_regs(vcpu)->pstate = PSR_MODE32;
    } else if (strcmp(attr, "armv7a,cortex-a7") == 0) {
        cpuid                  = ARM_CPUID_CORTEXA7;
        arm_regs(vcpu)->pstate = PSR_MODE32;
    } else if (strcmp(attr, "armv7a,generic") == 0) {
        cpuid                  = ARM_CPUID_ARMV7;
        arm_regs(vcpu)->pstate = PSR_MODE32;
    } else if (strcmp(attr, "armv8,generic") == 0) {
        cpuid = ARM_CPUID_ARMV8;
    } else {
        rc = VMM_ERR_INVALID;
        goto done;
    }

    if (arm_regs(vcpu)->pstate == PSR_MODE32) {
        /* Check if the host supports A32 mode @ EL1 */
        if (!cpu_supports_el1_a32()) {
            vmm_printf("Host does not support AArch32 mode\n");
            rc = VMM_ERR_NOTAVAIL;
            goto done;
        }

        arm_regs(vcpu)->pstate |= PSR_ZERO_MASK;
        arm_regs(vcpu)->pstate |= PSR_MODE32_SUPERVISOR;
    } else {
        arm_regs(vcpu)->pstate |= PSR_MODE64_DEBUG_DISABLED;
        arm_regs(vcpu)->pstate |= PSR_MODE64_EL1h;
    }

    arm_regs(vcpu)->pstate |= PSR_ASYNC_ABORT_DISABLED;
    arm_regs(vcpu)->pstate |= PSR_IRQ_DISABLED;
    arm_regs(vcpu)->pstate |= PSR_FIQ_DISABLED;

    /* First time initialization of private context */
    if (!vcpu->reset_count) {
        /* Alloc private context */
        vcpu->arch_private = vmm_zalloc(sizeof(struct arm_private));

        if (!vcpu->arch_private) {
            rc = VMM_ERR_NOMEM;
            goto done;
        }

        /* Setup CPUID value expected by VCPU in MIDR register
         * as-per HW specifications.
         */
        arm_private(vcpu)->cpuid    = cpuid;
        /* Initialize VCPU features */
        arm_private(vcpu)->features = 0;

        switch (cpuid) {
            case ARM_CPUID_CORTEXA8:
                arm_set_feature(vcpu, ARM_FEATURE_V7);
                arm_set_feature(vcpu, ARM_FEATURE_VFP3);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_THUMB2EE);
                arm_set_feature(vcpu, ARM_FEATURE_DUMMY_C15_REGS);
                arm_set_feature(vcpu, ARM_FEATURE_TRUSTZONE);
                break;

            case ARM_CPUID_CORTEXA9:
                arm_set_feature(vcpu, ARM_FEATURE_V7);
                arm_set_feature(vcpu, ARM_FEATURE_VFP3);
                arm_set_feature(vcpu, ARM_FEATURE_VFP_FP16);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_THUMB2EE);
                arm_set_feature(vcpu, ARM_FEATURE_V7MP);
                arm_set_feature(vcpu, ARM_FEATURE_TRUSTZONE);
                break;

            case ARM_CPUID_CORTEXA7:
                arm_set_feature(vcpu, ARM_FEATURE_V7);
                arm_set_feature(vcpu, ARM_FEATURE_VFP4);
                arm_set_feature(vcpu, ARM_FEATURE_VFP_FP16);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_THUMB2EE);
                arm_set_feature(vcpu, ARM_FEATURE_ARM_DIV);
                arm_set_feature(vcpu, ARM_FEATURE_V7MP);
                arm_set_feature(vcpu, ARM_FEATURE_GENERIC_TIMER);
                arm_set_feature(vcpu, ARM_FEATURE_DUMMY_C15_REGS);
                arm_set_feature(vcpu, ARM_FEATURE_LPAE);
                arm_set_feature(vcpu, ARM_FEATURE_TRUSTZONE);
                break;

            case ARM_CPUID_CORTEXA15:
                arm_set_feature(vcpu, ARM_FEATURE_V7);
                arm_set_feature(vcpu, ARM_FEATURE_VFP4);
                arm_set_feature(vcpu, ARM_FEATURE_VFP_FP16);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_THUMB2EE);
                arm_set_feature(vcpu, ARM_FEATURE_ARM_DIV);
                arm_set_feature(vcpu, ARM_FEATURE_V7MP);
                arm_set_feature(vcpu, ARM_FEATURE_GENERIC_TIMER);
                arm_set_feature(vcpu, ARM_FEATURE_DUMMY_C15_REGS);
                arm_set_feature(vcpu, ARM_FEATURE_LPAE);
                arm_set_feature(vcpu, ARM_FEATURE_TRUSTZONE);
                break;

            case ARM_CPUID_ARMV7:
                arm_set_feature(vcpu, ARM_FEATURE_V7);
                arm_set_feature(vcpu, ARM_FEATURE_VFP4);
                arm_set_feature(vcpu, ARM_FEATURE_VFP_FP16);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_THUMB2EE);
                arm_set_feature(vcpu, ARM_FEATURE_ARM_DIV);
                arm_set_feature(vcpu, ARM_FEATURE_V7MP);
                arm_set_feature(vcpu, ARM_FEATURE_GENERIC_TIMER);
                arm_set_feature(vcpu, ARM_FEATURE_DUMMY_C15_REGS);
                arm_set_feature(vcpu, ARM_FEATURE_LPAE);
                arm_set_feature(vcpu, ARM_FEATURE_TRUSTZONE);
                arm_set_feature(vcpu, ARM_FEATURE_PTRAUTH);
                break;

            case ARM_CPUID_ARMV8:
                arm_set_feature(vcpu, ARM_FEATURE_V8);
                arm_set_feature(vcpu, ARM_FEATURE_VFP4);
                arm_set_feature(vcpu, ARM_FEATURE_VFP_FP16);
                arm_set_feature(vcpu, ARM_FEATURE_NEON);
                arm_set_feature(vcpu, ARM_FEATURE_ARM_DIV);
                arm_set_feature(vcpu, ARM_FEATURE_LPAE);
                arm_set_feature(vcpu, ARM_FEATURE_GENERIC_TIMER);
                arm_set_feature(vcpu, ARM_FEATURE_PTRAUTH);
                break;

            default:
                break;
        };

        /* Some features automatically imply others: */
        if (arm_feature(vcpu, ARM_FEATURE_V7)) {
            arm_set_feature(vcpu, ARM_FEATURE_VAPA);
            arm_set_feature(vcpu, ARM_FEATURE_THUMB2);
            arm_set_feature(vcpu, ARM_FEATURE_MPIDR);

            if (!arm_feature(vcpu, ARM_FEATURE_M)) {
                arm_set_feature(vcpu, ARM_FEATURE_V6K);
            } else {
                arm_set_feature(vcpu, ARM_FEATURE_V6);
            }
        }

        if (arm_feature(vcpu, ARM_FEATURE_V6K)) {
            arm_set_feature(vcpu, ARM_FEATURE_V6);
            arm_set_feature(vcpu, ARM_FEATURE_MVFR);
        }

        if (arm_feature(vcpu, ARM_FEATURE_V6)) {
            arm_set_feature(vcpu, ARM_FEATURE_V5);

            if (!arm_feature(vcpu, ARM_FEATURE_M)) {
                arm_set_feature(vcpu, ARM_FEATURE_AUXCR);
            }
        }

        if (arm_feature(vcpu, ARM_FEATURE_V5)) {
            arm_set_feature(vcpu, ARM_FEATURE_V4T);
        }

        if (arm_feature(vcpu, ARM_FEATURE_M)) {
            arm_set_feature(vcpu, ARM_FEATURE_THUMB_DIV);
        }

        if (arm_feature(vcpu, ARM_FEATURE_ARM_DIV)) {
            arm_set_feature(vcpu, ARM_FEATURE_THUMB_DIV);
        }

        if (arm_feature(vcpu, ARM_FEATURE_VFP4)) {
            arm_set_feature(vcpu, ARM_FEATURE_VFP3);
        }

        if (arm_feature(vcpu, ARM_FEATURE_VFP3)) {
            arm_set_feature(vcpu, ARM_FEATURE_VFP);
        }

        if (arm_feature(vcpu, ARM_FEATURE_LPAE)) {
            arm_set_feature(vcpu, ARM_FEATURE_PXN);
        }

        /* Initialize Hypervisor Configuration */
        INIT_SPIN_LOCK(&arm_private(vcpu)->hcr_lock);
        arm_private(vcpu)->hcr =
            (HCR_TSW_MASK | HCR_TACR_MASK | HCR_TIDCP_MASK | HCR_TSC_MASK | HCR_TWE_MASK | HCR_TWI_MASK | HCR_FB_MASK | HCR_AMO_MASK | HCR_IMO_MASK |
             HCR_FMO_MASK | HCR_SWIO_MASK | HCR_VM_MASK);

        if (!(arm_regs(vcpu)->pstate & PSR_MODE32)) {
            arm_private(vcpu)->hcr |= HCR_RW_MASK;
        }

        /* Initialize Coprocessor Trap Register */
        arm_private(vcpu)->cptr = CPTR_TTA_MASK;
        arm_private(vcpu)->cptr |= CPTR_TFP_MASK;
        /* Initialize Hypervisor System Trap Register */
        arm_private(vcpu)->hstr = 0;
        /* Cleanup VGIC context first time */
        arm_vgic_cleanup(vcpu);
    }

    /* Clear virtual exception bits in HCR */
    vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);
    arm_private(vcpu)->hcr &= ~(HCR_VSE_MASK | HCR_VI_MASK | HCR_VF_MASK);
    vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);

    /* Set last host CPU to invalid value */
    arm_private(vcpu)->last_hcpu = 0xFFFFFFFF;

    /* Initialize sysregs context */
    rc                           = cpu_vcpu_sysregs_init(vcpu, cpuid);

    if (rc) {
        goto fail_sysregs_init;
    }

    /* Initialize VFP context */
    rc = cpu_vcpu_vfp_init(vcpu);

    if (rc) {
        goto fail_vfp_init;
    }

    /* Initialize PTRAUTH context */
    rc = cpu_vcpu_ptrauth_init(vcpu);

    if (rc) {
        goto fail_ptrauth_init;
    }

    /* Initialize generic timer context */
    if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
        if (vmm_device_tree_read_u32(vcpu->node, "gentimer_phys_irq", &phys_timer_irq)) {
            phys_timer_irq = 0;
        }

        if (vmm_device_tree_read_u32(vcpu->node, "gentimer_virt_irq", &virt_timer_irq)) {
            virt_timer_irq = 0;
        }

        rc = generic_timer_vcpu_context_init(vcpu, &arm_gentimer_context(vcpu), phys_timer_irq, virt_timer_irq);

        if (rc) {
            goto fail_gentimer_init;
        }
    }

    rc = VMM_OK;
    goto done;

fail_gentimer_init:

    if (!vcpu->reset_count) {
        cpu_vcpu_ptrauth_deinit(vcpu);
    }

fail_ptrauth_init:

    if (!vcpu->reset_count) {
        cpu_vcpu_vfp_deinit(vcpu);
    }

fail_vfp_init:

    if (!vcpu->reset_count) {
        cpu_vcpu_sysregs_deinit(vcpu);
    }

fail_sysregs_init:

    if (!vcpu->reset_count) {
        vmm_free(vcpu->arch_private);
        vcpu->arch_private = NULL;
    }

done:
    msr(cptr_el2, saved_cptr_el2);
    msr(hstr_el2, saved_hstr_el2);
    return rc;
}

/**
 * @brief 反初始化虚拟 CPU
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，通用定时器上下文释放失败时返回其错误码
 *
 * @details 对孤儿与普通 VCPU 都清零架构寄存器，孤儿 VCPU 到此结束。普通 VCPU
 *          为与 arch_vcpu_init() 保持一致，先临时关闭 CPTR_EL2 与 HSTR_EL2 的
 *          陷入，再依次释放通用定时器、PTRAUTH、VFP、系统寄存器上下文和私有
 *          上下文，最后恢复 CPTR_EL2 与 HSTR_EL2。
 */
int arch_vcpu_deinit(vmm_vcpu_t *vcpu)
{
    int      rc = VMM_OK;
    uint32_t saved_cptr_el2, saved_hstr_el2;

    /* For both Orphan & Normal VCPUs */
    memset(arm_regs(vcpu), 0, sizeof(arch_regs_t));

    /* For Orphan VCPUs do nothing else */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* Save CPTR_EL2 and HSTR_EL2 */
    saved_cptr_el2 = mrs(cptr_el2);
    saved_hstr_el2 = mrs(hstr_el2);

    /* We force disable coprocessor and system traps to be
     * consistent with arch_vcpu_init() function.
     */
    msr(cptr_el2, 0x0);
    msr(hstr_el2, 0x0);

    /* Free Generic Timer Context */
    if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
        if ((rc = generic_timer_vcpu_context_deinit(vcpu, &arm_gentimer_context(vcpu)))) {
            goto done;
        }
    }

    /* Free PTRAUTH context */
    rc = cpu_vcpu_ptrauth_deinit(vcpu);

    if (rc) {
        goto done;
    }

    /* Free VFP context */
    rc = cpu_vcpu_vfp_deinit(vcpu);

    if (rc) {
        goto done;
    }

    /* Free sysregs context */
    rc = cpu_vcpu_sysregs_deinit(vcpu);

    if (rc) {
        goto done;
    }

    /* Free private context */
    vmm_free(vcpu->arch_private);
    vcpu->arch_private = NULL;

    rc                 = VMM_OK;

done:
    msr(cptr_el2, saved_cptr_el2);
    msr(hstr_el2, saved_hstr_el2);
    return rc;
}

/**
 * @brief 切换虚拟 CPU 的架构上下文
 *
 * @param vcpu_on_thread 即将被换下的虚拟 CPU，为 NULL 表示无需保存现场
 * @param vcpu 即将运行的虚拟 CPU
 * @param regs 当前宿主 CPU 的架构寄存器集合
 *
 * @details 先把 HCR_EL2/CPTR_EL2/HSTR_EL2 复位为默认值。换下 vcpu_on_thread
 *          时保存其通用寄存器、pc/lr/sp/pstate，普通 VCPU 还需保存 VGIC、
 *          系统寄存器、VFP、PTRAUTH 与通用定时器上下文，并记录所在宿主 CPU。
 *          随后用 vcpu 的私有寄存器恢复 regs，普通 VCPU 依次恢复定时器、
 *          PTRAUTH、VFP、系统寄存器、VGIC 上下文，写回 HCR/CPTR/HSTR 与
 *          Stage2 页表；若迁移到了新的宿主 CPU 则失效全部客户机 TLB。最后
 *          用 clrex() 清除独占监视器。
 */
void arch_vcpu_switch(vmm_vcpu_t *vcpu_on_thread, vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t    ite;
    irq_flags_t flags;

    /* Clear hypervisor context */
    msr(hcr_el2, HCR_DEFAULT_BITS);
    msr(cptr_el2, 0x0);
    msr(hstr_el2, 0x0);

    /* Save user registers & banked registers */
    if (vcpu_on_thread) {
        arm_regs(vcpu_on_thread)->pc = regs->pc;
        arm_regs(vcpu_on_thread)->lr = regs->lr;
        arm_regs(vcpu_on_thread)->sp = regs->sp;

        for (ite = 0; ite < CPU_GPR_COUNT; ite++) {
            arm_regs(vcpu_on_thread)->gpr[ite] = regs->gpr[ite];
        }

        arm_regs(vcpu_on_thread)->pstate = regs->pstate;

        if (vcpu_on_thread->is_normal) {
            /* Update last host CPU */
            arm_private(vcpu_on_thread)->last_hcpu = vmm_smp_processor_id();
            /* Save VGIC context */
            arm_vgic_save(vcpu_on_thread);
            /* Save sysregs context */
            cpu_vcpu_sysregs_save(vcpu_on_thread);
            /* Save VFP and SIMD context */
            cpu_vcpu_vfp_save(vcpu_on_thread);
            /* Save PTRAUTH context */
            cpu_vcpu_ptrauth_save(vcpu_on_thread);

            /* Save generic timer */
            if (arm_feature(vcpu_on_thread, ARM_FEATURE_GENERIC_TIMER)) {
                generic_timer_vcpu_context_save(vcpu_on_thread, arm_gentimer_context(vcpu_on_thread));
            }
        }
    }

    /* Restore user registers & special registers */
    regs->pc = arm_regs(vcpu)->pc;
    regs->lr = arm_regs(vcpu)->lr;
    regs->sp = arm_regs(vcpu)->sp;

    for (ite = 0; ite < CPU_GPR_COUNT; ite++) {
        regs->gpr[ite] = arm_regs(vcpu)->gpr[ite];
    }

    regs->pstate = arm_regs(vcpu)->pstate;

    if (vcpu->is_normal) {
        /* Restore generic timer */
        if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
            generic_timer_vcpu_context_restore(vcpu, arm_gentimer_context(vcpu));
        }

        /* Restore PTRAUTH context */
        cpu_vcpu_ptrauth_restore(vcpu);
        /* Restore VFP and SIMD context */
        cpu_vcpu_vfp_restore(vcpu);
        /* Restore sysregs context */
        cpu_vcpu_sysregs_restore(vcpu);
        /* Restore VGIC context */
        arm_vgic_restore(vcpu);
        /* Update hypervisor context */
        vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);
        msr(hcr_el2, arm_private(vcpu)->hcr);
        vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);
        msr(cptr_el2, arm_private(vcpu)->cptr);
        msr(hstr_el2, arm_private(vcpu)->hstr);
        /* Update hypervisor Stage2 MMU context */
        mmu_stage2_change_page_table(arm_guest_private(vcpu->guest)->ttbl);

        /* Flush TLB if moved to new host CPU */
        if (arm_private(vcpu)->last_hcpu != vmm_smp_processor_id()) {
            /* Invalidate all guest TLB enteries because
             * we might have stale guest TLB enteries from
             * our previous run on new_hcpu host CPU
             */
            inv_tlb_guest_allis();
            /* Ensure changes are visible */
            dsb(sy);
            isb();
        }
    }

    /* Clear exclusive monitor */
    clrex();
}

/**
 * @brief VCPU 上下文切换后的收尾处理
 *
 * @param vcpu 已切换到的虚拟 CPU
 * @param regs 当前的架构寄存器集合（当前未使用）
 *
 * @details 孤儿 VCPU 无需处理；具备通用定时器特性的普通 VCPU 在恢复之后补做
 *          post-restore，以便正确处理切换期间错过的定时器中断。
 */
void arch_vcpu_post_switch(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* Nothing to do here for Orphan VCPUs */
    if (!vcpu->is_normal) {
        return;
    }

    /* Post restore generic timer */
    if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
        generic_timer_vcpu_context_post_restore(vcpu, arm_gentimer_context(vcpu));
    }
}

/**
 * @brief 触发一次 HVC 调用以抢占孤儿 VCPU
 *
 * @details 在 hypervisor 模式下执行 HVC #0 人为制造一次软中断，
 *          do_soft_irq() 随后会调用 vmm_scheduler_preempt_orphan()，
 *          把当前 CPU 从孤儿 VCPU 上切回调度器。
 */
void arch_vcpu_preempt_orphan(void)
{
    /* Trigger HVC call from hypervisor mode. This will cause
     * do_soft_irq() function to call vmm_scheduler_preempt_orphan()
     */
    asm volatile("hvc #0\t\n");
}

/**
 * @brief 输出 VCPU 的核心寄存器与通用寄存器
 *
 * @param cdev 用于输出的字符设备，为 NULL 时输出到默认控制台
 * @param regs 要转储的架构寄存器集合
 *
 * @details 先输出 SP、LR、PC 与 PSTATE（仅低 32 位），再每行两个地输出
 *          X0 - X29 共 CPU_GPR_COUNT 个通用寄存器。
 */
static void __cpu_vcpu_dump_user_reg(vmm_char_device_t *cdev, arch_regs_t *regs)
{
    uint32_t i;

    vmm_cdev_printf(cdev, "Core Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%016lx %11s=0x%016lx\n", "SP", regs->sp, "LR", regs->lr);
    vmm_cdev_printf(cdev, " %11s=0x%016lx %11s=0x%08lx\n", "PC", regs->pc, "PSTATE", (regs->pstate & 0xffffffff));
    vmm_cdev_printf(cdev, "General Purpose Registers");

    for (i = 0; i < (CPU_GPR_COUNT); i++) {
        if (i % 2 == 0) {
            vmm_cdev_printf(cdev, "\n");
        }

        vmm_cdev_printf(cdev, " %9s%02d=0x%016lx", "X", i, regs->gpr[i]);
    }

    vmm_cdev_printf(cdev, "\n");
}

/**
 * @brief 输出 VCPU 的寄存器到默认控制台
 *
 * @param regs 要转储的架构寄存器集合
 */
void cpu_vcpu_dump_user_reg(arch_regs_t *regs)
{
    __cpu_vcpu_dump_user_reg(NULL, regs);
}

/**
 * @brief 输出 VCPU 的全部寄存器内容
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 目标虚拟 CPU
 *
 * @details 孤儿与普通 VCPU 都先转储通用寄存器；普通 VCPU 还额外输出 HCR_EL2、
 *          CPTR_EL2、HSTR_EL2、TTBR_EL2 等 EL2 上下文，以及 VFP、PTRAUTH 与
 *          系统寄存器上下文。
 */
void arch_vcpu_regs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct arm_private *p;

    /* For both Normal & Orphan VCPUs */
    __cpu_vcpu_dump_user_reg(cdev, arm_regs(vcpu));

    /* For only Normal VCPUs */
    if (!vcpu->is_normal) {
        return;
    }

    /* Get private context */
    p = arm_private(vcpu);

    /* Hypervisor context */
    vmm_cdev_printf(cdev, "Hypervisor EL2 Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%016lx %11s=0x%016lx\n", "HCR_EL2", p->hcr, "CPTR_EL2", p->cptr);
    vmm_cdev_printf(cdev, " %11s=0x%016lx %11s=0x%016lx\n", "HSTR_EL2", p->hstr, "TTBR_EL2", arm_guest_private(vcpu->guest)->ttbl->table_phy_addr);

    /* Print VFP context */
    cpu_vcpu_vfp_dump(cdev, vcpu);

    /* Print PTRAUTH context */
    cpu_vcpu_ptrauth_dump(cdev, vcpu);

    /* Print sysregs context */
    cpu_vcpu_sysregs_dump(cdev, vcpu);
}

/**
 * @brief 输出 VCPU 的架构相关统计信息
 *
 * @param cdev 用于输出的字符设备（当前未使用）
 * @param vcpu 目标虚拟 CPU（当前未使用）
 *
 * @details ARM64 目前无架构特有的统计项，本函数不做任何输出。
 */
void arch_vcpu_stat_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    /* For now no arch specific stats */
}
