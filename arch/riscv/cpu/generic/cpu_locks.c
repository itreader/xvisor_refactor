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
 * @file cpu_locks.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 架构相关的同步原语实现
 *
 * @details 基于 A 扩展的 AMO 与 LR/SC 指令实现自旋锁和读写锁，并使用
 *          获取/释放屏障保证 SMP 环境下的内存序。内联汇编属于
 *          MISRA-C:2012 的偏离项（规则 1.2），此处仅补充注释。
 */

#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_smp.h>
#include <vmm_types.h>

/**
 * @brief 检查自旋锁是否已被占用
 *
 * @param lock 指向自旋锁的指针
 * @return 已被占用返回 TRUE，未被占用返回 FALSE
 */
bool __lock arch_spin_lock_check(arch_spinlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock == __ARCH_SPIN_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 尝试获取自旋锁（不忙等待）
 *
 * @param lock 指向自旋锁的指针
 * @return 获取成功返回非 0，锁已被占用返回 0
 *
 * @details 使用 amoswap.w 把 1 原子地交换到 lock->lock，交换得到的
 *          旧值为 0 表示获取成功。
 */
int __lock arch_spin_trylock(arch_spinlock_t *lock)
{
    int tmp = 1, busy;

    /*
     * amoswap.w %0, %2, %1：把 tmp（1）原子交换到 lock->lock，
     * busy 得到交换前的旧值；随后由 RISCV_ACQUIRE_BARRIER 提供获取语义。
     */
    __asm__ __volatile__("	amoswap.w %0, %2, %1\n" RISCV_ACQUIRE_BARRIER : "=r"(busy), "+A"(lock->lock) : "r"(tmp) : "memory");

    return !busy;
}

/**
 * @brief 获取自旋锁（忙等待）
 *
 * @param lock 指向自旋锁的指针
 */
void __lock arch_spin_lock(arch_spinlock_t *lock)
{
    for (;;) {
        if (arch_spin_lock_check(lock)) {
            continue;
        }

        if (arch_spin_trylock(lock) != 0) {
            break;
        }
    }
}

/**
 * @brief 释放自旋锁
 *
 * @param lock 指向自旋锁的指针
 *
 * @details 通过带释放语义的存储把锁值写回 __ARCH_SPIN_UNLOCKED。
 */
void __lock arch_spin_unlock(arch_spinlock_t *lock)
{
    __smp_store_release(&lock->lock, 0);
}

/**
 * @brief 检查读写锁是否已被写者占用
 *
 * @param lock 指向读写锁的指针
 * @return 已被写者占用返回 TRUE，否则返回 FALSE
 *
 * @details 锁值的最高位 __ARCH_RW_LOCKED 表示写锁被持有。
 */
bool __lock arch_write_lock_check(arch_rwlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock & __ARCH_RW_LOCKED) ? TRUE : FALSE;
}

/**
 * @brief 获取读写锁的写锁（忙等待）
 *
 * @param lock 指向读写锁的指针
 */
void __lock arch_write_lock(arch_rwlock_t *lock)
{
    int tmp;

    /*
     * lr.w 读取 lock 值：非零表示已被占用（写锁或读者），跳回 1b 重试；
     * 否则把 -1（__ARCH_RW_LOCKED）通过 sc.w 写回，sc.w 失败则重试。
     */
    __asm__ __volatile__("1:	lr.w	%1, %0\n"
                         "	bnez	%1, 1b\n"
                         "	li	%1, -1\n"
                         "	sc.w	%1, %1, %0\n"
                         "	bnez	%1, 1b\n" RISCV_ACQUIRE_BARRIER
                         : "+A"(lock->lock), "=&r"(tmp)::"memory");
}

/**
 * @brief 尝试获取读写锁的写锁
 *
 * @param lock 指向读写锁的指针
 * @return 获取成功返回非 0，锁已被占用返回 0
 *
 * @details lr.w 读到非零值表示锁已被占用，直接跳转到 1f 退出；
 *          否则用 sc.w 写入 -1，sc.w 失败时重试。
 */
