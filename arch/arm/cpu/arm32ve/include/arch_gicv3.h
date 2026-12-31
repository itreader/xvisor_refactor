/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file arch_gicv3.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief architecure specific GICv3 interface
 *
 * The source has been largely adapted from Linux 4.x or higher:
 *
 * arch/arm/include/asm/arch_gicv3.h
 *
 * Copyright (C) 2015 ARM Ltd.
 *
 * The original code is licensed under the GPL.
 */
#ifndef __ARCH_GICV3_H__
#define __ARCH_GICV3_H__

#include <arch_barrier.h>
#include <cpu_inline_asm.h>
#include <vmm_host_io.h>

#define ICC_EOIR1        __ACCESS_CP15(c12, 0, c12, 1)
#define ICC_DIR          __ACCESS_CP15(c12, 0, c11, 1)
#define ICC_IAR1         __ACCESS_CP15(c12, 0, c12, 0)
#define ICC_SGI1R        __ACCESS_CP15_64(0, c12)
#define ICC_PMR          __ACCESS_CP15(c4, 0, c6, 0)
#define ICC_CTLR         __ACCESS_CP15(c12, 0, c12, 4)
#define ICC_SRE          __ACCESS_CP15(c12, 0, c12, 5)
#define ICC_IGRPEN1      __ACCESS_CP15(c12, 0, c12, 7)

#define ICC_HSRE         __ACCESS_CP15(c12, 4, c9, 5)

#define ICH_VSEIR        __ACCESS_CP15(c12, 4, c9, 4)
#define ICH_HCR          __ACCESS_CP15(c12, 4, c11, 0)
#define ICH_VTR          __ACCESS_CP15(c12, 4, c11, 1)
#define ICH_MISR         __ACCESS_CP15(c12, 4, c11, 2)
#define ICH_EISR         __ACCESS_CP15(c12, 4, c11, 3)
#define ICH_ELSR         __ACCESS_CP15(c12, 4, c11, 5)
#define ICH_VMCR         __ACCESS_CP15(c12, 4, c11, 7)

#define __LR0(x)         __ACCESS_CP15(c12, 4, c12, x)
#define __LR8(x)         __ACCESS_CP15(c12, 4, c13, x)

#define ICH_LR0          __LR0(0)
#define ICH_LR1          __LR0(1)
#define ICH_LR2          __LR0(2)
#define ICH_LR3          __LR0(3)
#define ICH_LR4          __LR0(4)
#define ICH_LR5          __LR0(5)
#define ICH_LR6          __LR0(6)
#define ICH_LR7          __LR0(7)
#define ICH_LR8          __LR8(0)
#define ICH_LR9          __LR8(1)
#define ICH_LR10         __LR8(2)
#define ICH_LR11         __LR8(3)
#define ICH_LR12         __LR8(4)
#define ICH_LR13         __LR8(5)
#define ICH_LR14         __LR8(6)
#define ICH_LR15         __LR8(7)

/* LR top half */
#define __LRC0(x)        __ACCESS_CP15(c12, 4, c14, x)
#define __LRC8(x)        __ACCESS_CP15(c12, 4, c15, x)

#define ICH_LRC0         __LRC0(0)
#define ICH_LRC1         __LRC0(1)
#define ICH_LRC2         __LRC0(2)
#define ICH_LRC3         __LRC0(3)
#define ICH_LRC4         __LRC0(4)
#define ICH_LRC5         __LRC0(5)
#define ICH_LRC6         __LRC0(6)
#define ICH_LRC7         __LRC0(7)
#define ICH_LRC8         __LRC8(0)
#define ICH_LRC9         __LRC8(1)
#define ICH_LRC10        __LRC8(2)
#define ICH_LRC11        __LRC8(3)
#define ICH_LRC12        __LRC8(4)
#define ICH_LRC13        __LRC8(5)
#define ICH_LRC14        __LRC8(6)
#define ICH_LRC15        __LRC8(7)

