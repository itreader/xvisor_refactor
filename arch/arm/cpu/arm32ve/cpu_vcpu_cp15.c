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
 * @file cpu_vcpu_cp15.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU CP15 Emulation
 * @details This source file implements CP15 coprocessor for each VCPU.
 */

#include <cpu_inline_asm.h>
#include <cpu_vcpu_cp15.h>
#include <cpu_vcpu_switch.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_error.h>
#include <vmm_heap.h>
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
 * @return 寄存器已建模并成功读取返回 TRUE，未实现或组合非法返回 FALSE
 *
 * @details 建模的寄存器组合：c1/opc2=1 的辅助控制寄存器 ACTLR（要求
 *          ARM_FEATURE_AUXCR 特性，按 CPUID 返回固定值，支持多核处理的
 *          核置 bit6）；c9/opc1=0 的 L1 缓存锁定寄存器（opc2=0 数据缓存、
 *          opc2=1 指令缓存，取自私有上下文）；c9/opc1=1 的 L2 锁定/辅助
 *          寄存器恒读 0（要求 CRm=0）；c15/opc1=0 的 PCR 电源控制寄存器
 *          恒读 0（Cortex-A9/A7/A15）；c15/opc1=4 的 CBAR 按 CPUID 返回
 *          固定外设基地址。其余组合打印无效提示后返回 FALSE。
 */
