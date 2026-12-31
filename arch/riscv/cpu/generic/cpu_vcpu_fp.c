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
 * @file cpu_vcpu_fp.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 虚拟 CPU 浮点（FP）状态管理
 *
 * @details 根据虚拟 CPU 的 ISA 扩展初始化 sstatus.FS 字段，并在上下文
 *          切换时保存/恢复浮点寄存器。未开启嵌套虚拟化时采用惰性策略，
 *          仅在 FS 为 Dirty 或非 Off 时访问浮点寄存器；开启嵌套虚拟化时
 *          总是强制保存和恢复。
 */

#include <libs/stringlib.h>
#include <vmm_stdio.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_fp.h>
#include <cpu_vcpu_switch.h>

/**
 * @brief 复位虚拟 CPU 的浮点状态
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 清除 sstatus.FS 后，若支持 F 或 D 扩展则将 FS 置为 Initial，
 *          否则置为 Off；最后清零虚拟 CPU 私有区中保存的浮点寄存器。
 */
void cpu_vcpu_fp_reset(vmm_vcpu_t *vcpu)
{
    riscv_regs(vcpu)->sstatus &= ~SSTATUS_FS;

    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, f) || riscv_isa_extension_available(riscv_private(vcpu)->isa, d)) {
        riscv_regs(vcpu)->sstatus |= SSTATUS_FS_INITIAL;
    } else {
        riscv_regs(vcpu)->sstatus |= SSTATUS_FS_OFF;
    }

    memset(&riscv_private(vcpu)->fp, 0, sizeof(riscv_private(vcpu)->fp));
}

/**
 * @brief 将 sstatus.FS 标记为 Clean
 *
 * @param regs 虚拟 CPU 的架构寄存器
 */
static inline void cpu_vcpu_fp_clean(arch_regs_t *regs)
{
    regs->sstatus &= ~SSTATUS_FS;
    regs->sstatus |= SSTATUS_FS_CLEAN;
}

/**
 * @brief 强制保存浮点寄存器到虚拟 CPU 私有区
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 优先按 D 扩展保存 64 位浮点寄存器，否则按 F 扩展保存
 *          32 位浮点寄存器。
 */
static inline void cpu_vcpu_fp_force_save(vmm_vcpu_t *vcpu)
{
    uint64_t *isa = riscv_private(vcpu)->isa;

    if (riscv_isa_extension_available(isa, d)) {
        __cpu_vcpu_fp_d_save(&riscv_private(vcpu)->fp.d);
    } else if (riscv_isa_extension_available(isa, f)) {
        __cpu_vcpu_fp_f_save(&riscv_private(vcpu)->fp.f);
    } else {
        /* 未启用 F/D 扩展，无需保存浮点寄存器。 */
    }
}

/**
 * @brief 从虚拟 CPU 私有区强制恢复浮点寄存器
 *
 * @param vcpu 虚拟 CPU
 *
 * @details 优先按 D 扩展恢复 64 位浮点寄存器，否则按 F 扩展恢复
 *          32 位浮点寄存器。
 */
static inline void cpu_vcpu_fp_force_restore(vmm_vcpu_t *vcpu)
{
    uint64_t *isa = riscv_private(vcpu)->isa;

    if (riscv_isa_extension_available(isa, d)) {
        __cpu_vcpu_fp_d_restore(&riscv_private(vcpu)->fp.d);
    } else if (riscv_isa_extension_available(isa, f)) {
        __cpu_vcpu_fp_f_restore(&riscv_private(vcpu)->fp.f);
    } else {
        /* 未启用 F/D 扩展，无需恢复浮点寄存器。 */
    }
}

/**
 * @brief 保存虚拟 CPU 的浮点状态
 *
 * @param vcpu 虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器
 *
 * @details 开启嵌套虚拟化时总是强制保存；否则仅在 FS 为 Dirty
 *          时保存，并把 FS 标记为 Clean。
 */
void cpu_vcpu_fp_save(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (riscv_nested_virt(vcpu)) {
        /* 开启嵌套虚拟化时总是保存浮点状态 */
        cpu_vcpu_fp_force_save(vcpu);
    } else {
        /* 未开启嵌套虚拟化时惰性保存浮点状态 */
        if ((regs->sstatus & SSTATUS_FS) == SSTATUS_FS_DIRTY) {
            cpu_vcpu_fp_force_save(vcpu);
            cpu_vcpu_fp_clean(regs);
        }
    }
}

/**
 * @brief 恢复虚拟 CPU 的浮点状态
 *
 * @param vcpu 虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器
 *
 * @details 开启嵌套虚拟化时总是强制恢复；否则仅在 FS 非 Off
 *          时恢复，并把 FS 标记为 Clean。
 */
void cpu_vcpu_fp_restore(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (riscv_nested_virt(vcpu)) {
        /* 开启嵌套虚拟化时总是恢复浮点状态 */
        cpu_vcpu_fp_force_restore(vcpu);
    } else {
        /* 未开启嵌套虚拟化时惰性恢复浮点状态 */
        if ((regs->sstatus & SSTATUS_FS) != SSTATUS_FS_OFF) {
            cpu_vcpu_fp_force_restore(vcpu);
            cpu_vcpu_fp_clean(regs);
        }
    }
}

/**
 * @brief 打印虚拟 CPU 的浮点寄存器和 fcsr
 *
 * @param cdev 用于输出的字符设备
 * @param vcpu 虚拟 CPU
 *
 * @details 仅在支持 F 或 D 扩展时输出；每行打印两个 64 位浮点寄存器，
 *          寄存器内容按 D 扩展的 64 位视图读取。
 */
void cpu_vcpu_fp_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    int i;
    struct riscv_priv *private = riscv_private(vcpu);

    if (!riscv_isa_extension_available(private->isa, f) && !riscv_isa_extension_available(private->isa, d)) {
        return;
    }

    vmm_cdev_printf(cdev, "\n");
    vmm_cdev_printf(cdev, "           fcsr=0x%08x\n", private->fp.d.fcsr);

    for (i = 0; i < array_size(private->fp.d.f) / 2; i++) {
        vmm_cdev_printf(
            cdev, "            f%02d=0x%016" PRIx64 "         f%02d=0x%016" PRIx64 "\n", (2 * i), private->fp.d.f[2 * i], ((2 * i) + 1),
            private->fp.d.f[(2 * i) + 1]);
    }
}
