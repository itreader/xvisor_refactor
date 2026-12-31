/**
 * @file drivers/clk/clk-composite.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2013 NVIDIA CORPORATION.  All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file clk-composite.c
 * @brief 组合时钟实现：把 mux、rate（分频/倍频）与 gate 三种子时钟拼成一个时钟
 *
 * 每种操作都先通过 __clock_hw_set_clock 把顶层 clk 与 core 回填给对应子硬件，
 * 再委托子时钟自己的 clock_ops 完成，因此组合时钟本身不碰任何寄存器。
 */

#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/err.h>
#include <linux/slab.h>

/**
 * @brief 读取组合时钟当前选中的父级下标
 *
 * 用 container_of 从顶层硬件句柄取回组合时钟结构，拿出 mux 子硬件与其操作
 * 表；先把顶层时钟的 clk 与 core 回填到 mux 子硬件，保证子时钟的回调里能
 * 反向找到顶层时钟，然后完全委托 mux 子时钟的 get_parent 去读选择寄存器。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @return mux 子时钟报告的父级下标（父级名字表中的位置），类型为 uint8_t
 */
static uint8_t clock_composite_get_parent(struct clock_hw *hw)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *mux_ops   = composite->mux_ops;
    struct clock_hw        *mux_hw    = composite->mux_hw;

    __clock_hw_set_clock(mux_hw, hw);

    return mux_ops->get_parent(mux_hw);
}

/**
 * @brief 切换组合时钟的父级
 *
 * 取回 mux 子硬件与操作表，回填顶层 clk 与 core 之后委托 mux 子时钟的
 * set_parent 完成实际的寄存器位段修改；组合时钟层本身不缓存父级下标，下次
 * 读取仍以硬件寄存器为准。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in] index 目标父级在父级名字表中的下标
 * @return mux 子时钟 set_parent 的返回值，0 表示成功，负值表示失败
 */
static int clock_composite_set_parent(struct clock_hw *hw, uint8_t index)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *mux_ops   = composite->mux_ops;
    struct clock_hw        *mux_hw    = composite->mux_hw;

    __clock_hw_set_clock(mux_hw, hw);

    return mux_ops->set_parent(mux_hw, index);
}

/**
 * @brief 按寄存器现状重算组合时钟的输出频率
 *
 * 回填顶层 clk 与 core 到 rate 子硬件后，把父级频率原样传给 rate 子时钟的
 * recalc_rate，由它读分频/倍频位段折算；组合层不做任何运算，因此结果精度
 * 完全取决于 rate 子时钟实现。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in] parent_rate 上游父级提供的频率（Hz）
 * @return rate 子时钟折算出的输出频率（Hz）
 */
static uint64_t clock_composite_recalc_rate(struct clock_hw *hw, uint64_t parent_rate)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *rate_ops  = composite->rate_ops;
    struct clock_hw        *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->recalc_rate(rate_hw, parent_rate);
}

/**
 * @brief 为一次调频请求挑选父级与频率
 *
 * 按能力分四条路径处理：
 * 一、rate 子时钟自带 determine_rate 时，回填后直接委托，完全由它决定；
 * 二、rate 与 mux 回调齐全时在本层枚举：先清空 best_parent_hw，若标志含
 * CLK_SET_RATE_NO_REPARENT，则只保留当前父级、把它的频率交给 round_rate
 * 修正后写回 req->rate；否则遍历全部父级，跳过取不到父级和 round_rate
 * 返回负值的项，用目标频率与候选频率的差值挑最优（差值更小或尚无候选时
 * 替换），差值为 0 立刻收敛返回，遍历结束把最优频率写回 req->rate；
 * 三、只有 mux 带 determine_rate 时委托给它；
 * 四、什么回调都没有时打印错误并返回 -EINVAL。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in,out] req 调频约束，入参为期望频率，出参填入选定父级、
 *                   父级频率与可实现的频率
 * @return 0 表示 req 已被填充；负值表示失败（含 -EINVAL 与子回调错误码）
 *
 * @note 四个分支都不检查 abs 计算中的类型混用：req->rate 是 uint64_t 而
 *       tmp_rate 是 long，差值先按无符号运算再截断成 int；另外所有候选都
 *       失败时 best_rate 保持 0，req->rate 会被写成 0 却仍返回成功。
 *       属代码现状，本批仅登记不改。
 */
