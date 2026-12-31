/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file sys_arch.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief OS interface required for lwIP
 */

#include <libs/list.h>
#include <libs/mathlib.h>
#include <vmm_completion.h>
#include <vmm_heap.h>
#include <vmm_mutex.h>
#include <vmm_semaphore.h>
#include <vmm_threads.h>
#include <vmm_timer.h>

#include "lwip/sys.h"

struct sys_sem {
    u8_t             count;
    vmm_semaphore_t  s;
    vmm_completion_t c;
};

/**
 * @brief 创建一个 lwIP 信号量对象
 *
 * @details 分配并初始化 struct sys_sem，记录计数上限 count 并初始化同名核心
 *          信号量；当 count 为 0 时后续将改用内部完成量实现通知语义。
 *
 * @param[out] sem 用于返回新建信号量句柄的指针
 * @param[in] count 信号量计数，0 表示以完成量方式使用
 *
 * @return ERR_OK 表示创建成功，ERR_MEM 表示内存分配失败
 */

err_t sys_sem_new(sys_sem_t *sem, u8_t count)
{
    struct sys_sem *ss;

    ss = vmm_zalloc(sizeof(struct sys_sem));

    if (!ss) {
        return ERR_MEM;
    }

    ss->count = count;
    INIT_SEMAPHORE(&ss->s, count, count);
    INIT_COMPLETION(&ss->c);

    *sem = ss;

    return ERR_OK;
}

/**
 * @brief 释放 lwIP 信号量对象占用的内存
 *
 * @param[in] sem 信号量句柄指针，为 NULL 或 SYS_SEM_NULL 时直接返回
 *
 * @note 只释放结构体内存，未销毁其内部信号量/完成量对象；属代码现状，本批仅登记不改。
 */

void sys_sem_free(sys_sem_t *sem)
{
    if ((sem != NULL) && (*sem != SYS_SEM_NULL)) {
        struct sys_sem *ss = *sem;

        vmm_free(ss);
    }
}

/**
 * @brief 发送一次信号（V 操作）
 *
 * @details 计数型信号量执行 vmm_semaphore_up()；计数为 0 的信号量则完成一次
 *          完成量通知。
 *
 * @param[in] sem 信号量句柄指针，为 NULL 或 SYS_SEM_NULL 时不做任何操作
 */

void sys_sem_signal(sys_sem_t *sem)
{
    if ((sem != NULL) && (*sem != SYS_SEM_NULL)) {
        struct sys_sem *ss = *sem;

        if (ss->count) {
            vmm_semaphore_up(&ss->s);
        } else {
            vmm_completion_complete(&ss->c);
        }
    }
}

/**
 * @brief 等待信号量，支持超时
 *
 * @details 把毫秒超时换算为纳秒，再按 count 是否为 0 分别走信号量或完成量的
 *          阻塞/限时等待路径，返回本次等待所消耗的时间。
 *
 * @param[in] sem 信号量句柄指针
 * @param[in] timeout 超时时间（毫秒），0 表示无限等待
 *
 * @return 由剩余纳秒时间换算得到的等待耗时（毫秒）
 *
 * @note 超时与正常唤醒无法区分，且超时不会返回 SYS_ARCH_TIMEOUT；属代码现状，本批仅登记不改。
 */

u32_t sys_arch_sem_wait(sys_sem_t *sem, u32_t timeout)
{
    uint64_t stimeout;

    stimeout = timeout;
    stimeout = stimeout * 1000000ULL;

    if ((sem != NULL) && (*sem != SYS_SEM_NULL)) {
        struct sys_sem *ss = *sem;

        if (ss->count && timeout) {
            vmm_semaphore_down_timeout(&ss->s, &stimeout);
        } else if (ss->count && !timeout) {
            vmm_semaphore_down(&ss->s);
        } else if (!ss->count && timeout) {
            vmm_completion_wait_timeout(&ss->c, &stimeout);
        } else {
            vmm_completion_wait(&ss->c);
        }
    }

    return udiv64(stimeout, 1000000ULL);
}

/**
 * @brief 判断信号量句柄是否有效
 *
 * @param[in] sem 待检查的信号量句柄指针
 *
 * @return 句柄指针及其指向的对象均非 NULL 时返回 1，否则返回 0
 */

