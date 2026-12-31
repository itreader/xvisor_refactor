/**
 * Copyright (c) 2019 PT Switch.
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
 * @file rk3399.c
 * @author Andy Dean (acd@kynesim.co.uk)
 * @brief RK3399 SOC specific code
 */

#include <libs/mathlib.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_stdio.h>

#include <cpu_generic_timer.h>
#include <generic_timer.h>

#include <generic_board.h>

#include <linux/clk-provider.h>

/*
 * Initialization functions
 */

/**
 * @brief RK3399 板级 early 阶段初始化
 *
 * @param node 与该板级匹配的设备树节点（未使用）
 *
 * @return 始终返回 VMM_OK
 *
 * @details RK3399 无 early 阶段操作。
 */
static int __init rk3399_early_init(vmm_device_tree_node_t *node)
{
    int rc = VMM_OK;

    return rc;
}

/**
 * @brief RK3399 板级 final 阶段初始化
 *
 * @param node 与该板级匹配的设备树节点（未使用）
 *
 * @return 始终返回 VMM_OK
 *
 * @details 关闭设备树中未被任何驱动使用的时钟。
 */
static int __init rk3399_final_init(vmm_device_tree_node_t *node)
{
    /* Turn off unused clocks */
    clock_disable_unused();

    return VMM_OK;
}

static struct generic_board rk3399_info = {
    .name       = "RK3399",
    .early_init = rk3399_early_init,
    .final_init = rk3399_final_init,
};

GENERIC_BOARD_DECLARE(rk3399, "rockchip,rk3399", &rk3399_info);
