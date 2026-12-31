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
 * @file clkdev.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief helper APIs for clk lookup
 *
 * Adapted from linux/drivers/clk/clkdev.c
 *
 *  Copyright (C) 2008 Russell King.
 *
 * Helper for the clk API to assist looking up a struct clk.
 *
 * The original source is licensed under GPL.
 */

#include <drv/clk-provider.h>
#include <drv/clk.h>
#include <drv/clkdev.h>
#include <libs/list.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>

#include <stdarg.h>
#include "clk.h"

/* asm/clkdev.h --- start --- */
#ifndef CONFIG_COMMON_CLK
/**
 * @brief 未启用公共时钟框架时的退化引用计数
 *
 * 恒返回 1 表示获取成功，不做任何计数。这样调用方无需为两种配置写两套判错
 * 逻辑，句柄的生命周期完全交给 provider 自己管理。
 *
 * @param[in] clk 时钟句柄，本实现未使用
 * @return 恒为 1，表示引用获取成功
 */
static inline int __clock_get(struct clk *clk)
{
    return 1;
}

/**
 * @brief 未启用公共时钟框架时的退化释放
 *
 * 空实现：没有引用计数可减，句柄由 provider 自行回收，因此这里无需动作。
 *
 * @param[in] clk 时钟句柄，本实现未使用
 */
static inline void __clock_put(struct clk *clk) {}
#endif

/**
 * @brief 分配一块零初始化的查找表项内存
 *
 * 转调 vmm_zalloc，使表项里的 dev_id、con_id 指针默认为 NULL（即通配），
 * 调用方只需填写真正需要的字段。
 *
 * @param[in] size 要分配的字节数
 * @return 成功返回清零后的内存；失败返回 NULL
 */
static inline struct clock_lookup_alloc *__clockdev_alloc(size_t size)
{
    return vmm_zalloc(size);
}

/* asm/clkdev.h --- finish --- */

/**
 * @brief 全局 clkdev 查找表，以及保护它的自旋锁
 *
 * clocks 是 clock_lookup 节点组成的双向链表，所有增删操作都在 clocks_slock
 * 保护下进行；clock_find 只做遍历，要求调用方已经持锁（clock_get_sys 就是
 * 在锁内调用它的）。该锁只保护链表结构本身，不保护表项所指时钟的状态。
 */
static LIST_HEAD(clocks);
static DEFINE_SPINLOCK(clocks_slock);

#if defined(CONFIG_OF) && defined(CONFIG_COMMON_CLK)
/**
 * @brief 按属性下标从设备树解析出一个时钟句柄
 *
 * 下标为负时直接返回 INVALID 错误指针；否则用 clocks 属性与时钟单元数属性
 * 解析第 index 个 phandle 描述，解析失败时把错误码包装成错误指针返回；
 * 成功后交给 __of_clock_get_from_provider 到已注册的 provider 表里取时钟，
 * 再对解析阶段已经引用的节点做一次 dref 抵消引用，最后把 provider 给出的
 * 句柄原样返回（可能是 PROBE_DEFER）。
 *
 * @param[in] np 时钟消费者节点
 * @param[in] index clocks 属性中的项下标
 * @param[in] dev_id 设备名，随新句柄一起记录
 * @param[in] con_id 连接名，可为 NULL
 * @return 成功返回时钟句柄；失败返回错误指针
 */
static struct clk *__of_clock_get(vmm_device_tree_node_t *np, int index, const char *dev_id, const char *con_id)
{
    struct vmm_device_tree_phandle_args clkspec;
    struct clk                         *clk;
    int                                 rc;

    if (index < 0) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    rc = vmm_device_tree_parse_phandle_with_args(np, "clocks", "#clock-cells", index, &clkspec);

    if (rc) {
        return VMM_ERR_RR_PTR(rc);
    }

    clk = __of_clock_get_from_provider(&clkspec, dev_id, con_id);
    vmm_device_tree_dref_node(clkspec.np);

    return clk;
}

