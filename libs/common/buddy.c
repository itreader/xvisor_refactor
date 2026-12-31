/**
 * Copyright (c) 2014 Anup Patel.
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file buddy.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief buddy 分配器库实现
 *
 * @details 把被管理内存按 2 的幂切成块（bin 编号即块大小的以 2 为底对数），
 *          每类块由一个 bin 双向链表按地址有序维护，多块相邻区域可合并升级；
 *          已分配区域另用一棵以地址区间为键的红黑树登记，便于按地址查找与释放。
 *          区域描述符（struct buddy_area）由调用者提供的 hk_area 内存静态切分，
 *          分配过程不会再有额外内存申请，描述符耗尽即视为无资源。
 */

#include <libs/buddy.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(fmt, ...) vmm_printf(fmt, ##__VA_ARGS__)
#else
#define DPRINTF(fmt, ...)
#endif

#define BLOCK_SIZE(bin_num)        (0x01UL << (bin_num))
#define BLOCK_MASK(bin_num)        (BLOCK_SIZE(bin_num) - 0x01UL)
#define BLOCK_COUNT(size, bin_num) ((size) >> (bin_num))
#define BLOCK_MIN_SIZE(ba)         BLOCK_SIZE((ba)->min_bin)
#define BLOCK_MAX_SIZE(ba)         BLOCK_SIZE((ba)->max_bin)

/** House-keeping structure for contiguous blocks belonging to a bin */
struct buddy_area {
    double_list_t    hk_head;
    red_black_node_t hk_rb;
    uint64_t         map;
    uint64_t         block_count;
    uint64_t         bin_num;
};

#define AREA_SIZE(a)  ((a)->block_count * BLOCK_SIZE((a)->bin_num))
#define AREA_START(a) ((a)->map)
#define AREA_END(a)   ((a)->map + AREA_SIZE(a))

/**
 * @brief 估算能容纳 size 字节的最小 bin 编号
 *
 * @details bin 编号即块大小的以 2 为底对数：bin b 的块大小为
 *          2^b 字节。size 小于最小块时返回 min_bin；否则从 min_bin
 *          向上查找第一个块大小不小于 size 的 bin；都不满足时返回
 *          max_bin（此时需要多个 max_bin 块才能凑够）。
 *
 * @param[in] ba   buddy 分配器，为 NULL 时返回 0
 * @param[in] size 需要的字节数
 *
 * @return 估算出的 bin 编号
 */
uint64_t buddy_estimate_bin(struct buddy_allocator *ba, uint64_t size)
{
    uint64_t bin, ret;

    if (!ba) {
        return 0;
    }

    if (size < BLOCK_SIZE(ba->min_bin)) {
        return ba->min_bin;
    }

    ret = ba->max_bin;

    for (bin = ba->min_bin; bin < ba->max_bin; bin++) {
        if (size <= BLOCK_SIZE(bin)) {
            ret = bin;
            break;
        }
    }

    return ret;
}

/**
 * @brief 把一块 buddy_area 管理描述符归还到空闲描述符链表
 *
 * @details 描述符来自调用者提供的 hk_area 区域，数量固定；本函数把
 *          a->hk_head 挂到 ba->hk_free_list 尾部并把空闲计数加一。
 *
 * @param[in,out] ba buddy 分配器，为 NULL 时直接返回
 * @param[in]     a  待归还的描述符，为 NULL 时直接返回
 */
static void buddy_hk_free(struct buddy_allocator *ba, struct buddy_area *a)
{
    irq_flags_t f;

    if (!ba || !a) {
        return;
    }

    vmm_spin_lock_irq_save_lite(&ba->hk_free_lock, f);
    list_add_tail(&a->hk_head, &ba->hk_free_list);
    ba->hk_free_count++;
    vmm_spin_unlock_irq_restore_lite(&ba->hk_free_lock, f);
}

/**
 * @brief 从空闲描述符链表取出一块 buddy_area 并填写其内容
 *
 * @details 描述符池由 buddy_allocator_init 预先把 hk_area 切分而成，
 *          本函数不分配内存，只做摘链和字段赋值，并把红黑节点复位。
 *
 * @param[in,out] ba          buddy 分配器，为 NULL 时返回 NULL
 * @param[in]     map         区域起始地址
 * @param[in]     bin_num     区域所在 bin（块大小的以 2 为底对数）
 * @param[in]     block_count 区域包含的块数
 *
 * @return 成功返回描述符指针；ba 为 NULL 或描述符池已耗尽时返回 NULL
 */
static struct buddy_area *buddy_hk_alloc(struct buddy_allocator *ba, uint64_t map, uint64_t bin_num, uint64_t block_count)
{
    irq_flags_t        f;
    double_list_t     *l;
    struct buddy_area *a = NULL;

    if (!ba) {
        return NULL;
    }

    vmm_spin_lock_irq_save_lite(&ba->hk_free_lock, f);

    if (!list_empty(&ba->hk_free_list)) {
        l = list_pop(&ba->hk_free_list);
        a = list_entry(l, struct buddy_area, hk_head);
        RB_CLEAR_NODE(&a->hk_rb);
        a->map         = map;
        a->block_count = block_count;
        a->bin_num     = bin_num;
        ba->hk_free_count--;
    }

    vmm_spin_unlock_irq_restore_lite(&ba->hk_free_lock, f);

    return a;
}

/**
 * @brief 查询当前空闲的描述符个数
 *
 * @param[in] ba buddy 分配器，为 NULL 时返回 0
 *
 * @return 空闲描述符数量
 */
uint64_t buddy_hk_area_free(struct buddy_allocator *ba)
{
    irq_flags_t f;
    uint64_t    ret;

    if (!ba) {
        return 0;
    }

    vmm_spin_lock_irq_save_lite(&ba->hk_free_lock, f);
    ret = ba->hk_free_count;
    vmm_spin_unlock_irq_restore_lite(&ba->hk_free_lock, f);

    return ret;
}

/**
 * @brief 查询描述符池的总容量
 *
 * @param[in] ba buddy 分配器，为 NULL 时返回 0
 *
 * @return 描述符总数（hk_area_size / sizeof(struct buddy_area)）
 */
