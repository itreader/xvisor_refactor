/**
 * @file drivers/pinctrl/devicetree.h
 * @brief 中文简要说明
 */
/*
 * Internal interface to pinctrl device tree integration
 *
 * Copyright (C) 2012 NVIDIA CORPORATION. All rights reserved.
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
 * @file devicetree.h
 * @author NVIDIA CORPORATION
 * @brief pinctrl 与设备树对接的内部接口
 *
 * @details 本头文件只被 `drivers/pinctrl/` 内部包含。`CONFIG_OF` 打开时给出五个
 *          真实原型（实现在 `devicetree.c`）：`pinctrl_device_tree_has_hogs()`
 *          查询某 pin controller 是否声明了需要长期占用的 hog 节点，
 *          `pinctrl_device_tree_to_map()` 把设备的 pinctrl-0/-1… 属性解析成
 *          映射表并挂到 `struct pinctrl` 的 `dt_maps` 链上，
 *          `pinctrl_device_tree_free_maps()` 释放这些动态解析出来的映射块，
 *          `pinctrl_count_index_with_args()` 与 `pinctrl_parse_index_with_args()`
 *          是通用的"按下标读取 phandle 加参数"属性访问器，供 pinctrl 驱动自己的
 *          设备树解析复用；关闭时给出同名 `static inline` 桩——hog 查询恒为假、
 *          映射转换恒返回 0、释放为空体、两个属性访问器恒返回 `-ENODEV`，
 *          使无设备树的板子共用同一份核心代码。本文件没有包含保护宏，
 *          也没有任何 `#include`，仅前置声明 `struct of_phandle_args`。
 */

struct of_phandle_args;

#ifdef CONFIG_OF

/** @brief 查询本 pin controller 的设备树节点是否带有需要占用的 pin hog（实现在 `devicetree.c`） */
bool pinctrl_device_tree_has_hogs(pinctrl_device_t *pctldev);

/** @brief 释放本设备所有由设备树动态解析出来的映射块（实现在 `devicetree.c`） */
void pinctrl_device_tree_free_maps(struct pinctrl *p);

/** @brief 把设备的设备树 pinctrl 属性解析并注册成内部映射表（实现在 `devicetree.c`） */
int  pinctrl_device_tree_to_map(struct pinctrl *p, pinctrl_device_t *pctldev);

/** @brief 统计设备树节点里某属性可解析出的带参 phandle 条目数（实现在 `devicetree.c`） */
int pinctrl_count_index_with_args(const struct device_node *np, const char *list_name);

/** @brief 按下标取出设备树属性里第 `index` 个 phandle 及其参数（实现在 `devicetree.c`） */
int pinctrl_parse_index_with_args(const struct device_node *np, const char *list_name, int index, struct of_phandle_args *out_args);

#else

/**
 * @brief 无设备树时的空实现：任何 pin controller 都没有 hog
 *
 * @param[in] pctldev 目标 pin controller 设备，本桩不使用
 * @return 恒返回 `false`
 */
static inline bool pinctrl_device_tree_has_hogs(pinctrl_device_t *pctldev)
{
    return false;
}

/**
 * @brief 无设备树时的空实现：设备树到映射表的转换直接成功
 *
 * @details 没有设备树时映射表由板级代码静态提供，核心据此认为无需再做解析。
 *
 * @param[in]     p       本设备的 pinctrl 句柄，本桩不使用
 * @param[in]     pctldev 目标 pin controller 设备，本桩不使用
 * @return 恒返回 0（视为转换成功）
 */
static inline int pinctrl_device_tree_to_map(struct pinctrl *p, pinctrl_device_t *pctldev)
{
    return 0;
}

/**
 * @brief 无设备树时的空实现：没有动态映射块需要释放
 *
 * @param[in] p 本设备的 pinctrl 句柄，本桩不使用
 */
static inline void pinctrl_device_tree_free_maps(struct pinctrl *p) {}

/**
 * @brief 无设备树时的空实现：属性条目计数恒失败
 *
 * @param[in] np        设备树节点，本桩不使用
 * @param[in] list_name 属性名，本桩不使用
 * @return 恒返回 `-ENODEV`（本构建无设备树支持）
 */
static inline int pinctrl_count_index_with_args(const struct device_node *np, const char *list_name)
{
    return -ENODEV;
}

/**
 * @brief 无设备树时的空实现：按下标取属性条目恒失败
 *
 * @param[in]  np        设备树节点，本桩不使用
 * @param[in]  list_name 属性名，本桩不使用
 * @param[in]  index     条目标下标，本桩不使用
 * @param[out] out_args  输出用的 phandle 参数结构，本桩不写入
 * @return 恒返回 `-ENODEV`（本构建无设备树支持）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int pinctrl_parse_index_with_args(const struct device_node *np, const char *list_name, int index, struct of_phandle_args *out_args)
{
    return -ENODEV;
}

#endif
