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
 * @file radix-tree.c
 * @author Pranavkumar Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief 基数树（radix tree）实现
 *
 * @details 键空间为 64 位无符号整数，每层按 6 位（64 个槽位）分段，
 *          树高即层数；高度 h 可容纳的最大键为 2^(6h) - 1。内部节点为
 *          struct radix_tree_node，叶子槽位既可直接存数据项，也可存带
 *          RADIX_TREE_INDIRECT_PTR 标记的下一层节点指针；root->rnode 在
 *          树高为 0 时直接保存数据项。插入/删除持写锁，查找与迭代持
 *          读锁，迭代以“块”（叶子内连续槽位）为单位进行。
 *
 * The source has been largely adapted from:
 * linux-xxx/lib/radix-tree.c
 *
 * Copyright (C) 2001 Momchil Velikov
 * Portions Copyright (C) 2001 Christoph Hellwig
 * Copyright (C) 2005 SGI, Christoph Lameter
 * Copyright (C) 2006 Nick Piggin
 * Copyright (C) 2012 Konstantin Khlebnikov
 *
 * The original code is licensed under the GPL.
 */

#include <libs/bitmap.h>
#include <libs/mathlib.h>
#include <libs/radix-tree.h>
#include <libs/stringlib.h>
#include <vmm_heap.h>
#include <vmm_limits.h>
#include <vmm_macros.h>
#include <vmm_stdio.h>

#define RADIX_TREE_MAP_SHIFT 6
#define RADIX_TREE_MAP_SIZE  (1UL << RADIX_TREE_MAP_SHIFT)
#define RADIX_TREE_MAP_MASK  (RADIX_TREE_MAP_SIZE - 1)

#define RADIX_TREE_TAG_LONGS ((RADIX_TREE_MAP_SIZE + BITS_PER_LONG - 1) / BITS_PER_LONG)

struct radix_tree_node {
    uint32_t height; /* Height from the bottom */
    uint32_t count;

    union {
        struct radix_tree_node *parent; /* Used when ascending tree */
    };

    void *slots[RADIX_TREE_MAP_SIZE];
};

#define RADIX_TREE_INDEX_BITS    (8 /* CHAR_BIT */ * sizeof(uint64_t))

#define RADIX_DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define RADIX_TREE_MAX_PATH      (RADIX_DIV_ROUND_UP(RADIX_TREE_INDEX_BITS, RADIX_TREE_MAP_SHIFT))

/*
 * The height_to_maxindex array needs to be one deeper than the maximum
 * path as height 0 holds only 1 entry.
 */
static uint64_t height_to_maxindex[RADIX_TREE_MAX_PATH + 1];
static bool     height_to_maxindex_init_done = FALSE;

/**
 * @brief 计算指定高度的基数树能容纳的最大键值
 *
 * @details 每层消耗 RADIX_TREE_MAP_SHIFT（6）位索引，高度 height 共可
 *          表示 height × 6 位；剩余低位全部置 1 即为该高度的最大键。
 *          可表示位数超过 64 位时返回全 1，没有可表示位时返回 0。
 *
 * @param[in] height 树高（0 表示只有根槽位，可存 1 个键）
 *
 * @return 该高度下的最大键值
 *
 * @note 掩码用 unsigned long 计算：ARCH_BITS_PER_LONG 为 32 时，
 *       shift >= 32 的分支直接返回 0，其余分支的掩码也只有 32 位，
 *       32 位架构下算出的 maxindex 远小于真实可表示范围。
 *       属代码现状，本批仅登记不改。
 */
static uint64_t __maxindex(uint32_t height)
{
    uint32_t width = height * RADIX_TREE_MAP_SHIFT;
    int      shift = RADIX_TREE_INDEX_BITS - width;

    if (shift < 0) {
        return ~0UL;
    }

    if (shift >= BITS_PER_LONG) {
        return 0UL;
    }

    return ~0UL >> shift;
}

