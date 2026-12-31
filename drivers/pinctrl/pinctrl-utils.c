/**
 * @file drivers/pinctrl/pinctrl-utils.c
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
 * @file pinctrl-utils.c
 * @author Laxman Dewangan (ldewangan@nvidia.com)
 * @brief pinctrl 驱动侧的映射表构造工具函数
 *
 * @details pinctrl 驱动不必自己拼接 `struct pinctrl_map` 数组，本文件提供五个
 *          导出（`EXPORT_SYMBOL_GPL`）的工具：`pinctrl_utils_reserve_map()` 按
 *          "已用条目 + 本次预留"扩容映射表并把新增槽位清零；
 *          `pinctrl_utils_add_map_mux()` 与 `pinctrl_utils_add_map_configs()`
 *          分别向表尾追加一条 MUX_GROUP 或 CONFIGS 条目，后者会把配置数组
 *          `kmemdup` 一份存进表项，因此调用方可以复用临时缓冲区；
 *          `pinctrl_utils_add_config()` 把单条配置追加进一个 `uint64_t` 数组并
 *          `krealloc` 扩容；`pinctrl_utils_free_map()` 先释放各 CONFIGS 条目持有
 *          的配置副本再释放整张表。
 *          前四个函数都假设调用方维护 `reserved_maps`/`num_maps` 两个游标：
 *          容量不足时 `add_*` 系列用 `WARN_ON` 报 `-ENOSPC` 而不是自动扩容，
 *          必须先调 `pinctrl_utils_reserve_map()`。
 *          本文件是 Linux `drivers/pinctrl/pinctrl-utils.c` 的改编副本。
 */

#include "core.h"
#include "pinctrl-utils.h"
#include <linux/device.h>
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/pinctrl/pinctrl.h>
#include <linux/slab.h>

/**
 * @brief 确保映射表至少还能容纳 `reserve` 条新条目，必要时扩容
 *
 * @details 目标容量取"当前已用条目数 + reserve"；若现有保留容量 `reserved_maps`
 *          已经不小于该值则直接成功返回，不做任何分配。否则用 `krealloc` 把
 *          `*map` 扩到新容量，并把 `[old_num, new_num)` 这段新槽位清零，最后
 *          回写 `*map` 与 `*reserved_maps`。`*num_maps` 保持不变。
 *
 * @param[in]     pctldev       目标 pin controller 设备，仅在分配失败时用作
 *                              `dev_err()` 的日志归属
 * @param[in,out] map           指向映射表指针的指针；扩容后被改写为新缓冲区地址
 * @param[in,out] reserved_maps 已保留（已分配）的条目容量，扩容后更新为新容量
 * @param[in]     num_maps      当前已使用的条目数，本函数只读其值
 * @param[in]     reserve       本次希望额外容纳的条目数
 * @return 容量已足够或扩容成功返回 0；`krealloc()` 失败返回 `-ENOMEM`
 *         并打印 "krealloc(map) failed"
 */
int pinctrl_utils_reserve_map(pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, unsigned reserve)
{
    unsigned            old_num = *reserved_maps;
    unsigned            new_num = *num_maps + reserve;
    struct pinctrl_map *new_map;

    if (old_num >= new_num) {
        return 0;
    }

    new_map = krealloc(*map, sizeof(*new_map) * new_num, GFP_KERNEL);

    if (!new_map) {
        dev_err(pctldev->dev, "krealloc(map) failed\n");
        return -ENOMEM;
    }

    memset(new_map + old_num, 0, (new_num - old_num) * sizeof(*new_map));

    *map           = new_map;
    *reserved_maps = new_num;
    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_utils_reserve_map);

