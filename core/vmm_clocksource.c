/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file vmm_clocksource.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 时钟源（Clock Source）管理实现
 */

#include <arch_timer.h>
#include <libs/stringlib.h>
#include <vmm_clocksource.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/**
 * @brief 时钟源子系统控制结构
 */
struct vmm_clocksource_ctrl {
    vmm_spinlock_t                       lock;              /**< 保护时钟源链表的自旋锁 */
    double_list_t                        clock_src_list;    /**< 已注册时钟源的双向链表 */
    const struct vmm_device_tree_nodeid *clock_src_matches; /**< 时钟源设备树的节点 ID 匹配表 */
};

static struct vmm_clocksource_ctrl csctrl;

/**
 * @brief          获取时间计数器所用时钟源的频率
 *
 * @param[in]      tc 时钟计数器指针
 *
 * @return         时钟源频率（Hz）；参数非法时返回 0
 */
uint32_t vmm_timecounter_clocksource_frequency(vmm_timecounter_t *tc)
{
    return (tc && tc->cs) ? tc->cs->freq : 0;
}

#if defined(CONFIG_PROFILE)
/**
 * @brief          性能分析专用的时间计数器读取接口
 *
 * @param[in]      tc 时钟计数器指针
 *
 * @return         当前时间计数值（纳秒）；参数非法时返回 0
 *
 * @note           本函数不更新 tc 的 cycles_last 与 nsec 成员，
 *                 避免性能分析期间修改结构体成员导致系统挂死，
 *                 仅供性能分析场景使用
 */
uint64_t __notrace vmm_timecounter_read_for_profile(vmm_timecounter_t *tc)
{
    uint64_t cycles_now;
    uint64_t cycles_delta;
    uint64_t ns_offset;

    if (!tc || !tc->cs) {
        return 0;
    }

    cycles_now   = tc->cs->read(tc->cs);
    cycles_delta = (cycles_now - tc->cycles_last) & tc->cs->mask;
    ns_offset    = vmm_clocksource_delta2nsecs(cycles_delta, tc->cs->mult, tc->cs->shift);

    return tc->nsec + ns_offset;
}
#endif

/**
 * @brief          读取时间计数器当前值
 *
 * @param[in]      tc 时钟计数器指针
 *
 * @return         当前时间计数值（纳秒）；参数非法时返回 0
 *
 * @note           读取后会把 cycles_last 更新为本次硬件计数值，
 *                 并累加 nsec
 */
uint64_t vmm_timecounter_read(vmm_timecounter_t *tc)
{
    uint64_t cycles_now;
    uint64_t cycles_delta;
    uint64_t ns_offset;

    if (!tc || !tc->cs) {
        return 0;
    }

    cycles_now      = tc->cs->read(tc->cs);
    cycles_delta    = (cycles_now - tc->cycles_last) & tc->cs->mask;
    tc->cycles_last = cycles_now;

    ns_offset       = vmm_clocksource_delta2nsecs(cycles_delta, tc->cs->mult, tc->cs->shift);
    tc->nsec += ns_offset;

    return tc->nsec;
}

/**
 * @brief          启动时间计数器
 *
 * @param[in]      tc 时钟计数器指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 *
 * @note           仅当时钟源提供了 enable 回调时才会调用硬件
 */
int vmm_timecounter_start(vmm_timecounter_t *tc)
{
    if (!tc || !tc->cs) {
        return VMM_ERR_FAIL;
    }

    if (tc->cs->enable != NULL) {
        tc->cs->enable(tc->cs);
    }

    return VMM_OK;
}

/**
 * @brief          停止时间计数器
 *
 * @param[in]      tc 时钟计数器指针
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 *
 * @note           仅当时钟源提供了 disable 回调时才会调用硬件
 */
int vmm_timecounter_stop(vmm_timecounter_t *tc)
{
    if (!tc || !tc->cs) {
        return VMM_ERR_FAIL;
    }

    if (tc->cs->disable != NULL) {
        tc->cs->disable(tc->cs);
    }

    return VMM_OK;
}

/**
 * @brief          初始化时间计数器
 *
 * @param[in]      tc         时钟计数器指针
 * @param[in]      cs         关联的时钟源结构体指针
 * @param[in]      start_nsec 初始时间值（纳秒）
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 */
int vmm_timecounter_init(vmm_timecounter_t *tc, vmm_clocksource_t *cs, uint64_t start_nsec)
{
    if (!tc || !cs) {
        return VMM_ERR_FAIL;
    }

    tc->cs          = cs;
    tc->cycles_last = cs->read(cs);
    tc->nsec        = start_nsec;

    return VMM_OK;
}

/**
 * @brief          注册一个时钟源
 *
 * @param[in]      cs 待注册的时钟源结构体指针
 *
 * @return         VMM_OK 表示注册成功；VMM_ERR_FAIL 表示 cs 为空
 *                 或同名时钟源已存在
 *
 * @note           以名称作为唯一性判断依据
 */
