/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file arch_io.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM32 basic 固件的 MMIO 读写接口
 *
 * @details 提供 32/16/8 位三种宽度的设备寄存器读写内联函数（`arch_read*()` /
 *          `arch_write*()`），实现就是一句把 `void *` 强制转成对应宽度的指针再
 *          解引用，既没有 `volatile`，也没有 `dsb`/`isb` 之类的访问屏障，
 *          与 Linux 的 `readl()`/`writel()` 语义不同。
 *          地址按 CPU 当时的地址翻译状态解释：MMU 打开时是固件页表
 *          （`arch_mmu_v5.c` / `arch_mmu_v6.c` / `arch_mmu_v7.c` 建立，
 *          RAM 与设备按恒等映射使用）下的虚拟地址，MMU 关闭时即物理地址。
 *          `arch_mmu_setup()` 把板级 I/O section 映射成 non-cacheable + XN 的
 *          1 MB section，所以 MMU 开启时设备访问不落 D-Cache，本文件缺少
 *          `volatile` 的副作用主要体现在编译器合并/外提访问上。
 *          调用方（`tests/common/basic/serial/`、`pic/`、`timer/` 等）普遍把
 *          `virtual_addr_t` 基址加偏移后强转成 `void *` 传入。
 */

#ifndef __ARCH_IO_H__
#define __ARCH_IO_H__

#include <arch_types.h>

/**
 * @brief 从设备寄存器读取一个 32 位字
 *
 * @details 等价于 `*(uint32_t *)addr`：一次 ARM `ldr`（宽度 4 字节），要求
 *          `addr` 4 字节对齐，否则触发对齐异常（basic 固件的向量表在
 *          `arch_entry_v*.S` 中，最终表现为 data abort）。
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），4 字节对齐
 * @return 读到的 32 位原始值，不做字节序转换（ARM 小端即内存序）
 * @note 没有 `volatile`：编译器可以合并或外提同一地址的多次读取，因此
 *       `while (arch_readl(...) & 状态位) { }` 这类忙等（见
 *       `tests/common/basic/serial/pl01x.c` 的 `pl01x_putc()`）不保证每轮
 *       都重新访问设备；也没有读后屏障（`dsb`/`isb`），对"先写设备再读状态"
 *       的有序性无保证。属代码现状，本批仅登记不改。
 */
static inline uint32_t arch_readl(void *addr)
{
    return *((uint32_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 32 位字
 *
 * @details 等价于 `*(uint32_t *)addr = data`：一次 ARM `str`（宽度 4 字节），
 *          要求 `addr` 4 字节对齐；`data` 原样写入，不做字节序转换。
 * @param[in] data 要写入的 32 位值
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），4 字节对齐
 * @note 与 `arch_readl()` 一样没有 `volatile` 也没有屏障：连续两次写同一
 *       寄存器之间，编译器可消除中间那次写（只保留最后一次）；对需要
 *       "多次写序列触发硬件动作"的设备（如先清标志再使能）存在风险。
 *       属代码现状，本批仅登记不改。
 */
static inline void arch_writel(uint32_t data, void *addr)
{
    *((uint32_t *)addr) = data;
}

/**
 * @brief 从设备寄存器读取一个 16 位半字
 *
 * @details 等价于 `*(uint16_t *)addr`：ARM `ldrh`（宽度 2 字节），要求 `addr`
 *          2 字节对齐；ARMv5 或 SCTLR.A 置位时非对齐访问会触发 data abort。
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），2 字节对齐
 * @return 读到的 16 位值（`uint16_t`），不做字节序转换
 * @note 同样没有 `volatile` 与读后屏障，缺陷性质与 `arch_readl()` 相同，
 *       属代码现状，本批仅登记不改。
 */
static inline uint16_t arch_readw(void *addr)
{
    return *((uint16_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 16 位半字
 *
 * @details 等价于 `*(uint16_t *)addr = data`：ARM `strh`（宽度 2 字节），只改动
 *          该半字所在的两字节，同一 32 位寄存器内的相邻半字不受影响；
 *          要求 `addr` 2 字节对齐。
 * @param[in] data 要写入的 16 位值（形参已是 `uint16_t`，截断由调用方完成）
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），2 字节对齐
 * @note 没有 `volatile` 与写屏障，同 `arch_writel()`；属代码现状，本批仅登记不改。
 */
static inline void arch_writew(uint16_t data, void *addr)
{
    *((uint16_t *)addr) = data;
}

/**
 * @brief 从设备寄存器读取一个 8 位字节
 *
 * @details 等价于 `*(uint8_t *)addr`：ARM `ldrb`（宽度 1 字节），无对齐要求，
 *          因此适合逐字节访问 FIFO 类寄存器；返回低 8 位，高位为 0。
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），任意字节地址
 * @return 读到的 8 位值（`uint8_t`），不做字节序转换
 * @note 没有 `volatile` 与读后屏障，同 `arch_readl()`；属代码现状，本批仅登记不改。
 */
static inline uint8_t arch_readb(void *addr)
{
    return *((uint8_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 8 位字节
 *
 * @details 等价于 `*(uint8_t *)addr = data`：ARM `strb`（宽度 1 字节），
 *          无对齐要求，只改动目标字节，同一 32 位寄存器内其余 3 个字节不变。
 * @param[in] data 要写入的 8 位值（形参已是 `uint8_t`，截断由调用方完成）
 * @param[in] addr 寄存器地址（按当前 MMU 翻译状态解释），任意字节地址
 * @note 没有 `volatile` 与写屏障，同 `arch_writel()`；属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline void arch_writeb(uint8_t data, void *addr)
{
    *((uint8_t *)addr) = data;
}

#endif /* __ARCH_IO_H__ */