/**
 * @brief 惰性初始化“高度到最大键值”的查找表
 *
 * @details 首次调用时按数组下标（即树高）逐个填入 __maxindex 的结果，
 *          并置位初始化标志，后续调用直接返回。
 *
 * @note 初始化标志没有任何锁保护，多个 CPU 同时首次插入时可能并发执行
 *       填充，属于良性竞争但缺少显式同步。属代码现状，本批仅登记不改。
 */
static void radix_tree_init_maxindex(void)
{
    uint32_t i;

    if (height_to_maxindex_init_done) {
        return;
    }

    for (i = 0; i < array_size(height_to_maxindex); i++) {
        height_to_maxindex[i] = __maxindex(i);
    }

    height_to_maxindex_init_done = TRUE;
}

/**
 * @brief 给节点指针打上“间接指针”标记
 *
 * @details 基数树要求被存指针按 2 字节对齐，因此用最低位区分根槽位保存
 *          的是数据项（0）还是指向下一层的节点（1）。
 *
 * @param[in] ptr 节点指针，可为 NULL
 *
 * @return 置位 RADIX_TREE_INDIRECT_PTR 后的指针
 */
static inline void *ptr_to_indirect(void *ptr)
{
    return (void *)((uint64_t)ptr | RADIX_TREE_INDIRECT_PTR);
}

/**
 * @brief 去掉指针上的“间接指针”标记
 *
 * @param[in] ptr 带标记的指针
 *
 * @return 清除 RADIX_TREE_INDIRECT_PTR 后的指针
 */
static inline void *indirect_to_ptr(void *ptr)
{
    return (void *)((uint64_t)ptr & ~RADIX_TREE_INDIRECT_PTR);
}

/**
 * @brief 分配并清零一个基数树内部节点
 *
 * @details 直接用 vmm_zalloc 从内核堆申请，节点的 slots 全为 NULL、
 *          count 与 height 为 0，由调用者填写。
 *
 * @param[in] root 所属基数树根（本实现未使用，预留给预分配/缓存机制）
 *
 * @return 成功返回清零后的节点；内存不足返回 NULL
 */
static struct radix_tree_node *radix_tree_node_alloc(struct radix_tree_root *root)
{
    return vmm_zalloc(sizeof(struct radix_tree_node));
}

/**
 * @brief 释放一个基数树内部节点
 *
 * @details 先把 slots[0] 与 count 清空再归还内存，避免残留引用。
 *
 * @param[in] node 待释放的节点
 */
static inline void radix_tree_node_free(struct radix_tree_node *node)
{
    node->slots[0] = NULL;
    node->count    = 0;

    vmm_free(node);
}

/**
 * @brief 查询指定高度的基数树可容纳的最大键值
 *
 * @details 先确保查找表已完成初始化，再按下标取表。
 *
 * @param[in] height 树高
 *
 * @return 该高度下的最大键值
 *
 * @note height 必须不大于 RADIX_TREE_MAX_PATH，函数内没有做越界检查。
 *       属代码现状，本批仅登记不改。
 */
static inline uint64_t radix_tree_maxindex(uint32_t height)
{
    radix_tree_init_maxindex();

    return height_to_maxindex[height];
}

/**
 * @brief 增高基数树直到能容纳给定键值
 *
 * @details 先算出需要的高度，若树为空则只更新 root->height；否则反复
 *          新建一层根节点，把旧根挂到新根的 slots[0]，并在新根不是叶子
 *          层时修正旧根的 parent 指针，最后把新根标记为间接指针。
 *
 * @param[in,out] root  基数树根
 * @param[in]     index 需要容纳的键值
 *
 * @return 成功返回 0；新节点内存不足返回 VMM_ERR_NOMEM（此时树保持原状）
 */