uint64_t buddy_hk_area_total(struct buddy_allocator *ba)
{
    if (!ba) {
        return 0;
    }

    return ba->hk_total_count;
}

/**
 * @brief 在已分配区域红黑树中查找覆盖 addr 的区域（不加锁版本）
 *
 * @details 树以区域地址区间为键、区间互不重叠，因此比较 addr 与当前
 *          节点的 [AREA_START, AREA_END) 即可决定向左还是向右下降。
 *
 * @param[in]  ba                buddy 分配器，为 NULL 时返回 NULL
 * @param[in]  addr              待查找的地址
 * @param[out] alloc_map         可选，返回区域起始地址
 * @param[out] alloc_bin         可选，返回区域所在 bin
 * @param[out] alloc_block_count 可选，返回区域块数
 *
 * @return 找到时返回区域描述符，否则返回 NULL
 *
 * @note 调用者必须持有 ba->alloc_lock，本函数自身不加锁。
 */
static struct buddy_area *__buddy_alloc_find(
    struct buddy_allocator *ba, uint64_t addr, uint64_t *alloc_map, uint64_t *alloc_bin, uint64_t *alloc_block_count)
{
    red_black_node_t *n;

    if (!ba) {
        return NULL;
    }

    DPRINTF("%s: ba=%p addr=0x%lx\n", __func__, ba, addr);

    n = ba->alloc.red_black_node;

    while (n) {
        struct buddy_area *a = rb_entry(n, struct buddy_area, hk_rb);

        if ((AREA_START(a) <= addr) && (addr < AREA_END(a))) {
            if (alloc_map) {
                *alloc_map = a->map;
            }

            if (alloc_bin) {
                *alloc_bin = a->bin_num;
            }

            if (alloc_block_count) {
                *alloc_block_count = a->block_count;
            }

            return a;
        }

        if (addr < AREA_START(a)) {
            n = n->rb_left;
        } else if (AREA_END(a) <= addr) {
            n = n->rb_right;
        } else {
            BUG_ON(1);
        }
    }

    return NULL;
}

/**
 * @brief 在已分配区域红黑树中查找覆盖 addr 的区域
 *
 * @details 加 ba->alloc_lock 后转调 __buddy_alloc_find。
 *
 * @param[in]  ba                buddy 分配器，为 NULL 时返回 NULL
 * @param[in]  addr              待查找的地址
 * @param[out] alloc_map         可选，返回区域起始地址
 * @param[out] alloc_bin         可选，返回区域所在 bin
 * @param[out] alloc_block_count 可选，返回区域块数
 *
 * @return 找到时返回区域描述符，否则返回 NULL
 */
static struct buddy_area *buddy_alloc_find(
    struct buddy_allocator *ba, uint64_t addr, uint64_t *alloc_map, uint64_t *alloc_bin, uint64_t *alloc_block_count)
{
    irq_flags_t        f;
    struct buddy_area *ret;

    if (!ba) {
        return NULL;
    }

    DPRINTF("%s: ba=%p addr=0x%lx\n", __func__, ba, addr);

    vmm_spin_lock_irq_save_lite(&ba->alloc_lock, f);
    ret = __buddy_alloc_find(ba, addr, alloc_map, alloc_bin, alloc_block_count);
    vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);

    return ret;
}

/**
 * @brief 把一块已分配区域插入已分配区域红黑树（不加锁版本）
 *
 * @details 按地址区间比较下降到叶子，再用 rb_link_node 与
 *          rb_insert_color 完成链接与红黑平衡。区间不允许重叠，
 *          重叠时触发 BUG_ON。
 *
 * @param[in,out] ba buddy 分配器，为 NULL 时直接返回
 * @param[in]     a  待插入的区域描述符，为 NULL 时直接返回
 *
 * @note 调用者必须持有 ba->alloc_lock，本函数自身不加锁。
 */
static void __buddy_alloc_add(struct buddy_allocator *ba, struct buddy_area *a)
{
    uint64_t depth;
    red_black_node_t **new = NULL, *parent = NULL;
    struct buddy_area *parent_area = NULL;

    if (!ba || !a) {
        return;
    }

    DPRINTF("%s: ba=%p map=0x%lx bin_num=%lu block_count=%lu\n", __func__, ba, a->map, a->bin_num, a->block_count);

    depth = 0;
    new   = &(ba->alloc.red_black_node);

    while (*new) {
        parent      = *new;
        parent_area = rb_entry(parent, struct buddy_area, hk_rb);

        if (AREA_END(a) <= AREA_START(parent_area)) {
            new = &parent->rb_left;
        } else if (AREA_END(parent_area) <= AREA_START(a)) {
            new = &parent->rb_right;
        } else {
            BUG_ON(1);
        }

        depth++;
    }

    rb_link_node(&a->hk_rb, parent, new);
    rb_insert_color(&a->hk_rb, &ba->alloc);
}

/**
 * @brief 把一块已分配区域插入已分配区域红黑树
 *
 * @details 加 ba->alloc_lock 后转调 __buddy_alloc_add。
 *
 * @param[in,out] ba buddy 分配器，为 NULL 时直接返回
 * @param[in]     a  待插入的区域描述符，为 NULL 时直接返回
 */
static void buddy_alloc_add(struct buddy_allocator *ba, struct buddy_area *a)
{
    irq_flags_t f;

    if (!ba || !a) {
        return;
    }

    DPRINTF("%s: ba=%p map=0x%lx bin_num=%lu block_count=%lu\n", __func__, ba, a->map, a->bin_num, a->block_count);

    vmm_spin_lock_irq_save_lite(&ba->alloc_lock, f);
    __buddy_alloc_add(ba, a);
    vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);
}

/**
 * @brief 从已分配区域红黑树中摘除一块区域（不加锁版本）
 *
 * @param[in,out] ba buddy 分配器，为 NULL 时直接返回
 * @param[in]     a  待摘除的区域描述符，为 NULL 时直接返回
 *
 * @note 调用者必须持有 ba->alloc_lock，本函数自身不加锁。
 */