#define __AP0Rx(x)       __ACCESS_CP15(c12, 4, c8, x)
#define ICH_AP0R0        __AP0Rx(0)
#define ICH_AP0R1        __AP0Rx(1)
#define ICH_AP0R2        __AP0Rx(2)
#define ICH_AP0R3        __AP0Rx(3)

#define __AP1Rx(x)       __ACCESS_CP15(c12, 4, c9, x)
#define ICH_AP1R0        __AP1Rx(0)
#define ICH_AP1R1        __AP1Rx(1)
#define ICH_AP1R2        __AP1Rx(2)
#define ICH_AP1R3        __AP1Rx(3)

/* A32-to-A64 mappings used by VGIC save/restore */

#define lower_32_bits(n) ((uint32_t)(n))
#define upper_32_bits(n) ((uint32_t)(((n) >> 16) >> 16))

#define CPUIF_MAP(a32, a64)                                                                                                                          \
    static inline void write_##a64(uint32_t val)                                                                                                     \
    {                                                                                                                                                \
        write_sysreg(val, a32);                                                                                                                      \
    }                                                                                                                                                \
    static inline uint32_t read_##a64(void)                                                                                                          \
    {                                                                                                                                                \
        return read_sysreg(a32);                                                                                                                     \
    }

#define CPUIF_MAP_LO_HI(a32lo, a32hi, a64)                                                                                                           \
    static inline void write_##a64(uint64_t val)                                                                                                     \
    {                                                                                                                                                \
        write_sysreg(lower_32_bits(val), a32lo);                                                                                                     \
        write_sysreg(upper_32_bits(val), a32hi);                                                                                                     \
    }                                                                                                                                                \
    static inline uint64_t read_##a64(void)                                                                                                          \
    {                                                                                                                                                \
        uint64_t val = read_sysreg(a32lo);                                                                                                           \
                                                                                                                                                     \
        val |= (uint64_t)read_sysreg(a32hi) << 32;                                                                                                   \
                                                                                                                                                     \
        return val;                                                                                                                                  \
    }

CPUIF_MAP(ICH_HCR, ICH_HCR_EL2)
CPUIF_MAP(ICH_VTR, ICH_VTR_EL2)
CPUIF_MAP(ICH_MISR, ICH_MISR_EL2)
CPUIF_MAP(ICH_EISR, ICH_EISR_EL2)
CPUIF_MAP(ICH_ELSR, ICH_ELSR_EL2)
CPUIF_MAP(ICH_VMCR, ICH_VMCR_EL2)
CPUIF_MAP(ICH_AP0R3, ICH_AP0R3_EL2)
CPUIF_MAP(ICH_AP0R2, ICH_AP0R2_EL2)
CPUIF_MAP(ICH_AP0R1, ICH_AP0R1_EL2)
CPUIF_MAP(ICH_AP0R0, ICH_AP0R0_EL2)
CPUIF_MAP(ICH_AP1R3, ICH_AP1R3_EL2)
CPUIF_MAP(ICH_AP1R2, ICH_AP1R2_EL2)
CPUIF_MAP(ICH_AP1R1, ICH_AP1R1_EL2)
CPUIF_MAP(ICH_AP1R0, ICH_AP1R0_EL2)
CPUIF_MAP(ICC_HSRE, ICC_SRE_EL2)
CPUIF_MAP(ICC_SRE, ICC_SRE_EL1)