bool cpu_vcpu_cp15_read(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t *data)
{
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    *data                      = 0x0;

    switch (CRn) {
        case 1:         /* System configuration. */
            switch (opc2) {
                case 1: /* Auxiliary control register. */
                    if (!arm_feature(vcpu, ARM_FEATURE_AUXCR)) {
                        goto bad_reg;
                    }

                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_ARM1026:
                            *data = 1;
                            break;

                        case ARM_CPUID_ARM1136:
                        case ARM_CPUID_ARM1136_R2:
                            *data = 7;
                            break;

                        case ARM_CPUID_ARM11MPCORE:
                            *data = 1;
                            break;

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

        case 9:
            switch (opc1) {
                case 0: /* L1 cache. */
                    switch (opc2) {
                        case 0:
                            *data = cp15->c9_data;
                            break;

                        case 1:
                            *data = cp15->c9_insn;
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                case 1: /* L2 cache */
                    if (CRm != 0) {
                        goto bad_reg;
                    }

                    /* L2 Lockdown and Auxiliary control. */
                    *data = 0;
                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 15: /* Implementation specific. */
            switch (opc1) {
                case 0:
                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_CORTEXA9:
                        case ARM_CPUID_CORTEXA7:
                        case ARM_CPUID_CORTEXA15:
                            /* PCR: Power control register */
                            /* Read always zero. */
                            *data = 0x0;
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                case 4:
                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_CORTEXA9:
                            /* CBAR: Configuration Base Address Register */
                            *data = 0x1e000000;
                            break;

                        case ARM_CPUID_CORTEXA7:
                        case ARM_CPUID_CORTEXA15:
                            /* CBAR: Configuration Base Address Register */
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
    }

    return TRUE;
bad_reg:
    vmm_printf("%s: vcpu=%d opc1=%x opc2=%x CRn=%x CRm=%x (invalid)\n", __func__, vcpu->id, opc1, opc2, CRn, CRm);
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
 * @param data 要写入寄存器的值，set/way 缓存操作时作为操作数
 * @return 寄存器已建模并成功写入返回 TRUE，未实现或组合非法返回 FALSE
 *
 * @details 建模的寄存器组合：c1/opc2=1 的 ACTLR 接受写入但不生效；
 *          c7/CRm=6 或 14（DCISW 按 HCR.SWIO 升级为 DCCISW）与 CRm=10
 *          （DCCSW）在 opc2=2 时标记其它宿主 CPU 需要刷新数据缓存并将
 *          MCR 指令直接转发到宿主硬件；c9/CRm=0 的 L1 缓存锁定寄存器
 *          写入私有上下文，L2 锁定/辅助写入被忽略，TCM 区域寄存器未实现；
 *          c9/CRm=12、13、14 的性能监控寄存器按 RAZ/WI 或位掩码方式模拟
 *          （要求 ARM_FEATURE_V7 特性）；c15/opc1=0 的 PCR 忽略写入。
 */
bool cpu_vcpu_cp15_write(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t opc1, uint32_t opc2, uint32_t CRn, uint32_t CRm, uint32_t data)
{
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    switch (CRn) {
        case 1:         /* System configuration. */
            switch (opc2) {
                case 1: /* Auxiliary control register. */
                    if (!arm_feature(vcpu, ARM_FEATURE_AUXCR)) {
                        goto bad_reg;
                    }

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
                            asm volatile("mcr p15, 0, %0, c7, c14, 2" : : "r"(data));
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
                            asm volatile("mcr p15, 0, %0, c7, c10, 2" : : "r"(data));
                            break;

                        default:
                            goto bad_reg;
                    };

                    break;

                default:
                    goto bad_reg;
            };

            break;

        case 9:
            switch (CRm) {
                case 0:         /* Cache lockdown. */
                    switch (opc1) {
                        case 0: /* L1 cache.  */
                            switch (opc2) {
                                case 0:
                                    cp15->c9_data = data;
                                    break;

                                case 1:
                                    cp15->c9_insn = data;
                                    break;

                                default:
                                    goto bad_reg;
                            }

                            break;

                        case 1: /* L2 cache. */
                            /* Ignore writes to
                             * L2 lockdown/auxiliary registers.
                             */
                            break;

                        default:
                            goto bad_reg;
                    }

                    break;

                case 1: /* TCM memory region registers. */
                    /* Not implemented.  */
                    goto bad_reg;

                case 12: /* Performance monitor control */

                    /* Performance monitors are implementation
                     * defined in v7, but with an ARM recommended
                     * set of registers, which we follow (although
                     * we don't actually implement any counters)
                     */
                    if (!arm_feature(vcpu, ARM_FEATURE_V7)) {
                        goto bad_reg;
                    }

                    switch (opc2) {
                        case 0: /* performance monitor control register */
                            /* only the DP, X, D and E bits are writable */
                            cp15->c9_pmcr &= ~0x39;
                            cp15->c9_pmcr |= (data & 0x39);
                            break;

                        case 1: /* Count enable set register */
                            data &= (1 << 31);
                            cp15->c9_pmcnten |= data;
                            break;

                        case 2: /* Count enable clear */
                            data &= (1 << 31);
                            cp15->c9_pmcnten &= ~data;
                            break;

                        case 3: /* Overflow flag status */
                            cp15->c9_pmovsr &= ~data;
                            break;

                        case 4: /* Software increment */
                            /* RAZ/WI since we don't implement the
                             * software-count event
                             */
                            break;

                        case 5: /* Event counter selection register */
                            /* Since we don't implement any events,
                             * writing to this register is actually
                             * UNPREDICTABLE. So we choose to RAZ/WI.
                             */
                            break;

                        default:
                            goto bad_reg;
                    }

                    break;

                case 13: /* Performance counters */
                    if (!arm_feature(vcpu, ARM_FEATURE_V7)) {
                        goto bad_reg;
                    }

                    switch (opc2) {
                        case 0: /* Cycle count register */
                            /* Not implemented, so RAZ/WI */
                            break;

                        case 1: /* Event type select */
                            cp15->c9_pmxevtyper = data & 0xff;
                            break;

                        case 2: /* Event count register */
                            /* Unimplemented (we have no events), RAZ/WI */
                            break;

                        default:
                            goto bad_reg;
                    }

                    break;

                case 14: /* Performance monitor control */
                    if (!arm_feature(vcpu, ARM_FEATURE_V7)) {
                        goto bad_reg;
                    }

                    switch (opc2) {
                        case 0: /* user enable */
                            cp15->c9_pmuserenr = data & 1;
                            break;

                        case 1: /* interrupt enable set */
                            /* We have no event counters so only
                             * the C bit can be changed
                             */
                            data &= (1 << 31);
                            cp15->c9_pminten |= data;
                            break;

                        case 2: /* interrupt enable clear */
                            data &= (1 << 31);
                            cp15->c9_pminten &= ~data;
                            break;
                        default:
                            break;
                    }

                    break;

                default:
                    goto bad_reg;
            }

            break;

        case 15: /* Implementation specific. */
            switch (opc1) {
                case 0:
                    switch (arm_cpuid(vcpu)) {
                        case ARM_CPUID_CORTEXA9:
                        case ARM_CPUID_CORTEXA7:
                        case ARM_CPUID_CORTEXA15:
                            /* Power Control Register */
                            /* Ignore writes. */
                            ;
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
    }

    return TRUE;
bad_reg:
    vmm_printf("%s: vcpu=%d opc1=%x opc2=%x CRn=%x CRm=%x (invalid)\n", __func__, vcpu->id, opc1, opc2, CRn, CRm);
    return FALSE;
}

/**
 * @brief 保存指定虚拟 CPU 的 CP15 上下文
 *
 * @param vcpu 需要保存 CP15 上下文的目标虚拟 CPU
 *
 * @details 调用汇编例程 cpu_vcpu_cp15_regs_save()，将宿主硬件中该 VCPU
 *          正在直接使用的 CP15 寄存器状态收拢到 VCPU 私有 cp15 上下文。
 */
void cpu_vcpu_cp15_save(vmm_vcpu_t *vcpu)
{
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    cpu_vcpu_cp15_regs_save(cp15);
}

/**
 * @brief 恢复指定虚拟 CPU 的 CP15 上下文
 *
 * @param vcpu 需要恢复 CP15 上下文的目标虚拟 CPU
 *
 * @details 先用私有上下文中的 MIDR、MPIDR 值写入虚拟处理器 ID 寄存器
 *          VPIDR/VMPIDR，再调用 cpu_vcpu_cp15_regs_restore() 恢复其余
 *          CP15 寄存器；最后若本宿主 CPU 在 dflush_needed 掩码中（set/way
 *          缓存操作会标记其它 CPU），则刷新整个数据缓存并清除该标记位。
 */
void cpu_vcpu_cp15_restore(vmm_vcpu_t *vcpu)
{
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    write_vpidr(cp15->c0_midr);
    write_vmpidr(cp15->c0_mpidr);

    cpu_vcpu_cp15_regs_restore(cp15);

    /* Check whether vcpu requires dcache to be flushed on
     * this host CPU. This is a consequence of doing dcache
     * operations by set/way.
     */
    if (vmm_cpumask_test_and_clear_cpu(vmm_smp_processor_id(), &arm_private(vcpu)->dflush_needed)) {
        vmm_flush_cache_all();
    }
}

/**
 * @brief 转储指定虚拟 CPU 的 CP15 上下文
 *
 * @param cdev 用于输出内容的字符设备
 * @param vcpu 需要转储 CP15 上下文的目标虚拟 CPU
 *
 * @details 按分组向 cdev 打印私有 cp15 上下文：标识寄存器（MIDR、MPIDR、
 *          CTR、PFR/DFR/AFR/MMFR/ISAR、CLIDR 与 CCSIDR0~15）、控制寄存器
 *          （SCTLR、CPACR、VBAR、FCSEIDR、CNTXIDR）、MMU 寄存器（TTBR0/1、
 *          TTBCR、DACR、PRRR、NMRR）、异常状态寄存器（IFSR/DFSR/AIFSR/
 *          ADFSR/IFAR/DFAR）、地址转换寄存器（PAR/PAR64）、缓存锁定寄存器、
 *          性能监控寄存器以及 TLS 寄存器的当前值。
 */
void cpu_vcpu_cp15_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    uint32_t              i;
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    vmm_cdev_printf(cdev, "CP15 Identification Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "MIDR", cp15->c0_midr, "MPIDR", cp15->c0_mpidr, "CTR", cp15->c0_cachetype);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "PFR0", cp15->c0_pfr0, "PFR1", cp15->c0_pfr1, "DFR0", cp15->c0_dfr0);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "AFR0", cp15->c0_afr0, "MMFR0", cp15->c0_mmfr0, "MMFR1", cp15->c0_mmfr1);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "MMFR2", cp15->c0_mmfr2, "MMFR3", cp15->c0_mmfr3, "ISAR0", cp15->c0_isar0);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "ISAR1", cp15->c0_isar1, "ISAR2", cp15->c0_isar2, "ISAR3", cp15->c0_isar3);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x", "ISAR4", cp15->c0_isar4, "ISAR5", cp15->c0_isar5, "CSSID00", cp15->c0_ccsid[0]);

    for (i = 1; i < 16; i++) {
        if (i % 3 == 1) {
            vmm_cdev_printf(cdev, "\n");
        }

        vmm_cdev_printf(cdev, " %5s%02d=0x%08x", "CCSID", i, cp15->c0_ccsid[i]);
    }

    vmm_cdev_printf(cdev, "\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x\n", "CLID", cp15->c0_clid, "CSSEL", cp15->c0_cssel);
    vmm_cdev_printf(cdev, "CP15 Control Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "SCTLR", cp15->c1_sctlr, "CPACR", cp15->c1_cpacr, "VBAR", cp15->c12_vbar);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x\n", "FCSEIDR", cp15->c13_fcseidr, "CNTXIDR", cp15->c13_contextidr);
    vmm_cdev_printf(cdev, "CP15 MMU Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%016llx %7s=0x%016llx\n", "TTBR0", cp15->c2_ttbr0, "TTBR1", cp15->c2_ttbr1);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "TTBCR", cp15->c2_ttbcr, "DACR", cp15->c3_dacr, "PRRR", cp15->c10_prrr);
    vmm_cdev_printf(cdev, " %7s=0x%08x\n", "NMRR", cp15->c10_nmrr);
    vmm_cdev_printf(cdev, "CP15 Fault Status Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "IFSR", cp15->c5_ifsr, "DFSR", cp15->c5_dfsr, "AIFSR", cp15->c5_aifsr);
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "ADFSR", cp15->c5_adfsr, "IFAR", cp15->c6_ifar, "DFAR", cp15->c6_dfar);
    vmm_cdev_printf(cdev, "CP15 Address Translation Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%016llx\n", "PAR", cp15->c7_par, "PAR64", cp15->c7_par64);
    vmm_cdev_printf(cdev, "CP15 Cache Lockdown Registers\n");
    vmm_cdev_printf(
        cdev, " %7s=0x%08x %7s=0x%08x\n", "CILOCK", cp15->c9_insn, /* ??? */
        "CDLOCK", cp15->c9_data);                                  /* ??? */
    vmm_cdev_printf(cdev, "CP15 Performance Monitor Control Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "PMCR", cp15->c9_pmcr, "PMCNTEN", cp15->c9_pmcnten, "PMOVSR", cp15->c9_pmovsr);
    vmm_cdev_printf(
        cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "PMXEVTY", cp15->c9_pmxevtyper, "PMUSREN", cp15->c9_pmuserenr, "PMINTEN", cp15->c9_pminten);
    vmm_cdev_printf(cdev, "CP15 Thread Local Storage Registers\n");
    vmm_cdev_printf(cdev, " %7s=0x%08x %7s=0x%08x %7s=0x%08x\n", "TPIDURW", cp15->c13_tls1, "TPIDURO", cp15->c13_tls2, "TPIDPRW", cp15->c13_tls3);
}

/**
 * @brief 初始化指定虚拟 CPU 的 CP15 上下文
 *
 * @param vcpu 需要初始化 CP15 上下文的目标虚拟 CPU
 * @param cpuid 客户机模拟的 ARM CPU 标识（ARM_CPUID_* 常量）
 * @return 恒返回 VMM_OK，初始化不会失败
 *
 * @details 先清零私有 cp15 上下文并写入 TTBCR/TTBR/PMCR 等复位值，再按
 *          cpuid 分支初始化 MIDR、MPIDR、SCTLR 与缓存配置等标识寄存器
 *          （Cortex-A9 会伪装 PartNum/Revison 字段以兼容直接访问宿主
 *          寄存器的客户机内核）；随后用宿主硬件的 PFR/DFR/MMFR/ISAR 覆盖
 *          标识寄存器，使客户机看到与宿主一致的能力，并按 CLIDR 指示的
 *          缓存层级逐级选择 CSSSEL 读取各层 CCSIDR；最后清除数据缓存
 *          刷新需求掩码 dflush_needed。
 */
int cpu_vcpu_cp15_init(vmm_vcpu_t *vcpu, uint32_t cpuid)
{
    uint32_t              i, cache_type, last_level;
    struct arm_priv_cp15 *cp15 = &arm_private(vcpu)->cp15;

    /* Clear all CP15 registers */
    memset(cp15, 0, sizeof(struct arm_priv_cp15));

    /* Reset values of all CP15 registers.
     *
     * Note: Almost all CP15 registers would be same as underlying
     * host because Guest VCPU will directly access these without
     * trapping. Due to this, quite a few CP15 registers initialized
     * below are for debugging purpose only.
     */
    cp15->c2_ttbcr = 0x0;
    cp15->c2_ttbr0 = 0x0;
    cp15->c2_ttbr1 = 0x0;
    cp15->c9_pmcr  = (cpuid & 0xFF000000);
    cp15->c10_prrr = 0x0;
    cp15->c10_nmrr = 0x0;
    cp15->c12_vbar = 0x0;

    switch (cpuid) {
        case ARM_CPUID_CORTEXA8:
            cp15->c0_midr      = cpuid;
            cp15->c0_mpidr     = vcpu->subid;
            cp15->c0_cachetype = 0x82048004;
            cp15->c0_pfr0      = 0x1031;
            cp15->c0_pfr1      = 0x11;
            cp15->c0_dfr0      = 0x400;
            cp15->c0_afr0      = 0x0;
            cp15->c0_mmfr0     = 0x31100003;
            cp15->c0_mmfr1     = 0x20000000;
            cp15->c0_mmfr2     = 0x01202000;
            cp15->c0_mmfr3     = 0x11;
            cp15->c0_isar0     = 0x00101111;
            cp15->c0_isar1     = 0x12112111;
            cp15->c0_isar2     = 0x21232031;
            cp15->c0_isar3     = 0x11112131;
            cp15->c0_isar4     = 0x00111142;
            cp15->c0_isar5     = 0x0;
            cp15->c0_clid      = (1 << 27) | (2 << 24) | 3;
            cp15->c0_ccsid[0]  = 0xe007e01a; /* 16k L1 dcache. */
            cp15->c0_ccsid[1]  = 0x2007e01a; /* 16k L1 icache. */
            cp15->c0_ccsid[2]  = 0xf0000000; /* No L2 icache. */
            cp15->c1_sctlr     = 0x00c50078;
            break;

        case ARM_CPUID_CORTEXA9:
            /* Guest ARM32 Linux running on Cortex-A9
             * tries to use few ARMv7 instructions which
             * are removed in AArch32 instruction set.
             *
             * To take care of this situation, we fake
             * PartNum and Revison visible to Cortex-A9
             * Guest VCPUs.
             */
            cp15->c0_midr = cpuid;
            cp15->c0_midr &= ~(MIDR_PARTNUM_MASK | MIDR_REVISON_MASK);
            cp15->c0_mpidr     = (1 << 31) | vcpu->subid;
            cp15->c0_cachetype = 0x80038003;
            cp15->c0_pfr0      = 0x1031;
            cp15->c0_pfr1      = 0x11;
            cp15->c0_dfr0      = 0x000;
            cp15->c0_afr0      = 0x0;
            cp15->c0_mmfr0     = 0x00100103;
            cp15->c0_mmfr1     = 0x20000000;
            cp15->c0_mmfr2     = 0x01230000;
            cp15->c0_mmfr3     = 0x00002111;
            cp15->c0_isar0     = 0x00101111;
            cp15->c0_isar1     = 0x13112111;
            cp15->c0_isar2     = 0x21232041;
            cp15->c0_isar3     = 0x11112131;
            cp15->c0_isar4     = 0x00111142;
            cp15->c0_isar5     = 0x0;
            cp15->c0_clid      = (1 << 27) | (1 << 24) | 3;
            cp15->c0_ccsid[0]  = 0xe00fe015; /* 16k L1 dcache. */
            cp15->c0_ccsid[1]  = 0x200fe015; /* 16k L1 icache. */
            cp15->c1_sctlr     = 0x00c50078;
            break;

        case ARM_CPUID_CORTEXA7:
        case ARM_CPUID_CORTEXA15:
            cp15->c0_midr      = cpuid;
            cp15->c0_mpidr     = (1 << 31) | vcpu->subid;
            cp15->c0_cachetype = 0x8444c004;
            cp15->c0_pfr0      = 0x00001131;
            cp15->c0_pfr1      = 0x00011011;
            cp15->c0_dfr0      = 0x02010555;
            cp15->c0_afr0      = 0x00000000;
            cp15->c0_mmfr0     = 0x10201105;
            cp15->c0_mmfr1     = 0x20000000;
            cp15->c0_mmfr2     = 0x01240000;
            cp15->c0_mmfr3     = 0x02102211;
            cp15->c0_isar0     = 0x02101110;
            cp15->c0_isar1     = 0x13112111;
            cp15->c0_isar2     = 0x21232041;
            cp15->c0_isar3     = 0x11112131;
            cp15->c0_isar4     = 0x10011142;
            cp15->c0_clid      = 0x0a200023;
            cp15->c0_ccsid[0]  = 0x701fe00a; /* 32K L1 dcache */
            cp15->c0_ccsid[1]  = 0x201fe00a; /* 32K L1 icache */
            cp15->c0_ccsid[2]  = 0x711fe07a; /* 4096K L2 unified cache */
            cp15->c1_sctlr     = 0x00c50078;
            break;

        case ARM_CPUID_ARMV7:
            cp15->c0_midr  = read_midr();
            cp15->c0_mpidr = (1 << 31) | vcpu->subid;
            cp15->c1_sctlr = 0x00c50078;
            break;

        default:
            cp15->c0_midr  = cpuid;
            cp15->c0_mpidr = vcpu->subid;
            break;
    }

    /* Current strategy is to show identification registers same
     * as underlying Host HW so that Guest sees same capabilities
     * as Host HW.
     */
    cp15->c0_pfr0      = read_pfr0();
    cp15->c0_pfr1      = read_pfr1();
    cp15->c0_dfr0      = read_dfr0();
    cp15->c0_afr0      = read_afr0();
    cp15->c0_mmfr0     = read_mmfr0();
    cp15->c0_mmfr1     = read_mmfr1();
    cp15->c0_mmfr2     = read_mmfr2();
    cp15->c0_mmfr3     = read_mmfr3();
    cp15->c0_isar0     = read_isar0();
    cp15->c0_isar1     = read_isar1();
    cp15->c0_isar2     = read_isar2();
    cp15->c0_isar3     = read_isar3();
    cp15->c0_isar4     = read_isar4();
    cp15->c0_isar5     = read_isar5();

    /* Cache config register such as CTR, CLIDR, and
     * CCSIDRx should be same as that of underlying host.
     *
     * Note: This for debugging purpose only. The Guest VCPU
     * will directly access host registers without trapping.
     */
    cp15->c0_cachetype = read_ctr();
    cp15->c0_clid      = read_clidr();
    last_level         = (cp15->c0_clid & CLIDR_LOUU_MASK) >> CLIDR_LOUU_SHIFT;

    for (i = 0; i <= last_level; i++) {
        cache_type = cp15->c0_clid >> (i * 3);
        cache_type &= 0x7;

        switch (cache_type) {
            case CLIDR_CTYPE_ICACHE:
                write_csselr((i << 1) | 1);
                cp15->c0_ccsid[(i << 1) | 1] = read_ccsidr();
                break;

            case CLIDR_CTYPE_DCACHE:
            case CLIDR_CTYPE_UNICACHE:
                write_csselr(i << 1);
                cp15->c0_ccsid[i << 1] = read_ccsidr();
                break;

            case CLIDR_CTYPE_SPLITCACHE:
                write_csselr(i << 1);
                cp15->c0_ccsid[i << 1] = read_ccsidr();
                write_csselr((i << 1) | 1);
                cp15->c0_ccsid[(i << 1) | 1] = read_ccsidr();
                break;

            case CLIDR_CTYPE_NOCACHE:
            case CLIDR_CTYPE_RESERVED1:
            case CLIDR_CTYPE_RESERVED2:
            case CLIDR_CTYPE_RESERVED3:
                cp15->c0_ccsid[i << 1]       = 0;
                cp15->c0_ccsid[(i << 1) | 1] = 0;
                break;
            default:
                break;
        };
    }

    /* Clear the dcache flush needed mask */
    vmm_cpumask_clear(&arm_private(vcpu)->dflush_needed);

    return VMM_OK;
}

/**
 * @brief 反初始化指定虚拟 CPU 的 CP15 上下文
 *
 * @param vcpu 需要反初始化 CP15 上下文的目标虚拟 CPU
 * @return 恒返回 VMM_OK，反初始化不会失败
 *
 * @details 私有 cp15 上下文随 VCPU 私有区域统一释放，此处暂无额外工作。
 */
int cpu_vcpu_cp15_deinit(vmm_vcpu_t *vcpu)
{
    /* For now nothing to do here. */
    return VMM_OK;
}
