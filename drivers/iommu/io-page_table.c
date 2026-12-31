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
 * @file io-page_table.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Linux-like generic page table allocator for IOMMUs.
 *
 * The source has been largely adapted from Linux
 * drivers/iommu/io-page_table.c
 *
 * Copyright (C) 2014 ARM Limited
 *
 * Author: Will Deacon <will.deacon@arm.com>
 *
 * The original code is licensed under the GPL.
 */

#include "io-page_table.h"

static const struct io_page_table_init_fns *io_page_table_init_table[IO_PGTABLE_NUM_FMTS] = {
#ifdef CONFIG_IOMMU_IO_PGTABLE_LPAE
    [ARM_32_LPAE_S1] = &io_page_table_arm_32_lpae_s1_init_fns,
    [ARM_32_LPAE_S2] = &io_page_table_arm_32_lpae_s2_init_fns,
    [ARM_64_LPAE_S1] = &io_page_table_arm_64_lpae_s1_init_fns,
    [ARM_64_LPAE_S2] = &io_page_table_arm_64_lpae_s2_init_fns,
#endif
#ifdef CONFIG_IOMMU_IO_PGTABLE_ARMV7S
    [ARM_V7S] = &io_page_table_arm_v7s_init_fns,
#endif
};

/**
 * @brief 按页表格式分配一个 IO 页表实例并返回其操作集
 *
 * @details 先校验格式编号是否越界，再查 io_page_table_init_table 取得对应格式的
 *          初始化函数集（若该格式未被配置编译进来则为 NULL，直接失败）；随后调用
 *          格式相关的 alloc 回调真正分配页表，成功后回填 fmt、cookie 并把调用者
 *          提供的 cfg 按值拷贝到实例中。返回的是内嵌在 io_page_table 中的 ops
 *          成员地址，调用者可用 container_of 反推实例。
 *
 * @param[in] fmt 页表格式编号，必须小于 IO_PGTABLE_NUM_FMTS
 * @param[in] cfg 页表配置，内容会被复制，调用后调用者无需继续持有
 * @param[in] cookie 调用者私有数据，原样保存在实例中供回调使用
 *
 * @return 成功返回页表操作集指针；格式非法、格式未编译或分配失败时返回 NULL
 */

struct io_page_table_ops *alloc_io_page_table_ops(enum io_page_table_fmt fmt, struct io_page_table_cfg *cfg, void *cookie)
{
    struct io_page_table                *iop;
    const struct io_page_table_init_fns *fns;

    if (fmt >= IO_PGTABLE_NUM_FMTS) {
        return NULL;
    }

    fns = io_page_table_init_table[fmt];

    if (!fns) {
        return NULL;
    }

    iop = fns->alloc(cfg, cookie);

    if (!iop) {
        return NULL;
    }

    iop->fmt    = fmt;
    iop->cookie = cookie;
    iop->cfg    = *cfg;

    return &iop->ops;
}

/**
 * @brief 释放由 alloc_io_page_table_ops 分配的 IO 页表
 *
 * @details 对 NULL 直接返回；否则由 ops 反推出 io_page_table 实例，先执行一次
 *          全量 TLB 刷新，再调用该格式注册的 free 回调回收页表内存。
 *
 * @param[in] ops alloc_io_page_table_ops 返回的操作集，可为 NULL
 *
 * @note 调用者（IOMMU 驱动）必须保证此刻硬件页表遍历器已无法访问该页表，
 *       函数本身不做任何同步。
 */
void free_io_page_table_ops(struct io_page_table_ops *ops)
{
    struct io_page_table *iop;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!ops) {
        return;
    }

    iop = container_of(ops, struct io_page_table, ops);
    io_page_table_tlb_flush_all(iop);
    io_page_table_init_table[iop->fmt]->free(iop);
}