static void __buddy_alloc_del(struct buddy_allocator *ba, struct buddy_area *a)
{
    if (!ba || !a) {
        return;
    }

    DPRINTF("%s: ba=%p map=0x%lx bin_num=%lu block_count=%lu\n", __func__, ba, a->map, a->bin_num, a->block_count);

    rb_erase(&a->hk_rb, &ba->alloc);
}

/**
 * @brief 把一块空闲区域还入对应 bin，并尝试与相邻区域合并
 *
 * @details 先按地址有序插入 bin 的双向链表，再分别检查与后继、前驱
 *          是否首尾相接：相接则合并成更大的区域。随后按更大块大小
 *          （bin_num + 1）的对齐规则，把可凑成更大块的部分拆出并
 *          升级到上一个 bin，可能产生一块需要继续归还的残余区域。
 *          合并/升级会消耗描述符，描述符不足时放弃升级。
 *
 * @param[in,out] ba buddy 分配器，为 NULL 时返回 NULL
 * @param[in]     a  待归还的区域描述符，为 NULL 或 bin 越界时返回 NULL
 *
 * @return 需要继续升级归还的残余区域；没有残余名返回 NULL
 *
 * @note 本函数只完成单层升级，残余区域由 buddy_bins_put 循环处理，
 *       请勿在外部直接调用。
 */
static struct buddy_area *__buddy_bins_put(struct buddy_allocator *ba, struct buddy_area *a)
{
    bool               done;
    irq_flags_t        f;
    uint64_t           bin_num;
    struct buddy_area *b, *c, *merge_area, *residue;

    /* Sanity checks */
    if (!ba || !a || (a->bin_num < ba->min_bin) || (a->bin_num > ba->max_bin)) {
        return NULL;
    }

    DPRINTF("%s: ba=%p map=0x%lx bin_num=%lu block_count=%lu\n", __func__, ba, a->map, a->bin_num, a->block_count);

    /* Save the bin number */
    bin_num = a->bin_num;

    /* Lock desired bin */
    vmm_spin_lock_irq_save_lite(&ba->bins_lock[bin_num], f);

    /* Initialize area pointer required for block merging */
    residue    = NULL;
    merge_area = a;

    /* Add blocks to buddy areas in sorted fashion */
    done       = FALSE;
    list_for_each_entry(b, &ba->bins[bin_num], hk_head)
    {
        if (AREA_END(a) == AREA_START(b)) {
            b->map = a->map;
            b->block_count += a->block_count;
            buddy_hk_free(ba, a);
            merge_area = b;

            if (!list_is_first(&b->hk_head, &ba->bins[bin_num])) {
                c = list_entry(b->hk_head.prev, struct buddy_area, hk_head);

                if (AREA_END(c) == AREA_START(b)) {
                    c->block_count += b->block_count;
                    list_del(&b->hk_head);
                    buddy_hk_free(ba, b);
                    merge_area = c;
                }
            }

            done = TRUE;
            break;
        } else if (AREA_END(b) == AREA_START(a)) {
            b->block_count += a->block_count;
            buddy_hk_free(ba, a);
            merge_area = b;

            if (!list_is_last(&b->hk_head, &ba->bins[bin_num])) {
                c = list_entry(b->hk_head.next, struct buddy_area, hk_head);

                if (AREA_END(b) == AREA_START(c)) {
                    b->block_count += c->block_count;
                    list_del(&c->hk_head);
                    buddy_hk_free(ba, c);
                    merge_area = b;
                }
            }

            done = TRUE;
            break;
        } else if (AREA_END(a) < AREA_START(b)) {
            list_add_tail(&a->hk_head, &b->hk_head);
            done = TRUE;
            break;
        }
    }

    if (!done) {
        list_add_tail(&a->hk_head, &ba->bins[bin_num]);
    }

    /* If desired bin is max_bin then no need to go further */
    if (bin_num == ba->max_bin) {
        goto skip;
    }

    /* Do block merging on recently updated buddy area */
    if ((AREA_START(merge_area) & BLOCK_MASK(bin_num + 1)) && (merge_area->block_count >= 3)) {
        /* Merge area start is not aligned to bigger bin
         * and it has 3 or more blocks
         */
        a = buddy_hk_alloc(ba, merge_area->map, bin_num, 1);

        if (!a) {
            goto skip;
        }

        merge_area->map += BLOCK_SIZE(bin_num);
        merge_area->block_count--;
        list_add_tail(&a->hk_head, &merge_area->hk_head);
    }

    if (!(AREA_START(merge_area) & BLOCK_MASK(bin_num + 1)) && (merge_area->block_count >= 2)) {
        /* Merge area start is aligned to bigger bin
         * and it has 2 or more blocks
         */
        residue = buddy_hk_alloc(ba, merge_area->map, bin_num + 1, merge_area->block_count >> 1);

        if (!residue) {
            goto skip;
        }

        merge_area->map += AREA_SIZE(residue);
        merge_area->block_count -= residue->block_count << 1;

        if (!merge_area->block_count) {
            list_del(&merge_area->hk_head);
            buddy_hk_free(ba, merge_area);
        }
    }

skip:
    /* Unlock desired bin */
    vmm_spin_unlock_irq_restore_lite(&ba->bins_lock[bin_num], f);

    /* Return residuce blocks */
    return residue;
}

/**
 * @brief 把空闲区域还入 bin，并逐层合并升级直到无法继续
 *
 * @details 反复调用 __buddy_bins_put 处理其返回的残余区域，
 *          直到残余为 NULL。
 *
 * @param[in,out] ba buddy 分配器
 * @param[in]     a  待归还的区域描述符
 */
static void buddy_bins_put(struct buddy_allocator *ba, struct buddy_area *a)
{
    struct buddy_area *residue;

    DPRINTF("%s: ba=%p map=0x%lx bin_num=%lu block_count=%lu\n", __func__, ba, a->map, a->bin_num, a->block_count);

    residue = __buddy_bins_put(ba, a);

    while (residue) {
        residue = __buddy_bins_put(ba, residue);
    }
}

