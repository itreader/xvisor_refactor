/**
 * Copyright (c) 2012 Anup Patel.
 * Copyright (c) 2011 Pranav Sawargaonkar.
 * Copyright (c) 2011 Jim Huang.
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
 * @file arm_locks.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Anup Patel (anup@brainfault.org)
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @author Jim Huang (jserv@0xlab.org)
 * @brief ARM32 and ARM32VE specific synchronization mechanisms.
 */

#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_smp.h>
#include <vmm_types.h>

/**
 * @brief 检查自旋锁当前是否处于上锁状态
 *
 * 锁值等于 __ARCH_SPIN_UNLOCKED 表示空闲，否则视为已被某 CPU 持有。
 *
 * @param lock 待检查的自旋锁指针
 * @return 已上锁返回 TRUE；空闲返回 FALSE
 */
bool __lock arch_spin_lock_check(arch_spinlock_t *lock)
{
    return (lock->lock == __ARCH_SPIN_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 获取自旋锁（阻塞式）
 *
 * 使用 ldrex/strex 独占访问将本 CPU 编号写入锁值；锁被持有时通过
 * wfene 睡眠等待其他核心唤醒，独占存储失败（竞争）则重试。
 * 成功后执行内存屏障同步。
 *
 * @param lock 待获取的自旋锁指针
 */
void __lock arch_spin_lock(arch_spinlock_t *lock)
{
    uint32_t cpu = vmm_smp_processor_id();
    uint64_t tmp;

    __asm__ __volatile__("1:	ldrex	%0, [%1]\n" /* load the lock value */
                         "	teq	%0, %3\n"           /* is the lock free */
                         "	wfene\n"                /* if not, we sleep until some other core wake us up */
                         "	strexeq	%0, %2, [%1]\n" /* store (cpu) as a lock value */
                         "	teqeq	%0, #0\n"       /* did we succeed */
                         "	bne	1b"                 /* if not try again */
                         : "=&r"(tmp)
                         : "r"(&lock->lock), "r"(cpu), "r"(__ARCH_SPIN_UNLOCKED)
                         : "cc");

    arch_smp_mb(); /* do a mb to sync everything */
}

/**
 * @brief 尝试获取自旋锁（非阻塞）
 *
 * 仅在锁空闲时用 ldrex/strex 写入本 CPU 编号，不等待。
 *
 * @param lock 待尝试获取的自旋锁指针
 * @return 获取成功（并已执行内存屏障）返回 1；锁被占用返回 0
 */
int __lock arch_spin_trylock(arch_spinlock_t *lock)
{
    uint32_t cpu = vmm_smp_processor_id();
    uint64_t tmp;

    __asm__ __volatile__("	ldrex	%0, [%1]\n"   /* load the lock value */
                         "	teq	%0, %3\n"         /* is the lock free */
                         "	movne	%0, #1\n"     /* assume failure if lock not free */
                         "	strexeq	%0, %2, [%1]" /* store cpu as a lock value */
                         : "=&r"(tmp)
                         : "r"(&lock->lock), "r"(cpu), "r"(__ARCH_SPIN_UNLOCKED)
                         : "cc");

    if (tmp == 0) {
        arch_smp_mb(); /* do mb if we succeeded */
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放自旋锁
 *
 * 先执行内存屏障，再将锁值恢复为空闲标志，最后用 dsb/sev
 * 同步并唤醒所有等待的核心。
 *
 * @param lock 待释放的自旋锁指针
 */
void __lock arch_spin_unlock(arch_spinlock_t *lock)
{
    arch_smp_mb();                     /* sync everything */

    lock->lock = __ARCH_SPIN_UNLOCKED; /* free the lock */
    dsb();                             /* sync again */
    sev();                             /* notify all cores */
}

/**
 * @brief 检查读写锁是否被写者持有
 *
 * 写锁状态由锁值的 __ARCH_RW_LOCKED 位（bit 31）表示。
 *
 * @param lock 待检查的读写锁指针
 * @return 写锁已上锁返回 TRUE；否则返回 FALSE
 */
bool __lock arch_write_lock_check(arch_rwlock_t *lock)
{
    return (lock->lock & __ARCH_RW_LOCKED) ? TRUE : FALSE;
}

/**
 * @brief 获取写锁（阻塞式）
 *
 * 获取写锁需要将锁值的 bit 31 置 1：仅当锁值为 0（无读者也无写者）时
 * 用 ldrex/strex 写入 __ARCH_RW_LOCKED，否则 wfene 睡眠等待后重试。
 *
 * @param lock 待获取的读写锁指针
 */
void __lock arch_write_lock(arch_rwlock_t *lock)
{
    uint64_t tmp;

    __asm__ __volatile__("1:	ldrex   %0, [%1]\n"
                         "	teq     %0, #0\n"
                         "	wfene	\n"
                         "	strexeq %0, %2, [%1]\n"
                         "	teq     %0, #0\n"
                         "	bne     1b"
                         : "=&r"(tmp)
                         : "r"(&lock->lock), "r"(__ARCH_RW_LOCKED)
                         : "cc");

    arch_smp_mb();
}

/**
 * @brief 尝试获取写锁（非阻塞）
 *
 * 仅当锁值为 0（完全空闲）时写入 __ARCH_RW_LOCKED，不等待。
 *
 * @param lock 待尝试获取的读写锁指针
 * @return 获取成功（并已执行内存屏障）返回 1；存在读者或写者返回 0
 */
int __lock arch_write_trylock(arch_rwlock_t *lock)
{
    uint64_t tmp;

    __asm__ __volatile__("	ldrex   %0, [%1]\n"
                         "	teq     %0, #0\n"
                         "	strexeq %0, %2, [%1]"
                         : "=&r"(tmp)
                         : "r"(&lock->lock), "r"(__ARCH_RW_LOCKED)
                         : "cc");

    if (tmp == 0) {
        arch_smp_mb();
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放写锁
 *
 * 执行内存屏障后将锁值恢复为 __ARCH_RW_UNLOCKED，再用 dsb/sev
 * 同步并唤醒等待的核心。
 *
 * @param lock 待释放的读写锁指针
 */
void __lock arch_write_unlock(arch_rwlock_t *lock)
{
    arch_smp_mb();
    lock->lock = __ARCH_RW_UNLOCKED;
    dsb();
    sev();
}

/**
 * @brief 检查读写锁是否处于非空闲状态
 *
 * 锁值不等于 __ARCH_RW_UNLOCKED（存在读者或写者）时视为已上锁。
 *
 * @param lock 待检查的读写锁指针
 * @return 已上锁返回 TRUE；完全空闲返回 FALSE
 */
bool __lock arch_read_lock_check(arch_rwlock_t *lock)
{
    return (lock->lock == __ARCH_RW_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 获取读锁（阻塞式）
 *
 * 在写锁位未置位的前提下用 ldrex/strex 将读者计数加 1；若加 1 后
 * 结果为负（写者持锁）则 wfemi 睡眠等待后重试。成功后执行内存屏障。
 *
 * @param lock 待获取的读写锁指针
 */
void __lock arch_read_lock(arch_rwlock_t *lock)
{
    uint64_t tmp, tmp2;

    __asm__ __volatile__("1:	ldrex   %0, [%2]\n"
                         "	adds    %0, %0, #1\n"
                         "	strexpl %1, %0, [%2]\n"
                         "	wfemi	\n"
                         "	rsbpls  %0, %1, #0\n"
                         "	bmi     1b"
                         : "=&r"(tmp), "=&r"(tmp2)
                         : "r"(&lock->lock)
                         : "cc");

    arch_smp_mb();
}

/**
 * @brief 尝试获取读锁（非阻塞）
 *
 * 仅当无写者持锁（计数加 1 后非负）时更新读者计数；
 * 写者持锁或独占存储失败均视为未获得锁。
 *
 * @param lock 待尝试获取的读写锁指针
 * @return 获取成功（并已执行内存屏障）返回 1；否则返回 0
 */
int __lock arch_read_trylock(arch_rwlock_t *lock)
{
    uint64_t tmp, tmp2 = 1;

    __asm__ __volatile__("	ldrex   %0, [%2]\n"
                         "	adds    %0, %0, #1\n"
                         "	strexpl %1, %0, [%2]\n"
                         : "=&r"(tmp), "+r"(tmp2)
                         : "r"(&lock->lock)
                         : "cc");

    if (tmp2 == 0) {
        arch_smp_mb(); /* do mb if we succeeded */
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 释放读锁
 *
 * 执行内存屏障后用 ldrex/strex 循环将读者计数减 1；当计数减到 0
 * （最后一个读者退出）时执行 dsb 并 sev 唤醒等待的写者。
 *
 * @param lock 待释放的读写锁指针
 */
void __lock arch_read_unlock(arch_rwlock_t *lock)
{
    uint64_t tmp, tmp2;

    arch_smp_mb();

    __asm__ __volatile__("1:	ldrex   %0, [%2]\n"
                         "	sub     %0, %0, #1\n"
                         "	strex   %1, %0, [%2]\n"
                         "	teq     %1, #0\n"
                         "	bne     1b"
                         : "=&r"(tmp), "=&r"(tmp2)
                         : "r"(&lock->lock)
                         : "cc");

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (tmp == 0) {
        dsb();
        sev();
    }
}
