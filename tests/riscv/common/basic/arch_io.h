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
 * @file arch_io.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V basic 测试固件的 MMIO 读写封装
 *
 * @details 提供 `arch_readl/writel`、`arch_readw/writew`、
 *          `arch_readb/writeb` 三对窄宽 MMIO 访问。每次访问外围以
 *          `__io_br()/__io_ar()`（读侧）或 `__io_bw()/__io_aw()`
 *          （写侧）屏障宏：读后置 `fence i,r`（取指完成先于后续读）、
 *          写前置 `fence w,o`（先前写完成先于设备输出），读前与写后
 *          为空占位。语义对齐 Linux 4.x `arch/riscv/include/asm/io.h`
 *          的早期写法。
 */

#ifndef __ARCH_IO_H__
#define __ARCH_IO_H__

#include <arch_types.h>

/** @name MMIO 访问屏障宏
 *  @{
 */
#define __io_br()                                                                                                                                    \
    do {                                                                                                                                             \
    } while (0) /**< 读访问前的空占位屏障（RISC-V 下读前无需额外排序动作） */
#define __io_ar() __asm__ __volatile__("fence i,r" : : : "memory"); /**< 读访问后的屏障：`fence i,r` 保证屏障前的取指先于屏障后的读操作完成，并禁止编译器跨屏障重排内存访问 */
#define __io_bw() __asm__ __volatile__("fence w,o" : : : "memory"); /**< 写访问前的屏障：`fence w,o` 保证屏障前的写操作先于屏障后的设备输出完成，并禁止编译器跨屏障重排 */
#define __io_aw()                                                                                                                                    \
    do {                                                                                                                                             \
    } while (0) /**< 写访问后的空占位屏障（写序由 `__io_bw()` 前置保证） */
/**@}*/

/**
 * @brief 从 MMIO 地址读取一个 32 位寄存器
 *
 * @details 顺序执行 `__io_br()` → 取 `addr` 处的 `uint32_t` →
 *          `__io_ar()`（`fence i,r`）后返回。
 * @param[in] addr MMIO 地址（通常为客户机物理/虚拟映射的寄存器地址）
 * @return 读到的 32 位值
 * @note 指针未加 `volatile` 限定：返回值被丢弃时编译器可以删除该次
 *       MMIO 读；`addr` 也未声明 `const`。顺序性目前仅靠两个屏障宏里
 *       带 `"memory"` clobber 的 `asm volatile` 兜底。属代码现状，
 *       本批仅登记不改。
 */
static inline uint32_t arch_readl(void *addr)
{
    uint32_t v;
    __io_br();
    v = *((uint32_t *)addr);
    __io_ar();
    return v;
}

/**
 * @brief 向 MMIO 地址写入一个 32 位寄存器
 *
 * @details 先执行 `__io_bw()`（`fence w,o`）再写 `addr` 处的
 *          `uint32_t`，最后 `__io_aw()` 为空占位。
 * @param[in] data 待写入的 32 位值
 * @param[in] addr MMIO 地址
 */
static inline void arch_writel(uint32_t data, void *addr)
{
    __io_bw();
    *((uint32_t *)addr) = data;
    __io_aw();
}

/**
 * @brief 从 MMIO 地址读取一个 16 位寄存器
 *
 * @details 与 `arch_readl()` 同构，访问宽度为 `uint16_t`。
 * @param[in] addr MMIO 地址
 * @return 读到的 16 位值
 * @note 同 `arch_readl()`：访问未加 `volatile`。属代码现状，本批仅登记不改。
 */
static inline uint16_t arch_readw(void *addr)
{
    uint16_t v;
    __io_br();
    v = *((uint16_t *)addr);
    __io_ar();
    return v;
}

/**
 * @brief 向 MMIO 地址写入一个 16 位寄存器
 *
 * @details 与 `arch_writel()` 同构，访问宽度为 `uint16_t`。
 * @param[in] data 待写入的 16 位值
 * @param[in] addr MMIO 地址
 */
static inline void arch_writew(uint16_t data, void *addr)
{
    __io_bw();
    *((uint16_t *)addr) = data;
    __io_aw();
}

/**
 * @brief 从 MMIO 地址读取一个 8 位寄存器
 *
 * @details 与 `arch_readl()` 同构，访问宽度为 `uint8_t`。
 * @param[in] addr MMIO 地址
 * @return 读到的 8 位值
 * @note 同 `arch_readl()`：访问未加 `volatile`。属代码现状，本批仅登记不改。
 */
static inline uint8_t arch_readb(void *addr)
{
    uint8_t v;
    __io_br();
    v = *((uint8_t *)addr);
    __io_ar();
    return v;
}

/**
 * @brief 向 MMIO 地址写入一个 8 位寄存器
 *
 * @details 与 `arch_writel()` 同构，访问宽度为 `uint8_t`。
 * @param[in] data 待写入的 8 位值
 * @param[in] addr MMIO 地址
 */
static inline void arch_writeb(uint8_t data, void *addr)
{
    __io_bw();
    *((uint8_t *)addr) = data;
    __io_aw();
}

#endif /* __ARCH_IO_H__ */
