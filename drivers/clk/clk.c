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
 * @file clk.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用时钟框架（Common Clock Framework）核心实现：负责时钟注册与注销、
 * 准备与使能引用计数、频率与父时钟切换，以及设备树时钟提供者查询
 *
 * Adapted from linux/drivers/clk/clk.c
 *
 * Copyright (C) 2010-2011 Canonical Ltd <jeremy.kerr@canonical.com>
 * Copyright (C) 2011-2012 Linaro Ltd <mturquette@linaro.org>
 *
 * The original source is licensed under GPL.
 */

#include <drv/clk-provider.h>
#include <drv/clk.h>
#include <drv/clk/clk-conf.h>
#include <libs/list.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <libs/xref.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>
#include <vmm_notifier.h>
#include <vmm_params.h>
#include <vmm_scheduler.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#include <linux/clkdev.h>

#include "clk.h"

/**
 * @brief 保护时钟使能状态与使能引用计数的全局自旋锁
 *
 * 所有对 enable_count 与 ops->enable/disable 的修改都必须持有该锁，
 * 由 clock_enable_lock 与 clock_enable_unlock 成对操作。
 */
static DEFINE_SPINLOCK(enable_lock);
/**
 * @brief 保护时钟树拓扑、准备计数与频率计算的全局自旋锁
 *
 * 递归准备、父时钟切换、频率重算以及时钟树遍历都在该锁下进行，
 * 由 clock_prepare_lock 与 clock_prepare_unlock 成对操作。
 */
static DEFINE_SPINLOCK(prepare_lock);

/**
 * @brief 记录当前持有 prepare_lock 的 vcpu，用于实现同 vcpu 重入
 *
 * 锁空闲时为 NULL；重入时由 clock_prepare_lock 递增 prepare_refcnt 而不真正加锁。
 */
static vmm_vcpu_t *prepare_owner;
/**
 * @brief 记录当前持有 enable_lock 的 vcpu，用于实现同 vcpu 重入
 *
 * 锁空闲时为 NULL；clock_enable_unlock 在计数归零时将其清空并恢复中断。
 */
static vmm_vcpu_t *enable_owner;

/**
 * @brief prepare_lock 的同 vcpu 重入计数，0 表示无人持有
 */
static int prepare_refcnt;
/**
 * @brief enable_lock 的同 vcpu 重入计数，0 表示无人持有
 */
static int enable_refcnt;

/**
 * @brief 根时钟链表：没有任何父时钟的时钟挂在这里
 */
static HLIST_HEAD(clock_root_list);
/**
 * @brief 孤儿时钟链表：父时钟尚未注册的时钟挂在这里，待父时钟出现后被收养
 */
static HLIST_HEAD(clock_orphan_list);
/**
 * @brief 已注册的时钟频率变更通知器链表，由 prepare_lock 保护
 */
static LIST_HEAD(clock_notifier_list);

/***    private data structures    ***/

/**
 * @struct clock_core
 * @brief 每个硬件时钟在框架中的核心对象，被所有消费者句柄共享
 *
 * 成员说明：
 * - name：时钟名，注册时从 hw->init->name 复制一份
 * - ops：硬件操作集，时钟注销后整体替换为 clock_nodrv_ops 空实现
 * - hw：回指所属的 clock_hw，取名字、取父时钟等操作都经由它
 * - dev：关联设备指针，仅当设备启用运行时电源管理时非空
 * - parent：当前父时钟核心，根时钟与孤儿时钟为 NULL
 * - parent_names：候选父时钟名字数组的本地副本，避免 __initdata 失效
 * - parents：候选父时钟核心指针缓存，按索引惰性查找后回填
 * - num_parents：候选父时钟个数
 * - new_parent_index：频率变更时目标父时钟在候选数组中的下标
 * - rate：缓存的当前频率，NOCACHE 标志下会被重算覆盖
 * - req_rate：最近一次由用户请求的频率，用于改父后恢复
 * - new_rate：频率变更过程中计算出的目标频率
 * - new_parent：频率变更过程中待切换到的父时钟
 * - new_child：反向指针，让新父时钟在遍历时把本时钟纳入通知范围
 * - flags：CLK_ 系列行为标志
 * - orphan：父时钟尚未注册时为 true
 * - enable_count：使能引用计数，受 enable_lock 保护
 * - prepare_count：准备引用计数，受 prepare_lock 保护
 * - min_rate：framework 级频率下限
 * - max_rate：framework 级频率上限
 * - accuracy：频率精度偏差，0 表示理想时钟
 * - phase：相位偏移，单位为度
 * - children：子时钟链表头
 * - child_node：挂入父时钟 children 或根、孤儿链表的节点
 * - clks：所有使用本时钟的消费者句柄链表头
 * - notifier_count：已注册的频率变更通知器个数
 * - ref：生命周期引用计数，归零时由 __clock_release 释放内存
 */
struct clock_core {
    const char             *name;
    const struct clock_ops *ops;
    struct clock_hw        *hw;
    vmm_device_t           *dev;
    struct clock_core      *parent;
    const char            **parent_names;
    struct clock_core     **parents;
    uint8_t                 num_parents;
    uint8_t                 new_parent_index;
    uint64_t                rate;
    uint64_t                req_rate;
    uint64_t                new_rate;
    struct clock_core      *new_parent;
    struct clock_core      *new_child;
    uint64_t                flags;
    bool                    orphan;
    uint32_t                enable_count;
    uint32_t                prepare_count;
    uint64_t                min_rate;
    uint64_t                max_rate;
    uint64_t                accuracy;
    int                     phase;
    struct hlist_head       children;
    struct hlist_node       child_node;
    struct hlist_head       clks;
    uint32_t                notifier_count;
    struct xref             ref;
};

/**
 * @struct clk
 * @brief 时钟消费者句柄，同一 clock_core 可对应多个句柄
 *
 * 成员说明：
 * - core：指向被共享的时钟核心对象
 * - dev_id：申请者设备标识，仅用于日志
 * - con_id：连接标识字符串，创建时复制，释放句柄时一并释放
 * - min_rate：该消费者可接受的频率下限，参与整体边界计算
 * - max_rate：该消费者可接受的频率上限，参与整体边界计算
 * - clks_node：挂入 core->clks 链表的节点
 */
struct clk {
    struct clock_core *core;
    const char        *dev_id;
    const char        *con_id;
    uint64_t           min_rate;
    uint64_t           max_rate;
    struct hlist_node  clks_node;
};

/**
 * @brief 断言调用方已持有指定自旋锁，否则触发 BUG_ON
 * - x：自旋锁指针
 *
 * 仅用于调试期的一致性检查；展开后是一条语句（自带分号），
 * 不能当作表达式使用，关锁检查的构建里也不提供任何运行时返回值。
 */
#define lockdep_assert_held(x) BUG_ON(!vmm_spin_lock_check(x))

/***           runtime pm          ***/
/**
 * @brief 判断设备是否启用运行时电源管理
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 1，表示运行时电源管理恒可用
 *
 * Xvisor 不做设备级上下电，因此这里是对 Linux 运行时 PM 接口的退化实现。
 */
static int pm_runtime_enabled(vmm_device_t *dev)
{
    return 1;
}

/**
 * @brief 同步获取设备运行时 PM 引用（退化桩）
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 0，表示成功
 */
