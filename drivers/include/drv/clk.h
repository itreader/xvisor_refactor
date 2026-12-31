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
 * @file clk.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief generic interface for clocking framework
 *
 * Adapted from linux/include/linux/clk.h
 *
 *  Copyright (C) 2004 ARM Limited.
 *  Written by Deep Blue Solutions Limited.
 *  Copyright (C) 2011-2012 Linaro Ltd <mturquette@linaro.org>
 *
 * The original source is licensed under GPL.
 */
#ifndef __CLK_H__
#define __CLK_H__

#include <libs/list.h>
#include <vmm_error.h>
#include <vmm_notifier.h>
#include <vmm_types.h>

struct vmm_device;
struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;
struct vmm_device_tree_phandle_args;
struct clk;

typedef struct vmm_device vmm_device_t;

/**
 * DOC: clk notifier callback types
 *
 * PRE_RATE_CHANGE - called immediately before the clk rate is changed,
 *     to indicate that the rate change will proceed.  Drivers must
 *     immediately terminate any operations that will be affected by the
 *     rate change.  Callbacks may either return NOTIFY_DONE, NOTIFY_OK,
 *     NOTIFY_STOP or NOTIFY_BAD.
 *
 * ABORT_RATE_CHANGE: called if the rate change failed for some reason
 *     after PRE_RATE_CHANGE.  In this case, all registered notifiers on
 *     the clk will be called with ABORT_RATE_CHANGE. Callbacks must
 *     always return NOTIFY_DONE or NOTIFY_OK.
 *
 * POST_RATE_CHANGE - called after the clk rate change has successfully
 *     completed.  Callbacks must always return NOTIFY_DONE or NOTIFY_OK.
 *
 */
#define PRE_RATE_CHANGE   BIT(0)
#define POST_RATE_CHANGE  BIT(1)
#define ABORT_RATE_CHANGE BIT(2)

/**
 * @struct clock_notifier
 * @brief 把一个时钟源和一条调频通知链关联起来
 *
 * - clk：本条目所绑定的时钟指针
 * - notifier_head：该时钟专用的原子通知链头
 * - node：把本条目挂进全局 clock_notifier 链表的链表节点
 *
 * 通知链代码维护一份 clock_notifier 链表：当某时钟第一次注册通知块时创建
 * 一个条目，此后同一时钟上的后续通知块都追加到该条目的 notifier_head 中。
 */
struct clock_notifier {
    struct clk                 *clk;
    vmm_atomic_notifier_chain_t notifier_head;
    list_head_t                 node;
};

/**
 * @struct clock_notifier_data
 * @brief 传给调频通知回调的频率数据
 *
 * - clk：正在被改变频率的时钟指针
 * - old_rate：该时钟变更前（或当前）的频率
 * - new_rate：该时钟变更后（或当前）的频率
 *
 * 对"变更前"通知而言，old_rate 是本次调频之前的频率，new_rate 是即将达到的
 * 频率；对"变更后"通知而言，old_rate 和 new_rate 都被填成时钟当前频率，
 * 这是实现上的优化取舍。
 */
struct clock_notifier_data {
    struct clk *clk;
    uint64_t    old_rate;
    uint64_t    new_rate;
};

/**
 * @struct clock_bulk_data
 * @brief 批量时钟接口使用的数据项
 *
 * - id：时钟消费方的名字，查找时作为消费者标识
 * - clk：查得后存放该时钟指针的位置
 *
 * 时钟框架提供一组 clock_bulk 前缀的接口，方便需要同时持有多个时钟的消费方
 * 一次性完成获取、准备、使能与释放，本结构就是这组接口的数组元素。
 */
struct clock_bulk_data {
    const char *id;
    struct clk *clk;
};

#ifdef CONFIG_COMMON_CLK

/**
 * @brief 在指定时钟上注册一个调频通知回调
 *
 * 把通知块挂到该时钟对应的 clock_notifier 条目上；若该时钟还没有条目，
 * 框架会先新建一个再挂载。
 *
 * @param[in] clk 关心其频率变化的时钟
 * @param[in] nb  携带回调函数指针的通知块
 * @return 成功返回 0，失败返回负错误码
 */
int clock_notifier_register(struct clk *clk, vmm_notifier_block_t *nb);

/**
 * @brief 注销此前在指定时钟上注册的调频通知回调
 *
 * 从该时钟的通知链上摘除通知块；若摘除后该时钟不再有任何回调，实现可以顺带
 * 释放对应的 clock_notifier 条目。
 *
 * @param[in] clk 不再关心其频率变化的时钟
 * @param[in] nb  待摘除的通知块
 * @return 成功返回 0，失败返回负错误码
 */
int clock_notifier_unregister(struct clk *clk, vmm_notifier_block_t *nb);