int __lock arch_write_trylock(arch_rwlock_t *lock)
{
    int busy;

    /*
     * lr.w 读取 lock 值：非零则跳转到 1f 退出；否则把 -1 通过 sc.w 写回，
     * sc.w 失败则重试。成功时 busy 为 0。
     */
    __asm__ __volatile__("1:	lr.w	%1, %0\n"
                         "	bnez	%1, 1f\n"
                         "	li	%1, -1\n"
                         "	sc.w	%1, %1, %0\n"
                         "	bnez	%1, 1b\n" RISCV_ACQUIRE_BARRIER "1:\n"
                         : "+A"(lock->lock), "=&r"(busy)::"memory");

    return !busy;
}

/**
 * @brief 释放读写锁的写锁
 *
 * @param lock 指向读写锁的指针
 */
void __lock arch_write_unlock(arch_rwlock_t *lock)
{
    __smp_store_release(&lock->lock, 0);
}

/**
 * @brief 检查读写锁是否已被占用（读者或写者）
 *
 * @param lock 指向读写锁的指针
 * @return 锁值非 0（已加锁）返回 TRUE，否则返回 FALSE
 */
bool __lock arch_read_lock_check(arch_rwlock_t *lock)
{
    arch_smp_mb();
    return (lock->lock == __ARCH_RW_UNLOCKED) ? FALSE : TRUE;
}

/**
 * @brief 获取读写锁的读锁（忙等待）
 *
 * @param lock 指向读写锁的指针
 *
 * @details 读锁通过把锁值加 1 实现；若锁值为负说明写者持有写锁，
 *          需要等待。
 */
void __lock arch_read_lock(arch_rwlock_t *lock)
{
    int tmp;

    /*
     * lr.w 读取 lock 值：为负表示写锁被持有，跳回 1b 重试；
     * 否则加 1 后通过 sc.w 写回，sc.w 失败则重试。
     */
    __asm__ __volatile__("1:	lr.w	%1, %0\n"
                         "	bltz	%1, 1b\n"
                         "	addi	%1, %1, 1\n"
                         "	sc.w	%1, %1, %0\n"
                         "	bnez	%1, 1b\n" RISCV_ACQUIRE_BARRIER
                         : "+A"(lock->lock), "=&r"(tmp)::"memory");
}

/**
 * @brief 尝试获取读写锁的读锁
 *
 * @param lock 指向读写锁的指针
 * @return 获取成功返回非 0，写锁被持有返回 0
 *
 * @details lr.w 读到负值表示写锁被持有，直接跳转到 1f 退出；
 *          否则把锁值加 1 后通过 sc.w 写回，sc.w 失败时重试。
 */
int __lock arch_read_trylock(arch_rwlock_t *lock)
{
    int busy;

    /*
     * lr.w 读取 lock 值：为负则跳转到 1f 退出；否则加 1 后通过 sc.w 写回，
     * sc.w 失败则重试。成功时 busy 为 0。
     */
    __asm__ __volatile__("1:	lr.w	%1, %0\n"
                         "	bltz	%1, 1f\n"
                         "	addi	%1, %1, 1\n"
                         "	sc.w	%1, %1, %0\n"
                         "	bnez	%1, 1b\n" RISCV_ACQUIRE_BARRIER "1:\n"
                         : "+A"(lock->lock), "=&r"(busy)::"memory");

    return !busy;
}

/**
 * @brief 释放读写锁的读锁
 *
 * @param lock 指向读写锁的指针
 *
 * @details 使用 amoadd.w 原子地把锁值减 1，x0 表示丢弃旧值。
 */
void __lock arch_read_unlock(arch_rwlock_t *lock)
{
    /*
     * amoadd.w x0, -1, (lock)：原子地把锁值减 1，x0 丢弃旧值；
     * RISCV_RELEASE_BARRIER 提供释放语义。
     */
    __asm__ __volatile__(RISCV_RELEASE_BARRIER "	amoadd.w x0, %1, %0\n" : "+A"(lock->lock) : "r"(-1) : "memory");
}