int sys_sem_valid(sys_sem_t *sem)
{
    return ((sem != NULL) && (*sem != NULL));
}

/**
 * @brief 将信号量句柄置为无效
 *
 * @param[in,out] sem 信号量句柄指针，非 NULL 时被清空为 NULL
 */

void sys_sem_set_invalid(sys_sem_t *sem)
{
    if (sem != NULL) {
        *sem = NULL;
    }
}

#define SYS_MBOX_SIZE 128

struct sys_mbox {
    struct vmm_spinlock lock;
    int                 first, last, avail, size;
    void               *msg[SYS_MBOX_SIZE];
    vmm_completion_t    not_empty;
    vmm_completion_t    not_full;
};

/**
 * @brief 创建一个 lwIP 邮箱
 *
 * @details 分配 struct sys_mbox，初始化环形消息缓冲区、保护自旋锁以及
 *          not_empty/not_full 两个完成量。
 *
 * @param[out] mb 用于返回新建邮箱句柄的指针
 * @param[in] size 期望的邮箱容量，实际被强制覆盖为 SYS_MBOX_SIZE
 *
 * @return ERR_OK 表示创建成功，ERR_MEM 表示内存分配失败
 *
 * @note size 参数被忽略，容量固定为 SYS_MBOX_SIZE；属代码现状，本批仅登记不改。
 */

err_t sys_mbox_new(sys_mbox_t *mb, int size)
{
    struct sys_mbox *mbox;

    size = SYS_MBOX_SIZE; /* Override mbox size */

    mbox = vmm_zalloc(sizeof(struct sys_mbox));

    if (mbox == NULL) {
        return ERR_MEM;
    }

    INIT_SPIN_LOCK(&mbox->lock);

    mbox->first = mbox->last = mbox->avail = 0;
    mbox->size                             = size;
    INIT_COMPLETION(&mbox->not_empty);
    INIT_COMPLETION(&mbox->not_full);

    *mb = mbox;

    return ERR_OK;
}

/**
 * @brief 释放邮箱对象占用的内存
 *
 * @param[in] mb 邮箱句柄指针，为 NULL 或 SYS_MBOX_NULL 时直接返回
 *
 * @note 释放前不检查队列中残留的消息，消息可能被直接丢弃；属代码现状，本批仅登记不改。
 */

void sys_mbox_free(sys_mbox_t *mb)
{
    if ((mb != NULL) && (*mb != SYS_MBOX_NULL)) {
        struct sys_mbox *mbox = *mb;
        vmm_free(mbox);
    }
}

/**
 * @brief 非阻塞地向邮箱投递消息
 *
 * @details 在自旋锁保护下把消息写入环形队列尾部，队列已满时立即返回错误；
 *          投递成功后完成 not_empty 以唤醒等待者。
 *
 * @param[in] mb 邮箱句柄指针
 * @param[in] msg 待投递的消息指针
 *
 * @return ERR_OK 表示投递成功，ERR_MEM 表示邮箱已满
 */

err_t sys_mbox_trypost(sys_mbox_t *mb, void *msg)
{
    irq_flags_t      flags;
    struct sys_mbox *mbox;

    LWIP_ASSERT("invalid mbox", (mb != NULL) && (*mb != NULL));

    mbox = *mb;

    vmm_spin_lock_irq_save(&mbox->lock, flags);

    LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_trypost: mbox %p msg %p\n", (void *)mbox, (void *)msg));

    if (mbox->avail == mbox->size) {
        vmm_spin_unlock_irq_restore(&mbox->lock, flags);
        return ERR_MEM;
    }

    mbox->msg[mbox->last] = msg;

    mbox->last++;

    if (mbox->last == mbox->size) {
        mbox->last = 0;
    }

    mbox->avail++;

    vmm_spin_unlock_irq_restore(&mbox->lock, flags);

    vmm_completion_complete(&mbox->not_empty);

    return ERR_OK;
}

/**
 * @brief 阻塞地向邮箱投递消息
 *
 * @details 队列已满时在 not_full 完成量上等待，直到出现空闲槽位后再写入，
 *          写入完成后完成 not_empty 以唤醒等待者。
 *
 * @param[in] mb 邮箱句柄指针
 * @param[in] msg 待投递的消息指针
 */

