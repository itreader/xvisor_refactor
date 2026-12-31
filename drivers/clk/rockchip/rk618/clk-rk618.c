/**
 * @file drivers/clk/rockchip/rk618/clk-rk618.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2017 Rockchip Electronics Co. Ltd.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file clk-rk618.c
 * @brief Rockchip RK618 显示桥的 CRU 时钟驱动。
 *
 * 用五张静态表分别描述两路 PLL、父时钟选择器、分频器、门控与复合时钟，
 * 探针里按表批量注册，并把句柄按枚举编号填入 onecell 查找表，最后把
 * 查找表注册成设备树时钟提供者。所有硬件访问都经 RK618 MFD 提供的 regmap。
 */
#include <linux/clk-provider.h>
#include <linux/clk.h>
#include <linux/mfd/rk618.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "clk-regmap.h"

/**
 * @brief CRU 时钟选择寄存器 0 的偏移，承载两路 LCDC 分频与两路 PLL 输入选择。
 */
#define RK618_CRU_CLKSEL0   0x0058
/**
 * @brief CRU 时钟选择寄存器 1 的偏移，承载门控位与部分复合时钟的分频、选择字段。
 */
#define RK618_CRU_CLKSEL1   0x005c
/**
 * @brief CRU 时钟选择寄存器 2 的偏移，本驱动未使用。
 */
#define RK618_CRU_CLKSEL2   0x0060
/**
 * @brief CRU 时钟选择寄存器 3 的偏移，承载多路选择与复合时钟字段。
 */
#define RK618_CRU_CLKSEL3   0x0064
/**
 * @brief PLL0 第一组控制寄存器偏移，旁路、后分频与反馈分频在此。
 */
#define RK618_CRU_PLL0_CON0 0x0068
/**
 * @brief PLL0 第二组控制寄存器偏移，整数模式、后分频、参考分频与锁定在此。
 */
#define RK618_CRU_PLL0_CON1 0x006c
/**
 * @brief PLL0 第三组控制寄存器偏移，小数部分与输出掉电位在此。
 */
#define RK618_CRU_PLL0_CON2 0x0070
/**
 * @brief PLL1 第一组控制寄存器偏移。
 */
#define RK618_CRU_PLL1_CON0 0x0074
/**
 * @brief PLL1 第二组控制寄存器偏移。
 */
#define RK618_CRU_PLL1_CON1 0x0078
/**
 * @brief PLL1 第三组控制寄存器偏移。
 */
#define RK618_CRU_PLL1_CON2 0x007c

/**
 * @struct clock_pll_data
 * @brief 一路 PLL 的静态描述。
 *
 * - id：时钟在枚举中的编号，也是查找表下标。
 * - name：注册到时钟框架的名字。
 * - parent_name：参考时钟名。
 * - reg：第一组控制寄存器偏移，其余两组由驱动加 4、加 8 得到。
 * - flags：时钟框架标志。
 */
struct clock_pll_data {
    uint32_t    id;
    const char *name;
    const char *parent_name;
    uint32_t    reg;
    uint64_t    flags;
};

/**
 * @brief 用指定字段初始化一个 PLL 描述项。
 *
 * 展开为大括号包起来的指定初始化器，只能用于 clock_pll_data 数组元素。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_name 参考时钟名。
 * @param _reg 第一组控制寄存器偏移。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define PLL(_id, _name, _parent_name, _reg, _flags)                                                                                                  \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_name = _parent_name, .reg = _reg, .flags = _flags,                                                         \
    }

/**
 * @struct clock_mux_data
 * @brief 一个父时钟选择器的静态描述。
 *
 * - id：时钟编号。
 * - name：注册到时钟框架的名字。
 * - parent_names：候选父时钟名数组。
 * - num_parents：候选父时钟个数。
 * - reg：选择寄存器偏移。
 * - shift：选择字段最低位号。
 * - width：选择字段宽度。
 * - flags：时钟框架标志。
 */