/**
 * @brief 向映射表尾追加一条 MUX_GROUP 条目
 *
 * @details 把 `PIN_MAP_TYPE_MUX_GROUP` 与分组名、功能名写进 `(*map)[*num_maps]`，
 *          然后把条目数自增。条目只保存调用方给的两个字符串指针，不做拷贝，
 *          因此 `group` 与 `function` 必须在映射表整个生命周期内保持有效
 *          （通常来自驱动的静态常量表）。
 *
 * @param[in]     pctldev       目标 pin controller 设备，本函数不使用
 * @param[in,out] map           映射表指针的指针，本函数只写入现有槽位、不重新分配
 * @param[in]     reserved_maps 已保留容量，本函数仅与 `num_maps` 比较以判断是否已满
 * @param[in,out] num_maps      当前条目数；写入后被自增 1
 * @param[in]     group         分组名，存入条目的 `data.mux.group`
 * @param[in]     function      功能名，存入条目的 `data.mux.function`
 * @return 追加成功返回 0；表已满（`num_maps` 等于 `reserved_maps`）时
 *         `WARN_ON` 触发并返回 `-ENOSPC`
 *
 * @note 形参 `pctldev` 在函数体内未被使用，且本函数不会自动扩容，
 *       容量需由调用方事先经 `pinctrl_utils_reserve_map()` 备足。
 *       属代码现状，本批仅登记不改。
 */
int pinctrl_utils_add_map_mux(
    pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, const char *group, const char *function)
{
    if (WARN_ON(*num_maps == *reserved_maps)) {
        return -ENOSPC;
    }

    (*map)[*num_maps].type              = PIN_MAP_TYPE_MUX_GROUP;
    (*map)[*num_maps].data.mux.group    = group;
    (*map)[*num_maps].data.mux.function = function;
    (*num_maps)++;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_utils_add_map_mux);

/**
 * @brief 向映射表尾追加一条 CONFIGS 条目，并复制其配置数组
 *
 * @details 与 `pinctrl_utils_add_map_mux()` 相同的追加流程，额外先用 `kmemdup`
 *          把 `configs` 指向的 `num_configs` 个 64 位配置项复制一份交给表项持有，
 *          因此调用方可以在追加后立即复用或释放自己的临时缓冲区；副本最终由
 *          `pinctrl_utils_free_map()` 释放。条目的 `group_or_pin` 字段是指针类型，
 *          这里直接存入 `group` 所指的字符串，不做拷贝。
 *
 * @param[in]     pctldev       目标 pin controller 设备，本函数不使用
 * @param[in,out] map           映射表指针的指针，本函数只写入现有槽位、不重新分配
 * @param[in]     reserved_maps 已保留容量，用于判断表是否已满
 * @param[in,out] num_maps      当前条目数；追加成功后被自增 1
 * @param[in]     group         被配置对象的名字（分组名或引脚名），存入
 *                              `data.configs.group_or_pin`
 * @param[in]     configs       配置数组首地址，内容会被复制一份
 * @param[in]     num_configs   配置数组的元素个数，决定复制的字节数
 * @param[in]     type          条目类型，通常是 `PIN_MAP_TYPE_CONFIGS_GROUP`
 *                              或 `PIN_MAP_TYPE_CONFIGS_PIN`
 * @return 追加成功返回 0；表已满时 `WARN_ON` 触发并返回 `-ENOSPC`；
 *         配置副本 `kmemdup()` 失败返回 `-ENOMEM`
 *
 * @note 形参 `pctldev` 未被使用；`num_configs` 为 0 时仍会走一次 `kmemdup()`
 *       分配，函数本身不拦截空配置数组。属代码现状，本批仅登记不改。
 */
int pinctrl_utils_add_map_configs(
    pinctrl_device_t *pctldev, struct pinctrl_map **map, unsigned *reserved_maps, unsigned *num_maps, const char *group, uint64_t *configs,
    unsigned num_configs, enum pinctrl_map_type type)
{
    uint64_t *dup_configs;

    if (WARN_ON(*num_maps == *reserved_maps)) {
        return -ENOSPC;
    }

    dup_configs = kmemdup(configs, num_configs * sizeof(*dup_configs), GFP_KERNEL);

    if (!dup_configs) {
        return -ENOMEM;
    }

    (*map)[*num_maps].type                      = type;
    (*map)[*num_maps].data.configs.group_or_pin = group;
    (*map)[*num_maps].data.configs.configs      = dup_configs;
    (*map)[*num_maps].data.configs.num_configs  = num_configs;
    (*num_maps)++;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_utils_add_map_configs);

