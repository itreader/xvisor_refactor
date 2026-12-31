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
 * @file regmap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 寄存器映射（regmap）框架的核心实现。
 *
 * The source has been largely adapted from Linux
 * drivers/base/regmap.c
 *
 * Register map access API
 *
 * Copyright 2011 Wolfson Microelectronics plc
 *
 * Author: Mark Brown <broonie@opensource.wolfsonmicro.com>
 *
 * The original code is licensed under the GPL.
 */

#include <libs/log2.h>
#include <libs/mathlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include "regmap_internal.h"

static int _regmap_update_bits(struct regmap *map, uint32_t reg, uint32_t mask, uint32_t val, bool *change, bool force_write);

static int _regmap_bus_reg_read(void *context, uint32_t reg, uint32_t *val);
static int _regmap_bus_read(void *context, uint32_t reg, uint32_t *val);
static int _regmap_bus_formatted_write(void *context, uint32_t reg, uint32_t val);
static int _regmap_bus_reg_write(void *context, uint32_t reg, uint32_t val);
static int _regmap_bus_raw_write(void *context, uint32_t reg, uint32_t val);

/**
 * @brief 判断寄存器地址是否落入任一给定范围
 *
 * @details 遍历 ranges 数组并逐个调用 regmap_reg_in_range()，一旦命中
 *          立即返回 true；ranges 为空或 nranges 为 0 时返回 false。
 *
 * @param[in] reg 待检查的寄存器地址
 * @param[in] ranges 寄存器范围数组
 * @param[in] nranges 范围数组元素个数
 *
 * @return true 表示 reg 位于某个范围内；false 表示不在任何范围内
 */

bool regmap_reg_in_ranges(uint32_t reg, const struct regmap_range *ranges, uint32_t nranges)
{
    const struct regmap_range *r;
    int                        i;

    for (i = 0, r = ranges; i < nranges; i++, r++) {
        if (regmap_reg_in_range(reg, r)) {
            return true;
        }
    }

    return false;
}

VMM_ERR_XPORT_SYMBOL(regmap_reg_in_ranges);

/**
 * @brief 依据访问范围表判断寄存器是否可访问
 *
 * @details 先检查 no_ranges，命中即拒绝；若 n_yes_ranges 为 0，表示
 *          未限定允许范围，直接放行；否则要求命中 yes_ranges。
 *          参数 map 当前未参与判断。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 待检查的寄存器地址
 * @param[in] table 访问范围表
 *
 * @return true 表示允许访问；false 表示禁止访问
 */

bool regmap_check_range_table(struct regmap *map, uint32_t reg, const struct regmap_access_table *table)
{
    /* Check "no ranges" first */
    if (regmap_reg_in_ranges(reg, table->no_ranges, table->n_no_ranges)) {
        return false;
    }

    /* In case zero "yes ranges" are supplied, any reg is OK */
    if (!table->n_yes_ranges) {
        return true;
    }

    return regmap_reg_in_ranges(reg, table->yes_ranges, table->n_yes_ranges);
}

VMM_ERR_XPORT_SYMBOL(regmap_check_range_table);

/**
 * @brief 判断寄存器是否允许写
 *
 * @details 依次检查 max_register 上界、writeable_reg 回调、wr_table
 *          范围表；以上均未配置时默认允许写。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 *
 * @return true 表示可写；false 表示不可写
 */

bool regmap_writeable(struct regmap *map, uint32_t reg)
{
    if (map->max_register && reg > map->max_register) {
        return false;
    }

    if (map->writeable_reg) {
        return map->writeable_reg(map->dev, reg);
    }

    if (map->wr_table) {
        return regmap_check_range_table(map, reg, map->wr_table);
    }

    return true;
}

/**
 * @brief 判断寄存器是否允许读
 *
 * @details 未设置 reg_read 时直接不可读；随后检查 max_register 上界；
 *          使用紧凑写格式（format_write）的映射不可读；再依次尝试
 *          readable_reg 回调与 rd_table 范围表，均未配置时默认可读。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 *
 * @return true 表示可读；false 表示不可读
 */

bool regmap_readable(struct regmap *map, uint32_t reg)
{
    if (!map->reg_read) {
        return false;
    }

    if (map->max_register && reg > map->max_register) {
        return false;
    }

    if (map->format.format_write) {
        return false;
    }

    if (map->readable_reg) {
        return map->readable_reg(map->dev, reg);
    }

    if (map->rd_table) {
        return regmap_check_range_table(map, reg, map->rd_table);
    }

    return true;
}

/**
 * @brief 判断寄存器是否为易失（volatile）寄存器
 *
 * @details 非紧凑写格式且寄存器不可读时返回 false；否则优先使用
 *          volatile_reg 回调，其次 volatile_table 范围表，均未配置
 *          时默认视为易失。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 *
 * @return true 表示易失；false 表示非易失
 */

bool regmap_volatile(struct regmap *map, uint32_t reg)
{
    if (!map->format.format_write && !regmap_readable(map, reg)) {
        return false;
    }

    if (map->volatile_reg) {
        return map->volatile_reg(map->dev, reg);
    }

    if (map->volatile_table) {
        return regmap_check_range_table(map, reg, map->volatile_table);
    }

    return true;
}

/**
 * @brief 判断寄存器是否为 precious 寄存器
 *
 * @details 不可读的寄存器一律返回 false；随后优先使用 precious_reg
 *          回调，其次 precious_table 范围表，均未配置时默认 false。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 *
 * @return true 表示 precious；false 表示非 precious
 */

bool regmap_precious(struct regmap *map, uint32_t reg)
{
    if (!regmap_readable(map, reg)) {
        return false;
    }

    if (map->precious_reg) {
        return map->precious_reg(map->dev, reg);
    }

    if (map->precious_table) {
        return regmap_check_range_table(map, reg, map->precious_table);
    }

    return false;
}

/**
 * @brief 判断从 reg 开始的连续 num 个寄存器是否全部易失
 *
 * @details 逐个调用 regmap_volatile()，任一寄存器非易失即返回 false；
 *          地址按加 1 递增，不使用 reg_stride；num 为 0 时返回 true。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[in] num 连续寄存器数量
 *
 * @return true 表示全部易失；false 表示存在非易失寄存器
 */

static bool regmap_volatile_range(struct regmap *map, uint32_t reg, size_t num)
{
    uint32_t i;

    for (i = 0; i < num; i++) {
        if (!regmap_volatile(map, reg + i)) {
            return false;
        }
    }

    return true;
}

/**
 * @brief 以 2 位寄存器 + 6 位值的紧凑格式写入工作缓冲区
 *
 * @details 将 (reg << 6) | val 存入 work_buf 的第 1 个字节。
 *
 * @param[in] map 寄存器映射，提供 work_buf
 * @param[in] reg 寄存器地址（低 2 位有效）
 * @param[in] val 寄存器值（低 6 位有效）
 */

static void regmap_format_2_6_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    uint8_t *out = map->work_buf;

    *out         = (reg << 6) | val;
}

/**
 * @brief 以 4 位寄存器 + 12 位值的紧凑格式写入工作缓冲区
 *
 * @details 将 (reg << 12) | val 转为大端 16 位后写入 work_buf。
 *
 * @param[in] map 寄存器映射，提供 work_buf
 * @param[in] reg 寄存器地址（低 4 位有效）
 * @param[in] val 寄存器值（低 12 位有效）
 */

static void regmap_format_4_12_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    uint16_t *out = map->work_buf;
    *out          = vmm_cpu_to_be16((reg << 12) | val);
}

/**
 * @brief 以 7 位寄存器 + 9 位值的紧凑格式写入工作缓冲区
 *
 * @details 将 (reg << 9) | val 转为大端 16 位后写入 work_buf。
 *
 * @param[in] map 寄存器映射，提供 work_buf
 * @param[in] reg 寄存器地址（低 7 位有效）
 * @param[in] val 寄存器值（低 9 位有效）
 */

static void regmap_format_7_9_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    uint16_t *out = map->work_buf;
    *out          = vmm_cpu_to_be16((reg << 9) | val);
}

/**
 * @brief 以 10 位寄存器 + 14 位值的紧凑格式写入工作缓冲区
 *
 * @details 打包为 3 字节大端序列：out[0] = reg >> 2，
 *          out[1] = (val >> 8) | (reg << 6)，out[2] = val。
 *
 * @param[in] map 寄存器映射，提供 work_buf
 * @param[in] reg 寄存器地址（低 10 位有效）
 * @param[in] val 寄存器值（低 14 位有效）
 */