struct clock_mux_data {
    uint32_t           id;
    const char        *name;
    const char *const *parent_names;
    uint8_t            num_parents;
    uint32_t           reg;
    uint8_t            shift;
    uint8_t            width;
    uint64_t           flags;
};

/**
 * @brief 用指定字段初始化一个选择器描述项。
 *
 * 候选父时钟个数由数组长度自动算出，只能用于 clock_mux_data 数组元素。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_names 候选父时钟名数组。
 * @param _reg 选择寄存器偏移。
 * @param _shift 选择字段最低位号。
 * @param _width 选择字段宽度。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define MUX(_id, _name, _parent_names, _reg, _shift, _width, _flags)                                                                                 \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_names = _parent_names, .num_parents = ARRAY_SIZE(_parent_names), .reg = _reg, .shift = _shift,             \
        .width = _width, .flags = _flags,                                                                                                            \
    }

/**
 * @struct clock_gate_data
 * @brief 一个门控时钟的静态描述。
 *
 * - id：时钟编号。
 * - name：注册到时钟框架的名字。
 * - parent_name：父时钟名。
 * - reg：门控位所在寄存器偏移。
 * - shift：门控位位号。
 * - flags：时钟框架标志。
 */
struct clock_gate_data {
    uint32_t    id;
    const char *name;
    const char *parent_name;
    uint32_t    reg;
    uint8_t     shift;
    uint64_t    flags;
};

/**
 * @brief 用指定字段初始化一个门控描述项。
 *
 * 只能用于 clock_gate_data 数组元素。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_name 父时钟名。
 * @param _reg 门控位所在寄存器偏移。
 * @param _shift 门控位位号。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define GATE(_id, _name, _parent_name, _reg, _shift, _flags)                                                                                         \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_name = _parent_name, .reg = _reg, .shift = _shift, .flags = _flags,                                        \
    }

/**
 * @struct clock_divider_data
 * @brief 一个整数分频器的静态描述。
 *
 * - id：时钟编号。
 * - name：注册到时钟框架的名字。
 * - parent_name：父时钟名。
 * - reg：分频控制寄存器偏移。
 * - shift：分频位段最低位号。
 * - width：分频位段宽度。
 * - flags：时钟框架标志。
 */
struct clock_divider_data {
    uint32_t    id;
    const char *name;
    const char *parent_name;
    uint32_t    reg;
    uint8_t     shift;
    uint8_t     width;
    uint64_t    flags;
};

/**
 * @brief 用指定字段初始化一个分频器描述项。
 *
 * 只能用于 clock_divider_data 数组元素。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_name 父时钟名。
 * @param _reg 分频寄存器偏移。
 * @param _shift 分频位段最低位号。
 * @param _width 分频位段宽度。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define DIV(_id, _name, _parent_name, _reg, _shift, _width, _flags)                                                                                  \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_name = _parent_name, .reg = _reg, .shift = _shift, .width = _width, .flags = _flags,                       \
    }

/**
 * @struct clock_composite_data
 * @brief 一个复合时钟的静态描述。
 *
 * mux、divider、gate 三段字段各自独立，注册时由复合时钟注册函数按
 * 候选父时钟个数、分频宽度与门控寄存器偏移决定是否创建对应构件。
 * - id：时钟编号。
 * - name：注册到时钟框架的名字。
 * - parent_names：候选父时钟名数组。
 * - num_parents：候选父时钟个数。
 * - mux_reg：选择寄存器偏移。
 * - mux_shift：选择字段最低位号。
 * - mux_width：选择字段宽度。
 * - div_reg：分频寄存器偏移。
 * - div_shift：分频位段最低位号。
 * - div_width：分频位段宽度。
 * - gate_reg：门控位所在寄存器偏移。
 * - gate_shift：门控位位号。
 * - flags：时钟框架标志。
 */