/**
 * @brief 取设备节点上的第 index 个时钟
 *
 * 以节点名同时作为设备名、连接名传 NULL 调用内部实现，面向只要时钟、不区分
 * 连接名的场景。返回值可能带 PROBE_DEFER，调用方需要自行判断后决定是否重试。
 *
 * @param[in] np 设备树节点
 * @param[in] index clocks 属性中的项下标
 * @return 成功返回时钟句柄；失败返回错误指针
 */
struct clk *of_clock_get(vmm_device_tree_node_t *np, int index)
{
    return __of_clock_get(np, index, np->name, NULL);
}

VMM_ERR_XPORT_SYMBOL(of_clock_get);

/**
 * @brief 从指定节点开始向上逐级查找指定名字的时钟
 *
 * 每轮先在当前节点的 clock-names 里把名字匹配成下标（名字为 NULL 时直接
 * 用下标 0），再调用 __of_clock_get 取时钟。取到有效句柄立即跳出循环返回；
 * 若名字匹配成功却取不到时钟，则除 PROBE_DEFER 外都打印错误日志并立刻把
 * 错误返回调用方，不再向上查找；若本节点没有匹配项，则沿父节点上溯，但
 * 父节点必须带 clock-ranges 属性才继续，否则停止。全部失败时返回最后一次
 * 得到的错误指针。
 *
 * @param[in] np 起始设备树节点
 * @param[in] dev_id 设备名，用于日志与新句柄记录
 * @param[in] name 连接名，可为 NULL 表示取第一个 clocks 引用
 * @return 成功返回时钟句柄；失败返回错误指针（常见为 NOENT 与 PROBE_DEFER）
 */
static struct clk *__of_clock_get_by_name(vmm_device_tree_node_t *np, const char *dev_id, const char *name)
{
    struct clk *clk = VMM_ERR_RR_PTR(VMM_ERR_NOENT);

    /* Walk up the tree of devices looking for a clock that matches */
    while (np) {
        int index = 0;

        /*
         * For named clocks, first look up the name in the
         * "clock-names" property.  If it cannot be found, then
         * index will be an error code, and of_clock_get() will fail.
         */
        if (name) {
            index = vmm_device_tree_match_string(np, "clock-names", name);
        }

        clk = __of_clock_get(np, index, dev_id, name);

        if (!VMM_IS_ERR(clk)) {
            break;
        } else if (name && index >= 0) {
            if (VMM_PTR_ERR(clk) != VMM_ERR_PROBE_DEFER) {
                vmm_lerror(__func__, "could not get clock %pOF:%s(%i)\n", np, name ? name : "", index);
            }

            return clk;
        }

        /*
         * No matching clock found on this node.  If the parent node
         * has a "clock-ranges" property, then we can try one of its
         * clocks.
         */
        np = np->parent;

        if (np && !vmm_device_tree_getattr(np, "clock-ranges")) {
            break;
        }
    }

    return clk;
}

/**
 * @brief 按名字从设备树查找时钟
 *
 * 节点为空时直接返回 NOENT 错误指针；否则以节点名作为设备名调用内部逐级
 * 查找实现：先在本节点的 clock-names 里匹配名字，再沿带 clock-ranges 属性
 * 的父链上溯，最终从已注册的 provider 表取得句柄。
 *
 * @param[in] np 时钟消费者节点，可为 NULL
 * @param[in] name 消费者时钟输入名，NULL 表示取第一个 clocks 引用
 * @return 成功返回时钟句柄；失败返回错误指针（含 NOENT 与 PROBE_DEFER）
 */
struct clk *of_clock_get_by_name(vmm_device_tree_node_t *np, const char *name)
{
    if (!np) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOENT);
    }

    return __of_clock_get_by_name(np, np->name, name);
}

VMM_ERR_XPORT_SYMBOL(of_clock_get_by_name);

#else /* defined(CONFIG_OF) && defined(CONFIG_COMMON_CLK) */

/**
 * @brief 未启用设备树或公共时钟框架时的退化实现
 *
 * 不访问设备树，直接返回 NOENT 错误指针，使 clock_get 只能退回 clkdev
 * 查找表路径。
 *
 * @param[in] np 设备树节点，本实现未使用
 * @param[in] dev_id 设备名，本实现未使用
 * @param[in] name 连接名，本实现未使用
 * @return 恒为 NOENT 错误指针
 */