static void regmap_format_10_14_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    uint8_t *out = map->work_buf;

    out[2]       = val;
    out[1]       = (val >> 8) | (reg << 6);
    out[0]       = reg >> 2;
}

/**
 * @brief 以 8 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位后写入缓冲区的第 1 个字节。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数（用于跨字节对齐）
 */

static void regmap_format_8(void *buf, uint32_t val, uint32_t shift)
{
    uint8_t *b = buf;

    b[0]       = val << shift;
}

/**
 * @brief 以大端 16 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位并转换为大端后写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_16_be(void *buf, uint32_t val, uint32_t shift)
{
    uint16_t *b = buf;

    b[0]        = vmm_cpu_to_be16(val << shift);
}

/**
 * @brief 以小端 16 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位并转换为小端后写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_16_le(void *buf, uint32_t val, uint32_t shift)
{
    uint16_t *b = buf;

    b[0]        = vmm_cpu_to_le16(val << shift);
}

/**
 * @brief 以本机字节序的 16 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位后按 CPU 本机字节序直接写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_16_native(void *buf, uint32_t val, uint32_t shift)
{
    *(uint16_t *)buf = val << shift;
}

/**
 * @brief 以大端 24 位宽度格式化寄存器值
 *
 * @details 先将 val 左移 shift 位，再按大端写入 3 个字节，
 *          b[0] 为最高字节、b[2] 为最低字节。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_24(void *buf, uint32_t val, uint32_t shift)
{
    uint8_t *b = buf;

    val <<= shift;

    b[0] = val >> 16;
    b[1] = val >> 8;
    b[2] = val;
}

/**
 * @brief 以大端 32 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位并转换为大端后写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_32_be(void *buf, uint32_t val, uint32_t shift)
{
    uint32_t *b = buf;

    b[0]        = vmm_cpu_to_be32(val << shift);
}

/**
 * @brief 以小端 32 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位并转换为小端后写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_32_le(void *buf, uint32_t val, uint32_t shift)
{
    uint32_t *b = buf;

    b[0]        = vmm_cpu_to_le32(val << shift);
}

/**
 * @brief 以本机字节序的 32 位宽度格式化寄存器值
 *
 * @details 将 val 左移 shift 位后按 CPU 本机字节序直接写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值
 * @param[in] shift 左移位数
 */

static void regmap_format_32_native(void *buf, uint32_t val, uint32_t shift)
{
    *(uint32_t *)buf = val << shift;
}

#ifdef CONFIG_64BIT
/**
 * @brief 以大端 64 位宽度格式化寄存器值（仅 CONFIG_64BIT）
 *
 * @details 先将 32 位的 val 零扩展为 64 位，左移 shift 位后转换为
 *          大端写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值（高 32 位为 0）
 * @param[in] shift 左移位数
 */

static void regmap_format_64_be(void *buf, uint32_t val, uint32_t shift)
{
    uint64_t *b = buf;

    b[0]        = vmm_cpu_to_be64((uint64_t)val << shift);
}

/**
 * @brief 以小端 64 位宽度格式化寄存器值（仅 CONFIG_64BIT）
 *
 * @details 先将 32 位的 val 零扩展为 64 位，左移 shift 位后转换为
 *          小端写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值（高 32 位为 0）
 * @param[in] shift 左移位数
 */

static void regmap_format_64_le(void *buf, uint32_t val, uint32_t shift)
{
    uint64_t *b = buf;

    b[0]        = vmm_cpu_to_le64((uint64_t)val << shift);
}

/**
 * @brief 以本机字节序的 64 位宽度格式化寄存器值（仅 CONFIG_64BIT）
 *
 * @details 将 32 位的 val 零扩展为 64 位，左移 shift 位后按 CPU 本机
 *          字节序直接写入缓冲区。
 *
 * @param[out] buf 目标缓冲区
 * @param[in] val 待写入的值（高 32 位为 0）
 * @param[in] shift 左移位数
 */

static void regmap_format_64_native(void *buf, uint32_t val, uint32_t shift)
{
    *(uint64_t *)buf = (uint64_t)val << shift;
}
#endif

/**
 * @brief 从缓冲区解析 8 位寄存器值时使用的空回调
 *
 * @details 8 位值就地存放，既不需要大小端转换，也没有后处理步骤。
 *
 * @param[in,out] buf 寄存器值缓冲区，未使用
 */
static void regmap_parse_inplace_noop(void *buf) {}

/**
 * @brief 从缓冲区解析 8 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 缓冲区第 1 个字节的值
 */

static uint32_t regmap_parse_8(const void *buf)
{
    const uint8_t *b = buf;

    return b[0];
}

/**
 * @brief 从缓冲区解析大端 16 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 转换为 CPU 字节序后的 16 位值
 */

