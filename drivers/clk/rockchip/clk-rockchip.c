/**
 * @file drivers/clk/rockchip/clk-rockchip.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2013 MundoReader S.L.
 * Author: Heiko Stuebner <heiko@sntech.de>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/**
 * @file clk-rockchip.c
 * @brief Rockchip RK2928 系列门控时钟的公共注册入口。
 *
 * 依据设备树节点的 clock-output-names 属性批量创建门控时钟：每 16 个门控
 * 共享一个 CLKGATE 寄存器，寄存器内按位编号依次对应各输出时钟，最终把
 * 整个时钟数组包装成 onecell 时钟提供者交给通用时钟框架。
 */

#include <linux/clk-provider.h>
#include <linux/clkdev.h>
#include <linux/of.h>
#include <linux/of_address.h>

/*
 * 保护本文件所有门控寄存器读-改-写的全局自旋锁，作为 clock_register_gate
 * 的锁参数传入，保证多核下高位掩码写入不被穿插。
 */
static DEFINE_SPINLOCK(clock_lock);

/*
 * Gate clocks
 */

/**
 * @brief 为一个 RK2928 兼容的门控时钟节点创建全部门控时钟。
 *
 * 流程如下：
 * - 先用 of_property_count_strings 统计 clock-output-names 的条目数；返回负值
 *   表示属性缺失或格式错误，打印错误后直接返回；条目数为 0 时只打印提示。
 * - 映射节点第 0 个寄存器资源作为门控寄存器基址，再分配 onecell 数据与
 *   指针数组；任一分配失败都静默返回，数组分配失败时会先释放外层结构。
 * - 门控标志固定为 CLK_GATE_HIWORD_MASK 与 CLK_GATE_SET_TO_DISABLE，
 *   即写 1 到高 16 位作为写使能掩码、写 1 到低位表示关闭门控。
 * - 逐项读取输出名，名为 reserved 的槽位跳过但仍占一个时钟编号；父时钟名
 *   由 of_clock_get_parent_name 按同一索引取得。
 * - 第 i 个门控落在基址加 4 乘以 i 除以 16 的寄存器上，位号为 i 对 16 取余，
 *   因此寄存器偏移按 16 个门控一组递增。
 * - 所有门控都以全局 clock_lock 作为读改写锁，并统一带 CLK_IGNORE_UNUSED，
 *   避免初始化阶段被时钟框架自动关闭。
 *
 * @param[in] node 设备树中门控时钟控制器的节点。
 *
 * @note 映射返回值未判空，映射失败时仍继续按偏移量计算寄存器地址；另外单
 *       个门控注册失败只触发 WARN_ON，错误指针依旧写入时钟数组并交给
 *       onecell 查找回调。属代码现状，本批仅登记不改。
 */
static void __init rk2928_gate_clock_init(struct device_node *node)
{
    struct clock_onecell_data *clock_data;
    const char                *clock_parent;
    const char                *clock_name;
    void __iomem              *reg;
    void __iomem              *reg_idx;
    int                        flags;
    int                        qty;
    int                        reg_bit;
    int                        clkflags = CLK_SET_RATE_PARENT;
    int                        i;

    qty = of_property_count_strings(node, "clock-output-names");

    if (qty < 0) {
        pr_err("%s: error in clock-output-names %d\n", __func__, qty);
        return;
    }

    if (qty == 0) {
        pr_info("%s: nothing to do\n", __func__);
        return;
    }

    reg        = of_iomap(node, 0);

    clock_data = kzalloc(sizeof(struct clock_onecell_data), GFP_KERNEL);

    if (!clock_data) {
        return;
    }

    clock_data->clks = kzalloc(qty * sizeof(struct clk *), GFP_KERNEL);

    if (!clock_data->clks) {
        kfree(clock_data);
        return;
    }

    flags = CLK_GATE_HIWORD_MASK | CLK_GATE_SET_TO_DISABLE;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < qty; i++) {
        of_property_read_string_index(node, "clock-output-names", i, &clock_name);

        /* ignore empty slots */
        if (!strcmp("reserved", clock_name)) {
            continue;
        }

        clock_parent = of_clock_get_parent_name(node, i);

        /* keep all gates untouched for now */
        clkflags |= CLK_IGNORE_UNUSED;

        reg_idx             = reg + (4 * (i / 16));
        reg_bit             = (i % 16);

        clock_data->clks[i] = clock_register_gate(NULL, clock_name, clock_parent, clkflags, reg_idx, reg_bit, flags, &clock_lock);
        WARN_ON(IS_ERR(clock_data->clks[i]));
    }

    clock_data->clock_num = qty;

    of_clock_add_provider(node, of_clock_src_onecell_get, clock_data);
}

CLK_OF_DECLARE(rk2928_gate, "rockchip,rk2928-gate-clk", rk2928_gate_clock_init);