/**
 * @brief 从指定 bin 申请 block_count 个连续块
 *
 * @details 先在本 bin 中找块数足够的区域，从区域头部切出所需块数；
 *          本 bin 不足时递归向 bin_num + 1 申请，拿到更大的块后
 *          降级成两个本 bin 块，多出的部分作为残余区域归还。
 *          切分剩余的块会原样留在链表中。
 *
 * @param[in,out] ba          buddy 分配器
 * @param[in]     bin_num     申请的 bin（块大小的以 2 为底对数）
 * @param[in]     block_count 申请的块数，必须非 0
 *
 * @return 成功返回只含 block_count 个块的新区域；参数非法、bin 越界、
 *         空间不足或描述符耗尽时返回 NULL
 *
 * @note 块以 2^bin_num 为粒度分配，地址天然按块大小对齐。
 */
static struct buddy_area *buddy_bins_get(struct buddy_allocator *ba, uint64_t bin_num, uint64_t block_count)
{
    bool               found;
    irq_flags_t        f;
    struct buddy_area *a, *residue, *ret;

    /* Sanity checks */
    if (!ba || !block_count || (bin_num < ba->min_bin) || (bin_num > ba->max_bin)) {
        return NULL;
    }

    DPRINTF("%s: ba=%p bin_num=%lu block_count=%lu\n", __func__, ba, bin_num, block_count);

    /* Lock desired bin */
    vmm_spin_lock_irq_save_lite(&ba->bins_lock[bin_num], f);

    /* Initialize return value */
    ret     = NULL;
    residue = NULL;

    /* Try to find existing buddy area of desired bin */
    found   = FALSE;
    list_for_each_entry(a, &ba->bins[bin_num], hk_head)
    {
        if (block_count <= a->block_count) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        /* Create a buddy area from desired bin */
        ret = buddy_hk_alloc(ba, a->map, bin_num, block_count);

        if (!ret) {
            goto skip;
        }

        /* Update existing buddy area */
        a->map += block_count * BLOCK_SIZE(bin_num);
        a->block_count -= block_count;

        /* If existing buddy area is empty then free it */
        if (!a->block_count) {
            list_del(&a->hk_head);
            buddy_hk_free(ba, a);
        }
    } else {
        /* Create a buddy area from bigger bin */
        ret = buddy_bins_get(ba, bin_num + 1, (block_count + 1) >> 1);

        if (!ret) {
            goto skip;
        }

        /* Downgrade bigger bin to desired bin */
        ret->bin_num     = ret->bin_num - 1;
        ret->block_count = ret->block_count * 2;

        /* If we have desired buddy area then return else
         * create new buddy area for residue blocks
         */
        if (ret->block_count == block_count) {
            goto skip;
        }

        residue = buddy_hk_alloc(ba, ret->map + block_count * BLOCK_SIZE(bin_num), bin_num, ret->block_count - block_count);

        if (!residue) {
            goto skip;
        }

        /* Make sure we return only requested number of blocks */
        ret->block_count = block_count;
    }

skip:
    /* Unlock desired bin */
    vmm_spin_unlock_irq_restore_lite(&ba->bins_lock[bin_num], f);

    /* Put back residuce blocks */
    if (residue) {
        buddy_bins_put(ba, residue);
    }

    return ret;
}

/**
 * @brief 在指定 bin 中预留一段指定地址的区间
 *
 * @details 先把起始地址向下、结束地址向上按块对齐，得到覆盖该区间的
 *          块范围；再在 bin 链表中查找完整包含该范围的空闲区域，
 *          从中切出 [addr, addr + size) 作为预留结果，并把前后的
 *          剩余块分别留在原区域或追加为新区域。
 *
 * @param[in,out] ba      buddy 分配器
 * @param[in]     bin_num 目标 bin
 * @param[in]     addr    预留区间起始地址
 * @param[in]     size    预留字节数
 *
 * @return 成功返回描述预留区域的描述符；参数非法、本 bin 中不存在
 *         足以覆盖该区间的空闲区域或描述符耗尽时返回 NULL
 */
static struct buddy_area *buddy_bins_reserve(struct buddy_allocator *ba, uint64_t bin_num, uint64_t addr, uint64_t size)
{
    bool               found;
    irq_flags_t        f;
    uint64_t           block_count;
    struct buddy_area *a, *b, *ret = NULL;

    /* Sanity checks */
    if (!ba || !size || (bin_num < ba->min_bin) || (bin_num > ba->max_bin)) {
        return NULL;
    }

    DPRINTF("%s: ba=%p bin_num=%lu addr=0x%lx size=%lu\n", __func__, ba, bin_num, addr, size);

    /* Align address to block boundary */
    size        = size + (addr - (addr & ~BLOCK_MASK(bin_num)));
    addr        = addr & ~BLOCK_MASK(bin_num);

    /* Compute block count */
    block_count = BLOCK_COUNT(size, bin_num);

    if ((block_count * BLOCK_SIZE(bin_num)) < size) {
        block_count++;
    }

    size = block_count * BLOCK_SIZE(bin_num);

    /* Lock desired bin */
    vmm_spin_lock_irq_save_lite(&ba->bins_lock[bin_num], f);

    /* Try to find existing buddy area of desired bin */
    found = FALSE;
    list_for_each_entry(a, &ba->bins[bin_num], hk_head)
    {
        if ((AREA_START(a) <= addr) && (addr < AREA_END(a)) && (AREA_START(a) <= (addr + size)) && ((addr + size) <= AREA_END(a))) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        goto skip;
    }

    /* Create a buddy area from desired bin */
    ret = buddy_hk_alloc(ba, addr, bin_num, block_count);

    if (!ret) {
        goto skip;
    }

    /* If we have few blocks between ret area end and
     * found area end them add them back after found area.
     */
    if (BLOCK_COUNT(AREA_END(a) - AREA_END(ret), bin_num)) {
        b = buddy_hk_alloc(ba, AREA_END(ret), bin_num, BLOCK_COUNT(AREA_END(a) - AREA_END(ret), bin_num));

        if (!b) {
            buddy_hk_free(ba, ret);
            ret = NULL;
            goto skip;
        }

        list_add(&b->hk_head, &a->hk_head);
    }

    /* Update existing buddy area */
    a->block_count = BLOCK_COUNT(AREA_START(ret) - AREA_START(a), bin_num);