/**
 * @brief 取得时钟源精度，单位为 ppb（十亿分之一）
 *
 * 实现先取 prepare 锁，若时钟带有 CLK_GET_ACCURACY_NOCACHE 标志则自根向下
 * 重算整棵子树的精度，随后读出缓存值并释放锁。完全没有抖动的时钟返回 0，
 * 传入空指针同样返回 0。
 *
 * @param[in] clk 时钟源
 * @return 以 ppb 表示的精度；时钟为空时为 0
 */
long clock_get_accuracy(struct clk *clk);

/**
 * @brief 调整时钟信号的相位偏移
 *
 * 时钟为空时直接返回 0。先把期望相位对 360 取模并归一化到 0 至 359，再持
 * prepare 锁调用硬件回调 set_phase；只有回调返回 0 时才把新相位写回时钟核心
 * 的缓存，最后解锁。相位不参与频率、精度那样的自顶向下传播，父时钟的相位
 * 不影响子时钟。
 *
 * @param[in] clk     时钟信号源
 * @param[in] degrees 期望的相位偏移，单位为度
 * @return 成功返回 0；时钟不支持该操作时返回 VMM_ERR_INVALID，其余失败返回
 *         硬件回调给出的错误码
 */
int clock_set_phase(struct clk *clk, int degrees);

/**
 * @brief 读出时钟信号当前的相位偏移
 *
 * 时钟为空时返回 0，否则持 prepare 锁读取缓存的相位值再解锁；该值由
 * clock_set_phase 成功时写入，不会去查询硬件。
 *
 * @param[in] clk 时钟信号源
 * @return 以度表示的相位偏移；时钟为空时为 0
 */
int clock_get_phase(struct clk *clk);

/**
 * @brief 判断两个时钟是否指向同一份硬件时钟
 *
 * 先比较指针本身：相同（含两者皆空）即视为匹配。只有两个指针都既非空又非
 * 错误值时才解引用，比较它们背后的 clock_core 对象，避免踩到错误编码的假指针。
 *
 * @param[in] p 与 q 相比较的时钟
 * @param[in] q 与 p 相比较的时钟
 * @return 指向同一硬件时钟返回 true，否则返回 false；两个空指针算作匹配
 */
bool clock_is_match(const struct clk *p, const struct clk *q);

#else

/**
 * @brief 未启用通用时钟框架时的时钟通知注册桩
 *
 * CONFIG_COMMON_CLK 关闭时没有通知链可用，本桩不解引用入参，直接返回不支持。
 *
 * @param[in] clk 时钟，桩内未使用
 * @param[in] nb  通知块，桩内未使用
 * @return 恒为 VMM_ERR_NOTSUPP
 */
