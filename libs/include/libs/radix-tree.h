/**
 * Copyright (c) 2014 Pranavkumar Sawargaonkar.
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
 * @file radix-tree.h
 * @author Pranavkumar Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief 基数树接口
 *
 * The header has been largely adapted from:
 * linux-xxx/include/linux/radix-tree.h
 *
 * Copyright (C) 2001 Momchil Velikov
 * Portions Copyright (C) 2001 Christoph Hellwig
 * Copyright (C) 2006 Nick Piggin
 * Copyright (C) 2012 Konstantin Khlebnikov
 *
 * The original code is licensed under the GPL.
 */

#ifndef __RADIX_TREE_H
#define __RADIX_TREE_H

#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/*
 * An indirect pointer (root->rnode pointing to a radix_tree_node, rather
 * than a data item) is signalled by the low bit set in the root->rnode
 * pointer.
 *
 * In this case root->height is > 0, but the indirect pointer tests are
 * needed for RCU lookups (because root->height is unreliable). The only
 * time callers need worry about this is when doing a lookup_slot under
 * RCU.
 *
 * Indirect pointer in fact is also used to tag the last pointer of a node
 * when it is shrunk, before we rcu free the node. See shrink code for
 * details.
 */
#define RADIX_TREE_INDIRECT_PTR      1
/*
 * A common use of the radix tree is to store pointers to struct pages;
 * but share_memory/tmpfs needs also to store swap entries in the same tree:
 * those are marked as exceptional entries to distinguish them.
 * EXCEPTIONAL_ENTRY tests the bit, EXCEPTIONAL_SHIFT shifts content past it.
 */
#define RADIX_TREE_EXCEPTIONAL_ENTRY 2
#define RADIX_TREE_EXCEPTIONAL_SHIFT 2

/**
 * @brief 判断指针是否为间接指针
 *
 * @param[in] ptr 待判断的指针
 *
 * @return 非 0 表示是间接指针（指向 radix_tree_node），0 表示是数据项
 *
 * @details 通过最低位标记判断；缩小结点时也用它标记结点的最后一个指针。
 */

static inline int radix_tree_is_indirect_ptr(void *ptr)
{
    return (int)((uint64_t)ptr & RADIX_TREE_INDIRECT_PTR);
}

/*** radix-tree API starts here ***/

#define RADIX_TREE_MAX_TAGS 3

/* root tags are stored in gfp_mask, shifted by __GFP_BITS_SHIFT */
struct radix_tree_root {
    uint32_t                height;
    vmm_rwlock_t            lock;
    struct radix_tree_node *rnode;
};

#define RADIX_TREE_INIT(name)                                                                                                                        \
    {                                                                                                                                                \
        .height = 0, .lock = __RWLOCK_INITIALIZER(name.lock), .rnode = NULL,                                                                         \
    }

#define RADIX_TREE(name, mask) struct radix_tree_root name = RADIX_TREE_INIT(name)

#define INIT_RADIX_TREE(root, mask)                                                                                                                  \
    do {                                                                                                                                             \
        (root)->height = 0;                                                                                                                          \
        INIT_RW_LOCK(&(root)->lock);                                                                                                                 \
        (root)->rnode = NULL;                                                                                                                        \
    } while (0)

/**
 * @brief 判断解引用得到的槽位是否需要重试
 *
 * @param[in] arg radix_tree_deref_slot 返回的指针
 *
 * @return 非 0 表示需要重试，0 表示可以直接使用
 *
 * @details 在 RCU 查找路径中，最低位被置位说明期间树结构发生了变化；
 *          必须与 radix_tree_deref_slot 配合使用。
 */
static inline int radix_tree_deref_retry(void *arg)
{
    return unlikely((uint64_t)arg & RADIX_TREE_INDIRECT_PTR);
}

/**
 * @brief 判断槽位是否为异常项（exceptional entry）
 *
 * @param[in] arg radix_tree_deref_slot 返回的指针
 *
 * @return 非 0 表示是异常项，0 表示是正常对齐的指针
 *
 * @details 检查 bit1；异常项用于在同一棵树中存放 swap 项等非指针数据。
 */
