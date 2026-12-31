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
 * @file vmm_spinlocks.h
 * @author Himanshu Chauhan (hchauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 自旋锁与读写锁接口
 *
 * @details 对 SMP 体系结构的 arch_spinlock_t/arch_rwlock_t 进行封装，并在
 *          加锁/解锁的同时维护调度器抢占计数。SMP 下使用体系结构的原子
 *          锁实现，非 SMP 下退化为普通 32 位标志。另提供不维护抢占计数
 *          的 lite 变体，以及保存/恢复中断标志的 irq 变体。
 */

#ifndef __VMM_SPINLOCKS_H__
#define __VMM_SPINLOCKS_H__

#include <arch_cpu_irq.h>
#include <arch_locks.h>
#include <vmm_types.h>

#if defined(CONFIG_SMP)

/*
 * FIXME: SMP 下本可保存更多信息，例如当前持有锁的 CPU 编号。
 */
/**
 * @brief 自旋锁结构，提供轻量级的互斥同步机制
 */
struct vmm_spinlock {
    arch_spinlock_t __tlock; /**< 体系结构相关的锁字 */
};

/**
 * @brief 初始化自旋锁
 *
 * @param _lptr 自旋锁指针
 */
#define INIT_SPIN_LOCK(_lptr) ARCH_SPIN_LOCK_INIT(&((_lptr)->__tlock))
/**
 * @brief 自旋锁静态初始化器
 *
 * @param _lock 自旋锁变量名（仅为宏接口一致性保留，未使用）
 */
#define __SPINLOCK_INITIALIZER(_lock)                                                                                                                \
    {                                                                                                                                                \
        .__tlock = ARCH_SPIN_LOCK_INITIALIZER,                                                                                                       \
    }

/**
 * @brief 读写锁结构，支持多读者单写者的并发访问控制
 */
struct vmm_rwlock {
    arch_rwlock_t __tlock; /**< 体系结构相关的读写锁字 */
};

/**
 * @brief 初始化读写锁
 *
 * @param _lptr 读写锁指针
 */
#define INIT_RW_LOCK(_lptr) ARCH_RW_LOCK_INIT(&((_lptr)->__tlock))
/**
 * @brief 读写锁静态初始化器
 *
 * @param _lock 读写锁变量名（仅为宏接口一致性保留，未使用）
 */
#define __RWLOCK_INITIALIZER(_lock)                                                                                                                  \
    {                                                                                                                                                \
        .__tlock = ARCH_RW_LOCK_INITIALIZER,                                                                                                         \
    }

#else

/**
 * @brief 自旋锁结构，提供轻量级的互斥同步机制
 */
struct vmm_spinlock {
    uint32_t __tlock; /**< 锁定标志：0 表示未锁定，非 0 表示已锁定 */
};

/**
 * @brief 初始化自旋锁
 *
 * @param _lptr 自旋锁指针
 */
#define INIT_SPIN_LOCK(_lptr) ((_lptr)->__tlock = 0)
/**
 * @brief 自旋锁静态初始化器
 *
 * @param _lock 自旋锁变量名（仅为宏接口一致性保留，未使用）
 */
#define __SPINLOCK_INITIALIZER(_lock)                                                                                                                \
    {                                                                                                                                                \
        .__tlock = 0,                                                                                                                                \
    }

/**
 * @brief 读写锁结构，支持多读者单写者的并发访问控制
 */
struct vmm_rwlock {
    uint32_t __tlock; /**< 锁定标志：0 表示未锁定，非 0 表示已锁定 */
};

/**
 * @brief 初始化读写锁
 *
 * @param _lptr 读写锁指针
 */
#define INIT_RW_LOCK(_lptr) ((_lptr)->__tlock = 0)
/**
 * @brief 读写锁静态初始化器
 *
 * @param _lock 读写锁变量名（仅为宏接口一致性保留，未使用）
 */
#define __RWLOCK_INITIALIZER(_lock)                                                                                                                  \
    {                                                                                                                                                \
        .__tlock = 0,                                                                                                                                \
    }

#endif

/**
 * @brief 定义并初始化自旋锁变量
 *
 * @param _lock 自旋锁变量名
 */
#define DEFINE_SPINLOCK(_lock)  vmm_spinlock_t _lock = __SPINLOCK_INITIALIZER(_lock)

/**
 * @brief 声明自旋锁变量
 *
 * @param _lock 自旋锁变量名
 */
#define DECLARE_SPINLOCK(_lock) vmm_spinlock_t _lock

/** @brief 自旋锁类型 */
typedef struct vmm_spinlock vmm_spinlock_t;

/**
 * @brief 定义并初始化读写锁变量
 *
 * @param _lock 读写锁变量名
 */
#define DEFINE_RWLOCK(_lock)  vmm_rwlock_t _lock = __RWLOCK_INITIALIZER(_lock)

/**
 * @brief 声明读写锁变量
 *
 * @param _lock 读写锁变量名
 */
#define DECLARE_RWLOCK(_lock) vmm_rwlock_t _lock

/** @brief 读写锁类型 */
typedef struct vmm_rwlock vmm_rwlock_t;

/**
 * @brief 禁用调度器抢占
 */
extern void vmm_scheduler_preempt_disable(void);
/**
 * @brief 启用调度器抢占
 */
extern void vmm_scheduler_preempt_enable(void);

/**
 * @brief 检查自旋锁或读写锁是否处于锁定状态
 *
 * @param lock 锁指针
 * @return 已锁定返回 TRUE，未锁定返回 FALSE
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock_check(lock)  arch_spin_lock_check(&(lock)->__tlock)
#define vmm_write_lock_check(lock) arch_write_lock_check(&(lock)->__tlock)
#define vmm_read_lock_check(lock)  arch_read_lock_check(&(lock)->__tlock)
#else
#define vmm_spin_lock_check(lock)  ((lock)->__tlock ? TRUE : FALSE)
#define vmm_write_lock_check(lock) vmm_spin_lock_check(lock)
#define vmm_read_lock_check(lock)  vmm_spin_lock_check(lock)
#endif

/**
 * @brief 获取自旋锁或读写锁，同时禁用抢占
 *
 * 本组宏不关闭本地中断；若锁可能被中断处理程序获取，应改用
 * vmm_spin_lock_irq() 或 vmm_spin_lock_irq_save() 变体。
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock(lock)                                                                                                                          \
    do {                                                                                                                                             \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_spin_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#define vmm_write_lock(lock)                                                                                                                         \
    do {                                                                                                                                             \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_write_lock(&(lock)->__tlock);                                                                                                           \
    } while (0)
#define vmm_read_lock(lock)                                                                                                                          \
    do {                                                                                                                                             \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_read_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#else
#define vmm_spin_lock(lock)                                                                                                                          \
    do {                                                                                                                                             \
        vmm_scheduler_preempt_disable();                                                                                                             \
        (lock)->__tlock = 1;                                                                                                                         \
    } while (0)
#define vmm_write_lock(lock) vmm_spin_lock(lock)
#define vmm_read_lock(lock)  vmm_spin_lock(lock)
#endif

/**
 * @brief 尝试获取自旋锁或读写锁，失败时恢复抢占计数
 *
 * 成功时抢占保持禁用，必须由对应的 unlock 恢复；失败时本宏已恢复
 * 抢占状态。
 *
 * @param lock 锁指针
 * @return 成功返回 1，失败返回 0
 */
#if defined(CONFIG_SMP)
#define vmm_spin_trylock(lock)                                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_spin_trylock(&(lock)->__tlock);                                                                                                   \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_write_trylock(lock)                                                                                                                      \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_write_trylock(&(lock)->__tlock);                                                                                                  \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_read_trylock(lock)                                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_read_trylock(&(lock)->__tlock);                                                                                                   \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#else
#define vmm_spin_trylock(lock)                                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        vmm_scheduler_preempt_disable();                                                                                                             \
        if ((lock)->__tlock) {                                                                                                                       \
            vmm_scheduler_preempt_enable();                                                                                                          \
            ret = 0;                                                                                                                                 \
        } else {                                                                                                                                     \
            (lock)->__tlock = 1;                                                                                                                     \
            ret             = 1;                                                                                                                     \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_write_trylock(lock) vmm_spin_trylock(lock)
#define vmm_read_trylock(lock)  vmm_spin_trylock(lock)
#endif

/**
 * @brief 释放自旋锁或读写锁，同时启用抢占
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_unlock(lock)                                                                                                                        \
    do {                                                                                                                                             \
        arch_spin_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
    } while (0)
#define vmm_write_unlock(lock)                                                                                                                       \
    do {                                                                                                                                             \
        arch_write_unlock(&(lock)->__tlock);                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
    } while (0)
#define vmm_read_unlock(lock)                                                                                                                        \
    do {                                                                                                                                             \
        arch_read_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
    } while (0)
#else
#define vmm_spin_unlock(lock)                                                                                                                        \
    do {                                                                                                                                             \
        (lock)->__tlock = 0;                                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
    } while (0)
#define vmm_write_unlock(lock) vmm_spin_unlock(lock)
#define vmm_read_unlock(lock)  vmm_spin_unlock(lock)
#endif

/**
 * @brief 获取自旋锁或读写锁，但不操作抢占计数
 *
 * 调用者需自行保证抢占和中断状态满足互斥要求。
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock_lite(lock)                                                                                                                     \
    do {                                                                                                                                             \
        arch_spin_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#define vmm_write_lock_lite(lock)                                                                                                                    \
    do {                                                                                                                                             \
        arch_write_lock(&(lock)->__tlock);                                                                                                           \
    } while (0)
#define vmm_read_lock_lite(lock)                                                                                                                     \
    do {                                                                                                                                             \
        arch_read_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#else
#define vmm_spin_lock_lite(lock)                                                                                                                     \
    do {                                                                                                                                             \
        (lock)->__tlock = 1;                                                                                                                         \
    } while (0)
#define vmm_write_lock_lite(lock) vmm_spin_lock_lite(lock)
#define vmm_read_lock_lite(lock)  vmm_spin_lock_lite(lock)
#endif

/**
 * @brief 释放自旋锁或读写锁，但不操作抢占计数
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_unlock_lite(lock)                                                                                                                   \
    do {                                                                                                                                             \
        arch_spin_unlock(&(lock)->__tlock);                                                                                                          \
    } while (0)
#define vmm_write_unlock_lite(lock)                                                                                                                  \
    do {                                                                                                                                             \
        arch_write_unlock(&(lock)->__tlock);                                                                                                         \
    } while (0)
#define vmm_read_unlock_lite(lock)                                                                                                                   \
    do {                                                                                                                                             \
        arch_read_unlock(&(lock)->__tlock);                                                                                                          \
    } while (0)
#else
#define vmm_spin_unlock_lite(lock)                                                                                                                   \
    do {                                                                                                                                             \
        (lock)->__tlock = 0;                                                                                                                         \
    } while (0)
#define vmm_write_unlock_lite(lock) vmm_spin_unlock_lite(lock)
#define vmm_read_unlock_lite(lock)  vmm_spin_unlock_lite(lock)
#endif

/**
 * @brief 关闭本地中断后获取自旋锁或读写锁
 *
 * 本组宏不保存原中断状态，解锁时无条件开中断；若中断状态不确定，
 * 应改用 irq_save/irq_restore 变体。
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock_irq(lock)                                                                                                                      \
    do {                                                                                                                                             \
        arch_cpu_irq_disable();                                                                                                                      \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_spin_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#define vmm_write_lock_irq(lock)                                                                                                                     \
    do {                                                                                                                                             \
        arch_cpu_irq_disable();                                                                                                                      \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_write_lock(&(lock)->__tlock);                                                                                                           \
    } while (0)
#define vmm_read_lock_irq(lock)                                                                                                                      \
    do {                                                                                                                                             \
        arch_cpu_irq_disable();                                                                                                                      \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_read_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#else
#define vmm_spin_lock_irq(lock)                                                                                                                      \
    do {                                                                                                                                             \
        arch_cpu_irq_disable();                                                                                                                      \
        vmm_scheduler_preempt_disable();                                                                                                             \
        (lock)->__tlock = 1;                                                                                                                         \
    } while (0)
#define vmm_write_lock_irq(lock) vmm_spin_lock_irq(lock)
#define vmm_read_lock_irq(lock)  vmm_spin_lock_irq(lock)
#endif

/**
 * @brief 释放自旋锁或读写锁后开启本地中断
 *
 * 解锁后无条件开中断，不恢复加锁前的中断状态。
 *
 * @param lock 锁指针
 */
#if defined(CONFIG_SMP)
#define vmm_spin_unlock_irq(lock)                                                                                                                    \
    do {                                                                                                                                             \
        arch_spin_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_enable();                                                                                                                       \
    } while (0)
#define vmm_write_unlock_irq(lock)                                                                                                                   \
    do {                                                                                                                                             \
        arch_write_unlock(&(lock)->__tlock);                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_enable();                                                                                                                       \
    } while (0)
#define vmm_read_unlock_irq(lock)                                                                                                                    \
    do {                                                                                                                                             \
        arch_read_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_enable();                                                                                                                       \
    } while (0)
#else
#define vmm_spin_unlock_irq(lock)                                                                                                                    \
    do {                                                                                                                                             \
        (lock)->__tlock = 0;                                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_enable();                                                                                                                       \
    } while (0)
#define vmm_read_unlock_irq(lock)  vmm_spin_unlock_irq(lock)
#define vmm_write_unlock_irq(lock) vmm_spin_unlock_irq(lock)
#endif

/**
 * @brief 保存中断标志并尝试获取自旋锁或读写锁
 *
 * 失败时同时恢复抢占计数和中断标志；成功时保持关中断状态，需用
 * vmm_spin_unlock_irq_restore() 配对释放。
 *
 * @param lock 锁指针
 * @param flags 用于保存中断标志的变量
 * @return 成功返回 1，失败返回 0
 */
#if defined(CONFIG_SMP)
#define vmm_spin_trylock_irq_save(lock, flags)                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_spin_trylock(&(lock)->__tlock);                                                                                                   \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
            arch_cpu_irq_restore(flags);                                                                                                             \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_write_trylock_irq_save(lock, flags)                                                                                                      \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_write_trylock(&(lock)->__tlock);                                                                                                  \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
            arch_cpu_irq_restore(flags);                                                                                                             \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_read_trylock_irq_save(lock, flags)                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        ret = arch_read_trylock(&(lock)->__tlock);                                                                                                   \
        if (!ret) {                                                                                                                                  \
            vmm_scheduler_preempt_enable();                                                                                                          \
            arch_cpu_irq_restore(flags);                                                                                                             \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#else
#define vmm_spin_trylock_irq_save(lock, flags)                                                                                                       \
    ({                                                                                                                                               \
        int ret;                                                                                                                                     \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        if ((lock)->__tlock) {                                                                                                                       \
            vmm_scheduler_preempt_enable();                                                                                                          \
            arch_cpu_irq_restore(flags);                                                                                                             \
            ret = 0;                                                                                                                                 \
        } else {                                                                                                                                     \
            (lock)->__tlock = 1;                                                                                                                     \
            ret             = 1;                                                                                                                     \
        }                                                                                                                                            \
        ret;                                                                                                                                         \
    })
#define vmm_write_trylock_irq_save(lock, flags) vmm_spin_trylock_irq_save(lock, flags)
#define vmm_read_trylock_irq_save(lock, flags)  vmm_spin_trylock_irq_save(lock, flags)
#endif

/**
 * @brief 保存并关闭本地中断后获取自旋锁或读写锁
 *
 * flags 保存加锁前的中断状态，解锁时用 vmm_spin_unlock_irq_restore()
 * 恢复。
 *
 * @param lock 锁指针
 * @param flags 用于保存中断标志的变量
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock_irq_save(lock, flags)                                                                                                          \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_spin_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#define vmm_write_lock_irq_save(lock, flags)                                                                                                         \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_write_lock(&(lock)->__tlock);                                                                                                           \
    } while (0)
#define vmm_read_lock_irq_save(lock, flags)                                                                                                          \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        arch_read_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#else
#define vmm_spin_lock_irq_save(lock, flags)                                                                                                          \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        vmm_scheduler_preempt_disable();                                                                                                             \
        (lock)->__tlock = 1;                                                                                                                         \
    } while (0)
#define vmm_write_lock_irq_save(lock, flags) vmm_spin_lock_irq_save(lock, flags)
#define vmm_read_lock_irq_save(lock, flags)  vmm_spin_lock_irq_save(lock, flags)
#endif

/**
 * @brief 释放自旋锁或读写锁并恢复中断标志
 *
 * @param lock 锁指针
 * @param flags 之前保存的中断标志
 */
#if defined(CONFIG_SMP)
#define vmm_spin_unlock_irq_restore(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        arch_spin_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_write_unlock_irq_restore(lock, flags)                                                                                                    \
    do {                                                                                                                                             \
        arch_write_unlock(&(lock)->__tlock);                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_read_unlock_irq_restore(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        arch_read_unlock(&(lock)->__tlock);                                                                                                          \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#else
#define vmm_spin_unlock_irq_restore(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        (lock)->__tlock = 0;                                                                                                                         \
        vmm_scheduler_preempt_enable();                                                                                                              \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_write_unlock_irq_restore(lock, flags) vmm_spin_unlock_irq_restore(lock, flags)
#define vmm_read_unlock_irq_restore(lock, flags)  vmm_spin_unlock_irq_restore(lock, flags)
#endif

/**
 * @brief 保存并关闭本地中断后获取自旋锁或读写锁，但不操作抢占计数
 *
 * @param lock 锁指针
 * @param flags 用于保存中断标志的变量
 */
#if defined(CONFIG_SMP)
#define vmm_spin_lock_irq_save_lite(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        arch_spin_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#define vmm_write_lock_irq_save_lite(lock, flags)                                                                                                    \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        arch_write_lock(&(lock)->__tlock);                                                                                                           \
    } while (0)
#define vmm_read_lock_irq_save_lite(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        arch_read_lock(&(lock)->__tlock);                                                                                                            \
    } while (0)
#else
#define vmm_spin_lock_irq_save_lite(lock, flags)                                                                                                     \
    do {                                                                                                                                             \
        arch_cpu_irq_save((flags));                                                                                                                  \
        (lock)->__tlock = 1;                                                                                                                         \
    } while (0)
#define vmm_write_lock_irq_save_lite(lock, flags) vmm_spin_lock_irq_save_lite(lock, flags)
#define vmm_read_lock_irq_save_lite(lock, flags)  vmm_spin_lock_irq_save_lite(lock, flags)
#endif

/**
 * @brief 释放自旋锁或读写锁并恢复中断标志，但不操作抢占计数
 *
 * @param lock 锁指针
 * @param flags 之前保存的中断标志
 */
#if defined(CONFIG_SMP)
#define vmm_spin_unlock_irq_restore_lite(lock, flags)                                                                                                \
    do {                                                                                                                                             \
        arch_spin_unlock(&(lock)->__tlock);                                                                                                          \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_write_unlock_irq_restore_lite(lock, flags)                                                                                               \
    do {                                                                                                                                             \
        arch_write_unlock(&(lock)->__tlock);                                                                                                         \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_read_unlock_irq_restore_lite(lock, flags)                                                                                                \
    do {                                                                                                                                             \
        arch_read_unlock(&(lock)->__tlock);                                                                                                          \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#else
#define vmm_spin_unlock_irq_restore_lite(lock, flags)                                                                                                \
    do {                                                                                                                                             \
        (lock)->__tlock = 0;                                                                                                                         \
        arch_cpu_irq_restore(flags);                                                                                                                 \
    } while (0)
#define vmm_write_unlock_irq_restore_lite(lock, flags) vmm_spin_unlock_irq_restore_lite(lock, flags)
#define vmm_read_unlock_irq_restore_lite(lock, flags)  vmm_spin_unlock_irq_restore_lite(lock, flags)
#endif

#endif /* __VMM_SPINLOCKS_H__ */
