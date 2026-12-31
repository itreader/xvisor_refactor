/**
 * Copyright (c) 2010 Anup Patel.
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
 * @brief header file for CPU I/O or Memory read/write functions
 */
#ifndef _ARCH_IO_H__
#define _ARCH_IO_H__

#include <common_io.h>
#include <vmm_types.h>

/**
 * @brief 按字节反转 16 位数据
 *
 * @param data 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint16_t bswap16(uint16_t data)
{
    return (((data & 0xFF) << 8) | ((data & 0xFF00) >> 8));
}

/**
 * @brief 按字节反转 32 位数据
 *
 * @param data 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint32_t bswap32(uint32_t data)
{
    return (((data & 0xFF) << 24) | ((data & 0xFF00) << 8) | ((data & 0xFF0000) >> 8) | ((data & 0xFF000000) >> 24));
}

/**
 * @brief 按字节反转 64 位数据
 *
 * 先分别反转高、低 32 位，再交换两个半字的位置，实现完整的 64 位字节反转。
 *
 * @param data 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint64_t bswap64(uint64_t data)
{
    return (uint64_t)(bswap32((uint32_t)(data >> 32)) | (((uint64_t)(bswap32((uint32_t)(data & 0xFFFFFFFFUL)))) << 32));
}

/*
 * Endianness primitives
 * ------------------------
 */
#define arch_cpu_to_le16(v) (v)

#define arch_le16_to_cpu(v) (v)

#define arch_cpu_to_be16(v) bswap16(v)

#define arch_be16_to_cpu(v) bswap16(v)

#define arch_cpu_to_le32(v) (v)

#define arch_le32_to_cpu(v) (v)

#define arch_cpu_to_be32(v) bswap32(v)

#define arch_be32_to_cpu(v) bswap32(v)

#define arch_cpu_to_le64(v) (v)

#define arch_le64_to_cpu(v) (v)

#define arch_cpu_to_be64(v) bswap64(v)

#define arch_be64_to_cpu(v) bswap64(v)

/*
 * IO port access primitives
 * -------------------------
 */

BUILDIO(b, b, char)
BUILDIO(w, w, short)
BUILDIO(l, , int)

/*
 * Memory access primitives
 * ------------------------
 */
/**
 * @brief 从指定内存地址读取 8 位数据
 *
 * 字节访问无端序差异，直接解引用 volatile 指针，不插入 I/O 屏障。
 *
 * @param addr 内存地址（MMIO）
 * @return 读到的 8 位数据
 */
static inline uint8_t arch_in_8(volatile uint8_t *addr)
{
    return *addr;
}

/**
 * @brief 向指定内存地址写入 8 位数据
 *
 * 字节访问无端序差异，直接解引用 volatile 指针，不插入 I/O 屏障。
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 8 位数据
 */
static inline void arch_out_8(volatile uint8_t *addr, uint8_t data)
{
    *addr = data;
}

/**
 * @brief 按小端接口从指定内存地址读取 16 位数据
 *
 * @param addr 内存地址（MMIO）
 * @return 读出值经 bswap16 字节交换后的数据
 *
 * @note 实现上调用 bswap16 交换字节，与 le32/le64 直接按本机字节序读取
 *       不一致（x86 为小端），以代码为准，调用者需注意
 */
static inline uint16_t arch_in_le16(volatile uint16_t *addr)
{
    return bswap16(*addr);
}

/**
 * @brief 按小端接口向指定内存地址写入 16 位数据
 *
 * x86 本机即小端字节序，直接写入，无需交换。
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 16 位数据
 */
static inline void arch_out_le16(volatile uint16_t *addr, uint16_t data)
{
    *addr = data;
}

/**
 * @brief 按大端接口从指定内存地址读取 16 位数据
 *
 * @param addr 内存地址（MMIO）
 * @return 读出值经 bswap16 交换为 CPU 本机字节序后的数据
 */