    /* If existing buddy area is empty then free it */
    if (!a->block_count) {
        list_del(&a->hk_head);
        buddy_hk_free(ba, a);
    }

skip:
    /* Unlock desired bin */
    vmm_spin_unlock_irq_restore_lite(&ba->bins_lock[bin_num], f);

    return ret;
}

/**
 * @brief 统计指定 bin 中的空闲区域（链表节点）个数
 *
 * @param[in] ba      buddy 分配器
 * @param[in] bin_num 目标 bin
 *
 * @return 区域个数；ba 为 NULL 或 bin 越界时返回 0
 */
uint64_t buddy_bins_area_count(struct buddy_allocator *ba, uint64_t bin_num)
{
    irq_flags_t        f;
    uint64_t           ret;
    struct buddy_area *a;

    /* Sanity checks */
    if (!ba || (bin_num < ba->min_bin) || (bin_num > ba->max_bin)) {
        return 0;
    }

    /* Lock desired bin */
    vmm_spin_lock_irq_save_lite(&ba->bins_lock[bin_num], f);

    /* Count areas */
    ret = 0;
    list_for_each_entry(a, &ba->bins[bin_num], hk_head)
    {
        ret++;
    }

    /* Unlock desired bin */
    vmm_spin_unlock_irq_restore_lite(&ba->bins_lock[bin_num], f);

    return ret;
}

/**
 * @brief 统计指定 bin 中的空闲块总数
 *
 * @details 遍历 bin 链表累加各区域的 block_count。
 *
 * @param[in] ba      buddy 分配器
 * @param[in] bin_num 目标 bin
 *
 * @return 空闲块数；ba 为 NULL 或 bin 越界时返回 0
 */
uint64_t buddy_bins_block_count(struct buddy_allocator *ba, uint64_t bin_num)
{
    irq_flags_t        f;
    uint64_t           ret;
    struct buddy_area *a;

    /* Sanity checks */
    if (!ba || (bin_num < ba->min_bin) || (bin_num > ba->max_bin)) {
        return 0;
    }

    /* Lock desired bin */
    vmm_spin_lock_irq_save_lite(&ba->bins_lock[bin_num], f);

    /* Count areas */
    ret = 0;
    list_for_each_entry(a, &ba->bins[bin_num], hk_head)
    {
        ret += a->block_count;
    }

    /* Unlock desired bin */
    vmm_spin_unlock_irq_restore_lite(&ba->bins_lock[bin_num], f);

    return ret;
}

/**
 * @brief 统计分配器当前可用的空闲字节数
 *
 * @details 对每个 bin 累加“块数 × 块大小”，即未被分配或预留的内存总量。
 *
 * @param[in] ba buddy 分配器
 *
 * @return 空闲字节数；ba 为 NULL 时返回 0
 */
uint64_t buddy_bins_free_space(struct buddy_allocator *ba)
{
    uint64_t bin, ret;

    /* Sanity checks */
    if (!ba) {
        return 0;
    }

    /* Count free space */
    ret = 0;

    for (bin = ba->min_bin; bin <= ba->max_bin; bin++) {
        ret += buddy_bins_block_count(ba, bin) * BLOCK_SIZE(bin);
    }

    return ret;
}

/**
 * @brief 从 buddy 分配器申请 size 字节内存
 *
 * @details 先用 buddy_estimate_bin 估算 bin 并把 size 向上取整成块数，
 *          通过 buddy_bins_get 取块；成功后把区域降级到 min_bin 粒度，
 *          把超出 size 的尾部块归还 bin 以减少浪费，最后把区域插入
 *          已分配区域红黑树并回填起始地址。分配地址按 min_bin 块对齐。
 *
 * @param[in,out] ba   buddy 分配器
 * @param[in]     size 申请字节数，必须非 0
 * @param[out]    addr 成功时写入分配到的起始地址
 *
 * @return 成功返回 VMM_OK；参数非法返回 VMM_ERR_INVALID；空间不足
 *         返回 VMM_ERR_NOMEM
 *
 * @note 尾部多余块切分需要空闲描述符，描述符耗尽时函数仍然成功返回，
 *       但调用者拿到的内存会大于请求值。属代码现状，本批仅登记不改。
 */
int buddy_mem_alloc(struct buddy_allocator *ba, uint64_t size, uint64_t *addr)
{
    struct buddy_area *a, *t;
    uint64_t           bin_num, block_count;

    /* Sanity checks */
    if (!ba || !size || !addr) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p size=%lu\n", __func__, ba, size);

    /* Estimated bin number and block count */
    bin_num     = buddy_estimate_bin(ba, size);
    block_count = BLOCK_COUNT(size, bin_num);

    if ((block_count * BLOCK_SIZE(bin_num)) < size) {
        block_count++;
    }

    /* Get buddy area from bins */
    a = buddy_bins_get(ba, bin_num, block_count);

    if (!a) {
        return VMM_ERR_NOMEM;
    }

    /* Downgrade to smallest bin */
    a->block_count = a->block_count * (0x1UL << (a->bin_num - ba->min_bin));
    a->bin_num     = ba->min_bin;

    /* Try to reduce memory wastage */
    block_count    = BLOCK_COUNT(size, a->bin_num);

    if ((block_count * BLOCK_SIZE(a->bin_num)) < size) {
        block_count++;
    }

    if (block_count < a->block_count) {
        t = buddy_hk_alloc(ba, AREA_START(a) + block_count * BLOCK_SIZE(a->bin_num), a->bin_num, a->block_count - block_count);

        if (!t) {
            goto skip;
        }

        a->block_count = block_count;
        buddy_bins_put(ba, t);
    }

skip:
    /* Add buddy area to alloc tree */
    buddy_alloc_add(ba, a);

    /* Return allocated address */
    *addr = a->map;

    return VMM_OK;
}