static int clock_composite_determine_rate(struct clock_hw *hw, struct clock_rate_request *req)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *rate_ops  = composite->rate_ops;
    const struct clock_ops *mux_ops   = composite->mux_ops;
    struct clock_hw        *rate_hw   = composite->rate_hw;
    struct clock_hw        *mux_hw    = composite->mux_hw;
    struct clock_hw        *parent;
    uint64_t                parent_rate;
    long                    tmp_rate, best_rate = 0;
    uint64_t                rate_diff;
    uint64_t                best_rate_diff = ULONG_MAX;
    long                    rate;
    int                     i;

    if (rate_hw && rate_ops && rate_ops->determine_rate) {
        __clock_hw_set_clock(rate_hw, hw);
        return rate_ops->determine_rate(rate_hw, req);
    } else if (rate_hw && rate_ops && rate_ops->round_rate && mux_hw && mux_ops && mux_ops->set_parent) {
        req->best_parent_hw = NULL;

        if (clock_hw_get_flags(hw) & CLK_SET_RATE_NO_REPARENT) {
            parent                = clock_hw_get_parent(mux_hw);
            req->best_parent_hw   = parent;
            req->best_parent_rate = clock_hw_get_rate(parent);

            rate                  = rate_ops->round_rate(rate_hw, req->rate, &req->best_parent_rate);

            if (rate < 0) {
                return rate;
            }

            req->rate = rate;
            return 0;
        }

        for (i = 0; i < clock_hw_get_num_parents(mux_hw); i++) {
            parent = clock_hw_get_parent_by_index(mux_hw, i);

            if (!parent) {
                continue;
            }

            parent_rate = clock_hw_get_rate(parent);

            tmp_rate    = rate_ops->round_rate(rate_hw, req->rate, &parent_rate);

            if (tmp_rate < 0) {
                continue;
            }

            rate_diff = abs(req->rate - tmp_rate);

            if (!rate_diff || !req->best_parent_hw || best_rate_diff > rate_diff) {
                req->best_parent_hw   = parent;
                req->best_parent_rate = parent_rate;
                best_rate_diff        = rate_diff;
                best_rate             = tmp_rate;
            }

            if (!rate_diff) {
                return 0;
            }
        }

        req->rate = best_rate;
        return 0;
    } else if (mux_hw && mux_ops && mux_ops->determine_rate) {
        __clock_hw_set_clock(mux_hw, hw);
        return mux_ops->determine_rate(mux_hw, req);
    } else {
        pr_err("clk: clock_composite_determine_rate function called, but no mux or rate callback set!\n");
        return -EINVAL;
    }
}

/**
 * @brief 把期望频率折算成硬件可实现的频率
 *
 * 回填顶层 clk 与 core 到 rate 子硬件后委托其 round_rate；prate 由子时钟
 * 按选中分频比回写为父级应提供的频率，组合层不做二次修正。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in] rate 期望的输出频率（Hz）
 * @param[in,out] prate 入参为父级频率建议值，出参为折算后父级应提供的频率
 * @return 折算出的输出频率；负值表示失败
 */
static long clock_composite_round_rate(struct clock_hw *hw, uint64_t rate, uint64_t *prate)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *rate_ops  = composite->rate_ops;
    struct clock_hw        *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->round_rate(rate_hw, rate, prate);
}

/**
 * @brief 设置组合时钟的输出频率
 *
 * 回填顶层 clk 与 core 到 rate 子硬件后，把目标频率与父级频率一起交给
 * rate 子时钟的 set_rate，由它改写分频/倍频位段。父级保持不变，因此调用方
 * 必须保证 parent_rate 与当前父级实际频率一致。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 当前父级频率（Hz）
 * @return rate 子时钟 set_rate 的返回值，0 表示成功，负值表示失败
 */
