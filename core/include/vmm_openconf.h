/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file vmm_openconf.h
 * @author Anup Patel (anup@brainfault.org)
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief OpenConf 配置选项的预处理辅助宏
 *
 * @details 提供在 C 代码和预处理条件中判断 CONFIG_* 选项是否启用的宏，
 *          同时支持内置选项和带 _MODULE 后缀的模块选项。
 *
 * This file is adapted from Linux kernel version 3.18 header:
 * include/linux/kconfig.h
 */

#ifndef __VMM_OPENCONF_H__
#define __VMM_OPENCONF_H__

/*
 * 用于在 C/CPP 表达式中判断 CONFIG_ 选项的辅助宏。这些宏只适用于
 * 布尔型（启用/未启用）选项。
 */

/*
 * 要让一个“可能未定义”的参数同时适用于 C 和预处理条件并不简单。
 * 以 "#define CONFIG_BOOGER 1" 为例：展开时会先匹配占位符宏，把
 * "0," 作为 arg1 插入，形成三元组 (0, 1, 0)，最后一步取第 2 个
 * 参数（值为 1）。当 CONFIG_BOOGER 未定义时，得到 (... 1, 0)，
 * 最后一步取第 2 个参数，结果为 0。
 */
#define __ARG_PLACEHOLDER_1                    0,                                          /**< 配置宏值为 1 时使用的占位符 */
#define config_enabled(cfg)                    _config_enabled(cfg)                        /**< 判断配置宏 cfg 是否定义为 1 */
#define _config_enabled(value)                 __config_enabled(__ARG_PLACEHOLDER_##value) /**< 把 value 与占位符前缀拼接 */
#define __config_enabled(arg1_or_junk)         ___config_enabled(arg1_or_junk 1, 0)        /**< 生成带默认值 "1, 0" 的参数列表 */
#define ___config_enabled(__ignored, val, ...) val /**< 忽略第 1 个参数，取第 2 个参数作为结果 */

/**
 * @brief 判断选项是否启用（内置或模块形式）
 *
 * 当 option 或 option##_MODULE 定义为 1 时结果为 1，否则为 0。
 * 对布尔选项等价于“内置或模块”任一启用。
 *
 * @param option 配置宏名称（如 CONFIG_FOO）
 * @return 启用返回 1，未启用返回 0
 * @note OpenConf 以 "#define CONFIG_FOO 1" 的形式表示启用，未启用时
 *       不定义该宏。
 */
#define IS_ENABLED(option)                     (config_enabled(option) || config_enabled(option##_MODULE))

/**
 * @brief 判断选项是否以内置形式启用
 *
 * @param option 配置宏名称（如 CONFIG_FOO）
 * @return option 定义为 1 时返回 1，否则返回 0
 * @note 对布尔选项，本宏等价于 IS_ENABLED(option)。
 */
#define IS_BUILTIN(option)                     config_enabled(option)

/**
 * @brief 判断选项是否以模块形式启用
 *
 * @param option 配置宏名称（如 CONFIG_FOO）
 * @return option##_MODULE 定义为 1 时返回 1，否则返回 0
 */
#define IS_MODULE(option)                      config_enabled(option##_MODULE)

#endif /* __VMM_OPENCONF_H__ */