/**
 * @brief 申请按 2^order 字节对齐的 size 字节内存
 *
 * @details 先按 size 估算 bin；若所需对齐比估算 bin 更大，则直接从
 *          编号为 order 的 bin 取整块再逐级降级切分，否则按普通流程
 *          取块。最后统一降到 min_bin 粒度并归还多余尾部块。
 *          bin 编号不小于 order 的块起始地址天然按 2^order 对齐。
 *
 * @param[in,out] ba    buddy 分配器
 * @param[in]     order 对齐的以 2 为底对数（即对齐字节数 = 2^order）
 * @param[in]     size  申请字节数，必须非 0
 * @param[out]    addr  成功时写入分配到的起始地址
 *
 * @return 成功返回 VMM_OK；参数非法或 order 超过 max_bin 返回
 *         VMM_ERR_INVALID；空间不足返回 VMM_ERR_NOMEM
 */
int buddy_mem_aligned_alloc(struct buddy_allocator *ba, uint64_t order, uint64_t size, uint64_t *addr)
{
    struct buddy_area *a, *t;
    uint64_t           bin_num, block_count;
    uint64_t           order_bin_num, order_block_count;

    /* Sanity checks */
    if (!ba || !size || !addr || (ba->max_bin < order)) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p order=%lu size=%lu\n", __func__, ba, order, size);

    /* Estimated bin number and block count */
    bin_num     = buddy_estimate_bin(ba, size);
    block_count = BLOCK_COUNT(size, bin_num);

    if ((block_count * BLOCK_SIZE(bin_num)) < size) {
        block_count++;
    }

    /* Desired bin number and block count */
    order_bin_num     = order;
    order_block_count = BLOCK_COUNT(size, order_bin_num);

    if ((order_block_count * BLOCK_SIZE(order_bin_num)) < size) {
        order_block_count++;
    }

    if (order_bin_num <= bin_num) {
        /* Get buddy area from estimated bin */
        a = buddy_bins_get(ba, bin_num, block_count);

        if (!a) {
            return VMM_ERR_NOMEM;
        }
    } else {
        /* Get buddy area from desired bin */
        a = buddy_bins_get(ba, order_bin_num, order_block_count);

        if (!a) {
            return VMM_ERR_NOMEM;
        }

        /* Downgrade bin number to estimated bin */
        a->block_count = a->block_count * (0x1UL << (order_bin_num - bin_num));
        a->bin_num     = bin_num;

        /* If we have residue blocks then put back to bins */
        if (block_count < a->block_count) {
            t = buddy_hk_alloc(ba, a->map + block_count * BLOCK_SIZE(bin_num), bin_num, a->block_count - block_count);

            if (!t) {
                goto skip;
            }

            a->block_count = block_count;
            buddy_bins_put(ba, t);
        }
    }

    /* Downgrade to smallest bin */
    a->block_count = a->block_count * (0x1UL << (a->bin_num - ba->min_bin));
    a->bin_num     = ba->min_bin;

    /* Try to reduce memory wastage */
    block_count    = BLOCK_COUNT(size, a->bin_num);

    if ((block_count * BLOCK_SIZE(a->bin_num)) < size) {
        block_count++;
    }

    if (block_count < a->block_count) {
        t = buddy_hk_alloc(ba, AREA_START(a) + block_count * BLOCK_SIZE(a->bin_num), a->bin_num, a->block_count - block_count);

        if (!t) {
            goto skip;
        }

        a->block_count = block_count;
        buddy_bins_put(ba, t);
    }

skip:
    /* Add buddy area to alloc tree */
    buddy_alloc_add(ba, a);

    /* Return allocated address */
    *addr = a->map;

    return VMM_OK;
}

/**
 * @brief 从空闲内存中预留一段指定地址区间
 *
 * @details 从 min_bin 到 max_bin 依次尝试 buddy_bins_reserve，取第一个
 *          能覆盖 [addr, addr + size) 的 bin；成功后把区域降级到
 *          min_bin 粒度，并把首尾多余块归还 bin。预留结果会插入
 *          已分配区域红黑树，之后可用 buddy_mem_free 释放。
 *
 * @param[in,out] ba   buddy 分配器
 * @param[in]     addr 预留起始地址，必须落在 [mem_start, mem_start + mem_size)
 * @param[in]     size 预留字节数，必须非 0
 *
 * @return 成功返回 VMM_OK；参数非法或地址超出管理范围返回
 *         VMM_ERR_INVALID；该区间已被占用返回 VMM_ERR_NOTAVAIL
 *
 * @note 未校验 addr 到 size 的结束地址是否越过管理区末尾，略超末尾
 *       时因找不到覆盖区间而返回 VMM_ERR_NOTAVAIL。属代码现状，本批仅登记不改。
 */
int buddy_mem_reserve(struct buddy_allocator *ba, uint64_t addr, uint64_t size)
{
    struct buddy_area *a = NULL, *b;
    uint64_t           bin, tsz;

    /* Sanity checks */
    if (!ba || !size || (addr < ba->mem_start) || ((ba->mem_start + ba->mem_size) <= addr)) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p addr=0x%lx size=%lu\n", __func__, ba, addr, size);

    /* Try to reserve from smallest bin to biggest bin */
    for (bin = ba->min_bin; bin <= ba->max_bin; bin++) {
        a = buddy_bins_reserve(ba, bin, addr, size);

        if (a) {
            break;
        }
    }

    if (!a) {
        return VMM_ERR_NOTAVAIL;
    }

    /* Downgrade to smallest bin */
    a->block_count = a->block_count * (0x1UL << (a->bin_num - ba->min_bin));
    a->bin_num     = ba->min_bin;

    /* Collect residue from start of reserved buddy area */
    if (BLOCK_COUNT(addr - AREA_START(a), a->bin_num)) {
        b = buddy_hk_alloc(ba, AREA_START(a), a->bin_num, BLOCK_COUNT(addr - AREA_START(a), a->bin_num));

        if (!b) {
            goto skip;
        }

        a->map         = a->map + AREA_SIZE(b);
        a->block_count = a->block_count - b->block_count;
        buddy_bins_put(ba, b);
    }

    /* Collect residue from end of reserved buddy area */
    tsz = (addr + size) & BLOCK_MASK(a->bin_num);

    if (tsz) {
        tsz = size + (BLOCK_SIZE(a->bin_num) - tsz);
    } else {
        tsz = size;
    }

    if (BLOCK_COUNT(AREA_END(a) - (addr + tsz), a->bin_num)) {
        b = buddy_hk_alloc(ba, (addr + tsz), a->bin_num, BLOCK_COUNT(AREA_END(a) - (addr + tsz), a->bin_num));

        if (!b) {
            goto skip;
        }

        a->block_count = a->block_count - b->block_count;
        buddy_bins_put(ba, b);
    }

skip:
    /* Add buddy area to alloc tree */
    buddy_alloc_add(ba, a);

    return VMM_OK;
}

