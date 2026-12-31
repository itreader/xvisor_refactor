/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file red_black_tree_augmented.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 红黑树增强结点的扩展接口
 *
 * The header has been largely adapted from:
 * linux-xxx/include/linux/red_black_tree_augmented.h
 *
 * Red Black Trees
 * (C) 1999  Andrea Arcangeli <andrea@suse.de>
 * (C) 2002  David Woodhouse <dwmw2@infradead.org>
 * (C) 2012  Michel Lespinasse <walken@google.com>
 *
 * The original code is licensed under the GPL.
 */

#ifndef __RBTREE_AUGMENTED_H
#define __RBTREE_AUGMENTED_H

#include <libs/red_black_tree.h>
#include <vmm_compiler.h>

/*
 * Please note - only struct rb_augment_callbacks and the prototypes for
 * rb_insert_augmented() and rb_erase_augmented() are intended to be public.
 * The rest are implementation details you are not expected to depend on.
 *
 * See <linux_source>/Documentation/red_black_tree.txt for documentation and samples.
 */

struct rb_augment_callbacks {
    void (*propagate)(red_black_node_t *node, red_black_node_t *stop);
    void (*copy)(red_black_node_t *old, red_black_node_t *new);
    void (*rotate)(red_black_node_t *old, red_black_node_t *new);
};

extern void __rb_insert_augmented(
    red_black_node_t *node, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new));

/**
 * @brief 插入结点并维护增强信息
 *
 * @param[in,out] node    已用 rb_link_node 链接好的新结点
 * @param[in,out] root    红黑树根
 * @param[in]     augment 增强回调集合，此处只用到其中的 rotate 回调
 *
 * @details 转调 __rb_insert_augmented 完成重平衡，并在旋转时回调
 *          augment->rotate 更新增强字段。
 */

static inline void rb_insert_augmented(red_black_node_t *node, red_black_root_t *root, const struct rb_augment_callbacks *augment)
{
    __rb_insert_augmented(node, root, augment->rotate);
}

#define RB_DECLARE_CALLBACKS(rbstatic, rbname, rbstruct, rbfield, rbtype, rbaugmented, rbcompute)                                                    \
    static inline void rbname##_propagate(red_black_node_t *rb, red_black_node_t *stop)                                                              \
    {                                                                                                                                                \
        while (rb != stop) {                                                                                                                         \
            rbstruct *node      = rb_entry(rb, rbstruct, rbfield);                                                                                   \
            rbtype    augmented = rbcompute(node);                                                                                                   \
            if (node->rbaugmented == augmented)                                                                                                      \
                break;                                                                                                                               \
            node->rbaugmented = augmented;                                                                                                           \
            rb                = rb_parent(&node->rbfield);                                                                                           \
        }                                                                                                                                            \
    }                                                                                                                                                \
    static inline void rbname##_copy(red_black_node_t *rb_old, red_black_node_t *rb_new)                                                             \
    {                                                                                                                                                \
        rbstruct *old    = rb_entry(rb_old, rbstruct, rbfield);                                                                                      \
        rbstruct *new    = rb_entry(rb_new, rbstruct, rbfield);                                                                                      \
        new->rbaugmented = old->rbaugmented;                                                                                                         \
    }                                                                                                                                                \
    static void rbname##_rotate(red_black_node_t *rb_old, red_black_node_t *rb_new)                                                                  \
    {                                                                                                                                                \
        rbstruct *old    = rb_entry(rb_old, rbstruct, rbfield);                                                                                      \
        rbstruct *new    = rb_entry(rb_new, rbstruct, rbfield);                                                                                      \
        new->rbaugmented = old->rbaugmented;                                                                                                         \
        old->rbaugmented = rbcompute(old);                                                                                                           \
    }                                                                                                                                                \
    rbstatic const struct rb_augment_callbacks rbname = {rbname##_propagate, rbname##_copy, rbname##_rotate};

#define RB_RED            0
#define RB_BLACK          1

#define __rb_parent(pc)   ((red_black_node_t *)(pc & ~3))

#define __rb_color(pc)    ((pc) & 1)
#define __rb_is_black(pc) __rb_color(pc)
#define __rb_is_red(pc)   (!__rb_color(pc))
#define rb_color(rb)      __rb_color((rb)->red_black_parent_color)
#define rb_is_red(rb)     __rb_is_red((rb)->red_black_parent_color)
#define rb_is_black(rb)   __rb_is_black((rb)->red_black_parent_color)

/**
 * @brief 设置父结点指针并保留原颜色位
 *
 * @param[out] rb 目标结点
 * @param[in]  p  新父结点，必须至少 4 字节对齐
 */

static inline void rb_set_parent(red_black_node_t *rb, red_black_node_t *p)
{
    rb->red_black_parent_color = rb_color(rb) | (uint64_t)p;
}

/**
 * @brief 同时设置父结点指针与颜色
 *
 * @param[out] rb    目标结点
 * @param[in]  p     新父结点，必须至少 4 字节对齐
 * @param[in]  color RB_RED 或 RB_BLACK
 *
 * @details 低位直接与父指针按位或，因此 p 的低 2 位必须为 0。
 */

static inline void rb_set_parent_color(red_black_node_t *rb, red_black_node_t *p, int color)
{
    rb->red_black_parent_color = (uint64_t)p | color;
}

/**
 * @brief 用新结点替换父结点中的旧孩子指针
 *
 * @param[in]     old    被替换的旧孩子
 * @param[in]     new    新孩子
 * @param[in,out] parent 父结点，为 NULL 表示 old 是根结点
 * @param[in,out] root   红黑树根，parent 为 NULL 时更新根指针
 *
 * @details 只比较 rb_left 决定方向，不相等即认为是 rb_right。
 */

static inline void __rb_change_child(red_black_node_t *old, red_black_node_t *new, red_black_node_t *parent, red_black_root_t *root)
{
    if (parent) {
        if (parent->rb_left == old) {
            parent->rb_left = new;
        } else {
            parent->rb_right = new;
        }
    } else {
        root->red_black_node = new;
    }
}

extern void __rb_erase_color(red_black_node_t *parent, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new));

