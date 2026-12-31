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
 * @file syscon.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief System Control Driver APIs
 *
 * The source has been largely adapted from Linux
 * include/linux/mfd/syscon.h
 *
 * System Control Driver
 *
 * Copyright (C) 2012 Freescale Semiconductor, Inc.
 * Copyright (C) 2012 Linaro Ltd.
 *
 * Author: Dong Aisheng <dong.aisheng@linaro.org>
 *
 * The original code is licensed under the GPL.
 */

#ifndef __MFD_SYSCON_H__
#define __MFD_SYSCON_H__

#include <vmm_error.h>

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

#ifdef CONFIG_MFD_SYSCON
extern struct regmap *syscon_node_to_regmap(vmm_device_tree_node_t *np);
extern struct regmap *syscon_regmap_lookup_by_compatible(const char *s);
extern struct regmap *syscon_regmap_lookup_by_pdevname(const char *s);
extern struct regmap *syscon_regmap_lookup_by_phandle(vmm_device_tree_node_t *np, const char *property);
#else
/**
 * @brief 未启用 MFD_SYSCON 时按节点取得 syscon regmap 的桩
 *
 * @param[in] np 目标设备节点，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP)`，调用方须用错误指针判断
 */
static inline struct regmap *syscon_node_to_regmap(vmm_device_tree_node_t *np)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP);
}

/**
 * @brief 未启用 MFD_SYSCON 时按 compatible 串查 syscon regmap 的桩
 *
 * @param[in] s compatible 字符串，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP)`
 */
static inline struct regmap *syscon_regmap_lookup_by_compatible(const char *s)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP);
}

/**
 * @brief 未启用 MFD_SYSCON 时按平台设备名查 syscon regmap 的桩
 *
 * @param[in] s 平台设备名，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP)`
 */
static inline struct regmap *syscon_regmap_lookup_by_pdevname(const char *s)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP);
}

/**
 * @brief 未启用 MFD_SYSCON 时按 phandle 属性查 syscon regmap 的桩
 *
 * @param[in] np       引用 syscon 节点的设备的节点，本实现未使用
 * @param[in] property 存放 phandle 的属性名，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP)`
 */
static inline struct regmap */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
syscon_regmap_lookup_by_phandle(vmm_device_tree_node_t *np, const char *property)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOTSUPP);
}
#endif

#endif /* __MFD_SYSCON_H__ */
