/**
 * Copyright (c) 2018 Anup Patel.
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
 * @brief CPU I/O 与内存读写函数的头文件
 *
 * @details 提供原始访存、I/O 端口访问（RISC-V 上映射为内存访问）、大小端
 *          转换以及带/不带 I/O 屏障的内存访问原语。
 */
#ifndef _ARCH_IO_H__
#define _ARCH_IO_H__

#include <arch_barrier.h>
#include <vmm_types.h>

/**
 * @brief 按字节反转 64 位数据
 *
 * @param v 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint64_t rev64(uint64_t v)
{
    return ((v & 0x00000000000000FFULL) << 56) | ((v & 0x000000000000FF00ULL) << 40) | ((v & 0x0000000000FF0000ULL) << 24) |
           ((v & 0x00000000FF000000ULL) << 8) | ((v & 0x000000FF00000000ULL) >> 8) | ((v & 0x0000FF0000000000ULL) >> 24) |
           ((v & 0x00FF000000000000ULL) >> 40) | ((v & 0xFF00000000000000ULL) >> 56);
}

/**
 * @brief 按字节反转 32 位数据
 *
 * @param v 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint32_t rev32(uint32_t v)
{
    return ((v & 0x000000FFU) << 24) | ((v & 0x0000FF00U) << 8) | ((v & 0x00FF0000U) >> 8) | ((v & 0xFF000000U) >> 24);
}

/**
 * @brief 按字节反转 16 位数据
 *
 * @param v 待反转的数据
 * @return 字节序反转后的数据
 */
static inline uint16_t rev16(uint16_t v)
{
    return ((v & 0x00FFU) << 8) | ((v & 0xFF00U) >> 8);
}

/* 通用 I/O 读写：执行本机字节序的访问。 */
/**
 * @brief 向指定地址写入 8 位数据
 *
 * @param addr 目标地址
 * @param val 要写入的数据
 */
static inline void __raw_write8(volatile void *addr, uint8_t val)
{
    asm volatile("sb %0, 0(%1)" : : "r"(val), "r"(addr));
}

/**
 * @brief 向指定地址写入 16 位数据
 *
 * @param addr 目标地址
 * @param val 要写入的数据
 */
static inline void __raw_write16(volatile void *addr, uint16_t val)
{
    asm volatile("sh %0, 0(%1)" : : "r"(val), "r"(addr));
}

/**
 * @brief 向指定地址写入 32 位数据
 *
 * @param addr 目标地址
 * @param val 要写入的数据
 */
static inline void __raw_write32(volatile void *addr, uint32_t val)
{
    asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(addr));
}

/**
 * @brief 向指定地址写入 64 位数据
 *
 * @param addr 目标地址
 * @param val 要写入的数据
 */
static inline void __raw_write64(volatile void *addr, uint64_t val)
{
    asm volatile("sd %0, 0(%1)" : : "r"(val), "r"(addr));
}

/**
 * @brief 从指定地址读取 8 位数据
 *
 * @param addr 源地址
 * @return 读到的数据
 */
static inline uint8_t __raw_read8(const volatile void *addr)
{
    uint8_t val;

    asm volatile("lb %0, 0(%1)" : "=r"(val) : "r"(addr));
    return val;
}

/**
 * @brief 从指定地址读取 16 位数据
 *
 * @param addr 源地址
 * @return 读到的数据
 */
static inline uint16_t __raw_read16(const volatile void *addr)
{
    uint16_t val;

    asm volatile("lh %0, 0(%1)" : "=r"(val) : "r"(addr));
    return val;
}

/**
 * @brief 从指定地址读取 32 位数据
 *
 * @param addr 源地址
 * @return 读到的数据
 */
static inline uint32_t __raw_read32(const volatile void *addr)
{
    uint32_t val;

    asm volatile("lw %0, 0(%1)" : "=r"(val) : "r"(addr));
    return val;
}

/**
 * @brief 从指定地址读取 64 位数据
 *
 * @param addr 源地址
 * @return 读到的数据
 */
static inline uint64_t __raw_read64(const volatile void *addr)
{
    uint64_t val;

    asm volatile("ld %0, 0(%1)" : "=r"(val) : "r"(addr));
    return val;
}

/** @name I/O 访问前后的屏障原语
 *
 * relaxed 版本（rbr/rar/rbw/raw）为空操作，非 relaxed 版本使用 fence 指令。
 * @{
 */
/** @brief 读操作前的屏障（relaxed，空操作） */
#define __io_rbr()                                                                                                                                   \
    do {                                                                                                                                             \
    } while (0)