/**
 * @brief 查询 addr 所属的已分配/已预留区域信息
 *
 * @details 在已分配区域红黑树中查找覆盖 addr 的区域，并回填其起始
 *          地址、bin 编号与总字节数。
 *
 * @param[in]  ba         buddy 分配器
 * @param[in]  addr       待查询地址，必须落在管理范围内
 * @param[out] alloc_addr 可选，返回区域起始地址
 * @param[out] alloc_bin  可选，返回区域 bin 编号
 * @param[out] alloc_size 可选，返回区域字节数（块数 × 块大小）
 *
 * @return 成功返回 VMM_OK；参数非法或 addr 超出管理范围返回
 *         VMM_ERR_INVALID；addr 不属于任何已分配区域返回 VMM_ERR_NOTAVAIL
 */
int buddy_mem_find(struct buddy_allocator *ba, uint64_t addr, uint64_t *alloc_addr, uint64_t *alloc_bin, uint64_t *alloc_size)
{
    struct buddy_area *a;
    uint64_t           a_addr, a_bin, a_block_count;

    /* Sanity checks */
    if (!ba || (addr < ba->mem_start) || ((ba->mem_start + ba->mem_size) <= addr)) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p addr=0x%lx\n", __func__, ba, addr);

    /* Find buddy area from alloc tree */
    a = buddy_alloc_find(ba, addr, &a_addr, &a_bin, &a_block_count);

    if (!a) {
        return VMM_ERR_NOTAVAIL;
    }

    /* Fill-up return values */
    if (alloc_addr) {
        *alloc_addr = a_addr;
    }

    if (alloc_bin) {
        *alloc_bin = a_bin;
    }

    if (alloc_size) {
        *alloc_size = BLOCK_SIZE(a_bin) * a_block_count;
    }

    return VMM_OK;
}

/**
 * @brief 释放 addr 所在的整块已分配区域
 *
 * @details 在已分配区域红黑树中找到覆盖 addr 的区域，摘除后整块归还
 *          对应 bin 并尝试合并。addr 只用于定位，不必等于区域起始地址。
 *
 * @param[in,out] ba   buddy 分配器
 * @param[in]     addr 已分配区域内的任一地址
 *
 * @return 成功返回 VMM_OK；参数非法或 addr 超出管理范围返回
 *         VMM_ERR_INVALID；addr 不属于任何已分配区域返回 VMM_ERR_NOTAVAIL
 */
int buddy_mem_free(struct buddy_allocator *ba, uint64_t addr)
{
    irq_flags_t        f;
    struct buddy_area *a;

    /* Sanity checks */
    if (!ba || (addr < ba->mem_start) || ((ba->mem_start + ba->mem_size) <= addr)) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p addr=0x%lx\n", __func__, ba, addr);

    /* Acquire alloc lock */
    vmm_spin_lock_irq_save_lite(&ba->alloc_lock, f);

    /* Find buddy area from alloc tree */
    a = __buddy_alloc_find(ba, addr, NULL, NULL, NULL);

    if (!a) {
        vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);
        return VMM_ERR_NOTAVAIL;
    }

    /* Delete buddy area from alloc tree */
    __buddy_alloc_del(ba, a);

    /* Release alloc lock */
    vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);

    /* Put back blocks to bins */
    buddy_bins_put(ba, a);

    return VMM_OK;
}

/**
 * @brief 只释放已分配区域中的一段，其余部分仍保持已分配状态
 *
 * @details 找到覆盖 addr 的区域后降级到 min_bin 粒度，检查释放区间
 *          的起止地址都按 min_bin 块对齐；随后把首尾未释放的块切分
 *          出来重新挂回已分配区域红黑树，最后把中间被释放的块归还 bin。
 *
 * @param[in,out] ba   buddy 分配器
 * @param[in]     addr 释放区间起始地址
 * @param[in]     size 释放字节数
 *
 * @return 成功返回 VMM_OK；参数非法、addr 超出管理范围或释放区间
 *         未按块对齐返回 VMM_ERR_INVALID；addr 不属于任何已分配区域
 *         返回 VMM_ERR_NOTAVAIL
 *
 * @note 未校验 addr + size 是否超过所属区域末尾，越界时无符号减法
 *       下溢，若越界长度恰好按块对齐则会把巨大块数写进描述符。
 *       属代码现状，本批仅登记不改。
 */