void sys_mbox_post(sys_mbox_t *mb, void *msg)
{
    irq_flags_t      flags;
    struct sys_mbox *mbox;

    LWIP_ASSERT("invalid mbox", (mb != NULL) && (*mb != NULL));

    mbox = *mb;

    vmm_spin_lock_irq_save(&mbox->lock, flags);

    LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_post: mbox %p msg %p\n", (void *)mbox, (void *)msg));

    while (mbox->avail == mbox->size) {
        vmm_spin_unlock_irq_restore(&mbox->lock, flags);
        vmm_completion_wait(&mbox->not_full);
        vmm_spin_lock_irq_save(&mbox->lock, flags);
    }

    mbox->msg[mbox->last] = msg;

    mbox->last++;

    if (mbox->last >= mbox->size) {
        mbox->last = 0;
    }

    mbox->avail++;

    vmm_spin_unlock_irq_restore(&mbox->lock, flags);

    vmm_completion_complete(&mbox->not_empty);
}

/**
 * @brief 非阻塞地从邮箱取出一条消息
 *
 * @details 邮箱为空时立即返回 SYS_MBOX_EMPTY；取出成功后推进队头并完成
 *          not_full 以唤醒投递者。msg 为 NULL 时仅出队并丢弃消息。
 *
 * @param[in] mb 邮箱句柄指针
 * @param[out] msg 用于返回消息指针，可为 NULL 表示丢弃该消息
 *
 * @return 成功取出返回 0，邮箱为空返回 SYS_MBOX_EMPTY
 */

u32_t sys_arch_mbox_tryfetch(sys_mbox_t *mb, void **msg)
{
    irq_flags_t      flags;
    struct sys_mbox *mbox;

    LWIP_ASSERT("invalid mbox", (mb != NULL) && (*mb != NULL));

    mbox = *mb;

    vmm_spin_lock_irq_save(&mbox->lock, flags);

    if (!mbox->avail) {
        vmm_spin_unlock_irq_restore(&mbox->lock, flags);
        return SYS_MBOX_EMPTY;
    }

    if (msg != NULL) {
        LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_tryfetch: mbox %p msg %p\n", (void *)mbox, *msg));
        *msg = mbox->msg[mbox->first];
    } else {
        LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_tryfetch: mbox %p, null\n", (void *)mbox));
    }

    mbox->first++;

    if (mbox->first == mbox->size) {
        mbox->first = 0;
    }

    mbox->avail--;

    vmm_spin_unlock_irq_restore(&mbox->lock, flags);

    vmm_completion_complete(&mbox->not_full);

    return 0;
}

/**
 * @brief 从邮箱取出一条消息，支持超时
 *
 * @details 邮箱为空时在 not_empty 完成量上阻塞或限时等待，超时返回
 *          SYS_ARCH_TIMEOUT；成功后取出队头消息并完成 not_full 以唤醒投递者。
 *
 * @param[in] mb 邮箱句柄指针
 * @param[out] msg 用于返回消息指针，可为 NULL 表示丢弃该消息
 * @param[in] timeout 超时时间（毫秒），0 表示无限等待
 *
 * @return 正常取出时返回等待耗时，超时返回 SYS_ARCH_TIMEOUT
 *
 * @note 等待耗时按纳秒差换算，与 lwIP 期望的毫秒单位不一致；属代码现状，本批仅登记不改。
 */

u32_t sys_arch_mbox_fetch(sys_mbox_t *mb, void **msg, u32_t timeout)
{
    int              rc;
    uint64_t         time_avail;
    irq_flags_t      flags;
    struct sys_mbox *mbox;

    LWIP_ASSERT("invalid mbox", (mb != NULL) && (*mb != NULL));

    time_avail = timeout * 1000000ULL;
    mbox       = *mb;

    vmm_spin_lock_irq_save(&mbox->lock, flags);

    while (!mbox->avail) {
        vmm_spin_unlock_irq_restore(&mbox->lock, flags);

        if (timeout) {
            rc = vmm_completion_wait_timeout(&mbox->not_empty, &time_avail);
        } else {
            rc = vmm_completion_wait(&mbox->not_empty);
        }

        if (rc) {
            return SYS_ARCH_TIMEOUT;
        }

        vmm_spin_lock_irq_save(&mbox->lock, flags);
    }

    if (msg != NULL) {
        LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_fetch: mbox %p msg %p\n", (void *)mbox, *msg));
        *msg = mbox->msg[mbox->first];
    } else {
        LWIP_DEBUGF(SYS_DEBUG, ("sys_mbox_fetch: mbox %p, null msg\n", (void *)mbox));
    }

    mbox->first++;

    if (mbox->first == mbox->size) {
        mbox->first = 0;
    }

    mbox->avail--;

    vmm_spin_unlock_irq_restore(&mbox->lock, flags);

    vmm_completion_complete(&mbox->not_full);

    return ((uint64_t)timeout * 1000000ULL) - time_avail;
}