static inline int pm_runtime_get_sync(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief 同步释放设备运行时 PM 引用（退化桩）
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 0，表示成功
 */
static inline int pm_runtime_put_sync(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief 异步释放设备运行时 PM 引用（退化桩）
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 0，表示成功
 */
static inline int pm_runtime_put(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief 仅增加引用计数而不唤醒设备（退化桩）
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 0，表示成功
 */
static inline int pm_runtime_get_noresume(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief 查询设备是否处于运行时活跃状态
 * @param[in] dev: 目标设备，本实现忽略该入参
 * @return 恒返回 1，表示设备恒为活跃
 */
static inline int pm_runtime_active(vmm_device_t *dev)
{
    return 1;
}

/**
 * @brief 为时钟所属设备获取运行时 PM 引用
 * @param[in] core: 目标时钟核心
 * @return core 没有关联设备时返回 0；否则返回底层获取结果，负值原样传出，正值折算为 0
 *
 * 该函数不加锁，只在设备指针已经由注册流程填写完毕后使用。
 */
static int clock_pm_runtime_get(struct clock_core *core)
{
    int ret = 0;

    if (!core->dev) {
        return 0;
    }

    ret = pm_runtime_get_sync(core->dev);
    return ret < 0 ? ret : 0;
}

/**
 * @brief 释放 clock_pm_runtime_get 取得的运行时 PM 引用
 * @param[in] core: 目标时钟核心
 *
 * core 没有关联设备时直接返回，否则调用同步释放接口。
 */
static void clock_pm_runtime_put(struct clock_core *core)
{
    if (!core->dev) {
        return;
    }

    pm_runtime_put_sync(core->dev);
}

/***           locking             ***/
/**
 * @brief 获取全局 prepare 自旋锁，允许同一 vcpu 重入
 *
 * 先尝试非阻塞加锁：失败且当前 vcpu 已是持有者时只递增 prepare_refcnt 后返回；
 * 否则阻塞加锁。首次真正拿到锁时用 WARN_ON 校验 owner 为空且引用计数为 0，
 * 再把 owner 置为当前 vcpu、引用计数置 1。
 */
static void clock_prepare_lock(void)
{
    if (!vmm_spin_trylock(&prepare_lock)) {
        if (prepare_owner == vmm_scheduler_current_vcpu()) {
            prepare_refcnt++;
            return;
        }

        vmm_spin_lock(&prepare_lock);
    }

    WARN_ON(prepare_owner != NULL);
    WARN_ON(prepare_refcnt != 0);
    prepare_owner  = vmm_scheduler_current_vcpu();
    prepare_refcnt = 1;
}

/**
 * @brief 释放全局 prepare 自旋锁并递减重入计数
 *
 * 先用 WARN_ON 校验当前 vcpu 确实是持有者且计数非 0；计数递减后仍大于 0 说明
 * 是重入层，直接返回；归零时才清空 owner 并真正解锁。
 */
static void clock_prepare_unlock(void)
{
    WARN_ON(prepare_owner != vmm_scheduler_current_vcpu());
    WARN_ON(prepare_refcnt == 0);

    if (--prepare_refcnt) {
        return;
    }

    prepare_owner = NULL;
    vmm_spin_unlock(&prepare_lock);
}

/**
 * @brief 获取全局 enable 自旋锁并关闭本地中断，允许同一 vcpu 重入
 * @return 关中断前的标志字，必须原样交给 clock_enable_unlock 恢复
 *
 * 先尝试带关中断的非阻塞加锁：失败且当前 vcpu 已是持有者时只递增 enable_refcnt，
 * 并直接返回本次保存的标志字；否则阻塞加锁。首次真正拿到锁时校验 owner 与计数，
 * 再记录 owner、把计数置 1。
 */
static uint64_t clock_enable_lock(void)
{
    uint64_t flags;

    if (!vmm_spin_trylock_irq_save(&enable_lock, flags)) {
        if (enable_owner == vmm_scheduler_current_vcpu()) {
            enable_refcnt++;
            return flags;
        }

        vmm_spin_lock_irq_save(&enable_lock, flags);
    }

    WARN_ON(enable_owner != NULL);
    WARN_ON(enable_refcnt != 0);
    enable_owner  = vmm_scheduler_current_vcpu();
    enable_refcnt = 1;
    return flags;
}

/**
 * @brief 释放全局 enable 自旋锁并恢复中断状态
 * @param[in] flags: clock_enable_lock 返回的标志字
 *
 * 先校验当前 vcpu 是持有者且计数非 0；递减后仍大于 0 表示重入层，直接返回；
 * 归零时才清空 owner、解锁并恢复 flags 中的中断状态。
 */
static void clock_enable_unlock(uint64_t flags)
{
    WARN_ON(enable_owner != vmm_scheduler_current_vcpu());
    WARN_ON(enable_refcnt == 0);

    if (--enable_refcnt) {
        return;
    }

    enable_owner = NULL;
    vmm_spin_unlock_irq_restore(&enable_lock, flags);
}

/**
 * @brief 查询时钟是否已经准备（prepare）
 * @param[in] core: 目标时钟核心
 * @return 已准备返回 true，否则返回 false
 *
 * 操作集没有 is_prepared 回调时退化为直接读软件 prepare_count；否则先获取设备
 * 运行时 PM 引用，调用回调后立即释放引用，获取引用失败时返回 false。
 */
static bool clock_core_is_prepared(struct clock_core *core)
{
    bool ret = false;

    /*
     * .is_prepared is optional for clocks that can prepare
     * fall back to software usage counter if it is missing
     */
    if (!core->ops->is_prepared) {
        return core->prepare_count;
    }

    if (!clock_pm_runtime_get(core)) {
        ret = core->ops->is_prepared(core->hw);
        clock_pm_runtime_put(core);
    }

    return ret;
}

/**
 * @brief 查询时钟是否已经使能（enable）
 * @param[in] core: 目标时钟核心
 * @return 已使能返回 true，否则返回 false
 *
 * 操作集没有 is_enabled 回调时退化为直接读软件 enable_count；否则先调用
 * pm_runtime_get_noresume，若设备并不活跃则假定时钟未使能并跳到收尾分支，
 * 活跃时才读取硬件状态，最后统一释放运行时 PM 引用。
 */
static bool clock_core_is_enabled(struct clock_core *core)
{
    bool ret = false;

    /*
     * .is_enabled is only mandatory for clocks that gate
     * fall back to software usage counter if .is_enabled is missing
     */
    if (!core->ops->is_enabled) {
        return core->enable_count;
    }

    /*
     * Check if clock controller's device is runtime active before
     * calling .is_enabled callback. If not, assume that clock is
     * disabled, because we might be called from atomic context, from
     * which pm_runtime_get() is not allowed.
     * This function is called mainly from clock_disable_unused_subtree,
     * which ensures proper runtime pm activation of controller before
     * taking enable spinlock, but the below check is needed if one tries
     * to call it from other places.
     */
    if (core->dev) {
        pm_runtime_get_noresume(core->dev);

        if (!pm_runtime_active(core->dev)) {
            ret = false;
            goto done;
        }
    }

    ret = core->ops->is_enabled(core->hw);
done:

    if (core->dev) {
        pm_runtime_put(core->dev);
    }

    return ret;
}

/***    helper functions   ***/

/**
 * @brief 取消费者句柄对应的时钟名
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return 时钟名指针；clk 为 NULL 时返回 NULL
 */
const char *__clock_get_name(const struct clk *clk)
{
    return !clk ? NULL : clk->core->name;
}

VMM_ERR_XPORT_SYMBOL(__clock_get_name);

/**
 * @brief 取硬件时钟名
 * @param[in] hw: 硬件时钟描述
 * @return 时钟名指针，直接引用 core->name，不做空指针检查
 */
const char *clock_hw_get_name(const struct clock_hw *hw)
{
    return hw->core->name;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_name);

/**
 * @brief 由消费者句柄取底层硬件时钟描述
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return 硬件时钟指针；clk 为 NULL 时返回 NULL
 */
struct clock_hw *__clock_get_hw(struct clk *clk)
{
    return !clk ? NULL : clk->core->hw;
}

VMM_ERR_XPORT_SYMBOL(__clock_get_hw);

/**
 * @brief 取候选父时钟个数
 * @param[in] hw: 硬件时钟描述
 * @return core->num_parents 的值
 */
uint32_t clock_hw_get_num_parents(const struct clock_hw *hw)
{
    return hw->core->num_parents;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_num_parents);

/**
 * @brief 取当前父时钟的硬件描述
 * @param[in] hw: 硬件时钟描述
 * @return 父时钟硬件描述；根时钟或孤儿时钟返回 NULL
 */
struct clock_hw *clock_hw_get_parent(const struct clock_hw *hw)
{
    return hw->core->parent ? hw->core->parent->hw : NULL;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_parent);

/**
 * @brief 在一棵时钟子树中按名字深度优先查找时钟核心
 * @param[in] name: 目标时钟名
 * @param[in] core: 子树根时钟核心
 * @return 找到则返回首个匹配的时钟核心，否则返回 NULL
 *
 * 先比较自身名字，再按 children 链表顺序递归子时钟，命中即返回。
 */
static struct clock_core *__clock_lookup_subtree(const char *name, struct clock_core *core)
{
    struct clock_core *child;
    struct clock_core *ret;

    if (!strcmp(core->name, name)) {
        return core;
    }

    hlist_for_each_entry(child, &core->children, child_node)
    {
        ret = __clock_lookup_subtree(name, child);

        if (ret) {
            return ret;
        }
    }

    return NULL;
}

/**
 * @brief 在整个时钟树中按名字查找时钟核心
 * @param[in] name: 目标时钟名，允许为 NULL
 * @return 找到则返回对应时钟核心，否则返回 NULL
 *
 * 先遍历 clock_root_list 中每棵树做深度优先搜索，未命中再搜索 clock_orphan_list，
 * 保证未接入父时钟的孤儿时钟也能被找到。函数本身不加锁，调用者需持有 prepare_lock。
 */
static struct clock_core *clock_core_lookup(const char *name)
{
    struct clock_core *root_clock;
    struct clock_core *ret;

    if (!name) {
        return NULL;
    }

    /* search the 'proper' clk tree first */
    hlist_for_each_entry(root_clock, &clock_root_list, child_node)
    {
        ret = __clock_lookup_subtree(name, root_clock);

        if (ret) {
            return ret;
        }
    }

    /* if not found, then search the orphan tree */
    hlist_for_each_entry(root_clock, &clock_orphan_list, child_node)
    {
        ret = __clock_lookup_subtree(name, root_clock);

        if (ret) {
            return ret;
        }
    }

    return NULL;
}

/**
 * @brief 按索引取候选父时钟核心，并惰性回填缓存
 * @param[in] core: 目标时钟核心
 * @param[in] index: 候选父时钟下标
 * @return 父时钟核心；core 为空或下标越界返回 NULL
 *
 * parents 数组中该项为空时，用 parent_names 中同名条目查树并写回缓存，
 * 后续调用直接命中缓存。不加锁，调用者需持有 prepare_lock。
 */
static struct clock_core *clock_core_get_parent_by_index(struct clock_core *core, uint8_t index)
{
    if (!core || index >= core->num_parents) {
        return NULL;
    }

    if (!core->parents[index]) {
        core->parents[index] = clock_core_lookup(core->parent_names[index]);
    }

    return core->parents[index];
}

/**
 * @brief 按索引取候选父时钟的硬件描述
 * @param[in] hw: 目标硬件时钟
 * @param[in] index: 候选父时钟下标
 * @return 父时钟硬件描述；取值失败返回 NULL
 *
 * 内部走 clock_core_get_parent_by_index，因此可能触发一次按名字的时钟树查找。
 */
struct clock_hw *clock_hw_get_parent_by_index(const struct clock_hw *hw, uint32_t index)
{
    struct clock_core *parent;

    parent = clock_core_get_parent_by_index(hw->core, index);

    return !parent ? NULL : parent->hw;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_parent_by_index);

/**
 * @brief 取时钟的使能引用计数
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return 使能计数；clk 为 NULL 时返回 0
 */
uint32_t __clock_get_enable_count(struct clk *clk)
{
    return !clk ? 0 : clk->core->enable_count;
}

/**
 * @brief 不加锁读取时钟的缓存频率
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 缓存频率；core 为 NULL 返回 0；有候选父时钟但父尚未解析（孤儿）也返回 0
 *
 * 只读 core->rate 与 core->parent，不触发任何硬件重算，调用者自行保证锁语义。
 */
static uint64_t clock_core_get_rate_nolock(struct clock_core *core)
{
    uint64_t ret;

    if (!core) {
        ret = 0;
        goto out;
    }

    ret = core->rate;

    if (!core->num_parents) {
        goto out;
    }

    if (!core->parent) {
        ret = 0;
    }

out:
    return ret;
}

/**
 * @brief 取硬件时钟的缓存频率
 * @param[in] hw: 目标硬件时钟
 * @return 缓存频率，孤儿时钟返回 0
 */
uint64_t clock_hw_get_rate(const struct clock_hw *hw)
{
    return clock_core_get_rate_nolock(hw->core);
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_rate);

/**
 * @brief 不加锁读取时钟的精度偏差
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 精度值；core 为 NULL 时返回 0
 */
static uint64_t __clock_get_accuracy(struct clock_core *core)
{
    if (!core) {
        return 0;
    }

    return core->accuracy;
}

/**
 * @brief 取消费者句柄对应时钟的行为标志
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return CLK_ 系列标志位；clk 为 NULL 时返回 0
 */
uint64_t __clock_get_flags(struct clk *clk)
{
    return !clk ? 0 : clk->core->flags;
}

VMM_ERR_XPORT_SYMBOL(__clock_get_flags);

/**
 * @brief 取硬件时钟的行为标志
 * @param[in] hw: 目标硬件时钟
 * @return CLK_ 系列标志位
 */
uint64_t clock_hw_get_flags(const struct clock_hw *hw)
{
    return hw->core->flags;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_get_flags);

/**
 * @brief 查询硬件时钟是否已准备
 * @param[in] hw: 目标硬件时钟
 * @return 已准备返回 true
 */
bool clock_hw_is_prepared(const struct clock_hw *hw)
{
    return clock_core_is_prepared(hw->core);
}

/**
 * @brief 查询硬件时钟是否已使能
 * @param[in] hw: 目标硬件时钟
 * @return 已使能返回 true
 */
bool clock_hw_is_enabled(const struct clock_hw *hw)
{
    return clock_core_is_enabled(hw->core);
}

/**
 * @brief 查询消费者句柄对应时钟是否已使能
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return 已使能返回 true；clk 为 NULL 时返回 false
 *
 * 判定逻辑与 clock_hw_is_enabled 相同，均会视需要在设备活跃时读取硬件状态。
 */
bool __clock_is_enabled(struct clk *clk)
{
    if (!clk) {
        return false;
    }

    return clock_core_is_enabled(clk->core);
}

VMM_ERR_XPORT_SYMBOL(__clock_is_enabled);

/**
 * @brief 判断某个候选频率是否比当前最优频率更接近目标频率
 * @param[in] rate: 目标频率
 * @param[in] now: 候选频率
 * @param[in] best: 当前最优频率
 * @param[in] flags: 选择策略标志
 * @return 候选更优返回 true
 *
 * 带 CLK_MUX_ROUND_CLOSEST 时比较与目标频率之差的绝对值；否则要求候选不超过
 * 目标频率且严格大于当前最优，即取不超过目标的最大值。当前最优为 0 时任何
 * 有效候选都会胜出。
 */
static bool mux_is_better_rate(uint64_t rate, uint64_t now, uint64_t best, uint64_t flags)
{
    if (flags & CLK_MUX_ROUND_CLOSEST) {
        return abs(now - rate) < abs(best - rate);
    }

    return now <= rate && now > best;
}

/**
 * @brief 为多路选择器时钟挑选最能满足目标频率的父时钟
 * @param[in] hw: 待选父的目标时钟硬件描述
 * @param[in,out] req: 频率请求，入参为目标频率与上下限，出参被写回最优父时钟与频率
 * @param[in] flags: 选择策略标志，CLK_MUX_ROUND_CLOSEST 表示取最接近值
 * @return 成功返回 0；找不到任何可用父时钟时返回 VMM_ERR_INVALID
 *
 * 设置 CLK_SET_RATE_NO_REPARENT 时不改父：若同时设置 CLK_SET_RATE_PARENT，则把请求
 * 原样转发给当前父时钟决定（父为空时传 NULL，频率归零），否则直接取当前父时钟的
 * 缓存频率（无父则取自身频率）作为结果，随后跳到收尾。
 *
 * 未设置该标志时按候选父时钟下标顺序遍历：设置 CLK_SET_RATE_PARENT 的时钟对每个
 * 父重新发起确定频率请求并跳过返回错误的候选，否则直接取父的缓存频率；再用
 * mux_is_better_rate 选出更优者。遍历结束没有任何候选时返回错误。
 *
 * 收尾处把选中父时钟的硬件描述、父频率与结果频率一并写回 req。
 */
static int clock_mux_determine_rate_flags(struct clock_hw *hw, struct clock_rate_request *req, uint64_t flags)
{
    struct clock_core        *core = hw->core, *parent, *best_parent = NULL;
    int                       i, num_parents, ret;
    uint64_t                  best       = 0;
    struct clock_rate_request parent_req = *req;

    /* if NO_REPARENT flag set, pass through to current parent */
    if (core->flags & CLK_SET_RATE_NO_REPARENT) {
        parent = core->parent;

        if (core->flags & CLK_SET_RATE_PARENT) {
            ret = __clock_determine_rate(parent ? parent->hw : NULL, &parent_req);

            if (ret) {
                return ret;
            }

            best = parent_req.rate;
        } else if (parent) {
            best = clock_core_get_rate_nolock(parent);
        } else {
            best = clock_core_get_rate_nolock(core);
        }

        goto out;
    }

    /* find the parent that can provide the fastest rate <= rate */
    num_parents = core->num_parents;

    for (i = 0; i < num_parents; i++) {
        parent = clock_core_get_parent_by_index(core, i);

        if (!parent) {
            continue;
        }

        if (core->flags & CLK_SET_RATE_PARENT) {
            parent_req = *req;
            ret        = __clock_determine_rate(parent->hw, &parent_req);

            if (ret) {
                continue;
            }
        } else {
            parent_req.rate = clock_core_get_rate_nolock(parent);
        }

        if (mux_is_better_rate(req->rate, parent_req.rate, best, flags)) {
            best_parent = parent;
            best        = parent_req.rate;
        }
    }

    if (!best_parent) {
        return VMM_ERR_INVALID;
    }

out:

    if (best_parent) {
        req->best_parent_hw = best_parent->hw;
    }

    req->best_parent_rate = best;
    req->rate             = best;

    return 0;
}

/**
 * @brief 按名字查找时钟并返回其默认消费者句柄
 * @param[in] name: 目标时钟名
 * @return 时钟句柄；未找到返回 NULL
 */
struct clk *__clock_lookup(const char *name)
{
    struct clock_core *core = clock_core_lookup(name);

    return !core ? NULL : core->hw->clk;
}

/**
 * @brief 汇总时钟自身与所有消费者句柄的频率上下限
 * @param[in] core: 目标时钟核心
 * @param[out] min_rate: 输出下限，取 framework 下限与各句柄下限的最大值
 * @param[out] max_rate: 输出上限，取 framework 上限与各句柄上限的最小值
 *
 * 先写入 core 上的 min_rate 与 max_rate，再分两趟遍历 core->clks 链表分别抬高下限、
 * 压低上限。多个消费者要求冲突时结果可能下限大于上限，函数不做一致性检查。
 */
static void clock_core_get_boundaries(struct clock_core *core, uint64_t *min_rate, uint64_t *max_rate)
{
    struct clk *clock_user;

    *min_rate                                                          = core->min_rate;
    *max_rate                                                          = core->max_rate;

    hlist_for_each_entry(clock_user, &core->clks, clks_node) *min_rate = max(*min_rate, clock_user->min_rate);

    hlist_for_each_entry(clock_user, &core->clks, clks_node) *max_rate = min(*max_rate, clock_user->max_rate);
}

/**
 * @brief 直接设置 framework 级频率上下限
 * @param[in] hw: 目标硬件时钟
 * @param[in] min_rate: 新的频率下限
 * @param[in] max_rate: 新的频率上限
 *
 * 只写 core 字段，不校验 min_rate 是否不大于 max_rate，也不重新计算当前频率。
 */
void clock_hw_set_rate_range(struct clock_hw *hw, uint64_t min_rate, uint64_t max_rate)
{
    hw->core->min_rate = min_rate;
    hw->core->max_rate = max_rate;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_set_rate_range);

/**
 * @brief 多路选择器时钟的通用确定频率回调
 * @param[in] hw: 待选父的目标时钟硬件描述
 * @param[in,out] req: 频率请求，出参带回最优父时钟与频率
 * @return 成功返回 0；无可用父时钟返回 VMM_ERR_INVALID
 *
 * 以默认策略（取不超过目标频率的最大值）调用 clock_mux_determine_rate_flags，
 * 可直接作为 determine_rate 回调，也可被更复杂的复合时钟复用。
 */
int __clock_mux_determine_rate(struct clock_hw *hw, struct clock_rate_request *req)
{
    return clock_mux_determine_rate_flags(hw, req, 0);
}

VMM_ERR_XPORT_SYMBOL(__clock_mux_determine_rate);

/**
 * @brief 多路选择器时钟的取最接近值确定频率回调
 * @param[in] hw: 待选父的目标时钟硬件描述
 * @param[in,out] req: 频率请求，出参带回最优父时钟与频率
 * @return 成功返回 0；无可用父时钟返回 VMM_ERR_INVALID
 *
 * 与 __clock_mux_determine_rate 的唯一差别是带上 CLK_MUX_ROUND_CLOSEST，
 * 允许选择高于目标频率但绝对偏差更小的父时钟。
 */
int __clock_mux_determine_rate_closest(struct clock_hw *hw, struct clock_rate_request *req)
{
    return clock_mux_determine_rate_flags(hw, req, CLK_MUX_ROUND_CLOSEST);
}

VMM_ERR_XPORT_SYMBOL(__clock_mux_determine_rate_closest);

/***        clk api        ***/

/**
 * @brief 递归撤销时钟及其父时钟的准备状态
 * @param[in] core: 目标时钟核心，允许为 NULL
 *
 * 必须持有 prepare_lock（入口有断言）。core 为空直接返回；准备计数为 0，或计数为 1
 * 且带 CLK_IS_CRITICAL 标志时只触发 WARN_ON 并返回，保证关键时钟不被撤下。
 * 计数递减后仍大于 0 说明还有其他用户，直接返回；归零时先告警使能计数非 0 的异常，
 * 调用 ops->unprepare 撤销硬件准备，释放运行时 PM 引用，再递归撤销父时钟。
 */
static void clock_core_unprepare(struct clock_core *core)
{
    lockdep_assert_held(&prepare_lock);

    if (!core) {
        return;
    }

    if (WARN_ON(core->prepare_count == 0)) {
        return;
    }

    if (WARN_ON(core->prepare_count == 1 && core->flags & CLK_IS_CRITICAL)) {
        return;
    }

    if (--core->prepare_count > 0) {
        return;
    }

    WARN_ON(core->enable_count > 0);

    if (core->ops->unprepare) {
        core->ops->unprepare(core->hw);
    }

    clock_pm_runtime_put(core);

    clock_core_unprepare(core->parent);
}

/**
 * @brief 在 prepare_lock 保护下撤销时钟准备
 * @param[in] core: 目标时钟核心
 *
 * 依次执行加锁、clock_core_unprepare、解锁，供不持锁的上层接口调用。
 */
static void clock_core_unprepare_lock(struct clock_core *core)
{
    clock_prepare_lock();
    clock_core_unprepare(core);
    clock_prepare_unlock();
}

/**
 * @brief 撤销时钟准备的对外接口
 * @param[in] clk: 待撤销准备的消费者句柄
 *
 * 该操作可能睡眠，与 clock_disable 的区别在于它可以调用会睡眠的回调。
 * 句柄为错误指针或 NULL 时直接返回，否则在 prepare_lock 下递归撤销整条父时钟链。
 */
void clock_unprepare(struct clk *clk)
{
    if (VMM_IS_ERR_OR_NULL(clk)) {
        return;
    }

    clock_core_unprepare_lock(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_unprepare);

/**
 * @brief 递归准备时钟及其父时钟
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 成功返回 0，失败返回底层错误码
 *
 * 必须持有 prepare_lock（入口有断言）。只有准备计数从 0 变 1 时才真正动作：
 * 先取设备运行时 PM 引用，失败立即返回；再递归准备父时钟，失败跳到 runtime_put
 * 释放 PM 引用；随后调用 ops->prepare，失败跳到 unprepare 先撤销父时钟准备、
 * 再释放 PM 引用。全部成功后准备计数自增。
 */
static int clock_core_prepare(struct clock_core *core)
{
    int ret = 0;

    lockdep_assert_held(&prepare_lock);

    if (!core) {
        return 0;
    }

    if (core->prepare_count == 0) {
        ret = clock_pm_runtime_get(core);

        if (ret) {
            return ret;
        }

        ret = clock_core_prepare(core->parent);

        if (ret) {
            goto runtime_put;
        }

        if (core->ops->prepare) {
            ret = core->ops->prepare(core->hw);
        }

        if (ret) {
            goto unprepare;
        }
    }

    core->prepare_count++;

    return 0;
unprepare:
    clock_core_unprepare(core->parent);
runtime_put:
    clock_pm_runtime_put(core);
    return ret;
}

/**
 * @brief 在 prepare_lock 保护下准备时钟
 * @param[in] core: 目标时钟核心
 * @return 成功返回 0，失败返回 clock_core_prepare 的错误码
 *
 * 加锁、准备、解锁三步完成，保证错误码在解锁后仍能返回给调用者。
 */
static int clock_core_prepare_lock(struct clock_core *core)
{
    int ret;

    clock_prepare_lock();
    ret = clock_core_prepare(core);
    clock_prepare_unlock();

    return ret;
}

/**
 * @brief 准备时钟的对外接口
 * @param[in] clk: 待准备的消费者句柄，允许为 NULL
 * @return 成功返回 0，失败返回底层错误码；clk 为 NULL 时按成功处理
 *
 * 该操作可能睡眠，允许在会睡眠的总线访问场景替代 clock_enable；按约定必须先
 * prepare 再 enable。NULL 句柄直接返回 0，便于上层统一调用。
 */
int clock_prepare(struct clk *clk)
{
    if (!clk) {
        return 0;
    }

    return clock_core_prepare_lock(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_prepare);

/**
 * @brief 递归关闭时钟及其父时钟的使能
 * @param[in] core: 目标时钟核心，允许为 NULL
 *
 * 必须持有 enable_lock（入口有断言）。core 为空直接返回；使能计数为 0，或计数为 1
 * 且带 CLK_IS_CRITICAL 标志时只触发 WARN_ON 并返回。计数递减后仍大于 0 直接返回；
 * 归零时先调用 ops->disable 关硬件，再递归关闭父时钟。
 */
static void clock_core_disable(struct clock_core *core)
{
    lockdep_assert_held(&enable_lock);

    if (!core) {
        return;
    }

    if (WARN_ON(core->enable_count == 0)) {
        return;
    }

    if (WARN_ON(core->enable_count == 1 && core->flags & CLK_IS_CRITICAL)) {
        return;
    }

    if (--core->enable_count > 0) {
        return;
    }

    if (core->ops->disable) {
        core->ops->disable(core->hw);
    }

    clock_core_disable(core->parent);
}

/**
 * @brief 在 enable_lock 保护下关闭时钟使能
 * @param[in] core: 目标时钟核心
 *
 * 用 clock_enable_lock 取锁（同时关中断），关闭后按返回的标志字恢复中断状态。
 */
static void clock_core_disable_lock(struct clock_core *core)
{
    uint64_t flags;

    flags = clock_enable_lock();
    clock_core_disable(core);
    clock_enable_unlock(flags);
}

/**
 * @brief 关闭时钟使能的对外接口
 * @param[in] clk: 待关闭的消费者句柄
 *
 * 该操作不睡眠，可在中断上下文中调用；按约定必须先 disable 再 unprepare。
 * 句柄为错误指针或 NULL 时直接返回。
 */
void clock_disable(struct clk *clk)
{
    if (VMM_IS_ERR_OR_NULL(clk)) {
        return;
    }

    clock_core_disable_lock(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_disable);

/**
 * @brief 递归使能时钟及其父时钟
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 成功返回 0；时钟未准备时返回 VMM_ERR_SHUTDOWN；回调失败返回其错误码
 *
 * 必须持有 enable_lock（入口有断言）。准备计数为 0 说明违反先 prepare 后 enable 的
 * 约定，告警后拒绝操作。只有使能计数从 0 变 1 时才先递归使能父时钟，再调用
 * ops->enable；回调失败时回滚关闭父时钟并返回错误。最后使能计数自增。
 */
static int clock_core_enable(struct clock_core *core)
{
    int ret = 0;

    lockdep_assert_held(&enable_lock);

    if (!core) {
        return 0;
    }

    if (WARN_ON(core->prepare_count == 0)) {
        return VMM_ERR_SHUTDOWN;
    }

    if (core->enable_count == 0) {
        ret = clock_core_enable(core->parent);

        if (ret) {
            return ret;
        }

        if (core->ops->enable) {
            ret = core->ops->enable(core->hw);
        }

        if (ret) {
            clock_core_disable(core->parent);
            return ret;
        }
    }

    core->enable_count++;
    return 0;
}

/**
 * @brief 在 enable_lock 保护下使能时钟
 * @param[in] core: 目标时钟核心
 * @return 成功返回 0，失败返回 clock_core_enable 的错误码
 *
 * 取锁时保存中断标志，使能后恢复中断状态再返回错误码。
 */
static int clock_core_enable_lock(struct clock_core *core)
{
    uint64_t flags;
    int      ret;

    flags = clock_enable_lock();
    ret   = clock_core_enable(core);
    clock_enable_unlock(flags);

    return ret;
}

/**
 * @brief 使能时钟的对外接口
 * @param[in] clk: 待使能的消费者句柄，允许为 NULL
 * @return 成功返回 0，失败返回底层错误码；clk 为 NULL 时按成功处理
 *
 * 该操作不睡眠，适用于寄存器直写的片上时钟；调用前必须已经 clock_prepare。
 */
int clock_enable(struct clk *clk)
{
    if (!clk) {
        return 0;
    }

    return clock_core_enable_lock(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_enable);

/**
 * @brief 先准备再使能时钟，失败时回滚准备
 * @param[in] core: 目标时钟核心
 * @return 成功返回 0；准备失败返回准备错误码；使能失败返回其错误码
 *
 * 两次加锁分开进行：先 prepare_lock 下准备，再 enable_lock 下使能。使能失败时
 * 调用 clock_core_unprepare_lock 撤销刚做的准备，避免计数失衡。
 */
static int clock_core_prepare_enable(struct clock_core *core)
{
    int ret;

    ret = clock_core_prepare_lock(core);

    if (ret) {
        return ret;
    }

    ret = clock_core_enable_lock(core);

    if (ret) {
        clock_core_unprepare_lock(core);
    }

    return ret;
}

/**
 * @brief 先关闭使能再撤销准备的组合操作
 * @param[in] core: 目标时钟核心
 *
 * 顺序与 clock_core_prepare_enable 相反：先 disable 再 unprepare，
 * 两次操作各自加锁，用于回滚或成对释放。
 */
static void clock_core_disable_unprepare(struct clock_core *core)
{
    clock_core_disable_lock(core);
    clock_core_unprepare_lock(core);
}

/**
 * @brief 递归撤销子树中无人使用且未标记忽略的时钟准备
 * @param[in] core: 子树根时钟核心
 *
 * 必须持有 prepare_lock（入口有断言）。先深度优先处理所有子时钟，再判断自身：
 * 准备计数非 0 或带 CLK_IGNORE_UNUSED 标志时保持原状；取运行时 PM 引用失败也跳过。
 * 硬件仍处于准备状态时优先调用 ops->unprepare_unused，否则退化为 ops->unprepare，
 * 最后释放 PM 引用。该函数只动硬件，不修改软件引用计数。
 */
static void clock_unprepare_unused_subtree(struct clock_core *core)
{
    struct clock_core *child;

    lockdep_assert_held(&prepare_lock);

    hlist_for_each_entry(child, &core->children, child_node) clock_unprepare_unused_subtree(child);

    if (core->prepare_count) {
        return;
    }

    if (core->flags & CLK_IGNORE_UNUSED) {
        return;
    }

    if (clock_pm_runtime_get(core)) {
        return;
    }

    if (clock_core_is_prepared(core)) {
        if (core->ops->unprepare_unused) {
            core->ops->unprepare_unused(core->hw);
        } else if (core->ops->unprepare) {
            core->ops->unprepare(core->hw);
        }
    }

    clock_pm_runtime_put(core);
}

/**
 * @brief 递归关闭子树中无人使用且未标记忽略的时钟
 * @param[in] core: 子树根时钟核心
 *
 * 必须持有 prepare_lock（入口有断言）。先深度优先处理所有子时钟；带
 * CLK_OPS_PARENT_ENABLE 标志时先把父时钟准备并使能，保证改状态期间父时钟有输出。
 * 取运行时 PM 引用失败时直接跳到收尾。随后在 enable_lock 下判断：使能计数非 0 或
 * 带 CLK_IGNORE_UNUSED 时原样退出；硬件仍使能时优先调用 ops->disable_unused，
 * 否则退化为 ops->disable。解锁并释放 PM 引用后，若父时钟曾被拉起则对其做
 * disable 加 unprepare 的成对回滚。
 */
static void clock_disable_unused_subtree(struct clock_core *core)
{
    struct clock_core *child;
    uint64_t           flags;

    lockdep_assert_held(&prepare_lock);

    hlist_for_each_entry(child, &core->children, child_node) clock_disable_unused_subtree(child);

    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_prepare_enable(core->parent);
    }

    if (clock_pm_runtime_get(core)) {
        goto unprepare_out;
    }

    flags = clock_enable_lock();

    if (core->enable_count) {
        goto unlock_out;
    }

    if (core->flags & CLK_IGNORE_UNUSED) {
        goto unlock_out;
    }

    /*
     * some gate clocks have special needs during the disable-unused
     * sequence.  call .disable_unused if available, otherwise fall
     * back to .disable
     */
    if (clock_core_is_enabled(core)) {
        if (core->ops->disable_unused) {
            core->ops->disable_unused(core->hw);
        } else if (core->ops->disable) {
            core->ops->disable(core->hw);
        }
    }

unlock_out:
    clock_enable_unlock(flags);
    clock_pm_runtime_put(core);
unprepare_out:

    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_disable_unprepare(core->parent);
    }
}

static bool clock_ignore_unused;

/**
 * @brief 早期启动参数回调，打开“忽略未使用时钟”开关
 * @param[in] __not_used: 参数值字符串，本回调不使用
 * @return 恒返回 VMM_OK
 *
 * 由 vmm.clock_ignore_unused 参数触发，置位后 clock_disable_unused 将跳过整轮关闭。
 */
static int __init clock_ignore_unused_setup(char *__not_used)
{
    clock_ignore_unused = true;
    return VMM_OK;
}

vmm_early_param("vmm.clock_ignore_unused", clock_ignore_unused_setup);

/**
 * @brief 关闭并撤销所有无人使用时钟的状态
 * @return 恒返回 0
 *
 * 若早期参数已打开忽略开关，只打印一条告警后返回。否则持 prepare_lock 先对
 * clock_root_list 与 clock_orphan_list 中每棵树递归执行关闭，再执行同样的准备撤销，
 * 因此顺序保证先关 enable 再撤 prepare。
 */
int clock_disable_unused(void)
{
    struct clock_core *core;

    if (clock_ignore_unused) {
        vmm_lwarning("clk", "Not disabling unused clocks\n");
        return 0;
    }

    clock_prepare_lock();

    hlist_for_each_entry(core, &clock_root_list, child_node) clock_disable_unused_subtree(core);

    hlist_for_each_entry(core, &clock_orphan_list, child_node) clock_disable_unused_subtree(core);

    hlist_for_each_entry(core, &clock_root_list, child_node) clock_unprepare_unused_subtree(core);

    hlist_for_each_entry(core, &clock_orphan_list, child_node) clock_unprepare_unused_subtree(core);

    clock_prepare_unlock();

    return 0;
}

VMM_ERR_XPORT_SYMBOL(clock_disable_unused);

/**
 * @brief 在已持锁前提下计算时钟可接受的频率
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @param[in,out] req: 频率请求，出参带回最优父时钟、父频率与取整后的频率
 * @return 成功返回 0；core 为空时也返回 0；底层取整回调的负错误码原样返回
 *
 * 必须持有 prepare_lock（入口有断言）。先用当前父时钟填写 best_parent_hw 与
 * best_parent_rate（无父时分别为 NULL 与 0）。随后按优先级分派：有 determine_rate
 * 回调则直接返回其结果；否则有 round_rate 则调用并把返回值写入 req->rate，负值
 * 原样传出；否则带 CLK_SET_RATE_PARENT 时把请求递归上推到父时钟；最后退化为
 * 使用自身缓存频率。
 */
static int clock_core_round_rate_nolock(struct clock_core *core, struct clock_rate_request *req)
{
    struct clock_core *parent;
    long               rate;

    lockdep_assert_held(&prepare_lock);

    if (!core) {
        return 0;
    }

    parent = core->parent;

    if (parent) {
        req->best_parent_hw   = parent->hw;
        req->best_parent_rate = parent->rate;
    } else {
        req->best_parent_hw   = NULL;
        req->best_parent_rate = 0;
    }

    if (core->ops->determine_rate) {
        return core->ops->determine_rate(core->hw, req);
    } else if (core->ops->round_rate) {
        rate = core->ops->round_rate(core->hw, req->rate, &req->best_parent_rate);

        if (rate < 0) {
            return rate;
        }

        req->rate = rate;
    } else if (core->flags & CLK_SET_RATE_PARENT) {
        return clock_core_round_rate_nolock(parent, req);
    } else {
        req->rate = core->rate;
    }

    return 0;
}

/**
 * @brief 确定时钟实际可支持的频率
 * @param[in] hw: 目标时钟硬件描述，允许为 NULL
 * @param[in,out] req: 频率请求，出参带回取整结果与最优父时钟信息
 * @return 成功返回 0，失败返回底层回调的错误码
 *
 * hw 为空时把结果频率置 0 并按成功返回，便于上层无父时钟时统一处理；否则转到
 * clock_core_round_rate_nolock 走标准分派流程。可作为 set_rate 等回调的内部辅助。
 */
int __clock_determine_rate(struct clock_hw *hw, struct clock_rate_request *req)
{
    if (!hw) {
        req->rate = 0;
        return 0;
    }

    return clock_core_round_rate_nolock(hw->core, req);
}

VMM_ERR_XPORT_SYMBOL(__clock_determine_rate);

/**
 * @brief 把目标频率取整为硬件时钟实际支持的值
 * @param[in] hw: 目标时钟硬件描述
 * @param[in] rate: 期望频率
 * @return 取整后的频率；取整失败时返回 0
 *
 * 先用 clock_core_get_boundaries 填充请求的上下限，再在未加锁的情况下直接调用
 * clock_core_round_rate_nolock，因此调用者需自行保证时钟树不会被并发修改。
 */
uint64_t clock_hw_round_rate(struct clock_hw *hw, uint64_t rate)
{
    int                       ret;
    struct clock_rate_request req;

    clock_core_get_boundaries(hw->core, &req.min_rate, &req.max_rate);
    req.rate = rate;

    ret      = clock_core_round_rate_nolock(hw->core, &req);

    if (ret) {
        return 0;
    }

    return req.rate;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_round_rate);

/**
 * @brief 把目标频率取整为该时钟实际可用的频率
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] rate: 期望频率
 * @return 取整后的频率；clk 为 NULL 返回 0；底层回调出错返回其错误码
 *
 * 在 prepare_lock 保护下先汇总频率上下限，再调用 clock_core_round_rate_nolock
 * 走取整分派，解锁后才返回结果，避免持锁向调用者吐出错误码。
 */
long clock_round_rate(struct clk *clk, uint64_t rate)
{
    struct clock_rate_request req;
    int                       ret;

    if (!clk) {
        return 0;
    }

    clock_prepare_lock();

    clock_core_get_boundaries(clk->core, &req.min_rate, &req.max_rate);
    req.rate = rate;

    ret      = clock_core_round_rate_nolock(clk->core, &req);
    clock_prepare_unlock();

    if (ret) {
        return ret;
    }

    return req.rate;
}

VMM_ERR_XPORT_SYMBOL(clock_round_rate);

/**
 * @brief 向订阅了该时钟的通知器链广播频率变更事件
 * @param[in] core: 正在变频的时钟核心
 * @param[in] msg: 事件类型，取值 PRE_RATE_CHANGE、POST_RATE_CHANGE 或 ABORT_RATE_CHANGE
 * @param[in] old_rate: 变更前的频率
 * @param[in] new_rate: 变更后的频率
 * @return 返回最后一次通知调用链的结果；某条链返回停止掩码时立即返回该结果
 *
 * 遍历 clock_notifier_list，只处理登记在 core 上的通知器；每次调用前把消费者句柄
 * 与新旧频率填进事件结构体，回调通过原子通知链执行。事件的打包结构体在循环外
 * 复用，因此回调不得长期保存其指针。
 */
static int __clock_notify(struct clock_core *core, uint64_t msg, uint64_t old_rate, uint64_t new_rate)
{
    struct clock_notifier     *cn;
    struct clock_notifier_data cnd;
    int                        ret = NOTIFY_DONE;

    cnd.old_rate                   = old_rate;
    cnd.new_rate                   = new_rate;

    list_for_each_entry(cn, &clock_notifier_list, node)
    {
        if (cn->clk->core == core) {
            cnd.clk = cn->clk;
            ret     = vmm_atomic_notifier_call(&cn->notifier_head, msg, &cnd);

            if (ret & NOTIFY_STOP_MASK) {
                return ret;
            }
        }
    }

    return ret;
}

/**
 * @brief 递归重算子树中每个时钟的精度偏差
 * @param[in] core: 子树根时钟核心
 *
 * 必须持有 prepare_lock（入口有断言）。先取父时钟的精度作为输入，有
 * recalc_accuracy 回调时用回调结果，否则直接继承父时钟精度；随后递归所有子时钟，
 * 因此一次调用可刷新整棵子树的精度。
 */
static void __clock_recalc_accuracies(struct clock_core *core)
{
    uint64_t           parent_accuracy = 0;
    struct clock_core *child;

    lockdep_assert_held(&prepare_lock);

    if (core->parent) {
        parent_accuracy = core->parent->accuracy;
    }

    if (core->ops->recalc_accuracy) {
        core->accuracy = core->ops->recalc_accuracy(core->hw, parent_accuracy);
    } else {
        core->accuracy = parent_accuracy;
    }

    hlist_for_each_entry(child, &core->children, child_node) __clock_recalc_accuracies(child);
}

/**
 * @brief 在锁保护下读取时钟精度
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 精度值；core 为 NULL 时返回 0
 *
 * 带 CLK_GET_ACCURACY_NOCACHE 标志时先在 prepare_lock 下刷新整棵子树的精度，
 * 再读取 core 中的缓存值并解锁返回。
 */
static long clock_core_get_accuracy(struct clock_core *core)
{
    uint64_t accuracy;

    clock_prepare_lock();

    if (core && (core->flags & CLK_GET_ACCURACY_NOCACHE)) {
        __clock_recalc_accuracies(core);
    }

    accuracy = __clock_get_accuracy(core);
    clock_prepare_unlock();

    return accuracy;
}

/**
 * @brief 读取时钟精度偏差的对外接口
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @return 精度值；clk 为 NULL 时返回 0
 *
 * 默认直接返回缓存值，仅当 CLK_GET_ACCURACY_NOCACHE 置位时才触发重算。
 */
long clock_get_accuracy(struct clk *clk)
{
    if (!clk) {
        return 0;
    }

    return clock_core_get_accuracy(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_get_accuracy);

/**
 * @brief 按给定父频率重算时钟频率
 * @param[in] core: 目标时钟核心
 * @param[in] parent_rate: 作为输入的父时钟频率
 * @return 重算后的频率；没有 recalc_rate 回调或取不到运行时 PM 引用时原样返回 parent_rate
 *
 * 存在回调时先获取设备运行时 PM 引用，调用 recalc_rate 后立即释放引用，保证硬件
 * 访问期间设备处于活跃状态。
 */
static uint64_t clock_recalc(struct clock_core *core, uint64_t parent_rate)
{
    uint64_t rate = parent_rate;

    if (core->ops->recalc_rate && !clock_pm_runtime_get(core)) {
        rate = core->ops->recalc_rate(core->hw, parent_rate);
        clock_pm_runtime_put(core);
    }

    return rate;
}

/**
 * @brief 递归重算子树频率并按需发送变更通知
 * @param[in] core: 子树根时钟核心
 * @param[in] msg: 通知事件类型，传 0 表示只重算不通知
 *
 * 必须持有 prepare_lock（入口有断言）。保存旧频率，取父时钟频率（无父时为 0），
 * 用 clock_recalc 重算自身；仅在 notifier_count 非 0 且 msg 非 0 时发送通知，
 * 并刻意忽略通知返回值（POST 与 ABORT 事件不允许阻断流程）；最后以相同 msg 递归
 * 子时钟。
 */
static void __clock_recalc_rates(struct clock_core *core, uint64_t msg)
{
    uint64_t           old_rate;
    uint64_t           parent_rate = 0;
    struct clock_core *child;

    lockdep_assert_held(&prepare_lock);

    old_rate = core->rate;

    if (core->parent) {
        parent_rate = core->parent->rate;
    }

    core->rate = clock_recalc(core, parent_rate);

    /*
     * ignore NOTIFY_STOP and NOTIFY_BAD return values for POST_RATE_CHANGE
     * & ABORT_RATE_CHANGE notifiers
     */
    if (core->notifier_count && msg) {
        __clock_notify(core, msg, old_rate, core->rate);
    }

    hlist_for_each_entry(child, &core->children, child_node) __clock_recalc_rates(child, msg);
}

/**
 * @brief 在锁保护下读取时钟频率
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @return 缓存频率；core 为 NULL 或孤儿时钟返回 0
 *
 * 带 CLK_GET_RATE_NOCACHE 标志时先在 prepare_lock 下以 msg 为 0 刷新整棵子树，
 * 再读取缓存值并解锁返回。
 */
static uint64_t clock_core_get_rate(struct clock_core *core)
{
    uint64_t rate;

    clock_prepare_lock();

    if (core && (core->flags & CLK_GET_RATE_NOCACHE)) {
        __clock_recalc_rates(core, 0);
    }

    rate = clock_core_get_rate_nolock(core);
    clock_prepare_unlock();

    return rate;
}

/**
 * @brief 读取时钟频率的对外接口
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @return 频率值；clk 为 NULL 时返回 0
 *
 * 默认返回缓存频率，仅当 CLK_GET_RATE_NOCACHE 置位时才触发重算。
 */
uint64_t clock_get_rate(struct clk *clk)
{
    if (!clk) {
        return 0;
    }

    return clock_core_get_rate(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_get_rate);

/**
 * @brief 求某父时钟在候选父数组中的下标
 * @param[in] core: 目标时钟核心
 * @param[in] parent: 待查父时钟核心
 * @return 命中返回下标，否则返回 VMM_ERR_INVALID
 *
 * 按顺序逐个解析候选父（可能触发按名字的查找与缓存回填）并比较指针，
 * parent 为 NULL 时直接返回错误。不加锁，调用者需持有 prepare_lock。
 */
static int clock_fetch_parent_index(struct clock_core *core, struct clock_core *parent)
{
    int i;

    if (!parent) {
        return VMM_ERR_INVALID;
    }

    for (i = 0; i < core->num_parents; i++) {
        if (clock_core_get_parent_by_index(core, i) == parent) {
            return i;
        }
    }

    return VMM_ERR_INVALID;
}

/**
 * @brief 递归刷新子树中所有时钟的孤儿状态
 * @param[in] core: 子树根时钟核心
 * @param[in] is_orphan: 新的孤儿状态
 *
 * 先更新自身 orphan 字段，再以同一状态递归所有子时钟，因为子时钟的孤儿属性
 * 始终跟随父时钟。
 */
static void clock_core_update_orphan_status(struct clock_core *core, bool is_orphan)
{
    struct clock_core *child;

    core->orphan = is_orphan;

    hlist_for_each_entry(child, &core->children, child_node) clock_core_update_orphan_status(child, is_orphan);
}

/**
 * @brief 把时钟挂到新的父时钟下，或在无父时挂入孤儿链表
 * @param[in] core: 待改挂的时钟核心
 * @param[in] new_parent: 新父时钟核心，NULL 表示变为孤儿
 *
 * 先把 child_node 从当前链表摘除。新父非空时，若新父的 new_child 正指向本时钟则
 * 清空，避免频率变更时重复发送通知；然后头插到新父的 children，若孤儿状态发生
 * 变化则递归刷新整棵子树。新父为空时头插到 clock_orphan_list，原非孤儿则递归
 * 标记为孤儿。最后更新 core->parent。调用者需持有 enable_lock，因为该操作改变
 * 时钟树拓扑。
 */
static void clock_reparent(struct clock_core *core, struct clock_core *new_parent)
{
    bool was_orphan = core->orphan;

    hlist_del(&core->child_node);

    if (new_parent) {
        bool becomes_orphan = new_parent->orphan;

        /* avoid duplicate POST_RATE_CHANGE notifications */
        if (new_parent->new_child == core) {
            new_parent->new_child = NULL;
        }

        hlist_add_head(&core->child_node, &new_parent->children);

        if (was_orphan != becomes_orphan) {
            clock_core_update_orphan_status(core, becomes_orphan);
        }
    } else {
        hlist_add_head(&core->child_node, &clock_orphan_list);

        if (!was_orphan) {
            clock_core_update_orphan_status(core, true);
        }
    }

    core->parent = new_parent;
}

/**
 * @brief 切换父时钟前迁移状态并完成拓扑改挂
 * @param[in] core: 待改挂的时钟核心
 * @param[in] parent: 新父时钟核心
 * @return 改挂前的旧父时钟核心
 *
 * 分三步执行：一是在 CLK_OPS_PARENT_ENABLE 标志下先把旧父与新父都准备并使能；
 * 二是若本时钟已准备，则对新父做准备并使能、并在 enable_lock 下使能本时钟，
 * 从而把准备状态迁移到新父，同时保证与 clock_enable 的并发不会观察到中间态；
 * 三是在 enable_lock 下调用 clock_reparent 完成链表与 parent 指针更新。
 * 收尾工作由 __clock_set_parent_after 负责。
 */
static struct clock_core *__clock_set_parent_before(struct clock_core *core, struct clock_core *parent)
{
    uint64_t           flags;
    struct clock_core *old_parent = core->parent;

    /*
     * 1. enable parents for CLK_OPS_PARENT_ENABLE clock
     *
     * 2. Migrate prepare state between parents and prevent race with
     * clock_enable().
     *
     * If the clock is not prepared, then a race with
     * clock_enable/disable() is impossible since we already have the
     * prepare lock (future calls to clock_enable() need to be preceded by
     * a clock_prepare()).
     *
     * If the clock is prepared, migrate the prepared state to the new
     * parent and also protect against a race with clock_enable() by
     * forcing the clock and the new parent on.  This ensures that all
     * future calls to clock_enable() are practically NOPs with respect to
     * hardware and software states.
     *
     * See also: Comment for clock_set_parent() below.
     */

    /* enable old_parent & parent if CLK_OPS_PARENT_ENABLE is set */
    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_prepare_enable(old_parent);
        clock_core_prepare_enable(parent);
    }

    /* migrate prepare count if > 0 */
    if (core->prepare_count) {
        clock_core_prepare_enable(parent);
        clock_core_enable_lock(core);
    }

    /* update the clk tree topology */
    flags = clock_enable_lock();
    clock_reparent(core, parent);
    clock_enable_unlock(flags);

    return old_parent;
}

/**
 * @brief 切换父时钟后撤销为迁移状态所做的临时准备
 * @param[in] core: 已完成改挂的时钟核心
 * @param[in] parent: 新父时钟核心
 * @param[in] old_parent: 旧父时钟核心
 *
 * 若本时钟原本已准备，则关闭其使能并对旧父做 disable 加 unprepare，抵消
 * __clock_set_parent_before 中的临时使能；若带 CLK_OPS_PARENT_ENABLE 标志，
 * 再对新父与旧父各做一次 disable 加 unprepare，使之前拉起的引用平衡归零。
 */
static void __clock_set_parent_after(struct clock_core *core, struct clock_core *parent, struct clock_core *old_parent)
{
    /*
     * Finish the migration of prepare state and undo the changes done
     * for preventing a race with clock_enable().
     */
    if (core->prepare_count) {
        clock_core_disable_lock(core);
        clock_core_disable_unprepare(old_parent);
    }

    /* re-balance ref counting if CLK_OPS_PARENT_ENABLE is set */
    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_disable_unprepare(parent);
        clock_core_disable_unprepare(old_parent);
    }
}

/**
 * @brief 完成一次带状态迁移与回滚的父时钟切换
 * @param[in] core: 待改挂的时钟核心
 * @param[in] parent: 新父时钟核心，允许为 NULL
 * @param[in] p_index: 新父在候选父数组中的下标
 * @return 成功返回 0，硬件改父回调失败时返回其错误码
 *
 * 先调用 __clock_set_parent_before 完成准备状态迁移与软件拓扑改挂；随后在 parent
 * 非空且存在 set_parent 回调时把索引写进硬件。回调失败时在 enable_lock 下把软件
 * 拓扑改回旧父，再以旧父为新目标做一次 after 收尾完成回滚；成功则对新父做收尾。
 */
static int __clock_set_parent(struct clock_core *core, struct clock_core *parent, uint8_t p_index)
{
    uint64_t           flags;
    int                ret = 0;
    struct clock_core *old_parent;

    old_parent = __clock_set_parent_before(core, parent);

    /* change clock input source */
    if (parent && core->ops->set_parent) {
        ret = core->ops->set_parent(core->hw, p_index);
    }

    if (ret) {
        flags = clock_enable_lock();
        clock_reparent(core, old_parent);
        clock_enable_unlock(flags);
        __clock_set_parent_after(core, old_parent, parent);

        return ret;
    }

    __clock_set_parent_after(core, parent, old_parent);

    return 0;
}

/**
 * @brief 按假想父频率预测子树频率并发送变更前通知
 * @param[in] core: 子树根时钟核心
 * @param[in] parent_rate: 假想的父时钟频率
 * @return 通知链返回停止掩码时返回该值，否则返回最后一次通知结果 NOTIFY_DONE
 *
 * 必须持有 prepare_lock（入口有断言）。用 clock_recalc 以假想父频率算出新频率，
 * 有订阅者时发送 PRE_RATE_CHANGE；返回停止掩码则打印错误并放弃后续遍历，否则
 * 以新频率递归子时钟，子返回停止掩码时中断循环。调用方据返回值决定是否中止。
 */
static int __clock_speculate_rates(struct clock_core *core, uint64_t parent_rate)
{
    struct clock_core *child;
    uint64_t           new_rate;
    int                ret = NOTIFY_DONE;

    lockdep_assert_held(&prepare_lock);

    new_rate = clock_recalc(core, parent_rate);

    /* abort rate change if a driver returns NOTIFY_BAD or NOTIFY_STOP */
    if (core->notifier_count) {
        ret = __clock_notify(core, PRE_RATE_CHANGE, core->rate, new_rate);
    }

    if (ret & NOTIFY_STOP_MASK) {
        vmm_lerror(__func__, "clk notifier callback for clock %s aborted with error %d\n", core->name, ret);
        goto out;
    }

    hlist_for_each_entry(child, &core->children, child_node)
    {
        ret = __clock_speculate_rates(child, new_rate);

        if (ret & NOTIFY_STOP_MASK) {
            break;
        }
    }

out:
    return ret;
}

/**
 * @brief 把频率变更计划写入子树中每个时钟的临时字段
 * @param[in] core: 计划根时钟核心
 * @param[in] new_rate: 该时钟的目标频率
 * @param[in] new_parent: 该时钟的目标父时钟，NULL 表示不改父
 * @param[in] p_index: 目标父时钟在候选数组中的下标
 *
 * 记录 new_rate、new_parent 与 new_parent_index 并清空 new_child。若指定了与当前
 * 不同的新父，则在新父的 new_child 上反向记录本时钟，使其被纳入新父的通知遍历；
 * 随后对每个子按本时钟的目标频率重算频率并递归记录，子的 new_parent 传 NULL。
 */
static void clock_calc_subtree(struct clock_core *core, uint64_t new_rate, struct clock_core *new_parent, uint8_t p_index)
{
    struct clock_core *child;

    core->new_rate         = new_rate;
    core->new_parent       = new_parent;
    core->new_parent_index = p_index;
    /* include clk in new parent's PRE_RATE_CHANGE notifications */
    core->new_child        = NULL;

    if (new_parent && new_parent != core->parent) {
        new_parent->new_child = core;
    }

    hlist_for_each_entry(child, &core->children, child_node)
    {
        child->new_rate = clock_recalc(child, new_rate);
        clock_calc_subtree(child, child->new_rate, NULL, 0);
    }
}

/**
 * @brief 计算频率变更计划并找出需要真正改频的最高层时钟
 * @param[in] core: 起始时钟核心
 * @param[in] rate: 期望频率
 * @return 需要实际改频的最高层时钟；无需或无法变更时返回 NULL
 *
 * 入口先做空值与错误码检查，保存当前父时钟及其频率并汇总频率边界。随后按优先级
 * 选择取整方式：有 determine_rate 回调则填好请求结构体后调用，失败返回 NULL，并
 * 取回目标父时钟、父频率与目标频率；否则有 round_rate 回调则调用，失败或结果越界
 * 返回 NULL；两者都没有时，若无父或未设置 CLK_SET_RATE_PARENT，则把自身频率记为
 * 目标频率并返回 NULL（直通时钟），否则递归父时钟取顶层时钟，目标频率继承自父。
 *
 * 之后做两项合法性检查：父变化时带 CLK_SET_PARENT_GATE 且时钟已准备的组合会打印
 * 错误并放弃；父变化且候选多于一个时求新父下标，求不到同样打印错误并放弃。若带
 * CLK_SET_RATE_PARENT 且父频率需要调整，则继续向上递归以找到更高层时钟。收尾处
 * 用 clock_calc_subtree 把计划写入整棵子树并返回顶层时钟。
 */
static struct clock_core *clock_calc_new_rates(struct clock_core *core, uint64_t rate)
{
    struct clock_core *top = core;
    struct clock_core *old_parent, *parent;
    uint64_t           best_parent_rate = 0;
    uint64_t           new_rate;
    uint64_t           min_rate;
    uint64_t           max_rate;
    int                p_index = 0;
    long               ret;

    /* sanity */
    if (VMM_IS_ERR_OR_NULL(core)) {
        return NULL;
    }

    /* save parent rate, if it exists */
    parent = old_parent = core->parent;

    if (parent) {
        best_parent_rate = parent->rate;
    }

    clock_core_get_boundaries(core, &min_rate, &max_rate);

    /* find the closest rate and parent clk/rate */
    if (core->ops->determine_rate) {
        struct clock_rate_request req;

        req.rate     = rate;
        req.min_rate = min_rate;
        req.max_rate = max_rate;

        if (parent) {
            req.best_parent_hw   = parent->hw;
            req.best_parent_rate = parent->rate;
        } else {
            req.best_parent_hw   = NULL;
            req.best_parent_rate = 0;
        }

        ret = core->ops->determine_rate(core->hw, &req);

        if (ret < 0) {
            return NULL;
        }

        best_parent_rate = req.best_parent_rate;
        new_rate         = req.rate;
        parent           = req.best_parent_hw ? req.best_parent_hw->core : NULL;
    } else if (core->ops->round_rate) {
        ret = core->ops->round_rate(core->hw, rate, &best_parent_rate);

        if (ret < 0) {
            return NULL;
        }

        new_rate = ret;

        if (new_rate < min_rate || new_rate > max_rate) {
            return NULL;
        }
    } else if (!parent || !(core->flags & CLK_SET_RATE_PARENT)) {
        /* pass-through clock without adjustable parent */
        core->new_rate = core->rate;
        return NULL;
    } else {
        /* pass-through clock with adjustable parent */
        top      = clock_calc_new_rates(parent, rate);
        new_rate = parent->new_rate;
        goto out;
    }

    /* some clocks must be gated to change parent */
    if (parent != old_parent && (core->flags & CLK_SET_PARENT_GATE) && core->prepare_count) {
        vmm_lerror(__func__, "%s not gated but wants to reparent\n", core->name);
        return NULL;
    }

    /* try finding the new parent index */
    if (parent && core->num_parents > 1) {
        p_index = clock_fetch_parent_index(core, parent);

        if (p_index < 0) {
            vmm_lerror(__func__, "clk %s can not be parent of clk %s\n", parent->name, core->name);
            return NULL;
        }
    }

    if ((core->flags & CLK_SET_RATE_PARENT) && parent && best_parent_rate != parent->rate) {
        top = clock_calc_new_rates(parent, best_parent_rate);
    }

out:
    clock_calc_subtree(core, new_rate, parent, p_index);

    return top;
}

/**
 * @brief 向整棵子树广播频率变更事件并收集失败者
 * @param[in] core: 子树根时钟核心
 * @param[in] event: 事件类型，PRE_RATE_CHANGE 或 ABORT_RATE_CHANGE
 * @return 第一个被拒绝的时钟核心；全部接受时返回 NULL
 *
 * 目标频率与当前频率相同的时钟直接返回 NULL，从而整棵子树被跳过而不遍历。自身有
 * 订阅者时发送事件，返回停止掩码则记为失败者；随后递归每个子时钟，跳过即将改挂
 * 到其他时钟的子，再单独处理尚未挂入 children 的 new_child。返回值会被后续失败者
 * 覆盖，因此最终返回的是遍历顺序上最后一个拒绝变更的时钟。
 */
static struct clock_core *clock_propagate_rate_change(struct clock_core *core, uint64_t event)
{
    struct clock_core *child, *tmp_clock, *fail_clock = NULL;
    int                ret = NOTIFY_DONE;

    if (core->rate == core->new_rate) {
        return NULL;
    }

    if (core->notifier_count) {
        ret = __clock_notify(core, event, core->rate, core->new_rate);

        if (ret & NOTIFY_STOP_MASK) {
            fail_clock = core;
        }
    }

    hlist_for_each_entry(child, &core->children, child_node)
    {
        /* Skip children who will be reparented to another clock */
        if (child->new_parent && child->new_parent != core) {
            continue;
        }

        tmp_clock = clock_propagate_rate_change(child, event);

        if (tmp_clock) {
            fail_clock = tmp_clock;
        }
    }

    /* handle the new child who might not be in core->children yet */
    if (core->new_child) {
        tmp_clock = clock_propagate_rate_change(core->new_child, event);

        if (tmp_clock) {
            fail_clock = tmp_clock;
        }
    }

    return fail_clock;
}

static int clock_core_set_rate_nolock(struct clock_core *core, uint64_t req_rate);

/**
 * @brief 按计划真正执行一棵子树的频率变更
 * @param[in] core: 变更根时钟核心
 *
 * 先记录旧频率，确定用于计算的目标父时钟与父频率（优先取 new_parent）。取设备
 * 运行时 PM 引用失败时直接返回，不执行任何变更。带 CLK_SET_RATE_UNGATE 标志时
 * 先做准备并使能，把门控打开；若需要改父则先做状态迁移，有 set_rate_and_parent
 * 回调时用它一次完成改父与改频并置位 skip_set_rate，否则退化为 set_parent；
 * 带 CLK_OPS_PARENT_ENABLE 时准备并使能父时钟；随后在未跳过且存在回调时调用
 * set_rate；然后用 clock_recalc 以父频率重算并写回 rate。
 *
 * 之后按相反顺序收尾：UNGATE 时关闭使能并撤销准备，OPS_PARENT_ENABLE 时撤销父
 * 时钟的临时状态，频率确有变化且存在订阅者时发送 POST_RATE_CHANGE，
 * CLK_RECALC_NEW_RATES 时重新计算一次子树计划。最后用安全遍历递归子时钟（跳过
 * 将改挂到别处的子）并处理 new_child；若带 CLK_KEEP_REQ_RATE 且记录过请求频率、
 * 新频率既不同于旧频率也不同于请求值，则按请求频率再设一次。全程持有 prepare_lock，
 * 结束时释放 PM 引用。
 */
static void clock_change_rate(struct clock_core *core)
{
    struct clock_core *child;
    struct hlist_node *tmp;
    uint64_t           old_rate;
    uint64_t           best_parent_rate = 0;
    bool               skip_set_rate    = false;
    struct clock_core *old_parent;
    struct clock_core *parent = NULL;

    old_rate                  = core->rate;

    if (core->new_parent) {
        parent           = core->new_parent;
        best_parent_rate = core->new_parent->rate;
    } else if (core->parent) {
        parent           = core->parent;
        best_parent_rate = core->parent->rate;
    }

    if (clock_pm_runtime_get(core)) {
        return;
    }

    if (core->flags & CLK_SET_RATE_UNGATE) {
        uint64_t flags;

        clock_core_prepare(core);
        flags = clock_enable_lock();
        clock_core_enable(core);
        clock_enable_unlock(flags);
    }

    if (core->new_parent && core->new_parent != core->parent) {
        old_parent = __clock_set_parent_before(core, core->new_parent);

        if (core->ops->set_rate_and_parent) {
            skip_set_rate = true;
            core->ops->set_rate_and_parent(core->hw, core->new_rate, best_parent_rate, core->new_parent_index);
        } else if (core->ops->set_parent) {
            core->ops->set_parent(core->hw, core->new_parent_index);
        }

        __clock_set_parent_after(core, core->new_parent, old_parent);
    }

    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_prepare_enable(parent);
    }

    if (!skip_set_rate && core->ops->set_rate) {
        core->ops->set_rate(core->hw, core->new_rate, best_parent_rate);
    }

    core->rate = clock_recalc(core, best_parent_rate);

    if (core->flags & CLK_SET_RATE_UNGATE) {
        uint64_t flags;

        flags = clock_enable_lock();
        clock_core_disable(core);
        clock_enable_unlock(flags);
        clock_core_unprepare(core);
    }

    if (core->flags & CLK_OPS_PARENT_ENABLE) {
        clock_core_disable_unprepare(parent);
    }

    if (core->notifier_count && old_rate != core->rate) {
        __clock_notify(core, POST_RATE_CHANGE, old_rate, core->rate);
    }

    if (core->flags & CLK_RECALC_NEW_RATES) {
        (void)clock_calc_new_rates(core, core->new_rate);
    }

    /*
     * Use safe iteration, as change_rate can actually swap parents
     * for certain clock types.
     */
    hlist_for_each_entry_safe(child, tmp, &core->children, child_node)
    {
        /* Skip children who will be reparented to another clock */
        if (child->new_parent && child->new_parent != core) {
            continue;
        }

        clock_change_rate(child);
    }

    /* handle the new child who might not be in core->children yet */
    if (core->new_child) {
        clock_change_rate(core->new_child);
    }

    if ((core->flags & CLK_KEEP_REQ_RATE) != 0 && core->req_rate && core->new_rate != old_rate && core->new_rate != core->req_rate) {
        clock_core_set_rate_nolock(core, core->req_rate);
    }

    clock_pm_runtime_put(core);
}

/**
 * @brief 在已持锁前提下设置时钟频率
 * @param[in] core: 目标时钟核心，允许为 NULL
 * @param[in] req_rate: 请求频率
 * @return 成功返回 0；core 为空或频率未变也返回 0；时钟已准备且带 CLK_SET_RATE_GATE
 * 返回 VMM_ERR_BUSY；无法计算计划返回 VMM_ERR_INVALID；取 PM 引用失败或通知被拒
 * 返回相应错误码
 *
 * 先做短路判断：空指针、以及与当前缓存频率相同都直接返回成功。随后计算变更计划，
 * 拿不到顶层时钟说明无法满足请求。取设备运行时 PM 引用后向子树广播
 * PRE_RATE_CHANGE；任一通知器拒绝时打印错误、改为广播 ABORT_RATE_CHANGE 并返回
 * 忙状态。全部通过才调用 clock_change_rate 落地，并记录本次请求频率；收尾统一释放
 * PM 引用。调用者需持有 prepare_lock。
 */
static int clock_core_set_rate_nolock(struct clock_core *core, uint64_t req_rate)
{
    struct clock_core *top, *fail_clock;
    uint64_t           rate = req_rate;
    int                ret  = 0;

    if (!core) {
        return 0;
    }

    /* bail early if nothing to do */
    if (rate == clock_core_get_rate_nolock(core)) {
        return 0;
    }

    if ((core->flags & CLK_SET_RATE_GATE) && core->prepare_count) {
        return VMM_ERR_BUSY;
    }

    /* calculate new rates and get the topmost changed clock */
    top = clock_calc_new_rates(core, rate);

    if (!top) {
        return VMM_ERR_INVALID;
    }

    ret = clock_pm_runtime_get(core);

    if (ret) {
        return ret;
    }

    /* notify that we are about to change rates */
    fail_clock = clock_propagate_rate_change(top, PRE_RATE_CHANGE);

    if (fail_clock) {
        vmm_lerror(__func__, "failed to set %s rate\n", fail_clock->name);
        clock_propagate_rate_change(top, ABORT_RATE_CHANGE);
        ret = VMM_ERR_BUSY;
        goto err;
    }

    /* change the rates */
    clock_change_rate(top);

    core->req_rate = req_rate;
err:
    clock_pm_runtime_put(core);

    return ret;
}

/**
 * @brief 设置时钟频率的对外接口
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] rate: 期望频率
 * @return 成功返回 0，失败返回底层错误码；clk 为 NULL 时返回 0
 *
 * 设置 CLK_SET_RATE_PARENT 标志时，频率变更可沿父链上推，直到遇到不支持该标志或
 * 取整后不再要求父频率变化的时钟。实现上先持 prepare_lock 防止与拓扑修改竞态，
 * 再调用 clock_core_set_rate_nolock，解锁后返回错误码。
 */
int clock_set_rate(struct clk *clk, uint64_t rate)
{
    int ret;

    if (!clk) {
        return 0;
    }

    /* prevent racing with updates to the clock topology */
    clock_prepare_lock();

    ret = clock_core_set_rate_nolock(clk->core, rate);

    clock_prepare_unlock();

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_set_rate);

/**
 * @brief 为单个消费者句柄设置可接受的频率区间
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] min: 期望的频率下限，含端点
 * @param[in] max: 期望的频率上限，含端点
 * @return 成功返回 0；区间非法返回 VMM_ERR_INVALID；重新设频失败返回其错误码
 *
 * 先校验下限不大于上限，违反时打印带时钟名与句柄标识的错误日志并拒绝。仅在区间
 * 与句柄现有值不同时才在 prepare_lock 下更新字段，并按时钟核心记录的请求频率重新
 * 设一次频，使新约束立即生效。
 */
int clock_set_rate_range(struct clk *clk, uint64_t min, uint64_t max)
{
    int ret = 0;

    if (!clk) {
        return 0;
    }

    if (min > max) {
        vmm_lerror(__func__, "clk %s dev %s con %s: invalid range [%lu, %lu]\n", clk->core->name, clk->dev_id, clk->con_id, min, max);
        return VMM_ERR_INVALID;
    }

    clock_prepare_lock();

    if (min != clk->min_rate || max != clk->max_rate) {
        clk->min_rate = min;
        clk->max_rate = max;
        ret           = clock_core_set_rate_nolock(clk->core, clk->core->req_rate);
    }

    clock_prepare_unlock();

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_set_rate_range);

/**
 * @brief 为消费者句柄设置频率下限
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] rate: 新的频率下限，含端点
 * @return 成功返回 0，失败返回 clock_set_rate_range 的错误码；clk 为 NULL 时返回 0
 *
 * 保留句柄当前上限，直接复用区间设置接口完成校验与重新设频。
 */
int clock_set_min_rate(struct clk *clk, uint64_t rate)
{
    if (!clk) {
        return 0;
    }

    return clock_set_rate_range(clk, rate, clk->max_rate);
}

VMM_ERR_XPORT_SYMBOL(clock_set_min_rate);

/**
 * @brief 为消费者句柄设置频率上限
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] rate: 新的频率上限，含端点
 * @return 成功返回 0，失败返回 clock_set_rate_range 的错误码；clk 为 NULL 时返回 0
 *
 * 保留句柄当前下限，直接复用区间设置接口完成校验与重新设频。
 */
int clock_set_max_rate(struct clk *clk, uint64_t rate)
{
    if (!clk) {
        return 0;
    }

    return clock_set_rate_range(clk, clk->min_rate, rate);
}

VMM_ERR_XPORT_SYMBOL(clock_set_max_rate);

/**
 * @brief 取当前父时钟的默认消费者句柄
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @return 父时钟句柄；clk 为 NULL 或没有父时钟时返回 NULL
 *
 * 在 prepare_lock 保护下读取 core->parent，再取其硬件描述的默认句柄。
 * 返回的是共享句柄而非新建的 per-user 句柄，调用者不应据此判断引用归属。
 */
struct clk *clock_get_parent(struct clk *clk)
{
    struct clk *parent;

    if (!clk) {
        return NULL;
    }

    clock_prepare_lock();
    /* TODO: Create a per-user clk and change callers to call clock_put */
    parent = !clk->core->parent ? NULL : clk->core->parent->hw->clk;
    clock_prepare_unlock();

    return parent;
}

VMM_ERR_XPORT_SYMBOL(clock_get_parent);

/**
 * @brief 解析时钟注册时的初始父时钟
 * @param[in] core: 正在初始化的时钟核心
 * @return 解析出的父时钟核心；解析不到时返回 NULL
 *
 * 候选父多于一个且硬件提供 get_parent 回调时，用回调返回的下标选择父时钟，
 * 否则一律取下标 0。随后按索引解析，父时钟尚未注册时得到 NULL，该时钟将变为孤儿。
 */
static struct clock_core *__clock_init_parent(struct clock_core *core)
{
    uint8_t index = 0;

    if (core->num_parents > 1 && core->ops->get_parent) {
        index = core->ops->get_parent(core->hw);
    }

    return clock_core_get_parent_by_index(core, index);
}

/**
 * @brief 直接改挂父时钟并刷新整棵子树的精度与频率
 * @param[in] core: 待改挂的时钟核心
 * @param[in] new_parent: 新父时钟核心，NULL 表示变为孤儿
 *
 * 依次执行拓扑改挂、递归重算精度、递归重算频率并以 POST_RATE_CHANGE 事件通知
 * 订阅者，因此改挂完成后子树的缓存值立即与新父一致。
 *
 * @note 该路径直接调用 clock_reparent 修改拓扑，没有持有 prepare_lock 与
 * enable_lock，与文件中其余改父路径的加锁约定不一致；属代码现状，本批仅登记不改。
 */
static void clock_core_reparent(struct clock_core *core, struct clock_core *new_parent)
{
    clock_reparent(core, new_parent);
    __clock_recalc_accuracies(core);
    __clock_recalc_rates(core, POST_RATE_CHANGE);
}

/**
 * @brief 改写父时钟的对外接口
 * @param[in] hw: 待改挂的硬件时钟，允许为 NULL
 * @param[in] new_parent: 新父时钟的硬件描述，NULL 表示变为孤儿
 *
 * 先做空指针保护，再把硬件描述换算成时钟核心后调用 clock_core_reparent，
 * 不校验新父是否在该时钟的候选父名单中。
 */
void clock_hw_reparent(struct clock_hw *hw, struct clock_hw *new_parent)
{
    if (!hw) {
        return;
    }

    clock_core_reparent(hw->core, !new_parent ? NULL : new_parent->core);
}

/**
 * @brief 检查某个时钟能否作为另一个时钟的父时钟
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] parent: 候选父时钟句柄，允许为 NULL
 * @return 可以作为父时钟返回 true；任一入参为 NULL 时也返回 true
 *
 * 任一入参为 NULL 时都按成功处理（空时钟是空操作）。若当前父时钟已然是它则直接命中；
 * 否则遍历候选父名字数组与候选父的时钟名做字符串比较。该判断只比较名字，
 * 不会解析或缓存父时钟指针，也不会改动硬件。
 */
bool clock_has_parent(struct clk *clk, struct clk *parent)
{
    struct clock_core *core, *parent_core;
    uint32_t           i;

    /* NULL clocks should be nops, so return success if either is NULL. */
    if (!clk || !parent) {
        return true;
    }

    core        = clk->core;
    parent_core = parent->core;

    /* Optimize for the case where the parent is already the parent. */
    if (core->parent == parent_core) {
        return true;
    }

    for (i = 0; i < core->num_parents; i++) {
        if (strcmp(core->parent_names[i], parent_core->name) == 0) {
            return true;
        }
    }

    return false;
}

VMM_ERR_XPORT_SYMBOL(clock_has_parent);

/**
 * @brief 在锁保护下把一个时钟改挂到新父时钟
 * @param[in] core: 待改挂的时钟核心，允许为 NULL
 * @param[in] parent: 新父时钟核心，NULL 表示丢弃父时钟
 * @return 成功返回 0；core 为空或父未变返回 0；多父却无改父回调返回 VMM_ERR_NOSYS；
 * 已准备且带 CLK_SET_PARENT_GATE 返回 VMM_ERR_BUSY；求下标失败返回该错误码；
 * 通知器返回停止掩码时原样返回其通知结果；硬件改父失败返回其错误码
 *
 * 全程持有 prepare_lock。先做快速返回：父未变、或多父时钟缺少 set_parent 回调、
 * 或时钟已准备却带 CLK_SET_PARENT_GATE 标志时不做任何改动。新父非空时先求其在
 * 候选数组中的下标并读取其缓存频率。取设备运行时 PM 引用后按新父频率预测子树
 * 频率并发送 PRE_RATE_CHANGE，任一通知器拒绝就跳到收尾、只释放 PM 引用。
 * 否则执行真正的改父，并按结果分别发送 ABORT 或 POST 通知、重算精度。
 */
static int clock_core_set_parent(struct clock_core *core, struct clock_core *parent)
{
    int      ret     = 0;
    int      p_index = 0;
    uint64_t p_rate  = 0;

    if (!core) {
        return 0;
    }

    /* prevent racing with updates to the clock topology */
    clock_prepare_lock();

    if (core->parent == parent) {
        goto out;
    }

    /* verify ops for for multi-parent clks */
    if ((core->num_parents > 1) && (!core->ops->set_parent)) {
        ret = VMM_ERR_NOSYS;
        goto out;
    }

    /* check that we are allowed to re-parent if the clock is in use */
    if ((core->flags & CLK_SET_PARENT_GATE) && core->prepare_count) {
        ret = VMM_ERR_BUSY;
        goto out;
    }

    /* try finding the new parent index */
    if (parent) {
        p_index = clock_fetch_parent_index(core, parent);

        if (p_index < 0) {
            vmm_lerror(__func__, "clk %s can not be parent of clk %s\n", parent->name, core->name);
            ret = p_index;
            goto out;
        }

        p_rate = parent->rate;
    }

    ret = clock_pm_runtime_get(core);

    if (ret) {
        goto out;
    }

    /* propagate PRE_RATE_CHANGE notifications */
    ret = __clock_speculate_rates(core, p_rate);

    /* abort if a driver objects */
    if (ret & NOTIFY_STOP_MASK) {
        goto runtime_put;
    }

    /* do the re-parent */
    ret = __clock_set_parent(core, parent, p_index);

    /* propagate rate an accuracy recalculation accordingly */
    if (ret) {
        __clock_recalc_rates(core, ABORT_RATE_CHANGE);
    } else {
        __clock_recalc_rates(core, POST_RATE_CHANGE);
        __clock_recalc_accuracies(core);
    }

runtime_put:
    clock_pm_runtime_put(core);
out:
    clock_prepare_unlock();

    return ret;
}

/**
 * @brief 切换多路选择器时钟输入源的对外接口
 * @param[in] clk: 待切换的消费者句柄，允许为 NULL
 * @param[in] parent: 新父时钟句柄，NULL 表示丢弃父时钟
 * @return 成功返回 0，失败返回底层错误码；clk 为 NULL 时返回 0
 *
 * 父时钟非空时把句柄换算成时钟核心再转调内部实现。若时钟处于已准备状态，
 * 调用期间它会临时保持使能；无法接受这种行为的时钟应设置 CLK_SET_PARENT_GATE，
 * 改为只允许在未准备时改父。成功后时钟树拓扑与缓存频率都会同步更新。
 */
int clock_set_parent(struct clk *clk, struct clk *parent)
{
    if (!clk) {
        return 0;
    }

    return clock_core_set_parent(clk->core, parent ? parent->core : NULL);
}

VMM_ERR_XPORT_SYMBOL(clock_set_parent);

/**
 * @brief 调整时钟信号的相位
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @param[in] degrees: 期望的相位偏移，单位为度，可为负
 * @return 成功返回 0；clk 为 NULL 时返回 0；时钟未提供相位回调时返回 VMM_ERR_INVALID，
 * 否则返回回调的错误码
 *
 * 入参先用 smod32 规整到负 360 到 360 之间，再折算到 0 到 360 的闭开区间。随后在
 * prepare_lock 保护下调用 set_phase 回调，只有回调成功才把新相位写入缓存。
 * 相位不会像频率那样沿时钟树传播，父时钟相位不影响子时钟。
 */
int clock_set_phase(struct clk *clk, int degrees)
{
    int ret = VMM_ERR_INVALID;

    if (!clk) {
        return 0;
    }

    /* sanity check degrees */
    degrees = smod32(degrees, 360);

    if (degrees < 0) {
        degrees += 360;
    }

    clock_prepare_lock();

    if (clk->core->ops->set_phase) {
        ret = clk->core->ops->set_phase(clk->core->hw, degrees);
    }

    if (!ret) {
        clk->core->phase = degrees;
    }

    clock_prepare_unlock();

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_set_phase);

/**
 * @brief 在锁保护下读取时钟相位
 * @param[in] core: 目标时钟核心
 * @return 缓存的相位值，单位为度
 *
 * 相位只在 set_phase 成功时更新，这里不访问硬件；加锁只是为了避免与并发改相位
 * 读到写了一半的状态。
 */
static int clock_core_get_phase(struct clock_core *core)
{
    int ret;

    clock_prepare_lock();
    ret = core->phase;
    clock_prepare_unlock();

    return ret;
}

/**
 * @brief 读取时钟相位的对外接口
 * @param[in] clk: 目标消费者句柄，允许为 NULL
 * @return 相位值，单位为度；clk 为 NULL 时返回 0
 */
int clock_get_phase(struct clk *clk)
{
    if (!clk) {
        return 0;
    }

    return clock_core_get_phase(clk->core);
}

VMM_ERR_XPORT_SYMBOL(clock_get_phase);

/**
 * @brief 判断两个消费者句柄是否指向同一个硬件时钟
 * @param[in] p: 参与比较的句柄
 * @param[in] q: 参与比较的句柄
 * @return 指向同一时钟核心返回 true，否则返回 false
 *
 * 先比较指针本身，相同（包括两个都是 NULL）即视为匹配；否则在两者都不是错误指针
 * 的前提下比较 core 指针。只比较身份，不比较频率、精度等属性。
 */
bool clock_is_match(const struct clk *p, const struct clk *q)
{
    /* trivial case: identical struct clk's or both NULL */
    if (p == q) {
        return true;
    }

    /* true if clk->core pointers match. Avoid dereferencing garbage */
    if (!VMM_IS_ERR_OR_NULL(p) && !VMM_IS_ERR_OR_NULL(q)) {
        if (p->core == q->core) {
            return true;
        }
    }

    return false;
}

VMM_ERR_XPORT_SYMBOL(clock_is_match);

/***        debugfs support        ***/

/**
 * @brief 按固定列宽打印单个时钟的摘要行
 * @param[in] cdev: 输出字符设备
 * @param[in] c: 目标时钟核心，为 NULL 时直接返回
 * @param[in] level: 层级，本实现未使用，输出中没有体现缩进
 *
 * 依次打印时钟名、使能计数、准备计数、当前频率、精度与相位，频率与精度通过加锁的
 * 读取接口获得，因此该函数不能在已持有 prepare_lock 的路径中调用。
 */
static void clock_summary_show_one(vmm_char_device_t *cdev, struct clock_core *c, int level)
{
    if (!c) {
        return;
    }

    vmm_cdev_printf(
        cdev, " %-30s %-11d %-12d %-11lu %-10lu %-3d\n", c->name, c->enable_count, c->prepare_count, clock_core_get_rate(c),
        clock_core_get_accuracy(c), clock_core_get_phase(c));
}

/**
 * @brief 递归打印一棵子树的摘要
 * @param[in] cdev: 输出字符设备
 * @param[in] c: 子树根时钟核心，为 NULL 时直接返回
 * @param[in] level: 当前层级，递归子时钟时加一
 *
 * 先打印自身摘要再按 children 链表顺序递归，层级只用于向下传递，实际输出仍是平铺列表。
 */
static void clock_summary_show_subtree(vmm_char_device_t *cdev, struct clock_core *c, int level)
{
    struct clock_core *child;

    if (!c) {
        return;
    }

    clock_summary_show_one(cdev, c, level);

    hlist_for_each_entry(child, &c->children, child_node) clock_summary_show_subtree(cdev, child, level + 1);
}

/**
 * @brief 打印整棵时钟树的摘要表
 * @param[in] cdev: 输出字符设备
 * @return 恒返回 0
 *
 * 先输出两条分隔线与列标题，再在 prepare_lock 保护下依次遍历根时钟链表与孤儿
 * 时钟链表打印各子树，最后补一条分隔线。持锁期间调用链只做加锁的读取与输出。
 */
int clock_summary_show(vmm_char_device_t *cdev)
{
    struct clock_core *c;

    vmm_cdev_printf(cdev, "----------------------------------------------------------------------------------------\n");
    vmm_cdev_printf(cdev, " clock                          enable_cnt  prepare_cnt  rate        accuracy   phase\n");
    vmm_cdev_printf(cdev, "----------------------------------------------------------------------------------------\n");

    clock_prepare_lock();

    hlist_for_each_entry(c, &clock_root_list, child_node) clock_summary_show_subtree(cdev, c, 0);

    hlist_for_each_entry(c, &clock_orphan_list, child_node) clock_summary_show_subtree(cdev, c, 0);

    clock_prepare_unlock();

    vmm_cdev_printf(cdev, "----------------------------------------------------------------------------------------\n");

    return 0;
}

VMM_ERR_XPORT_SYMBOL(clock_summary_show);

/**
 * @brief 输出换行并按层级打印制表符缩进
 * @param[in] cdev: 输出字符设备
 * @param[in] level: 层级，函数内部先自增再按新值打印缩进
 *
 * 每次调用先输出一个换行，因此调用点不需要额外补齐行首。
 */
static void clock_dump_indent(vmm_char_device_t *cdev, int level)
{
    level++;
    vmm_cdev_printf(cdev, "\n");

    while (level--) {
        vmm_cdev_printf(cdev, "\t");
    }
}

/**
 * @brief 以 JSON 风格打印单个时钟的字段
 * @param[in] cdev: 输出字符设备
 * @param[in] c: 目标时钟核心，为 NULL 时直接返回
 * @param[in] level: 当前层级，字段缩进用 level 加一
 *
 * 输出时钟名后逐个打印使能计数、准备计数、频率、精度与相位，字段之间以逗号分隔。
 * 结尾不输出右大括号，由调用者负责闭合对象。
 */
static void clock_dump_one(vmm_char_device_t *cdev, struct clock_core *c, int level)
{
    if (!c) {
        return;
    }

    clock_dump_indent(cdev, level);
    vmm_cdev_printf(cdev, "\"%s\": { ", c->name);
    clock_dump_indent(cdev, level + 1);
    vmm_cdev_printf(cdev, "\"enable_count\": %d,", c->enable_count);
    clock_dump_indent(cdev, level + 1);
    vmm_cdev_printf(cdev, "\"prepare_count\": %d,", c->prepare_count);
    clock_dump_indent(cdev, level + 1);
    vmm_cdev_printf(cdev, "\"rate\": %lu,", clock_core_get_rate(c));
    clock_dump_indent(cdev, level + 1);
    vmm_cdev_printf(cdev, "\"accuracy\": %lu", clock_core_get_accuracy(c));
    clock_dump_indent(cdev, level + 1);
    vmm_cdev_printf(cdev, "\"phase\": %d", clock_core_get_phase(c));
}

/**
 * @brief 递归打印一棵子树的 JSON 对象
 * @param[in] cdev: 输出字符设备
 * @param[in] c: 子树根时钟核心，为 NULL 时直接返回
 * @param[in] level: 当前层级，子时钟用 level 加一
 *
 * 先打印自身字段，再对每个子先输出逗号后递归，最后按当前层级输出右大括号闭合对象。
 */
static void clock_dump_subtree(vmm_char_device_t *cdev, struct clock_core *c, int level)
{
    struct clock_core *child;

    if (!c) {
        return;
    }

    clock_dump_one(cdev, c, level);

    hlist_for_each_entry(child, &c->children, child_node)
    {
        vmm_cdev_printf(cdev, ",");
        clock_dump_subtree(cdev, child, level + 1);
    }

    clock_dump_indent(cdev, level);
    vmm_cdev_printf(cdev, "}");
}

/**
 * @brief 以 JSON 风格导出整棵时钟树
 * @param[in] cdev: 输出字符设备
 * @return 恒返回 0
 *
 * 输出左大括号后在 prepare_lock 保护下遍历根时钟链表，用 first_node 标记控制逗号，
 * 再遍历孤儿时钟链表逐棵输出；解锁后补换行与右大括号。
 *
 * @note 根时钟链表为空而孤儿链表非空时，孤儿循环仍会先输出一个逗号，产生多余逗号
 * 导致输出不是合法 JSON；属代码现状，本批仅登记不改。
 */
int clock_dump(vmm_char_device_t *cdev)
{
    struct clock_core *c;
    bool               first_node = true;

    vmm_cdev_printf(cdev, "{");

    clock_prepare_lock();

    hlist_for_each_entry(c, &clock_root_list, child_node)
    {
        if (!first_node) {
            vmm_cdev_printf(cdev, ",");
        }

        first_node = false;
        clock_dump_subtree(cdev, c, 0);
    }

    hlist_for_each_entry(c, &clock_orphan_list, child_node)
    {
        vmm_cdev_printf(cdev, ",");
        clock_dump_subtree(cdev, c, 0);
    }

    clock_prepare_unlock();

    vmm_cdev_printf(cdev, "\n}\n");
    return 0;
}

VMM_ERR_XPORT_SYMBOL(clock_dump);

/**
 * @brief 注册时钟调试接口（空实现）
 * @param[in] core: 目标时钟核心，本实现未使用
 * @return 恒返回 0
 *
 * 本配置没有时钟调试文件系统，保留该钩子以便调用点无需条件编译。
 */
static inline int clock_debug_register(struct clock_core *core)
{
    return 0;
}

/**
 * @brief 在调试视图中同步父子关系（空实现）
 * @param[in] core: 改挂的时钟核心，本实现未使用
 * @param[in] new_parent: 新父时钟核心，本实现未使用
 *
 * 本配置没有时钟调试文件系统，保留该钩子使改父路径无需条件编译。
 * 注意函数体与签名在同一行，属正常代码，勿改写。
 */
static inline void clock_debug_reparent(struct clock_core *core, struct clock_core *new_parent) {}

/**
 * @brief 从调试视图中摘除时钟（空实现）
 * @param[in] core: 待摘除的时钟核心，本实现未使用
 *
 * 与 clock_debug_register 成对存在；本配置没有时钟调试文件系统，故不做任何事。
 */
static inline void clock_debug_unregister(struct clock_core *core) {}

/**
 * @brief 初始化时钟核心对象并把它接入时钟树
 * @param[in] core: 待初始化的时钟核心，允许为 NULL
 * @return 成功返回 0；空指针返回 VMM_ERR_INVALID；重名返回 VMM_ERR_EXIST；
 * 操作集不自洽返回 VMM_ERR_INVALID；取 PM 引用失败返回其错误码
 *
 * 全程持有 prepare_lock。先取设备运行时 PM 引用，失败直接跳到解锁。随后做重名检查
 * 与操作集自洽性检查：有 set_rate 必须有 round_rate 或 determine_rate 且必须有
 * recalc_rate；有 set_parent 必须有 get_parent；多父必须有 get_parent；有
 * set_rate_and_parent 必须有 set_parent 与 set_rate；候选父名字为 NULL 时仅告警。
 *
 * 接着解析初始父时钟并据此入树：有父则挂到父的 children 并继承孤儿状态；无候选父
 * 则挂入根链表且非孤儿；其余情况挂入孤儿链表并置孤儿。然后依次确定精度（优先
 * recalc_accuracy 回调，否则继承父）、相位（有 get_phase 才读硬件，否则为 0）、
 * 频率（优先 recalc_rate，否则继承父，二者同时写入缓存与请求频率）。
 *
 * 随后安全遍历孤儿链表，把本次注册后能找到父的孤儿通过 before 与 after 接口收养，
 * 并重算它们的精度与频率（不发通知）。之后调用 ops->init 完成平台相关初始化，
 * 对带 CLK_IS_CRITICAL 的时钟立即准备并使能，最后初始化引用计数。收尾阶段释放
 * PM 引用并解锁，成功时再注册调试接口。
 */
static int __clock_core_init(struct clock_core *core)
{
    int                i, ret;
    struct clock_core *orphan;
    struct hlist_node *tmp2;
    uint64_t           rate;

    if (!core) {
        return VMM_ERR_INVALID;
    }

    clock_prepare_lock();

    ret = clock_pm_runtime_get(core);

    if (ret) {
        goto unlock;
    }

    /* check to see if a clock with this name is already registered */
    if (clock_core_lookup(core->name)) {
        vmm_lerror(__func__, "clk %s already initialized\n", core->name);
        ret = VMM_ERR_EXIST;
        goto out;
    }

    /* check that clock_ops are sane.  See Documentation/clk.txt */
    if (core->ops->set_rate && !((core->ops->round_rate || core->ops->determine_rate) && core->ops->recalc_rate)) {
        vmm_lerror(__func__, "%s must implement .round_rate or .determine_rate in addition to .recalc_rate\n", core->name);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    if (core->ops->set_parent && !core->ops->get_parent) {
        vmm_lerror(__func__, "%s must implement .get_parent & .set_parent\n", core->name);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    if (core->num_parents > 1 && !core->ops->get_parent) {
        vmm_lerror(__func__, "%s must implement .get_parent as it has multi parents\n", core->name);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    if (core->ops->set_rate_and_parent && !(core->ops->set_parent && core->ops->set_rate)) {
        vmm_lerror(__func__, "%s must implement .set_parent & .set_rate\n", core->name);
        ret = VMM_ERR_INVALID;
        goto out;
    }

    /* throw a WARN if any entries in parent_names are NULL */
    for (i = 0; i < core->num_parents; i++) {
        WARN(!core->parent_names[i], "%s: invalid NULL in %s's .parent_names\n", __func__, core->name);
    }

    core->parent = __clock_init_parent(core);

    /*
     * Populate core->parent if parent has already been clock_core_init'd. If
     * parent has not yet been clock_core_init'd then place clk in the orphan
     * list.  If clk doesn't have any parents then place it in the root
     * clk list.
     *
     * Every time a new clk is clock_init'd then we walk the list of orphan
     * clocks and re-parent any that are children of the clock currently
     * being clock_init'd.
     */
    if (core->parent) {
        hlist_add_head(&core->child_node, &core->parent->children);
        core->orphan = core->parent->orphan;
    } else if (!core->num_parents) {
        hlist_add_head(&core->child_node, &clock_root_list);
        core->orphan = false;
    } else {
        hlist_add_head(&core->child_node, &clock_orphan_list);
        core->orphan = true;
    }

    /*
     * Set clk's accuracy.  The preferred method is to use
     * .recalc_accuracy. For simple clocks and lazy developers the default
     * fallback is to use the parent's accuracy.  If a clock doesn't have a
     * parent (or is orphaned) then accuracy is set to zero (perfect
     * clock).
     */
    if (core->ops->recalc_accuracy) {
        core->accuracy = core->ops->recalc_accuracy(core->hw, __clock_get_accuracy(core->parent));
    } else if (core->parent) {
        core->accuracy = core->parent->accuracy;
    } else {
        core->accuracy = 0;
    }

    /*
     * Set clk's phase.
     * Since a phase is by definition relative to its parent, just
     * query the current clock phase, or just assume it's in phase.
     */
    if (core->ops->get_phase) {
        core->phase = core->ops->get_phase(core->hw);
    } else {
        core->phase = 0;
    }

    /*
     * Set clk's rate.  The preferred method is to use .recalc_rate.  For
     * simple clocks and lazy developers the default fallback is to use the
     * parent's rate.  If a clock doesn't have a parent (or is orphaned)
     * then rate is set to zero.
     */
    if (core->ops->recalc_rate) {
        rate = core->ops->recalc_rate(core->hw, clock_core_get_rate_nolock(core->parent));
    } else if (core->parent) {
        rate = core->parent->rate;
    } else {
        rate = 0;
    }

    core->rate = core->req_rate = rate;

    /*
     * walk the list of orphan clocks and reparent any that newly finds a
     * parent.
     */
    hlist_for_each_entry_safe(orphan, tmp2, &clock_orphan_list, child_node)
    {
        struct clock_core *parent = __clock_init_parent(orphan);

        /*
         * we could call __clock_set_parent, but that would result in a
         * redundant call to the .set_rate op, if it exists
         */
        if (parent) {
            __clock_set_parent_before(orphan, parent);
            __clock_set_parent_after(orphan, parent, NULL);
            __clock_recalc_accuracies(orphan);
            __clock_recalc_rates(orphan, 0);
        }
    }

    /*
     * optional platform-specific magic
     *
     * The .init callback is not used by any of the basic clock types, but
     * exists for weird hardware that must perform initialization magic.
     * Please consider other ways of solving initialization problems before
     * using this callback, as its use is discouraged.
     */
    if (core->ops->init) {
        core->ops->init(core->hw);
    }

    if (core->flags & CLK_IS_CRITICAL) {
        uint64_t flags;

        clock_core_prepare(core);

        flags = clock_enable_lock();
        clock_core_enable(core);
        clock_enable_unlock(flags);
    }

    xref_init(&core->ref);
out:
    clock_pm_runtime_put(core);
unlock:
    clock_prepare_unlock();

    if (!ret) {
        clock_debug_register(core);
    }

    return ret;
}

/**
 * @brief 为一个硬件时钟创建新的消费者句柄
 * @param[in] hw: 目标硬件时钟；为空或错误指针时原样返回该错误
 * @param[in] dev_id: 申请方设备标识，仅用于日志，按指针保存不复制
 * @param[in] con_id: 连接标识，内部复制一份，句柄释放时一并释放
 * @return 新句柄；分配失败返回 VMM_ERR_NOMEM 错误指针
 *
 * 句柄用 vmm_zalloc 清零，因此频率下限默认为 0、上限显式置为 ULONG_MAX。填写
 * core 与标识后，在 prepare_lock 保护下头插到 core->clks 链表，使该消费者立即
 * 参与频率上下限的汇总。
 */
struct clk *__clock_create_clock(struct clock_hw *hw, const char *dev_id, const char *con_id)
{
    struct clk *clk;

    /* This is to allow this function to be chained to others */
    if (VMM_IS_ERR_OR_NULL(hw)) {
        return VMM_ERR_RR_CAST(hw);
    }

    clk = vmm_zalloc(sizeof(*clk));

    if (!clk) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    clk->core     = hw->core;
    clk->dev_id   = dev_id;
    clk->con_id   = vmm_strdup_const(con_id);
    clk->max_rate = ULONG_MAX;

    clock_prepare_lock();
    hlist_add_head(&clk->clks_node, &hw->core->clks);
    clock_prepare_unlock();

    return clk;
}

/**
 * @brief 释放一个消费者句柄
 * @param[in] clk: 待释放的句柄，调用者需保证非空
 *
 * 在 prepare_lock 保护下把句柄从 core->clks 链表摘除，随后释放创建时复制的连接
 * 标识字符串与句柄本身。该函数不递减时钟核心的引用计数，属于创建失败路径的清理
 * 手段；正常释放路径应使用 __clock_put。
 */
void __clock_free_clock(struct clk *clk)
{
    clock_prepare_lock();
    hlist_del(&clk->clks_node);
    clock_prepare_unlock();

    if (clk->con_id) {
        vmm_free((void *)clk->con_id);
    }

    vmm_free(clk);
}

/**
 * @brief 注册一个新的硬件时钟并返回其默认句柄
 * @param[in] dev: 注册该时钟的设备，允许为 NULL；仅当设备启用运行时电源管理时才记录
 * @param[in] hw: 硬件相关时钟数据，注册成功后其 core 与 clk 字段被回填
 * @return 成功返回新时钟的默认句柄；失败返回错误指针
 *
 * 依次分配时钟核心、复制时钟名、记录操作集与标志、回填 hw->core、把候选父名字
 * 逐个复制成本地副本、分配候选父指针缓存并初始化消费者链表头，然后创建默认句柄
 * 并调用 __clock_core_init 接入时钟树。任一步失败都按相反顺序逐级释放已分配资源，
 * 最后释放核心自身并返回错误指针。子树链表头依赖 vmm_zalloc 的清零结果作为空链表，
 * 注册流程没有显式初始化。
 */
struct clk *clock_register(vmm_device_t *dev, struct clock_hw *hw)
{
    int                i, ret;
    struct clock_core *core;

    core = vmm_zalloc(sizeof(*core));

    if (!core) {
        ret = VMM_ERR_NOMEM;
        goto fail_out;
    }

    core->name = vmm_strdup_const(hw->init->name);

    if (!core->name) {
        ret = VMM_ERR_NOMEM;
        goto fail_name;
    }

    core->ops = hw->init->ops;

    if (dev && pm_runtime_enabled(dev)) {
        core->dev = dev;
    }

    core->hw           = hw;
    core->flags        = hw->init->flags;
    core->num_parents  = hw->init->num_parents;
    core->min_rate     = 0;
    core->max_rate     = ULONG_MAX;
    hw->core           = core;

    /* allocate local copy in case parent_names is __initdata */
    core->parent_names = vmm_calloc(core->num_parents, sizeof(char *));

    if (!core->parent_names) {
        ret = VMM_ERR_NOMEM;
        goto fail_parent_names;
    }

    /* copy each string name in case parent_names is __initdata */
    for (i = 0; i < core->num_parents; i++) {
        core->parent_names[i] = vmm_strdup_const(hw->init->parent_names[i]);

        if (!core->parent_names[i]) {
            ret = VMM_ERR_NOMEM;
            goto fail_parent_names_copy;
        }
    }

    /* avoid unnecessary string look-ups of clock_core's possible parents. */
    core->parents = vmm_calloc(core->num_parents, sizeof(*core->parents));

    if (!core->parents) {
        ret = VMM_ERR_NOMEM;
        goto fail_parents;
    };

    INIT_HLIST_HEAD(&core->clks);

    hw->clk = __clock_create_clock(hw, NULL, NULL);

    if (VMM_IS_ERR(hw->clk)) {
        ret = VMM_PTR_ERR(hw->clk);
        goto fail_parents;
    }

    ret = __clock_core_init(core);

    if (!ret) {
        return hw->clk;
    }

    __clock_free_clock(hw->clk);
    hw->clk = NULL;

fail_parents:
    vmm_free(core->parents);
fail_parent_names_copy:

    while (--i >= 0) {
        vmm_free((void *)core->parent_names[i]);
    }

    vmm_free((void *)core->parent_names);
fail_parent_names:
    vmm_free((void *)core->name);
fail_name:
    vmm_free(core);
fail_out:
    return VMM_ERR_RR_PTR(ret);
}

VMM_ERR_XPORT_SYMBOL(clock_register);

/**
 * @brief 注册硬件时钟并以整数错误码返回结果
 * @param[in] dev: 注册该时钟的设备，允许为 NULL
 * @param[in] hw: 硬件相关时钟数据
 * @return 成功返回 0，失败返回负的错误码
 *
 * 是 clock_register 的整数错误码封装，通过 VMM_PTR_RET 把错误指针折算成错误码；
 * 驱动调用后必须检查返回值再使用 hw 中的句柄。
 */
int clock_hw_register(vmm_device_t *dev, struct clock_hw *hw)
{
    return VMM_PTR_RET(clock_register(dev, hw));
}

VMM_ERR_XPORT_SYMBOL(clock_hw_register);

/**
 * @brief 时钟核心引用计数归零时的释放回调
 * @param[in] ref: 嵌入式引用计数字段
 *
 * 通过 container_of 反查出所属时钟核心，依次释放候选父指针缓存、每个候选父名字、
 * 名字数组、时钟名与核心自身。入口断言持有 prepare_lock，因此调用者必须先加锁再
 * 递减引用计数。
 */
static void __clock_release(struct xref *ref)
{
    struct clock_core *core = container_of(ref, struct clock_core, ref);
    int                i    = core->num_parents;

    lockdep_assert_held(&prepare_lock);

    vmm_free(core->parents);

    while (--i >= 0) {
        vmm_free((void *)core->parent_names[i]);
    }

    vmm_free((void *)core->parent_names);
    vmm_free((void *)core->name);
    vmm_free(core);
}

/**
 * @brief 已注销时钟的空准备与空使能实现
 * @param[in] hw: 目标硬件时钟，本实现未使用
 * @return 恒返回 VMM_ERR_IO，表示硬件已不可访问
 *
 * 时钟注销后操作集被整体替换为这组空实现，若仍有消费者试图准备或使能，
 * 会得到 I/O 错误而不是访问已释放的数据。
 */
static int clock_nodrv_prepare_enable(struct clock_hw *hw)
{
    return VMM_ERR_IO;
}

/**
 * @brief 已注销时钟的空关闭与空撤销准备实现
 * @param[in] hw: 目标硬件时钟，本实现未使用
 *
 * 只触发一次 WARN_ON，用于暴露“对已注销时钟做关闭操作”的调用路径错误，
 * 除此之外不做任何硬件或软件状态修改。
 */
static void clock_nodrv_disable_unprepare(struct clock_hw *hw)
{
    WARN_ON(1);
}

/**
 * @brief 已注销时钟的空设频实现
 * @param[in] hw: 目标硬件时钟，本实现未使用
 * @param[in] rate: 目标频率，本实现未使用
 * @param[in] parent_rate: 父时钟频率，本实现未使用
 * @return 恒返回 VMM_ERR_IO
 */
static int clock_nodrv_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    return VMM_ERR_IO;
}

/**
 * @brief 已注销时钟的空改父实现
 * @param[in] hw: 目标硬件时钟，本实现未使用
 * @param[in] index: 候选父下标，本实现未使用
 * @return 恒返回 VMM_ERR_IO
 */
static int clock_nodrv_set_parent(struct clock_hw *hw, uint8_t index)
{
    return VMM_ERR_IO;
}

static const struct clock_ops clock_nodrv_ops = {
    .enable     = clock_nodrv_prepare_enable,
    .disable    = clock_nodrv_disable_unprepare,
    .prepare    = clock_nodrv_prepare_enable,
    .unprepare  = clock_nodrv_disable_unprepare,
    .set_rate   = clock_nodrv_set_rate,
    .set_parent = clock_nodrv_set_parent,
};

/**
 * @brief 注销一个已注册的时钟
 * @param[in] clk: 待注销的时钟默认句柄
 *
 * 空指针或错误指针只触发告警后返回。先注销调试接口，再持 prepare_lock 处理：若操作
 * 集已是空实现说明重复注销，打印错误后跳出；否则在 enable_lock 下把操作集整体换成
 * 空实现，使仍在使用的消费者只能拿到 I/O 错误。随后把每个子时钟改挂为孤儿（内部
 * 会重入 prepare_lock，依赖同 vcpu 重入机制），用 hlist_del_init 把自己从链表摘除，
 * 若仍有准备计数则告警，最后递减核心引用计数，归零时由 __clock_release 释放内存。
 */
void clock_unregister(struct clk *clk)
{
    uint64_t flags;

    if (!clk || WARN_ON(VMM_IS_ERR(clk))) {
        return;
    }

    clock_debug_unregister(clk->core);

    clock_prepare_lock();

    if (clk->core->ops == &clock_nodrv_ops) {
        vmm_lerror(__func__, "unregistered clock: %s\n", clk->core->name);
        goto unlock;
    }

    /*
     * Assign empty clock ops for consumers that might still hold
     * a reference to this clock.
     */
    flags          = clock_enable_lock();
    clk->core->ops = &clock_nodrv_ops;
    clock_enable_unlock(flags);

    if (!hlist_empty(&clk->core->children)) {
        struct clock_core *child;
        struct hlist_node *t;

        /* Reparent all children to the orphan list. */
        hlist_for_each_entry_safe(child, t, &clk->core->children, child_node) clock_core_set_parent(child, NULL);
    }

    hlist_del_init(&clk->core->child_node);

    if (clk->core->prepare_count) {
        vmm_lwarning(__func__, "unregistering prepared clock: %s\n", clk->core->name);
    }

    xref_put(&clk->core->ref, __clock_release);
unlock:
    clock_prepare_unlock();
}

VMM_ERR_XPORT_SYMBOL(clock_unregister);

/**
 * @brief 注销硬件时钟
 * @param[in] hw: 目标硬件时钟
 *
 * 直接转调 clock_unregister 注销其默认句柄，不做额外的空指针检查。
 */
void clock_hw_unregister(struct clock_hw *hw)
{
    clock_unregister(hw->clk);
}

VMM_ERR_XPORT_SYMBOL(clock_hw_unregister);

/**
 * @brief 设备资源释放回调：注销托管注册的时钟
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，存放注册时保存的时钟句柄
 *
 * 取出资源槽中的句柄并调用 clock_unregister，由设备资源框架在驱动解绑时调用。
 */
static void devm_clock_release(vmm_device_t *dev, void *res)
{
    clock_unregister(*(struct clk **)res);
}

/**
 * @brief 设备资源释放回调：注销托管注册的硬件时钟
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，存放注册时保存的硬件时钟指针
 *
 * 取出资源槽中的指针并调用 clock_hw_unregister。
 */
static void devm_clock_hw_release(vmm_device_t *dev, void *res)
{
    clock_hw_unregister(*(struct clock_hw **)res);
}

/**
 * @brief 受设备资源管理的时钟注册
 * @param[in] dev: 注册该时钟的设备
 * @param[in] hw: 硬件相关时钟数据
 * @return 成功返回时钟句柄；资源槽分配失败返回 VMM_ERR_NOMEM 错误指针，
 * 注册失败则原样返回注册错误
 *
 * 先分配资源槽用于托管句柄。注册成功后把句柄存进槽并登记到设备资源，驱动解绑时
 * 自动注销；注册失败则释放资源槽，避免泄漏。
 */
struct clk *devm_clock_register(vmm_device_t *dev, struct clock_hw *hw)
{
    struct clk  *clk;
    struct clk **clkp;

    clkp = vmm_device_resource_alloc(devm_clock_release, sizeof(*clkp));

    if (!clkp) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    clk = clock_register(dev, hw);

    if (!VMM_IS_ERR(clk)) {
        *clkp = clk;
        vmm_device_resource_add(dev, clkp);
    } else {
        vmm_device_resource_free(clkp);
    }

    return clk;
}

VMM_ERR_XPORT_SYMBOL(devm_clock_register);

/**
 * @brief 受设备资源管理的硬件时钟注册
 * @param[in] dev: 注册该时钟的设备
 * @param[in] hw: 硬件相关时钟数据
 * @return 成功返回 0，失败返回负错误码
 *
 * 与 devm_clock_register 相同，只是保存硬件时钟指针并以整数错误码返回结果；
 * 注册成功后设备解绑时自动调用 clock_hw_unregister。
 */
int devm_clock_hw_register(vmm_device_t *dev, struct clock_hw *hw)
{
    struct clock_hw **hwp;
    int               ret;

    hwp = vmm_device_resource_alloc(devm_clock_hw_release, sizeof(*hwp));

    if (!hwp) {
        return VMM_ERR_NOMEM;
    }

    ret = clock_hw_register(dev, hw);

    if (!ret) {
        *hwp = hw;
        vmm_device_resource_add(dev, hwp);
    } else {
        vmm_device_resource_free(hwp);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(devm_clock_hw_register);

/**
 * @brief 资源匹配回调：判断资源槽是否托管指定时钟句柄
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，其内容就是保存的时钟句柄
 * @param[in] data: 待比较的时钟句柄
 * @return 匹配返回 1，否则返回 0；资源槽内容为空时告警并返回 0
 *
 * 把资源槽内存直接当作句柄值读取，因此只适用于按值保存指针的资源。
 */
static int devm_clock_match(vmm_device_t *dev, void *res, void *data)
{
    struct clk *c = res;

    if (WARN_ON(!c)) {
        return 0;
    }

    return c == data;
}

/**
 * @brief 资源匹配回调：判断资源槽是否托管指定硬件时钟
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，其内容就是保存的硬件时钟指针
 * @param[in] data: 待比较的硬件时钟指针
 * @return 匹配返回 1，否则返回 0；资源槽内容为空时告警并返回 0
 */
static int devm_clock_hw_match(vmm_device_t *dev, void *res, void *data)
{
    struct clock_hw *hw = res;

    if (WARN_ON(!hw)) {
        return 0;
    }

    return hw == data;
}

/**
 * @brief 提前释放托管注册的时钟
 * @param[in] dev: 注册该时钟的设备
 * @param[in] clk: 待注销的时钟句柄
 *
 * 通过资源框架按句柄匹配并执行释放回调，匹配不到或释放出错时触发告警。正常情况下
 * 无需调用，设备解绑时资源框架会自动完成注销。
 */
void devm_clock_unregister(vmm_device_t *dev, struct clk *clk)
{
    WARN_ON(vmm_device_resource_release(dev, devm_clock_release, devm_clock_match, clk));
}

VMM_ERR_XPORT_SYMBOL(devm_clock_unregister);

/**
 * @brief 提前释放托管注册的硬件时钟
 * @param[in] dev: 注册该时钟的设备
 * @param[in] hw: 待注销的硬件时钟指针
 *
 * 通过资源框架按指针匹配并执行释放回调，匹配失败时触发告警。
 */
void devm_clock_hw_unregister(vmm_device_t *dev, struct clock_hw *hw)
{
    WARN_ON(vmm_device_resource_release(dev, devm_clock_hw_release, devm_clock_hw_match, hw));
}

VMM_ERR_XPORT_SYMBOL(devm_clock_hw_unregister);

/**
 * @brief 增加时钟核心的引用计数
 * @param[in] clk: 消费者句柄，允许为 NULL
 * @return 恒返回 1
 *
 * 句柄有效时对 core->ref 做一次递增，保证在消费者持有句柄期间时钟核心不被释放。
 *
 * @note 函数在 clk 或 core 为空、未真正增加引用时仍返回 1，调用方无法区分“已加引用”
 * 与“未加引用”，随后的 __clock_put 会出现计数不配平；属代码现状，本批仅登记不改。
 */
int __clock_get(struct clk *clk)
{
    struct clock_core *core = !clk ? NULL : clk->core;

    if (core) {
        xref_get(&core->ref);
    }

    return 1;
}

/**
 * @brief 释放消费者句柄并减少时钟核心引用计数
 * @param[in] clk: 待释放的句柄，空指针或错误指针时告警并返回
 *
 * 持 prepare_lock 先把句柄从 core->clks 链表摘除，因此它不再参与频率上下限汇总；
 * 若摘除后当前请求频率已落在该句柄允许区间之外，则按核心记录的请求频率重新设频，
 * 撤销该消费者施加的限制。随后递减核心引用计数，归零时释放核心，解锁后释放句柄
 * 自身，创建时复制的连接标识也随之释放。
 */
void __clock_put(struct clk *clk)
{
    if (!clk || WARN_ON(VMM_IS_ERR(clk))) {
        return;
    }

    clock_prepare_lock();

    hlist_del(&clk->clks_node);

    if (clk->min_rate > clk->core->req_rate || clk->max_rate < clk->core->req_rate) {
        clock_core_set_rate_nolock(clk->core, clk->core->req_rate);
    }

    xref_put(&clk->core->ref, __clock_release);

    clock_prepare_unlock();

    vmm_free(clk);
}

/***        clk rate change notifiers        ***/

/**
 * @brief 为时钟注册频率变更通知器
 * @param[in] clk: 要监视的消费者句柄
 * @param[in] nb: 通知块，回调中不得再调用时钟框架的顶层接口以免重入锁
 * @return 成功返回 0；任一入参为空返回 VMM_ERR_INVALID；分配失败返回 VMM_ERR_NOMEM；
 * 否则原样返回原子通知链注册的结果
 *
 * 持 prepare_lock 先在全局链表中查找该句柄的通知器容器，找不到就新分配一个并初始化
 * 原子通知链后挂入链表；随后把通知块注册到容器，并递增核心的通知器计数。
 *
 * @note 两个缺陷：链表为空时遍历变量并未指向任何真实节点却被直接解引用判断，属未定义
 * 行为；通知块注册失败时仍会递增通知器计数，导致计数与实际订阅数不符。
 * 属代码现状，本批仅登记不改。
 */
int clock_notifier_register(struct clk *clk, vmm_notifier_block_t *nb)
{
    struct clock_notifier *cn;
    int                    ret = VMM_ERR_NOMEM;

    if (!clk || !nb) {
        return VMM_ERR_INVALID;
    }

    clock_prepare_lock();

    /* search the list of notifiers for this clk */

    list_for_each_entry(cn, &clock_notifier_list, node) if (cn->clk == clk) break;

    /* if clk wasn't in the notifier list, allocate new clock_notifier */
    if (cn->clk != clk) {
        cn = vmm_zalloc(sizeof(*cn));

        if (!cn) {
            goto out;
        }

        cn->clk = clk;
        ATOMIC_INIT_NOTIFIER_CHAIN(&cn->notifier_head);

        list_add(&cn->node, &clock_notifier_list);
    }

    ret = vmm_atomic_notifier_register(&cn->notifier_head, nb);

    clk->core->notifier_count++;

out:
    clock_prepare_unlock();

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_notifier_register);

/**
 * @brief 注销时钟频率变更通知器
 * @param[in] clk: 之前注册时使用的消费者句柄
 * @param[in] nb: 待注销的通知块
 * @return 成功返回 0；任一入参为空返回 VMM_ERR_INVALID；句柄上找不到通知器容器返回
 * VMM_ERR_NOENT；否则原样返回原子通知链反注册的结果
 *
 * 持 prepare_lock 查找该句柄的通知器容器，命中后反注册通知块并递减核心的通知器计数，
 * 若容器中的通知链已空则从全局链表摘除并释放容器。
 *
 * @note 与注册函数同样的缺陷：链表为空时遍历变量未指向真实节点即被解引用；反注册
 * 失败时也会递减通知器计数，可能把计数减成负数。属代码现状，本批仅登记不改。
 */
int clock_notifier_unregister(struct clk *clk, vmm_notifier_block_t *nb)
{
    struct clock_notifier *cn  = NULL;
    int                    ret = VMM_ERR_INVALID;

    if (!clk || !nb) {
        return VMM_ERR_INVALID;
    }

    clock_prepare_lock();

    list_for_each_entry(cn, &clock_notifier_list, node) if (cn->clk == clk) break;

    if (cn->clk == clk) {
        ret = vmm_atomic_notifier_unregister(&cn->notifier_head, nb);

        clk->core->notifier_count--;

        /* XXX the notifier code should handle this better */
        if (!cn->notifier_head.head) {
            list_del(&cn->node);
            vmm_free(cn);
        }
    } else {
        ret = VMM_ERR_NOENT;
    }

    clock_prepare_unlock();

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_notifier_unregister);

#ifdef CONFIG_OF
/**
 * @struct of_clock_provider
 * @brief 设备树时钟提供者的登记项
 *
 * 成员说明：
 * - link：挂入全局提供者链表的节点
 * - node：提供者对应的设备树节点，登记时取一次节点引用
 * - get：按时钟说明符返回时钟句柄的回调
 * - get_hw：按时钟说明符返回硬件时钟的回调，与 get 二者至少有一个非空
 * - data：回调的上下文指针，通常指向提供者的单时钟或多时钟数据表
 */
struct of_clock_provider {
    list_head_t link;

    vmm_device_tree_node_t *node;
    struct clk *(*get)(struct vmm_device_tree_phandle_args *clkspec, void *data);
    struct clock_hw *(*get_hw)(struct vmm_device_tree_phandle_args *clkspec, void *data);
    void *data;
};

/**
 * @brief 已登记的设备树时钟提供者链表，由 of_clock_slock 保护
 */
static LIST_HEAD(of_clock_providers);
/**
 * @brief 保护设备树提供者链表的自旋锁
 *
 * 查询路径会在持锁期间创建消费者句柄，因此该锁内不能执行可能睡眠的操作。
 */
static DEFINE_SPINLOCK(of_clock_slock);

/**
 * @brief 单时钟提供者的取句柄回调
 * @param[in] clkspec: 时钟说明符，本实现未使用
 * @param[in] data: 提供者的时钟句柄
 * @return 原样返回 data
 *
 * 适用于整个节点只导出一个时钟的提供者，可直接作为 of_clock_add_provider 的回调。
 */
struct clk *of_clock_src_simple_get(struct vmm_device_tree_phandle_args *clkspec, void *data)
{
    return data;
}

VMM_ERR_XPORT_SYMBOL(of_clock_src_simple_get);

/**
 * @brief 单时钟提供者的取硬件时钟回调
 * @param[in] clkspec: 时钟说明符，本实现未使用
 * @param[in] data: 提供者的硬件时钟指针
 * @return 原样返回 data
 */
struct clock_hw *of_clock_hw_simple_get(struct vmm_device_tree_phandle_args *clkspec, void *data)
{
    return data;
}

VMM_ERR_XPORT_SYMBOL(of_clock_hw_simple_get);

/**
 * @brief 多时钟提供者的取句柄回调
 * @param[in] clkspec: 时钟说明符，第一个参数作为时钟下标
 * @param[in] data: 指向多时钟数据表
 * @return 对应下标的时钟句柄；下标越界时打印错误并返回 VMM_ERR_INVALID 错误指针
 */
struct clk *of_clock_src_onecell_get(struct vmm_device_tree_phandle_args *clkspec, void *data)
{
    struct clock_onecell_data *clock_data = data;
    uint32_t                   idx        = clkspec->args[0];

    if (idx >= clock_data->clock_num) {
        vmm_lerror(__func__, "invalid clock index %u\n", idx);
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    return clock_data->clks[idx];
}

VMM_ERR_XPORT_SYMBOL(of_clock_src_onecell_get);

/**
 * @brief 多时钟提供者的取硬件时钟回调
 * @param[in] clkspec: 时钟说明符，第一个参数作为时钟下标
 * @param[in] data: 指向多硬件时钟数据表
 * @return 对应下标的硬件时钟指针；下标越界时打印错误并返回错误指针
 */
struct clock_hw *of_clock_hw_onecell_get(struct vmm_device_tree_phandle_args *clkspec, void *data)
{
    struct clock_hw_onecell_data *hw_data = data;
    uint32_t                      idx     = clkspec->args[0];

    if (idx >= hw_data->num) {
        vmm_lerror(__func__, "invalid index %u\n", idx);
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    return hw_data->hws[idx];
}

VMM_ERR_XPORT_SYMBOL(of_clock_hw_onecell_get);

/**
 * @brief 把设备树节点登记为时钟提供者
 * @param[in] np: 提供者对应的设备树节点
 * @param[in] clock_src_get: 按时钟说明符返回时钟句柄的回调
 * @param[in] data: 传给回调的上下文指针
 * @return 成功返回 0；分配失败返回 VMM_ERR_NOMEM；否则返回设置提供者默认值的结果
 *
 * 分配登记项后取一次节点引用、记录回调与上下文，并在自旋锁保护下头插到全局提供者
 * 链表；随后调用 of_clock_set_defaults 解析节点的时钟默认值，失败时删除刚登记的
 * 提供者，避免留下半初始化的表项。
 */
int of_clock_add_provider(
    vmm_device_tree_node_t *np, struct clk *(*clock_src_get)(struct vmm_device_tree_phandle_args *clkspec, void *data), void *data)
{
    struct of_clock_provider *cp;
    int                       ret;

    cp = vmm_zalloc(sizeof(struct of_clock_provider));

    if (!cp) {
        return VMM_ERR_NOMEM;
    }

    cp->node = vmm_device_tree_ref_node(np);
    cp->data = data;
    cp->get  = clock_src_get;

    vmm_spin_lock(&of_clock_slock);
    list_add(&cp->link, &of_clock_providers);
    vmm_spin_unlock(&of_clock_slock);

    ret = of_clock_set_defaults(np, true);

    if (ret < 0) {
        of_clock_del_provider(np);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(of_clock_add_provider);

/**
 * @brief 把设备树节点登记为硬件时钟提供者
 * @param[in] np: 提供者对应的设备树节点
 * @param[in] get: 按时钟说明符返回硬件时钟的回调
 * @param[in] data: 传给回调的上下文指针
 * @return 成功返回 0；分配失败返回 VMM_ERR_NOMEM；否则返回设置提供者默认值的结果
 *
 * 与 of_clock_add_provider 流程相同，区别是登记 get_hw 回调而非取句柄回调，
 * 查询方可以跳过创建消费者句柄直接拿到硬件时钟。
 */
int of_clock_add_hw_provider(
    vmm_device_tree_node_t *np, struct clock_hw *(*get)(struct vmm_device_tree_phandle_args *clkspec, void *data), void *data)
{
    struct of_clock_provider *cp;
    int                       ret;

    cp = vmm_zalloc(sizeof(*cp));

    if (!cp) {
        return VMM_ERR_NOMEM;
    }

    cp->node   = vmm_device_tree_ref_node(np);
    cp->data   = data;
    cp->get_hw = get;

    vmm_spin_lock(&of_clock_slock);
    list_add(&cp->link, &of_clock_providers);
    vmm_spin_unlock(&of_clock_slock);

    ret = of_clock_set_defaults(np, true);

    if (ret < 0) {
        of_clock_del_provider(np);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(of_clock_add_hw_provider);

/**
 * @brief 设备资源释放回调：删除托管登记的时钟提供者
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，存放登记时保存的设备树节点指针
 *
 * 取出节点指针并调用 of_clock_del_provider。
 */
static void devm_of_clock_release_provider(vmm_device_t *dev, void *res)
{
    of_clock_del_provider(*(vmm_device_tree_node_t **)res);
}

/**
 * @brief 受设备资源管理的硬件时钟提供者登记
 * @param[in] dev: 所属设备，其设备树节点即提供者节点
 * @param[in] get: 按时钟说明符返回硬件时钟的回调
 * @param[in] data: 传给回调的上下文指针
 * @return 成功返回 0；资源槽分配失败返回 VMM_ERR_NOMEM；否则返回登记结果
 *
 * 以设备自身的设备树节点为提供者节点。登记成功后把节点指针存入资源槽并登记到设备
 * 资源，驱动解绑时自动删除提供者；登记失败则释放资源槽。
 */
int devm_of_clock_add_hw_provider(vmm_device_t *dev, struct clock_hw *(*get)(struct vmm_device_tree_phandle_args *clkspec, void *data), void *data)
{
    vmm_device_tree_node_t **ptr, *np;
    int                      ret;

    ptr = vmm_device_resource_alloc(devm_of_clock_release_provider, sizeof(*ptr));

    if (!ptr) {
        return VMM_ERR_NOMEM;
    }

    np  = dev->of_node;
    ret = of_clock_add_hw_provider(np, get, data);

    if (!ret) {
        *ptr = np;
        vmm_device_resource_add(dev, ptr);
    } else {
        vmm_device_resource_free(ptr);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(devm_of_clock_add_hw_provider);

/**
 * @brief 删除按节点登记的时钟提供者
 * @param[in] np: 提供者对应的设备树节点
 *
 * 在自旋锁保护下遍历全局提供者链表，找到节点相同的表项后摘链、释放节点引用并释放
 * 登记项本身；找不到匹配项时静默返回。释放动作发生在持自旋锁期间，因此该函数不能在
 * 会睡眠的上下文中使用。
 */
void of_clock_del_provider(vmm_device_tree_node_t *np)
{
    struct of_clock_provider *cp;

    vmm_spin_lock(&of_clock_slock);
    list_for_each_entry(cp, &of_clock_providers, link)
    {
        if (cp->node == np) {
            list_del(&cp->link);
            vmm_device_tree_dref_node(cp->node);
            vmm_free(cp);
            break;
        }
    }
    vmm_spin_unlock(&of_clock_slock);
}

VMM_ERR_XPORT_SYMBOL(of_clock_del_provider);

/**
 * @brief 资源匹配回调：判断资源槽是否托管指定提供者节点
 * @param[in] dev: 所属设备，本实现未使用
 * @param[in] res: 资源槽，其内容为保存的设备树节点指针
 * @param[in] data: 待比较的设备树节点
 * @return 匹配返回 1，否则返回 0；资源槽或其内容为空时告警并返回 0
 */
static int devm_clock_provider_match(vmm_device_t *dev, void *res, void *data)
{
    vmm_device_tree_node_t **np = res;

    if (WARN_ON(!np || !*np)) {
        return 0;
    }

    return *np == data;
}

/**
 * @brief 删除设备托管登记的时钟提供者
 * @param[in] dev: 所属设备，用其设备树节点作为匹配依据
 *
 * 以设备的设备树节点为匹配数据释放对应资源，匹配失败或释放出错时触发告警。
 */
void devm_of_clock_del_provider(vmm_device_t *dev)
{
    int ret;

    ret = vmm_device_resource_release(dev, devm_of_clock_release_provider, devm_clock_provider_match, dev->of_node);

    WARN_ON(ret);
}

VMM_ERR_XPORT_SYMBOL(devm_of_clock_del_provider);

/**
 * @brief 通过提供者把时钟说明符解析成硬件时钟
 * @param[in] provider: 命中的提供者登记项
 * @param[in] clkspec: 时钟说明符
 * @return 硬件时钟指针；回调失败时原样返回其错误指针；取句柄方式的回调返回错误时
 * 也把错误转换后传出
 *
 * 提供者直接登记了取硬件时钟回调时优先使用它；否则调用取句柄回调拿到消费者句柄，
 * 再从该句柄取得硬件描述。走回调路径不会占用句柄引用。
 */
static struct clock_hw *__of_clock_get_hw_from_provider(struct of_clock_provider *provider, struct vmm_device_tree_phandle_args *clkspec)
{
    struct clk *clk;

    if (provider->get_hw) {
        return provider->get_hw(clkspec, provider->data);
    }

    clk = provider->get(clkspec, provider->data);

    if (VMM_IS_ERR(clk)) {
        return VMM_ERR_RR_CAST(clk);
    }

    return __clock_get_hw(clk);
}

/**
 * @brief 遍历提供者链表，为时钟说明符创建一个消费者句柄
 * @param[in] clkspec: 时钟说明符，允许为 NULL
 * @param[in] dev_id: 申请方设备标识，仅用于日志
 * @param[in] con_id: 连接标识，创建句柄时会被复制
 * @return 成功返回已增加引用的新句柄；说明符为空返回 VMM_ERR_INVALID 错误指针；
 * 未找到匹配提供者时返回 VMM_ERR_PROBE_DEFER 错误指针
 *
 * 整个遍历过程持有提供者自旋锁，保证提供者链表与节点在解析期间有效。节点匹配后先取
 * 硬件时钟再创建句柄，并对新句柄增加一次核心引用；若加引用失败则释放刚创建的句柄并
 * 转为 VMM_ERR_NOENT。句柄一旦成功取得即跳出循环，由调用者负责后续释放。
 */
struct clk *__of_clock_get_from_provider(struct vmm_device_tree_phandle_args *clkspec, const char *dev_id, const char *con_id)
{
    struct of_clock_provider *provider;
    struct clk               *clk = VMM_ERR_RR_PTR(VMM_ERR_PROBE_DEFER);
    struct clock_hw          *hw;

    if (!clkspec) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    /* Check if we have such a provider in our array */
    vmm_spin_lock(&of_clock_slock);
    list_for_each_entry(provider, &of_clock_providers, link)
    {
        if (provider->node == clkspec->np) {
            hw  = __of_clock_get_hw_from_provider(provider, clkspec);
            clk = __clock_create_clock(hw, dev_id, con_id);
        }

        if (!VMM_IS_ERR(clk)) {
            if (!__clock_get(clk)) {
                __clock_free_clock(clk);
                clk = VMM_ERR_RR_PTR(VMM_ERR_NOENT);
            }

            break;
        }
    }
    vmm_spin_unlock(&of_clock_slock);

    return clk;
}

/**
 * @brief 按设备树时钟说明符查找时钟
 * @param[in] clkspec: 时钟说明符，通常来自 phandle 加参数解析
 * @return 成功返回时钟句柄，失败返回错误指针
 *
 * 转调内部实现，并把本函数名作为连接标识，便于在日志中定位未命中的调用点。
 * 返回的句柄需要调用者用 clock_put 释放。
 */
struct clk *of_clock_get_from_provider(struct vmm_device_tree_phandle_args *clkspec)
{
    return __of_clock_get_from_provider(clkspec, NULL, __func__);
}

VMM_ERR_XPORT_SYMBOL(of_clock_get_from_provider);

/**
 * @brief 统计设备树节点引用的时钟个数
 * @param[in] np: 目标设备树节点
 * @return 时钟引用个数；解析失败时返回 0
 *
 * 按 clocks 属性与 clock-cells 属性统计带参数的 phandle 引用数，负的错误码被折算
 * 为 0，使调用者可以安全地按个数分配数组。
 */
uint32_t of_clock_get_parent_count(vmm_device_tree_node_t *np)
{
    int count;

    count = vmm_device_tree_count_phandle_with_args(np, "clocks", "#clock-cells");

    if (count < 0) {
        return 0;
    }

    return count;
}

VMM_ERR_XPORT_SYMBOL(of_clock_get_parent_count);

/**
 * @brief 取设备树节点第 index 个父时钟的名字
 * @param[in] np: 目标设备树节点
 * @param[in] index: 时钟引用下标
 * @return 时钟名指针；解析失败返回 NULL
 *
 * 先解析第 index 个时钟引用，取其参数第一项作为时钟编号（无参数时为 0）。若节点带
 * clock-indices 属性，则把编号映射为数组偏移：逐个比较属性值，命中后把偏移写回下标，
 * 遍历到属性末尾仍未命中则返回 NULL。随后按偏移查 clock-output-names 属性。
 *
 * 属性查不到时退化为按提供者取时钟：取不到时钟且引用无参数时用节点名，带参数时返回
 * NULL；取到时钟则用时钟名并立即释放句柄。最后释放解析时取得的节点引用并返回名字。
 *
 * @note 返回的字符串可能直接指向该设备树节点内部（节点名或属性值），而函数在返回前
 * 已经释放了节点引用，引用计数归零后该指针可能失效；属代码现状，本批仅登记不改。
 */
const char *of_clock_get_parent_name(vmm_device_tree_node_t *np, int index)
{
    struct vmm_device_tree_phandle_args clkspec;
    struct vmm_device_tree_attr        *prop;
    const char                         *clock_name;
    const uint32_t                     *vp;
    uint32_t                            pv;
    int                                 rc;
    int                                 count;
    struct clk                         *clk;

    rc = vmm_device_tree_parse_phandle_with_args(np, "clocks", "#clock-cells", index, &clkspec);

    if (rc) {
        return NULL;
    }

    index = clkspec.args_count ? clkspec.args[0] : 0;
    count = 0;

    /* if there is an indices property, use it to transfer the index
     * specified into an array offset for the clock-output-names property.
     */
    vmm_device_tree_for_each_u32(clkspec.np, "clock-indices", prop, vp, pv)
    {
        if (index == pv) {
            index = count;
            break;
        }

        count++;
    }

    /* We went off the end of 'clock-indices' without finding it */
    if (prop && !vp) {
        return NULL;
    }

    if (vmm_device_tree_string_index(clkspec.np, "clock-output-names", index, &clock_name) < 0) {
        /*
         * Best effort to get the name if the clock has been
         * registered with the framework. If the clock isn't
         * registered, we return the node name as the name of
         * the clock as long as #clock-cells = 0.
         */
        clk = of_clock_get_from_provider(&clkspec);

        if (VMM_IS_ERR(clk)) {
            if (clkspec.args_count == 0) {
                clock_name = clkspec.np->name;
            } else {
                clock_name = NULL;
            }
        } else {
            clock_name = __clock_get_name(clk);
            clock_put(clk);
        }
    }

    vmm_device_tree_dref_node(clkspec.np);
    return clock_name;
}

VMM_ERR_XPORT_SYMBOL(of_clock_get_parent_name);

/**
 * @brief 批量填写父时钟名数组
 * @param[in] np: 目标设备树节点
 * @param[out] parents: 存放时钟名的指针数组
 * @param[in] size: 数组容量
 * @return 实际写入的名字个数
 *
 * 从下标 0 开始逐个取名写入，遇到取名失败或数组写满即停止。名字指向设备树数据，
 * 调用者不负责释放；失败位置之后的数组元素保持原值不变。
 */
int of_clock_parent_fill(vmm_device_tree_node_t *np, const char **parents, uint32_t size)
{
    uint32_t i = 0;

    while (i < size && (parents[i] = of_clock_get_parent_name(np, i)) != NULL) {
        i++;
    }

    return i;
}

VMM_ERR_XPORT_SYMBOL(of_clock_parent_fill);

/**
 * @brief 设备树匹配遍历回调，调用对应提供者的初始化函数
 * @param[in] np: 命中的设备树节点
 * @param[in] match: 命中的兼容项，其 data 字段存放初始化回调
 * @param[in] data: 遍历上下文，本实现未使用
 *
 * 取出兼容项中登记的初始化回调并调用；未登记回调的兼容项被跳过。
 */
static void of_clock_init_matching(vmm_device_tree_node_t *np, const struct vmm_device_tree_nodeid *match, void *data)
{
    of_clock_init_cb_t clock_init_cb = match->data;

    if (clock_init_cb) {
        clock_init_cb(np);
    }
}

/**
 * @brief 扫描设备树并初始化所有时钟提供者
 * @param[in] matches: 兼容值与初始化回调表，允许为 NULL
 *
 * matches 为空时按 clk-provider 兼容值现场创建匹配表，创建失败直接返回。随后遍历
 * 所有命中的节点逐个调用其初始化回调，最后若匹配表是本次创建的则销毁，避免泄漏。
 * 该函数位于初始化段，只能在启动阶段调用一次。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void __init of_clock_init(const struct vmm_device_tree_nodeid *matches)
{
    bool destroy_matches = FALSE;

    /* array of compatible values is mandatory for us */
    if (!matches) {
        matches = vmm_device_tree_nidtable_create_matches("clk-provider");

        if (!matches) {
            return;
        }

        destroy_matches = TRUE;
    }

    /* Iterate over each matching node */
    vmm_device_tree_iterate_matching(NULL, matches, of_clock_init_matching, NULL);

    /* If required destroy matches table */
    if (destroy_matches) {
        vmm_device_tree_nidtable_destroy_matches(matches);
    }
}
#endif
