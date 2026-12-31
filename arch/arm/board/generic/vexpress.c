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
 * @file vexpress.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief vexpress board specific code
 */

#include <vmm_device_tree.h>
#include <vmm_error.h>

#include <generic_board.h>

#include <linux/amba/bus.h>
#include <linux/amba/clcd.h>
#include <linux/vexpress.h>

#include <versatile/clcd.h>

/*
 * Global board context
 */

static struct vexpress_config_func *muxfpga_func;
static struct vexpress_config_func *dvimode_func;

/*
 * CLCD support.
 */

/**
 * @brief 使能 VExpress 板级的 CLCD 显示控制器
 *
 * @param fb 待使能的 CLCD 帧缓冲设备（当前未使用）
 *
 * @details 通过 vexpress config 框架配置显示输出通路：向 muxfpga
 *          功能（全局 muxfpga_func）偏移 0 写入 0，再向 dvimode
 *          功能（全局 dvimode_func）偏移 0 写入 2，即完成 FPGA 通路切换
 *          与 DVI 模式设置；两处的返回值均未检查，且该接口可能睡眠，
 *          只允许在可阻塞上下文调用。
 */
static void vexpress_clcd_enable(struct clcd_fb *fb)
{
    vexpress_config_write(muxfpga_func, 0, 0);
    vexpress_config_write(dvimode_func, 0, 2);
}

/**
 * @brief 初始化 VExpress 板级的 CLCD 帧缓冲
 *
 * @param fb CLCD 帧缓冲设备，其 panel 字段在此被填写
 * @return 未找到 "XVGA" 面板时返回 VMM_ERR_INVALID，否则返回
 *         versatile_clcd_setup_dma() 的返回值
 *
 * @details 选用 "XVGA" 面板，按 1024 x 768、每像素 2 字节
 *          （共 1572864 字节）准备 DMA 帧缓冲。
 */
static int vexpress_clcd_setup(struct clcd_fb *fb)
{
    uint64_t framesize = 1024 * 768 * 2;

    fb->panel          = versatile_clcd_get_panel("XVGA");

    if (!fb->panel) {
        return VMM_ERR_INVALID;
    }

    return versatile_clcd_setup_dma(fb, framesize);
}

static struct clcd_board clcd_system_data = {
    .name   = "VExpress",
    .caps   = CLCD_CAP_5551 | CLCD_CAP_565,
    .check  = clcdfb_check,
    .decode = clcdfb_decode,
    .enable = vexpress_clcd_enable,
    .setup  = vexpress_clcd_setup,
    .remove = versatile_clcd_remove,
};

/*
 * Initialization functions
 */

/**
 * @brief VExpress 板级 early 阶段初始化
 *
 * @param node 匹配到的设备树节点；函数内部会将其重新赋值为依次查找到的
 *             muxfpga、dvimode、pl111 节点，传入的节点指针本身未被使用
 * @return 全部功能句柄获取成功时返回 0；muxfpga 或 dvimode 对应的设备树
 *         节点缺失、或 vexpress_config_func_get_by_node() 未取得句柄时
 *         返回 VMM_ERR_NODEV
 *
 * @details 先完成 sysreg 的早期映射，再依次查找 "arm,vexpress-muxfpga"、
 *          "arm,vexpress-dvimode" 节点并保存其 config 功能句柄（用于
 *          显示输出路由），最后把板级 CLCD 系统数据挂到 "arm,pl111"
 *          节点上供后续驱动探测使用；CLCD 节点缺失不算错误。
 */
static int __init vexpress_early_init(vmm_device_tree_node_t *node)
{
    /* Sysreg early init */
    vexpress_sysreg_of_early_init();

    /* Determine muxfpga function */
    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,vexpress-muxfpga");

    if (!node) {
        return VMM_ERR_NODEV;
    }

    muxfpga_func = vexpress_config_func_get_by_node(node);
    vmm_device_tree_dref_node(node);

    if (!muxfpga_func) {
        return VMM_ERR_NODEV;
    }

    /* Determine dvimode function */
    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,vexpress-dvimode");

    if (!node) {
        return VMM_ERR_NODEV;
    }

    dvimode_func = vexpress_config_func_get_by_node(node);
    vmm_device_tree_dref_node(node);

    if (!dvimode_func) {
        return VMM_ERR_NODEV;
    }

    /* Setup CLCD (before probing) */
    node = vmm_device_tree_find_compatible(NULL, NULL, "arm,pl111");

    if (node) {
        node->system_data = &clcd_system_data;
    }

    vmm_device_tree_dref_node(node);

    return 0;
}

/**
 * @brief VExpress 板级 final 阶段初始化
 *
 * @param node 匹配到的设备树节点（当前未使用）
 * @return 始终返回 VMM_OK
 *
 * @details 该板没有需要在 final 阶段完成的额外工作。
 */
static int __init vexpress_final_init(vmm_device_tree_node_t *node)
{
    /* Nothing to do here. */
    return VMM_OK;
}

static struct generic_board vexpress_info = {
    .name       = "VExpress",
    .early_init = vexpress_early_init,
    .final_init = vexpress_final_init,
};

GENERIC_BOARD_DECLARE(vexpress, "arm,vexpress", &vexpress_info);
