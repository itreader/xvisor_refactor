/**
 * Copyright (c) 2012 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modifycpu_vcpu_helper.c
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
 * @author Anup Patel (anup@brainfault.org)
 * @brief source of VCPU helper functions
 */

#include <arch_barrier.h>
#include <arch_vcpu.h>
#include <generic_mmu.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <arch_cache.h>
#include <arm_features.h>
#include <cpu_cache.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_cp14.h>
#include <cpu_vcpu_cp15.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_switch.h>
#include <cpu_vcpu_vfp.h>
#include <generic_timer.h>

/**
 * @brief 挂起指定 VCPU
 *
 * @param vcpu 待挂起的 VCPU
 * @param regs 触发挂起时的客户机寄存器上下文，用于转储
 *
 * @details 若 VCPU 尚未处于挂起状态，先打印并转储用户寄存器，
 *          再调用 vmm_manager_vcpu_halt() 将其挂起。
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
 * @brief 按处理器模式读取 VCPU 的 banked 通用寄存器
 *
 * @param vcpu 目标 VCPU，用于访问其私有 banked 上下文
 * @param regs 通用寄存器上下文，提供 R0-R12、USER/SYSTEM 模式的 LR 与 PC
 * @param mode 目标 CPSR 模式（USER/SYSTEM/FIQ/IRQ/SUPERVISOR/ABORT/UNDEFINED）
 * @param reg_num 寄存器编号：13 为 SP、14 为 LR、15 为 PC，其余为 R0-R12
 * @return 读取到的寄存器值；模式或编号不匹配（含 SP/LR 的 USER/SYSTEM
 *         以外未覆盖组合）时返回 0
 *
 * @details 对 FIQ 等模式的 R8-R14 及 SP 通过 mrs 指令读取硬件寄存器并
 *          同步刷新到私有 banked 副本；R0-R7、用户模式的 LR 与 PC 直接
 *          从 regs 读取。仅适用于当前正在运行的 VCPU。
 */