static inline int radix_tree_exceptional_entry(void *arg)
{
    /* Not unlikely because radix_tree_exception often tested first */
    return (uint64_t)arg & RADIX_TREE_EXCEPTIONAL_ENTRY;
}

/**
 * @brief 判断槽位是否为任一类型的异常
 *
 * @param[in] arg radix_tree_deref_slot 返回的指针
 *
 * @return 非 0 表示是间接指针或异常项，0 表示是正常对齐的指针
 *
 * @details 同时检查 bit0 与 bit1。
 */
static inline int radix_tree_exception(void *arg)
{
    return unlikely((uint64_t)arg & (RADIX_TREE_INDIRECT_PTR | RADIX_TREE_EXCEPTIONAL_ENTRY));
}

int      radix_tree_insert(struct radix_tree_root *, uint64_t, void *);
void    *radix_tree_lookup(struct radix_tree_root *, uint64_t);
void   **radix_tree_lookup_slot(struct radix_tree_root *, uint64_t);
void    *radix_tree_delete(struct radix_tree_root *, uint64_t);
uint32_t radix_tree_gang_lookup(struct radix_tree_root *root, void **results, uint64_t first_index, uint32_t max_items);
uint32_t radix_tree_gang_lookup_slot(struct radix_tree_root *root, void ***results, uint64_t *indices, uint64_t first_index, uint32_t max_items);
uint64_t radix_tree_next_hole(struct radix_tree_root *root, uint64_t index, uint64_t max_scan);
uint64_t radix_tree_prev_hole(struct radix_tree_root *root, uint64_t index, uint64_t max_scan);
void     radix_tree_init(void);

/**
 * @brief 基数树迭代器状态
 *
 * - index：当前槽位索引
 * - next_index：当前块之后的下一个索引
 * - tags：标签迭代时使用的位掩码
 *
 * 迭代器以“块”为单位工作：一个块是某个叶子结点内一段连续的槽位，
 * 由首槽位指针和本结构体（记录块在树中的位置与大小）共同描述；按标签
 * 迭代时还额外保存所选标签的位掩码。
 */
struct radix_tree_iter {
    uint64_t index;
    uint64_t next_index;
    uint64_t tags;
};

#define RADIX_TREE_ITER_TAG_MASK 0x00FF /* tag index in lower byte */
#define RADIX_TREE_ITER_TAGGED   0x0100 /* lookup tagged slots */
#define RADIX_TREE_ITER_CONTIG   0x0200 /* stop at first hole */

/**
 * @brief 初始化基数树迭代器
 *
 * @param[out] iter  迭代器状态
 * @param[in]  start 迭代起始索引
 *
 * @return 恒为 NULL，用作遍历循环的初值
 *
 * @details index 置 0 以规避 next_index 回绕保护，next_index 置为 start；
 *          tags 故意不初始化，由 radix_tree_next_chunk 在命中标签块时填写。
 */
static inline void **radix_tree_iter_init(struct radix_tree_iter *iter, uint64_t start)
{
    /*
     * Leave iter->tags uninitialized. radix_tree_next_chunk() will fill it
     * in the case of a successful tagged chunk lookup.  If the lookup was
     * unsuccessful or non-tagged then nobody cares about ->tags.
     *
     * Set index to zero to bypass next_index overflow protection.
     * See the comment in radix_tree_next_chunk() for details.
     */
    iter->index      = 0;
    iter->next_index = start;
    return NULL;
}

/**
 * @brief 查找下一个可迭代的槽位块
 *
 * @param[in]     root  基数树根
 * @param[in,out] iter  迭代器状态
 * @param[in]     flags RADIX_TREE_ITER_* 标志与标签号
 *
 * @return 块首槽位指针；没有更多块时返回 NULL
 *
 * @details 从 iter->next_index 开始查找，并回填块的起始索引 index、结束
 *          索引 next_index，以及按标签迭代所需的位掩码 tags。
 */
void **radix_tree_next_chunk(struct radix_tree_root *root, struct radix_tree_iter *iter, unsigned flags);

/**
 * @brief 取当前块的槽位数量
 *
 * @param[in] iter 迭代器状态
 *
 * @return next_index - index
 */
static inline unsigned radix_tree_chunk_size(struct radix_tree_iter *iter)
{
    return iter->next_index - iter->index;
}

