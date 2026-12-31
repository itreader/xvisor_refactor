/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file vmm_host_io.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 主机 I/O 端口与内存映射访问接口
 *
 * @details 封装各架构的 I/O 端口访问原语和内存映射读写原语，并提供大小端
 *          转换辅助宏。x86 使用 in/out 指令访问 16 位端口空间；ARM 和
 *          RISC-V 没有独立的 I/O 指令，端口号直接作为内存映射地址使用，
 *          因此端口参数统一使用 uint64_t 传递。内存访问的 addr 为宿主
 *          虚拟地址，访问宽度由函数名后缀（b/w/l/q）给出。
 */

#ifndef __VMM_HOST_IO_H_
#define __VMM_HOST_IO_H_

#include <arch_io.h>
#include <vmm_types.h>

/**
 * @brief I/O 端口空间的默认上限
 *
 * 架构未定义 ARCH_IO_SPACE_LIMIT 时使用 16 位端口空间（0xffff），
 * 供 vmm_resource 等模块登记 I/O 资源范围。
 */
#ifndef ARCH_IO_SPACE_LIMIT
#define ARCH_IO_SPACE_LIMIT 0xffff
#endif

/** @name 大小端转换辅助宏
 *
 * 在 CPU 字节序与指定字节序之间转换，具体实现由 arch_io.h 提供。
 * @{
 */
#define vmm_cpu_to_le16(data) arch_cpu_to_le16(data) /**< CPU 字节序转小端 16 位 */

#define vmm_le16_to_cpu(data) arch_le16_to_cpu(data) /**< 小端 16 位转 CPU 字节序 */

#define vmm_cpu_to_be16(data) arch_cpu_to_be16(data) /**< CPU 字节序转大端 16 位 */

#define vmm_be16_to_cpu(data) arch_be16_to_cpu(data) /**< 大端 16 位转 CPU 字节序 */

#define vmm_cpu_to_le32(data) arch_cpu_to_le32(data) /**< CPU 字节序转小端 32 位 */

#define vmm_le32_to_cpu(data) arch_le32_to_cpu(data) /**< 小端 32 位转 CPU 字节序 */

#define vmm_cpu_to_be32(data) arch_cpu_to_be32(data) /**< CPU 字节序转大端 32 位 */

#define vmm_be32_to_cpu(data) arch_be32_to_cpu(data) /**< 大端 32 位转 CPU 字节序 */

#define vmm_cpu_to_le64(data) arch_cpu_to_le64(data) /**< CPU 字节序转小端 64 位 */

#define vmm_le64_to_cpu(data) arch_le64_to_cpu(data) /**< 小端 64 位转 CPU 字节序 */

#define vmm_cpu_to_be64(data) arch_cpu_to_be64(data) /**< CPU 字节序转大端 64 位 */

#define vmm_be64_to_cpu(data) arch_be64_to_cpu(data) /**< 大端 64 位转 CPU 字节序 */

/** @brief 按 long 的宽度进行小端转换（32 位 long 使用 32 位版本） */
#if ARCH_BITS_PER_LONG == 32
#define vmm_cpu_to_le_long(__val) vmm_cpu_to_le32(__val)
#define vmm_le_long_to_cpu(__val) vmm_le32_to_cpu(__val)
#else
#define vmm_cpu_to_le_long(__val) vmm_cpu_to_le64(__val)
#define vmm_le_long_to_cpu(__val) vmm_le64_to_cpu(__val)
#endif
/** @} */

/** @name I/O 端口访问
 *
 * 端口号以 uint64_t 传递：x86 上实际使用低 16 位（ARCH_IO_SPACE_LIMIT
 * 默认 0xffff），ARM/RISC-V 上直接作为内存映射地址使用。多字节端口访问
 * 按小端序进行，访问顺序由各架构的 arch_io 实现保证。
 * @{
 */
/**
 * @brief 从 I/O 端口读取 8 位数据
 *
 * @param port I/O 端口号
 * @return 读到的 8 位数据
 */