static struct clk *__of_clock_get_by_name(vmm_device_tree_node_t *np, const char *dev_id, const char *name)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOENT);
}
#endif

/**
 * @brief 在全局查找表中按设备名与连接名做模糊匹配
 *
 * 打分规则：表项带 dev_id 时必须与入参完全相等，否则跳过该项，命中记 2 分；
 * 表项带 con_id 时同样要求相等，命中记 1 分；两个名字字段都为空的表项是
 * 通配项，得 0 分。best_possible 由入参中非空的 dev_id 与 con_id 累加得到，
 * 一旦某表项得分等于 best_possible 即已最优，立即跳出循环；否则保留分数
 * 最高者，同分时先出现者优先。函数只读链表，要求调用方持有 clocks_slock。
 *
 * @param[in] dev_id 设备名，可为 NULL 作通配
 * @param[in] con_id 连接名，可为 NULL 作通配
 * @return 最匹配的表项指针；没有匹配项时返回 NULL
 */
static struct clock_lookup *clock_find(const char *dev_id, const char *con_id)
{
    struct clock_lookup *p, *cl            = NULL;
    int                  match, best_found = 0, best_possible = 0;

    if (dev_id) {
        best_possible += 2;
    }

    if (con_id) {
        best_possible += 1;
    }

    list_for_each_entry(p, &clocks, node)
    {
        match = 0;

        if (p->dev_id) {
            if (!dev_id || strcmp(p->dev_id, dev_id)) {
                continue;
            }

            match += 2;
        }

        if (p->con_id) {
            if (!con_id || strcmp(p->con_id, con_id)) {
                continue;
            }

            match += 1;
        }

        if (match > best_found) {
            cl = p;

            if (match != best_possible) {
                best_found = match;
            } else {
                break;
            }
        }
    }
    return cl;
}

/**
 * @brief 通过 clkdev 查找表获取时钟
 *
 * 全程持有 clocks_slock：先 clock_find 找到表项，找不到直接解锁并返回 NOENT
 * 错误指针；找到则用表项里的 clock_hw 调 __clock_create_clock 建一个带设备名
 * 与连接名的新句柄，建失败同样按找不到处理；随后 __clock_get 增加引用计数，
 * 计数获取失败时释放刚建的句柄并把表项指针清空。解锁后按表项指针是否为空
 * 决定返回句柄还是 NOENT，因此成功返回的句柄一定带着一次引用。
 *
 * @param[in] dev_id 设备名，可为 NULL 作通配
 * @param[in] con_id 连接名，可为 NULL 作通配
 * @return 成功返回带一次引用的时钟句柄；失败返回 NOENT 错误指针
 *
 * @note 建句柄是在自旋锁临界区内完成的，而 __clock_create_clock 内部还要再
 *       取 clock_prepare_lock 并做堆分配，形成嵌套加锁且临界区偏长。
 *       属代码现状，本批仅登记不改。
 */
struct clk *clock_get_sys(const char *dev_id, const char *con_id)
{
    struct clock_lookup *cl;
    struct clk          *clk = NULL;

    vmm_spin_lock(&clocks_slock);

    cl = clock_find(dev_id, con_id);

    if (!cl) {
        goto out;
    }

    clk = __clock_create_clock(cl->clock_hw, dev_id, con_id);

    if (VMM_IS_ERR(clk)) {
        goto out;
    }

    if (!__clock_get(clk)) {
        __clock_free_clock(clk);
        cl = NULL;
        goto out;
    }

out:
    vmm_spin_unlock(&clocks_slock);

    return cl ? clk : VMM_ERR_RR_PTR(VMM_ERR_NOENT);
}

VMM_ERR_XPORT_SYMBOL(clock_get_sys);

/**
 * @brief 获取设备上的一个时钟
 *
 * 设备非空时总是先试设备树路径，用设备的节点指针与设备名按连接名解析
 * （节点为空时该路径会立即返回 NOENT，从而自然落到下面的回退分支）；只要
 * 成功、或者返回 PROBE_DEFER 就直接把结果交给调用方（延迟探测不能被查找表
 * 结果掩盖），其它错误才继续往下走；最后回退到 clock_get_sys 按设备名与
 * 连接名查 clkdev 表，设备为空时设备名也传 NULL 作通配。
 *
 * @param[in] dev 请求时钟的设备，可为 NULL
 * @param[in] con_id 连接名，可为 NULL
 * @return 成功返回带一次引用的时钟句柄；失败返回错误指针
 */