/**
 * @brief 在当前块内查找下一个非空槽位
 *
 * @param[in]     slot  当前槽位指针
 * @param[in,out] iter  迭代器状态，命中时更新 index
 * @param[in]     flags RADIX_TREE_ITER_* 标志
 *
 * @return 下一个非空槽位指针；块内没有更多槽位时返回 NULL
 *
 * @details 依次递增槽位并更新 index；若带有 RADIX_TREE_ITER_CONTIG 标志，
 *          遇到空槽位即把 next_index 清 0，禁止跨块继续。当前实现只做
 *          非标签查找。
 */
static inline void **radix_tree_next_slot(void **slot, struct radix_tree_iter *iter, unsigned flags)
{
    unsigned size = radix_tree_chunk_size(iter) - 1;

    while (size--) {
        slot++;
        iter->index++;

        if (likely(*slot)) {
            return slot;
        }

        if (flags & RADIX_TREE_ITER_CONTIG) {
            /* forbid switching to the next chunk */
            iter->next_index = 0;
            break;
        }
    }

    return NULL;
}

/**
 * @brief 按块遍历基数树
 *
 * @param slot  输出当前块首槽位指针的变量
 * @param root  基数树根
 * @param iter  迭代器状态
 * @param start 迭代起始索引
 * @param flags RADIX_TREE_ITER_* 标志与标签号
 *
 * @details 迭代之间可以释放并重新获取锁。
 */
#define radix_tree_for_each_chunk(slot, root, iter, start, flags)                                                                                    \
    for (slot = radix_tree_iter_init(iter, start); (slot = radix_tree_next_chunk(root, iter, flags));)

/**
 * @brief 遍历一个块内的各个槽位
 *
 * @param slot  槽位指针变量，初值指向块首槽位
 * @param iter  迭代器状态
 * @param flags RADIX_TREE_ITER_* 标志，应为常量
 *
 * @details 设计为嵌套在 radix_tree_for_each_chunk 内使用；slot 指向基数树
 *          槽位，iter->index 为其索引。
 */
#define radix_tree_for_each_chunk_slot(slot, iter, flags) for (; slot; slot = radix_tree_next_slot(slot, iter, flags))

/**
 * @brief 遍历所有非空槽位
 *
 * @param slot  输出槽位指针的变量
 * @param root  基数树根
 * @param iter  迭代器状态
 * @param start 迭代起始索引
 *
 * @details slot 指向基数树槽位，iter->index 为其索引。
 */
#define radix_tree_for_each_slot(slot, root, iter, start)                                                                                            \
    for (slot = radix_tree_iter_init(iter, start); slot || (slot = radix_tree_next_chunk(root, iter, 0)); slot = radix_tree_next_slot(slot, iter, 0))

/**
 * @brief 遍历连续的非空槽位
 *
 * @param slot  输出槽位指针的变量
 * @param root  基数树根
 * @param iter  迭代器状态
 * @param start 迭代起始索引
 *
 * @details 遇到第一个空槽位即停止，不会跨块继续；slot 指向基数树槽位，
 *          iter->index 为其索引。
 */
#define radix_tree_for_each_contig(slot, root, iter, start)                                                                                          \
    for (slot = radix_tree_iter_init(iter, start); slot || (slot = radix_tree_next_chunk(root, iter, RADIX_TREE_ITER_CONTIG));                       \
         slot = radix_tree_next_slot(slot, iter, RADIX_TREE_ITER_CONTIG))

/**
 * @brief 遍历带有指定标签的槽位
 *
 * @param slot  输出槽位指针的变量
 * @param root  基数树根
 * @param iter  迭代器状态
 * @param start 迭代起始索引
 * @param tag   标签号
 *
 * @details slot 指向基数树槽位，iter->index 为其索引。
 */
#define radix_tree_for_each_tagged(slot, root, iter, start, tag)                                                                                     \
    for (slot = radix_tree_iter_init(iter, start); slot || (slot = radix_tree_next_chunk(root, iter, RADIX_TREE_ITER_TAGGED | tag));                 \
         slot = radix_tree_next_slot(slot, iter, RADIX_TREE_ITER_TAGGED))

#endif /* __RADIX_TREE_H */
