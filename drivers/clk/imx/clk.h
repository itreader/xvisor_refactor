/**
 * @file drivers/clk/imx/clk.h
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk.h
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
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX clock management function helper header
 */

#ifndef __MACH_IMX_CLK_H
#define __MACH_IMX_CLK_H

#include <linux/clk-provider.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/spinlock.h>

/**
 * @brief 把 __iomem 限定符定义为空
 *
 * Xvisor 不区分 I/O 与普通内存地址，展开后不产生任何记号；本头文件内所有
 * 寄存器基址参数都沿用这一写法。
 */
#define __iomem

/**
 * @brief i.MX 时钟控制模块的全局自旋锁
 *
 * 所有 i.MX 时钟的寄存器读改写都以它为临界区，避免并发修改同一寄存器；
 * 实体定义在 clk.c 中。
 */
extern spinlock_t imx_ccm_lock;

/**
 * @brief 批量检查刚注册的时钟句柄
 *
 * 实现见 clk.c：逐个用 IS_ERR 判断并打印失败序号与错误码，不修改数组。
 *
 * @param[in] clks 时钟句柄数组，元素可能是错误指针
 * @param[in] count 数组长度
 */
void imx_check_clocks(struct clk *clks[], uint32_t count);

/**
 * @brief 换算 CCM_CSCMR1 分频字段的写读编码
 *
 * 对寄存器值异或固定掩码，翻转分频字段的编码；实现见 clk.c。
 *
 * @param[in,out] val 待换算的寄存器值，换算结果原地写回
 */
extern void imx_cscmr1_fixup(uint32_t *val);

/**
 * @brief 注册 PLL v1 时钟
 *
 * @param[in] name 时钟名
 * @param[in] parent 唯一父时钟名
 * @param[in] base PLL 寄存器基址
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_pllv1(const char *name, const char *parent, void __iomem *base);

/**
 * @brief 注册 PLL v2 时钟
 *
 * @param[in] name 时钟名
 * @param[in] parent 唯一父时钟名
 * @param[in] base PLL 寄存器基址
 * @return 时钟句柄，失败时为错误指针
 *
 * @note 本源码树里只有这条声明，没有任何实现，任何调用都会在链接期失败。
 *       属代码现状，本批仅登记不改。
 */
struct clk *imx_clock_pllv2(const char *name, const char *parent, void __iomem *base);

/**
 * @enum imx_pllv3_type
 * @brief PLL v3 的寄存器变体
 *
 * 注册 PLL v3 时用它选择不同的位段布局与锁定判定方式。
 * - IMX_PLLV3_GENERIC：通用布局
 * - IMX_PLLV3_SYS：系统 PLL，带额外的分频与锁定位
 * - IMX_PLLV3_USB：USB PLL，锁定位位置不同
 * - IMX_PLLV3_AV：音视频 PLL
 * - IMX_PLLV3_ENET：以太网 PLL
 */
enum imx_pllv3_type {
    IMX_PLLV3_GENERIC,
    IMX_PLLV3_SYS,
    IMX_PLLV3_USB,
    IMX_PLLV3_AV,
    IMX_PLLV3_ENET,
};

