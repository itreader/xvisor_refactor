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
 * @file cpu_vcpu_sysregs.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 客户机系统寄存器与 CP15/CP14 模拟的实现
 *
 * @details 为每个 VCPU 维护 arm_priv_sysregs 私有上下文，实现 Aarch32
 *          客户机的 CP15、CP14 协处理器读写，Aarch64 客户机的 MSR/MRS
 *          系统寄存器读写，以及系统寄存器上下文的保存、恢复、转储与初始化。
 */

#include <arch_gicv3.h>
#include <cpu_inline_asm.h>
#include <cpu_vcpu_switch.h>
#include <cpu_vcpu_sysregs.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_error.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#include <arm_features.h>

/**
 * @brief 读取客户机 CP15 协处理器寄存器（Aarch32 MRC 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MRC 指令编码中的 opc1 字段
 * @param opc2 MRC 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 输出参数，写入读到的寄存器值；进入函数时先清零
 * @return 寄存器已建模并成功读取返回 TRUE，未实现返回 FALSE
 *
 * @details 目前仅建模两类寄存器：c1/opc2=1 的辅助控制寄存器 ACTLR，
 *          按 VCPU 的 CPUID 返回固定值，并对支持多核处理的核置 bit6；
 *          c15/opc1=4 的配置基地址寄存器 CBAR，按 CPUID 返回固定的
 *          外设基地址。其余组合打印未实现指令后返回 FALSE。
 */
bool cpu_vcpu_cp15_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data)
{
    *data = 0x0;

    switch (CRn) {
        case 1:         /* System configuration.  */
            switch (opc2) {
                case 1: /* Auxiliary control register.  */
                    if (!arm_feature(vcpu, ARM_FEATURE_AUXCR)) {
                        goto bad_reg;
                    }

                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_CORTEXA8:
                            *data = 2;
                            break;

                        case ARM_CPUID_CORTEXA9:
                            *data = 0;

                            if (arm_feature(vcpu, ARM_FEATURE_V7MP)) {
                                *data |= (1 << 6);
                            } else {
                                *data &= ~(1 << 6);
                            }

                            break;

                        case ARM_CPUID_CORTEXA7:
                        case ARM_CPUID_CORTEXA15:
                        case ARM_CPUID_ARMV7:
                            *data = 0;

                            if (arm_feature(vcpu, ARM_FEATURE_V7MP)) {
                                *data |= (1 << 6);
                            } else {
                                *data &= ~(1 << 6);
                            }

                            break;

                        default:
                            goto bad_reg;
                    }

                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 15:
            switch (opc1) {
                case 4: /* CBAR: Configuration Base Address Register */
                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_CORTEXA9:
                            *data = 0x1e000000;
                            break;

                        case ARM_CPUID_CORTEXA7:
                        case ARM_CPUID_CORTEXA15:
                            *data = 0x2c000000;
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                default:
                    goto bad_reg;
            };

            break;

        default:
            goto bad_reg;
    };

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [mrc p15, %d, <Rt>, c%d, c%d, %d]\n", opc1, CRn, CRm, opc2);

    return FALSE;
}

/**
 * @brief 写入客户机 CP15 协处理器寄存器（Aarch32 MCR 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MCR 指令编码中的 opc1 字段
 * @param opc2 MCR 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 客户机要写入的寄存器值
 * @return 写操作已被处理返回 TRUE，未实现返回 FALSE
 *
 * @details c1/opc2=1 的辅助控制寄存器 ACTLR 接受写入但不做任何处理；
 *          c7 的 cache 控制寄存器中，按 HCR.SWIO 的语义把 DCISW 升级为
 *          DCCISW（CRm=6 与 CRm=14、opc2=2）执行 dc cisw，CRm=10、opc2=2
 *          的 DCCSW 执行 dc csw。set/way 方式的 cache 操作只作用于当前
 *          host CPU，因此先将 dflush_needed 掩码整体置位再清除当前 CPU，
 *          使该 VCPU 迁移到其他 host CPU 恢复时补做整缓存刷新。
 */