struct clock_composite_data {
    uint32_t           id;
    const char        *name;
    const char *const *parent_names;
    uint8_t            num_parents;
    uint32_t           mux_reg;
    uint8_t            mux_shift;
    uint8_t            mux_width;
    uint32_t           div_reg;
    uint8_t            div_shift;
    uint8_t            div_width;
    uint32_t           gate_reg;
    uint8_t            gate_shift;
    uint64_t           flags;
};

/**
 * @brief 用指定字段初始化一个带分频的复合时钟描述项。
 *
 * 候选父时钟个数由数组长度自动算出，只能用于 clock_composite_data 数组元素。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_names 候选父时钟名数组。
 * @param _mux_reg 选择寄存器偏移。
 * @param _mux_shift 选择字段最低位号。
 * @param _mux_width 选择字段宽度。
 * @param _div_reg 分频寄存器偏移。
 * @param _div_shift 分频位段最低位号。
 * @param _div_width 分频位段宽度。
 * @param _gate_reg 门控位所在寄存器偏移。
 * @param _gate_shift 门控位位号。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define COMPOSITE(_id, _name, _parent_names, _mux_reg, _mux_shift, _mux_width, _div_reg, _div_shift, _div_width, _gate_reg, _gate_shift, _flags)     \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_names = _parent_names, .num_parents = ARRAY_SIZE(_parent_names), .mux_reg = _mux_reg,                      \
        .mux_shift = _mux_shift, .mux_width = _mux_width, .div_reg = _div_reg, .div_shift = _div_shift, .div_width = _div_width,                     \
        .gate_reg = _gate_reg, .gate_shift = _gate_shift, .flags = _flags,                                                                           \
    }

/**
 * @brief 用指定字段初始化一个无分频的复合时钟描述项。
 *
 * 分频相关字段保持 0，注册时因分频宽度为 0 而不会创建分频构件。
 * @param _id 时钟编号。
 * @param _name 时钟名。
 * @param _parent_names 候选父时钟名数组。
 * @param _mux_reg 选择寄存器偏移。
 * @param _mux_shift 选择字段最低位号。
 * @param _mux_width 选择字段宽度。
 * @param _gate_reg 门控位所在寄存器偏移。
 * @param _gate_shift 门控位位号。
 * @param _flags 时钟框架标志。
 * @return 无返回值，展开为初始化列表。
 */
#define COMPOSITE_NODIV(_id, _name, _parent_names, _mux_reg, _mux_shift, _mux_width, _gate_reg, _gate_shift, _flags)                                 \
    {                                                                                                                                                \
        .id = _id, .name = _name, .parent_names = _parent_names, .num_parents = ARRAY_SIZE(_parent_names), .mux_reg = _mux_reg,                      \
        .mux_shift = _mux_shift, .mux_width = _mux_width, .gate_reg = _gate_reg, .gate_shift = _gate_shift, .flags = _flags,                         \
    }

/**
 * @brief RK618 CRU 对外暴露的时钟编号。
 *
 * 编号从 1 开始，0 保留为无效编号，查找表登记函数据此跳过未编号的表项。
 * 编号同时用作 onecell 查找表下标，必须小于时钟总数 NR_CLKS。
 * - LCDC0_CLK：LCDC0 像素时钟分频器。
 * - LCDC1_CLK：LCDC1 像素时钟分频器。
 * - VIF_PLLIN_CLK：vif PLL 的输入选择器。
 * - SCALER_PLLIN_CLK：scaler PLL 的输入选择器。
 * - VIF_PLL_CLK：vif 侧 PLL。
 * - SCALER_PLL_CLK：scaler 侧 PLL。
 * - VIF0_CLK：vif0 时钟选择器。
 * - VIF1_CLK：vif1 时钟选择器。
 * - SCALER_IN_CLK：scaler 输入源选择器。
 * - SCALER_CLK：scaler 复合时钟。
 * - DITHER_CLK：dither 时钟选择器。
 * - HDMI_CLK：HDMI 复合时钟。
 * - MIPI_CLK：MIPI 输出门控。
 * - LVDS_CLK：LVDS 输出门控。
 * - LVTTL_CLK：LVTTL 输出门控。
 * - RGB_CLK：RGB 输出门控。
 * - VIF0_PRE_CLK：vif0 预分频复合时钟。
 * - VIF1_PRE_CLK：vif1 预分频复合时钟。
 * - CODEC_CLK：codec 复合时钟。
 * - NR_CLKS：时钟编号总数，同时是查找表长度。
 */
