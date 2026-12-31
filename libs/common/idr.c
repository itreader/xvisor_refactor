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
 * @file idr.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 类 Linux IDR 库实现
 */

#include <libs/idr.h>
#include <vmm_error.h>
#include <vmm_limits.h>

/**
 * @brief 在 IDR 中为指针分配一个空闲 ID
 *
 * @details 调用 radix_tree_next_hole() 从 start 开始寻找空闲槽位,
 *          找到后把 ptr 插入该 ID 位置。ID 范围为 [start, end),
 *          end <= 0 时上界取 INT_MAX。
 *
 * @param[in,out] idr 目标 IDR
 * @param[in] ptr 要关联的指针, 不能为 NULL
 * @param[in] start 起始 ID
 * @param[in] end 结束 ID (不含), 小于等于 0 表示使用 INT_MAX
 * @param[in] gfp_mask 仅用于兼容 Linux 接口, 本实现忽略
 *
 * @return 成功时返回分配的 ID, 失败时返回 VMM_ERR_INVALID、
 *         VMM_ERR_NOSPC 或 VMM_ERR_NOMEM
 *
 * @note radix_tree_next_hole() 的第三个参数语义是扫描个数, 这里却直接传入
 *       ID 上限, 依赖随后的 id > end 判断兜底, 区间较大时会做无谓的线性扫描。
 *       属代码现状，本批仅登记不改。
 */

int idr_alloc(struct idr *idr, void *ptr, int start, int end, unsigned gfp_mask)
{
    uint64_t id = 0;

    /* Ignore gfp_mask becasue that's only for linux compatibility */

    /* sanity checks */
    if (!idr || !ptr || (start < 0)) {
        return VMM_ERR_INVALID;
    }

    if (end <= 0) {
        end = INT_MAX;
    } else {
        end -= 1;
    }

    id = radix_tree_next_hole(&idr->root, start, end);

    if (id > end) {
        return VMM_ERR_NOSPC;
    }

    if (0 != radix_tree_insert(&idr->root, id, ptr)) {
        return VMM_ERR_NOMEM;
    }

    return id;
}

/**
 * @brief 按 ID 查找 IDR 中关联的指针
 *
 * @param[in] idr 目标 IDR
 * @param[in] id 待查找的 ID
 *
 * @return 关联的指针; ID 为负或未分配时返回 NULL
 */

void *idr_find(struct idr *idr, int id)
{
    if (id < 0) {
        return NULL;
    }

    return radix_tree_lookup(&idr->root, id);
}

/**
 * @brief 删除 IDR 中指定 ID 的条目
 *
 * @param[in,out] idr 目标 IDR
 * @param[in] id 待删除的 ID
 *
 * @note ID 为负时直接返回, 不做任何操作。
 */

void idr_remove(struct idr *idr, int id)
{
    if (id < 0) {
        return;
    }

    radix_tree_delete(&idr->root, id);
}

/**
 * @brief 从 IDA 中分配一个空闲 ID
 *
 * @details IDA 复用 IDR 实现, 以固定标记值 0xDCDCDCDC 作为关联指针,
 *          因此只会判断槽位是否被占用, 不保存调用者的数据。
 *
 * @param[in,out] ida 目标 IDA
 * @param[in] start 起始 ID
 * @param[in] end 结束 ID (不含), 为 0 时上界取 INT_MAX
 * @param[in] gfp_mask 仅用于兼容 Linux 接口, 本实现忽略
 *
 * @return 成功时返回分配的 ID, 失败时返回 idr_alloc() 的错误码
 *
 * @note 关联值固定为 0xDCDCDCDC, 该地址并非有效指针, 不可解引用。
 *       属代码现状，本批仅登记不改。
 */

int ida_simple_get(struct ida *ida, uint32_t start, uint32_t end, unsigned gfp_mask)
{
    if (!ida) {
        return VMM_ERR_INVALID;
    }

    /* Ignore gfp_mask becasue that's only for linux compatibility */

    return idr_alloc(&ida->idr, (void *)0xDCDCDCDC, start, end, gfp_mask);
}

/**
 * @brief 释放 IDA 中指定的 ID
 *
 * @param[in,out] ida 目标 IDA
 * @param[in] id 待释放的 ID
 */

void ida_simple_remove(struct ida *ida, uint32_t id)
{
    if (!ida) {
        return;
    }

    idr_remove(&ida->idr, id);
}