static int clock_composite_set_rate(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *rate_ops  = composite->rate_ops;
    struct clock_hw        *rate_hw   = composite->rate_hw;

    __clock_hw_set_clock(rate_hw, hw);

    return rate_ops->set_rate(rate_hw, rate, parent_rate);
}

/**
 * @brief 同时切换父级与频率
 *
 * 先把顶层 clk 与 core 回填到 rate 与 mux 两个子硬件，再用目标父级频率
 * parent_rate 通过 recalc_rate 预判“先改父级”会得到的频率：预判值高于目标
 * 频率时先把分频比调大（set_rate）再切父级，避免中间态超频；否则先切父级
 * 再写分频比。两步都用目标父级频率计算，因此必须由调用方保证 index 与
 * parent_rate 成对正确。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @param[in] rate 目标输出频率（Hz）
 * @param[in] parent_rate 目标父级提供的频率（Hz）
 * @param[in] index 目标父级在父级名字表中的下标
 * @return 恒返回 0
 *
 * @note 两个子回调 set_rate 与 set_parent 的返回值都被丢弃，写寄存器失败
 *       不会上报给调用方。属代码现状，本批仅登记不改。
 */
static int clock_composite_set_rate_and_parent(struct clock_hw *hw, uint64_t rate, uint64_t parent_rate, uint8_t index)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *rate_ops  = composite->rate_ops;
    const struct clock_ops *mux_ops   = composite->mux_ops;
    struct clock_hw        *rate_hw   = composite->rate_hw;
    struct clock_hw        *mux_hw    = composite->mux_hw;
    uint64_t                temp_rate;

    __clock_hw_set_clock(rate_hw, hw);
    __clock_hw_set_clock(mux_hw, hw);

    temp_rate = rate_ops->recalc_rate(rate_hw, parent_rate);

    if (temp_rate > rate) {
        rate_ops->set_rate(rate_hw, rate, parent_rate);
        mux_ops->set_parent(mux_hw, index);
    } else {
        mux_ops->set_parent(mux_hw, index);
        rate_ops->set_rate(rate_hw, rate, parent_rate);
    }

    return 0;
}

/**
 * @brief 查询组合时钟的门控是否打开
 *
 * 回填顶层 clk 与 core 到 gate 子硬件后委托其 is_enabled 读状态寄存器；
 * 组合层不维护软件影子状态，结果直接来自硬件。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @return 非 0 表示门控已打开（时钟在输出），0 表示已关闭
 */
static int clock_composite_is_enabled(struct clock_hw *hw)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *gate_ops  = composite->gate_ops;
    struct clock_hw        *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    return gate_ops->is_enabled(gate_hw);
}

/**
 * @brief 打开组合时钟的门控
 *
 * 回填顶层 clk 与 core 到 gate 子硬件后调用其 enable 写门控位；使能计数与
 * 重复使能的抑制由时钟框架核心与 gate 子时钟负责，组合层只做转调。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 * @return gate 子时钟 enable 的返回值，0 表示成功，负值表示失败
 */
static int clock_composite_enable(struct clock_hw *hw)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *gate_ops  = composite->gate_ops;
    struct clock_hw        *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    return gate_ops->enable(gate_hw);
}

/**
 * @brief 关闭组合时钟的门控
 *
 * 回填顶层 clk 与 core 到 gate 子硬件后调用其 disable 清门控位；本函数不
 * 允许睡眠，也不检查返回值（gate 的 disable 回调本身返回 void）。
 *
 * @param[in] hw 顶层组合时钟的硬件句柄
 */
static void clock_composite_disable(struct clock_hw *hw)
{
    struct clock_composite *composite = to_clock_composite(hw);
    const struct clock_ops *gate_ops  = composite->gate_ops;
    struct clock_hw        *gate_hw   = composite->gate_hw;

    __clock_hw_set_clock(gate_hw, hw);

    gate_ops->disable(gate_hw);
}