static inline uint8_t vmm_inb(uint64_t port)
{
    return arch_inb(port);
}

/**
 * @brief 从 I/O 端口读取 16 位数据
 *
 * @param port I/O 端口号
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_inw(uint64_t port)
{
    return arch_inw(port);
}

/**
 * @brief 从 I/O 端口读取 32 位数据
 *
 * @param port I/O 端口号
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_inl(uint64_t port)
{
    return arch_inl(port);
}

/**
 * @brief 向 I/O 端口写入 8 位数据
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outb(uint8_t value, uint64_t port)
{
    arch_outb(value, port);
}

/**
 * @brief 向 I/O 端口写入 16 位数据
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outw(uint16_t value, uint64_t port)
{
    arch_outw(value, port);
}

/**
 * @brief 向 I/O 端口写入 32 位数据
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outl(uint32_t value, uint64_t port)
{
    arch_outl(value, port);
}

/** @} */

/** @name 带端口延迟的 I/O 端口访问
 *
 * 访问语义与上一组相同。x86 上在访问后执行 slow_down_io() 以等待慢速
 * 设备；ARM/RISC-V 上没有额外的端口延迟，与不带 _p 的版本等价。
 * @{
 */
/**
 * @brief 从 I/O 端口读取 8 位数据（带端口延迟）
 *
 * @param port I/O 端口号
 * @return 读到的 8 位数据
 */
static inline uint8_t vmm_inb_p(uint64_t port)
{
    return arch_inb_p(port);
}

/**
 * @brief 从 I/O 端口读取 16 位数据（带端口延迟）
 *
 * @param port I/O 端口号
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_inw_p(uint64_t port)
{
    return arch_inw_p(port);
}

/**
 * @brief 从 I/O 端口读取 32 位数据（带端口延迟）
 *
 * @param port I/O 端口号
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_inl_p(uint64_t port)
{
    return arch_inl_p(port);
}

/**
 * @brief 向 I/O 端口写入 8 位数据（带端口延迟）
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outb_p(uint8_t value, uint64_t port)
{
    arch_outb_p(value, port);
}

/**
 * @brief 向 I/O 端口写入 16 位数据（带端口延迟）
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outw_p(uint16_t value, uint64_t port)
{
    arch_outw_p(value, port);
}

/**
 * @brief 向 I/O 端口写入 32 位数据（带端口延迟）
 *
 * @param value 要写入的数据
 * @param port I/O 端口号
 */
static inline void vmm_outl_p(uint32_t value, uint64_t port)
{
    arch_outl_p(value, port);
}

/** @} */

/** @name 块式 I/O 端口访问
 *
 * count 为 8/16/32 位单元的个数，缓冲区必须能容纳 count 个对应宽度的
 * 单元；count 为 0 时不做任何操作，调用者必须保证 count 非负。端口号在
 * 每次单元访问时保持不变，由设备自身负责地址递增。
 * @{
 */
/**
 * @brief 从 I/O 端口连续读取 8 位数据到缓冲区
 *
 * @param port I/O 端口号
 * @param buffer 目标缓冲区（保存 count 个 8 位单元）
 * @param count 读取的 8 位单元个数
 */
static inline void vmm_insb(uint64_t port, void *buffer, int count)
{
    arch_insb(port, buffer, count);
}

/**
 * @brief 从 I/O 端口连续读取 16 位数据到缓冲区
 *
 * @param port I/O 端口号
 * @param buffer 目标缓冲区（保存 count 个 16 位单元）
 * @param count 读取的 16 位单元个数
 */
static inline void vmm_insw(uint64_t port, void *buffer, int count)
{
    arch_insw(port, buffer, count);
}

/**
 * @brief 从 I/O 端口连续读取 32 位数据到缓冲区
 *
 * @param port I/O 端口号
 * @param buffer 目标缓冲区（保存 count 个 32 位单元）
 * @param count 读取的 32 位单元个数
 */
static inline void vmm_insl(uint64_t port, void *buffer, int count)
{
    arch_insl(port, buffer, count);
}

