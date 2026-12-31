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
 * @brief AArch64 版 basic 测试固件的设备寄存器（MMIO）访问原语
 *
 * @details 提供六个 `static inline` 宽度化访问函数（`arch_readl()` /
 *          `arch_writel()`、`arch_readw()` / `arch_writew()`、
 *          `arch_readb()` / `arch_writeb()`），实现全都是一句
 *          "把 `void *` 强转成对应宽度的指针再解引用"，既没有 `volatile`
 *          限定，也没有 `dsb`/`isb`/`dmb` 之类的访问屏障，语义与 Linux 的
 *          `readl()`/`writel()` 不同。
 *          地址按 CPU 当时的地址翻译状态解释：本架构的
 *          `arch_mmu_setup()`/`arch_mmu_is_enabled()`（`arch_mmu.c`）目前是
 *          `TODO` 空实现，basic 固件自己从不建立或关闭阶段 1 翻译，
 *          所以翻译是否开启、设备区是否 non-cacheable / Device，
 *          完全取决于 hypervisor 交付客户机时的 `SCTLR_EL1`、`TTBR0_EL1`、
 *          `MAIR_EL1`、`TCR_EL1` 与阶段 2 映射。调用方
 *          （`tests/common/basic/serial/`、`pic/`、`timer/`、
 *          `display/` 等）普遍把 `virtual_addr_t` 基址加偏移后强转成
 *          `void *` 传入。
 */

#ifndef __ARCH_IO_H__
#define __ARCH_IO_H__

#include <arch_types.h>

/**
 * @brief 从设备寄存器读取一个 32 位字
 *
 * @details 等价于 `*(uint32_t *)addr`，即一条 AArch64 `ldr wX, [xN]`，
 *          不做任何字节序转换（小端下内存序即寄存器序）。
 * @param[in] addr 寄存器地址（按当前翻译状态解释），需 4 字节对齐
 * @return 读到的 32 位原始值
 * @note 没有 `volatile`：编译器可以合并或外提同一地址的多次读取，
 *       `while (arch_readl(...) & 状态位) { }` 这类忙等不保证每轮都真正
 *       重新访问设备；也没有读后屏障（`dmb`/`dsb`），"先写设备再读状态"
 *       的有序性无保证。未对齐时若目标是 Device 内存必然产生对齐异常，
 *       由 `do_sync()` → `arm_sync_abort()` 打印现场后死循环。
 *       属代码现状，本批仅登记不改。
 */
static inline uint32_t arch_readl(void *addr)
{
    return *((uint32_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 32 位字
 *
 * @details 等价于 `*(uint32_t *)addr = data`，即一条 `str wX, [xN]`，
 *          写宽度 4 字节，不做字节序转换。
 * @param[in] data 待写入的 32 位值
 * @param[in] addr 寄存器地址（按当前翻译状态解释），需 4 字节对齐
 * @note 返回值被丢弃且无 `volatile`，其后若无别的副作用，编译器有权删除
 *       这次写操作——设备命令寄存器因此可能"写了但没生效"；写前/写后
 *       均无屏障。属代码现状，本批仅登记不改。
 */
static inline void arch_writel(uint32_t data, void *addr)
{
    *((uint32_t *)addr) = data;
}

/**
 * @brief 从设备寄存器读取一个 16 位半字
 *
 * @details 等价于 `*(uint16_t *)addr`，即一条 `lh`/`ldrh`，读宽度 2 字节。
 * @param[in] addr 寄存器地址（按当前翻译状态解释），需 2 字节对齐
 * @return 读到的 16 位原始值，零扩展到 `uint16_t`
 * @note 与 `arch_readl()` 同样缺少 `volatile` 与访问屏障。
 *       属代码现状，本批仅登记不改。
 */
static inline uint16_t arch_readw(void *addr)
{
    return *((uint16_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 16 位半字
 *
 * @details 等价于 `*(uint16_t *)addr = data`，即一条 `sh`/`strh`，
 *          只影响目标半字，不触碰同一 32 位字内的另一半。
 * @param[in] data 待写入的 16 位值
 * @param[in] addr 寄存器地址（按当前翻译状态解释），需 2 字节对齐
 * @note 缺少 `volatile` 与写屏障，问题同 `arch_writel()`。
 *       属代码现状，本批仅登记不改。
 */
static inline void arch_writew(uint16_t data, void *addr)
{
    *((uint16_t *)addr) = data;
}

/**
 * @brief 从设备寄存器读取一个 8 位字节
 *
 * @details 等价于 `*(uint8_t *)addr`，即一条 `ldrb`，读宽度 1 字节，
 *          因此对齐要求最宽松（任意地址均合法）。
 * @param[in] addr 寄存器地址（按当前翻译状态解释）
 * @return 读到的 8 位原始值，零扩展到 `uint8_t`
 * @note 缺少 `volatile` 与访问屏障，问题同 `arch_readl()`。
 *       属代码现状，本批仅登记不改。
 */
static inline uint8_t arch_readb(void *addr)
{
    return *((uint8_t *)addr);
}

/**
 * @brief 向设备寄存器写入一个 8 位字节
 *
 * @details 等价于 `*(uint8_t *)addr = data`，即一条 `strb`，只影响目标
 *          字节。basic 固件的串口驱动（`tests/common/basic/serial/`）
 *          与部分板级寄存器用这一档宽度。
 * @param[in] data 待写入的 8 位值
 * @param[in] addr 寄存器地址（按当前翻译状态解释）
 * @note 缺少 `volatile` 与写屏障；连续写同一设备寄存器时，编译器有权
 *       消除"被覆盖"的前一次写。属代码现状，本批仅登记不改。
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
