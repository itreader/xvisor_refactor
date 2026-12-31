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
 * @file clk-bulk.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief generic clocking bulk APIs
 *
 * Adapted from linux/drivers/clk/clk-bulk.c
 *
 * Copyright 2017 NXP
 *
 * Dong Aisheng <aisheng.dong@nxp.com>
 *
 * The original source is licensed under GPL.
 */

#include <drv/clk.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_modules.h>

/**
 * @brief 逆序释放一组批量获取的时钟
 *
 * 循环条件是先自减再比较，因此从表项最后一项（下标 num_clocks 减一）开始，
 * 一直到下标 0 为止逐个调用 clock_put 递减引用计数，并把表项里的 clk 指针
 * 清成 NULL。逆序释放与被获取的顺序相反，符合资源栈式回收的惯例；表项置空
 * 则保证调用方之后不会拿着已经释放的句柄再次操作。
 *
 * @param[in] num_clocks 表项个数；传 0 时自减得 -1，循环不执行
 * @param[in,out] clks 批量时钟描述表，函数返回后各项 clk 均为 NULL
 */
void clock_bulk_put(int num_clocks, struct clock_bulk_data *clks)
{
    while (--num_clocks >= 0) {
        clock_put(clks[num_clocks].clk);
        clks[num_clocks].clk = NULL;
    }
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_put);

/**
 * @brief 按 ID 批量获取一组时钟句柄
 *
 * 分两趟扫描：第一趟把表中所有 clk 清成 NULL，使失败时表内不残留野指针；
 * 第二趟逐项用 clock_get 按 dev 与 id 查找时钟。某一项取到错误指针时，先用
 * vmm_lerror 带上设备名打印出错的 ID 与错误码，把该项 clk 复位为 NULL，然后
 * 跳到 err 处调用 clock_bulk_put 释放前面已经成功取得的 i 项（下标 0 到 i-1），
 * 所以失败返回时调用方不持有任何时钟引用。
 *
 * @param[in] dev 申请时钟的设备，用于名称匹配与日志前缀
 * @param[in] num_clocks 表项个数
 * @param[in,out] clks 批量时钟描述表，成功时每项 clk 被填成有效句柄
 * @return 全部获取成功返回 0；否则返回失败那一项的错误码（已由错误指针展开）
 */
int clock_bulk_get(vmm_device_t *dev, int num_clocks, struct clock_bulk_data *clks)
{
    int ret;
    int i;

    for (i = 0; i < num_clocks; i++) {
        clks[i].clk = NULL;
    }

    for (i = 0; i < num_clocks; i++) {
        clks[i].clk = clock_get(dev, clks[i].id);

        if (VMM_IS_ERR(clks[i].clk)) {
            ret = VMM_PTR_ERR(clks[i].clk);
            vmm_lerror(dev->name, "Failed to get clk '%s': %d\n", clks[i].id, ret);
            clks[i].clk = NULL;
            goto err;
        }
    }

    return 0;

err:
    clock_bulk_put(i, clks);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_get);

#ifdef CONFIG_HAVE_CLK_PREPARE

/**
 * @brief 逆序撤销一组时钟的 prepare
 *
 * 与 clock_bulk_prepare 严格对称：从最后一项往前逐项调用 clock_unprepare，
 * 依赖时钟框架内部按引用计数决定是否真正断电。本函数可能睡眠，因此必须在
 * 可睡眠上下文调用，这一点与只写门控寄存器的 clock_bulk_disable 不同。
 *
 * @param[in] num_clocks 表项个数；传 0 时循环不执行
 * @param[in] clks 待撤销 prepare 的批量时钟描述表
 */
void clock_bulk_unprepare(int num_clocks, const struct clock_bulk_data *clks)
{
    while (--num_clocks >= 0) {
        clock_unprepare(clks[num_clocks].clk);
    }
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_unprepare);

/**
 * @brief 按顺序 prepare 一组时钟
 *
 * 从头到尾逐项调用 clock_prepare，一旦某一项返回非 0 就用 vmm_lerror 打印
 * 出错时钟的 ID 与错误码，跳到 err 处调用 clock_bulk_unprepare 撤销下标
 * 0 到 i-1 已经 prepare 成功的项，再把该错误码原样返回。本函数可能睡眠，
 * 与不会睡眠的 clock_bulk_enable 区分开。
 *
 * @param[in] num_clocks 表项个数
 * @param[in] clks 待 prepare 的批量时钟描述表
 * @return 全部成功返回 0；否则返回第一个失败项的错误码（负值）
 */
int clock_bulk_prepare(int num_clocks, const struct clock_bulk_data *clks)
{
    int ret;
    int i;

    for (i = 0; i < num_clocks; i++) {
        ret = clock_prepare(clks[i].clk);

        if (ret) {
            vmm_lerror(__func__, "Failed to prepare clk '%s': %d\n", clks[i].id, ret);
            goto err;
        }
    }

    return 0;

err:
    clock_bulk_unprepare(i, clks);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_prepare);

#endif /* CONFIG_HAVE_CLK_PREPARE */

/**
 * @brief 逆序关闭一组时钟的门控
 *
 * 从最后一项往前逐项调用 clock_disable，递减每个时钟的使能计数，计数归零时
 * 由具体时钟驱动写门控寄存器。本函数不允许睡眠，且按约定必须在
 * clock_bulk_unprepare 之前调用。
 *
 * @param[in] num_clocks 表项个数；传 0 时循环不执行
 * @param[in] clks 待关闭门控的批量时钟描述表
 */
void clock_bulk_disable(int num_clocks, const struct clock_bulk_data *clks)
{

    while (--num_clocks >= 0) {
        clock_disable(clks[num_clocks].clk);
    }
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_disable);

/**
 * @brief 按顺序打开一组时钟的门控
 *
 * 从头到尾逐项调用 clock_enable，某项失败时用 vmm_lerror 打印出错的时钟 ID
 * 与错误码，跳到 err 处调用 clock_bulk_disable 关闭下标 0 到 i-1 已经使能的
 * 项，避免部分使能造成的半开状态，最后返回该错误码。本函数不允许睡眠。
 *
 * @param[in] num_clocks 表项个数
 * @param[in] clks 待打开门控的批量时钟描述表
 * @return 全部成功返回 0；否则返回第一个失败项的错误码（负值）
 */
int clock_bulk_enable(int num_clocks, const struct clock_bulk_data *clks)
{
    int ret;
    int i;

    for (i = 0; i < num_clocks; i++) {
        ret = clock_enable(clks[i].clk);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret) {
            vmm_lerror(__func__, "Failed to enable clk '%s': %d\n", clks[i].id, ret);
            goto err;
        }
    }

    return 0;

err:
    clock_bulk_disable(i, clks);

    return ret;
}

VMM_ERR_XPORT_SYMBOL(clock_bulk_enable);