/**
 * @brief 把缓冲区中的 8 位数据连续写入 I/O 端口
 *
 * @param port I/O 端口号
 * @param buffer 源缓冲区（保存 count 个 8 位单元）
 * @param count 写入的 8 位单元个数
 */
static inline void vmm_outsb(uint64_t port, const void *buffer, int count)
{
    arch_outsb(port, buffer, count);
}

/**
 * @brief 把缓冲区中的 16 位数据连续写入 I/O 端口
 *
 * @param port I/O 端口号
 * @param buffer 源缓冲区（保存 count 个 16 位单元）
 * @param count 写入的 16 位单元个数
 */
static inline void vmm_outsw(uint64_t port, const void *buffer, int count)
{
    arch_outsw(port, buffer, count);
}

/**
 * @brief 把缓冲区中的 32 位数据连续写入 I/O 端口
 *
 * @param port I/O 端口号
 * @param buffer 源缓冲区（保存 count 个 32 位单元）
 * @param count 写入的 32 位单元个数
 */
static inline void vmm_outsl(uint64_t port, const void *buffer, int count)
{
    arch_outsl(port, buffer, count);
}

/** @} */

/** @name 内存映射读写（带 I/O 屏障）
 *
 * addr 为宿主虚拟地址，访问宽度由函数名后缀给出；w/l/q 版本按小端序
 * 解释数据，8 位访问无端序差异。读取类函数返回读到的数据，写入类函数
 * 无返回值。
 * @{
 */
/**
 * @brief 从内存地址读取 8 位数据
 *
 * 字节访问，无端序差异。
 *
 * @param addr 宿主虚拟地址
 * @return 读到的 8 位数据
 */
static inline uint8_t vmm_readb(volatile void *addr)
{
    return arch_in_8(addr);
}

/**
 * @brief 向内存地址写入 8 位数据
 *
 * 字节访问，无端序差异。
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址
 */
static inline void vmm_writeb(uint8_t data, volatile void *addr)
{
    arch_out_8(addr, data);
}

/**
 * @brief 从内存地址读取 16 位数据（小端序）
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_readw(volatile void *addr)
{
    return arch_in_le16(addr);
}

/**
 * @brief 向内存地址写入 16 位数据（小端序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 16 位对齐
 */
static inline void vmm_writew(uint16_t data, volatile void *addr)
{
    arch_out_le16(addr, data);
}

/**
 * @brief 从内存地址读取 32 位数据（小端序）
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_readl(volatile void *addr)
{
    return arch_in_le32(addr);
}

/**
 * @brief 向内存地址写入 32 位数据（小端序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 32 位对齐
 */
static inline void vmm_writel(uint32_t data, volatile void *addr)
{
    arch_out_le32(addr, data);
}

/**
 * @brief 从内存地址读取 64 位数据（小端序）
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @return 读到的 64 位数据
 */
static inline uint64_t vmm_readq(volatile void *addr)
{
    return arch_in_le64(addr);
}

/**
 * @brief 向内存地址写入 64 位数据（小端序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 64 位对齐
 */
static inline void vmm_writeq(uint64_t data, volatile void *addr)
{
    arch_out_le64(addr, data);
}

/** @} */

/** @name 块式内存映射读写
 *
 * 对同一地址连续访问 len 次，len 为 8/16/32 位单元的个数；len 为 0 时
 * 不做任何操作，调用者必须保证 len 非负。缓冲区保存 len 个对应宽度的单元。
 * @{
 */
/**
 * @brief 从内存地址连续读取 8 位数据到缓冲区
 *
 * @param addr 宿主虚拟地址
 * @param buffer 目标缓冲区（保存 len 个 8 位单元）
 * @param len 读取的 8 位单元个数
 */
static inline void vmm_readsb(volatile void *addr, void *buffer, int len)
{
    if (len) {
        uint8_t *buf = buffer;

        do {
            uint8_t x = vmm_readb(addr);
            *buf++    = x;
        } while (--len);
    }
}

