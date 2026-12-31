/**
 * @file drivers/clk/clk-conf.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWid
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski for Xvisor port.
 *
 * Copyright (C) 2014 Samsung Electronics Co., Ltd.
 * Sylwester Nawrocki <s.nawrocki@samsung.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * @file clk-conf.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Device tree clock configuration helper.
 */

#include <drv/clk-provider.h>
#include <drv/clk.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

/**
 * @brief 按设备树属性设置一组时钟的父级
 *
 * 先用 count_phandle_with_args 统计 assigned-clock-parents 属性的项数，然后
 * 逐项处理：解析第 index 个父级 phandle，空项（NOENT）直接跳过，其它错误则
 * 立刻返回；若解析出的节点就是本节点且 clock_supplier 为假，说明该时钟由
 * 本节点自己提供，按约定直接返回 0 结束；否则取父时钟，再按同一下标解析
 * assigned-clocks 得到目标时钟，调用 clock_set_parent 改父级（失败只打印
 * 日志并继续），最后成对 clock_put 释放父时钟与目标时钟的引用。出错路径
 * 统一跳到 err，只释放已经拿到的父时钟引用。
 *
 * @param[in] node 提供属性描述的设备树节点
 * @param[in] clock_supplier 为真表示本节点也可能是时钟提供者，此时不因
 *                           父级项指向自身而提前返回
 * @return 0 表示处理完毕（含空项与自引用跳过）；解析失败时返回 phandle
 *         解析的错误码，取时钟失败时返回 VMM_ERR_FAIL
 *
 * @note 项数统计返回 VMM_ERR_INVALID 时只打印一行日志，随后循环体不执行、
 *       函数按成功返回 0，属性错误被吞掉。属代码现状，本批仅登记不改。
 */
static int __set_clock_parents(vmm_device_tree_node_t *node, bool clock_supplier)
{
    struct vmm_device_tree_phandle_args clkspec;
    int                                 index, rc, num_parents;
    struct clk                         *clk, *pclk;
    const char                         *list_name  = "assigned-clock-parents";
    const char                         *cells_name = "#clock-cells";

    num_parents                                    = vmm_device_tree_count_phandle_with_args(node, list_name, cells_name);

    if (num_parents == VMM_ERR_INVALID) {
        vmm_printf(
            "clk: invalid value of clock-parents property at "
            "%s\n",
            node->name);
    }

    for (index = 0; index < num_parents; index++) {
        rc = vmm_device_tree_parse_phandle_with_args(node, list_name, cells_name, index, &clkspec);

        if (rc < 0) {
            /* skip empty (null) phandles */
            if (rc == VMM_ERR_NOENT) {
                continue;
            } else {
                return rc;
            }
        }

        if (clkspec.np == node && !clock_supplier) {
            return 0;
        }

        pclk = of_clock_get_from_provider(&clkspec);

        if (VMM_IS_ERR_VALUE(pclk)) {
            vmm_printf(
                "clk: couldn't get parent clock %d for "
                "%s\n",
                index, node->name);
            return VMM_ERR_FAIL;
        }

        rc = vmm_device_tree_parse_phandle_with_args(node, "assigned-clocks", cells_name, index, &clkspec);

        if (rc < 0) {
            goto err;
        }

        if (clkspec.np == node && !clock_supplier) {
            rc = 0;
            goto err;
        }

        clk = of_clock_get_from_provider(&clkspec);

        if (VMM_IS_ERR_VALUE(clk)) {
            vmm_printf(
                "clk: couldn't get parent clock %d for "
                "%s\n",
                index, node->name);
            rc = VMM_ERR_FAIL;
            goto err;
        }

        rc = clock_set_parent(clk, pclk);

        if (rc < 0) {
            vmm_printf("clk: failed to reparent %s to %s: %d\n", __clock_get_name(clk), __clock_get_name(pclk), rc);
        }

        clock_put(clk);
        clock_put(pclk);
    }

    return 0;
err:
    clock_put(pclk);
    return rc;
}