enum {
    LCDC0_CLK = 1,
    LCDC1_CLK,
    VIF_PLLIN_CLK,
    SCALER_PLLIN_CLK,
    VIF_PLL_CLK,
    SCALER_PLL_CLK,
    VIF0_CLK,
    VIF1_CLK,
    SCALER_IN_CLK,
    SCALER_CLK,
    DITHER_CLK,
    HDMI_CLK,
    MIPI_CLK,
    LVDS_CLK,
    LVTTL_CLK,
    RGB_CLK,
    VIF0_PRE_CLK,
    VIF1_PRE_CLK,
    CODEC_CLK,
    NR_CLKS,
};

/**
 * @struct rk618_cru
 * @brief RK618 CRU 驱动的实例数据。
 *
 * - dev：本 CRU 平台设备。
 * - parent：父 MFD 设备，提供寄存器映射。
 * - regmap：从父设备取得的 RK618 寄存器映射。
 * - clock_data：onecell 查找表，clks 指向探针分配的句柄数组，
 *   clock_num 固定为时钟总数。
 */
struct rk618_cru {
    struct device *dev;
    struct rk618  *parent;
    struct regmap *regmap;

    struct clock_onecell_data clock_data;
};

/**
 * @brief 外部参考时钟名缓冲区。
 *
 * 初始为 dummy，探针取到 clkin 后把真实名字复制进来，供 mux 的父时钟
 * 名数组引用；长度 16，超长名字会被截断。
 */
static char clkin_name[16]       = "dummy";
/**
 * @brief LCDC0 像素时钟名缓冲区。
 *
 * 探针取到可选时钟 lcdc0_dclkp 后写入真实名字；取不到时保持 dummy。
 */
static char lcdc0_dclkp_name[16] = "dummy";
/**
 * @brief LCDC1 像素时钟名缓冲区。
 *
 * 探针取到可选时钟 lcdc1_dclkp 后写入真实名字；取不到时保持 dummy。
 */
static char lcdc1_dclkp_name[16] = "dummy";

/**
 * @brief 声明一个常量字符串指针数组，用于候选父时钟名列表。
 *
 * 展开后是不带长度的静态常量数组，长度由后面的大括号初始化列表决定。
 * @param x 数组名。
 * @return 无返回值，展开为数组定义的开头部分，必须紧跟初始化列表。
 */
#define PNAME(x) static const char *const x[]

/**
 * @brief 两路 PLL 的输入选择：LCD0 像素时钟、LCD1 像素时钟或外部参考时钟。
 */
PNAME(mux_pll_in_p)  = {"lcdc0_clock", "lcdc1_clock", clkin_name};
/**
 * @brief 两路 PLL 输出之间的选择，供 scaler 与 vif 复合时钟使用。
 */
PNAME(mux_pll_src_p) = {
    "vif_pll_clock",
    "scaler_pll_clock",
};
/**
 * @brief scaler 输入源选择：vif0 或 vif1 时钟。
 */
PNAME(mux_scaler_in_src_p)                            = {"vif0_clock", "vif1_clock"};
/**
 * @brief HDMI 时钟源选择：vif1、scaler 或 vif0。
 */
