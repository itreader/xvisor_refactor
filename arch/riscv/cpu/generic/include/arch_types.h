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
 * @file arch_types.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief typedef 相关的公共头文件
 *
 * @details 定义架构无关代码所依赖的定长整数、size_t、虚拟/物理地址、
 *          原子变量与自旋锁/读写锁等基础类型，并按 XLEN 选择宽度与
 *          printf 格式串前缀。
 */
#ifndef _ARCH_TYPES_H__
#define _ARCH_TYPES_H__

/** @name 定长整数类型
 * @{
 */
typedef char           int8_t;
typedef short          int16_t;
typedef int            int32_t;
typedef unsigned char  uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int   uint32_t;
#ifndef CONFIG_64BIT
typedef long long          int64_t;
typedef unsigned long long uint64_t;
#else
typedef long          int64_t;
typedef unsigned long uint64_t;
#endif
/** @} */

/** @brief 布尔类型（0 为假，非 0 为真） */
typedef uint32_t bool;
/*
 * 多数 32 位架构使用 "uint32_t" 作为 size_t，
 * 所有 64 位架构使用 "uint64_t" 作为 size_t。
 */
#ifndef CONFIG_64BIT
typedef int        size_t;
typedef signed int ssize_t;
#else
typedef long        size_t;
typedef signed long ssize_t;
#endif
/** @brief 文件偏移类型 */
typedef signed int       off_t;
/** @brief 大文件偏移类型 */
typedef signed long long loff_t;

/** @brief 64 位有符号时间类型 */
typedef int64_t  time64_t;
/** @brief 64 位无符号时间类型 */
typedef uint64_t timeu64_t;

/** @brief 与架构字长（XLEN）等宽的 unsigned long */
typedef unsigned long ulong;

#ifdef CONFIG_64BIT
#if __riscv_xlen != 64
#error "Need 64bit toolchain for 64bit system"
#endif

/** @name 架构相关类型
 * @{
 */
/** @brief 中断标志类型 */
typedef uint32_t irq_flags_t;
/** @brief 虚拟地址类型 */
typedef uint64_t virtual_addr_t;
/** @brief 虚拟地址范围大小类型 */
typedef uint64_t virtual_size_t;
/** @brief 物理地址类型 */
typedef uint64_t physical_addr_t;
/** @brief 物理地址范围大小类型 */
typedef uint64_t physical_size_t;
/** @} */

/** @name printf 格式串前缀（RV64）
 * @{
 */
#define __ARCH_PRIADDR_PREFIX   "l"
#define __ARCH_PRIADDR_DIGITS   "16"
#define __ARCH_PRISIZE_PREFIX   "l"
#define __ARCH_PRIPADDR_PREFIX  "l"
#define __ARCH_PRIPADDR_DIGITS  "16"
#define __ARCH_PRIPSIZE_PREFIX  "l"
#define __ARCH_PRI64_PREFIX     "l"
/** @} */

/** @name 架构字长（bit）
 * @{
 */
#define ARCH_BITS_PER_LONG      64
#define ARCH_BITS_PER_LONG_LONG 64
/** @} */

#else /* assume 32bit system */
#if __riscv_xlen != 32
#error "Need 32bit toolchain for 32bit system"
#endif

/** @name 架构相关类型
 * @{
 */
/** @brief 中断标志类型 */
typedef uint32_t irq_flags_t;
/** @brief 虚拟地址类型 */
typedef uint64_t virtual_addr_t;
/** @brief 虚拟地址范围大小类型 */
typedef uint64_t virtual_size_t;
/** @brief 物理地址类型 */
typedef uint64_t physical_addr_t;
/** @brief 物理地址范围大小类型 */
typedef uint64_t physical_size_t;
/** @} */

/** @name printf 格式串前缀（RV32）
 * @{
 */
#define __ARCH_PRIADDR_PREFIX   "l"
#define __ARCH_PRIADDR_DIGITS   "8"
#define __ARCH_PRISIZE_PREFIX   "l"
#define __ARCH_PRIPADDR_PREFIX  "l"
#define __ARCH_PRIPADDR_DIGITS  "8"
#define __ARCH_PRIPSIZE_PREFIX  "l"
#define __ARCH_PRI64_PREFIX     "ll"
/** @} */

/** @name 架构字长（bit）
 * @{
 */
#define ARCH_BITS_PER_LONG      32
#define ARCH_BITS_PER_LONG_LONG 64
/** @} */
#endif

/** @brief 32 位原子变量 */
typedef struct {
    /** 原子计数值 */
    volatile long counter;
} atomic_t;

/** @brief 64 位原子变量 */
typedef struct {
    /** 原子计数值 */
    volatile long long counter;
} atomic64_t;

/** @brief 架构自旋锁 */
typedef struct {
    /** 锁字，取值见 __ARCH_SPIN_UNLOCKED */
    volatile long lock;
} arch_spinlock_t;

/**
 * @brief 初始化 32 位原子变量
 *
 * @param _lptr 指向原子变量的指针
 * @param val 初始值
 */
#define ARCH_ATOMIC_INIT(_lptr, val) (_lptr)->counter = (val)

/** @brief 32 位原子变量的静态初始化器 */
#define ARCH_ATOMIC_INITIALIZER(val)                                                                                                                 \
    {                                                                                                                                                \
        .counter = (val),                                                                                                                            \
    }

/**
 * @brief 初始化 64 位原子变量
 *
 * @param _lptr 指向原子变量的指针
 * @param val 初始值
 */
#define ARCH_ATOMIC64_INIT(_lptr, val) (_lptr)->counter = (val)

/** @brief 64 位原子变量的静态初始化器 */
#define ARCH_ATOMIC64_INITIALIZER(val)                                                                                                               \
    {                                                                                                                                                \
        .counter = (val),                                                                                                                            \
    }

/** @brief 自旋锁的未加锁状态值 */
#define __ARCH_SPIN_UNLOCKED       0

/* FIXME: 此处需要内存屏障。 */
/**
 * @brief 初始化架构自旋锁
 *
 * @param _lptr 指向自旋锁的指针
 */
#define ARCH_SPIN_LOCK_INIT(_lptr) (_lptr)->lock = __ARCH_SPIN_UNLOCKED

/** @brief 架构自旋锁的静态初始化器 */
#define ARCH_SPIN_LOCK_INITIALIZER                                                                                                                   \
    {                                                                                                                                                \
        .lock = __ARCH_SPIN_UNLOCKED,                                                                                                                \
    }

/** @brief 架构读写锁 */
typedef struct {
    /** 锁字，取值为 __ARCH_RW_LOCKED 或 __ARCH_RW_UNLOCKED */
    volatile long lock;
} arch_rwlock_t;

/** @brief 读写锁被写者独占时的锁字取值 */
#define __ARCH_RW_LOCKED         -1
/** @brief 读写锁未被占用时的锁字取值 */
#define __ARCH_RW_UNLOCKED       0

/* FIXME: 此处需要内存屏障。 */
/**
 * @brief 初始化架构读写锁
 *
 * @param _lptr 指向读写锁的指针
 */
#define ARCH_RW_LOCK_INIT(_lptr) (_lptr)->lock = __ARCH_RW_UNLOCKED

/** @brief 架构读写锁的静态初始化器 */
#define ARCH_RW_LOCK_INITIALIZER                                                                                                                     \
    {                                                                                                                                                \
        .lock = __ARCH_RW_UNLOCKED,                                                                                                                  \
    }

#endif /* _ARCH_TYPES_H__ */