/**
 * @brief 按设备树属性设置一组时钟的频率
 *
 * 以 rate_idx 递增的方式反复用 read_u32_atindex 读取 assigned-clock-rates
 * 的第 rate_idx 项，读失败即认为列表结束并跳出循环；速率为 0 时跳过该项；
 * 其余情况按下标 index 从 assigned-clocks 解析对应的时钟，遇到空项跳过，
 * 遇到指向本节点且 clock_supplier 为假的项则直接返回 0，否则取时钟并调用
 * clock_set_rate 设置频率（失败只打印日志），最后 clock_put 释放引用并在
 * 循环末尾把 index 加一。rate_idx 只随读取推进，index 只随成功下发推进。
 *
 * @param[in] node 提供属性描述的设备树节点
 * @param[in] clock_supplier 为真表示本节点也可能是时钟提供者，自引用项不
 *                           触发提前返回
 * @return 0 表示速率列表已遍历完；phandle 解析或取时钟失败时返回相应负值
 *
 * @note 速率为 0 与 phandle 为空这两个 continue 分支都跳过了循环末尾的
 *       index 自增，而 rate_idx 已经前进，后续速率会配到 assigned-clocks 里
 *       错位的时钟上。属代码现状，本批仅登记不改。
 */
static int __set_clock_rates(vmm_device_tree_node_t *node, bool clock_supplier)
{
    struct vmm_device_tree_phandle_args clkspec;
    int                                 rate_idx = 0;
    int                                 rc, index = 0;
    struct clk                         *clk;
    uint32_t                            rate;

    for (;;) {
        rc = vmm_device_tree_read_u32_atindex(node, "assigned-clock-rates", &rate, rate_idx);

        if (VMM_OK != rc) {
            break;
        }

        ++rate_idx;

        if (!rate) {
            continue;
        }

        rc = vmm_device_tree_parse_phandle_with_args(node, "assigned-clocks", "#clock-cells", index, &clkspec);

        if (rc < 0) {
            /* skip empty (null) phandles */
            if (rc == VMM_ERR_NOENT) {
                continue;
            } else {
                return rc;
            }
        }

        if (clkspec.np == node && !clock_supplier) {
            return 0;
        }

        clk = of_clock_get_from_provider(&clkspec);

        if (VMM_IS_ERR_VALUE(clk)) {
            vmm_printf("clk: couldn't get clock %d for %s\n", index, node->name);
            return VMM_PTR_ERR(clk);
        }

        rc = clock_set_rate(clk, rate);

        if (rc < 0) {
            vmm_printf("clk: couldn't set %s clock rate: %d\n", __clock_get_name(clk), rc);
        }

        clock_put(clk);
        index++;
    }

    return 0;
}

/**
 * @brief 解析并应用 assigned-clocks 相关的默认配置
 *
 * 空节点直接返回 0；否则先调用 __set_clock_parents 完成父级切换，失败就
 * 立即返回该错误码，不再改频率，再调用 __set_clock_rates 下发速率，并把
 * 它的返回值作为本函数的返回值。父级必须先于速率设置，因为速率折算依赖
 * 当前父级的频率。
 *
 * @param[in] node 要应用时钟配置的设备树节点
 * @param[in] clock_supplier 为真表示 node 自身也可能是 assigned-clocks 或
 *                           assigned-clock-parents 中所列时钟的提供者
 * @return 0 表示全部应用成功；负值表示父级或速率设置阶段返回的错误码
 */
int of_clock_set_defaults(vmm_device_tree_node_t *node, bool clock_supplier)
{
    int rc;

    if (!node) {
        return 0;
    }

    rc = __set_clock_parents(node, clock_supplier);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc < 0) {
        return rc;
    }

    return __set_clock_rates(node, clock_supplier);
}

VMM_ERR_XPORT_SYMBOL_GPL(of_clock_set_defaults);