PNAME(mux_hdmi_src_p)                                 = {"vif1_clock", "scaler_clock", "vif0_clock"};
/**
 * @brief dither 时钟源选择：vif0 或 scaler。
 */
PNAME(mux_dither_src_p)                               = {"vif0_clock", "scaler_clock"};
/**
 * @brief vif0 时钟源选择：vif0 预分频时钟或 LCDC0 像素时钟。
 */
PNAME(mux_vif0_src_p)                                 = {"vif0_pre_clock", lcdc0_dclkp_name};
/**
 * @brief vif1 时钟源选择：vif1 预分频时钟或 LCDC1 像素时钟。
 */
PNAME(mux_vif1_src_p)                                 = {"vif1_pre_clock", lcdc1_dclkp_name};
/**
 * @brief codec 时钟源选择：两路 PLL 或外部参考时钟。
 */
PNAME(mux_codec_src_p)                                = {"vif_pll_clock", "scaler_pll_clock", clkin_name};

/**
 * @brief 两路 PLL 的静态表：一路给双沿采样的输入逻辑，一路给 scaler。
 */
static const struct clock_pll_data rk618_clock_plls[] = {
    PLL(VIF_PLL_CLK, "vif_pll_clock", "vif_pllin_clock", RK618_CRU_PLL0_CON0, 0),
    PLL(SCALER_PLL_CLK, "scaler_pll_clock", "scaler_pllin_clock", RK618_CRU_PLL1_CON0, 0),
};

/**
 * @brief 父时钟选择器静态表，覆盖两路 PLL 输入、scaler 输入、dither 与 vif 源选择。
 */
static const struct clock_mux_data rk618_clock_muxes[] = {
    MUX(VIF_PLLIN_CLK, "vif_pllin_clock", mux_pll_in_p, RK618_CRU_CLKSEL0, 6, 2, 0),
    MUX(SCALER_PLLIN_CLK, "scaler_pllin_clock", mux_pll_in_p, RK618_CRU_CLKSEL0, 8, 2, 0),
    MUX(SCALER_IN_CLK, "scaler_in_clock", mux_scaler_in_src_p, RK618_CRU_CLKSEL3, 15, 1, 0),
    MUX(DITHER_CLK, "dither_clock", mux_dither_src_p, RK618_CRU_CLKSEL3, 14, 1, 0),
    MUX(VIF0_CLK, "vif0_clock", mux_vif0_src_p, RK618_CRU_CLKSEL3, 1, 1, CLK_SET_RATE_PARENT | CLK_SET_RATE_NO_REPARENT),
    MUX(VIF1_CLK, "vif1_clock", mux_vif1_src_p, RK618_CRU_CLKSEL3, 7, 1, CLK_SET_RATE_PARENT | CLK_SET_RATE_NO_REPARENT),
};

/**
 * @brief 分频器静态表，两路 LCDC 像素时钟各有 3 位分频字段。
 */
static const struct clock_divider_data rk618_clock_dividers[] = {
    DIV(LCDC0_CLK, "lcdc0_clock", lcdc0_dclkp_name, RK618_CRU_CLKSEL0, 0, 3, 0),
    DIV(LCDC1_CLK, "lcdc1_clock", lcdc1_dclkp_name, RK618_CRU_CLKSEL0, 3, 3, 0),
};

/**
 * @brief 门控静态表，MIPI、LVDS、LVTTL 与 RGB 四路输出时钟。
 */
static const struct clock_gate_data rk618_clock_gates[] = {
    GATE(MIPI_CLK, "mipi_clock", "dither_clock", RK618_CRU_CLKSEL1, 10, 0),
    GATE(LVDS_CLK, "lvds_clock", "dither_clock", RK618_CRU_CLKSEL1, 9, CLK_IGNORE_UNUSED),
    GATE(LVTTL_CLK, "lvttl_clock", "dither_clock", RK618_CRU_CLKSEL1, 12, 0),
    GATE(RGB_CLK, "rgb_clock", "dither_clock", RK618_CRU_CLKSEL1, 11, 0),
};