/** @brief 读操作后的屏障（relaxed，空操作） */
#define __io_rar()                                                                                                                                   \
    do {                                                                                                                                             \
    } while (0)
/** @brief 写操作前的屏障（relaxed，空操作） */
#define __io_rbw()                                                                                                                                   \
    do {                                                                                                                                             \
    } while (0)
/** @brief 写操作后的屏障（relaxed，空操作） */
#define __io_raw()                                                                                                                                   \
    do {                                                                                                                                             \
    } while (0)

/** @brief 读操作前的屏障 */
#define __io_br()                                                                                                                                    \
    do {                                                                                                                                             \
    } while (0)
/** @brief 读操作后的屏障：保证后续指令能看到本次读取的结果 */
#define __io_ar() __asm__ __volatile__("fence i,r" : : : "memory");
/** @brief 写操作前的屏障：保证之前的写入先于后续写入可见 */
#define __io_bw() __asm__ __volatile__("fence w,o" : : : "memory");
/** @brief 写操作后的屏障（空操作） */
#define __io_aw()                                                                                                                                    \
    do {                                                                                                                                             \
    } while (0)
/** @} */

/*
 * 字节序原语
 * ------------------------
 */
/** @name 大小端转换原语
 * @{
 */
/** @brief 把 CPU 字节序的 16 位值转换为小端（RISC-V 为小端，无需转换） */
#define arch_cpu_to_le16(v) (v)

/** @brief 把小端的 16 位值转换为 CPU 字节序（RISC-V 为小端，无需转换） */
#define arch_le16_to_cpu(v) (v)

/** @brief 把 CPU 字节序的 16 位值转换为大端 */
#define arch_cpu_to_be16(v) rev16(v)

/** @brief 把大端的 16 位值转换为 CPU 字节序 */
#define arch_be16_to_cpu(v) rev16(v)

/** @brief 把 CPU 字节序的 32 位值转换为小端（无需转换） */
#define arch_cpu_to_le32(v) (v)

/** @brief 把小端的 32 位值转换为 CPU 字节序（无需转换） */
#define arch_le32_to_cpu(v) (v)

/** @brief 把 CPU 字节序的 32 位值转换为大端 */
#define arch_cpu_to_be32(v) rev32(v)

/** @brief 把大端的 32 位值转换为 CPU 字节序 */
#define arch_be32_to_cpu(v) rev32(v)

/** @brief 把 CPU 字节序的 64 位值转换为小端（无需转换） */
#define arch_cpu_to_le64(v) (v)

/** @brief 把小端的 64 位值转换为 CPU 字节序（无需转换） */
#define arch_le64_to_cpu(v) (v)

/** @brief 把 CPU 字节序的 64 位值转换为大端 */
#define arch_cpu_to_be64(v) rev64(v)

/** @brief 把大端的 64 位值转换为 CPU 字节序 */
#define arch_be64_to_cpu(v) rev64(v)
/** @} */

/**
 * @brief 把 I/O 端口地址转换为可访问的内存地址
 *
 * @param p I/O 端口地址
 * @return 转换后的内存指针
 */
#define __io(p)             ((void *)(p))

/*
 * I/O 端口访问原语
 * -------------------------
 *
 * RISC-V 没有专门的 I/O 访问指令，所有 I/O 都是内存映射的。注意这些
 * 宏只执行小端访问：对 RISC-V 而言，I/O 端口读写即对内存地址的读写，
 * 并假定所有 I/O 端口读写都是小端格式。
 */
/**
 * @brief 向 8 位 I/O 端口写入数据
 *
 * @param v 要写入的数据
 * @param p I/O 端口地址
 */
#define arch_outb(v, p)                                                                                                                              \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write8(__io(p), v);                                                                                                                    \
        __io_aw();                                                                                                                                   \
    }
/**
 * @brief 向 16 位 I/O 端口写入数据
 *
 * @param v 要写入的数据
 * @param p I/O 端口地址
 */
#define arch_outw(v, p)                                                                                                                              \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write16(__io(p), v);                                                                                                                   \
        __io_aw();                                                                                                                                   \
    }
/**
 * @brief 向 32 位 I/O 端口写入数据
 *
 * @param v 要写入的数据
 * @param p I/O 端口地址
 */
#define arch_outl(v, p)                                                                                                                              \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write32(__io(p), v);                                                                                                                   \
        __io_aw();                                                                                                                                   \
    }
/**
 * @brief 从 8 位 I/O 端口读取数据
 *
 * @param p I/O 端口地址
 * @return 读到的数据
 */