/**
 * @brief 注册 PLL v3 时钟
 *
 * @param[in] type 寄存器变体，决定位段布局与锁定判定
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] base PLL 寄存器基址
 * @param[in] div_mask 分频字段掩码
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_pllv3(enum imx_pllv3_type type, const char *name, const char *parent_name, void __iomem *base, uint32_t div_mask);

/**
 * @brief 注册双位门控时钟
 *
 * 与 clk-gate2.c 中的实现对应：门控占相邻两位，可选共享计数。
 *
 * @param[in] dev 发起注册的设备，可为空
 * @param[in] name 时钟名
 * @param[in] parent_name 父时钟名，可为空
 * @param[in] flags 传给时钟框架的标志字
 * @param[in] reg 门控位所在寄存器
 * @param[in] bit_idx 门控两位中低位的位号
 * @param[in] clock_gate_flags 门控私有标志
 * @param[in] lock 保护读改写的自旋锁
 * @param[in] share_count 可选的共享引用计数指针，可为空
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *clock_register_gate2(
    struct device *dev, const char *name, const char *parent_name, uint64_t flags, void __iomem *reg, uint8_t bit_idx, uint8_t clock_gate_flags,
    spinlock_t *lock, uint32_t *share_count);

/**
 * @brief 取设备树固定时钟，取不到则现场注册
 *
 * @param[in] name 时钟名，同时用于拼设备树节点路径
 * @param[in] rate 回退固定时钟的频率（Hz）
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_obtain_fixed_clock(const char *name, uint64_t rate);

/**
 * @brief 注册不带共享计数的双位门控时钟
 *
 * 以 CLK_SET_RATE_PARENT 标志、全局 imx_ccm_lock、空共享计数转交
 * clock_register_gate2。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] reg 门控位所在寄存器
 * @param[in] shift 门控两位中低位的位号
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_gate2(const char *name, const char *parent, void __iomem *reg, uint8_t shift)
{
    return clock_register_gate2(NULL, name, parent, CLK_SET_RATE_PARENT, reg, shift, 0, &imx_ccm_lock, NULL);
}

/**
 * @brief 注册带共享计数的双位门控时钟
 *
 * 与 imx_clock_gate2 相同，只是把共享计数指针交给底层，多个时钟共用同一
 * 门控位时由计数决定何时真正开关。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] reg 门控位所在寄存器
 * @param[in] shift 门控两位中低位的位号
 * @param[in] share_count 共享引用计数指针
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_gate2_shared(const char *name, const char *parent, void __iomem *reg, uint8_t shift, uint32_t *share_count)
{
    return clock_register_gate2(NULL, name, parent, CLK_SET_RATE_PARENT, reg, shift, 0, &imx_ccm_lock, share_count);
}

/**
 * @brief 注册一路 PFD 时钟
 *
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] reg PFD 组寄存器基址
 * @param[in] idx 本路 PFD 在寄存器中的字节序号
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_pfd(const char *name, const char *parent_name, void __iomem *reg, uint8_t idx);

/**
 * @brief 注册带 busy 等待的分频器时钟
 *
 * @param[in] name 时钟名
 * @param[in] parent_name 唯一父时钟名
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @param[in] busy_reg busy 状态寄存器
 * @param[in] busy_shift busy 位号
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_busy_divider(
    const char *name, const char *parent_name, void __iomem *reg, uint8_t shift, uint8_t width, void __iomem *busy_reg, uint8_t busy_shift);

/**
 * @brief 注册带 busy 等待的多路选择器时钟
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] busy_reg busy 状态寄存器
 * @param[in] busy_shift busy 位号
 * @param[in] parent_names 父时钟名数组
 * @param[in] num_parents 父时钟个数
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_busy_mux(
    const char *name, void __iomem *reg, uint8_t shift, uint8_t width, void __iomem *busy_reg, uint8_t busy_shift, const char **parent_names,
    int num_parents);

/**
 * @brief 注册带写值修正的分频器时钟
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名，可为空
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @param[in] fixup 写值修正钩子，不可为空
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_fixup_divider(
    const char *name, const char *parent, void __iomem *reg, uint8_t shift, uint8_t width, void (*fixup)(uint32_t *val));

/**
 * @brief 注册带写值修正的多路选择器时钟
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] parents 父时钟名数组
 * @param[in] num_parents 父时钟个数
 * @param[in] fixup 写值修正钩子，不可为空
 * @return 时钟句柄，失败时为错误指针
 */
struct clk *imx_clock_fixup_mux(
    const char *name, void __iomem *reg, uint8_t shift, uint8_t width, const char **parents, int num_parents, void (*fixup)(uint32_t *val));

