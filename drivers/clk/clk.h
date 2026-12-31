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
 * @file clk.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief internal clk header
 *
 * Adapted from linux/drivers/clk/clk.h
 *
 * Copyright (C) 2013 Samsung Electronics Co., Ltd.
 * Sylwester Nawrocki <s.nawrocki@samsung.com>
 *
 * The original source is licensed under GPL.
 */

/**
 * @brief 硬件时钟结构的前向声明
 *
 * 本头文件只在函数原型里用到该结构的指针，因此不做完整定义；完整结构（含
 * core、clk、init 三个字段）在 clk-provider.h 中给出，避免内部头文件互相
 * 包含造成循环依赖。
 */
struct clock_hw;

#if defined(CONFIG_OF) && defined(CONFIG_COMMON_CLK)
/**
 * @brief 按 phandle 描述从设备树 provider 表取时钟（内部接口）
 *
 * 只有同时启用设备树与公共时钟框架时才声明；实现位于 clk.c，按 clkspec 里
 * 的节点与参数到已注册的 provider 回调中取时钟，并把 dev_id 与 con_id 记录
 * 到新句柄上，供后续按名字查找与日志使用。
 *
 * @param[in] clkspec 解析出来的 phandle 描述（节点加单元参数）
 * @param[in] dev_id 设备名，随新句柄记录
 * @param[in] con_id 连接名，可为 NULL
 * @return 成功返回时钟句柄；失败返回错误指针
 */
struct clk *__of_clock_get_from_provider(struct vmm_device_tree_phandle_args *clkspec, const char *dev_id, const char *con_id);
#endif

#ifdef CONFIG_COMMON_CLK
/**
 * @brief 为一个硬件时钟创建时钟句柄（内部接口）
 *
 * 公共时钟框架下的实现会分配句柄结构、复制 con_id，并把句柄挂到硬件时钟
 * 核心的句柄链表上；dev_id 只记录指针不做复制，因此调用方要保证其生命期。
 * 返回的句柄带着一次引用，需用 __clock_free_clock 归还。
 *
 * @param[in] hw 硬件时钟，为空或错误指针时原样把错误向上传递
 * @param[in] dev_id 设备名，直接记录
 * @param[in] con_id 连接名，可为 NULL，内部复制保存
 * @return 新时钟句柄；失败返回错误指针
 */
struct clk *__clock_create_clock(struct clock_hw *hw, const char *dev_id, const char *con_id);
/**
 * @brief 释放一个时钟句柄（内部接口）
 *
 * 公共时钟框架下的实现从硬件时钟核心的句柄链表上摘除该句柄，释放 con_id
 * 副本与句柄本体；调用方必须保证已经没有使用者再持有它。
 *
 * @param[in] clk 要释放的时钟句柄
 */
void        __clock_free_clock(struct clk *clk);
#else
/* All these casts to avoid ifdefs in clkdev... */
/**
 * @brief 未启用公共时钟框架时的退化创建
 *
 * 直接把硬件时钟指针强转成时钟句柄返回，不分配内存、不复制名字、也不做引用
 * 计数。这样 clkdev 一侧的代码无需为两种配置写条件编译，句柄与硬件指针在
 * 数值上完全相同。
 *
 * @param[in] hw 硬件时钟
 * @param[in] dev_id 设备名，本实现未使用
 * @param[in] con_id 连接名，本实现未使用
 * @return 强转得到的时钟句柄，与入参指向同一地址
 */
static inline struct clk *__clock_create_clock(struct clock_hw *hw, const char *dev_id, const char *con_id)
{
    return (struct clk *)hw;
}

/**
 * @brief 未启用公共时钟框架时的退化释放
 *
 * 空实现：句柄就是硬件时钟本身，不归本层释放，因此不做任何动作。
 *
 * @param[in] clk 时钟句柄，本实现未使用
 */
static inline void __clock_free_clock(struct clk *clk) {}

/**
 * @brief 未启用公共时钟框架时从句柄反查硬件时钟
 *
 * 退化实现：句柄本身就是硬件时钟的地址，直接强转返回，不做任何校验。
 *
 * @param[in] clk 时钟句柄
 * @return 与入参同地址的硬件时钟指针
 *
 * @note 头文件里以普通 static 函数定义（未加 inline），每个包含者都会得到
 *       一份可能未使用的副本；同时 clk-provider.h 中另有同名的外部声明，
 *       在未启用公共时钟框架的配置下两者会构成冲突声明。
 *       属代码现状，本批仅登记不改。
 */
static struct clock_hw */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









__clock_get_hw(struct clk *clk)
{
    return (struct clock_hw *)clk;
}

#endif