/**
 * @brief 注册一个由 mux、rate、gate 子时钟拼成的组合时钟
 *
 * 先用 kzalloc 分配组合结构（失败返回 NOMEM 错误指针），把 name、flags 或上
 * CLK_IS_BASIC、父级名字表与父级个数填进栈上的 init 结构；随后按传入的子
 * 硬件逐项校验并装配包装回调：mux 必须提供 get_parent，rate 必须提供
 * recalc_rate，gate 必须同时提供 is_enabled、enable、disable，任一缺失即把
 * hw 改成 EINVAL 错误指针并跳到 err 只释放组合结构；rate 的 set_rate 只有在
 * round_rate 或 determine_rate 之一存在时才装配，否则打 WARN 后不装配；mux
 * 与 rate 同时具备 set_parent 与 set_rate 时额外装配 set_rate_and_parent。
 * 最后调用 clock_hw_register 注册，成功后把顶层 clk 回填到每个子硬件，
 * 使子时钟回调能反查顶层时钟。
 *
 * @param[in] dev 注册该时钟的设备，可为 NULL
 * @param[in] name 时钟名，注册时被复制
 * @param[in] parent_names 父级名字表，注册时逐项复制
 * @param[in] num_parents 父级个数，写入 init 的 uint8_t 字段
 * @param[in] mux_hw mux 子硬件，可为 NULL 表示无父级选择能力
 * @param[in] mux_ops mux 子硬件的操作表，与 mux_hw 成对出现
 * @param[in] rate_hw 分频/倍频子硬件，可为 NULL
 * @param[in] rate_ops rate 子硬件的操作表，与 rate_hw 成对出现
 * @param[in] gate_hw 门控子硬件，可为 NULL
 * @param[in] gate_ops gate 子硬件的操作表，与 gate_hw 成对出现
 * @param[in] flags 框架标志，会与 CLK_IS_BASIC 按位或后写入 init
 * @return 成功返回顶层硬件句柄；失败返回用 ERR_PTR 编码的错误指针，
 *         此时组合结构已被释放
 */
struct clock_hw *clock_hw_register_composite(
    struct device *dev, const char *name, const char *const *parent_names, int num_parents, struct clock_hw *mux_hw, const struct clock_ops *mux_ops,
    struct clock_hw *rate_hw, const struct clock_ops *rate_ops, struct clock_hw *gate_hw, const struct clock_ops *gate_ops, uint64_t flags)
{
    struct clock_hw        *hw;
    struct clock_init_data  init;
    struct clock_composite *composite;
    struct clock_ops       *clock_composite_ops;
    int                     ret;

    composite = kzalloc(sizeof(*composite), GFP_KERNEL);

    if (!composite) {
        return ERR_PTR(-ENOMEM);
    }

    init.name           = name;
    init.flags          = flags | CLK_IS_BASIC;
    init.parent_names   = parent_names;
    init.num_parents    = num_parents;
    hw                  = &composite->hw;

    clock_composite_ops = &composite->ops;

    if (mux_hw && mux_ops) {
        if (!mux_ops->get_parent) {
            hw = ERR_PTR(-EINVAL);
            goto err;
        }

        composite->mux_hw               = mux_hw;
        composite->mux_ops              = mux_ops;
        clock_composite_ops->get_parent = clock_composite_get_parent;

        if (mux_ops->set_parent) {
            clock_composite_ops->set_parent = clock_composite_set_parent;
        }

        if (mux_ops->determine_rate) {
            clock_composite_ops->determine_rate = clock_composite_determine_rate;
        }
    }

    if (rate_hw && rate_ops) {
        if (!rate_ops->recalc_rate) {
            hw = ERR_PTR(-EINVAL);
            goto err;
        }

        clock_composite_ops->recalc_rate = clock_composite_recalc_rate;

        if (rate_ops->determine_rate) {
            clock_composite_ops->determine_rate = clock_composite_determine_rate;
        } else if (rate_ops->round_rate) {
            clock_composite_ops->round_rate = clock_composite_round_rate;
        }

        /* .set_rate requires either .round_rate or .determine_rate */
        if (rate_ops->set_rate) {
            if (rate_ops->determine_rate || rate_ops->round_rate) {
                clock_composite_ops->set_rate = clock_composite_set_rate;
            } else {
                WARN(1, "%s: missing round_rate op is required\n", __func__);
            }
        }

        composite->rate_hw  = rate_hw;
        composite->rate_ops = rate_ops;
    }