static int radix_tree_extend(struct radix_tree_root *root, uint64_t index)
{
    int                     rc = 0;
    struct radix_tree_node *node;
    struct radix_tree_node *slot;
    uint32_t                height;

    /* Figure out what the height should be.  */
    height = root->height + 1;

    while (index > radix_tree_maxindex(height)) {
        height++;
    }

    if (root->rnode == NULL) {
        root->height = height;
        goto out;
    }

    do {
        uint32_t newheight;

        if (!(node = radix_tree_node_alloc(root))) {
            rc = VMM_ERR_NOMEM;
            goto out;
        }

        /* Increase the height.  */
        newheight    = root->height + 1;
        node->height = newheight;
        node->count  = 1;
        node->parent = NULL;
        slot         = root->rnode;

        if (newheight > 1) {
            slot         = indirect_to_ptr(slot);
            slot->parent = node;
        }

        node->slots[0] = slot;
        node           = ptr_to_indirect(node);

        root->rnode    = node;
        root->height   = newheight;
    } while (height > root->height);

out:
    return rc;
}

/**
 * @brief 把数据项插入基数树的指定键位置
 *
 * @details 先加写锁；若 index 超过当前最大键则先增高树，然后从根逐层
 *          下降，途中遇到空节点就新建并挂到父节点对应槽位，到达叶子后
 *          若目标槽位已被占用则返回 VMM_ERR_EXIST，否则写入 item 并
 *          递增父节点计数。键空间为 64 位，每层 6 位。
 *
 * @param[in,out] root  基数树根
 * @param[in]     index 键值
 * @param[in]     item  待插入的数据项，不能为 NULL，也不能带间接指针标记
 *
 * @return 成功返回 0；item 非法返回 VMM_ERR_INVALID；该键已存在返回
 *         VMM_ERR_EXIST；节点内存不足返回 VMM_ERR_NOMEM
 */
int radix_tree_insert(struct radix_tree_root *root, uint64_t index, void *item)
{
    struct radix_tree_node *node = NULL, *slot;
    uint32_t                height, shift;
    int                     rc = 0, offset;
    uint64_t                flags;

    if (!item || radix_tree_is_indirect_ptr(item)) {
        return VMM_ERR_INVALID;
    }

    vmm_write_lock_irq_save_lite(&root->lock, flags);

    /* Make sure the tree is high enough.  */
    if (index > radix_tree_maxindex(root->height)) {
        rc = radix_tree_extend(root, index);

        if (rc) {
            goto out;
        }
    }

    slot   = indirect_to_ptr(root->rnode);

    height = root->height;
    shift  = (height - 1) * RADIX_TREE_MAP_SHIFT;

    offset = 0; /* uninitialised var warning */

    while (height > 0) {
        if (slot == NULL) {
            /* Have to add a child node.  */
            if (!(slot = radix_tree_node_alloc(root))) {
                rc = VMM_ERR_NOMEM;
                goto out;
            }

            slot->height = height;
            slot->parent = node;

            if (node) {
                node->slots[offset] = slot;
                node->count++;
            } else {
                root->rnode = ptr_to_indirect(slot);
            }
        }

        /* Go a level down */
        offset = (index >> shift) & RADIX_TREE_MAP_MASK;
        node   = slot;
        slot   = node->slots[offset];
        shift -= RADIX_TREE_MAP_SHIFT;
        height--;
    }

    if (slot != NULL) {
        rc = VMM_ERR_EXIST;
        goto out;
    }

    if (node) {
        node->count++;
        node->slots[offset] = item;
    } else {
        root->rnode = item;
    }

out:
    vmm_write_unlock_irq_restore_lite(&root->lock, flags);
    return rc;
}

/**
 * @brief 查找键对应的数据项或槽位指针（内部通用实现）
 *
 * @details 加读锁后处理两种形态：root->rnode 不是间接指针时树高为 0，
 *          只有键 0 有效；否则按高度逐层下降，比较 index 与 maxindex
 *          排除越界键，最终返回叶槽位地址或其指向的数据项。
 *
 * @param[in] root    基数树根
 * @param[in] index   键值
 * @param[in] is_slot 非 0 返回槽位指针（void **），0 返回数据项
 *
 * @return 找到时返回槽位地址或数据项；键不存在、越界或树为空返回 NULL
 */