static uint32_t regmap_parse_16_be(const void *buf)
{
    const uint16_t *b = buf;

    return vmm_be16_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区解析小端 16 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 转换为 CPU 字节序后的 16 位值
 */

static uint32_t regmap_parse_16_le(const void *buf)
{
    const uint16_t *b = buf;

    return vmm_le16_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的大端 16 位值为 CPU 字节序
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_16_be_inplace(void *buf)
{
    uint16_t *b = buf;

    b[0]        = vmm_be16_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的小端 16 位值为 CPU 字节序
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_16_le_inplace(void *buf)
{
    uint16_t *b = buf;

    b[0]        = vmm_le16_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区按本机字节序解析 16 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析出的 16 位值（零扩展为 uint32_t）
 */

static uint32_t regmap_parse_16_native(const void *buf)
{
    return *(uint16_t *)buf;
}

/**
 * @brief 从缓冲区解析大端 24 位寄存器值
 *
 * @details 按 b[2] 为最低字节、b[0] 为最高字节组合成 24 位值。
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析出的 24 位值
 */

static uint32_t regmap_parse_24(const void *buf)
{
    const uint8_t *b   = buf;
    uint32_t       ret = b[2];
    ret |= ((uint32_t)b[1]) << 8;
    ret |= ((uint32_t)b[0]) << 16;

    return ret;
}

/**
 * @brief 从缓冲区解析大端 32 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 转换为 CPU 字节序后的 32 位值
 */

static uint32_t regmap_parse_32_be(const void *buf)
{
    const uint32_t *b = buf;

    return vmm_be32_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区解析小端 32 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 转换为 CPU 字节序后的 32 位值
 */

static uint32_t regmap_parse_32_le(const void *buf)
{
    const uint32_t *b = buf;

    return vmm_le32_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的大端 32 位值为 CPU 字节序
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_32_be_inplace(void *buf)
{
    uint32_t *b = buf;

    b[0]        = vmm_be32_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的小端 32 位值为 CPU 字节序
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_32_le_inplace(void *buf)
{
    uint32_t *b = buf;

    b[0]        = vmm_le32_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区按本机字节序解析 32 位寄存器值
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析出的 32 位值
 */

static uint32_t regmap_parse_32_native(const void *buf)
{
    return *(uint32_t *)buf;
}

#ifdef CONFIG_64BIT
/**
 * @brief 从缓冲区解析大端 64 位数据（仅 CONFIG_64BIT）
 *
 * @details 按大端读取 64 位并转换为 CPU 字节序；由于返回类型为
 *          uint32_t，结果仅保留低 32 位。
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析结果的低 32 位
 */

static uint32_t regmap_parse_64_be(const void *buf)
{
    const uint64_t *b = buf;

    return vmm_be64_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区解析小端 64 位数据（仅 CONFIG_64BIT）
 *
 * @details 按小端读取 64 位并转换为 CPU 字节序；由于返回类型为
 *          uint32_t，结果仅保留低 32 位。
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析结果的低 32 位
 */

static uint32_t regmap_parse_64_le(const void *buf)
{
    const uint64_t *b = buf;

    return vmm_le64_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的大端 64 位值为 CPU 字节序（仅 CONFIG_64BIT）
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_64_be_inplace(void *buf)
{
    uint64_t *b = buf;

    b[0]        = vmm_be64_to_cpu(b[0]);
}

/**
 * @brief 就地转换缓冲区中的小端 64 位值为 CPU 字节序（仅 CONFIG_64BIT）
 *
 * @param[in,out] buf 待转换的缓冲区，转换结果写回原位置
 */

static void regmap_parse_64_le_inplace(void *buf)
{
    uint64_t *b = buf;

    b[0]        = vmm_le64_to_cpu(b[0]);
}

/**
 * @brief 从缓冲区按本机字节序解析 64 位数据（仅 CONFIG_64BIT）
 *
 * @details 读取 64 位值后仅保留低 32 位返回。
 *
 * @param[in] buf 保存原始数据的缓冲区
 *
 * @return 解析结果的低 32 位
 */

static uint32_t regmap_parse_64_native(const void *buf)
{
    return *(uint64_t *)buf;
}
#endif

/**
 * @brief 使用互斥锁锁定寄存器映射
 *
 * @param[in] __map 指向 struct regmap 的锁上下文
 */

static void regmap_lock_mutex(void *__map)
{
    struct regmap *map = __map;
    vmm_mutex_lock(&map->mutex);
}

/**
 * @brief 释放寄存器映射的互斥锁
 *
 * @param[in] __map 指向 struct regmap 的锁上下文
 */

static void regmap_unlock_mutex(void *__map)
{
    struct regmap *map = __map;
    vmm_mutex_unlock(&map->mutex);
}

/**
 * @brief 使用自旋锁锁定寄存器映射并关闭本地中断
 *
 * @details 调用 vmm_spin_lock_irq_save() 获取自旋锁，并把中断状态
 *          保存到 map->spinlock_flags，供解锁时恢复。由于中断状态保存在
 *          映射结构内，同一个映射不支持嵌套加锁。
 *
 * @param[in] __map 指向 struct regmap 的锁上下文
 */

static void regmap_lock_spinlock(void *__map)
{
    struct regmap *map = __map;
    uint64_t       flags;

    vmm_spin_lock_irq_save(&map->spinlock, flags);
    map->spinlock_flags = flags;
}

/**
 * @brief 释放寄存器映射的自旋锁并恢复中断状态
 *
 * @details 使用 regmap_lock_spinlock() 保存的 map->spinlock_flags
 *          恢复中断状态。
 *
 * @param[in] __map 指向 struct regmap 的锁上下文
 */

static void regmap_unlock_spinlock(void *__map)
{
    struct regmap *map = __map;
    vmm_spin_unlock_irq_restore(&map->spinlock, map->spinlock_flags);
}

/**
 * @brief devres 资源的释放回调（空实现）
 *
 * @details 该资源不负责管理 regmap 的生命周期，仅作为标记存在，
 *          使 dev_get_regmap() 能通过资源查找找到对应的 regmap。
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 资源数据（未使用）
 */

static void dev_get_regmap_release(vmm_device_t *dev, void *res)
{
    /*
     * We don't actually have anything to do here; the goal here
     * is not to manage the regmap but to provide a simple way to
     * get the regmap back given a struct device.
     */
}

/**
 * @brief 把 regmap 关联到设备并登记 devres 资源
 *
 * @details 设置 map->dev，并分配一个保存 map 指针的 devres 资源，
 *          供后续 dev_get_regmap() 查找；资源分配失败返回
 *          VMM_ERR_NOMEM。
 *
 * @param[in] dev 目标设备
 * @param[in] map 待关联的寄存器映射
 * @param[in] config 寄存器映射配置（当前未使用）
 *
 * @return 0 表示成功；VMM_ERR_NOMEM 表示资源分配失败
 */

int regmap_attach_dev(vmm_device_t *dev, struct regmap *map, const struct regmap_config *config)
{
    struct regmap **m;

    map->dev = dev;

    /* Add a devres resource for dev_get_regmap() */
    m        = vmm_device_resource_alloc(dev_get_regmap_release, sizeof(*m));

    if (!m) {
        return VMM_ERR_NOMEM;
    }

    *m = map;
    vmm_device_resource_add(dev, m);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(regmap_attach_dev);

/**
 * @brief 确定寄存器地址的字节序
 *
 * @details 优先使用 config->reg_format_endian；为默认值时改用
 *          bus->reg_format_endian_default；仍为默认值时回退为大端。
 *
 * @param[in] bus 总线操作集合，可为 NULL
 * @param[in] config 寄存器映射配置
 *
 * @return 选定的寄存器地址字节序
 */

static enum regmap_endian regmap_get_reg_endian(const struct regmap_bus *bus, const struct regmap_config *config)
{
    enum regmap_endian endian;

    /* Retrieve the endianness specification from the regmap config */
    endian = config->reg_format_endian;

    /* If the regmap config specified a non-default value, use that */
    if (endian != REGMAP_ENDIAN_DEFAULT) {
        return endian;
    }

    /* Retrieve the endianness specification from the bus config */
    if (bus && bus->reg_format_endian_default) {
        endian = bus->reg_format_endian_default;
    }

    /* If the bus specified a non-default value, use that */
    if (endian != REGMAP_ENDIAN_DEFAULT) {
        return endian;
    }

    /* Use this if no other value was found */
    return REGMAP_ENDIAN_BIG;
}

/**
 * @brief 确定寄存器值的字节序
 *
 * @details 选择顺序为：config->val_format_endian；设备设备树节点的
 *          big-endian/little-endian/native-endian 属性；
 *          bus->val_format_endian_default；最后回退为大端。
 *
 * @param[in] dev 设备，可为 NULL；其 of_node 用于读取设备树属性
 * @param[in] bus 总线操作集合，可为 NULL
 * @param[in] config 寄存器映射配置
 *
 * @return 选定的寄存器值字节序
 */

enum regmap_endian regmap_get_val_endian(vmm_device_t *dev, const struct regmap_bus *bus, const struct regmap_config *config)
{
    vmm_device_tree_node_t *np;
    enum regmap_endian      endian;

    /* Retrieve the endianness specification from the regmap config */
    endian = config->val_format_endian;

    /* If the regmap config specified a non-default value, use that */
    if (endian != REGMAP_ENDIAN_DEFAULT) {
        return endian;
    }

    /* If the dev and dev->of_node exist try to get endianness from DT */
    if (dev && dev->of_node) {
        np = dev->of_node;

        /* Parse the device's DT node for an endianness specification */
        if (vmm_device_tree_getattr(np, "big-endian")) {
            endian = REGMAP_ENDIAN_BIG;
        } else if (vmm_device_tree_getattr(np, "little-endian")) {
            endian = REGMAP_ENDIAN_LITTLE;
        } else if (vmm_device_tree_getattr(np, "native-endian")) {
            endian = REGMAP_ENDIAN_NATIVE;
        }

        /* If the endianness was specified in DT, use that */
        if (endian != REGMAP_ENDIAN_DEFAULT) {
            return endian;
        }
    }

    /* Retrieve the endianness specification from the bus config */
    if (bus && bus->val_format_endian_default) {
        endian = bus->val_format_endian_default;
    }

    /* If the bus specified a non-default value, use that */
    if (endian != REGMAP_ENDIAN_DEFAULT) {
        return endian;
    }

    /* Use this if no other value was found */
    return REGMAP_ENDIAN_BIG;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_val_endian);

/**
 * @brief 创建并初始化一个寄存器映射实例
 *
 * @details 主要流程：
 *          1. 校验 config 非空并分配 struct regmap；
 *          2. 未提供 lock/unlock 时，按 bus->fast_io 或 config->fast_io
 *             选择自旋锁，否则选择互斥锁；
 *          3. 由 reg_bits/val_bits/pad_bits 计算格式字节数、buf_size、
 *             reg_shift，并确定 reg_stride 及其 2 的幂次；
 *          4. 根据总线能力设置单次读写标志、multi-write 与最大原始
 *             读写长度；
 *          5. 无 bus（使用 config->reg_read/reg_write）或 bus 缺少
 *             read/write 回调时，直接采用寄存器级回调并跳过格式初始化；
 *          6. 否则按寄存器/值的位宽与字节序选择 format_reg、
 *             format_val、format_write 与 inplace 解析函数，非法组合
 *             返回错误；紧凑格式要求大端并强制单次写；
 *          7. 分配 work_buf，选择 reg_write 实现，最后在指定 dev 上
 *             调用 regmap_attach_dev() 登记资源。
 *
 * @param[in] dev 所属设备，可为 NULL
 * @param[in] bus 总线操作集合，可为 NULL
 * @param[in] bus_context 传给总线回调的上下文
 * @param[in] config 寄存器映射配置
 *
 * @return 成功返回新建的 regmap 指针；失败返回经 VMM_ERR_RR_PTR()
 *         包装的错误指针（VMM_ERR_INVALID 或 VMM_ERR_NOMEM）
 *
 * @note 代码现状：格式既不支持紧凑写、也未同时具备 format_reg 与
 *       format_val 时直接跳转到 err，已分配的 map 未释放；而
 *       regmap_attach_dev() 失败经 err_map 仅释放 map，未释放已分配的
 *       work_buf，两条错误路径均存在内存泄漏。属代码现状，本批仅登记
 *       不改。
 */

struct regmap *__regmap_init(vmm_device_t *dev, const struct regmap_bus *bus, void *bus_context, const struct regmap_config *config)
{
    struct regmap     *map;
    int                ret = VMM_ERR_INVALID;
    enum regmap_endian reg_endian, val_endian;

    if (!config) {
        goto err;
    }

    map = vmm_zalloc(sizeof(*map));

    if (map == NULL) {
        ret = VMM_ERR_NOMEM;
        goto err;
    }

    if (config->lock && config->unlock) {
        map->lock     = config->lock;
        map->unlock   = config->unlock;
        map->lock_arg = config->lock_arg;
    } else {
        if ((bus && bus->fast_io) || config->fast_io) {
            INIT_SPIN_LOCK(&map->spinlock);
            map->lock   = regmap_lock_spinlock;
            map->unlock = regmap_unlock_spinlock;
        } else {
            INIT_MUTEX(&map->mutex);
            map->lock   = regmap_lock_mutex;
            map->unlock = regmap_unlock_mutex;
        }

        map->lock_arg = map;
    }

    map->format.reg_bytes = DIV_ROUND_UP(config->reg_bits, 8);
    map->format.pad_bytes = config->pad_bits / 8;
    map->format.val_bytes = DIV_ROUND_UP(config->val_bits, 8);
    map->format.buf_size  = DIV_ROUND_UP(config->reg_bits + config->val_bits + config->pad_bits, 8);
    map->reg_shift        = config->pad_bits % 8;

    if (config->reg_stride) {
        map->reg_stride = config->reg_stride;
    } else {
        map->reg_stride = 1;
    }

    if (is_power_of_2(map->reg_stride)) {
        map->reg_stride_order = ilog2(map->reg_stride);
    } else {
        map->reg_stride_order = -1;
    }

    map->use_single_read  = config->use_single_rw || !bus || !bus->read;
    map->use_single_write = config->use_single_rw || !bus || !bus->write;
    map->can_multi_write  = config->can_multi_write && bus && bus->write;

    if (bus) {
        map->max_raw_read  = bus->max_raw_read;
        map->max_raw_write = bus->max_raw_write;
    }

    map->dev            = dev;
    map->bus            = bus;
    map->bus_context    = bus_context;
    map->max_register   = config->max_register;
    map->wr_table       = config->wr_table;
    map->rd_table       = config->rd_table;
    map->volatile_table = config->volatile_table;
    map->precious_table = config->precious_table;
    map->writeable_reg  = config->writeable_reg;
    map->readable_reg   = config->readable_reg;
    map->volatile_reg   = config->volatile_reg;
    map->precious_reg   = config->precious_reg;
    map->name           = config->name;

    if (config->read_flag_mask || config->write_flag_mask) {
        map->read_flag_mask  = config->read_flag_mask;
        map->write_flag_mask = config->write_flag_mask;
    } else if (bus) {
        map->read_flag_mask = bus->read_flag_mask;
    }

    if (!bus) {
        map->reg_read  = config->reg_read;
        map->reg_write = config->reg_write;
        goto skip_format_initialization;
    } else if (!bus->read || !bus->write) {
        map->reg_read  = _regmap_bus_reg_read;
        map->reg_write = _regmap_bus_reg_write;
        goto skip_format_initialization;
    } else {
        map->reg_read        = _regmap_bus_read;
        map->reg_update_bits = bus->reg_update_bits;
    }

    reg_endian = regmap_get_reg_endian(bus, config);
    val_endian = regmap_get_val_endian(dev, bus, config);

    switch (config->reg_bits + map->reg_shift) {
        case 2:
            switch (config->val_bits) {
                case 6:
                    map->format.format_write = regmap_format_2_6_write;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 4:
            switch (config->val_bits) {
                case 12:
                    map->format.format_write = regmap_format_4_12_write;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 7:
            switch (config->val_bits) {
                case 9:
                    map->format.format_write = regmap_format_7_9_write;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 10:
            switch (config->val_bits) {
                case 14:
                    map->format.format_write = regmap_format_10_14_write;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 8:
            map->format.format_reg = regmap_format_8;
            break;

        case 16:
            switch (reg_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_reg = regmap_format_16_be;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_reg = regmap_format_16_le;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_reg = regmap_format_16_native;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 24:
            if (reg_endian != REGMAP_ENDIAN_BIG) {
                goto err_map;
            }

            map->format.format_reg = regmap_format_24;
            break;

        case 32:
            switch (reg_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_reg = regmap_format_32_be;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_reg = regmap_format_32_le;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_reg = regmap_format_32_native;
                    break;

                default:
                    goto err_map;
            }

            break;

#ifdef CONFIG_64BIT

        case 64:
            switch (reg_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_reg = regmap_format_64_be;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_reg = regmap_format_64_le;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_reg = regmap_format_64_native;
                    break;

                default:
                    goto err_map;
            }

            break;
#endif

        default:
            goto err_map;
    }

    if (val_endian == REGMAP_ENDIAN_NATIVE) {
        map->format.parse_inplace = regmap_parse_inplace_noop;
    }

    switch (config->val_bits) {
        case 8:
            map->format.format_val    = regmap_format_8;
            map->format.parse_val     = regmap_parse_8;
            map->format.parse_inplace = regmap_parse_inplace_noop;
            break;

        case 16:
            switch (val_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_val    = regmap_format_16_be;
                    map->format.parse_val     = regmap_parse_16_be;
                    map->format.parse_inplace = regmap_parse_16_be_inplace;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_val    = regmap_format_16_le;
                    map->format.parse_val     = regmap_parse_16_le;
                    map->format.parse_inplace = regmap_parse_16_le_inplace;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_val = regmap_format_16_native;
                    map->format.parse_val  = regmap_parse_16_native;
                    break;

                default:
                    goto err_map;
            }

            break;

        case 24:
            if (val_endian != REGMAP_ENDIAN_BIG) {
                goto err_map;
            }

            map->format.format_val = regmap_format_24;
            map->format.parse_val  = regmap_parse_24;
            break;

        case 32:
            switch (val_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_val    = regmap_format_32_be;
                    map->format.parse_val     = regmap_parse_32_be;
                    map->format.parse_inplace = regmap_parse_32_be_inplace;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_val    = regmap_format_32_le;
                    map->format.parse_val     = regmap_parse_32_le;
                    map->format.parse_inplace = regmap_parse_32_le_inplace;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_val = regmap_format_32_native;
                    map->format.parse_val  = regmap_parse_32_native;
                    break;

                default:
                    goto err_map;
            }

            break;
#ifdef CONFIG_64BIT

        case 64:
            switch (val_endian) {
                case REGMAP_ENDIAN_BIG:
                    map->format.format_val    = regmap_format_64_be;
                    map->format.parse_val     = regmap_parse_64_be;
                    map->format.parse_inplace = regmap_parse_64_be_inplace;
                    break;

                case REGMAP_ENDIAN_LITTLE:
                    map->format.format_val    = regmap_format_64_le;
                    map->format.parse_val     = regmap_parse_64_le;
                    map->format.parse_inplace = regmap_parse_64_le_inplace;
                    break;

                case REGMAP_ENDIAN_NATIVE:
                    map->format.format_val = regmap_format_64_native;
                    map->format.parse_val  = regmap_parse_64_native;
                    break;

                default:
                    goto err_map;
            }

            break;
#endif
    }

    if (map->format.format_write) {
        if ((reg_endian != REGMAP_ENDIAN_BIG) || (val_endian != REGMAP_ENDIAN_BIG)) {
            goto err_map;
        }

        map->use_single_write = TRUE;
    }

    if (!map->format.format_write && !(map->format.format_reg && map->format.format_val)) {
        goto err;
    }

    map->work_buf = vmm_zalloc(map->format.buf_size);

    if (map->work_buf == NULL) {
        ret = VMM_ERR_NOMEM;
        goto err_map;
    }

    if (map->format.format_write) {
        map->reg_write = _regmap_bus_formatted_write;
    } else if (map->format.format_val) {
        map->reg_write = _regmap_bus_raw_write;
    }

skip_format_initialization:

    if (dev) {
        ret = regmap_attach_dev(dev, map, config);

        if (ret != 0) {
            goto err_map;
        }
    }

    return map;

err_map:
    vmm_free(map);
err:
    return VMM_ERR_RR_PTR(ret);
}

VMM_ERR_XPORT_SYMBOL(__regmap_init);

/**
 * @brief devres 释放回调：销毁被管理的 regmap
 *
 * @details res 指向保存 struct regmap 指针的资源，释放时取出并调用
 *          regmap_exit()。
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 保存 regmap 指针的资源
 */

static void devm_regmap_release(vmm_device_t *dev, void *res)
{
    regmap_exit(*(struct regmap **)res);
}

/**
 * @brief 创建受设备资源管理的寄存器映射
 *
 * @details 先分配一个保存 regmap 指针的 devres 资源，再调用
 *          __regmap_init()；初始化成功则保存指针并用
 *          vmm_device_resource_add() 登记，失败则释放该资源。
 *
 * @param[in] dev 所属设备
 * @param[in] bus 总线操作集合，可为 NULL
 * @param[in] bus_context 传给总线回调的上下文
 * @param[in] config 寄存器映射配置
 *
 * @return 成功返回 regmap 指针；失败返回错误指针
 */

struct regmap *__devm_regmap_init(vmm_device_t *dev, const struct regmap_bus *bus, void *bus_context, const struct regmap_config *config)
{
    struct regmap **ptr, *regmap;

    ptr = vmm_device_resource_alloc(devm_regmap_release, sizeof(*ptr));

    if (!ptr) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    regmap = __regmap_init(dev, bus, bus_context, config);

    if (!VMM_IS_ERR(regmap)) {
        *ptr = regmap;
        vmm_device_resource_add(dev, ptr);
    } else {
        vmm_device_resource_free(ptr);
    }

    return regmap;
}

VMM_ERR_XPORT_SYMBOL(__devm_regmap_init);

/**
 * @brief 销毁寄存器映射实例
 *
 * @details 若总线提供 free_context 回调则先释放总线上下文，再依次
 *          释放 work_buf 与 map 本身。调用者需保证 map 有效且不再被使用。
 *
 * @param[in] map 待销毁的寄存器映射
 */

void regmap_exit(struct regmap *map)
{
    if (map->bus && map->bus->free_context) {
        map->bus->free_context(map->bus_context);
    }

    vmm_free(map->work_buf);
    vmm_free(map);
}

VMM_ERR_XPORT_SYMBOL(regmap_exit);

/**
 * @brief devres 资源匹配回调：按名称查找 regmap
 *
 * @details 资源中保存的是 struct regmap *；r 或 *r 为空时触发告警并
 *          返回 0。data 为名称时使用指针相等比较 (*r)->name，而不是
 *          字符串内容比较；data 为 NULL 时匹配任意 regmap。
 *
 * @param[in] dev 资源所属设备（未使用）
 * @param[in] res 保存 regmap 指针的资源
 * @param[in] data 期望的 map->name 指针，可为 NULL
 *
 * @return 1 表示匹配；0 表示不匹配
 */

static int dev_get_regmap_match(vmm_device_t *dev, void *res, void *data)
{
    struct regmap **r = res;

    if (!r || !*r) {
        WARN_ON(!r || !*r);
        return 0;
    }

    /* If the user didn't specify a name match any */
    if (data) {
        return (*r)->name == data;
    } else {
        return 1;
    }
}

/**
 * @brief 获取设备关联的寄存器映射
 *
 * @details 通过 vmm_device_resource_find() 查找由 regmap_attach_dev()
 *          登记的 devres 资源；name 非空时按指针相等匹配 map->name，
 *          为空时返回找到的第一个 regmap。
 *
 * @param[in] dev 目标设备
 * @param[in] name 可选的寄存器映射名称，通常为 NULL
 *
 * @return 找到时返回 regmap 指针；否则返回 NULL
 */
struct regmap *dev_get_regmap(vmm_device_t *dev, const char *name)
{
    struct regmap **r = vmm_device_resource_find(dev, dev_get_regmap_release, dev_get_regmap_match, (void *)name);

    if (!r) {
        return NULL;
    }

    return *r;
}

VMM_ERR_XPORT_SYMBOL(dev_get_regmap);

/**
 * @brief 获取寄存器映射所属的设备
 *
 * @param[in] map 寄存器映射
 *
 * @return map->dev，创建时未指定设备则为 NULL
 */
vmm_device_t *regmap_get_device(struct regmap *map)
{
    return map->dev;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_device);

/**
 * @brief 把读写标志掩码按字节叠加到工作缓冲区
 *
 * @details 对前 max_bytes 个字节，将 mask 中对应字节
 *          ((mask >> (8 * i)) & 0xff) 按位或入 work_buf[i]。mask 为 0
 *          或 work_buf 为空时不做任何处理。
 *
 * @param[in] map 寄存器映射，提供 work_buf
 * @param[in] max_bytes 需要叠加的字节数
 * @param[in] mask 标志掩码
 */

static void regmap_set_work_buf_flag_mask(struct regmap *map, int max_bytes, uint64_t mask)
{
    uint8_t *buf;
    int      i;

    if (!mask || !map->work_buf) {
        return;
    }

    buf = map->work_buf;

    for (i = 0; i < max_bytes; i++) {
        buf[i] |= (mask >> (8 * i)) & 0xff;
    }
}

/**
 * @brief 以原始字节流向寄存器执行一次写操作（调用者需持锁）
 *
 * @details 若配置了 writeable_reg 回调，先按 val_bytes 逐个检查目标
 *          寄存器是否可写；随后把寄存器地址格式化到 work_buf 并叠加
 *          写标志掩码。单值写入且长度等于 val_bytes 时，把数据拷贝到
 *          work_buf 尾部以便一次总线写完成；否则优先使用 bus->gather_write
 *          做聚集写。总线返回 VMM_ERR_NOTSUPP 时，退化为分配线性缓冲区、
 *          拼接地址与数据后再调用 bus->write。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[in] val 待写入的原始数据
 * @param[in] val_len 数据长度（字节）
 *
 * @return 0 表示成功；否则返回总线错误码或 VMM_ERR_INVALID/NOMEM
 */

int _regmap_raw_write(struct regmap *map, uint32_t reg, const void *val, size_t val_len)
{
    void  *work_val = map->work_buf + map->format.reg_bytes + map->format.pad_bytes;
    void  *buf;
    int    ret = VMM_ERR_NOTSUPP;
    size_t len;
    int    i;

    WARN_ON(!map->bus);

    /* Check for unwritable registers before we start */
    if (map->writeable_reg) {
        for (i = 0; i < udiv64(val_len, map->format.val_bytes); i++) {
            if (!map->writeable_reg(map->dev, reg + regmap_get_offset(map, i))) {
                return VMM_ERR_INVALID;
            }
        }
    }

    map->format.format_reg(map->work_buf, reg, map->reg_shift);
    regmap_set_work_buf_flag_mask(map, map->format.reg_bytes, map->write_flag_mask);

    /*
     * Essentially all I/O mechanisms will be faster with a single
     * buffer to write.  Since register syncs often generate raw
     * writes of single registers optimise that case.
     */
    if (val != work_val && val_len == map->format.val_bytes) {
        memcpy(work_val, val, map->format.val_bytes);
        val = work_val;
    }

    /* If we're doing a single register write we can probably just
     * send the work_buf directly, otherwise try to do a gather
     * write.
     */
    if (val == work_val) {
        ret = map->bus->write(map->bus_context, map->work_buf, map->format.reg_bytes + map->format.pad_bytes + val_len);
    } else if (map->bus->gather_write) {
        ret = map->bus->gather_write(map->bus_context, map->work_buf, map->format.reg_bytes + map->format.pad_bytes, val, val_len);
    }

    /* If that didn't work fall back on linearising by hand. */
    if (ret == VMM_ERR_NOTSUPP) {
        len = map->format.reg_bytes + map->format.pad_bytes + val_len;
        buf = vmm_zalloc(len);

        if (!buf) {
            return VMM_ERR_NOMEM;
        }

        memcpy(buf, map->work_buf, map->format.reg_bytes);
        memcpy(buf + map->format.reg_bytes + map->format.pad_bytes, val, val_len);
        ret = map->bus->write(map->bus_context, buf, len);

        vmm_free(buf);
    }

    return ret;
}

/**
 * @brief 判断当前映射是否支持原始写
 *
 * @details 要求存在 bus、bus->write 以及 format_val 与 format_reg。
 *
 * @param[in] map 待检查的寄存器映射
 *
 * @return true 表示支持 regmap_raw_write()；false 表示不支持
 */
bool regmap_can_raw_write(struct regmap *map)
{
    return map->bus && map->bus->write && map->format.format_val && map->format.format_reg;
}

VMM_ERR_XPORT_SYMBOL(regmap_can_raw_write);

/**
 * @brief 获取单次原始读允许的最大字节数
 *
 * @param[in] map 待检查的寄存器映射
 *
 * @return map->max_raw_read；未设置时为 0，表示不限制
 */
size_t regmap_get_raw_read_max(struct regmap *map)
{
    return map->max_raw_read;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_raw_read_max);

/**
 * @brief 获取单次原始写允许的最大字节数
 *
 * @param[in] map 待检查的寄存器映射
 *
 * @return map->max_raw_write；未设置时为 0，表示不限制
 */
size_t regmap_get_raw_write_max(struct regmap *map)
{
    return map->max_raw_write;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_raw_write_max);

/**
 * @brief reg_write 实现：使用紧凑格式写单个寄存器
 *
 * @details 调用 format_write 把寄存器地址与值打包到 work_buf，再以
 *          buf_size 为长度调用 bus->write。缺少 bus 或 format_write 时
 *          仅触发 WARN_ON，随后仍会继续执行。
 *
 * @param[in] context 指向 struct regmap 的上下文
 * @param[in] reg 寄存器地址
 * @param[in] val 寄存器值
 *
 * @return 总线写操作的返回值
 */

static int _regmap_bus_formatted_write(void *context, uint32_t reg, uint32_t val)
{
    struct regmap *map = context;

    WARN_ON(!map->bus || !map->format.format_write);

    map->format.format_write(map, reg, val);

    return map->bus->write(map->bus_context, map->work_buf, map->format.buf_size);
}

/**
 * @brief reg_write 实现：直接调用总线的寄存器写回调
 *
 * @param[in] context 指向 struct regmap 的上下文
 * @param[in] reg 寄存器地址
 * @param[in] val 寄存器值
 *
 * @return bus->reg_write() 的返回值
 */

static int _regmap_bus_reg_write(void *context, uint32_t reg, uint32_t val)
{
    struct regmap *map = context;

    return map->bus->reg_write(map->bus_context, reg, val);
}

/**
 * @brief reg_write 实现：格式化值后走原始写通道
 *
 * @details 先用 format_val 把 val 格式化到 work_buf 的数据区，再以
 *          val_bytes 为长度调用 _regmap_raw_write()。缺少 bus 或
 *          format_val 时仅触发 WARN_ON。
 *
 * @param[in] context 指向 struct regmap 的上下文
 * @param[in] reg 寄存器地址
 * @param[in] val 寄存器值
 *
 * @return _regmap_raw_write() 的返回值
 */

static int _regmap_bus_raw_write(void *context, uint32_t reg, uint32_t val)
{
    struct regmap *map = context;

    WARN_ON(!map->bus || !map->format.format_val);

    map->format.format_val(map->work_buf + map->format.reg_bytes + map->format.pad_bytes, val, 0);
    return _regmap_raw_write(map, reg, map->work_buf + map->format.reg_bytes + map->format.pad_bytes, map->format.val_bytes);
}

/**
 * @brief 取得传给寄存器级读写回调的上下文
 *
 * @details 存在 bus 时返回 map 本身（总线回调以 map 为上下文），
 *          否则返回 map->bus_context，供 config 提供的 reg_read/
 *          reg_write 使用。
 *
 * @param[in] map 寄存器映射
 *
 * @return 寄存器级回调的上下文指针
 */

static inline void *_regmap_map_get_context(struct regmap *map)
{
    return (map->bus) ? map : map->bus_context;
}

/**
 * @brief 写单个寄存器（调用者需持锁）
 *
 * @details 先通过 regmap_writeable() 检查可写性，不可写返回
 *          VMM_ERR_IO；否则调用已选定的 map->reg_write 回调。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[in] val 待写入的值
 *
 * @return 0 表示成功；VMM_ERR_IO 表示寄存器不可写；否则为回调错误码
 */

int _regmap_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    void *context = _regmap_map_get_context(map);

    if (!regmap_writeable(map, reg)) {
        return VMM_ERR_IO;
    }

    return map->reg_write(context, reg, val);
}

/**
 * @brief 向单个寄存器写入一个值
 *
 * @details 检查 reg 是否按 reg_stride 对齐，然后加锁调用
 *          _regmap_write()，完成后解锁。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[in] val 待写入的值
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示地址未对齐；其他为底层错误码
 */
int regmap_write(struct regmap *map, uint32_t reg, uint32_t val)
{
    int ret;

    if (!is_aligned(reg, map->reg_stride)) {
        return VMM_ERR_INVALID;
    }

    map->lock(map->lock_arg);

    ret = _regmap_write(map, reg, val);

    map->unlock(map->lock_arg);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_write);

/**
 * @brief 以原始字节流向一个或多个寄存器写入数据
 *
 * @details 用于固件下载等大块数据传输，数据不做格式转换。要求映射
 *          支持原始写、val_len 是 val_bytes 的整数倍，然后加锁调用
 *          _regmap_raw_write()。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[in] val 待写入的原始数据
 * @param[in] val_len 数据长度（字节）
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示不支持或长度非法；否则为
 *         底层错误码
 *
 * @note 代码现状：max_raw_write 非 0 时的判断为
 *       `map->max_raw_write > val_len` 就返回 VMM_ERR_INVALID，与
 *       “val_len 超过 max_raw_write 才拒绝”的语义相反，导致大块写
 *       被放行、小块写反而被拒绝。属代码现状，本批仅登记不改。
 */
int regmap_raw_write(struct regmap *map, uint32_t reg, const void *val, size_t val_len)
{
    int ret;

    if (!regmap_can_raw_write(map)) {
        return VMM_ERR_INVALID;
    }

    if (umod64(val_len, map->format.val_bytes)) {
        return VMM_ERR_INVALID;
    }

    if (map->max_raw_write && map->max_raw_write > val_len) {
        return VMM_ERR_INVALID;
    }

    map->lock(map->lock_arg);

    ret = _regmap_raw_write(map, reg, val, val_len);

    map->unlock(map->lock_arg);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_raw_write);

/**
 * @brief 连续写入多个寄存器
 *
 * @details 先检查 reg 是否按 reg_stride 对齐，然后按映射能力选择
 *          执行方式：
 *          1. 无 bus：持锁逐个按 1/2/4（CONFIG_64BIT 下含 8）字节
 *             读取本机值并调用 _regmap_write()，地址按 regmap_get_offset()
 *             递增；
 *          2. 有 bus 但没有 inplace 解析：逐个按本机 1/2/4 字节取值，
 *             调用 regmap_write()，地址按 reg_stride 递增；
 *          3. 仅支持单次写或数据超过 max_raw_write：按块拆分后调用
 *             _regmap_raw_write()，最后发送剩余部分；
 *          4. 其余情况：分配缓冲区拷贝数据，就地转换每个值后一次性
 *             原始写。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[in] val 待写入的数据，元素为设备本机寄存器宽度
 * @param[in] val_count 寄存器数量
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示地址未对齐、元素宽度不支持
 *         或数量为 0；其他为底层错误码
 *
 * @note 代码现状：第 4 条分支先对 wval 执行 memcpy，之后才检查
 *       wval 是否为 NULL，内存分配失败时会在检查前发生空指针写。
 *       属代码现状，本批仅登记不改。
 */
int regmap_bulk_write(struct regmap *map, uint32_t reg, const void *val, size_t val_count)
{
    int    ret        = 0, i;
    size_t val_bytes  = map->format.val_bytes;
    size_t total_size = val_bytes * val_count;

    if (!is_aligned(reg, map->reg_stride)) {
        return VMM_ERR_INVALID;
    }

    /*
     * Some devices don't support bulk write, for
     * them we have a series of single write operations in the first two if
     * blocks.
     *
     * The first if block is used for memory mapped io. It does not allow
     * val_bytes of 3 for example.
     * The second one is for busses that do not provide raw I/O.
     * The third one is used for busses which do not have these limitations
     * and can write arbitrary value lengths.
     */
    if (!map->bus) {
        map->lock(map->lock_arg);

        for (i = 0; i < val_count; i++) {
            uint32_t ival;

            switch (val_bytes) {
                case 1:
                    ival = *(uint8_t *)(val + (i * val_bytes));
                    break;

                case 2:
                    ival = *(uint16_t *)(val + (i * val_bytes));
                    break;

                case 4:
                    ival = *(uint32_t *)(val + (i * val_bytes));
                    break;
#ifdef CONFIG_64BIT

                case 8:
                    ival = *(uint64_t *)(val + (i * val_bytes));
                    break;
#endif

                default:
                    ret = VMM_ERR_INVALID;
                    goto out;
            }

            ret = _regmap_write(map, reg + regmap_get_offset(map, i), ival);

            if (ret != 0) {
                goto out;
            }
        }

    out:
        map->unlock(map->lock_arg);
    } else if (map->bus && !map->format.parse_inplace) {
        const uint8_t  *u8   = val;
        const uint16_t *u16  = val;
        const uint32_t *u32  = val;
        uint32_t        ival = 0;

        for (i = 0; i < val_count; i++) {
            switch (map->format.val_bytes) {
                case 4:
                    ival = u32[i];
                    break;

                case 2:
                    ival = u16[i];
                    break;

                case 1:
                    ival = u8[i];
                    break;

                default:
                    return VMM_ERR_INVALID;
            }

            ret = regmap_write(map, reg + (i * map->reg_stride), ival);

            if (ret) {
                return ret;
            }
        }
    } else if (map->use_single_write || (map->max_raw_write && map->max_raw_write < total_size)) {
        int    chunk_stride = map->reg_stride;
        size_t chunk_size   = val_bytes;
        size_t chunk_count  = val_count;

        if (!map->use_single_write) {
            chunk_size = map->max_raw_write;

            if (umod64(chunk_size, val_bytes)) {
                chunk_size -= umod64(chunk_size, val_bytes);
            }

            chunk_count = udiv64(total_size, chunk_size);
            chunk_stride *= udiv64(chunk_size, val_bytes);
        }

        map->lock(map->lock_arg);

        /* Write as many bytes as possible with chunk_size */
        for (i = 0; i < chunk_count; i++) {
            ret = _regmap_raw_write(map, reg + (i * chunk_stride), val + (i * chunk_size), chunk_size);

            if (ret) {
                break;
            }
        }

        /* Write remaining bytes */
        if (!ret && chunk_size * i < total_size) {
            ret = _regmap_raw_write(map, reg + (i * chunk_stride), val + (i * chunk_size), total_size - i * chunk_size);
        }

        map->unlock(map->lock_arg);
    } else {
        void *wval;

        if (!val_count) {
            return VMM_ERR_INVALID;
        }

        wval = vmm_zalloc(val_count * val_bytes);
        memcpy(wval, val, val_count * val_bytes);

        if (!wval) {
            vmm_lerror(map->dev->name, "Error in memory allocation\n");
            return VMM_ERR_NOMEM;
        }

        for (i = 0; i < val_count * val_bytes; i += val_bytes) {
            map->format.parse_inplace(wval + i);
        }

        map->lock(map->lock_arg);
        ret = _regmap_raw_write(map, reg, wval, val_bytes * val_count);
        map->unlock(map->lock_arg);

        vmm_free(wval);
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_bulk_write);

/**
 * @brief 以原始字节流从寄存器读取数据（调用者需持锁）
 *
 * @details 要求存在 bus 且提供 read 回调；把寄存器地址格式化到
 *          work_buf 并叠加读标志掩码，然后调用 bus->read()，其中地址
 *          长度为 reg_bytes + pad_bytes。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[out] val 接收数据的缓冲区
 * @param[in] val_len 读取长度（字节）
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示不支持原始读；否则为总线
 *         错误码
 */

static int _regmap_raw_read(struct regmap *map, uint32_t reg, void *val, uint32_t val_len)
{
    WARN_ON(!map->bus);

    if (!map->bus || !map->bus->read) {
        return VMM_ERR_INVALID;
    }

    map->format.format_reg(map->work_buf, reg, map->reg_shift);
    regmap_set_work_buf_flag_mask(map, map->format.reg_bytes, map->read_flag_mask);

    return map->bus->read(map->bus_context, map->work_buf, map->format.reg_bytes + map->format.pad_bytes, val, val_len);
}

/**
 * @brief reg_read 实现：直接调用总线的寄存器读回调
 *
 * @param[in] context 指向 struct regmap 的上下文
 * @param[in] reg 寄存器地址
 * @param[out] val 保存读取结果
 *
 * @return bus->reg_read() 的返回值
 */

static int _regmap_bus_reg_read(void *context, uint32_t reg, uint32_t *val)
{
    struct regmap *map = context;

    return map->bus->reg_read(map->bus_context, reg, val);
}

/**
 * @brief reg_read 实现：原始读后按格式解析出寄存器值
 *
 * @details 未配置 parse_val 时返回 VMM_ERR_INVALID；否则先以
 *          val_bytes 为长度执行 _regmap_raw_read()，成功后用 parse_val
 *          解析工作缓冲区并写入 *val。
 *
 * @param[in] context 指向 struct regmap 的上下文
 * @param[in] reg 寄存器地址
 * @param[out] val 保存解析后的值
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示缺少解析函数；否则为底层
 *         错误码
 */

static int _regmap_bus_read(void *context, uint32_t reg, uint32_t *val)
{
    int            ret;
    struct regmap *map = context;

    if (!map->format.parse_val) {
        return VMM_ERR_INVALID;
    }

    ret = _regmap_raw_read(map, reg, map->work_buf, map->format.val_bytes);

    if (ret == 0) {
        *val = map->format.parse_val(map->work_buf);
    }

    return ret;
}

/**
 * @brief 读单个寄存器（调用者需持锁）
 *
 * @details 先通过 regmap_readable() 检查可读性，不可读返回
 *          VMM_ERR_IO；否则调用已选定的 map->reg_read 回调。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[out] val 保存读取结果
 *
 * @return 0 表示成功；VMM_ERR_IO 表示寄存器不可读；否则为回调错误码
 */

static int _regmap_read(struct regmap *map, uint32_t reg, uint32_t *val)
{
    void *context = _regmap_map_get_context(map);

    if (!regmap_readable(map, reg)) {
        return VMM_ERR_IO;
    }

    return map->reg_read(context, reg, val);
}

/**
 * @brief 从单个寄存器读取一个值
 *
 * @details 检查 reg 是否按 reg_stride 对齐，然后加锁调用
 *          _regmap_read()，完成后解锁。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[out] val 保存读取结果
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示地址未对齐；其他为底层错误码
 */
int regmap_read(struct regmap *map, uint32_t reg, uint32_t *val)
{
    int ret;

    if (!is_aligned(reg, map->reg_stride)) {
        return VMM_ERR_INVALID;
    }

    map->lock(map->lock_arg);

    ret = _regmap_read(map, reg, val);

    map->unlock(map->lock_arg);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_read);

/**
 * @brief 以原始字节流从连续寄存器读取数据
 *
 * @details 校验是否支持 bus、val_len 是否为 val_bytes 的整数倍、地址
 *          是否按 reg_stride 对齐、数量是否非 0。持锁后：
 *          - 若区间内寄存器全部易失，且总线提供 read 回调、长度不超过
 *            max_raw_read，则执行一次块读；
 *          - 否则逐寄存器 _regmap_read()，再用 format_val 写回结果缓冲区。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[out] val 接收数据的缓冲区
 * @param[in] val_len 读取长度（字节）
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示参数非法；VMM_ERR_NOTSUPP
 *         表示缺少块读能力；其他为底层错误码
 */
int regmap_raw_read(struct regmap *map, uint32_t reg, void *val, size_t val_len)
{
    size_t   val_bytes = map->format.val_bytes;
    size_t   val_count = udiv64(val_len, val_bytes);
    uint32_t v;
    int      ret, i;

    if (!map->bus) {
        return VMM_ERR_INVALID;
    }

    if (umod64(val_len, map->format.val_bytes)) {
        return VMM_ERR_INVALID;
    }

    if (!is_aligned(reg, map->reg_stride)) {
        return VMM_ERR_INVALID;
    }

    if (val_count == 0) {
        return VMM_ERR_INVALID;
    }

    map->lock(map->lock_arg);

    if (regmap_volatile_range(map, reg, val_count)) {
        if (!map->bus->read) {
            ret = VMM_ERR_NOTSUPP;
            goto out;
        }

        if (map->max_raw_read && map->max_raw_read < val_len) {
            ret = VMM_ERR_INVALID;
            goto out;
        }

        /* Physical block read if there's no cache involved */
        ret = _regmap_raw_read(map, reg, val, val_len);
    } else {
        /* Otherwise go word by word for the cache; should be low
         * cost as we expect to hit the cache.
         */
        for (i = 0; i < val_count; i++) {
            ret = _regmap_read(map, reg + regmap_get_offset(map, i), &v);

            if (ret != 0) {
                goto out;
            }

            map->format.format_val(val + (i * val_bytes), v, 0);
        }
    }

out:
    map->unlock(map->lock_arg);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_raw_read);

/**
 * @brief 连续读取多个寄存器
 *
 * @details 先检查 reg 是否按 reg_stride 对齐。当存在 bus、具备
 *          inplace 解析且区间内寄存器全部易失时，走原始读通道：允许
 *          一次读完时直接 regmap_raw_read()，否则按 max_raw_read 拆块
 *          读取，最后对每个元素执行 parse_inplace() 就地转换；其余情况
 *          逐个 regmap_read()，有 format_val 时格式化写回，否则按
 *          1/2/4（CONFIG_64BIT 下含 8）字节本机宽度直接存储。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 起始寄存器地址
 * @param[out] val 接收数据的缓冲区，元素为设备本机寄存器宽度
 * @param[in] val_count 寄存器数量
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示地址未对齐或元素宽度不支持；
 *         其他为底层错误码
 */
int regmap_bulk_read(struct regmap *map, uint32_t reg, void *val, size_t val_count)
{
    int    ret, i;
    size_t val_bytes = map->format.val_bytes;
    bool   vol       = regmap_volatile_range(map, reg, val_count);

    if (!is_aligned(reg, map->reg_stride)) {
        return VMM_ERR_INVALID;
    }

    if (map->bus && map->format.parse_inplace && vol) {
        /*
         * Some devices does not support bulk read, for
         * them we have a series of single read operations.
         */
        size_t total_size = val_bytes * val_count;

        if (!map->use_single_read && (!map->max_raw_read || map->max_raw_read > total_size)) {
            ret = regmap_raw_read(map, reg, val, val_bytes * val_count);

            if (ret != 0) {
                return ret;
            }
        } else {
            /*
             * Some devices do not support bulk read or do not
             * support large bulk reads, for them we have a series
             * of read operations.
             */
            int    chunk_stride = map->reg_stride;
            size_t chunk_size   = val_bytes;
            size_t chunk_count  = val_count;

            if (!map->use_single_read) {
                chunk_size = map->max_raw_read;

                if (umod64(chunk_size, val_bytes)) {
                    chunk_size -= umod64(chunk_size, val_bytes);
                }

                chunk_count = udiv64(total_size, chunk_size);
                chunk_stride *= udiv64(chunk_size, val_bytes);
            }

            /* Read bytes that fit into a multiple of chunk_size */
            for (i = 0; i < chunk_count; i++) {
                ret = regmap_raw_read(map, reg + (i * chunk_stride), val + (i * chunk_size), chunk_size);

                if (ret != 0) {
                    return ret;
                }
            }

            /* Read remaining bytes */
            if (chunk_size * i < total_size) {
                ret = regmap_raw_read(map, reg + (i * chunk_stride), val + (i * chunk_size), total_size - i * chunk_size);

                if (ret != 0) {
                    return ret;
                }
            }
        }

        for (i = 0; i < val_count * val_bytes; i += val_bytes) {
            map->format.parse_inplace(val + i);
        }
    } else {
        for (i = 0; i < val_count; i++) {
            uint32_t ival;
            ret = regmap_read(map, reg + regmap_get_offset(map, i), &ival);

            if (ret != 0) {
                return ret;
            }

            if (map->format.format_val) {
                map->format.format_val(val + (i * val_bytes), ival, 0);
            } else {
                /* Devices providing read and write
                 * operations can use the bulk I/O
                 * functions if they define a val_bytes,
                 * we assume that the values are native
                 * endian.
                 */
#ifdef CONFIG_64BIT
                uint64_t *uint64_t = val;
#endif
                uint32_t *uint32_t = val;
                uint16_t *uint16_t = val;
                uint8_t  *uint8_t  = val;

                switch (map->format.val_bytes) {
#ifdef CONFIG_64BIT

                    case 8:
                        uint64_t[i] = ival;
                        break;
#endif

                    case 4:
                        uint32_t[i] = ival;
                        break;

                    case 2:
                        uint16_t[i] = ival;
                        break;

                    case 1:
                        uint8_t[i] = ival;
                        break;

                    default:
                        return VMM_ERR_INVALID;
                }
            }
        }
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(regmap_bulk_read);

/**
 * @brief 对单个寄存器执行读-改-写（调用者需持锁）
 *
 * @details 先把 *change 置为 FALSE。若寄存器易失且总线提供
 *          reg_update_bits 回调，则直接调用该回调完成原子更新；否则先
 *          读回原值，按 (orig & ~mask) | (val & mask) 计算新值，仅在
 *          force_write 为真或值发生变化时写回。成功写入后将 *change
 *          置为 TRUE。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[in] mask 需要修改的位掩码
 * @param[in] val 掩码对应位的新值
 * @param[out] change 可选，返回是否实际执行了写操作
 * @param[in] force_write 为真时即使值未变化也写回
 *
 * @return 0 表示成功；否则为读或写操作的错误码
 */

static int _regmap_update_bits(struct regmap *map, uint32_t reg, uint32_t mask, uint32_t val, bool *change, bool force_write)
{
    int      ret;
    uint32_t tmp, orig;

    if (change) {
        *change = FALSE;
    }

    if (regmap_volatile(map, reg) && map->reg_update_bits) {
        ret = map->reg_update_bits(map->bus_context, reg, mask, val);

        if (ret == 0 && change) {
            *change = TRUE;
        }
    } else {
        ret = _regmap_read(map, reg, &orig);

        if (ret != 0) {
            return ret;
        }

        tmp = orig & ~mask;
        tmp |= val & mask;

        if (force_write || (tmp != orig)) {
            ret = _regmap_write(map, reg, tmp);

            if (ret == 0 && change) {
                *change = TRUE;
            }
        }
    }

    return ret;
}

/**
 * @brief 对寄存器执行读-改-写并返回是否发生变化
 *
 * @details 加锁后调用 _regmap_update_bits()，完成后解锁。
 *          参数 async 当前未参与任何处理，框架尚未实现异步缓存写入，
 *          读操作始终同步完成。
 *
 * @param[in] map 寄存器映射
 * @param[in] reg 寄存器地址
 * @param[in] mask 需要修改的位掩码
 * @param[in] val 掩码对应位的新值
 * @param[out] change 可选，返回是否实际执行了写操作
 * @param[in] async 异步标志（当前未使用）
 * @param[in] force 为真时即使值未变化也写回
 *
 * @return 0 表示成功；否则为底层错误码
 */
int regmap_update_bits_base(struct regmap *map, uint32_t reg, uint32_t mask, uint32_t val, bool *change, bool async, bool force)
{
    int ret;

    map->lock(map->lock_arg);

    ret = _regmap_update_bits(map, reg, mask, val, change, force);

    map->unlock(map->lock_arg);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(regmap_update_bits_base);

/**
 * @brief 获取寄存器值的字节宽度
 *
 * @details 使用紧凑写格式（format_write）的映射不提供独立的寄存器值，
 *          返回 VMM_ERR_INVALID；否则返回 format.val_bytes。
 *
 * @param[in] map 寄存器映射
 *
 * @return 寄存器值字节数；紧凑格式时返回 VMM_ERR_INVALID（负值）
 */
int regmap_get_val_bytes(struct regmap *map)
{
    if (map->format.format_write) {
        return VMM_ERR_INVALID;
    }

    return map->format.val_bytes;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_val_bytes);

/**
 * @brief 获取映射允许的最大寄存器地址
 *
 * @param[in] map 寄存器映射
 *
 * @return map->max_register；未设置时返回 VMM_ERR_INVALID（负值）
 */
int regmap_get_max_register(struct regmap *map)
{
    return map->max_register ? map->max_register : VMM_ERR_INVALID;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_max_register);

/**
 * @brief 获取寄存器地址步长
 *
 * @param[in] map 寄存器映射
 *
 * @return map->reg_stride，创建时未指定则为 1
 */
int regmap_get_reg_stride(struct regmap *map)
{
    return map->reg_stride;
}

VMM_ERR_XPORT_SYMBOL(regmap_get_reg_stride);

/**
 * @brief 按映射的格式解析一个寄存器值
 *
 * @details 未配置 parse_val 时返回 VMM_ERR_INVALID；否则调用
 *          format.parse_val() 解析 buf 并写入 *val。
 *
 * @param[in] map 寄存器映射
 * @param[in] buf 保存原始数据的缓冲区
 * @param[out] val 保存解析结果
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示缺少解析函数
 */

int regmap_parse_val(struct regmap *map, const void *buf, uint32_t *val)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!map->format.parse_val) {
        return VMM_ERR_INVALID;
    }

    *val = map->format.parse_val(buf);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(regmap_parse_val);
