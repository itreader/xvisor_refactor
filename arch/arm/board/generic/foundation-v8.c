/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file foundation-v8.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Foundation v8 board specific code
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>

#include <generic_board.h>

#include <linux/amba/bus.h>
#include <linux/amba/clcd.h>

#include <versatile/clcd.h>

/*
 * CLCD support.
 */

/**
 * @brief 使能 Foundation-v8 板级的 CLCD 显示控制器
 *
 * @param fb 待使能的 CLCD 帧缓冲设备（当前未使用）
 *
 * @details 该板无需额外的使能动作，保留为空实现。
 */
static void foundation_v8_clcd_enable(struct clcd_fb *fb)
{
    /* Nothing to do here. */
}

/**
 * @brief 初始化 Foundation-v8 板级的 CLCD 帧缓冲
 *
 * @param fb CLCD 帧缓冲设备，其 panel 字段在此被填写
 * @return 未找到 "XVGA" 面板时返回 VMM_ERR_INVALID，否则返回
 *         versatile_clcd_setup_dma() 的返回值
 *
 * @details 选用 "XVGA" 面板，按 1024 x 768、每像素 2 字节
 *          （共 1572864 字节）准备 DMA 帧缓冲。
 */
static int foundation_v8_clcd_setup(struct clcd_fb *fb)
{
    uint64_t framesize = 1024 * 768 * 2;

    fb->panel          = versatile_clcd_get_panel("XVGA");

    if (!fb->panel) {
        return VMM_ERR_INVALID;
    }

    return versatile_clcd_setup_dma(fb, framesize);
}

static struct clcd_board clcd_system_data = {
    .name   = "Foundation-v8",
    .caps   = CLCD_CAP_5551 | CLCD_CAP_565,
    .check  = clcdfb_check,
    .decode = clcdfb_decode,
    .enable = foundation_v8_clcd_enable,
    .setup  = foundation_v8_clcd_setup,
    .remove = versatile_clcd_remove,
};

/*
 * Initialization functions
 */

/**
 * @brief Foundation-v8 板级 early 阶段初始化
 *
 * @param node 匹配到的设备树节点；函数内部会将其重新赋值为查找到的
 *             "arm,pl111" 节点，传入的节点指针本身未被使用
 * @return 始终返回 0（成功）
 *
 * @details 在设备树中查找 CLCD 控制器节点（compatible 为 "arm,pl111"），
 *          把板级 CLCD 系统数据挂到该节点上，供随后的驱动探测使用；
 *          未找到节点时 vmm_device_tree_dref_node() 对 NULL 亦安全。
 */
static int __init foundation_v8_early_init(vmm_device_tree_node_t *node)
{
    /* Setup CLCD (before probing) */
    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,pl111");

    if (node) {
        node->system_data = &clcd_system_data;
    }

    vmm_device_tree_dref_node(node);

    return 0;
}

/**
 * @brief Foundation-v8 板级 final 阶段初始化
 *
 * @param node 匹配到的设备树节点（当前未使用）
 * @return 始终返回 VMM_OK
 *
 * @details 该板没有需要在 final 阶段完成的额外工作。
 */
static int __init foundation_v8_final_init(vmm_device_tree_node_t *node)
{
    /* Nothing to do here. */
    return VMM_OK;
}

static struct generic_board foundation_v8_info = {
    .name       = "Foundation-v8",
    .early_init = foundation_v8_early_init,
    .final_init = foundation_v8_final_init,
};

GENERIC_BOARD_DECLARE(fv8, "arm,foundation-v8", &foundation_v8_info);
