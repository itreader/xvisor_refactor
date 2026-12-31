/**
 * @file drivers/include/linux/kref.h
 * @brief 中文简要说明
 */
/*
 * kref.h - library routines for handling generic reference counted objects
 *
 * Copyright (C) 2004 Greg Kroah-Hartman <greg@kroah.com>
 * Copyright (C) 2004 IBM Corp.
 *
 * based on kobject.h which was:
 * Copyright (C) 2002-2003 Patrick Mochel <mochel@osdl.org>
 * Copyright (C) 2002-2003 Open Source Development Labs
 *
 * This file is released under the GPLv2.
 *
 */

/**
 * @file kref.h
 * @brief 通用引用计数对象的生命周期管理
 *
 * 只包一个原子计数，配一组全内联的加减与「减到零就回调释放」的原语：
 * - kref_init() 置 1，kref_get() 递增并对零计数告警；
 * - kref_sub() 与 kref_put() 递减，归零时调用释放回调并返回 1；
 * - kref_put_spinlock_irq_save() 与 kref_put_mutex() 在可能归零的慢路径上先取锁
 *   再判定，从而把「判零、取锁、释放」做成一个不可分割的动作；
 * - kref_get_unless_zero() 供查表路径安全地追加引用。
 * 释放回调必须非空，各入口都用 WARN_ON 兜底。
 */

#ifndef _KREF_H_
#define _KREF_H_

#include <linux/atomic.h>
#include <linux/bug.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>

/**
 * @struct kref
 * @brief 嵌入宿主对象的引用计数
 *
 * - refcount：原子计数，初值为 1，归零即触发释放
 */
struct kref {
    atomic_t refcount;
};

/**
 * @brief 初始化引用计数为 1
 *
 * 由对象构造方调用，代表创建者自身持有的那一个引用。
 *
 * @param[in] kref 待初始化的引用计数
 */
static inline void kref_init(struct kref *kref)
{
    atomic_set(&kref->refcount, 1);
}

/**
 * @brief 增加一个引用
 *
 * 计数原本为 0 说明对象正在被释放，此时递增是竞争错误，用一次告警暴露出来；
 * 这种场景应改用 kref_get_unless_zero()。
 *
 * @param[in] kref 目标引用计数
 *
 * @note 告警之后仍然照常递增，不阻止调用方继续使用该对象。
 *       属代码现状，本批仅登记不改。
 */
static inline void kref_get(struct kref *kref)
{
    /* If refcount was 0 before incrementing then we have a race
     * condition when this kref is freeing by some other thread right now.
     * In this case one should use kref_get_unless_zero()
     */
    WARN_ON_ONCE(atomic_inc_return(&kref->refcount) < 2);
}

/**
 * @brief 一次减去若干个引用
 *
 * 从计数中减去指定数量，减到 0 就调用释放回调。返回 0 并不意味着对象仍然存活，
 * 只是说明本次没有归零；只有关心「对象是否已消失」时才应看这个返回值。
 * 释放回调不可为空，也不应直接传释放内存的简单封装进去。
 *
 * @param[in] kref    目标引用计数
 * @param[in] count   要减去的引用数
 * @param[in] release 计数归零时清理对象的回调，必须非空
 *
 * @return 对象被移除返回 1，否则返回 0
 *
 * @note 传入大于当前计数的值会让计数变成负数而永远不触发释放回调，本函数不做下限检查。
 *       属代码现状，本批仅登记不改。
 */
static inline int kref_sub(struct kref *kref, uint32_t count, void (*release)(struct kref *kref))
{
    WARN_ON(release == NULL);

    if (atomic_sub_and_test((int)count, &kref->refcount)) {
        release(kref);
        return 1;
    }

    return 0;
}

/**
 * @brief 减去一个引用
 *
 * 把 kref_sub() 的减量固定为 1 的便捷写法。
 *
 * @param[in] kref    目标引用计数
 * @param[in] release 计数归零时清理对象的回调，必须非空
 *
 * @return 对象被移除返回 1，否则返回 0
 */
static inline int kref_put(struct kref *kref, void (*release)(struct kref *kref))
{
    return kref_sub(kref, 1, release);
}

/**
 * @brief 减去一个引用，并在归零时原子地连同关中断一起持锁
 *
 * 快路径先用「除非等于某值否则加」尝试从 1 以上减一，成功即表示对象还留着别的引用，
 * 直接返回 0；只有可能归零时才走慢路径：持锁关中断，再判一次是否真的归零，
 * 归零则调用释放回调并只恢复中断（因此释放回调必须以不带 irq_restore 的自旋解锁收尾），
 * 否则正常解锁。
 *
 * @param[in] kref    目标引用计数
 * @param[in] release 计数归零时清理对象的回调，必须非空
 * @param[in] lock    慢路径要持有的自旋锁
 *
 * @return 对象被移除返回 1，否则返回 0
 *
 * @note 回调为空只在入口处告警一次，并不会阻止后续解引用；锁的释放按上文约定交给回调。
 *       属代码现状，本批仅登记不改。
 */
static inline int kref_put_spinlock_irq_save(struct kref *kref, void (*release)(struct kref *kref), spinlock_t *lock)
{
    uint64_t flags;

    WARN_ON(release == NULL);

    if (atomic_add_unless(&kref->refcount, -1, 1)) {
        return 0;
    }

    spin_lock_irq_save(lock, flags);

    if (atomic_dec_and_test(&kref->refcount)) {
        release(kref);
        local_irq_restore(flags);
        return 1;
    }

    spin_unlock_irq_restore(lock, flags);
    return 0;
}

/**
 * @brief 减去一个引用，并在归零时持互斥锁完成释放
 *
 * 与 kref_put_spinlock_irq_save() 同样的快慢两路：快路径原子减一后若仍非零就直接返回；
 * 只有减到 0 之前才发现计数为 1，才取互斥锁复核，复核仍非零则解锁返回 0，
 * 确认归零则在持锁状态下调用释放回调。
 *
 * @param[in] kref    目标引用计数
 * @param[in] release 计数归零时清理对象的回调，必须非空
 * @param[in] lock    慢路径要持有的互斥锁
 *
 * @return 对象被移除返回 1，否则返回 0
 *
 * @note 走释放分支时本函数不解锁就直接调用回调，锁必须由释放回调负责释放；
 *       因此回调不得再次获取同一把锁。
 */
static inline int kref_put_mutex(struct kref *kref, void (*release)(struct kref *kref), struct mutex *lock)
{
    WARN_ON(release == NULL);

    if (unlikely(!atomic_add_unless(&kref->refcount, -1, 1))) {
        mutex_lock(lock);

        if (unlikely(!atomic_dec_and_test(&kref->refcount))) {
            mutex_unlock(lock);
            return 0;
        }

        release(kref);
        return 1;
    }

    return 0;
}

/**
 * @brief 计数非零时才增加一个引用
 *
 * 用于「先查表拿到指针、再补引用」的路径：查表与取引用之间对象可能已被别的线程减到零
 * 并进入释放流程，因此必须以「除非当前值等于 0 否则加 1」的方式尝试，并检查返回值。
 * 这样一来，把对象摘出查找结构的加锁动作就可以推迟到真正的释放路径里，
 * 基于 RCU 的查表也才容易写对。
 *
 * @param[in] kref 目标引用计数
 *
 * @return 递增成功返回非 0（此时对象仍被持有），计数原本为 0 则返回 0 且不做修改
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int __must_check kref_get_unless_zero(struct kref *kref)
{
    return atomic_add_unless(&kref->refcount, 1, 0);
}
#endif /* _KREF_H_ */