/**
 * @brief 复合时钟静态表，scaler、HDMI、两路 vif 预分频与 codec。
 */
static const struct clock_composite_data rk618_clock_composites[] = {
    COMPOSITE(
        SCALER_CLK, "scaler_clock", mux_pll_src_p, RK618_CRU_CLKSEL1, 3, 1, RK618_CRU_CLKSEL1, 5, 3, RK618_CRU_CLKSEL1, 4,
        CLK_SET_RATE_PARENT | CLK_SET_RATE_NO_REPARENT),
    COMPOSITE_NODIV(HDMI_CLK, "hdmi_clock", mux_hdmi_src_p, RK618_CRU_CLKSEL3, 12, 2, RK618_CRU_CLKSEL1, 8, 0),
    COMPOSITE(
        VIF0_PRE_CLK, "vif0_pre_clock", mux_pll_src_p, RK618_CRU_CLKSEL3, 0, 1, RK618_CRU_CLKSEL3, 3, 3, RK618_CRU_CLKSEL3, 2,
        CLK_SET_RATE_PARENT | CLK_SET_RATE_NO_REPARENT),
    COMPOSITE(
        VIF1_PRE_CLK, "vif1_pre_clock", mux_pll_src_p, RK618_CRU_CLKSEL3, 6, 1, RK618_CRU_CLKSEL3, 9, 3, RK618_CRU_CLKSEL3, 8,
        CLK_SET_RATE_PARENT | CLK_SET_RATE_NO_REPARENT),
    COMPOSITE_NODIV(CODEC_CLK, "codec_clock", mux_codec_src_p, RK618_CRU_CLKSEL1, 0, 2, RK618_CRU_CLKSEL1, 2, 0),
};

/**
 * @brief 把已注册时钟登记到 onecell 查找表。
 *
 * 只有查找表指针非空且编号非 0 时才写入，编号 0 视为无效编号而跳过。
 * @param cru CRU 实例数据。
 * @param clk 已注册的时钟句柄。
 * @param id 时钟编号，即查找表下标。
 */
static void rk618_clock_add_lookup(struct rk618_cru *cru, struct clk *clk, uint32_t id)
{
    if (cru->clock_data.clks && id) {
        cru->clock_data.clks[id] = clk;
    }
}

/**
 * @brief 按静态表批量注册父时钟选择器。
 *
 * 逐项调用 regmap 型选择器注册函数，失败只打印时钟名并继续下一项，
 * 成功则把句柄登记到查找表。
 * @param cru CRU 实例数据。
 */
static void rk618_clock_register_muxes(struct rk618_cru *cru)
{
    struct clk *clk;
    int         i;

    for (i = 0; i < ARRAY_SIZE(rk618_clock_muxes); i++) {
        const struct clock_mux_data *data = &rk618_clock_muxes[i];

        clk                               = devm_clock_regmap_register_mux(
            cru->dev, data->name, data->parent_names, data->num_parents, cru->regmap, data->reg, data->shift, data->width, data->flags);

        if (IS_ERR(clk)) {
            dev_err(cru->dev, "failed to register clock %s\n", data->name);
            continue;
        }

        rk618_clock_add_lookup(cru, clk, data->id);
    }
}

/**
 * @brief 按静态表批量注册整数分频器。
 *
 * 逐项调用 regmap 型分频器注册函数，失败只打印时钟名并继续，成功则
 * 登记到查找表。
 * @param cru CRU 实例数据。
 */
static void rk618_clock_register_dividers(struct rk618_cru *cru)
{
    struct clk *clk;
    int         i;

    for (i = 0; i < ARRAY_SIZE(rk618_clock_dividers); i++) {
        const struct clock_divider_data *data = &rk618_clock_dividers[i];

        clk                                   = devm_clock_regmap_register_divider(
            cru->dev, data->name, data->parent_name, cru->regmap, data->reg, data->shift, data->width, data->flags);

        if (IS_ERR(clk)) {
            dev_err(cru->dev, "failed to register clock %s\n", data->name);
            continue;
        }

        rk618_clock_add_lookup(cru, clk, data->id);
    }
}