    if (mux_hw && mux_ops && rate_hw && rate_ops) {
        if (mux_ops->set_parent && rate_ops->set_rate) {
            clock_composite_ops->set_rate_and_parent = clock_composite_set_rate_and_parent;
        }
    }

    if (gate_hw && gate_ops) {
        if (!gate_ops->is_enabled || !gate_ops->enable || !gate_ops->disable) {
            hw = ERR_PTR(-EINVAL);
            goto err;
        }

        composite->gate_hw              = gate_hw;
        composite->gate_ops             = gate_ops;
        clock_composite_ops->is_enabled = clock_composite_is_enabled;
        clock_composite_ops->enable     = clock_composite_enable;
        clock_composite_ops->disable    = clock_composite_disable;
    }

    init.ops           = clock_composite_ops;
    composite->hw.init = &init;

    ret                = clock_hw_register(dev, hw);

    if (ret) {
        hw = ERR_PTR(ret);
        goto err;
    }

    if (composite->mux_hw) {
        composite->mux_hw->clk = hw->clk;
    }

    if (composite->rate_hw) {
        composite->rate_hw->clk = hw->clk;
    }

    if (composite->gate_hw) {
        composite->gate_hw->clk = hw->clk;
    }

    return hw;

err:
    kfree(composite);
    return hw;
}

/**
 * @brief 注册组合时钟并直接返回时钟句柄
 *
 * 是对 clock_hw_register_composite 的薄封装：注册失败时用 ERR_CAST 把硬件
 * 错误指针转成时钟错误指针返回，成功则取出顶层硬件里保存的 clk 句柄返回。
 * 调用方只拿到 clk，无法再访问组合结构。
 *
 * @param[in] dev 注册该时钟的设备，可为 NULL
 * @param[in] name 时钟名
 * @param[in] parent_names 父级名字表
 * @param[in] num_parents 父级个数
 * @param[in] mux_hw mux 子硬件，可为 NULL
 * @param[in] mux_ops mux 子硬件操作表
 * @param[in] rate_hw 分频/倍频子硬件，可为 NULL
 * @param[in] rate_ops rate 子硬件操作表
 * @param[in] gate_hw 门控子硬件，可为 NULL
 * @param[in] gate_ops gate 子硬件操作表
 * @param[in] flags 框架标志
 * @return 成功返回时钟句柄；失败返回错误指针
 */
struct clk *clock_register_composite(
    struct device *dev, const char *name, const char *const *parent_names, int num_parents, struct clock_hw *mux_hw, const struct clock_ops *mux_ops,
    struct clock_hw *rate_hw, const struct clock_ops *rate_ops, struct clock_hw *gate_hw, const struct clock_ops *gate_ops, uint64_t flags)
{
    struct clock_hw *hw;

    hw = clock_hw_register_composite(dev, name, parent_names, num_parents, mux_hw, mux_ops, rate_hw, rate_ops, gate_hw, gate_ops, flags);

    if (IS_ERR(hw)) {
        return ERR_CAST(hw);
    }

    return hw->clk;
}

/**
 * @brief 注销组合时钟并释放其组合结构
 *
 * 先由 __clock_get_hw 从句柄反查顶层硬件，为空则直接返回；随后
 * clock_unregister 注销时钟（递减核心引用、必要时释放时钟核心），最后
 * kfree 掉组合结构本体。注意组合结构里还保存着各子硬件的指针，子硬件由
 * 注册者自己负责释放，本函数不碰它们。
 *
 * @param[in] clk 组合时钟的时钟句柄
 *
 * @note 注销与释放之间没有加锁，也没有等待最后一个使用者 clock_put，若仍有
 *       并发使用者会访问已释放的组合结构。属代码现状，本批仅登记不改。
 */
void clock_unregister_composite(struct clk *clk)
{
    struct clock_composite *composite;
    struct clock_hw        *hw;

    hw = __clock_get_hw(clk);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!hw) {
        return;
    }

    composite = to_clock_composite(hw);

    clock_unregister(clk);
    kfree(composite);
}