static void *radix_tree_lookup_element(struct radix_tree_root *root, uint64_t index, int is_slot)
{
    void                   *ret;
    uint32_t                height, shift;
    struct radix_tree_node *node, **slot;
    uint64_t                flags;

    vmm_read_lock_irq_save_lite(&root->lock, flags);

    node = root->rnode;

    if (node == NULL) {
        vmm_read_unlock_irq_restore_lite(&root->lock, flags);
        return NULL;
    }

    if (!radix_tree_is_indirect_ptr(node)) {
        if (index > 0) {
            ret = NULL;
        } else {
            ret = is_slot ? (void *)&root->rnode : node;
        }

        vmm_read_unlock_irq_restore_lite(&root->lock, flags);
        return ret;
    }

    node   = indirect_to_ptr(node);

    height = node->height;

    if (index > radix_tree_maxindex(height)) {
        vmm_read_unlock_irq_restore_lite(&root->lock, flags);
        return NULL;
    }

    shift = (height - 1) * RADIX_TREE_MAP_SHIFT;

    do {
        slot = (struct radix_tree_node **)(node->slots + ((index >> shift) & RADIX_TREE_MAP_MASK));

        node = *slot;

        if (node == NULL) {
            vmm_read_unlock_irq_restore_lite(&root->lock, flags);
            return NULL;
        }

        shift -= RADIX_TREE_MAP_SHIFT;
        height--;
    } while (height > 0);

    vmm_read_unlock_irq_restore_lite(&root->lock, flags);

    return is_slot ? (void *)slot : indirect_to_ptr(node);
}

/**
 * @brief 查找键对应的槽位指针
 *
 * @details 返回槽位本身而非其中的值，便于“存在则更新”的场景；对槽位
 *          解引用必须通过 radix_tree_deref_slot 完成。
 *
 * @param[in] root  基数树根
 * @param[in] index 键值
 *
 * @return 槽位地址；键不存在时返回 NULL
 */
void **radix_tree_lookup_slot(struct radix_tree_root *root, uint64_t index)
{
    return (void **)radix_tree_lookup_element(root, index, 1);
}

/**
 * @brief 查找键对应的数据项
 *
 * @param[in] root  基数树根
 * @param[in] index 键值
 *
 * @return 找到的数据项；键不存在时返回 NULL
 */
void *radix_tree_lookup(struct radix_tree_root *root, uint64_t index)
{
    return radix_tree_lookup_element(root, index, 0);
}

/**
 * @brief 从迭代器当前位置查找下一个可遍历的槽位块
 *
 * @details 一个块是叶子节点内一段最多 64 个连续槽位。函数先处理单槽位
 *          树（树高为 0），否则按 iter->next_index 从根下降定位叶子，
 *          命中后回填 iter->index 为本块首索引、iter->next_index 为本块
 *          之后的索引，并返回块首槽位地址。index 与 next_index 同时为 0
 *          表示迭代结束。
 *
 * @param[in]     root  基数树根
 * @param[in,out] iter  迭代器状态
 * @param[in]     flags RADIX_TREE_ITER_* 标志（本实现未使用）
 *
 * @return 块首槽位地址；没有更多块或索引越界时返回 NULL
 *
 * @note 两个问题：一是 flags 与 iter->tags 完全未处理，按标签迭代实际
 *       不可用；二是中间层节点为空（稀疏树）时会跳回 restart 用同一个
 *       index 重新下降，路径不变而索引不前进，会陷入死循环。
 *       属代码现状，本批仅登记不改。
 */