/**
 * @brief 摘除结点并维护增强信息（不处理最终重平衡）
 *
 * @param[in]     node    待删除结点
 * @param[in,out] root    红黑树根
 * @param[in]     augment 增强回调集合（copy 与 propagate）
 *
 * @return 需要进行颜色重平衡的起始结点；无需重平衡时返回 NULL
 *
 * @details 按“至多一个孩子”“后继是右孩子”“后继在右子树最左侧”三种
 *          情形就地调整指针与颜色，并用 augment->copy/propagate 同步增强
 *          字段；重平衡本身留给调用者处理。
 */

static inline red_black_node_t *__rb_erase_augmented(red_black_node_t *node, red_black_root_t *root, const struct rb_augment_callbacks *augment)
{
    red_black_node_t *child = node->rb_right, *tmp = node->rb_left;
    red_black_node_t *parent, *rebalance;
    uint64_t          pc;

    if (!tmp) {
        /*
         * Case 1: node to erase has no more than 1 child (easy!)
         *
         * Note that if there is one child it must be red due to 5)
         * and node must be black due to 4). We adjust colors locally
         * so as to bypass __rb_erase_color() later on.
         */
        pc     = node->red_black_parent_color;
        parent = __rb_parent(pc);
        __rb_change_child(node, child, parent, root);

        if (child) {
            child->red_black_parent_color = pc;
            rebalance                     = NULL;
        } else {
            rebalance = __rb_is_black(pc) ? parent : NULL;
        }

        tmp = parent;
    } else if (!child) {
        /* Still case 1, but this time the child is node->rb_left */
        tmp->red_black_parent_color = pc = node->red_black_parent_color;
        parent                           = __rb_parent(pc);
        __rb_change_child(node, tmp, parent, root);
        rebalance = NULL;
        tmp       = parent;
    } else {
        red_black_node_t *successor = child, *child2;
        tmp                         = child->rb_left;

        if (!tmp) {
            /*
             * Case 2: node's successor is its right child
             *
             *    (n)          (s)
             *    / \          / \
             *  (x) (s)  ->  (x) (c)
             *        \
             *        (c)
             */
            parent = successor;
            child2 = successor->rb_right;
            augment->copy(node, successor);
        } else {
            /*
             * Case 3: node's successor is leftmost under
             * node's right child subtree
             *
             *    (n)          (s)
             *    / \          / \
             *  (x) (y)  ->  (x) (y)
             *      /            /
             *    (p)          (p)
             *    /            /
             *  (s)          (c)
             *    \
             *    (c)
             */
            do {
                parent    = successor;
                successor = tmp;
                tmp       = tmp->rb_left;
            } while (tmp);

            parent->rb_left = child2 = successor->rb_right;
            successor->rb_right      = child;
            rb_set_parent(child, successor);
            augment->copy(node, successor);
            augment->propagate(parent, successor);
        }

        successor->rb_left = tmp = node->rb_left;
        rb_set_parent(tmp, successor);

        pc  = node->red_black_parent_color;
        tmp = __rb_parent(pc);
        __rb_change_child(node, successor, tmp, root);

        if (child2) {
            successor->red_black_parent_color = pc;
            rb_set_parent_color(child2, parent, RB_BLACK);
            rebalance = NULL;
        } else {
            uint64_t pc2                      = successor->red_black_parent_color;
            successor->red_black_parent_color = pc;
            rebalance                         = __rb_is_black(pc2) ? parent : NULL;
        }

        tmp = successor;
    }

    augment->propagate(tmp, NULL);
    return rebalance;
}

/**
 * @brief 从红黑树中删除结点并维护增强信息
 *
 * @param[in]     node    待删除结点
 * @param[in,out] root    红黑树根
 * @param[in]     augment 增强回调集合
 *
 * @details 先由 __rb_erase_augmented 完成摘除，若返回值非 NULL 再调用
 *          __rb_erase_color 恢复红黑性质。
 */

static inline void rb_erase_augmented(red_black_node_t *node, red_black_root_t *root, const struct rb_augment_callbacks *augment)
{
    red_black_node_t *rebalance = __rb_erase_augmented(node, root, augment);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rebalance) {
        __rb_erase_color(rebalance, root, augment->rotate);
    }
}

#endif /* __RBTREE_AUGMENTED_H */
