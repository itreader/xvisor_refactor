/**
 * @file drivers/clk/rockchip/rk618/clk-regmap.h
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
 * @file clk-regmap.h
 * @brief RK618 时钟驱动共用的 regmap 型时钟构件接口声明。
 *
 * 定义分频器、门控与多路选择器三种私有数据结构，并声明 PLL、mux、
 * divider、gate、composite 五类时钟的注册函数及其操作集；这些构件
 * 全部通过 regmap 按寄存器偏移访问 RK618 的 CRU。
 */
#ifndef __CLK_REGMAP_H__
#define __CLK_REGMAP_H__

#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

/**
 * @brief 把数值对齐到寄存器中的某一位段。
 *
 * 展开为「x 左移 l 位后与 GENMASK(h, l) 相与」的表达式，不带写使能
 * 高字掩码，只保留 h 到 l 之间的位，供一次写整寄存器的场合使用。
 * @param x 待写入的数值。
 * @param h 位段最高位号。
 * @param l 位段最低位号。
 * @return 已对齐到 h 到 l 位段的寄存器值。
 */
#define UPDATE(x, h, l)        (((x) << (l)) & GENMASK((h), (l)))
/**
 * @brief 按 Rockchip 高字写使能约定生成寄存器写值。
 *
 * 低 16 位存放「v 左移 l 位」的数据，高 16 位存放同一 h 到 l 位段的
 * 掩码。硬件只改动高字掩码选中的位，因此写寄存器前不必读改写。
 * @param v 待写入的数值。
 * @param h 位段最高位号。
 * @param l 位段最低位号。
 * @return 带写使能高字的寄存器写值。
 */
#define HIWORD_UPDATE(v, h, l) (((v) << (l)) | (GENMASK((h), (l)) << 16))

/**
 * @struct clock_regmap_divider
 * @brief regmap 型整数分频器的私有数据。
 *
 * 分频值位于 reg 寄存器从 shift 起、宽 width 的位段内，读写都经 regmap。
 * - hw：内嵌的硬件时钟句柄，注册时交给时钟框架。
 * - dev：所属设备，仅用于调试打印。
 * - regmap：CRU 寄存器映射，所有读写都经它下发。
 * - reg：分频控制寄存器偏移。
 * - shift：分频位段最低位号。
 * - width：分频位段宽度，分频值上限为 2 的 width 次方减 1。
 */
struct clock_regmap_divider {
    struct clock_hw hw;
    struct device  *dev;
    struct regmap  *regmap;
    uint32_t        reg;
    uint8_t         shift;
    uint8_t         width;
};

/**
 * @struct clock_regmap_gate
 * @brief regmap 型门控时钟的私有数据。
 *
 * 门控位位于 reg 寄存器的 shift 位：置 1 关闭时钟输出，清 0 打开。
 * - hw：内嵌的硬件时钟句柄，注册时交给时钟框架。
 * - dev：所属设备，本文件中未再使用。
 * - regmap：CRU 寄存器映射。
 * - reg：门控位所在寄存器偏移。
 * - shift：门控位位号。
 */
struct clock_regmap_gate {
    struct clock_hw hw;
    struct device  *dev;
    struct regmap  *regmap;
    uint32_t        reg;
    uint8_t         shift;
};

/**
 * @struct clock_regmap_mux
 * @brief regmap 型父时钟选择器的私有数据。
 *
 * 选择字段位于 reg 寄存器从 shift 起、宽度由注册入参给出，掩码保存在 mask。
 * - hw：内嵌的硬件时钟句柄，注册时交给时钟框架。
 * - dev：所属设备，本文件中未再使用。
 * - regmap：CRU 寄存器映射。
 * - reg：父时钟选择寄存器偏移。
 * - mask：选择字段掩码，等于 2 的宽度次方减 1。
 * - shift：选择字段最低位号。
 */
struct clock_regmap_mux {
    struct clock_hw hw;
    struct device  *dev;
    struct regmap  *regmap;
    uint32_t        reg;
    uint32_t        mask;
    uint8_t         shift;
};

/**
 * @brief 父时钟选择器操作集，get_parent 与 set_parent 直接读写 CRU 寄存器。
 */