void **radix_tree_next_chunk(struct radix_tree_root *root, struct radix_tree_iter *iter, unsigned flags)
{
    void                  **ret;
    unsigned                shift;
    struct radix_tree_node *rnode, *node;
    uint64_t                index, offset;
    uint64_t                irq_flags;

    /*
     * Catch next_index overflow after ~0UL. iter->index never overflows
     * during iterating; it can be zero only at the beginning.
     * And we cannot overflow iter->next_index in a single step,
     * because RADIX_TREE_MAP_SHIFT < BITS_PER_LONG.
     *
     * This condition also used by radix_tree_next_slot() to stop
     * contiguous iterating, and forbid swithing to the next chunk.
     */
    index = iter->next_index;

    if (!index && iter->index) {
        return NULL;
    }

    vmm_read_lock_irq_save_lite(&root->lock, irq_flags);

    rnode = root->rnode;

    if (radix_tree_is_indirect_ptr(rnode)) {
        rnode = indirect_to_ptr(rnode);
    } else if (rnode && !index) {
        /* Single-slot tree */
        iter->index      = 0;
        iter->next_index = 1;
        iter->tags       = 1;
        ret              = (void **)&root->rnode;
        vmm_read_unlock_irq_restore_lite(&root->lock, irq_flags);
        return ret;
    } else {
        vmm_read_unlock_irq_restore_lite(&root->lock, irq_flags);
        return NULL;
    }

restart:
    shift  = (rnode->height - 1) * RADIX_TREE_MAP_SHIFT;
    offset = index >> shift;

    /* Index outside of the tree */
    if (offset >= RADIX_TREE_MAP_SIZE) {
        vmm_read_unlock_irq_restore_lite(&root->lock, irq_flags);
        return NULL;
    }

    node = rnode;

    for (;;) {
        /* This is leaf-node */
        if (!shift) {
            break;
        }

        node = node->slots[offset];

        if (node == NULL) {
            goto restart;
        }

        shift -= RADIX_TREE_MAP_SHIFT;
        offset = (index >> shift) & RADIX_TREE_MAP_MASK;
    }

    vmm_read_unlock_irq_restore_lite(&root->lock, irq_flags);

    /* Update the iterator state */
    iter->index      = index;
    iter->next_index = (index | RADIX_TREE_MAP_MASK) + 1;

    return node->slots + offset;
}

/**
 * @brief 向后查找第一个空槽位（未存放数据项的键）
 *
 * @details 从 index 开始逐个调用 radix_tree_lookup，最多检查 max_scan 个
 *          键；键回绕到 0 时提前结束。
 *
 * @param[in] root     基数树根
 * @param[in] index    起始键值
 * @param[in] max_scan 最多扫描的键个数
 *
 * @return 找到的空槽位键值；未找到时返回越过扫描范围的键值（可用
 *         “返回值 - index >= max_scan”判断）
 */
uint64_t radix_tree_next_hole(struct radix_tree_root *root, uint64_t index, uint64_t max_scan)
{
    uint64_t i;

    for (i = 0; i < max_scan; i++) {
        if (!radix_tree_lookup(root, index)) {
            break;
        }

        index++;

        if (index == 0) {
            break;
        }
    }

    return index;
}

/**
 * @brief 向前查找第一个空槽位
 *
 * @details 从 index 开始逐键向前检查，最多检查 max_scan 个键；键回绕到
 *         ULONG_MAX 时提前结束。
 *
 * @param[in] root     基数树根
 * @param[in] index    起始键值
 * @param[in] max_scan 最多扫描的键个数
 *
 * @return 找到的空槽位键值；未找到时返回越过扫描范围的键值
 */
uint64_t radix_tree_prev_hole(struct radix_tree_root *root, uint64_t index, uint64_t max_scan)
{
    uint64_t i;

    for (i = 0; i < max_scan; i++) {
        if (!radix_tree_lookup(root, index)) {
            break;
        }

        index--;

        if (index == ULONG_MAX) {
            break;
        }
    }

    return index;
}