struct clk *clock_get(vmm_device_t *dev, const char *con_id)
{
    const char *dev_id = dev ? dev->name : NULL;
    struct clk *clk;

    if (dev) {
        clk = __of_clock_get_by_name(dev->of_node, dev_id, con_id);

        if (!VMM_IS_ERR(clk) || VMM_PTR_ERR(clk) == VMM_ERR_PROBE_DEFER) {
            return clk;
        }
    }

    return clock_get_sys(dev_id, con_id);
}

VMM_ERR_XPORT_SYMBOL(clock_get);

/**
 * @brief 归还一次时钟引用
 *
 * 直接转调 __clock_put：公共时钟框架下引用归零时释放句柄及其 con_id 缓冲，
 * 精简配置下是空操作。归还后调用方不得再使用该句柄。
 *
 * @param[in] clk 要归还的时钟句柄
 */
void clock_put(struct clk *clk)
{
    __clock_put(clk);
}

VMM_ERR_XPORT_SYMBOL(clock_put);

/**
 * @brief 把查找表项挂到全局链表尾部
 *
 * 在 clocks_slock 保护下执行 list_add_tail，与查找、删除操作互斥；表项内存
 * 由调用方提供，本函数既不分配也不复制，也不检查是否重复注册。
 *
 * @param[in] cl 已填好 dev_id、con_id 与 clock_hw 的表项
 */
static void __clockdev_add(struct clock_lookup *cl)
{
    vmm_spin_lock(&clocks_slock);
    list_add_tail(&cl->node, &clocks);
    vmm_spin_unlock(&clocks_slock);
}

/**
 * @brief 注册一个静态查找表项
 *
 * 若表项还没填 clock_hw，就从句柄反查硬件指针补齐，然后挂到全局链表尾部。
 * 本函数就地修改调用方结构体的 clock_hw 字段，因此这类表项应是静态分配、
 * 终身有效且只对应一个时钟的结构。
 *
 * @param[in] cl 调用方提供的表项，clk 与 clock_hw 至少有一个有效
 */
void clkdev_add(struct clock_lookup *cl)
{
    if (!cl->clock_hw) {
        cl->clock_hw = __clock_get_hw(cl->clk);
    }

    __clockdev_add(cl);
}

VMM_ERR_XPORT_SYMBOL(clkdev_add);

/**
 * @brief 批量注册一张静态查找表
 *
 * 只加一次 clocks_slock，循环 num 次：逐个用 __clock_get_hw 从 clk 补齐
 * clock_hw，挂到链表尾部后把指针前移一项。num 是 size_t，循环条件先判断再
 * 自减（写成 num 减减的 while 形式），传 0 时不会触碰表项；整批注册在同一
 * 临界区内完成，避免查找看到注册了一半的表。
 *
 * @param[in] cl 表首地址
 * @param[in] num 表项个数
 */
void clkdev_add_table(struct clock_lookup *cl, size_t num)
{
    vmm_spin_lock(&clocks_slock);

    while (num--) {
        cl->clock_hw = __clock_get_hw(cl->clk);
        list_add_tail(&cl->node, &clocks);
        cl++;
    }

    vmm_spin_unlock(&clocks_slock);
}

/**
 * @brief 动态查找表项中设备名缓冲区的长度上限（含结尾空字符）
 *
 * 设备名超出该长度时格式化的结果会被截断，之后的匹配按截断后的字符串进行，
 * 因此过长的设备名可能与其他设备产生歧义。
 */
#define MAX_DEVICE_ID 20
/**
 * @brief 动态查找表项中连接名缓冲区的长度上限（含结尾空字符）
 *
 * strlcpy 会按该长度截断超长连接名，匹配时也只看截断后的内容。
 */
#define MAX_CON_ID    16