uint32_t cpu_vcpu_regmode_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t mode, uint32_t reg_num)
{
    uint32_t hwreg;

    switch (reg_num) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
            return regs->gpr[reg_num];

        case 8:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" mrs     %0, r8_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = hwreg;
                return hwreg;
            } else {
                return regs->gpr[reg_num];
            }

        case 9:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" mrs     %0, r9_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = hwreg;
                return hwreg;
            } else {
                return regs->gpr[reg_num];
            }

        case 10:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" mrs     %0, r10_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = hwreg;
                return hwreg;
            } else {
                return regs->gpr[reg_num];
            }

        case 11:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" mrs     %0, r11_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = hwreg;
                return hwreg;
            } else {
                return regs->gpr[reg_num];
            }

        case 12:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" mrs     %0, r12_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = hwreg;
                return hwreg;
            } else {
                return regs->gpr[reg_num];
            }

        case 13:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    asm volatile(" mrs     %0, SP_usr\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_usr = hwreg;
                    return hwreg;

                case CPSR_MODE_FIQ:
                    asm volatile(" mrs     %0, SP_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_fiq = hwreg;
                    return hwreg;

                case CPSR_MODE_IRQ:
                    asm volatile(" mrs     %0, SP_irq\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_irq = hwreg;
                    return hwreg;

                case CPSR_MODE_SUPERVISOR:
                    asm volatile(" mrs     %0, SP_svc\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_svc = hwreg;
                    return hwreg;

                case CPSR_MODE_ABORT:
                    asm volatile(" mrs     %0, SP_abt\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_abt = hwreg;
                    return hwreg;

                case CPSR_MODE_UNDEFINED:
                    asm volatile(" mrs     %0, SP_und\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.sp_und = hwreg;
                    return hwreg;

                default:
                    break;
            };

            break;

        case 14:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    return regs->lr;

                case CPSR_MODE_FIQ:
                    asm volatile(" mrs     %0, LR_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.lr_fiq = hwreg;
                    return hwreg;

                case CPSR_MODE_IRQ:
                    asm volatile(" mrs     %0, LR_irq\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.lr_irq = hwreg;
                    return hwreg;

                case CPSR_MODE_SUPERVISOR:
                    asm volatile(" mrs     %0, LR_svc\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.lr_svc = hwreg;
                    return hwreg;

                case CPSR_MODE_ABORT:
                    asm volatile(" mrs     %0, LR_abt\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.lr_abt = hwreg;
                    return hwreg;

                case CPSR_MODE_UNDEFINED:
                    asm volatile(" mrs     %0, LR_und\n\t" : "=r"(hwreg)::"memory", "cc");
                    arm_private(vcpu)->bnk.lr_und = hwreg;
                    return hwreg;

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
 * @brief 按处理器模式写入 VCPU 的 banked 通用寄存器
 *
 * @param vcpu 目标 VCPU，用于更新其私有 banked 上下文
 * @param regs 通用寄存器上下文，接收 R0-R12、USER/SYSTEM 模式的 LR 与 PC
 * @param mode 目标 CPSR 模式（USER/SYSTEM/FIQ/IRQ/SUPERVISOR/ABORT/UNDEFINED）
 * @param reg_num 寄存器编号：13 为 SP、14 为 LR、15 为 PC，其余为 R0-R12
 * @param reg_val 写入的寄存器值
 *
 * @details 与 cpu_vcpu_regmode_read() 对称：对 FIQ 等模式的 R8-R14 及
 *          SP 通过 msr 指令写入硬件寄存器并同步更新私有 banked 副本；
 *          未匹配的模式或编号不做任何操作。仅适用于当前正在运行的 VCPU。
 */
void cpu_vcpu_regmode_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t mode, uint32_t reg_num, uint32_t reg_val)
{
    switch (reg_num) {
        case 0:
        case 1:
        case 2:
        case 3:
        case 4:
        case 5:
        case 6:
        case 7:
            regs->gpr[reg_num] = reg_val;
            break;

        case 8:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" msr     r8_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = reg_val;
            } else {
                regs->gpr[reg_num] = reg_val;
            }

            break;

        case 9:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" msr     r9_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = reg_val;
            } else {
                regs->gpr[reg_num] = reg_val;
            }

            break;

        case 10:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" msr     r10_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = reg_val;
            } else {
                regs->gpr[reg_num] = reg_val;
            }

            break;

        case 11:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" msr     r11_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = reg_val;
            } else {
                regs->gpr[reg_num] = reg_val;
            }

            break;

        case 12:
            if (mode == CPSR_MODE_FIQ) {
                asm volatile(" msr     r12_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                arm_private(vcpu)->bnk.gpr_fiq[reg_num - 8] = reg_val;
            } else {
                regs->gpr[reg_num] = reg_val;
            }

            break;

        case 13:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    asm volatile(" msr     SP_usr, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_usr = reg_val;
                    break;

                case CPSR_MODE_FIQ:
                    asm volatile(" msr     SP_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_fiq = reg_val;
                    break;

                case CPSR_MODE_IRQ:
                    asm volatile(" msr     SP_irq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_irq = reg_val;
                    break;

                case CPSR_MODE_SUPERVISOR:
                    asm volatile(" msr     SP_svc, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_svc = reg_val;
                    break;

                case CPSR_MODE_ABORT:
                    asm volatile(" msr     SP_abt, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_abt = reg_val;
                    break;

                case CPSR_MODE_UNDEFINED:
                    asm volatile(" msr     SP_und, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.sp_und = reg_val;
                    break;

                default:
                    break;
            };

            break;

        case 14:
            switch (mode) {
                case CPSR_MODE_USER:
                case CPSR_MODE_SYSTEM:
                    regs->lr = reg_val;
                    break;

                case CPSR_MODE_FIQ:
                    asm volatile(" msr     LR_fiq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.lr_fiq = reg_val;
                    break;

                case CPSR_MODE_IRQ:
                    asm volatile(" msr     LR_irq, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.lr_irq = reg_val;
                    break;

                case CPSR_MODE_SUPERVISOR:
                    asm volatile(" msr     LR_svc, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.lr_svc = reg_val;
                    break;

                case CPSR_MODE_ABORT:
                    asm volatile(" msr     LR_abt, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.lr_abt = reg_val;
                    break;

                case CPSR_MODE_UNDEFINED:
                    asm volatile(" msr     LR_und, %0\n\t" ::"r"(reg_val) : "memory", "cc");
                    arm_private(vcpu)->bnk.lr_und = reg_val;
                    break;

                default:
                    break;
            };

            break;

        case 15:
            regs->pc = reg_val;
            break;

        default:
            break;
    };
}

/**
 * @brief 按当前 CPSR 模式读取 VCPU 通用寄存器
 *
 * @param vcpu 目标 VCPU
 * @param regs 通用寄存器上下文，其 cpsr 字段决定读取模式
 * @param reg_num 寄存器编号（见 cpu_vcpu_regmode_read()）
 * @return 读取到的寄存器值；编号或模式不匹配时返回 0
 *
 * @details 从 regs->cpsr 提取模式位后转调 cpu_vcpu_regmode_read()。
 */
uint32_t cpu_vcpu_reg_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num)
{
    return cpu_vcpu_regmode_read(vcpu, regs, regs->cpsr & CPSR_MODE_MASK, reg_num);
}

/**
 * @brief 按当前 CPSR 模式写入 VCPU 通用寄存器
 *
 * @param vcpu 目标 VCPU
 * @param regs 通用寄存器上下文，其 cpsr 字段决定写入模式
 * @param reg_num 寄存器编号（见 cpu_vcpu_regmode_write()）
 * @param reg_val 写入的寄存器值
 *
 * @details 从 regs->cpsr 提取模式位后转调 cpu_vcpu_regmode_write()。
 */
void cpu_vcpu_reg_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t reg_num, uint32_t reg_val)
{
    cpu_vcpu_regmode_write(vcpu, regs, regs->cpsr & CPSR_MODE_MASK, reg_num, reg_val);
}

/**
 * @brief 读取指定异常模式的 SPSR
 *
 * @param vcpu 目标 VCPU，必须为当前调度的 VCPU，否则触发 vmm_panic
 * @param mode 目标 CPSR 模式（ABORT/UNDEFINED/SUPERVISOR/IRQ/FIQ）
 * @return 对应模式的 SPSR 值；模式不匹配时返回 0
 *
 * @details 通过 mrs 指令读取硬件 SPSR_xxx，并同步刷新到私有 banked 副本。
 */
uint32_t cpu_vcpu_spsr_retrieve(vmm_vcpu_t *vcpu, uint32_t mode)
{
    uint32_t hwreg;

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    /* Find out correct SPSR */
    switch (mode) {
        case CPSR_MODE_ABORT:
            asm volatile(" mrs     %0, SPSR_abt\n\t" : "=r"(hwreg)::"memory", "cc");
            arm_private(vcpu)->bnk.spsr_abt = hwreg;
            return hwreg;

        case CPSR_MODE_UNDEFINED:
            asm volatile(" mrs     %0, SPSR_und\n\t" : "=r"(hwreg)::"memory", "cc");
            arm_private(vcpu)->bnk.spsr_und = hwreg;
            return hwreg;

        case CPSR_MODE_SUPERVISOR:
            asm volatile(" mrs     %0, SPSR_svc\n\t" : "=r"(hwreg)::"memory", "cc");
            arm_private(vcpu)->bnk.spsr_svc = hwreg;
            return hwreg;

        case CPSR_MODE_IRQ:
            asm volatile(" mrs     %0, SPSR_irq\n\t" : "=r"(hwreg)::"memory", "cc");
            arm_private(vcpu)->bnk.spsr_irq = hwreg;
            return hwreg;

        case CPSR_MODE_FIQ:
            asm volatile(" mrs     %0, SPSR_fiq\n\t" : "=r"(hwreg)::"memory", "cc");
            arm_private(vcpu)->bnk.spsr_fiq = hwreg;
            return hwreg;

        default:
            break;
    };

    return 0;
}

/**
 * @brief 更新指定异常模式的 SPSR
 *
 * @param vcpu 目标 VCPU，须为非空的 Normal VCPU 且为当前调度的 VCPU
 * @param mode 目标 CPSR 模式（ABORT/UNDEFINED/SUPERVISOR/IRQ/FIQ）
 * @param new_spsr 写入的新 SPSR 值
 * @return 成功返回 VMM_OK；vcpu 为空或非 Normal VCPU 返回 VMM_ERR_FAIL
 *
 * @details 通过 msr 指令写入硬件 SPSR_xxx，并同步更新私有 banked 副本；
 *          vcpu 不是当前调度的 VCPU 时触发 vmm_panic。
 */
int cpu_vcpu_spsr_update(vmm_vcpu_t *vcpu, uint32_t mode, uint32_t new_spsr)
{
    /* Sanity check */
    if (!vcpu || !vcpu->is_normal) {
        return VMM_ERR_FAIL;
    }

    if (vcpu != vmm_scheduler_current_vcpu()) {
        /* This function should only be called for current VCPU */
        vmm_panic("%s not called for current vcpu\n", __func__);
    }

    /* Update appropriate SPSR */
    switch (mode) {
        case CPSR_MODE_ABORT:
            asm volatile(" msr     SPSR_abt, %0\n\t" ::"r"(new_spsr) : "memory", "cc");
            arm_private(vcpu)->bnk.spsr_abt = new_spsr;
            break;

        case CPSR_MODE_UNDEFINED:
            asm volatile(" msr     SPSR_und, %0\n\t" ::"r"(new_spsr) : "memory", "cc");
            arm_private(vcpu)->bnk.spsr_und = new_spsr;
            break;

        case CPSR_MODE_SUPERVISOR:
            asm volatile(" msr     SPSR_svc, %0\n\t" ::"r"(new_spsr) : "memory", "cc");
            arm_private(vcpu)->bnk.spsr_svc = new_spsr;
            break;

        case CPSR_MODE_IRQ:
            asm volatile(" msr     SPSR_irq, %0\n\t" ::"r"(new_spsr) : "memory", "cc");
            arm_private(vcpu)->bnk.spsr_irq = new_spsr;
            break;

        case CPSR_MODE_FIQ:
            asm volatile(" msr     SPSR_fiq, %0\n\t" ::"r"(new_spsr) : "memory", "cc");
            arm_private(vcpu)->bnk.spsr_fiq = new_spsr;
            break;

        default:
            break;
    };

    /* Return success */
    return VMM_OK;
}

/**
 * @brief 初始化客户机的 ARM 架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK；分配私有数据或 Stage2 页表失败返回 VMM_ERR_NOMEM
 *
 * @details 仅在首次复位（reset_count 为 0）时执行：分配
 *          arm_guest_private，分配带远程 TLB 刷新属性的 MMU_STAGE2
 *          页表，并从设备树读取 psci_version（缺省按 PSCI v0.1 处理）。
 */
int arch_guest_init(struct vmm_guest *guest)
{
    uint32_t page_table_attr;

    if (!guest->reset_count) {
        guest->arch_private = vmm_zalloc(sizeof(struct arm_guest_private));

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
 * @brief 销毁客户机的 ARM 架构私有数据
 *
 * @param guest 目标客户机
 * @return 成功返回 VMM_OK；Stage2 页表释放失败时返回其错误码
 *
 * @details 先释放 Stage2 页表，再释放 arm_guest_private 内存。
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
 * @brief 客户机新增内存区域时的架构侧回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 新增的内存区域（当前未使用）
 * @return 恒返回 VMM_OK（ARM32VE 无需架构侧处理）
 */
int arch_guest_add_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 客户机删除内存区域时的架构侧回调
 *
 * @param guest 目标客户机（当前未使用）
 * @param region 删除的内存区域（当前未使用）
 * @return 恒返回 VMM_OK（ARM32VE 无需架构侧处理）
 */
int arch_guest_del_region(struct vmm_guest *guest, struct vmm_region *region)
{
    return VMM_OK;
}

/**
 * @brief 初始化 VCPU 的 ARM 架构上下文
 *
 * @param vcpu 待初始化的 VCPU（Orphan 与 Normal 均会调用）
 * @return 成功返回 VMM_OK；设备树缺 compatible、compatible 不认识、
 *         私有上下文分配失败或 VFP/CP14/CP15/通用定时器初始化失败时
 *         返回相应错误码
 *
 * @details 对 Orphan 与 Normal VCPU 清零寄存器组并设置 PC、按 AAPCS
 *          8 字节对齐的栈顶指针及 CPSR（Normal 进 Supervisor 并屏蔽
 *          IRQ/FIQ，Orphan 进 Hypervisor 模式）后即返回。Normal VCPU
 *          还会：临时关闭 HCPTR/HSTR 陷入，按 compatible 字符串确定
 *          虚拟 CPUID 并设置特性位，首次复位时分配 arm_private、
 *          初始化 Hypervisor 配置（HCR/HCPTR/HSTR）并清理 VGIC，
 *          随后清零 banked 寄存器并依次初始化 VFP、CP14、CP15 与
 *          通用定时器上下文；任一步失败会按逆序回滚后恢复 HCPTR/HSTR。
 */
int arch_vcpu_init(vmm_vcpu_t *vcpu)
{
    int                 rc    = VMM_OK, ite;
    uint32_t            cpuid = 0, saved_hcptr, saved_hstr;
    struct arm_private *p;
    const char         *attr;
    irq_flags_t         flags;
    uint32_t            phys_timer_irq, virt_timer_irq;

    /* For both Orphan & Normal VCPUs */
    memset(arm_regs(vcpu), 0, sizeof(arch_regs_t));
    arm_regs(vcpu)->pc = vcpu->start_pc;
    /*
     * Stacks must be 64-bits aligned to respect AAPCS:
     * Procedure Call Standard for the ARM Architecture.
     * To do so, AAPCS advises that all SP must be set to
     * a value which is 0 modulo 8.
     * The compiler takes care of the frame size.
     *
     * This is terribly important because it messes runtime
     * with values greater than 32 bits (e.g. 64-bits integers).
     */
    arm_regs(vcpu)->sp = vcpu->stack_virtual_address + (vcpu->stack_size - ARCH_CACHE_LINE_SIZE);
    arm_regs(vcpu)->sp = arm_regs(vcpu)->sp & ~0x7;

    if (vcpu->is_normal) {
        arm_regs(vcpu)->cpsr = CPSR_ZERO_MASK;
        arm_regs(vcpu)->cpsr |= CPSR_ASYNC_ABORT_DISABLED;
        arm_regs(vcpu)->cpsr |= CPSR_IRQ_DISABLED;
        arm_regs(vcpu)->cpsr |= CPSR_FIQ_DISABLED;
        arm_regs(vcpu)->cpsr |= CPSR_MODE_SUPERVISOR;
    } else {
        arm_regs(vcpu)->cpsr = CPSR_ZERO_MASK;
        arm_regs(vcpu)->cpsr |= CPSR_ASYNC_ABORT_DISABLED;
        arm_regs(vcpu)->cpsr |= CPSR_MODE_HYPERVISOR;
    }

    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* For only Normal VCPUs */

    /* Save HCPTR and HSTR */
    saved_hcptr = read_hcptr();
    saved_hstr  = read_hstr();

    /* A VCPU running on different host CPU can be resetted
     * using sync IPI. This means we can reach here while VCPU
     * is running and coprocessor/system traps are enabled.
     *
     * We force disable coprocessor and system traps to ensure
     * that we don't touch coprocessor and system registers
     * while traps are enabled.
     */
    write_hcptr(0x0);
    write_hstr(0x0);

    /* Determine CPUID from VCPU compatible string */
    rc = vmm_device_tree_read_string(vcpu->node, VMM_DEVICE_TREE_COMPATIBLE_ATTR_NAME, &attr);

    if (rc) {
        goto done;
    }

    if (strcmp(attr, "armv7a,cortex-a8") == 0) {
        cpuid = ARM_CPUID_CORTEXA8;
    } else if (strcmp(attr, "armv7a,cortex-a9") == 0) {
        cpuid = ARM_CPUID_CORTEXA9;
    } else if (strcmp(attr, "armv7a,cortex-a15") == 0) {
        cpuid = ARM_CPUID_CORTEXA15;
    } else if (strcmp(attr, "armv7a,cortex-a7") == 0) {
        cpuid = ARM_CPUID_CORTEXA7;
    } else if (strcmp(attr, "armv7a,generic") == 0) {
        cpuid = ARM_CPUID_ARMV7;
    } else {
        rc = VMM_ERR_INVALID;
        goto done;
    }

    /* First time initialization of private context */
    if (!vcpu->reset_count) {
        /* Alloc private context */
        vcpu->arch_private = vmm_zalloc(sizeof(struct arm_private));

        if (!vcpu->arch_private) {
            rc = VMM_ERR_NOMEM;
            goto done;
        }

        p           = arm_private(vcpu);
        /* Setup CPUID value expected by VCPU in MIDR register
         * as-per HW specifications.
         */
        p->cpuid    = cpuid;
        /* Initialize VCPU features */
        p->features = 0;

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
        INIT_SPIN_LOCK(&p->hcr_lock);
        p->hcr =
            (HCR_TAC_MASK | HCR_TSW_MASK | HCR_TIDCP_MASK | HCR_TSC_MASK | HCR_TWE_MASK | HCR_TWI_MASK | HCR_FB_MASK | HCR_AMO_MASK | HCR_IMO_MASK |
             HCR_FMO_MASK | HCR_SWIO_MASK | HCR_VM_MASK);
        p->hcptr = (HCPTR_TTA_MASK | HCPTR_TASE_MASK | HCPTR_TCP_MASK);
        p->hstr  = (HSTR_TJDBX_MASK | HSTR_TTEE_MASK | HSTR_T9_MASK | HSTR_T15_MASK);
        /* Cleanup VGIC context first time */
        arm_vgic_cleanup(vcpu);
    }

    /* Get pointer to private context */
    p = arm_private(vcpu);

    /* Clear virtual exception bits in HCR */
    vmm_spin_lock_irq_save(&p->hcr_lock, flags);
    p->hcr &= ~(HCR_VA_MASK | HCR_VI_MASK | HCR_VF_MASK);
    vmm_spin_unlock_irq_restore(&p->hcr_lock, flags);

    /* Reset banked registers which are required
     * to have known values upon VCPU reset.
     */
    for (ite = 0; ite < CPU_FIQ_GPR_COUNT; ite++) {
        p->bnk.gpr_fiq[ite] = 0x0;
    }

    p->bnk.sp_usr   = 0x0;
    p->bnk.sp_svc   = 0x0;
    p->bnk.lr_svc   = 0x0;
    p->bnk.spsr_svc = 0x0;
    p->bnk.sp_abt   = 0x0;
    p->bnk.lr_abt   = 0x0;
    p->bnk.spsr_abt = 0x0;
    p->bnk.sp_und   = 0x0;
    p->bnk.lr_und   = 0x0;
    p->bnk.spsr_und = 0x0;
    p->bnk.sp_irq   = 0x0;
    p->bnk.lr_irq   = 0x0;
    p->bnk.spsr_irq = 0x0;
    p->bnk.sp_fiq   = 0x0;
    p->bnk.lr_fiq   = 0x0;
    p->bnk.spsr_fiq = 0x0;

    /* Set last host CPU to invalid value */
    p->last_hcpu    = 0xFFFFFFFF;

    /* Initialize VCPU VFP context */
    rc              = cpu_vcpu_vfp_init(vcpu);

    if (rc) {
        goto fail_vfp_init;
    }

    /* Initialize VCPU CP14 context */
    rc = cpu_vcpu_cp14_init(vcpu);

    if (rc) {
        goto fail_cp14_init;
    }

    /* Initialize VCPU CP15 context */
    rc = cpu_vcpu_cp15_init(vcpu, cpuid);

    if (rc) {
        goto fail_cp15_init;
    }

    /* Reset generic timer context */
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
        cpu_vcpu_cp15_deinit(vcpu);
    }

fail_cp15_init:

    if (!vcpu->reset_count) {
        cpu_vcpu_cp14_deinit(vcpu);
    }

fail_cp14_init:

    if (!vcpu->reset_count) {
        cpu_vcpu_vfp_deinit(vcpu);
    }

fail_vfp_init:

    if (!vcpu->reset_count) {
        vmm_free(vcpu->arch_private);
        vcpu->arch_private = NULL;
    }

done:
    write_hcptr(saved_hcptr);
    write_hstr(saved_hstr);
    return rc;
}

/**
 * @brief 销毁 VCPU 的 ARM 架构上下文
 *
 * @param vcpu 待销毁的 VCPU（Orphan 与 Normal 均会调用）
 * @return 成功返回 VMM_OK；通用定时器、CP15、CP14 或 VFP 上下文清理
 *         失败时返回相应错误码
 *
 * @details 先清零寄存器组；Orphan VCPU 到此为止。Normal VCPU 在临时
 *          关闭 HCPTR/HSTR 陷入后依次清理通用定时器、CP15、CP14、VFP
 *          上下文并释放 arm_private，最后恢复 HCPTR/HSTR。
 */
int arch_vcpu_deinit(vmm_vcpu_t *vcpu)
{
    int      rc = VMM_OK;
    uint32_t saved_hcptr, saved_hstr;

    /* For both Orphan & Normal VCPUs */
    memset(arm_regs(vcpu), 0, sizeof(arch_regs_t));

    /* For Orphan VCPUs do nothing else */
    if (!vcpu->is_normal) {
        return VMM_OK;
    }

    /* Save HCPTR and HSTR */
    saved_hcptr = read_hcptr();
    saved_hstr  = read_hstr();

    /* We force disable coprocessor and system traps to be
     * consistent with arch_vcpu_init() function.
     */
    write_hcptr(0x0);
    write_hstr(0x0);

    /* Cleanup Generic Timer Context */
    if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
        if ((rc = generic_timer_vcpu_context_deinit(vcpu, &arm_gentimer_context(vcpu)))) {
            goto done;
        }
    }

    /* Cleanup CP15 */
    if ((rc = cpu_vcpu_cp15_deinit(vcpu))) {
        goto done;
    }

    /* Cleanup CP14 */
    if ((rc = cpu_vcpu_cp14_deinit(vcpu))) {
        goto done;
    }

    /* Cleanup VFP */
    if ((rc = cpu_vcpu_vfp_deinit(vcpu))) {
        goto done;
    }

    /* Free super regs */
    vmm_free(vcpu->arch_private);

    rc = VMM_OK;

done:
    write_hcptr(saved_hcptr);
    write_hstr(saved_hstr);
    return rc;
}

/**
 * @brief 在硬件上下文与目标 VCPU 之间切换体系结构状态
 *
 * @param vcpu_on_thread 被换出的 VCPU（本线程上一个运行的 VCPU），为空时跳过保存
 * @param vcpu 要切换到的目标 VCPU
 * @param regs 宿主栈上的寄存器帧，用于保存旧 VCPU 并装载新 VCPU 的
 *             PC/LR/SP/CPSR 与 R0-R14
 *
 * @details 先将 HCR/HCPTR/HSTR 清为默认值；若 vcpu_on_thread 非空则把
 *          regs 中的通用寄存器写回其上下文，Normal VCPU 还保存 VGIC、
 *          banked 寄存器、VFP、CP14、CP15 与通用定时器上下文并记录
 *          最后所在宿主 CPU。随后把目标 VCPU 的对应状态恢复进 regs 与
 *          硬件：Normal VCPU 依次恢复定时器、CP15、CP14、VFP、banked
 *          寄存器、VGIC，加锁写回 HCR/HCPTR/HSTR，切换 Stage2 页表；
 *          若宿主 CPU 变化则失效客户机 TLB 与指令缓存。最后用 clrex()
 *          清除独占监视器。
 */
void arch_vcpu_switch(vmm_vcpu_t *vcpu_on_thread, vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint32_t    ite;
    irq_flags_t flags;

    /* Clear hypervisor context */
    write_hcr(HCR_DEFAULT_BITS);
    write_hcptr(0x0);
    write_hstr(0x0);

    if (vcpu_on_thread) {
        /* Save general purpose registers */
        arm_regs(vcpu_on_thread)->pc = regs->pc;
        arm_regs(vcpu_on_thread)->lr = regs->lr;
        arm_regs(vcpu_on_thread)->sp = regs->sp;

        for (ite = 0; ite < CPU_GPR_COUNT; ite++) {
            arm_regs(vcpu_on_thread)->gpr[ite] = regs->gpr[ite];
        }

        arm_regs(vcpu_on_thread)->cpsr = regs->cpsr;

        if (vcpu_on_thread->is_normal) {
            /* Update last host CPU */
            arm_private(vcpu_on_thread)->last_hcpu = vmm_smp_processor_id();
            /* Save VGIC registers */
            arm_vgic_save(vcpu_on_thread);
            /* Save general purpose banked registers */
            cpu_vcpu_banked_regs_save(&arm_private(vcpu_on_thread)->bnk);
            /* Save VFP and SIMD context */
            cpu_vcpu_vfp_save(vcpu_on_thread);
            /* Save CP14 context */
            cpu_vcpu_cp14_save(vcpu_on_thread);
            /* Save CP15 context */
            cpu_vcpu_cp15_save(vcpu_on_thread);

            /* Save generic timer */
            if (arm_feature(vcpu_on_thread, ARM_FEATURE_GENERIC_TIMER)) {
                generic_timer_vcpu_context_save(vcpu_on_thread, arm_gentimer_context(vcpu_on_thread));
            }
        }
    }

    /* Restore general purpose registers */
    regs->pc = arm_regs(vcpu)->pc;
    regs->lr = arm_regs(vcpu)->lr;
    regs->sp = arm_regs(vcpu)->sp;

    for (ite = 0; ite < CPU_GPR_COUNT; ite++) {
        regs->gpr[ite] = arm_regs(vcpu)->gpr[ite];
    }

    regs->cpsr = arm_regs(vcpu)->cpsr;

    if (vcpu->is_normal) {
        /* Restore generic timer */
        if (arm_feature(vcpu, ARM_FEATURE_GENERIC_TIMER)) {
            generic_timer_vcpu_context_restore(vcpu, arm_gentimer_context(vcpu));
        }

        /* Restore CP15 context */
        cpu_vcpu_cp15_restore(vcpu);
        /* Restore CP14 context */
        cpu_vcpu_cp14_restore(vcpu);
        /* Restore VFP and SIMD context */
        cpu_vcpu_vfp_restore(vcpu);
        /* Restore general purpose banked registers */
        cpu_vcpu_banked_regs_restore(&arm_private(vcpu)->bnk);
        /* Restore VGIC registers */
        arm_vgic_restore(vcpu);
        /* Update hypervisor context */
        vmm_spin_lock_irq_save(&arm_private(vcpu)->hcr_lock, flags);
        write_hcr(arm_private(vcpu)->hcr);
        vmm_spin_unlock_irq_restore(&arm_private(vcpu)->hcr_lock, flags);
        write_hcptr(arm_private(vcpu)->hcptr);
        write_hstr(arm_private(vcpu)->hstr);
        /* Update hypervisor Stage2 MMU context */
        mmu_stage2_change_page_table(arm_guest_private(vcpu->guest)->ttbl);

        /* Flush TLB if moved to new host CPU */
        if (arm_private(vcpu)->last_hcpu != vmm_smp_processor_id()) {
            /* Invalidate all guest TLB enteries because
             * we might have stale guest TLB enteries from
             * our previous run on new_hcpu host CPU
             */
            inv_tlb_guest_allis();
            /* Invalidate i-cache due always fetch fresh
             * code after moving to new_hcpu host CPU
             */
            invalidate_icache();
            /* Ensure changes are visible */
            dsb();
            isb();
        }
    }

    /* Clear exclusive monitor */
    clrex();
}

/**
 * @brief VCPU 上下文切换完成后的架构侧善后处理
 *
 * @param vcpu 刚被切换到的 VCPU
 * @param regs 当前寄存器帧（当前未使用）
 *
 * @details Orphan VCPU 直接返回；具备通用定时器特性的 Normal VCPU
 *          执行通用定时器上下文的 post-restore。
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
 * @brief 向字符设备转储 VCPU 核心与通用寄存器
 *
 * @param cdev 输出用的字符设备，NULL 表示输出到默认控制台
 * @param regs 待转储的寄存器上下文（SP/LR/PC/CPSR 与 R0-R14）
 */
static void __cpu_vcpu_dump_user_reg(vmm_char_device_t *cdev, arch_regs_t *regs)
{
    uint32_t i;

    vmm_cdev_printf(cdev, "Core Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SP", regs->sp, "LR", regs->lr, "PC", regs->pc);
    vmm_cdev_printf(cdev, " %7s=0x%08x\n", "CPSR", regs->cpsr);
    vmm_cdev_printf(cdev, "General Purpose Registers");

    for (i = 0; i < CPU_GPR_COUNT; i++) {
        if (i % 3 == 0) {
            vmm_cdev_printf(cdev, "\n");
        }

        vmm_cdev_printf(cdev, " %5s%02d=0x%08x", "R", i, regs->gpr[i]);
    }

    vmm_cdev_printf(cdev, "\n");
}

/**
 * @brief 转储 VCPU 核心与通用寄存器到默认控制台
 *
 * @param regs 待转储的寄存器上下文
 *
 * @details 以 cdev 为 NULL 调用 __cpu_vcpu_dump_user_reg()。
 */
void cpu_vcpu_dump_user_reg(arch_regs_t *regs)
{
    __cpu_vcpu_dump_user_reg(NULL, regs);
}

/**
 * @brief 转储 VCPU 的完整 ARM 体系结构寄存器状态
 *
 * @param cdev 输出用的字符设备，NULL 表示输出到默认控制台
 * @param vcpu 待转储的 VCPU
 *
 * @details 先转储核心与通用寄存器；Orphan VCPU 到此为止。Normal VCPU
 *          还转储 Hypervisor 寄存器（HCR/HCPTR/HSTR/VTTBR）、各异常
 *          模式的 banked 寄存器（SP/LR/SPSR 与 FIQ 的 R8-R12），以及
 *          VFP、CP14、CP15 上下文。
 */
void arch_vcpu_regs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    uint32_t            i;
    struct arm_private *p;

    /* For both Normal & Orphan VCPUs */
    __cpu_vcpu_dump_user_reg(cdev, arm_regs(vcpu));

    /* For only Normal VCPUs */
    if (!vcpu->is_normal) {
        return;
    }

    /* Get private context */
    p = arm_private(vcpu);

    /* Print hypervisor context */
    vmm_cdev_printf(cdev, "Hypervisor Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "HCR", p->hcr, "HCPTR", p->hcptr, "HSTR", p->hstr);
    vmm_cdev_printf(cdev, " %7s=0x%016llx\n", "VTTBR", arm_guest_private(vcpu->guest)->ttbl->table_pa);

    /* Print banked registers */
    vmm_cdev_printf(cdev, "User Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x\n", "SP", p->bnk.sp_usr, "LR", arm_regs(vcpu)->lr);
    vmm_cdev_printf(cdev, "Supervisor Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SP", p->bnk.sp_svc, "LR", p->bnk.lr_svc, "SPSR", p->bnk.spsr_svc);
    vmm_cdev_printf(cdev, "Abort Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SP", p->bnk.sp_abt, "LR", p->bnk.lr_abt, "SPSR", p->bnk.spsr_abt);
    vmm_cdev_printf(cdev, "Undefined Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SP", p->bnk.sp_und, "LR", p->bnk.lr_und, "SPSR", p->bnk.spsr_und);
    vmm_cdev_printf(cdev, "IRQ Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SP", p->bnk.sp_irq, "LR", p->bnk.lr_irq, "SPSR", p->bnk.spsr_irq);
    vmm_cdev_printf(cdev, "FIQ Mode Registers (Banked)\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x", "SP", p->bnk.sp_fiq, "LR", p->bnk.lr_fiq, "SPSR", p->bnk.spsr_fiq);

    for (i = 0; i < 5; i++) {
        if (i % 3 == 0) {
            vmm_cdev_printf(cdev, "\n");
        }

        vmm_cdev_printf(cdev, " %5s%02d=0x%08x", "R", (i + 8), arm_private(vcpu)->bnk.gpr_fiq[i]);
    }

    vmm_cdev_printf(cdev, "\n");

    /* Print VFP context */
    cpu_vcpu_vfp_dump(cdev, vcpu);

    /* Print CP14 context */
    cpu_vcpu_cp14_dump(cdev, vcpu);

    /* Print CP15 context */
    cpu_vcpu_cp15_dump(cdev, vcpu);
}

/**
 * @brief 转储 VCPU 的架构统计信息
 *
 * @param cdev 输出用的字符设备（当前未使用）
 * @param vcpu 待转储的 VCPU（当前未使用）
 *
 * @details ARM32VE 目前无架构特定统计信息，本函数为空实现。
 */
void arch_vcpu_stat_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    /* For now no arch specific stats */
}
