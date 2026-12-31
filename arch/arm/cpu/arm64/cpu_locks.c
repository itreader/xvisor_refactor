/**
 * Copyright (c) 2013 Sukanto Ghosh.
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
 * @file cpu_locks.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM64 specific synchronization mechanisms.
 */

#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_smp.h>
#include <vmm_types.h>

/**
 * @brief 检查自旋锁是否处于锁定状态
 *
 * @param lock 自旋锁结构指针
 * @return 已锁定返回 TRUE，未锁定返回 FALSE
 */
bool __lock arch_spin_lock_check(arch_spinlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock == __ARCH_SPIN_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 获取自旋锁（阻塞等待直到锁定成功）
 *
 * 通过独占加载/存储保留指令（ldaxr/stxr）原子地将锁写为当前 CPU 编号，
 * 未获得锁时以 wfe 等待。
 *
 * @param lock 自旋锁结构指针
 */
void __lock arch_spin_lock(arch_spinlock_t *lock)
{
    uint32_t cpu = vmm_smp_processor_id();
    uint64_t tmp;

    __asm__ __volatile__("	sevl\n"
                         "1:	wfe\n"
                         "2:	ldaxr	%w0, %1\n"
                         "	cmp	%w0, %w3\n"
                         "	b.ne	1b\n"
                         "	stxr	%w0, %w2, %1\n"
                         "	cbnz	%w0, 2b\n"
                         : "=&r"(tmp), "+Q"(lock->lock)
                         : "r"(cpu), "r"(__ARCH_SPIN_UNLOCKED)
                         : "cc", "memory");
}

/**
 * @brief 尝试获取自旋锁（不阻塞）
 *
 * @param lock 自旋锁结构指针
 * @return 成功获得锁返回 1，锁已被占用返回 0
 */
int arch_spin_trylock(arch_spinlock_t *lock)
{
    uint32_t cpu = vmm_smp_processor_id();
    uint32_t tmp;

    asm volatile("	ldaxr	%w0, %1\n"
                 "	cmp	%w0, %w3\n"
                 "	b.ne	1f\n"
                 "	stxr	%w0, %w2, %1\n"
                 "	b	2f\n"
                 "1:	mov	%w0, #1\n"
                 "2:\n"
                 : "=&r"(tmp), "+Q"(lock->lock)
                 : "r"(cpu), "r"(__ARCH_SPIN_UNLOCKED)
                 : "cc", "memory");

    if (tmp == 0) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放自旋锁
 *
 * 以释放语义（stlr）将锁写回解锁值。
 *
 * @param lock 自旋锁结构指针
 */
void __lock arch_spin_unlock(arch_spinlock_t *lock)
{
    __asm__ __volatile__("	stlr	%w1, %0\n" : "=Q"(lock->lock) : "r"(__ARCH_SPIN_UNLOCKED) : "memory");
}

/**
 * @brief 检查读写锁的写锁是否处于锁定状态
 *
 * @param lock 读写锁结构指针
 * @return 写锁已锁定返回 TRUE，未锁定返回 FALSE
 */
bool __lock arch_write_lock_check(arch_rwlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock & __ARCH_RW_LOCKED) ? TRUE : FALSE;
}

/*
 * To take a write lock we set bit 31 to 1
 */
/**
 * @brief 获取读写锁的写锁（阻塞等待直到锁定成功）
 *
 * 仅当锁值为 0（无读者且无写者）时以 ldaxr/stxr 原子置位写锁标志。
 *
 * @param lock 读写锁结构指针
 */
void __lock arch_write_lock(arch_rwlock_t *lock)
{
    uint32_t tmp;

    __asm__ __volatile__("	sevl\n"
                         "1:	wfe\n"
                         "2:	ldaxr	%w0, [%1]\n"
                         "	cbnz	%w0, 1b\n"
                         "	stxr	%w0, %w2, [%1]\n"
                         "	cbnz	%w0, 2b\n"
                         : "=&r"(tmp)
                         : "r"(&lock->lock), "r"(__ARCH_RW_LOCKED)
                         : "memory");
}

/**
 * @brief 尝试获取读写锁的写锁（不阻塞）
 *
 * @param lock 读写锁结构指针
 * @return 成功获得写锁返回 1，锁已被占用返回 0
 */
int __lock arch_write_trylock(arch_rwlock_t *lock)
{
    uint32_t tmp;

    asm volatile("	ldaxr	%w0, [%1]\n"
                 "	cbnz	%w0, 1f\n"
                 "	stxr	%w0, %w2, [%1]\n"
                 "1:\n"
                 : "=&r"(tmp)
                 : "r"(&lock->lock), "r"(__ARCH_RW_LOCKED)
                 : "memory");

    if (tmp == 0) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放读写锁的写锁
 *
 * 以释放语义（stlr）将锁值清零。
 *
 * @param lock 读写锁结构指针
 */
void __lock arch_write_unlock(arch_rwlock_t *lock)
{
    asm volatile("	stlr	%w1, [%0]\n" : : "r"(&lock->lock), "r"(0) : "memory");
}

/**
 * @brief 检查读写锁是否处于锁定状态（有读者或写者）
 *
 * @param lock 读写锁结构指针
 * @return 锁被占用返回 TRUE，完全解锁返回 FALSE
 */
bool __lock arch_read_lock_check(arch_rwlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock == __ARCH_RW_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 获取读写锁的读锁（阻塞等待直到加锁成功）
 *
 * 将读者计数原子加 1；若加 1 后写锁标志位（bit 31）被置起则继续等待。
 *
 * @param lock 读写锁结构指针
 */
void __lock arch_read_lock(arch_rwlock_t *lock)
{
    uint32_t tmp, tmp2;

    asm volatile("	sevl\n"
                 "1:	wfe\n"
                 "2:	ldaxr	%w0, [%2]\n"
                 "	add	%w0, %w0, #1\n"
                 "	tbnz	%w0, #31, 1b\n"
                 "	stxr	%w1, %w0, [%2]\n"
                 "	cbnz	%w1, 2b\n"
                 : "=&r"(tmp), "=&r"(tmp2)
                 : "r"(&lock->lock)
                 : "memory");
}

/**
 * @brief 尝试获取读写锁的读锁（不阻塞）
 *
 * @param lock 读写锁结构指针
 * @return 成功获得读锁返回 1，写锁已占用返回 0
 */
int __lock arch_read_trylock(arch_rwlock_t *lock)
{
    uint32_t tmp, tmp2 = 1;

    asm volatile("	ldaxr	%w0, [%2]\n"
                 "	add	%w0, %w0, #1\n"
                 "	tbnz	%w0, #31, 1f\n"
                 "	stxr	%w1, %w0, [%2]\n"
                 "1:\n"
                 : "=&r"(tmp), "+r"(tmp2)
                 : "r"(&lock->lock)
                 : "memory");

    if (tmp2 == 0) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放读写锁的读锁
 *
 * 以独占加载/保留存储循环将读者计数原子减 1。
 *
 * @param lock 读写锁结构指针
 */
void __lock arch_read_unlock(arch_rwlock_t *lock)
{
    uint32_t tmp, tmp2;

    asm volatile("1:	ldxr	%w0, [%2]\n"
                 "	sub	%w0, %w0, #1\n"
                 "	stlxr	%w1, %w0, [%2]\n"
                 "	cbnz	%w1, 1b\n"
                 : "=&r"(tmp), "=&r"(tmp2)
                 : "r"(&lock->lock)
                 : "memory");
}