bool cpu_vcpu_cp15_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data)
{
    switch (CRn) {
        case 1:         /* System configuration.  */
            switch (opc2) {
                case 1: /* Auxiliary control register.  */
                    /* Not implemented.  */
                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 7:          /* Cache control. */
            switch (CRm) {
                case 6:  /* Upgrade DCISW to DCCISW, as per HCR.SWIO */
                case 14: /* DCCISW */
                    switch (opc2) {
                        case 2:
                            vmm_cpumask_setall(&arm_private(vcpu)->dflush_needed);
                            vmm_cpumask_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed);
                            asm volatile("dc cisw, %0" : : "r"(data));
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                case 10: /* DCCSW */
                    switch (opc2) {
                        case 2:
                            vmm_cpumask_setall(&arm_private(vcpu)->dflush_needed);
                            vmm_cpumask_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed);
                            asm volatile("dc csw, %0" : : "r"(data));
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                default:
                    goto bad_reg;
            };

            break;

        default:
            goto bad_reg;
    };

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [mcr p15, %d, <Rt>, c%d, c%d, %d]\n", opc1, CRn, CRm, opc2);

    return FALSE;
}

/**
 * @brief 读取客户机 CP14 协处理器寄存器（Aarch32 MRC p14 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MRC 指令编码中的 opc1 字段，用于区分寄存器组
 * @param opc2 MRC 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 输出参数，写入读到的寄存器值；进入函数时先清零
 * @return 寄存器已建模并成功读取返回 TRUE，未实现返回 FALSE
 *
 * @details 仅建模 ThumbEE 寄存器（opc1=6）：CRn=0 读 TEECR、CRn=1 读
 *          TEEHBR，读取时同步刷新 VCPU 私有上下文中的缓存值；该组寄存器
 *          要求 VCPU 具备 THUMB2EE 特性。调试（opc1=0）、跟踪（opc1=1）
 *          与 Jazelle（opc1=7）寄存器均未实现。
 */
bool cpu_vcpu_cp14_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    *data                      = 0x0;

    switch (opc1) {
        case 6: /* ThumbEE registers */
            if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
                goto bad_reg;
            }

            switch (CRn) {
                case 0: /* TEECR */
                    s->teecr32_el1 = mrs(teecr32_el1);
                    *data          = s->teecr32_el1;
                    break;

                case 1: /* TEEHBR */
                    s->teehbr32_el1 = mrs(teehbr32_el1);
                    *data           = s->teehbr32_el1;
                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 0: /* Debug registers */
        case 1: /* Trace registers */
        case 7: /* Jazelle registers */
        default:
            goto bad_reg;
    };

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [mrc p14, %d, <Rt>, c%d, c%d, %d]\n", opc1, CRn, CRm, opc2);

    return FALSE;
}

/**
 * @brief 写入客户机 CP14 协处理器寄存器（Aarch32 MCR p14 指令）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合（本函数未使用）
 * @param opc1 MCR 指令编码中的 opc1 字段，用于区分寄存器组
 * @param opc2 MCR 指令编码中的 opc2 字段
 * @param CRn 主寄存器编号（c0 ~ c15）
 * @param CRm 次寄存器编号（c0 ~ c15）
 * @param data 客户机要写入的寄存器值
 * @return 写操作已被处理返回 TRUE，未实现返回 FALSE
 *
 * @details 仅建模 ThumbEE 寄存器（opc1=6）：CRn=0 写 TEECR、CRn=1 写
 *          TEEHBR，同时把值记入 VCPU 私有上下文；该组寄存器要求 VCPU
 *          具备 THUMB2EE 特性。调试（opc1=0）、跟踪（opc1=1）与
 *          Jazelle（opc1=7）寄存器均未实现。
 */
