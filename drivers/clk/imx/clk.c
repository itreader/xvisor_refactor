/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 *
 * Adapted from Linux Kernel 3.13.6 arch/arm/mach-imx/clk.c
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
 * @file clk.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Freescale i.MX clock management function helpers
 */

#include "clk.h"
#include <linux/clk.h>
#include <linux/device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

DEFINE_SPINLOCK(imx_ccm_lock);

/**
 * @brief 检查一批刚注册的时钟句柄是否出错
 *
 * 按下标顺序遍历 clks 数组的前 count 项，对每项用 IS_ERR 判断；出错的项
 * 用 pr_err 打印下标与 PTR_ERR 取出的错误码。函数只报告不修改数组，也没有
 * 返回值，因此调用者此后仍可能持有错误指针。
 *
 * @param[in] clks 时钟句柄数组
 * @param[in] count 需要检查的数组元素个数
 */
void __init imx_check_clocks(struct clk *clks[], uint32_t count)
{
    unsigned i;

    for (i = 0; i < count; i++) {
        if (IS_ERR(clks[i])) {
            pr_err("i.MX clk %u: register failed with %ld\n", i, PTR_ERR(clks[i]));
        }
    }
}

/**
 * @brief 按名字从设备树取固定时钟
 *
 * 先拼出 /clocks/ 加名字的节点路径，再取节点、调用
 * of_clock_get_from_provider 取得时钟，最后 of_node_put 释放节点引用。
 * clk 初值为 ERR_PTR(-ENODEV)，所以节点不存在时原样返回该错误指针。
 * 路径缓冲区由本函数申请，取节点后立即释放，不留给调用者。
 *
 * @param[in] name 固定时钟名，用于拼设备树节点路径
 * @return 成功返回时钟句柄；节点缺失时返回 ERR_PTR(-ENODEV)
 *
 * @note 这里的 kmalloc 两个实参顺序写反了，实际以 GFP_KERNEL 的值（即 1）
 *       作为字节数分配，随后 sprintf 会写入远超 1 字节的路径；另外分配失败
 *       时返回 NULL 而不是错误指针，调用者的 IS_ERR 判断会漏掉这一分支。
 *       属代码现状，本批仅登记不改。
 */
static struct clk *__init imx_obtain_fixed_clock_from_dt(const char *name)
{
    uint32_t                            len = 0;
    struct vmm_device_tree_phandle_args phandle;
    struct clk                         *clk = ERR_PTR(-ENODEV);
    char                               *path;

    len = strlen(name) + strlen("/clocks/") + 1;

    if (NULL == (path = kmalloc(GFP_KERNEL, len))) {
        vmm_printf(
            "Failed to allocate fixed clock \"%s\" path "
            "string\n",
            name);
        return NULL;
    }

    sprintf(path, "/clocks/%s", name);

    phandle.np = vmm_device_tree_getnode(path);
    kfree(path);

    if (phandle.np) {
        clk = of_clock_get_from_provider(&phandle);
        of_node_put(phandle.np);
    }

    return clk;
}

/**
 * @brief 优先取设备树时钟，取不到再回退成固定频率时钟
 *
 * 先调用 imx_obtain_fixed_clock_from_dt 按名字查找；仅当它返回错误指针时，
 * 才用给定频率通过 imx_clock_fixed 现场注册一个根时钟。
 *
 * @param[in] name 时钟名
 * @param[in] rate 回退时钟的频率（Hz）
 * @return 时钟句柄；两条路径都失败时返回对应的错误指针
 *
 * @note 设备树查找在内存分配失败时返回 NULL，此处用 IS_ERR 判不出来，会把
 *       NULL 当成成功结果继续返回。属代码现状，本批仅登记不改。
 */
struct clk *__init imx_obtain_fixed_clock(const char *name, uint64_t rate)
{
    struct clk *clk;

    clk = imx_obtain_fixed_clock_from_dt(name);

    if (IS_ERR(clk)) {
        clk = imx_clock_fixed(name, rate);
    }

    return clk;
}

/**
 * @brief CCM_CSCMR1 中 aclock_podf 字段写值与读值的换算掩码
 *
 * 该字段的写值、读值与实际分频比并非恒等关系，对应关系为：写值 3b'000
 * 读值 3b'110 分频 7；写值 3b'001 读值 3b'111 分频 8；写值 3b'010 读值
 * 3b'100 分频 5；写值 3b'011 读值 3b'101 分频 6；写值 3b'100 读值 3b'010
 * 分频 3；写值 3b'101 读值 3b'011 分频 4；写值 3b'110 读值 3b'000 分频 1；
 * 写值 3b'111 读值 3b'001 分频 2（缺省值）。
 *
 * 掩码 0x00600000 落在第 21、22 两位上，异或它即可在写编码与读编码之间互换。
 */
#define CSCMR1_FIXUP 0x00600000

/**
 * @brief 在 CCM_CSCMR1 的写编码与读编码之间互换
 *
 * 对调用者给出的寄存器值就地异或 CSCMR1_FIXUP，翻转第 21、22 位，从而把
 * 分频字段的写值映射成读值（或反向映射）。函数无返回值，末尾的 return
 * 只是显式结束。
 *
 * @param[in,out] val 指向待换算的寄存器值，换算结果原地写回
 */
void imx_cscmr1_fixup(uint32_t *val)
{
    *val ^= CSCMR1_FIXUP;
    return;
}