/**
 * @struct clock_lookup_alloc
 * @brief 动态查找表项：查找结构与两个定长名字缓冲区放在同一块内存里
 *
 * 一次分配即可得到表项与名字存储，释放时随表项一起 vmm_free，不需要单独
 * 管理字符串指针。
 * - cl：对外使用的查找表项，dev_id 与 con_id 指向本结构内的缓冲区
 * - dev_id：设备名缓冲区，容量由 MAX_DEVICE_ID 决定
 * - con_id：连接名缓冲区，容量由 MAX_CON_ID 决定
 */
struct clock_lookup_alloc {
    struct clock_lookup cl;
    char                dev_id[MAX_DEVICE_ID];
    char                con_id[MAX_CON_ID];
};

/**
 * @brief 分配并填充一个动态查找表项
 *
 * 用 __clockdev_alloc 取得零初始化内存（失败返回 NULL），先记下硬件时钟；
 * 连接名非空时用 strlcpy 复制进 con_id 缓冲区并把表项指向它，设备名格式串
 * 非空时用 __vmm_snprintf 配合可变参数格式化进 dev_id 缓冲区。名字为空的
 * 字段保持 NULL，在匹配阶段就充当通配符。此时表项尚未挂入链表。
 *
 * @param[in] hw 表项指向的硬件时钟
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ap 与 dev_fmt 配套的可变参数列表
 * @return 新表项指针；内存不足返回 NULL
 */
static struct clock_lookup *vclkdev_alloc(struct clock_hw *hw, const char *con_id, const char *dev_fmt, va_list ap)
{
    struct clock_lookup_alloc *cla;

    cla = __clockdev_alloc(sizeof(*cla));

    if (!cla) {
        return NULL;
    }

    cla->cl.clock_hw = hw;

    if (con_id) {
        strlcpy(cla->con_id, con_id, sizeof(cla->con_id));
        cla->cl.con_id = cla->con_id;
    }

    if (dev_fmt) {
        __vmm_snprintf(cla->dev_id, sizeof(cla->dev_id), dev_fmt, ap);
        cla->cl.dev_id = cla->dev_id;
    }

    return &cla->cl;
}

/**
 * @brief 分配查找表项并立即注册
 *
 * 先 vclkdev_alloc 得到表项，成功则调用 __clockdev_add 挂到全局链表尾部，
 * 失败时原样返回 NULL 交调用方处理；两者共用同一份可变参数列表。
 *
 * @param[in] hw 表项指向的硬件时钟
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ap 与 dev_fmt 配套的可变参数列表
 * @return 已注册的表项指针；内存不足返回 NULL
 */
static struct clock_lookup *vclkdev_create(struct clock_hw *hw, const char *con_id, const char *dev_fmt, va_list ap)
{
    struct clock_lookup *cl;

    cl = vclkdev_alloc(hw, con_id, dev_fmt, ap);

    if (cl) {
        __clockdev_add(cl);
    }

    return cl;
}

/**
 * @brief 分配一个尚未注册的查找表项
 *
 * 变参入口：先用 va_start 取出 dev_fmt 之后的可变参数，连同由句柄反查出的
 * 硬件指针交给 vclkdev_alloc，再用 va_end 收尾。表项只分配不挂链，调用方
 * 需要自行 clkdev_add；释放用 clkdev_drop。
 *
 * @param[in] clk 时钟句柄，其硬件指针被记入表项
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ... 与 dev_fmt 配套的可变参数
 * @return 新表项指针；内存不足返回 NULL
 */
struct clock_lookup *clkdev_alloc(struct clk *clk, const char *con_id, const char *dev_fmt, ...)
{
    struct clock_lookup *cl;
    va_list              ap;

    va_start(ap, dev_fmt);
    cl = vclkdev_alloc(__clock_get_hw(clk), con_id, dev_fmt, ap);
    va_end(ap);

    return cl;
}

VMM_ERR_XPORT_SYMBOL(clkdev_alloc);

/**
 * @brief 用硬件指针分配一个尚未注册的查找表项
 *
 * 与 clkdev_alloc 相同，只是直接接收硬件指针，省去从句柄反查；同样只分配
 * 不挂链，需要调用方自己 clkdev_add。
 *
 * @param[in] hw 表项指向的硬件时钟
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ... 与 dev_fmt 配套的可变参数
 * @return 新表项指针；内存不足返回 NULL
 */