/**
 * @brief 注册一个无父时钟的固定频率根时钟
 *
 * 以 CLK_IS_ROOT 标志转交 clock_register_fixed_rate，父时钟为空。
 *
 * @param[in] name 时钟名
 * @param[in] rate 固定频率（Hz），形参是有符号整型
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_fixed(const char *name, int rate)
{
    return clock_register_fixed_rate(NULL, name, NULL, CLK_IS_ROOT, rate);
}

/**
 * @brief 注册普通整数分频器，标志固定为可向上提需求
 *
 * 以 CLK_SET_RATE_PARENT、全局 imx_ccm_lock 和无额外门控标志转交
 * clock_register_divider。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_divider(const char *name, const char *parent, void __iomem *reg, uint8_t shift, uint8_t width)
{
    return clock_register_divider(NULL, name, parent, CLK_SET_RATE_PARENT, reg, shift, width, 0, &imx_ccm_lock);
}

/**
 * @brief 注册普通整数分频器，标志由调用者给出
 *
 * 除标志字外与 imx_clock_divider 相同，锁仍是全局 imx_ccm_lock，门控标志为 0。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] reg 分频值所在寄存器
 * @param[in] shift 分频值起始位号
 * @param[in] width 分频值位宽
 * @param[in] flags 传给时钟框架的标志字
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_divider_flags(
    const char *name, const char *parent, void __iomem *reg, uint8_t shift, uint8_t width, uint64_t flags)
{
    return clock_register_divider(NULL, name, parent, flags, reg, shift, width, 0, &imx_ccm_lock);
}

/**
 * @brief 注册单位门控时钟
 *
 * 以 CLK_SET_RATE_PARENT、全局 imx_ccm_lock、门控标志 0 转交
 * clock_register_gate，门控只占一位。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] reg 门控位所在寄存器
 * @param[in] shift 门控位号
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_gate(const char *name, const char *parent, void __iomem *reg, uint8_t shift)
{
    return clock_register_gate(NULL, name, parent, CLK_SET_RATE_PARENT, reg, shift, 0, &imx_ccm_lock);
}

/**
 * @brief 注册多路选择器，禁止框架自动改父源
 *
 * 以 CLK_SET_RATE_NO_REPARENT 标志转交 clock_register_mux，避免时钟框架
 * 在调频时自行切换父源。
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] parents 父时钟名数组
 * @param[in] num_parents 父时钟个数
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_mux(const char *name, void __iomem *reg, uint8_t shift, uint8_t width, const char **parents, int num_parents)
{
    return clock_register_mux(NULL, name, parents, num_parents, CLK_SET_RATE_NO_REPARENT, reg, shift, width, 0, &imx_ccm_lock);
}

/**
 * @brief 注册多路选择器，标志由调用者给出
 *
 * 调用者标志先与 CLK_SET_RATE_NO_REPARENT 按位或再下传，因此同样禁止框架
 * 自动改父源。
 *
 * @param[in] name 时钟名
 * @param[in] reg 父源选择位所在寄存器
 * @param[in] shift 父源选择位起始位号
 * @param[in] width 父源选择位宽
 * @param[in] parents 父时钟名数组
 * @param[in] num_parents 父时钟个数
 * @param[in] flags 传给时钟框架的标志字
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk *imx_clock_mux_flags(
    const char *name, void __iomem *reg, uint8_t shift, uint8_t width, const char **parents, int num_parents, uint64_t flags)
{
    return clock_register_mux(NULL, name, parents, num_parents, flags | CLK_SET_RATE_NO_REPARENT, reg, shift, width, 0, &imx_ccm_lock);
}

/**
 * @brief 注册固定倍频比时钟
 *
 * 以 CLK_SET_RATE_PARENT 标志转交 clock_register_fixed_factor，输出频率为
 * 父频率乘 mult 再除以 div。
 *
 * @param[in] name 时钟名
 * @param[in] parent 父时钟名
 * @param[in] mult 倍频系数
 * @param[in] div 分频系数
 * @return 时钟句柄，失败时为错误指针
 */
static inline struct clk */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









imx_clock_fixed_factor(const char *name, const char *parent, uint32_t mult, uint32_t div)
{
    return clock_register_fixed_factor(NULL, name, parent, CLK_SET_RATE_PARENT, mult, div);
}

#endif
