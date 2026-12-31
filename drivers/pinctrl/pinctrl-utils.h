/**
 * @file drivers/pinctrl/pinctrl-utils.h
 * @brief 中文简要说明
 */
/*
 * Utils functions to implement the pincontrol driver.
 *
 * Copyright (c) 2013, NVIDIA Corporation.
 *
 * Author: Laxman Dewangan <ldewangan@nvidia.com>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation version 2.
 *
 * This program is distributed "as is" WITHOUT ANY WARRANTY of any kind,
 * whether express or implied; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA
 * 02111-1307, USA
 */

/**
 * @file pinctrl-utils.h
 * @author Laxman Dewangan (ldewangan@nvidia.com)
 * @brief pinctrl 驱动侧映射表构造工具函数的对外声明
 *
 * @details 五个工具的实体都在 `pinctrl-utils.c`，本头文件只给出声明，供具体
 *          pin controller 驱动在 `probe` 里动态拼装映射表时包含：先
 *          `pinctrl_utils_reserve_map()` 备容量，再用
 *          `pinctrl_utils_add_map_mux()` / `pinctrl_utils_add_map_configs()`
 *          逐条追加，`pinctrl_utils_add_config()` 用于把单条配置累积进数组，
 *          出错回退时用 `pinctrl_utils_free_map()` 释放整表及其配置副本。
 *          文件只额外包含 `arch_types.h`，`pinctrl_device_t`、`pinctrl_map`、
 *          `pinctrl_map_type` 等类型依赖包含方先行引入。
 */

#ifndef __PINCTRL_UTILS_H__
#define __PINCTRL_UTILS_H__
#include <arch_types.h>

/** @brief 把映射表扩容到至少"已用条目 + reserve"条，新槽位清零（实现在 `pinctrl-utils.c`） */
int pinctrl_utils_reserve_map(pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, unsigned reserve);

/** @brief 向映射表尾追加一条 MUX_GROUP 条目（实现在 `pinctrl-utils.c`） */
int pinctrl_utils_add_map_mux(
    pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, const char *group, const char *function);

/** @brief 向映射表尾追加一条 CONFIGS 条目，并复制其配置数组（实现在 `pinctrl-utils.c`） */
int pinctrl_utils_add_map_configs(
    pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, const char *group, uint64_t *configs,
    unsigned num_configs, enum pinctrl_map_type type);

/** @brief 把单条配置追加进 64 位配置数组并按需扩容（实现在 `pinctrl-utils.c`） */
int  pinctrl_utils_add_config(pinctrl_device_t *pctldev, uint64_t **configs, unsigned *num_configs, uint64_t config);

/** @brief 释放一张映射表及其 CONFIGS 条目持有的配置副本（实现在 `pinctrl-utils.c`） */
void pinctrl_utils_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps);

#endif /* __PINCTRL_UTILS_H__ */
