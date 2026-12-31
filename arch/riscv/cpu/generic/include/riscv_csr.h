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
 * @file riscv_csr.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief C 与汇编代码共用的 CSR 访问宏
 *
 * @details 以 GNU 语句表达式封装 csrrw/csrrs/csrrc 等指令，用于读写
 *          控制状态寄存器（CSR）；每个宏都带有 "memory" 破坏描述，
 *          防止编译器跨越 CSR 访问重排内存操作。
 *
 * 本文件大部分内容改编自 Linux 4.x 或更高版本：
 * arch/riscv/include/asm/csr.h
 *
 * Copyright (C) 2015 Regents of the University of California
 *
 * 原始代码以 GPL 许可证发布。
 */
#ifndef __RISCV_CSR_H__
#define __RISCV_CSR_H__

#include <riscv_asm.h>
#include <riscv_encoding.h>

#ifndef __ASSEMBLY__

/**
 * @brief 交换 CSR 内容：写入 val 并返回寄存器原值
 *
 * @param csr 目标 CSR 编号
 * @param val 要写入的值
 * @return 交换前 CSR 的旧值
 */
#define csr_swap(csr, val)                                                                                                                           \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrrw %0, " __ASM_STR(csr) ", %1" : "=r"(__v) : "rK"(__v) : "memory");                                                 \
        __v;                                                                                                                                         \
    })

/**
 * @brief 读取 CSR 的值
 *
 * @param csr 目标 CSR 编号
 * @return CSR 的当前值
 */
#define csr_read(csr)                                                                                                                                \
    ({                                                                                                                                               \
        register uint64_t __v;                                                                                                                       \
        __asm__ __volatile__("csrr %0, " __ASM_STR(csr) : "=r"(__v) : : "memory");                                                                   \
        __v;                                                                                                                                         \
    })

/**
 * @brief 向 CSR 写入新值
 *
 * @param csr 目标 CSR 编号
 * @param val 要写入的值
 */
#define csr_write(csr, val)                                                                                                                          \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrw " __ASM_STR(csr) ", %0" : : "rK"(__v) : "memory");                                                                \
    })

/**
 * @brief 置位 CSR 中由 val 指定的位，并返回置位前的原值
 *
 * @param csr 目标 CSR 编号
 * @param val 需要置位的位掩码
 * @return 置位前 CSR 的旧值
 */
#define csr_read_set(csr, val)                                                                                                                       \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrrs %0, " __ASM_STR(csr) ", %1" : "=r"(__v) : "rK"(__v) : "memory");                                                 \
        __v;                                                                                                                                         \
    })

/**
 * @brief 置位 CSR 中由 val 指定的位
 *
 * @param csr 目标 CSR 编号
 * @param val 需要置位的位掩码
 */
#define csr_set(csr, val)                                                                                                                            \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrs " __ASM_STR(csr) ", %0" : : "rK"(__v) : "memory");                                                                \
    })

/**
 * @brief 清除 CSR 中由 val 指定的位，并返回清除前的原值
 *
 * @param csr 目标 CSR 编号
 * @param val 需要清除的位掩码
 * @return 清除前 CSR 的旧值
 */
#define csr_read_clear(csr, val)                                                                                                                     \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrrc %0, " __ASM_STR(csr) ", %1" : "=r"(__v) : "rK"(__v) : "memory");                                                 \
        __v;                                                                                                                                         \
    })

/**
 * @brief 清除 CSR 中由 val 指定的位
 *
 * @param csr 目标 CSR 编号
 * @param val 需要清除的位掩码
 */
#define csr_clear(csr, val)                                                                                                                          \
    ({                                                                                                                                               \
        uint64_t __v = (uint64_t)(val);                                                                                                              \
        __asm__ __volatile__("csrc " __ASM_STR(csr) ", %0" : : "rK"(__v) : "memory");                                                                \
    })

#endif /* __ASSEMBLY__ */

#endif