/**
 * @brief 从内存地址连续读取 16 位数据到缓冲区
 *
 * @param addr 宿主虚拟地址
 * @param buffer 目标缓冲区（保存 len 个 16 位单元）
 * @param len 读取的 16 位单元个数
 */
static inline void vmm_readsw(volatile void *addr, void *buffer, int len)
{
    if (len) {
        uint16_t *buf = buffer;

        do {
            uint16_t x = vmm_readw(addr);
            *buf++     = x;
        } while (--len);
    }
}

/**
 * @brief 从内存地址连续读取 32 位数据到缓冲区
 *
 * @param addr 宿主虚拟地址
 * @param buffer 目标缓冲区（保存 len 个 32 位单元）
 * @param len 读取的 32 位单元个数
 */
static inline void vmm_readsl(volatile void *addr, void *buffer, int len)
{
    if (len) {
        uint32_t *buf = buffer;

        do {
            uint32_t x = vmm_readl(addr);
            *buf++     = x;
        } while (--len);
    }
}

/**
 * @brief 把缓冲区中的 8 位数据连续写入内存地址
 *
 * @param addr 宿主虚拟地址
 * @param buffer 源缓冲区（保存 len 个 8 位单元）
 * @param len 写入的 8 位单元个数
 */
static inline void vmm_writesb(volatile void *addr, const void *buffer, int len)
{
    if (len) {
        const uint8_t *buf = buffer;

        do {
            vmm_writeb(*buf++, addr);
        } while (--len);
    }
}

/**
 * @brief 把缓冲区中的 16 位数据连续写入内存地址
 *
 * @param addr 宿主虚拟地址
 * @param buffer 源缓冲区（保存 len 个 16 位单元）
 * @param len 写入的 16 位单元个数
 */
static inline void vmm_writesw(volatile void *addr, const void *buffer, int len)
{
    if (len) {
        const uint16_t *buf = buffer;

        do {
            vmm_writew(*buf++, addr);
        } while (--len);
    }
}

/**
 * @brief 把缓冲区中的 32 位数据连续写入内存地址
 *
 * @param addr 宿主虚拟地址
 * @param buffer 源缓冲区（保存 len 个 32 位单元）
 * @param len 写入的 32 位单元个数
 */
static inline void vmm_writesl(volatile void *addr, const void *buffer, int len)
{
    if (len) {
        const uint32_t *buf = buffer;

        do {
            vmm_writel(*buf++, addr);
        } while (--len);
    }
}
/** @} */

/** @name 宽松内存序的内存映射读写
 *
 * 与带 I/O 屏障的版本相比不插入读/写屏障，适用于调用者已自行保证访问
 * 顺序的场合。访问宽度和端序约定与对应非 relaxed 版本相同。
 * @{
 */
/**
 * @brief 从内存地址读取 8 位数据（宽松内存序）
 *
 * 字节访问，无端序差异。
 *
 * @param addr 宿主虚拟地址
 * @return 读到的 8 位数据
 */
static inline uint8_t vmm_readb_relaxed(volatile void *addr)
{
    return arch_in_8_relax(addr);
}

/**
 * @brief 向内存地址写入 8 位数据（宽松内存序）
 *
 * 字节访问，无端序差异。
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址
 */
static inline void vmm_writeb_relaxed(uint8_t data, volatile void *addr)
{
    arch_out_8_relax(addr, data);
}

/**
 * @brief 从内存地址读取 16 位数据（小端序、宽松内存序）
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_readw_relaxed(volatile void *addr)
{
    return arch_in_le16_relax(addr);
}

/**
 * @brief 向内存地址写入 16 位数据（小端序、宽松内存序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 16 位对齐
 */
static inline void vmm_writew_relaxed(uint16_t data, volatile void *addr)
{
    arch_out_le16_relax(addr, data);
}

/**
 * @brief 从内存地址读取 32 位数据（小端序、宽松内存序）
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_readl_relaxed(volatile void *addr)
{
    return arch_in_le32_relax(addr);
}

/**
 * @brief 向内存地址写入 32 位数据（小端序、宽松内存序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 32 位对齐
 */