/**
 * @brief 按键升序批量查找数据项
 *
 * @details 用块迭代器从 first_index 开始遍历，把每个非空槽位里的数据项
 *          （去掉间接标记）依次写入 results，凑满 max_items 个或遍历结束
 *          即返回。实现为朴素逐块扫描，不是原子快照。
 *
 * @param[in]  root        基数树根
 * @param[out] results     结果数组，容量至少 max_items
 * @param[in]  first_index 起始键值
 * @param[in]  max_items   最多返回的项数，为 0 时直接返回 0
 *
 * @return 实际写入 results 的项数
 */
uint32_t radix_tree_gang_lookup(struct radix_tree_root *root, void **results, uint64_t first_index, uint32_t max_items)
{
    struct radix_tree_iter iter;
    void                 **slot;
    uint32_t               ret = 0;

    if (unlikely(!max_items)) {
        return 0;
    }

    radix_tree_for_each_slot(slot, root, &iter, first_index)
    {
        results[ret] = indirect_to_ptr((*slot));

        if (!results[ret]) {
            continue;
        }

        if (++ret == max_items) {
            break;
        }
    }

    return ret;
}

/**
 * @brief 按键升序批量查找槽位
 *
 * @details 与 radix_tree_gang_lookup 相同，但写入 results 的是槽位地址，
 *          并可同时回填每个槽位对应的键值。槽位内容需用
 *          radix_tree_deref_slot 解引用。
 *
 * @param[in]  root        基数树根
 * @param[out] results     槽位地址数组，容量至少 max_items
 * @param[out] indices     可选，写入各槽位对应的键值，可为 NULL
 * @param[in]  first_index 起始键值
 * @param[in]  max_items   最多返回的槽位数，为 0 时直接返回 0
 *
 * @return 实际写入 results 的槽位数
 *
 * @note 只在块内跳过空槽位，块首槽位为空时仍会被当作结果返回，因此
 *       结果中可能混入空槽位。属代码现状，本批仅登记不改。
 */
uint32_t radix_tree_gang_lookup_slot(struct radix_tree_root *root, void ***results, uint64_t *indices, uint64_t first_index, uint32_t max_items)
{
    struct radix_tree_iter iter;
    void                 **slot;
    uint32_t               ret = 0;

    if (unlikely(!max_items)) {
        return 0;
    }

    radix_tree_for_each_slot(slot, root, &iter, first_index)
    {
        results[ret] = slot;

        if (indices) {
            indices[ret] = iter.index;
        }

        if (++ret == max_items) {
            break;
        }
    }

    return ret;
}

/**
 * @brief 在不丢数据的前提下尽量降低树高
 *
 * @details 当根节点只有一个孩子且该孩子位于 slots[0] 时，可以把孩子提升
 *          为新的根并释放旧根，循环执行直到不满足条件。若根不是间接
 *          指针则打印告警并放弃收缩。降到树高 0 时给被释放节点的
 *          slots[0] 打上间接标记，促使无锁读者重试。
 *
 * @param[in,out] root 基数树根
 */