#define arch_inb(p)                                                                                                                                  \
    ({                                                                                                                                               \
        uint8_t v;                                                                                                                                   \
        __io_br();                                                                                                                                   \
        v = __raw_read8(__io(p));                                                                                                                    \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/**
 * @brief 从 16 位 I/O 端口读取数据
 *
 * @param p I/O 端口地址
 * @return 读到的数据
 */
#define arch_inw(p)                                                                                                                                  \
    ({                                                                                                                                               \
        uint16_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read16(__io(p));                                                                                                                   \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/**
 * @brief 从 32 位 I/O 端口读取数据
 *
 * @param p I/O 端口地址
 * @return 读到的数据
 */
#define arch_inl(p)                                                                                                                                  \
    ({                                                                                                                                               \
        uint32_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read32(__io(p));                                                                                                                   \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })

/** @name 不插入额外屏障的 I/O 端口访问宏
 * @{
 */
/** @brief 向 8 位 I/O 端口写入数据 */
#define arch_outb_p(v, p) arch_outb((v), (p))
/** @brief 向 16 位 I/O 端口写入数据 */
#define arch_outw_p(v, p) arch_outw((v), (p))
/** @brief 向 32 位 I/O 端口写入数据 */
#define arch_outl_p(v, p) arch_outl((v), (p))
/** @brief 从 8 位 I/O 端口读取数据 */
#define arch_inb_p(p)     arch_inb((p))
/** @brief 从 16 位 I/O 端口读取数据 */
#define arch_inw_p(p)     arch_inw((p))
/** @brief 从 32 位 I/O 端口读取数据 */
#define arch_inl_p(p)     arch_inl((p))

/** @} */

/**
 * @brief 从 I/O 端口连续读取若干个 8 位数据
 *
 * @param p I/O 端口地址
 * @param b 接收缓冲区
 * @param c 要读取的字节数
 */
static inline void arch_insb(uint64_t p, void *b, int c)
{
    if (c != 0) {
        uint8_t *buf = b;

        do {
            uint8_t x = arch_inb(p);
            *buf++    = x;
        } while ((--c) != 0);
    }
}

/**
 * @brief 从 I/O 端口连续读取若干个 16 位数据
 *
 * @param p I/O 端口地址
 * @param b 接收缓冲区
 * @param c 要读取的 16 位单元个数
 */
static inline void arch_insw(uint64_t p, void *b, int c)
{
    if (c != 0) {
        uint16_t *buf = b;

        do {
            uint16_t x = arch_inw(p);
            *buf++     = x;
        } while ((--c) != 0);
    }
}

/**
 * @brief 从 I/O 端口连续读取若干个 32 位数据
 *
 * @param p I/O 端口地址
 * @param b 接收缓冲区
 * @param c 要读取的 32 位单元个数
 */
static inline void arch_insl(uint64_t p, void *b, int c)
{
    if (c != 0) {
        uint32_t *buf = b;

        do {
            uint32_t x = arch_inl(p);
            *buf++     = x;
        } while ((--c) != 0);
    }
}

/**
 * @brief 向 I/O 端口连续写出若干个 8 位数据
 *
 * @param p I/O 端口地址
 * @param b 发送缓冲区
 * @param c 要写出的字节数
 */
static inline void arch_outsb(uint64_t p, const void *b, int c)
{
    if (c != 0) {
        const uint8_t *buf = b;

        do {
            arch_outb(*buf++, p);
        } while ((--c) != 0);
    }
}

/**
 * @brief 向 I/O 端口连续写出若干个 16 位数据
 *
 * @param p I/O 端口地址
 * @param b 发送缓冲区
 * @param c 要写出的 16 位单元个数
 */
static inline void arch_outsw(uint64_t p, const void *b, int c)
{
    if (c != 0) {
        const uint16_t *buf = b;

        do {
            arch_outw(*buf++, p);
        } while ((--c) != 0);
    }
}

/**
 * @brief 向 I/O 端口连续写出若干个 32 位数据
 *
 * @param p I/O 端口地址
 * @param b 发送缓冲区
 * @param c 要写出的 32 位单元个数
 */
static inline void arch_outsl(uint64_t p, const void *b, int c)
{
    if (c != 0) {
        const uint32_t *buf = b;

        do {
            arch_outl(*buf++, p);
        } while ((--c) != 0);
    }
}

/*
 * 内存访问原语
 * ------------------------
 */
/** @name 带 I/O 屏障的内存访问原语
 * @{
 */
/** @brief 读取 8 位数据 */
#define arch_in_8(a)                                                                                                                                 \
    ({                                                                                                                                               \
        uint8_t v;                                                                                                                                   \
        __io_br();                                                                                                                                   \
        v = __raw_read8(a);                                                                                                                          \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/** @brief 写出 8 位数据 */
#define arch_out_8(a, v)                                                                                                                             \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write8(a, v);                                                                                                                          \
        __io_aw();                                                                                                                                   \
    }
/** @brief 读取小端 16 位数据 */
#define arch_in_le16(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint16_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read16(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 16 位数据 */
#define arch_out_le16(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write16(a, v);                                                                                                                         \
        __io_aw();                                                                                                                                   \
    }
/** @brief 读取大端 16 位数据 */
#define arch_in_be16(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint16_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read16(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        rev16(v);                                                                                                                                    \
    })
/** @brief 写出大端 16 位数据 */
#define arch_out_be16(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write16(a, (rev16(v)));                                                                                                                \
    }
/** @brief 读取小端 32 位数据 */
#define arch_in_le32(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint32_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read32(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 32 位数据 */
#define arch_out_le32(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write32(a, v);                                                                                                                         \
        __io_aw();                                                                                                                                   \
    }