static inline void vmm_writel_relaxed(uint32_t data, volatile void *addr)
{
    arch_out_le32_relax(addr, data);
}

/**
 * @brief 从内存地址读取 64 位数据（小端序、宽松内存序）
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @return 读到的 64 位数据
 */
static inline uint64_t vmm_readq_relaxed(volatile void *addr)
{
    return arch_in_le64_relax(addr);
}

/**
 * @brief 向内存地址写入 64 位数据（小端序、宽松内存序）
 *
 * @param data 要写入的数据
 * @param addr 宿主虚拟地址，须按 64 位对齐
 */
static inline void vmm_writeq_relaxed(uint64_t data, volatile void *addr)
{
    arch_out_le64_relax(addr, data);
}
/** @} */

/** @name 本机字节序的内存访问原语
 *
 * 直接封装 arch_in_xxx 与 arch_out_xxx，参数顺序统一为 (地址, 数据)，与
 * vmm_writeX(data, addr) 系列相反。带 le/be 后缀的接口由架构按对应
 * 端序解释数据，是否实际交换字节由架构实现决定。
 * @{
 */
/**
 * @brief 以本机字节序从内存地址读取 8 位数据
 *
 * @param addr 宿主虚拟地址
 * @return 读到的 8 位数据
 */
static inline uint8_t vmm_in_8(volatile uint8_t *addr)
{
    return arch_in_8(addr);
}

/**
 * @brief 以本机字节序向内存地址写入 8 位数据
 *
 * @param addr 宿主虚拟地址
 * @param data 要写入的数据
 */
static inline void vmm_out_8(volatile uint8_t *addr, uint8_t data)
{
    arch_out_8(addr, data);
}

/**
 * @brief 从内存地址按小端序读取 16 位数据
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_in_le16(volatile uint16_t *addr)
{
    return arch_in_le16(addr);
}

/**
 * @brief 向内存地址按小端序写入 16 位数据
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_le16(volatile uint16_t *addr, uint16_t data)
{
    arch_out_le16(addr, data);
}

/**
 * @brief 从内存地址按大端序读取 16 位数据
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @return 读到的 16 位数据
 */
static inline uint16_t vmm_in_be16(volatile uint16_t *addr)
{
    return arch_in_be16(addr);
}

/**
 * @brief 向内存地址按大端序写入 16 位数据
 *
 * @param addr 宿主虚拟地址，须按 16 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_be16(volatile uint16_t *addr, uint16_t data)
{
    arch_out_be16(addr, data);
}

/**
 * @brief 从内存地址按小端序读取 32 位数据
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_in_le32(volatile uint32_t *addr)
{
    return arch_in_le32(addr);
}

/**
 * @brief 向内存地址按小端序写入 32 位数据
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_le32(volatile uint32_t *addr, uint32_t data)
{
    arch_out_le32(addr, data);
}

/**
 * @brief 从内存地址按大端序读取 32 位数据
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @return 读到的 32 位数据
 */
static inline uint32_t vmm_in_be32(volatile uint32_t *addr)
{
    return arch_in_be32(addr);
}

/**
 * @brief 向内存地址按大端序写入 32 位数据
 *
 * @param addr 宿主虚拟地址，须按 32 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_be32(volatile uint32_t *addr, uint32_t data)
{
    arch_out_be32(addr, data);
}

/**
 * @brief 从内存地址按小端序读取 64 位数据
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @return 读到的 64 位数据
 */
static inline uint64_t vmm_in_le64(volatile uint64_t *addr)
{
    return arch_in_le64(addr);
}

/**
 * @brief 向内存地址按小端序写入 64 位数据
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_le64(volatile uint64_t *addr, uint64_t data)
{
    arch_out_le64(addr, data);
}

/**
 * @brief 从内存地址按大端序读取 64 位数据
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @return 读到的 64 位数据
 */