struct clock_lookup *clkdev_hw_alloc(struct clock_hw *hw, const char *con_id, const char *dev_fmt, ...)
{
    struct clock_lookup *cl;
    va_list              ap;

    va_start(ap, dev_fmt);
    cl = vclkdev_alloc(hw, con_id, dev_fmt, ap);
    va_end(ap);

    return cl;
}

VMM_ERR_XPORT_SYMBOL(clkdev_hw_alloc);

/**
 * @brief 分配并注册一个查找表项
 *
 * 变参入口，与 clkdev_alloc 的唯一区别是分配成功后立即挂进全局链表。返回的
 * 表项可以用 clkdev_drop 注销并释放。
 *
 * @param[in] clk 时钟句柄，其硬件指针被记入表项
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ... 与 dev_fmt 配套的可变参数
 * @return 已注册的表项指针；内存不足返回 NULL
 */
struct clock_lookup *clkdev_create(struct clk *clk, const char *con_id, const char *dev_fmt, ...)
{
    struct clock_lookup *cl;
    va_list              ap;

    va_start(ap, dev_fmt);
    cl = vclkdev_create(__clock_get_hw(clk), con_id, dev_fmt, ap);
    va_end(ap);

    return cl;
}

VMM_ERR_XPORT_SYMBOL(clkdev_create);

/**
 * @brief 用硬件指针分配并注册一个查找表项
 *
 * 与 clkdev_create 相同，只是直接接收硬件指针；分配成功后立即挂链，返回的
 * 表项同样用 clkdev_drop 释放。
 *
 * @param[in] hw 表项指向的硬件时钟
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_fmt 设备名格式串，可为 NULL
 * @param[in] ... 与 dev_fmt 配套的可变参数
 * @return 已注册的表项指针；内存不足返回 NULL
 */
struct clock_lookup *clkdev_hw_create(struct clock_hw *hw, const char *con_id, const char *dev_fmt, ...)
{
    struct clock_lookup *cl;
    va_list              ap;

    va_start(ap, dev_fmt);
    cl = vclkdev_create(hw, con_id, dev_fmt, ap);
    va_end(ap);

    return cl;
}

VMM_ERR_XPORT_SYMBOL(clkdev_hw_create);

/**
 * @brief 为一个已存在的时钟追加别名
 *
 * 先按 dev 与 con_id 取到原时钟，取失败就把错误码直接返回；然后以 alias 作为
 * 连接名、alias_dev_name 作为设备名（非空时用 s 百分号格式串传入）创建并注册
 * 查找表项，立刻 clock_put 归还刚取得的引用，最后按表项是否创建成功返回 0
 * 或 NODEV。
 *
 * @param[in] alias 新别名，作为查找表项的连接名
 * @param[in] alias_dev_name 别名关联的设备名，可为 NULL 作通配
 * @param[in] con_id 原时钟在 dev 上的连接名
 * @param[in] dev 原时钟所属设备，可为 NULL
 * @return 0 表示别名注册成功；取时钟失败返回其错误码，表项创建失败返回
 *         VMM_ERR_NODEV
 */
int clock_add_alias(const char *alias, const char *alias_dev_name, const char *con_id, vmm_device_t *dev)
{
    struct clk          *r = clock_get(dev, con_id);
    struct clock_lookup *l;

    if (VMM_IS_ERR(r)) {
        return VMM_PTR_ERR(r);
    }

    l = clkdev_create(r, alias, alias_dev_name ? "%s" : NULL, alias_dev_name);
    clock_put(r);

    return l ? 0 : VMM_ERR_NODEV;
}

VMM_ERR_XPORT_SYMBOL(clock_add_alias);

/**
 * @brief 注销并释放一个动态查找表项
 *
 * 在 clocks_slock 保护下把节点从全局链表摘除，解锁后再 vmm_free 释放表项
 * 本体；名字缓冲区与表项位于同一块内存，因此一次释放即可。静态分配的表项
 * 不能用本函数，否则会去释放静态内存。
 *
 * @param[in] cl 之前由 clkdev_create 或 clkdev_hw_create 返回的表项
 */