/**
 * @brief 把一条配置追加进 64 位配置数组，数组按需扩容
 *
 * @details 目标长度为"当前元素数 + 1"，用 `krealloc` 就地扩容 `*configs`，
 *          把 `config` 写入新的末位槽，再回写数组指针与元素数。与
 *          `pinctrl_utils_reserve_map()` 不同，本函数每次只加一条、不做批量预留，
 *          适合在解析设备树属性时逐条累积；批量构造映射表时应改用
 *          `pinctrl_utils_add_map_configs()` 一次性提交。
 *
 * @param[in]     pctldev     目标 pin controller 设备，仅用作 `dev_err()` 的日志归属
 * @param[in,out] configs     指向配置数组指针的指针；扩容后被改写为新缓冲区地址
 * @param[in,out] num_configs 数组当前的元素个数，成功后被加 1
 * @param[in]     config      要追加的单条配置编码（内容由具体控制器定义）
 * @return 追加成功返回 0；`krealloc()` 失败返回 `-ENOMEM`
 *         并打印 "krealloc(configs) failed"
 */
int pinctrl_utils_add_config(pinctrl_device_t *pctldev, uint64_t **configs, unsigned *num_configs, uint64_t config)
{
    unsigned  old_num = *num_configs;
    unsigned  new_num = old_num + 1;
    uint64_t *new_configs;

    new_configs = krealloc(*configs, sizeof(*new_configs) * new_num, GFP_KERNEL);

    if (!new_configs) {
        dev_err(pctldev->dev, "krealloc(configs) failed\n");
        return -ENOMEM;
    }

    new_configs[old_num] = config;

    *configs             = new_configs;
    *num_configs         = new_num;

    return 0;
}

EXPORT_SYMBOL_GPL(pinctrl_utils_add_config);

/**
 * @brief 释放一张映射表及其 CONFIGS 条目持有的配置副本
 *
 * @details 逐条扫描表项，只有 `PIN_MAP_TYPE_CONFIGS_GROUP` 与
 *          `PIN_MAP_TYPE_CONFIGS_PIN` 两类需要额外释放
 *          `data.configs.configs`（由 `pinctrl_utils_add_map_configs()`
 *          复制而来），其余类型直接跳过；遍历结束后释放整张表本身。
 *          表项里的 `group`/`function`/`group_or_pin` 字符串是调用方持有的常量，
 *          本函数不释放。
 *
 * @param[in] pctldev  目标 pin controller 设备，本函数不使用
 * @param[in] map      待释放的映射表首地址，允许为 `NULL`（交给 `kfree`）
 * @param[in] num_maps 表中的条目数，决定遍历上界
 *
 * @note 形参 `pctldev` 未被使用；`for` 循环用 `int i` 与 `unsigned num_maps`
 *       比较，依赖整型提升，条目数超过 `INT_MAX` 时判定不成立。
 *       属代码现状，本批仅登记不改。
 */
void pinctrl_utils_free_map(pinctrl_device_t *pctldev, struct pinctrl_map *map, unsigned num_maps)
{
    int i;

    for (i = 0; i < num_maps; i++) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









switch (map[i].type) {
            case PIN_MAP_TYPE_CONFIGS_GROUP:
            case PIN_MAP_TYPE_CONFIGS_PIN:
                kfree(map[i].data.configs.configs);
                break;

            default:
                break;
        }
    }

    kfree(map);
}

EXPORT_SYMBOL_GPL(pinctrl_utils_free_map);