static inline uint64_t vmm_in_be64(volatile uint64_t *addr)
{
    return arch_in_be64(addr);
}

/**
 * @brief 向内存地址按大端序写入 64 位数据
 *
 * @param addr 宿主虚拟地址，须按 64 位对齐
 * @param data 要写入的数据
 */
static inline void vmm_out_be64(volatile uint64_t *addr, uint64_t data)
{
    arch_out_be64(addr, data);
}
/** @} */

/** @name 位操作辅助宏
 *
 * 对内存映射寄存器执行非原子的读-改-写：先按 type 指定的宽度和端序读出，
 * 修改后再写回。type 是 vmm_in_/vmm_out_ 的访问类型后缀（8、le16、
 * be16、le32、be32）。多处理器并发访问同一寄存器时需由调用者加锁。
 * @{
 */
/** @brief 清除 type 类型寄存器中 clear 指定的位 */
#define vmm_clrbits(type, addr, clear)         vmm_out_##type((addr), vmm_in_##type(addr) & ~(clear))

/** @brief 设置 type 类型寄存器中 set 指定的位 */
#define vmm_setbits(type, addr, set)           vmm_out_##type((addr), vmm_in_##type(addr) | (set))

/** @brief 先清除 clear 指定的位，再设置 set 指定的位 */
#define vmm_clrsetbits(type, addr, clear, set) vmm_out_##type((addr), (vmm_in_##type(addr) & ~(clear)) | (set))

/** @brief 大端 32 位寄存器：清除指定位 */
#define vmm_clrbits_be32(addr, clear)          vmm_clrbits(be32, addr, clear)
/** @brief 大端 32 位寄存器：设置指定位 */
#define vmm_setbits_be32(addr, set)            vmm_setbits(be32, addr, set)
/** @brief 大端 32 位寄存器：先清除再设置指定位 */
#define vmm_clrsetbits_be32(addr, clear, set)  vmm_clrsetbits(be32, addr, clear, set)

/** @brief 小端 32 位寄存器：清除指定位 */
#define vmm_clrbits_le32(addr, clear)          vmm_clrbits(le32, addr, clear)
/** @brief 小端 32 位寄存器：设置指定位 */
#define vmm_setbits_le32(addr, set)            vmm_setbits(le32, addr, set)
/** @brief 小端 32 位寄存器：先清除再设置指定位 */
#define vmm_clrsetbits_le32(addr, clear, set)  vmm_clrsetbits(le32, addr, clear, set)

/** @brief 大端 16 位寄存器：清除指定位 */
#define vmm_clrbits_be16(addr, clear)          vmm_clrbits(be16, addr, clear)
/** @brief 大端 16 位寄存器：设置指定位 */
#define vmm_setbits_be16(addr, set)            vmm_setbits(be16, addr, set)
/** @brief 大端 16 位寄存器：先清除再设置指定位 */
#define vmm_clrsetbits_be16(addr, clear, set)  vmm_clrsetbits(be16, addr, clear, set)

/** @brief 小端 16 位寄存器：清除指定位 */
#define vmm_clrbits_le16(addr, clear)          vmm_clrbits(le16, addr, clear)
/** @brief 小端 16 位寄存器：设置指定位 */
#define vmm_setbits_le16(addr, set)            vmm_setbits(le16, addr, set)
/** @brief 小端 16 位寄存器：先清除再设置指定位 */
#define vmm_clrsetbits_le16(addr, clear, set)  vmm_clrsetbits(le16, addr, clear, set)

/** @brief 8 位寄存器：清除指定位 */
#define vmm_clrbits_8(addr, clear)             vmm_clrbits(8, addr, clear)
/** @brief 8 位寄存器：设置指定位 */
#define vmm_setbits_8(addr, set)               vmm_setbits(8, addr, set)
/** @brief 8 位寄存器：先清除再设置指定位 */
#define vmm_clrsetbits_8(addr, clear, set)     vmm_clrsetbits(8, addr, clear, set)
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











#endif /* __VMM_HOST_IO_H_ */