static inline int clock_notifier_register(struct clk *clk, vmm_notifier_block_t *nb)
{
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 未启用通用时钟框架时的时钟通知注销桩
 *
 * 与上面的注册桩配对，不做任何链表操作。
 *
 * @param[in] clk 时钟，桩内未使用
 * @param[in] nb  待注销的通知块，桩内未使用
 * @return 恒为 VMM_ERR_NOTSUPP
 */
static inline int clock_notifier_unregister(struct clk *clk, vmm_notifier_block_t *nb)
{
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 未启用通用时钟框架时的取精度桩
 *
 * @param[in] clk 时钟源，桩内未使用
 * @return 恒为 VMM_ERR_NOTSUPP，表示无法给出以 ppb 计的精度
 */
static inline long clock_get_accuracy(struct clk *clk)
{
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 未启用通用时钟框架时的设相位桩
 *
 * @param[in] clk   时钟信号源，桩内未使用
 * @param[in] phase 期望的相位偏移，单位为度，桩内未使用
 * @return 恒为 VMM_ERR_NOTSUPP
 * @note 本桩返回 long 且形参名是 phase，而 CONFIG_COMMON_CLK 开启时的原型
 * 返回 int 且形参名是 degrees，两种配置下调用方看到的类型并不一致。
 * 属代码现状，本批仅登记不改。
 */
static inline long clock_set_phase(struct clk *clk, int phase)
{
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 未启用通用时钟框架时的取相位桩
 *
 * @param[in] clk 时钟信号源，桩内未使用
 * @return 恒为 VMM_ERR_NOTSUPP
 * @note CONFIG_COMMON_CLK 开启时的原型返回 int，此处返回 long。
 * 属代码现状，本批仅登记不改。
 */
static inline long clock_get_phase(struct clk *clk)
{
    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 未启用通用时钟框架时的时钟比较桩
 *
 * 只比较两个指针本身是否相等，两者皆空也算匹配；与完整实现不同，本桩不再
 * 解引用去比较背后的 clock_core 对象，指向同一硬件的两个不同指针会被判为
 * 不匹配。
 *
 * @param[in] p 与 q 相比较的时钟
 * @param[in] q 与 p 相比较的时钟
 * @return 两个指针相等时为 true，否则为 false
 */
static inline bool clock_is_match(const struct clk *p, const struct clk *q)
{
    return p == q;
}

#endif

/*
 * 下面这组接口负责时钟的"准备"与"取消准备"，允许睡眠，必须早于
 * clock_enable 和 clock_disable 这对原子接口使用。
 */
#ifdef CONFIG_HAVE_CLK_PREPARE
/**
 * @brief 让时钟源进入可用前的准备状态
 *
 * 可以睡眠，这是它与 clock_enable 的区别。时钟为空时直接返回 0，否则取
 * prepare 锁后自顶向下逐级调用硬件 prepare 回调并累加 prepare_count，中途
 * 失败会回退已准备的父级并释放 runtime 使用计数。
 *
 * @param[in] clk 时钟源
 * @return 成功返回 0，失败返回负错误码
 */
int clock_prepare(struct clk *clk);
/**
 * @brief 批量准备一组时钟
 *
 * 按数组顺序逐个调用 clock_prepare，任一个失败时把此前已准备好的项逆序取消
 * 准备，然后返回该错误码。
 *
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in]     clks       消费方时钟数组，元素 clk 字段须已由 clock_bulk_get 填好
 * @return 全部成功返回 0，否则返回首个失败的负错误码
 */
int clock_bulk_prepare(int num_clocks, const struct clock_bulk_data *clks);
#else
/**
 * @brief 未启用 CONFIG_HAVE_CLK_PREPARE 时的准备桩
 *
 * 硬件层没有可睡眠的准备动作，桩内不解引用入参。
 *
 * @param[in] clk 时钟源，桩内未使用
 * @return 恒为 0，表示"无需准备"
 */
static inline int clock_prepare(struct clk *clk)
{
    return 0;
}

/**
 * @brief 未启用 CONFIG_HAVE_CLK_PREPARE 时的批量准备桩
 *
 * @param[in] num_clocks 数组元素个数，桩内未使用
 * @param[in] clks       消费方时钟数组，桩内未使用
 * @return 恒为 0，表示"无需准备"
 * @note 本桩形参是可变指针，启用该配置的原型则收 const 指针，两边常量性
 * 不一致。属代码现状，本批仅登记不改。
 */
static inline int clock_bulk_prepare(int num_clocks, struct clock_bulk_data *clks)
{
    return 0;
}
#endif

/*
 * 与上面一组配对的"取消准备"接口，同样只允许在可睡眠上下文调用。
 */
#ifdef CONFIG_HAVE_CLK_PREPARE
/**
 * @brief 撤销此前对时钟源做的准备
 *
 * 持 prepare 锁后调用硬件 unprepare 回调并递减 prepare_count，调用方必须
 * 保证 prepare 与 unprepare 的次数成对。时钟为空时什么都不做。
 *
 * @param[in] clk 时钟源
 */
void clock_unprepare(struct clk *clk);
/**
 * @brief 批量撤销一组时钟的准备状态
 *
 * 按数组下标从大到小逆序调用 clock_unprepare，与正向的批量准备相反。
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in] clks       消费方时钟数组
 */
void clock_bulk_unprepare(int num_clocks, const struct clock_bulk_data *clks);
#else
/**
 * @brief 未启用 CONFIG_HAVE_CLK_PREPARE 时的取消准备桩
 *
 * 空函数体，既不解引用入参也不产生任何副作用，因此调用方无需配对计数。
 *
 * @param[in] clk 时钟源，桩内未使用
 */
static inline void clock_unprepare(struct clk *clk) {}

/**
 * @brief 未启用 CONFIG_HAVE_CLK_PREPARE 时的批量取消准备桩
 *
 * 空函数体，不做任何事情。
 *
 * @param[in] num_clocks 数组元素个数，桩内未使用
 * @param[in] clks       消费方时钟数组，桩内未使用
 */
static inline void clock_bulk_unprepare(int num_clocks, struct clock_bulk_data *clks) {}
#endif

#ifdef CONFIG_HAVE_CLK
/**
 * @brief 查找并取得一个时钟生产方的引用
 *
 * 先用设备的设备树节点按名字查时钟，拿到错误指针时（编码为推迟探测的除外）
 * 退回到按设备名与连接名查注册表：持 clocks_slock 自锁匹配 clock_lookup 表，
 * 取最优匹配项克隆出一个消费方用的 struct clk，并递增其使用计数；任何一步
 * 失败都会释放刚克隆的对象。返回错误指针前已解锁。
 *
 * @param[in] dev 时钟消费方设备，可为空
 * @param[in] id  时钟消费方名字，即连接名
 * @return 查到的时钟指针；失败返回编码了负错误码的错误指针，通常是
 *         VMM_ERR_NOENT
 * @note 允许睡眠，不能在中断上下文调用；调用方必须假定时钟此刻并未使能。
 */
struct clk *clock_get(vmm_device_t *dev, const char *id);

/**
 * @brief 一次查找并取得多个时钟生产方的引用
 *
 * 先把数组里每个 clk 字段清空，再按下标顺序用元素 id 逐个调用 clock_get，把
 * 结果写回元素的 clk 字段。任一项得到错误指针时记下错误码、把该项置回空，
 * 然后逆序释放此前已取得的时钟再返回，调用方无需自己回滚。
 *
 * @param[in]     dev        时钟消费方设备，可为空
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in,out] clks       消费方时钟数组：id 由调用方填好，clk 由本函数填回
 * @return 全部取得返回 0，否则返回首个失败项的错误码
 * @note 允许睡眠，不能在中断上下文调用；返回后必须假定时钟并未使能。
 */
int clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks);

/**
 * @brief 以设备资源管理方式一次取得多个时钟
 *
 * 先为设备分配一条 devres 记录用于保存数组指针和个数，分配失败直接返回内存
 * 不足；随后调用 clock_bulk_get，成功就把记录挂到设备上，失败就释放记录。
 * 设备解绑时释放回调会自动做批量释放，调用方不必再手工归还。
 *
 * @param[in]     dev        时钟消费方设备，同时是资源归属者
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in,out] clks       消费方时钟数组，clk 字段由底层填回
 * @return 成功返回 0；内存不足返回 VMM_ERR_NOMEM，其余为 clock_bulk_get 的错误码
 */
int devm_clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks);

/**
 * @brief 以设备资源管理方式查找并取得一个时钟
 *
 * 先申请一格 devres 空间存放时钟指针，申请不到就返回编码了内存不足的指针；
 * 随后调用 clock_get，成功时把指针写入该格并挂到设备上，失败时释放该格并把
 * 错误指针原样返回。设备解绑时释放回调会自动调用 clock_put。
 *
 * @param[in] dev 时钟消费方设备，同时是资源归属者
 * @param[in] id  时钟消费方名字
 * @return 查到的时钟指针；失败返回编码了负错误码的错误指针
 */
struct clk *devm_clock_get(vmm_device_t *dev, const char *id);

/**
 * @brief 从设备树子节点解析并按名字取得受管理的时钟
 *
 * 流程与 devm_clock_get 相同，只是查找走 of_clock_get_by_name：解析节点里的
 * clocks 属性，用其中的索引或名字到已注册的时钟提供方列表里换取时钟对象。
 * 取得的时钟同样在设备解绑时自动释放。
 *
 * @param[in] dev    时钟消费方设备，同时是资源归属者
 * @param[in] np     持有 clocks 属性的消费方节点
 * @param[in] con_id 时钟消费方名字，为空时按下标取
 * @return 查到的时钟指针；失败返回编码了负错误码的错误指针
 */
struct clk *devm_get_clock_from_child(vmm_device_t *dev, vmm_device_tree_node_t *np, const char *con_id);

/**
 * @brief 通知系统此刻需要该时钟输出
 *
 * 持 enable 锁后自顶向下递归使能父级并调用本级硬件 enable 回调，全部成功才
 * 递增 enable_count；本级失败时先把父级关回去。不能睡眠是它与 clock_prepare
 * 的区别，准备动作必须早于使能完成。时钟为空时直接返回 0。
 *
 * @param[in] clk 时钟源
 * @return 成功返回 0，失败返回硬件回调给出的负错误码
 */
int clock_enable(struct clk *clk);

/**
 * @brief 通知系统此刻需要一组时钟输出
 *
 * 按下标顺序逐个调用 clock_enable，任一项失败就记录日志并逆序关闭此前已使能
 * 的项，然后返回该错误码；数组元素里的时钟为空时底层会跳过。
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in] clks       消费方时钟数组，其 clk 字段须已由批量获取填好
 * @return 成功返回 0，失败返回首个失败项的负错误码
 */
int clock_bulk_enable(int num_clocks, const struct clock_bulk_data *clks);

/**
 * @brief 通知系统该时钟不再被需要，可以关闭
 *
 * 持 enable 锁后递减 enable_count，只有减到 0 才调用本级硬件 disable 回调并
 * 递归关闭父级。计数为 0 时再关闭、或带 CLK_IS_CRITICAL 标志的时钟被关到 0
 * 都会告警并直接返回。共享时钟时使能与关闭的次数必须一一对应。时钟为空时
 * 什么都不做。
 *
 * @param[in] clk 时钟源
 */
void clock_disable(struct clk *clk);

/**
 * @brief 通知系统一组时钟不再被需要，可以关闭
 *
 * 按下标从大到小逆序调用 clock_disable，与正向的批量使能相反；每个元素各自
 * 维护计数，因此批量使能与批量关闭的次数要成对。
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in] clks       消费方时钟数组
 */
void clock_bulk_disable(int num_clocks, const struct clock_bulk_data *clks);

/**
 * @brief 取得时钟源当前频率，单位为 Hz
 *
 * 读的是框架缓存值，只有带 CLK_GET_RATE_NOCACHE 标志时才先自顶向下重算整棵
 * 子树的频率；整个过程持 prepare 锁。时钟为空时返回 0。严格说只有使能之后
 * 该值才有意义。
 *
 * @param[in] clk 时钟源
 * @return 以 Hz 表示的频率，读不到时为 0
 */
uint64_t clock_get_rate(struct clk *clk);

/**
 * @brief 归还此前取得的时钟源
 *
 * 传入空指针或错误指针时告警后直接返回。否则持 prepare 锁把这个消费方从时钟
 * 核心的消费者链表里摘掉，必要时按核心的请求频率重新下发一次，递减核心引用
 * 计数（归零则由释放回调销毁核心），解锁后释放这个 struct clk。因此调用前
 * 必须已把 clock_enable 与 clock_disable 配对平衡。
 *
 * @param[in] clk 由 clock_get 取得的时钟源，返回后即失效
 */
void clock_put(struct clk *clk);

/**
 * @brief 归还此前批量取得的一组时钟源
 *
 * 按下标从大到小逆序调用 clock_put，并把每个元素的 clk 字段置回空，避免调用
 * 方重复释放。批量使能与批量关闭须先配对完成。
 *
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in,out] clks       消费方时钟数组，本函数清空其中的 clk 字段
 */
void clock_bulk_put(int num_clocks, struct clock_bulk_data *clks);

/**
 * @brief 提前归还由 devm_clock_get 取得的受管理时钟
 *
 * 在设备的 devres 链表里用比较时钟指针的匹配回调找到对应记录，找到后调用
 * devm_clock_release 释放时钟并删记录；没找到只告警不报错。设备解绑时不再
 * 重复释放同一条记录。
 *
 * @param[in] dev 当初取得该时钟时用的设备，即资源归属者
 * @param[in] clk 由 devm_clock_get 取得的时钟源
 */
void devm_clock_put(vmm_device_t *dev, struct clk *clk);

/*
 * The remaining APIs are optional for machine class support.
 */

/**
 * @brief 把期望频率折算成该时钟真正能给出的频率
 *
 * 只做计算不碰硬件：持 prepare 锁取本消费者允许的频率上下界填进请求结构，
 * 自顶向下递归调用各级 determine_rate 或 round_rate 回调，再把收敛后的结果
 * 返回。等价于"先 set_rate 再 get_rate"，但不修改任何寄存器。时钟为空时
 * 返回 0。
 *
 * @param[in] clk  时钟源
 * @param[in] rate 期望频率，单位为 Hz
 * @return 折算后的频率（Hz）；时钟不支持该操作时返回负错误码
 */
long clock_round_rate(struct clk *clk, uint64_t rate);

/**
 * @brief 为时钟源指定新的工作频率
 *
 * 时钟为空时返回 0。实现持 prepare 锁后进入公共流程：目标频率与当前值相同
 * 就直接返回；带 CLK_SET_RATE_GATE 且已准备时返回忙；先算出需要改动的最顶层
 * 时钟，取 runtime 使用计数，再向子树广播 PRE_RATE_CHANGE，任一回调否决就
 * 广播 ABORT_RATE_CHANGE 并返回忙，否则遍历子树写入硬件、重算各级频率并广播
 * POST_RATE_CHANGE。带 CLK_SET_RATE_PARENT 时改动会向上级联传播。
 *
 * @param[in] clk  时钟源
 * @param[in] rate 期望频率，单位为 Hz
 * @return 成功返回 0，失败返回 VMM_ERR_BUSY、VMM_ERR_INVALID 等负错误码
 */
int clock_set_rate(struct clk *clk, uint64_t rate);

/**
 * @brief 判断某时钟是否可以作为另一时钟的父级
 *
 * 不改动任何硬件，只做名字匹配：任一入参为空直接返回真；若已是当前父级也
 * 返回真；否则遍历本级的 parent_names 数组逐项比较父级名字，匹配才算成立。
 *
 * @param[in] clk    待检查的子时钟
 * @param[in] parent 候选父时钟
 * @return 可以作为父级返回 true，否则返回 false
 */
bool clock_has_parent(struct clk *clk, struct clk *parent);

/**
 * @brief 为该消费者设定允许的时钟频率区间
 *
 * 时钟为空时返回 0；下界大于上界时打日志并返回非法参数。否则持 prepare 锁，
 * 只有区间确实变化时才写回本消费者的上下界，并用核心的当前请求频率重新走
 * 一遍设频流程，使结果落回新区间。
 *
 * @param[in] clk 时钟源
 * @param[in] min 允许的最小频率（Hz），含该值
 * @param[in] max 允许的最大频率（Hz），含该值
 * @return 成功返回 0，失败返回重新设频时的负错误码
 */
int clock_set_rate_range(struct clk *clk, uint64_t min, uint64_t max);

/**
 * clock_set_min_rate - set a minimum clock rate for a clock source
 * @clk: clock source
 * @rate: desired minimum clock rate in Hz, inclusive
 *
 * Returns success (0) or negative errno.
 */
/**
 * @brief 只设定时钟频率区间下界
 *
 * 等价于保留下界、只把上界放到最大的区间设置，最终仍需走一遍设频流程
 * 才能让硬件频率落入新区间。
 *
 * @param[in] clk  时钟源
 * @param[in] rate 允许的最小频率（Hz），含该值
 * @return 成功返回 0，失败返回负错误码
 */
int clock_set_min_rate(struct clk *clk, uint64_t rate);

/**
 * clock_set_max_rate - set a maximum clock rate for a clock source
 * @clk: clock source
 * @rate: desired maximum clock rate in Hz, inclusive
 *
 * Returns success (0) or negative errno.
 */
/**
 * @brief 只设定时钟频率区间上界
 *
 * 等价于保留上界、只把下界放到最小的区间设置，最终仍需走一遍设频流程
 * 才能让硬件频率落入新区间。
 *
 * @param[in] clk  时钟源
 * @param[in] rate 允许的最大频率（Hz），含该值
 * @return 成功返回 0，失败返回负错误码
 */
int clock_set_max_rate(struct clk *clk, uint64_t rate);

/**
 * clock_set_parent - set the parent clock source for this clock
 * @clk: clock source
 * @parent: parent clock source
 *
 * Returns success (0) or negative errno.
 */
/**
 * @brief 为时钟源切换父级
 *
 * 先在子树范围内确认目标父级合法（见 clock_has_parent），再调用硬件
 * set_parent 回调并重算子树频率。
 *
 * @param[in] clk    待切换的子时钟
 * @param[in] parent 目标父时钟
 * @return 成功返回 0，失败返回负错误码
 */
int clock_set_parent(struct clk *clk, struct clk *parent);

/**
 * clock_get_parent - get the parent clock source for this clock
 * @clk: clock source
 *
 * Returns struct clk corresponding to parent clock source, or
 * valid VMM_IS_ERR() condition containing errno.
 */
/**
 * @brief 取得时钟源当前的父级
 *
 * @param[in] clk 子时钟
 * @return 父级时钟对象；没有父级或不支持时返回带错误码的错误指针，
 *         调用方须用 VMM_IS_ERR() 判定
 */
struct clk *clock_get_parent(struct clk *clk);

/**
 * clock_get_sys - get a clock based upon the device name
 * @dev_id: device name
 * @con_id: connection ID
 *
 * Returns a struct clk corresponding to the clock producer, or
 * valid VMM_IS_ERR() condition containing errno.  The implementation
 * uses @dev_id and @con_id to determine the clock consumer, and
 * thereby the clock producer. In contrast to clock_get() this function
 * takes the device name instead of the device itself for identification.
 *
 * Drivers must assume that the clock source is not enabled.
 *
 * clock_get_sys should not be called from within interrupt context.
 */
/**
 * @brief 按设备名（而非设备对象）查找时钟生产方
 *
 * 与 clock_get 的查找逻辑一致，只是用设备名标识消费方，供尚未拿到
 * vmm_device 的早期代码使用。
 *
 * @param[in] dev_id 设备名
 * @param[in] con_id 连接名
 * @return 时钟生产方对象；失败返回带错误码的错误指针，调用方须用
 *         VMM_IS_ERR() 判定；不得在中断上下文调用
 */
struct clk *clock_get_sys(const char *dev_id, const char *con_id);

#else /* !CONFIG_HAVE_CLK */

/** *
 * @brief 未启用时钟框架时查找时钟的桩
 *
 * 仅在 CONFIG_HAVE_CLK 关闭时编译；同一配置下其余时钟接口也都是空实现，
 * 因此调用方拿到 NULL 后无需再做释放。
 *
 * @param[in] dev 时钟消费方设备，本实现未使用
 * @param[in] id  时钟消费方名字，本实现未使用
 *
 * @return 恒为 NULL，表示没有可用时钟
 */
static inline struct clk *clock_get(vmm_device_t *dev, const char *id)
{
    return NULL;
}

/** *
 * @brief 未启用时钟框架时批量查找时钟的桩
 *
 * 既不查找时钟，也不改动消费方数组的内容。
 *
 * @param[in]     dev        时钟消费方设备，本实现未使用
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数，本实现未使用
 * @param[in,out] clks       消费方时钟数组，本实现未使用
 *
 * @return 恒为 0
 */
static inline int clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时以资源管理方式取得时钟的桩
 *
 * @param[in] dev 时钟消费方设备，本实现未使用
 * @param[in] id  时钟消费方名字，本实现未使用
 *
 * @return 恒为 NULL，且不会登记任何 devres 记录
 */
static inline struct clk *devm_clock_get(vmm_device_t *dev, const char *id)
{
    return NULL;
}

/** *
 * @brief 未启用时钟框架时以资源管理方式批量取得时钟的桩
 *
 * @param[in]     dev        时钟消费方设备，本实现未使用
 * @param[in]     num_clocks 数组 clock_bulk_data 的元素个数，本实现未使用
 * @param[in,out] clks       消费方时钟数组，本实现未使用
 *
 * @return 恒为 0，且不会登记任何 devres 记录
 */
static inline int devm_clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时从设备树子节点取时钟的桩
 *
 * @param[in] dev    时钟消费方设备，本实现未使用
 * @param[in] np     持有 clocks 属性的节点，本实现未使用
 * @param[in] con_id 时钟消费方名字，本实现未使用
 *
 * @return 恒为 NULL，且不会登记任何 devres 记录
 */
static inline struct clk *devm_get_clock_from_child(vmm_device_t *dev, vmm_device_tree_node_t *np, const char *con_id)
{
    return NULL;
}

static inline void clock_put(struct clk *clk) {}

static inline void clock_bulk_put(int num_clocks, struct clock_bulk_data *clks) {}

static inline void devm_clock_put(vmm_device_t *dev, struct clk *clk) {}

/** *
 * @brief 未启用时钟框架时使能时钟的桩
 *
 * @param[in] clk 时钟源，本实现未使用
 *
 * @return 恒为 0，不产生任何副作用
 */
static inline int clock_enable(struct clk *clk)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时批量使能时钟的桩
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数，本实现未使用
 * @param[in] clks       消费方时钟数组，本实现未使用
 *
 * @return 恒为 0，不产生任何副作用
 */
static inline int clock_bulk_enable(int num_clocks, struct clock_bulk_data *clks)
{
    return 0;
}

static inline void clock_disable(struct clk *clk) {}

static inline void clock_bulk_disable(int num_clocks, struct clock_bulk_data *clks) {}

/** *
 * @brief 未启用时钟框架时查询时钟频率的桩
 *
 * @param[in] clk 时钟源，本实现未使用
 *
 * @return 恒为 0 Hz
 */
static inline uint64_t clock_get_rate(struct clk *clk)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时设置时钟频率的桩
 *
 * @param[in] clk  时钟源，本实现未使用
 * @param[in] rate 期望频率，本实现未使用
 *
 * @return 恒为 0，表示成功但不改动任何硬件
 */
static inline int clock_set_rate(struct clk *clk, uint64_t rate)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时折算时钟频率的桩
 *
 * @param[in] clk  时钟源，本实现未使用
 * @param[in] rate 期望频率，本实现未使用
 *
 * @return 恒为 0
 */
static inline long clock_round_rate(struct clk *clk, uint64_t rate)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时判断父级关系的桩
 *
 * @param[in] clk    子时钟，本实现未使用
 * @param[in] parent 候选父时钟，本实现未使用
 *
 * @return 恒为 true，避免调用方因父级检查失败而中断初始化
 */
static inline bool clock_has_parent(struct clk *clk, struct clk *parent)
{
    return true;
}

/** *
 * @brief 未启用时钟框架时切换父级时钟的桩
 *
 * @param[in] clk    子时钟，本实现未使用
 * @param[in] parent 目标父时钟，本实现未使用
 *
 * @return 恒为 0，不产生任何副作用
 */
static inline int clock_set_parent(struct clk *clk, struct clk *parent)
{
    return 0;
}

/** *
 * @brief 未启用时钟框架时查询父级时钟的桩
 *
 * @param[in] clk 子时钟，本实现未使用
 *
 * @return 恒为 NULL
 */
static inline struct clk *clock_get_parent(struct clk *clk)
{
    return NULL;
}

/** *
 * @brief 未启用时钟框架时按设备名查找时钟的桩
 *
 * @param[in] dev_id 设备名，本实现未使用
 * @param[in] con_id 连接名，本实现未使用
 *
 * @return 恒为 NULL
 */
static inline struct clk *clock_get_sys(const char *dev_id, const char *con_id)
{
    return NULL;
}
#endif

/* clock_prepare_enable helps cases using clock_enable in non-atomic context. */
/**
 * @brief 先准备再使能时钟，失败时自动回滚准备动作
 *
 * 供可以在非原子上下文使用的驱动调用：先 clock_prepare（可睡眠），成功后
 * 再 clock_enable；使能失败时立即 clock_unprepare 撤销准备，避免留下
 * 已准备但未使能的半成品状态。
 *
 * @param[in] clk 时钟源
 * @return 两步都成功返回 0，否则返回首个失败步骤的错误码
 */
static inline int clock_prepare_enable(struct clk *clk)
{
    int ret;

    ret = clock_prepare(clk);

    if (ret) {
        return ret;
    }

    ret = clock_enable(clk);

    if (ret) {
        clock_unprepare(clk);
    }

    return ret;
}

/* clock_disable_unprepare helps cases using clock_disable in non-atomic context. */
/**
 * @brief 关闭时钟并撤销此前的准备
 *
 * 与 clock_prepare_enable 配对使用：先 clock_disable，再 clock_unprepare。
 *
 * @param[in] clk 时钟源
 */
static inline void clock_disable_unprepare(struct clk *clk)
{
    clock_disable(clk);
    clock_unprepare(clk);
}

/**
 * @brief 批量准备并使能一组时钟，失败时回滚准备动作
 *
 * 先 clock_bulk_prepare，成功后 clock_bulk_enable；使能阶段失败则
 * clock_bulk_unprepare 撤销已完成的批量准备。
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in] clks       消费方时钟数组，其 clk 字段须已由批量获取填好
 * @return 两步都成功返回 0，否则返回首个失败步骤的错误码
 */
static inline int clock_bulk_prepare_enable(int num_clocks, struct clock_bulk_data *clks)
{
    int ret;

    ret = clock_bulk_prepare(num_clocks, clks);

    if (ret) {
        return ret;
    }

    ret = clock_bulk_enable(num_clocks, clks);

    if (ret) {
        clock_bulk_unprepare(num_clocks, clks);
    }

    return ret;
}

/**
 * @brief 批量关闭一组时钟并撤销此前的准备
 *
 * 与 clock_bulk_prepare_enable 配对：先 clock_bulk_disable，再
 * clock_bulk_unprepare。
 *
 * @param[in] num_clocks 数组 clock_bulk_data 的元素个数
 * @param[in] clks       消费方时钟数组
 */
static inline void clock_bulk_disable_unprepare(int num_clocks, struct clock_bulk_data *clks)
{
    clock_bulk_disable(num_clocks, clks);
    clock_bulk_unprepare(num_clocks, clks);
}

#if defined(CONFIG_OF) && defined(CONFIG_COMMON_CLK)
struct clk *of_clock_get(vmm_device_tree_node_t *np, int index);
struct clk *of_clock_get_by_name(vmm_device_tree_node_t *np, const char *name);
struct clk *of_clock_get_from_provider(struct vmm_device_tree_phandle_args *clkspec);
#else
/** *
 * @brief 未启用设备树或通用时钟框架时按下标取时钟的桩
 *
 * @param[in] np    持有 clocks 属性的节点，本实现未使用
 * @param[in] index clocks 属性中的下标，本实现未使用
 *
 * @return 恒为 VMM_ERR_RR_PTR(VMM_ERR_NOENT)，调用方须按错误指针处理
 */
static inline struct clk *of_clock_get(vmm_device_tree_node_t *np, int index)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOENT);
}

/** *
 * @brief 未启用设备树或通用时钟框架时按名字取时钟的桩
 *
 * @param[in] np   持有 clocks 属性的节点，本实现未使用
 * @param[in] name clocks 属性中的时钟名，本实现未使用
 *
 * @return 恒为 VMM_ERR_RR_PTR(VMM_ERR_NOENT)，调用方须按错误指针处理
 */
static inline struct clk *of_clock_get_by_name(vmm_device_tree_node_t *np, const char *name)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOENT);
}

/** *
 * @brief 未启用设备树或通用时钟框架时向提供方取时钟的桩
 *
 * @param[in] clkspec 解析后的时钟说明符，本实现未使用
 *
 * @return 恒为 VMM_ERR_RR_PTR(VMM_ERR_NOENT)，调用方须按错误指针处理
 */
static inline struct clk *of_clock_get_from_provider(struct vmm_device_tree_phandle_args *clkspec)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOENT);
}
#endif

/* Xvisor specific clock APIs */
#if defined(CONFIG_COMMON_CLK)
int clock_dump(vmm_char_device_t *cdev);
int clock_summary_show(vmm_char_device_t *cdev);
int clock_disable_unused(void);
#endif

#endif