extern const struct clock_ops clock_regmap_mux_ops;
/**
 * @brief 整数分频器操作集，提供重算频率、取整频率与设频三个回调。
 */
extern const struct clock_ops clock_regmap_divider_ops;
/**
 * @brief 门控时钟操作集，提供 prepare、unprepare 与 is_prepared 三个回调。
 */
extern const struct clock_ops clock_regmap_gate_ops;

/**
 * @brief 注册一个 regmap 型 PLL 时钟。
 *
 * 用 devm_kzalloc 分配私有数据并填充栈上的初始化结构，随后交给
 * devm_clock_register 托管；内存随设备解绑自动释放。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 父时钟名，为 NULL 表示没有父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg PLL 第一组控制寄存器的偏移。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_pll(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint64_t flags);

/**
 * @brief 注册一个 regmap 型父时钟选择器。
 *
 * 分配私有数据，按 width 算出选择字段掩码后登记操作集，再交给
 * devm_clock_register 托管。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_names 候选父时钟名数组。
 * @param num_parents 候选父时钟个数。
 * @param regmap CRU 寄存器映射。
 * @param reg 父时钟选择寄存器偏移。
 * @param shift 选择字段最低位号。
 * @param width 选择字段宽度。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_mux(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, struct regmap *regmap, uint32_t reg, uint8_t shift,
    uint8_t width, uint64_t flags);

/**
 * @brief 注册一个 regmap 型整数分频器。
 *
 * 分配私有数据并记录寄存器、移位与位宽，再交给 devm_clock_register 托管。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 父时钟名，为 NULL 表示没有父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg 分频控制寄存器偏移。
 * @param shift 分频位段最低位号。
 * @param width 分频位段宽度。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_divider(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint8_t shift, uint8_t width, uint64_t flags);

/**
 * @brief 注册一个 regmap 型门控时钟。
 *
 * 分配私有数据并记录门控位位置，再交给 devm_clock_register 托管。
 * @param dev 所属设备，同时作为托管内存的归属者。
 * @param name 时钟名。
 * @param parent_name 父时钟名，为 NULL 表示没有父时钟。
 * @param regmap CRU 寄存器映射。
 * @param reg 门控位所在寄存器偏移。
 * @param shift 门控位位号。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，分配失败返回 -ENOMEM 编码的错误指针。
 */
struct clk *devm_clock_regmap_register_gate(
    struct device *dev, const char *name, const char *parent_name, struct regmap *regmap, uint32_t reg, uint8_t shift, uint64_t flags);

/**
 * @brief 注册一个由 mux、divider、gate 组合而成的复合时钟。
 *
 * 按 num_parents、gate_reg 与 div_width 判断需要哪些构件，逐个分配后
 * 拼装操作集，最后交给 devm_clock_register 托管。
 * @param dev 所属设备，同时作为各构件托管内存的归属者。
 * @param name 时钟名。
 * @param parent_names 候选父时钟名数组。
 * @param num_parents 候选父时钟个数，大于 1 时才创建 mux。
 * @param regmap CRU 寄存器映射。
 * @param mux_reg 父时钟选择寄存器偏移。
 * @param mux_shift 选择字段最低位号。
 * @param mux_width 选择字段宽度。
 * @param div_reg 分频控制寄存器偏移。
 * @param div_shift 分频位段最低位号。
 * @param div_width 分频位段宽度，为 0 时不创建 divider。
 * @param gate_reg 门控位所在寄存器偏移，为 0 时不创建 gate。
 * @param gate_shift 门控位位号。
 * @param flags 时钟框架标志。
 * @return 成功返回时钟句柄，参数或内存不足时返回对应的错误指针。
 */
struct clk *devm_clock_regmap_register_composite(
    struct device *dev, const char *name, const char *const *parent_names, uint8_t num_parents, struct regmap *regmap, uint32_t mux_reg,
    uint8_t mux_shift, uint8_t mux_width, uint32_t div_reg, uint8_t div_shift, uint8_t div_width, uint32_t gate_reg, uint8_t gate_shift,
    uint64_t flags);

#endif