static inline uint16_t arch_in_be16(volatile uint16_t *addr)
{
    return bswap16(*addr);
}

/**
 * @brief 按大端接口向指定内存地址写入 16 位数据
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 16 位数据，先经 bswap16 交换为大端存储序再写出
 */
static inline void arch_out_be16(volatile uint16_t *addr, uint16_t data)
{
    *addr = bswap16(data);
}

/**
 * @brief 按小端接口从指定内存地址读取 32 位数据
 *
 * x86 本机即小端字节序，直接读取，无需交换。
 *
 * @param addr 内存地址（MMIO）
 * @return 读到的 32 位数据
 */
static inline uint32_t arch_in_le32(volatile uint32_t *addr)
{
    return (*addr);
}

/**
 * @brief 按小端接口向指定内存地址写入 32 位数据
 *
 * x86 本机即小端字节序，直接写入，无需交换。
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 32 位数据
 */
static inline void arch_out_le32(volatile uint32_t *addr, uint32_t data)
{
    *addr = (data);
}

/**
 * @brief 按大端接口从指定内存地址读取 32 位数据
 *
 * @param addr 内存地址（MMIO）
 * @return 读出值经 bswap32 交换为 CPU 本机字节序后的数据
 */
static inline uint32_t arch_in_be32(volatile uint32_t *addr)
{
    return bswap32(*addr);
}

/**
 * @brief 按大端接口向指定内存地址写入 32 位数据
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 32 位数据，先经 bswap32 交换为大端存储序再写出
 */
static inline void arch_out_be32(volatile uint32_t *addr, uint32_t data)
{
    *addr = bswap32(data);
}

/**
 * @brief 按小端接口从指定内存地址读取 64 位数据
 *
 * x86 本机即小端字节序，直接读取，无需交换。
 *
 * @param addr 内存地址（MMIO）
 * @return 读到的 64 位数据
 */
static inline uint64_t arch_in_le64(volatile uint64_t *addr)
{
    return (*addr);
}

/**
 * @brief 按小端接口向指定内存地址写入 64 位数据
 *
 * x86 本机即小端字节序，直接写入，无需交换。
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 64 位数据
 */
static inline void arch_out_le64(volatile uint64_t *addr, uint64_t data)
{
    *addr = (data);
}

/**
 * @brief 按大端接口从指定内存地址读取 64 位数据
 *
 * @param addr 内存地址（MMIO）
 * @return 读出值经 bswap64 交换为 CPU 本机字节序后的数据
 */
static inline uint64_t arch_in_be64(volatile uint64_t *addr)
{
    return bswap64(*addr);
}

/**
 * @brief 按大端接口向指定内存地址写入 64 位数据
 *
 * @param addr 内存地址（MMIO）
 * @param data 要写入的 64 位数据，先经 bswap64 交换为大端存储序再写出
 */
static inline void arch_out_be64(volatile uint64_t *addr, uint64_t data)
{
    *addr = bswap64(data);
}

#define arch_in_8_relax(a)        arch_in_8(a)
#define arch_out_8_relax(a, v)    arch_out_8(a, v)
#define arch_in_le16_relax(a)     arch_in_le16(a)
#define arch_out_le16_relax(a, v) arch_out_le16(a, v)
#define arch_in_be16_relax(a)     arch_in_be16(a)
#define arch_out_be16_relax(a, v) arch_out_be16(a, v)
#define arch_in_le32_relax(a)     arch_in_le32(a)
#define arch_out_le32_relax(a, v) arch_out_le32(a, v)
#define arch_in_be32_relax(a)     arch_in_be32(a)
#define arch_out_be32_relax(a, v) arch_out_be32(a, v)
#define arch_in_le64_relax(a)     arch_in_le64(a)
#define arch_out_le64_relax(a, v) arch_out_le64(a, v)
#define arch_in_be64_relax(a)     arch_in_be64(a)
#define arch_out_be64_relax(a, v) arch_out_be64(a, v)

#endif