bool cpu_vcpu_cp14_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    switch (opc1) {
        case 6: /* ThumbEE registers */
            if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
                goto bad_reg;
            }

            switch (CRn) {
                case 0: /* TEECR */
                    msr(teecr32_el1, data);
                    s->teecr32_el1 = data;
                    break;

                case 1: /* TEEHBR */
                    msr(teehbr32_el1, data);
                    s->teehbr32_el1 = data;
                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 0: /* Debug registers */
        case 1: /* Trace registers */
        case 7: /* Jazelle registers */
        default:
            goto bad_reg;
    };

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [mcr p14, %d, <Rt>, c%d, c%d, %d]\n", opc1, CRn, CRm, opc2);

    return FALSE;
}

/**
 * @brief 读取客户机 Aarch64 系统寄存器（MRS 指令陷入）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合，用于打印陷入位置
 * @param iss_sysreg ISS 中的系统寄存器编码（op0/op1/CRn/CRm/opc2）
 * @param data 输出参数，写入读到的寄存器值；进入函数时先清零
 * @return 寄存器已建模并成功读取返回 TRUE，未实现返回 FALSE
 *
 * @details ACTLR_EL1 返回 VCPU 私有上下文中缓存的值；ICC_SRE_EL1 按
 *          RAZ 处理（GICv3 系统寄存器本不应被模拟，此处兜住强行启用
 *          系统寄存器接口的客户机）；其余编码打印客户机 PC 后按未实现
 *          处理。
 */
bool cpu_vcpu_sysregs_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t iss_sysreg, uint64_t *data)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    *data                      = 0;

    switch (iss_sysreg) {
        case ISS_ACTLR_EL1:
            *data = s->actlr_el1;
            break;

        case ISS_SRE_EL1:
            /*
             * GICv3 sysregs are not supposed to be emulated.
             *
             * Despite this, some Guest OSes (such as Linux) may
             * try to force enable GICv3 sysregs via ICC_SRE_EL1.SRE
             * bit whenever they see GICv3 capability in processor
             * feature registers. This can be problematic for Guest
             * with GICv2 running on host with GICv3.
             *
             * To handle such Guest OSes, we emulate ICC_SRE_EL1
             * as RAZ/WI.
             */
            *data = 0x0;
            break;

        default:
            vmm_printf("Guest MSR/MRS Emulation @ PC:0x%" PRIx64 "\n", regs->pc);
            goto bad_reg;
    }

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [mrs <Xt>, %d]\n", iss_sysreg);
    return FALSE;
}

/**
 * @brief 写入客户机 Aarch64 系统寄存器（MSR 指令陷入）
 *
 * @param vcpu 触发陷入的目标虚拟 CPU
 * @param regs 陷入时的架构寄存器集合，用于打印陷入位置
 * @param iss_sysreg ISS 中的系统寄存器编码（op0/op1/CRn/CRm/opc2）
 * @param data 客户机要写入的寄存器值
 * @return 写操作已被处理返回 TRUE，未实现返回 FALSE
 *
 * @details ACTLR_EL1 仅记入 VCPU 私有上下文；按 HCR.SWIO 的语义把
 *          DCISW_EL1 升级为 DCCISW_EL1 执行 dc cisw，DCCSW_EL1 执行
 *          dc csw，并在 set/way 操作后把 dflush_needed 掩码整体置位再
 *          清除当前 host CPU，以便 VCPU 迁移后补做整缓存刷新；
 *          ICC_SRE_EL1 按 WI 处理，忽略写入值。
 */
bool cpu_vcpu_sysregs_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t iss_sysreg, uint64_t data)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    switch (iss_sysreg) {
        case ISS_ACTLR_EL1:
            s->actlr_el1 = data;
            break;

        case ISS_DCISW_EL1:  /* Upgrade DCISW to DCCISW, as per HCR.SWIO */
        case ISS_DCCISW_EL1: /* DCCISW */
            vmm_cpumask_setall(&arm_private(vcpu)->dflush_needed);
            vmm_cpumask_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed);
            asm volatile("dc cisw, %0" : : "r"(data));
            break;

        case ISS_DCCSW_EL1: /* DCCSW */
            vmm_cpumask_setall(&arm_private(vcpu)->dflush_needed);
            vmm_cpumask_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed);
            asm volatile("dc csw, %0" : : "r"(data));
            break;

        case ISS_SRE_EL1:
            /*
             * GICv3 sysregs are not supposed to be emulated.
             *
             * Despite this, some Guest OSes (such as Linux) may
             * try to force enable GICv3 sysregs via ICC_SRE_EL1.SRE
             * bit whenever they see GICv3 capability in processor
             * feature registers. This can be problematic for Guest
             * with GICv2 running on host with GICv3.
             *
             * To handle such Guest OSes, we emulate ICC_SRE_EL1
             * as RAZ/WI.
             */
            break;

        default:
            vmm_printf("Guest MSR/MRS Emulation @ PC:0x%" PRIx64 "\n", regs->pc);
            goto bad_reg;
    }

    return TRUE;