int vmm_clocksource_register(vmm_clocksource_t *cs)
{
    bool               found;
    irq_flags_t        flags;
    vmm_clocksource_t *cst;

    if (!cs) {
        return VMM_ERR_FAIL;
    }

    cst   = NULL;
    found = FALSE;

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    list_for_each_entry(cst, &csctrl.clock_src_list, head)
    {
        if (strcmp(cst->name, cs->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_spin_unlock_irq_restore(&csctrl.lock, flags);
        return VMM_ERR_FAIL;
    }

    INIT_LIST_HEAD(&cs->head);
    list_add_tail(&cs->head, &csctrl.clock_src_list);

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    return VMM_OK;
}

/**
 * @brief          注销一个时钟源
 *
 * @param[in]      cs 待注销的时钟源结构体指针
 *
 * @return         VMM_OK 表示注销成功；VMM_ERR_FAIL 表示 cs 为空
 *                 或时钟源链表为空；VMM_ERR_NOTAVAIL 表示该
 *                 时钟源未注册
 */
int vmm_clocksource_unregister(vmm_clocksource_t *cs)
{
    bool               found;
    irq_flags_t        flags;
    vmm_clocksource_t *cst;

    if (!cs) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    if (list_empty(&csctrl.clock_src_list) != 0) {
        vmm_spin_unlock_irq_restore(&csctrl.lock, flags);
        return VMM_ERR_FAIL;
    }

    cst   = NULL;
    found = FALSE;
    list_for_each_entry(cst, &csctrl.clock_src_list, head)
    {
        if (strcmp(cst->name, cs->name) == 0) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_spin_unlock_irq_restore(&csctrl.lock, flags);
        return VMM_ERR_NOTAVAIL;
    }

    list_del(&cs->head);

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    return VMM_OK;
}

/**
 * @brief          获取评级最高的时钟源
 *
 * @return         评级最高的时钟源结构体指针；无已注册时钟源
 *                 时返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_best(void)
{
    int                rating = 0;
    irq_flags_t        flags;
    vmm_clocksource_t *cs      = NULL;
    vmm_clocksource_t *best_cs = NULL;

    cs                         = NULL;
    best_cs                    = NULL;

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    list_for_each_entry(cs, &csctrl.clock_src_list, head)
    {
        if (cs->rating > rating) {
            best_cs = cs;
            rating  = cs->rating;
        }
    }

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    return best_cs;
}

/**
 * @brief          按名称查找时钟源
 *
 * @param[in]      name 时钟源名称字符串
 *
 * @return         匹配的时钟源结构体指针；未找到或参数非法时
 *                 返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_find(const char *name)
{
    bool               found;
    irq_flags_t        flags;
    vmm_clocksource_t *cs;

    if (!name) {
        return NULL;
    }

    found = FALSE;
    cs    = NULL;

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    list_for_each_entry(cs, &csctrl.clock_src_list, head)
    {
        if (strcmp(cs->name, name) == 0) {
            found = TRUE;
            break;
        }
    }

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return cs;
}

/**
 * @brief          按索引获取已注册的时钟源
 *
 * @param[in]      index 时钟源链表中的索引（从 0 开始）
 *
 * @return         时钟源结构体指针；索引越界时返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_get(int index)
{
    bool               found;
    irq_flags_t        flags;
    vmm_clocksource_t *cs;

    if (index < 0) {
        return NULL;
    }

    cs    = NULL;
    found = FALSE;

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    list_for_each_entry(cs, &csctrl.clock_src_list, head)
    {
        if (!index) {
            found = TRUE;
            break;
        }

        index--;
    }

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    if (!found) {
        return NULL;
    }

    return cs;
}

/**
 * @brief          获取已注册时钟源的数量
 *
 * @return         时钟源子系统中的时钟源数量
 */
uint32_t vmm_clocksource_count(void)
{
    uint32_t           retval = 0;
    irq_flags_t        flags;
    vmm_clocksource_t *cs;

    vmm_spin_lock_irq_save(&csctrl.lock, flags);

    list_for_each_entry(cs, &csctrl.clock_src_list, head)
    {
        retval++;
    }

    vmm_spin_unlock_irq_restore(&csctrl.lock, flags);

    return retval;
}

/**
 * @brief          架构特定的时钟源初始化（弱函数）
 *
 * @return         VMM_OK 表示成功；失败返回错误码
 *
 * @note           架构未提供实现时使用本默认弱函数，直接返回 VMM_OK
 */
int __init __weak arch_clocksource_init(void)
{
    /* 默认弱实现：架构未提供时钟源初始化时使用 */
    return VMM_OK;
}

/**
 * @brief          设备树节点匹配回调：初始化匹配到的时钟源节点
 *
 * @param[in]      node  匹配到的设备树节点指针
 * @param[in]      match 匹配的节点 ID 表项指针，其 data 字段为
 *                       该节点的时钟源初始化回调
 * @param[in]      data  用户数据指针（未使用）
 *
 * @note           仅当匹配表项提供了初始化回调时才执行初始化，
 *                 并在详细模式下打印失败信息
 */
static void __init clocksource_nidtable_found(vmm_device_tree_node_t *node, const struct vmm_device_tree_nodeid *match, void *data)
{
    int                    err;
    vmm_clocksource_init_t init_fn = match->data;

    if (!init_fn) {
        return;
    }

    err = init_fn(node);
#ifdef CONFIG_VERBOSE_MODE

    if (err) {
        vmm_printf("%s: Init %s node failed (error %d)\n", __func__, node->name, err);
    }

#else
    (void)err;
#endif
}

/**
 * @brief          初始化时钟源子系统
 *
 * @return         VMM_OK 表示初始化成功；否则返回架构初始化错误码
 */
int __init vmm_clocksource_init(void)
{
    int rc;

    /* 初始化时钟源链表锁 */
    INIT_SPIN_LOCK(&csctrl.lock);

    /* 初始化时钟源链表 */
    INIT_LIST_HEAD(&csctrl.clock_src_list);

    /* 从节点 ID 表创建时钟源匹配表 */
    csctrl.clock_src_matches = vmm_device_tree_nidtable_create_matches("clocksource");

    /* 初始化架构相关的时钟源 */
    if ((rc = arch_clocksource_init())) {
        return rc;
    }

    /* 探测所有匹配 "clocksource" 节点 ID 表的设备树节点 */
    if (csctrl.clock_src_matches != NULL) {
        vmm_device_tree_iterate_matching(NULL, csctrl.clock_src_matches, clocksource_nidtable_found, NULL);
    }

    return VMM_OK;
}