/**
 * @brief 按静态表批量注册门控时钟。
 *
 * 逐项调用 regmap 型门控注册函数，失败只打印时钟名并继续，成功则
 * 登记到查找表。
 * @param cru CRU 实例数据。
 */
static void rk618_clock_register_gates(struct rk618_cru *cru)
{
    struct clk *clk;
    int         i;

    for (i = 0; i < ARRAY_SIZE(rk618_clock_gates); i++) {
        const struct clock_gate_data *data = &rk618_clock_gates[i];

        clk = devm_clock_regmap_register_gate(cru->dev, data->name, data->parent_name, cru->regmap, data->reg, data->shift, data->flags);

        if (IS_ERR(clk)) {
            dev_err(cru->dev, "failed to register clock %s\n", data->name);
            continue;
        }

        rk618_clock_add_lookup(cru, clk, data->id);
    }
}

/**
 * @brief 按静态表批量注册复合时钟。
 *
 * 逐项把 mux、divider、gate 三段描述原样传给复合时钟注册函数，失败只
 * 打印时钟名并继续，成功则登记到查找表。
 * @param cru CRU 实例数据。
 */
static void rk618_clock_register_composites(struct rk618_cru *cru)
{
    struct clk *clk;
    int         i;

    for (i = 0; i < ARRAY_SIZE(rk618_clock_composites); i++) {
        const struct clock_composite_data *data = &rk618_clock_composites[i];

        clk                                     = devm_clock_regmap_register_composite(
            cru->dev, data->name, data->parent_names, data->num_parents, cru->regmap, data->mux_reg, data->mux_shift, data->mux_width, data->div_reg,
            data->div_shift, data->div_width, data->gate_reg, data->gate_shift, data->flags);

        if (IS_ERR(clk)) {
            dev_err(cru->dev, "failed to register clock %s\n", data->name);
            continue;
        }

        rk618_clock_add_lookup(cru, clk, data->id);
    }
}

/**
 * @brief 按静态表批量注册 PLL。
 *
 * 逐项调用 regmap 型 PLL 注册函数，失败只打印时钟名并继续，成功则
 * 登记到查找表。
 * @param cru CRU 实例数据。
 */
static void rk618_clock_register_plls(struct rk618_cru *cru)
{
    struct clk *clk;
    int         i;

    for (i = 0; i < ARRAY_SIZE(rk618_clock_plls); i++) {
        const struct clock_pll_data *data = &rk618_clock_plls[i];

        clk = devm_clock_regmap_register_pll(cru->dev, data->name, data->parent_name, cru->regmap, data->reg, data->flags);

        if (IS_ERR(clk)) {
            dev_err(cru->dev, "failed to register clock %s\n", data->name);
            continue;
        }

        rk618_clock_add_lookup(cru, clk, data->id);
    }
}

/**
 * @brief CRU 平台设备探针。
 *
 * 先确认设备树节点可用，再分配实例数据与时钟查找表，把查找表各项预填为
 * 表示不存在的错误指针，记录父 MFD 设备的 regmap 并设置驱动数据。随后取
 * 参考时钟 clkin 的名字写入全局缓冲区；两个 LCDC 像素时钟是可选输入，
 * 返回 -ENOENT 时按缺省处理，其它错误立即上报。最后依次注册 PLL、选择器、
 * 分频器、门控与复合时钟，并把查找表注册为 onecell 时钟提供者，各时钟的
 * 注册失败不会中断探针。
 * @param pdev CRU 平台设备。
 * @return 成功返回提供者注册结果 0，节点不可用返回 -ENODEV，内存不足
 * 返回 -ENOMEM，取时钟失败返回对应错误码。
 */