bad_reg:
    vmm_printf("Unimplemented [msr %d, <Xt>]\n", iss_sysreg);
    return FALSE;
}

/**
 * @brief 保存 VCPU 的系统寄存器上下文
 *
 * @param vcpu 需要保存上下文的虚拟 CPU
 *
 * @details 由 cpu_vcpu_sysregs_regs_save()（汇编实现）把当前 host CPU 上的
 *          EL1/EL0 及 Aarch32 专用系统寄存器读回 arm_priv_sysregs 上下文。
 */
void cpu_vcpu_sysregs_save(vmm_vcpu_t *vcpu)
{
    cpu_vcpu_sysregs_regs_save(&arm_private(vcpu)->sysregs);
}

/**
 * @brief 恢复 VCPU 的系统寄存器上下文
 *
 * @param vcpu 需要恢复上下文的虚拟 CPU
 *
 * @details 先由 cpu_vcpu_sysregs_regs_restore()（汇编实现）把
 *          arm_priv_sysregs 上下文写回当前 host CPU 的系统寄存器；随后
 *          检查 dflush_needed 掩码中是否仍有本 host CPU 的标记，若有说明
 *          客户机曾用 set/way 方式操作数据缓存，此处补做一次整缓存刷新。
 */
void cpu_vcpu_sysregs_restore(vmm_vcpu_t *vcpu)
{
    cpu_vcpu_sysregs_regs_restore(&arm_private(vcpu)->sysregs);

    /* Check whether vcpu requires dcache to be flushed on
     * this host CPU. This is a consequence of doing dcache
     * operations by set/way.
     */
    if (vmm_cpumask_test_and_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed)) {
        vmm_flush_cache_all();
    }
}

/**
 * @brief 转储 VCPU 的系统寄存器上下文
 *
 * @param cdev 输出使用的字符设备（控制台等）
 * @param vcpu 需要转储上下文的虚拟 CPU
 *
 * @details 依次打印 64 位 EL1/EL0 寄存器、仅 Aarch32 使用的寄存器；
 *          当 VCPU 具备 THUMB2EE 特性时追加打印 TEECR32_EL1 与
 *          TEEHBR32_EL1，否则在此提前返回。
 */
void cpu_vcpu_sysregs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    vmm_cdev_printf(cdev, "System 64bit EL1/EL0 Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "SP_EL0", s->sp_el0, "SP_EL1", s->sp_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "ELR_EL1", s->elr_el1, "SPSR_EL1", s->spsr_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "MIDR_EL1", s->midr_el1, "MPIDR_EL1", s->mpidr_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "SCTLR_EL1", s->sctlr_el1, "CPACR_EL1", s->cpacr_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "TTBR0_EL1", s->ttbr0_el1, "TTBR1_EL1", s->ttbr1_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "TCR_EL1", s->tcr_el1, "ESR_EL1", s->esr_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "FAR_EL1", s->far_el1, "PAR_EL1", s->par_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "MAIR_EL1", s->mair_el1, "VBAR_EL1", s->vbar_el1);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "CONTXID_EL1", s->contextidr_el1, "TPIDR_EL0", s->tpidr_el0);
    vmm_cdev_printf(cdev, " %11s=0x%016" PRIx64 " %11s=0x%016" PRIx64 "\n", "TPIDRRO_EL0", s->tpidrro_el0, "TPIDR_EL1", s->tpidr_el1);
    vmm_cdev_printf(cdev, "System 32bit Only Registers\n");
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "SPSR_ABT", s->spsr_abt, "SPSR_UND", s->spsr_und);
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "SPSR_IRQ", s->spsr_irq, "SPSR_FIQ", s->spsr_fiq);
    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "DACR32_EL2", s->dacr32_el2, "IFSR32_EL2", s->ifsr32_el2);

    if (!arm_feature(vcpu, ARM_FEATURE_THUMB2EE)) {
        return;
    }

    vmm_cdev_printf(cdev, " %11s=0x%08" PRIx32 "         %11s=0x%08" PRIx32 "\n", "TEECR32_EL1", s->teecr32_el1, "TEEHBR32_EL1", s->teehbr32_el1);
}