void clkdev_drop(struct clock_lookup *cl)
{
    vmm_spin_lock(&clocks_slock);
    list_del(&cl->node);
    vmm_spin_unlock(&clocks_slock);
    vmm_free(cl);
}

VMM_ERR_XPORT_SYMBOL(clkdev_drop);

/**
 * @brief 以格式化设备名注册查找表项的公共实现
 *
 * 用 va_start 取出 dev_id 之后的可变参数，连同 con_id 与 dev_id 格式串一起
 * 交给 vclkdev_create 完成分配与挂链，再 va_end 收尾。dev_id 为空时格式串
 * 也为空，表项的设备名字段保持 NULL，匹配时按通配处理。
 *
 * @param[in] hw 硬件时钟
 * @param[in] con_id 连接名，可为 NULL
 * @param[in] dev_id 设备名格式串，可为 NULL
 * @param[in] ... 与 dev_id 配套的可变参数
 * @return 已注册的表项指针；内存不足返回 NULL
 */
static struct clock_lookup *__clock_register_clockdev(struct clock_hw *hw, const char *con_id, const char *dev_id, ...)
{
    struct clock_lookup *cl;
    va_list              ap;

    va_start(ap, dev_id);
    cl = vclkdev_create(hw, con_id, dev_id, ap);
    va_end(ap);

    return cl;
}

/**
 * @brief 为时钟句柄注册一条查找表项
 *
 * 传入错误指针时直接把错误码返回，便于紧跟在注册函数之后调用而不必先判错；
 * 否则从句柄反查硬件指针，设备名非空时用 s 百分号作格式串传入，为空时传
 * NULL 格式串保持通配，最后按表项是否创建成功返回 0 或 NOMEM。
 *
 * @param[in] clk 要注册的时钟句柄
 * @param[in] con_id 连接名，可为 NULL 作通配
 * @param[in] dev_id 设备名，可为 NULL 作通配
 * @return 0 表示注册成功；clk 是错误指针时返回其错误码，内存不足返回
 *         VMM_ERR_NOMEM
 */
int clock_register_clockdev(struct clk *clk, const char *con_id, const char *dev_id)
{
    struct clock_lookup *cl;

    if (VMM_IS_ERR(clk)) {
        return VMM_PTR_ERR(clk);
    }

    /*
     * Since dev_id can be NULL, and NULL is handled specially, we must
     * pass it as either a NULL format string, or with "%s".
     */
    if (dev_id) {
        cl = __clock_register_clockdev(__clock_get_hw(clk), con_id, "%s", dev_id);
    } else {
        cl = __clock_register_clockdev(__clock_get_hw(clk), con_id, NULL);
    }

    return cl ? 0 : VMM_ERR_NOMEM;
}

VMM_ERR_XPORT_SYMBOL(clock_register_clockdev);

/**
 * @brief 为硬件时钟注册一条查找表项
 *
 * 与 clock_register_clockdev 相同，只是直接接收硬件指针，省去从句柄反查；
 * 传入错误指针时同样把错误码原样返回，便于链式调用。
 *
 * @param[in] hw 要注册的硬件时钟
 * @param[in] con_id 连接名，可为 NULL 作通配
 * @param[in] dev_id 设备名，可为 NULL 作通配
 * @return 0 表示注册成功；hw 是错误指针时返回其错误码，内存不足返回
 *         VMM_ERR_NOMEM
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int clock_hw_register_clockdev(struct clock_hw *hw, const char *con_id, const char *dev_id)
{
    struct clock_lookup *cl;

    if (VMM_IS_ERR(hw)) {
        return VMM_PTR_ERR(hw);
    }

    /*
     * Since dev_id can be NULL, and NULL is handled specially, we must
     * pass it as either a NULL format string, or with "%s".
     */
    if (dev_id) {
        cl = __clock_register_clockdev(hw, con_id, "%s", dev_id);
    } else {
        cl = __clock_register_clockdev(hw, con_id, NULL);
    }

    return cl ? 0 : VMM_ERR_NOMEM;
}

VMM_ERR_XPORT_SYMBOL(clock_hw_register_clockdev);