/** @brief 读取大端 32 位数据 */
#define arch_in_be32(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint32_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read32(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        rev32(v);                                                                                                                                    \
    })
/** @brief 写出大端 32 位数据 */
#define arch_out_be32(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write32(a, rev32(v));                                                                                                                  \
    }
/** @brief 读取小端 64 位数据 */
#define arch_in_le64(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint64_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read64(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 64 位数据 */
#define arch_out_le64(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write64(a, v);                                                                                                                         \
        __io_aw();                                                                                                                                   \
    }
/** @brief 读取大端 64 位数据 */
#define arch_in_be64(a)                                                                                                                              \
    ({                                                                                                                                               \
        uint64_t v;                                                                                                                                  \
        __io_br();                                                                                                                                   \
        v = __raw_read64(a);                                                                                                                         \
        __io_ar();                                                                                                                                   \
        rev64(v);                                                                                                                                    \
    })
/** @brief 写出大端 64 位数据 */
#define arch_out_be64(a, v)                                                                                                                          \
    {                                                                                                                                                \
        __io_bw();                                                                                                                                   \
        __raw_write64(a, rev64(v));                                                                                                                  \
        __io_aw();                                                                                                                                   \
    }
/** @} */

/** @name relaxed（不插入 I/O 屏障）的内存访问原语
 * @{
 */
/** @brief 读取 8 位数据 */
#define arch_in_8_relax(a)                                                                                                                           \
    ({                                                                                                                                               \
        uint8_t v;                                                                                                                                   \
        __io_rbr();                                                                                                                                  \
        v = __raw_read8(a);                                                                                                                          \
        __io_rar();                                                                                                                                  \
        v;                                                                                                                                           \
    })
/** @brief 写出 8 位数据 */
#define arch_out_8_relax(a, v)                                                                                                                       \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write8(a, v);                                                                                                                          \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取小端 16 位数据 */
#define arch_in_le16_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint16_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read16(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 16 位数据 */
#define arch_out_le16_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write16(a, v);                                                                                                                         \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取大端 16 位数据 */
#define arch_in_be16_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint16_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read16(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        rev16(v);                                                                                                                                    \
    })
/** @brief 写出大端 16 位数据 */
#define arch_out_be16_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write16(a, (rev16(v)));                                                                                                                \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取小端 32 位数据 */
#define arch_in_le32_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint32_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read32(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 32 位数据 */
#define arch_out_le32_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write32(a, v);                                                                                                                         \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取大端 32 位数据 */
#define arch_in_be32_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint32_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read32(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        rev32(v);                                                                                                                                    \
    })
/** @brief 写出大端 32 位数据 */
#define arch_out_be32_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write32(a, rev32(v));                                                                                                                  \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取小端 64 位数据 */
#define arch_in_le64_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint64_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read64(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        v;                                                                                                                                           \
    })
/** @brief 写出小端 64 位数据 */
#define arch_out_le64_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write64(a, v);                                                                                                                         \
        __io_raw();                                                                                                                                  \
    }
/** @brief 读取大端 64 位数据 */
#define arch_in_be64_relax(a)                                                                                                                        \
    ({                                                                                                                                               \
        uint64_t v;                                                                                                                                  \
        __io_rbr();                                                                                                                                  \
        v = __raw_read64(a);                                                                                                                         \
        __io_rar();                                                                                                                                  \
        rev64(v);                                                                                                                                    \
    })
/** @brief 写出大端 64 位数据 */
#define arch_out_be64_relax(a, v)                                                                                                                    \
    {                                                                                                                                                \
        __io_rbw();                                                                                                                                  \
        __raw_write64(a, rev64(v));                                                                                                                  \
        __io_raw();                                                                                                                                  \
    }
/** @} */

#endif