/**
 * @brief 初始化 VCPU 的系统寄存器上下文
 *
 * @param vcpu 需要初始化上下文的虚拟 CPU
 * @param cpuid 客户机可见的 CPU 实现标识（ARM_CPUID_*）
 * @return 恒返回 VMM_OK
 *
 * @details 先把上下文整体清零，再按 cpuid 设置 MIDR_EL1 与 MPIDR_EL1：
 *          Cortex-A9 会抹掉 MIDR 的 PartNum 与 Revision 字段，避免客户机
 *          Linux 使用 AArch32 已移除的 ARMv7 指令；Cortex-A7/A15 直接
 *          使用 cpuid；ARMv7/ARMv8 继承 host 的 MIDR_EL1；其余情况使用
 *          cpuid。MPIDR 一般为 U bit（bit31）加上 VCPU 的 subid，只有
 *          未知 cpuid 时不置 U bit。最后若 host 硬件不支持 ThumbEE，则
 *          清除该 VCPU 的 THUMB2EE 特性，使其访问相关寄存器时产生未定义
 *          异常。
 */
int cpu_vcpu_sysregs_init(vmm_vcpu_t *vcpu, uint32_t cpuid)
{
    struct arm_priv_sysregs *s = &arm_private(vcpu)->sysregs;

    /* Clear all sysregs */
    memset(s, 0, sizeof(struct arm_priv_sysregs));

    /* Initialize VCPU MIDR and MPIDR registers */
    switch (cpuid) {
        case ARM_CPUID_CORTEXA9:
            /* Guest ARM32 Linux running on Cortex-A9
             * tries to use few ARMv7 instructions which
             * are removed in AArch32 instruction set.
             *
             * To take care of this situation, we fake
             * PartNum and Revison visible to Cortex-A9
             * Guest VCPUs.
             */
            s->midr_el1 = cpuid;
            s->midr_el1 &= ~(MIDR_PARTNUM_MASK | MIDR_REVISON_MASK);
            s->mpidr_el1 = (1 << 31) | vcpu->subid;
            break;

        case ARM_CPUID_CORTEXA7:
        case ARM_CPUID_CORTEXA15:
            s->midr_el1  = cpuid;
            s->mpidr_el1 = (1 << 31) | vcpu->subid;
            break;

        case ARM_CPUID_ARMV7:
        case ARM_CPUID_ARMV8:
            s->midr_el1  = mrs(midr_el1);
            s->mpidr_el1 = (1 << 31) | vcpu->subid;
            break;

        default:
            s->midr_el1  = cpuid;
            s->mpidr_el1 = vcpu->subid;
            break;
    };

    /* If host HW does not have ThumbEE then clear ThumbEE feature
     * flag so that VCPU undefined exception when accessing these
     * registers.
     */
    if (!cpu_supports_thumbee()) {
        arm_clear_feature(vcpu, ARM_FEATURE_THUMB2EE);
    }

    return VMM_OK;
}

/**
 * @brief 反初始化 VCPU 的系统寄存器上下文
 *
 * @param vcpu 需要释放上下文的虚拟 CPU（当前未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 上下文位于 VCPU 私有数据中，随 VCPU 一同释放，此处暂无额外工作。
 */
int cpu_vcpu_sysregs_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