/**
 * @brief 判断邮箱句柄是否有效
 *
 * @param[in] mb 待检查的邮箱句柄指针
 *
 * @return 句柄指针及其指向的对象均非 NULL 时返回 1，否则返回 0
 */

int sys_mbox_valid(sys_mbox_t *mb)
{
    return ((mb != NULL) && (*mb != NULL));
}

/**
 * @brief 将邮箱句柄置为无效
 *
 * @param[in,out] mb 邮箱句柄指针，非 NULL 时被清空为 NULL
 */

void sys_mbox_set_invalid(sys_mbox_t *mb)
{
    if (mb != NULL) {
        *mb = NULL;
    }
}

struct sys_thread {
    double_list_t  head;
    const char    *name;
    lwip_thread_fn function;
    void          *arg;
    int            stacksize;
    int            prio;
    vmm_thread_t  *thread;
};

static double_list_t       st_list;
static struct vmm_spinlock st_list_lock;

/**
 * @brief 新建线程的入口包装函数
 *
 * @details 从参数中取出线程上下文并调用 lwIP 注册的用户回调。
 *
 * @param[in] data 指向 struct sys_thread 的线程上下文
 *
 * @return 恒返回 VMM_OK
 */

static int sys_thread_main(void *data)
{
    struct sys_thread *t = data;

    t->function(t->arg);

    return VMM_OK;
}

/**
 * @brief 创建并启动一个由 VMM 线程承载的 lwIP 线程
 *
 * @details 分配线程上下文、记录回调与参数，创建宿主线程后挂入全局线程链表，
 *          最后启动该线程。
 *
 * @param[in] name 线程名称
 * @param[in] function 线程入口函数
 * @param[in] arg 传给入口函数的参数
 * @param[in] stacksize 期望的栈大小（当前未使用）
 * @param[in] prio 期望的线程优先级（当前未使用）
 *
 * @return 新建线程的句柄；分配或创建失败时触发 panic
 *
 * @note stacksize 与 prio 被忽略，统一使用 VMM 默认优先级与时间片；属代码现状，本批仅登记不改。
 */

sys_thread_t sys_thread_new(const char *name, lwip_thread_fn function, void *arg, int stacksize, int prio)
{
    irq_flags_t        flags;
    struct sys_thread *st = NULL;

    st                    = vmm_zalloc(sizeof(struct sys_thread));

    if (!st) {
        vmm_panic("Failed to alloc sys_thread\n");
        return NULL;
    }

    INIT_LIST_HEAD(&st->head);
    st->name      = name;
    st->function  = function;
    st->arg       = arg;
    st->stacksize = stacksize;
    st->prio      = prio;

    st->thread    = vmm_threads_create(st->name, &sys_thread_main, st, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!st->thread) {
        vmm_panic("Failed to create thread.\n");
    }

    vmm_spin_lock_irq_save(&st_list_lock, flags);
    list_add_tail(&st->head, &st_list);
    vmm_spin_unlock_irq_restore(&st_list_lock, flags);

    vmm_threads_start(st->thread);

    return st;
}

/**
 * @brief 返回系统启动以来的毫秒计数（调度节拍）
 *
 * @return 由 VMM 定时器时间戳换算得到的毫秒数
 */

u32_t sys_jiffies(void)
{
    return udiv64(vmm_timer_timestamp(), 1000000ULL);
}

/**
 * @brief 返回当前时间，供 lwIP 计算各协议的定时超时
 *
 * @return 由 VMM 定时器时间戳换算得到的毫秒数
 */

u32_t sys_now(void)
{
    return udiv64(vmm_timer_timestamp(), 1000000ULL);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











void sys_init(void)
{
    INIT_LIST_HEAD(&st_list);
    INIT_SPIN_LOCK(&st_list_lock);
}