static inline void radix_tree_shrink(struct radix_tree_root *root)
{
    /* try to shrink tree height */
    while (root->height > 0) {
        struct radix_tree_node *to_free = root->rnode;
        struct radix_tree_node *slot;

        if (!radix_tree_is_indirect_ptr(to_free)) {
            vmm_printf("%s Unexpected Indirect pointer\n", __func__);
            return;
        }

        to_free = indirect_to_ptr(to_free);

        /*
         * The candidate node has more than one child, or its child
         * is not at the leftmost slot, we cannot shrink.
         */
        if (to_free->count != 1) {
            break;
        }

        if (!to_free->slots[0]) {
            break;
        }

        /*
         * We don't need rcu_assign_pointer(), since we are simply
         * moving the node from one part of the tree to another: if it
         * was safe to dereference the old pointer to it
         * (to_free->slots[0]), it will be safe to dereference the new
         * one (root->rnode) as far as dependent read barriers go.
         */
        slot = to_free->slots[0];

        if (root->height > 1) {
            slot->parent = NULL;
            slot         = ptr_to_indirect(slot);
        }

        root->rnode = slot;
        root->height--;

        /*
         * We have a dilemma here. The node's slot[0] must not be
         * NULLed in case there are concurrent lookups expecting to
         * find the item. However if this was a bottom-level node,
         * then it may be subject to the slot pointer being visible
         * to callers dereferencing it. If item corresponding to
         * slot[0] is subsequently deleted, these callers would expect
         * their slot to become empty sooner or later.
         *
         * For example, lockless pagecache will look up a slot, deref
         * the page pointer, and if the page is 0 refcount it means it
         * was concurrently deleted from pagecache so try the deref
         * again. Fortunately there is already a requirement for logic
         * to retry the entire slot lookup -- the indirect pointer
         * problem (replacing direct root node with an indirect pointer
         * also results in a stale slot). So tag the slot as indirect
         * to force callers to retry.
         */
        if (root->height == 0) {
            *((uint64_t *)&to_free->slots[0]) |= RADIX_TREE_INDIRECT_PTR;
        }

        radix_tree_node_free(to_free);
    }
}

/**
 * @brief 删除指定键上的数据项
 *
 * @details 加写锁后按高度下降定位叶槽位；取出数据项后自底向上把沿途
 *          节点计数减一，计数归零的节点被回收，若仍有孩子则视情况收缩
 *          树高，最后把树清空或保留剩余结构。删除过程中被摘下的节点会
 *          延迟到下一轮循环再释放。
 *
 * @param[in,out] root  基数树根
 * @param[in]     index 待删除的键值
 *
 * @return 被删除的数据项；该键不存在或越界时返回 NULL
 */
void *radix_tree_delete(struct radix_tree_root *root, uint64_t index)
{
    struct radix_tree_node *node = NULL;
    struct radix_tree_node *slot = NULL;
    struct radix_tree_node *to_free;
    uint32_t                height, shift;
    int                     offset;
    uint64_t                irq_flags;

    vmm_write_lock_irq_save_lite(&root->lock, irq_flags);

    height = root->height;

    if (index > radix_tree_maxindex(height)) {
        goto out;
    }

    slot = root->rnode;

    if (height == 0) {
        root->rnode = NULL;
        goto out;
    }

    slot  = indirect_to_ptr(slot);
    shift = height * RADIX_TREE_MAP_SHIFT;

    do {
        if (slot == NULL) {
            goto out;
        }

        shift -= RADIX_TREE_MAP_SHIFT;
        offset = (index >> shift) & RADIX_TREE_MAP_MASK;
        node   = slot;
        slot   = slot->slots[offset];
    } while (shift);

    if (slot == NULL) {
        goto out;
    }

    to_free = NULL;

    /* Now free the nodes we do not need anymore */
    while (node) {
        node->slots[offset] = NULL;
        node->count--;

        /*
         * Queue the node for deferred freeing after the
         * last reference to it disappears (set NULL, above).
         */
        if (to_free) {
            radix_tree_node_free(to_free);
        }

        if (node->count) {
            if (node == indirect_to_ptr(root->rnode)) {
                radix_tree_shrink(root);
            }

            goto out;
        }

        /* Node with zero slots in use so free it */
        to_free = node;

        index >>= RADIX_TREE_MAP_SHIFT;
        offset = index & RADIX_TREE_MAP_MASK;
        node   = node->parent;
    }

    root->height = 0;
    root->rnode  = NULL;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (to_free) {
        radix_tree_node_free(to_free);
    }

out:
    vmm_write_unlock_irq_restore_lite(&root->lock, irq_flags);
    return slot;
}
