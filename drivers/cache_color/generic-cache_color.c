/**
 * Copyright (c) 2017 Paolo Modica.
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
 * @file generic-cache_color.c
 * @author Paolo Modica <p.modica90@gmail.com>
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用缓存着色（cache color）驱动。
 */

#include <libs/bitops.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_ram.h>
#include <vmm_initfn.h>
#include <vmm_stdio.h>

struct generic_cache_color {
    uint32_t first_color_bit;
    uint32_t num_color_bits;
    uint32_t color_order;
};

/**
 * @brief 返回系统支持的缓存颜色数量
 *
 * @details 颜色数为 2 的颜色位数次幂。
 *
 * @param[in] private generic_cache_color 配置
 *
 * @return 缓存颜色数量
 */

static uint32_t generic_num_colors(void *private)
{
    struct generic_cache_color *cc = private;

    return 1 << cc->num_color_bits;
}

/**
 * @brief 返回缓存颜色对应的尺寸阶数
 *
 * @details 每种颜色的覆盖尺寸为 2 的 @c color_order 次幂字节。
 *
 * @param[in] private generic_cache_color 配置
 *
 * @return 颜色尺寸阶数
 */

static uint32_t generic_color_order(void *private)
{
    struct generic_cache_color *cc = private;

    return cc->color_order;
}

/**
 * @brief 判断物理区间是否匹配指定缓存颜色
 *
 * @details 从物理地址中按颜色起始位与颜色位宽提取颜色号，要求区间
 *          长度恰为一种颜色的尺寸且颜色号与请求一致。
 *
 * @param[in] pa 物理地址
 * @param[in] size 区间大小
 * @param[in] color 期望的颜色号
 * @param[in] private generic_cache_color 配置
 *
 * @return 匹配返回 @c TRUE，否则返回 @c FALSE
 */

static bool generic_color_match(physical_addr_t pa, physical_size_t size, uint32_t color, void *private)
{
    struct generic_cache_color *cc         = private;
    uint32_t                    color_mask = (1 << cc->num_color_bits) - 1;
    uint32_t                    color_num  = (pa >> cc->first_color_bit) & color_mask;
    physical_size_t             color_sz   = (physical_size_t)1 << cc->color_order;

    if (size != color_sz) {
        return FALSE;
    }

    if (color != color_num) {
        return FALSE;
    }

    return TRUE;
}

static struct vmm_host_ram_color_ops generic_cache_color_ops = {
    .name        = "generic-cache_color",
    .num_colors  = generic_num_colors,
    .color_order = generic_color_order,
    .color_match = generic_color_match,
};

/**
 * @brief 从设备树读取参数并注册通用缓存着色操作
 *
 * @details 读取颜色起始位、颜色位宽与颜色尺寸阶数，并校验三者均落在
 *          机器字长范围内，最后把操作集注册到主机 RAM 着色框架。
 *
 * @param[in] node 设备树节点
 *
 * @return 成功返回 @c VMM_OK，内存不足返回 @c VMM_ERR_NOMEM，缺少或
 *         非法属性返回 @c VMM_ERR_INVALID，参数超出字长返回
 *         @c VMM_ERR_NODEV
 */

static int __init generic_cache_color_init(vmm_device_tree_node_t *node)
{
    struct generic_cache_color *cc;

    cc = vmm_zalloc(sizeof(*cc));

    if (!cc) {
        return VMM_ERR_NOMEM;
    }

    if (vmm_device_tree_read_u32(node, "first_color_bit", &cc->first_color_bit)) {
        vmm_free(cc);
        return VMM_ERR_INVALID;
    }

    if (vmm_device_tree_read_u32(node, "num_color_bits", &cc->num_color_bits)) {
        vmm_free(cc);
        return VMM_ERR_INVALID;
    }

    if (vmm_device_tree_read_u32(node, "color_order", &cc->color_order)) {
        vmm_free(cc);
        return VMM_ERR_INVALID;
    }

    if (BITS_PER_LONG <= cc->color_order) {
        vmm_free(cc);
        return VMM_ERR_NODEV;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (BITS_PER_LONG <= cc->first_color_bit) {
        vmm_free(cc);
        return VMM_ERR_NODEV;
    }

    if (BITS_PER_LONG <= (cc->first_color_bit + cc->num_color_bits)) {
        vmm_free(cc);
        return VMM_ERR_NODEV;
    }

    vmm_host_ram_set_color_ops(&generic_cache_color_ops, cc);

    return VMM_OK;
}

VMM_INITFN_DECLARE_EARLY(gcache_color, "generic,cache_color", generic_cache_color_init);