int buddy_mem_partial_free(struct buddy_allocator *ba, uint64_t addr, uint64_t size)
{
    irq_flags_t        f;
    struct buddy_area *a, *b;
    uint64_t           old_bin_num, old_block_count;

    /* Sanity checks */
    if (!ba || (addr < ba->mem_start) || ((ba->mem_start + ba->mem_size) <= addr)) {
        return VMM_ERR_INVALID;
    }

    DPRINTF("%s: ba=%p addr=0x%lx size=%lu\n", __func__, ba, addr, size);

    /* Acquire alloc lock */
    vmm_spin_lock_irq_save_lite(&ba->alloc_lock, f);

    /* Find buddy area from alloc tree */
    a = __buddy_alloc_find(ba, addr, NULL, NULL, NULL);

    if (!a) {
        vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);
        return VMM_ERR_NOTAVAIL;
    }

    /* Downgrade to smallest bin */
    old_bin_num     = a->bin_num;
    old_block_count = a->block_count;
    a->block_count  = a->block_count * (0x1UL << (a->bin_num - ba->min_bin));
    a->bin_num      = ba->min_bin;

    /* More sanity checks */
    if (BLOCK_COUNT(addr - AREA_START(a), a->bin_num) && (addr & BLOCK_MASK(a->bin_num))) {
        a->block_count = old_block_count;
        a->bin_num     = old_bin_num;
        vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);
        return VMM_ERR_INVALID;
    }

    if (BLOCK_COUNT(AREA_END(a) - (addr + size), a->bin_num) && ((addr + size) & BLOCK_MASK(a->bin_num))) {
        a->block_count = old_block_count;
        a->bin_num     = old_bin_num;
        vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);
        return VMM_ERR_INVALID;
    }

    /* Delete buddy area from alloc tree */
    __buddy_alloc_del(ba, a);

    /* Release alloc lock */
    vmm_spin_unlock_irq_restore_lite(&ba->alloc_lock, f);

    /* Collect residue from start of freed buddy area */
    if (BLOCK_COUNT(addr - AREA_START(a), a->bin_num) && !(addr & BLOCK_MASK(a->bin_num))) {
        b = buddy_hk_alloc(ba, AREA_START(a), a->bin_num, BLOCK_COUNT(addr - AREA_START(a), a->bin_num));

        if (!b) {
            goto skip;
        }

        a->map         = a->map + AREA_SIZE(b);
        a->block_count = a->block_count - b->block_count;
        buddy_alloc_add(ba, b);
    }

    /* Collect residue from end of freed buddy area */
    if (BLOCK_COUNT(AREA_END(a) - (addr + size), a->bin_num) && !((addr + size) & BLOCK_MASK(a->bin_num))) {
        b = buddy_hk_alloc(ba, (addr + size), a->bin_num, BLOCK_COUNT(AREA_END(a) - (addr + size), a->bin_num));

        if (!b) {
            goto skip;
        }

        a->block_count = a->block_count - b->block_count;
        buddy_alloc_add(ba, b);
    }

skip:
    /* Put back blocks to bins */
    buddy_bins_put(ba, a);

    return VMM_OK;
}

/**
 * @brief 初始化 buddy 分配器实例
 *
 * @details 把调用者提供的 hk_area 按 struct buddy_area 大小切分成描述符
 *          池并全部挂入空闲链表，然后保存内存区配置、初始化各 bin 的
 *          自旋锁与链表、清空已分配区域红黑树。最后从 mem_start 开始，
 *          按 buddy_estimate_bin 自大到小把整段内存切成空闲区域放入
 *          对应 bin，因此初始状态整段内存都可分配。
 *
 * @param[in,out] ba          待初始化的分配器实例
 * @param[in]     hk_area     描述符池内存，由调用者提供且生命周期需覆盖分配器
 * @param[in]     hk_area_size 描述符池字节数，至少容纳一个描述符
 * @param[in]     mem_start   被管理内存的起始地址，须按 2^min_bin 对齐
 * @param[in]     mem_size    被管理内存字节数，须不小于 2^min_bin
 * @param[in]     min_bin     最小块大小的以 2 为底对数
 * @param[in]     max_bin     最大块大小的以 2 为底对数，须不小于 min_bin
 *
 * @return 成功返回 VMM_OK；ba 或 hk_area 为空返回 VMM_ERR_FAIL；
 *         其它参数越界返回 VMM_ERR_INVALID；描述符池不足返回
 *         VMM_ERR_NOMEM
 */
int buddy_allocator_init(
    struct buddy_allocator *ba, void *hk_area, uint64_t hk_area_size, uint64_t mem_start, uint64_t mem_size, uint64_t min_bin, uint64_t max_bin)
{
    uint64_t           i, bin, count;
    struct buddy_area *a = NULL;

    /* Sanity checks */
    if (!ba || !hk_area) {
        return VMM_ERR_FAIL;
    }

    if ((min_bin > max_bin) || (BUDDY_MAX_SUPPORTED_BIN <= min_bin) || (BUDDY_MAX_SUPPORTED_BIN <= max_bin) || (mem_size < (1 << min_bin)) ||
        (mem_start & BLOCK_MASK(min_bin)) || ((mem_start + mem_size) <= mem_start) || (hk_area_size < sizeof(struct buddy_area))) {
        return VMM_ERR_INVALID;
    }

    /* Initialize house-keeping */
    ba->hk_area      = hk_area;
    ba->hk_area_size = hk_area_size;
    INIT_SPIN_LOCK(&ba->hk_free_lock);
    ba->hk_total_count = ba->hk_area_size / sizeof(struct buddy_area);
    ba->hk_free_count  = ba->hk_total_count;
    INIT_LIST_HEAD(&ba->hk_free_list);

    for (i = 0; i < ba->hk_total_count; i++) {
        a = ba->hk_area + i * sizeof(struct buddy_area);
        memset(a, 0, sizeof(struct buddy_area));
        INIT_LIST_HEAD(&a->hk_head);
        RB_CLEAR_NODE(&a->hk_rb);
        list_add_tail(&a->hk_head, &ba->hk_free_list);
    }

    DPRINTF("%s: ba=%p hk_total_count=%lu\n", __func__, ba, ba->hk_total_count);

    /* Save configuration */
    ba->mem_start = mem_start;
    ba->mem_size  = mem_size;
    ba->min_bin   = min_bin;
    ba->max_bin   = max_bin;

    /* Setup empty alloc tree */
    INIT_SPIN_LOCK(&ba->alloc_lock);
    ba->alloc = RB_ROOT;

    /* Setup empty bins and alloc trees */
    for (i = 0; i < BUDDY_MAX_SUPPORTED_BIN; i++) {
        INIT_SPIN_LOCK(&ba->bins_lock[i]);
        INIT_LIST_HEAD(&ba->bins[i]);
    }

    /* Fill-up bins */
    while (mem_size) {
        bin = buddy_estimate_bin(ba, mem_size);

        if (mem_size < BLOCK_SIZE(bin)) {
            break;
        }

        count = BLOCK_COUNT(mem_size, bin);
        a     = buddy_hk_alloc(ba, mem_start, bin, count);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!a) {
            return VMM_ERR_NOMEM;
        }

        mem_size -= count * BLOCK_SIZE(bin);
        mem_start += count * BLOCK_SIZE(bin);
        buddy_bins_put(ba, a);
    }

    return VMM_OK;
}