CPUIF_MAP_LO_HI(ICH_LR15, ICH_LRC15, ICH_LR15_EL2)
CPUIF_MAP_LO_HI(ICH_LR14, ICH_LRC14, ICH_LR14_EL2)
CPUIF_MAP_LO_HI(ICH_LR13, ICH_LRC13, ICH_LR13_EL2)
CPUIF_MAP_LO_HI(ICH_LR12, ICH_LRC12, ICH_LR12_EL2)
CPUIF_MAP_LO_HI(ICH_LR11, ICH_LRC11, ICH_LR11_EL2)
CPUIF_MAP_LO_HI(ICH_LR10, ICH_LRC10, ICH_LR10_EL2)
CPUIF_MAP_LO_HI(ICH_LR9, ICH_LRC9, ICH_LR9_EL2)
CPUIF_MAP_LO_HI(ICH_LR8, ICH_LRC8, ICH_LR8_EL2)
CPUIF_MAP_LO_HI(ICH_LR7, ICH_LRC7, ICH_LR7_EL2)
CPUIF_MAP_LO_HI(ICH_LR6, ICH_LRC6, ICH_LR6_EL2)
CPUIF_MAP_LO_HI(ICH_LR5, ICH_LRC5, ICH_LR5_EL2)
CPUIF_MAP_LO_HI(ICH_LR4, ICH_LRC4, ICH_LR4_EL2)
CPUIF_MAP_LO_HI(ICH_LR3, ICH_LRC3, ICH_LR3_EL2)
CPUIF_MAP_LO_HI(ICH_LR2, ICH_LRC2, ICH_LR2_EL2)
CPUIF_MAP_LO_HI(ICH_LR1, ICH_LRC1, ICH_LR1_EL2)
CPUIF_MAP_LO_HI(ICH_LR0, ICH_LRC0, ICH_LR0_EL2)

#define arch_gic_read_sysreg(r)     read_##r()
#define arch_gic_write_sysreg(v, r) write_##r(v)

/* Low-level accessors */

/**
 * @brief 写 ICC_EOIR1，通知 GIC 某个中断已处理完毕（End Of Interrupt）
 *
 * @details 写完后执行 isb()，保证优先级下降（priority drop）在后续
 *          指令之前生效。
 *
 * @param irq 已处理完毕的中断 ID
 */
static inline void arch_gic_write_eoir(uint32_t irq)
{
    write_sysreg(irq, ICC_EOIR1);
    isb();
}

/**
 * @brief 写 ICC_DIR，使某个中断离开激活状态（Deactivate Interrupt）
 *
 * @details 写完后执行 isb()，等待失效操作完成。
 *
 * @param val 需要失效的中断 ID
 */
static inline void arch_gic_write_dir(uint32_t val)
{
    write_sysreg(val, ICC_DIR);
    isb();
}

/**
 * @brief 读 ICC_IAR1，向 GIC 确认（acknowledge）当前待处理中断
 *
 * @details 读完后执行 dsb()，确保中断确认先于后续访问生效；
 *          32 位读到的值零扩展后返回。
 *
 * @return 被确认的中断 ID；无待处理中断时 GIC 返回保留值 1023
 */
static inline uint64_t arch_gic_read_iar(void)
{
    uint32_t irqstat = read_sysreg(ICC_IAR1);

    dsb();

    return irqstat;
}

/**
 * @brief 写 ICC_PMR，设置 CPU 接口的中断优先级掩码
 *
 * @param val 优先级掩码值，只有优先级高于该值的中断才会下发
 */
static inline void arch_gic_write_pmr(uint32_t val)
{
    write_sysreg(val, ICC_PMR);
}

/**
 * @brief 写 ICC_CTLR，配置 CPU 接口控制项
 *
 * @details 写完后执行 isb()，使配置立即生效。
 *
 * @param val 写入 ICC_CTLR 的值
 */
static inline void arch_gic_write_ctlr(uint32_t val)
{
    write_sysreg(val, ICC_CTLR);
    isb();
}

/**
 * @brief 写 ICC_IGRPEN1，使能或关闭 Group1 中断的 CPU 接口分发
 *
 * @details 写完后执行 isb()，使使能状态立即生效。
 *
 * @param val 写入 ICC_IGRPEN1 的值（bit0 为 Group1 使能位）
 */