static int rk618_cru_probe(struct platform_device *pdev)
{
    struct rk618     *rk618 = dev_get_drvdata(pdev->dev.parent);
    struct device    *dev   = &pdev->dev;
    struct rk618_cru *cru;
    struct clk      **clock_table;
    const char       *parent_name;
    struct clk       *clk;
    int               ret, i;

    if (!of_device_is_available(dev->of_node)) {
        return -ENODEV;
    }

    cru = devm_kzalloc(dev, sizeof(*cru), GFP_KERNEL);

    if (!cru) {
        return -ENOMEM;
    }

    clock_table = devm_kcalloc(dev, NR_CLKS, sizeof(struct clk *), GFP_KERNEL);

    if (!clock_table) {
        return -ENOMEM;
    }

    for (i = 0; i < NR_CLKS; i++) {
        clock_table[i] = ERR_PTR(-ENOENT);
    }

    cru->dev                  = dev;
    cru->parent               = rk618;
    cru->regmap               = rk618->regmap;
    cru->clock_data.clks      = clock_table;
    cru->clock_data.clock_num = NR_CLKS;
    platform_set_drvdata(pdev, cru);

    clk = devm_clock_get(dev, "clkin");

    if (IS_ERR(clk)) {
        ret = PTR_ERR(clk);
        dev_err(dev, "failed to get clkin: %d\n", ret);
        return ret;
    }

    strlcpy(clkin_name, __clock_get_name(clk), sizeof(clkin_name));

    clk = devm_clock_get(dev, "lcdc0_dclkp");

    if (IS_ERR(clk)) {
        if (PTR_ERR(clk) != -ENOENT) {
            ret = PTR_ERR(clk);
            dev_err(dev, "failed to get lcdc0_dclkp: %d\n", ret);
            return ret;
        }

        clk = NULL;
    }

    parent_name = __clock_get_name(clk);

    if (parent_name) {
        strlcpy(lcdc0_dclkp_name, parent_name, sizeof(lcdc0_dclkp_name));
    }

    clk = devm_clock_get(dev, "lcdc1_dclkp");

    if (IS_ERR(clk)) {
        if (PTR_ERR(clk) != -ENOENT) {
            ret = PTR_ERR(clk);
            dev_err(dev, "failed to get lcdc1_dclkp: %d\n", ret);
            return ret;
        }

        clk = NULL;
    }

    parent_name = __clock_get_name(clk);

    if (parent_name) {
        strlcpy(lcdc1_dclkp_name, parent_name, sizeof(lcdc1_dclkp_name));
    }

    rk618_clock_register_plls(cru);
    rk618_clock_register_muxes(cru);
    rk618_clock_register_dividers(cru);
    rk618_clock_register_gates(cru);
    rk618_clock_register_composites(cru);

    return of_clock_add_provider(dev->of_node, of_clock_src_onecell_get, &cru->clock_data);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static int rk618_cru_remove(struct platform_device *pdev)
{
    of_clock_del_provider(pdev->dev.of_node);

    return 0;
}

static const struct of_device_id rk618_cru_of_match[] = {
    {
     .compatible = "rockchip,rk618-cru",
     },
    {},
};
MODULE_DEVICE_TABLE(of, rk618_cru_of_match);

static struct platform_driver rk618_cru_driver = {
    .driver =
        {
                 .name           = "rk618-cru",
                 .of_match_table = of_match_ptr(rk618_cru_of_match),
                 },
    .probe  = rk618_cru_probe,
    .remove = rk618_cru_remove,
};
module_platform_driver(rk618_cru_driver);

MODULE_AUTHOR("Wyon Bi <bivvy.bi@rock-chips.com>");
MODULE_DESCRIPTION("Rockchip rk618 CRU driver");
MODULE_LICENSE("GPL v2");