static inline void arch_gic_write_grpen1(uint32_t val)
{
    write_sysreg(val, ICC_IGRPEN1);
    isb();
}

/**
 * @brief 写 ICC_SGI1R，向指定的一个或多个 CPU 发送软件中断（SGI）
 *
 * @details ICC_SGI1R 是 64 位寄存器，通过 mcrr 指令整体写入，
 *          写完后执行 isb()。
 *
 * @param val ICC_SGI1R 格式的写入值，包含目标 CPU 位图、目标 affinity 与 SGI 中断号
 */
static inline void arch_gic_write_sgi1r(uint64_t val)
{
    write_sysreg(val, ICC_SGI1R);
    isb();
}

/**
 * @brief 读 ICC_HSRE，查询 Hyp 视图下系统寄存器方式访问 GIC 接口的使能状态
 *
 * @details 访问的是 EL2 的 ICC_HSRE（c12, 4, c9, 5），而非 EL1 的 ICC_SRE。
 *
 * @return ICC_HSRE 的当前值
 */
static inline uint32_t arch_gic_read_sre(void)
{
    return read_sysreg(ICC_HSRE);
}

/**
 * @brief 写 ICC_HSRE，开启或关闭 Hyp 视图下系统寄存器方式访问 GIC 接口
 *
 * @details 写完后执行 isb()，确保后续 mrc/mcr 访问行为一致。
 *
 * @param val 写入 ICC_HSRE 的值
 */
static inline void arch_gic_write_sre(uint32_t val)
{
    write_sysreg(val, ICC_HSRE);
    isb();
}

/*
 * Even in 32bit systems that use LPAE, there is no guarantee that the I/O
 * interface provides true 64bit atomic accesses, so using strd/ldrd doesn't
 * make much sense.
 * Moreover, 64bit I/O emulation is extremely difficult to implement on
 * AArch32, since the syndrome register doesn't provide any information for
 * them.
 * Consequently, the following IO helpers use 32bit accesses.
 *
 * There are only two registers that need 64bit accesses in this driver:
 * - GICD_IROUTERn, contain the affinity values associated to each interrupt.
 *   The upper-word (aff3) will always be 0, so there is no need for a lock.
 * - GICR_TYPER is an ID register and doesn't need atomicity.
 */
/**
 * @brief 以两次 32 位 relaxed 写访问 64 位路由寄存器（GICD/GICR_IROUTERn）
 *
 * @details AArch32 下 I/O 接口不保证 64 位访问的原子性，故先写低 32 位，
 *          再写位于 addr + 4 的高 32 位（aff3）；高 32 位在本驱动中恒为 0，
 *          因此拆成两次写无需加锁。
 *
 * @param val 64 位路由值，低 32 位写入 addr，高 32 位写入 addr + 4
 * @param addr 目标寄存器地址（IROUTERn 的低 32 位所在地址）
 */
static inline void arch_gic_write_irouter(uint64_t val, volatile void *addr)
{
    vmm_writel_relaxed((uint32_t)val, addr);
    vmm_writel_relaxed((uint32_t)(val >> 32), addr + 4);
}

/**
 * @brief 以两次 32 位 relaxed 读拼出 64 位寄存器值（如 GICR_TYPER）
 *
 * @details 该类 ID 寄存器不要求原子访问，可安全地先读低 32 位、
 *          再读位于 addr + 4 的高 32 位后拼装。
 *
 * @param addr 目标寄存器地址（低 32 位所在地址，高 32 位来自 addr + 4）
 * @return 由两次 32 位读拼装出的 64 位寄存器值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline uint64_t arch_gic_read_typer(volatile void *addr)
{
    uint64_t val;

    val = vmm_readl_relaxed(addr);
    val |= (uint64_t)vmm_readl_relaxed(addr + 4) << 32;
    return val;
}

#endif /* !__ARCH_GICV3_H__ */
