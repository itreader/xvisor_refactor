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
 * @file red_black_tree.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 红黑树实现
 *
 * @details 节点颜色编码在 red_black_parent_color 的最低位（1 为黑），
 *          其余位保存父指针，因此 NULL 叶子天然为黑色。本实现满足红黑
 *          树五条性质：节点非红即黑、根为黑、叶子（NULL）为黑、红节点
 *          的两个孩子都是黑、任一节点到其所有叶子的路径上黑节点数相同；
 *          由此保证树高不超过 2*log2(n+1)，插入、删除、查找均为
 *          O(log n)。文件中同时提供非增强版本（rb_insert_color /
 *          rb_erase）和带 augment 回调的增强版本，以及中序/后序迭代器。
 *
 * The source has been largely adapted from:
 * linux-xxx/lib/red_black_tree.c
 *
 * Red Black Trees
 * (C) 1999  Andrea Arcangeli <andrea@suse.de>
 * (C) 2002  David Woodhouse <dwmw2@infradead.org>
 * (C) 2012  Michel Lespinasse <walken@google.com>
 *
 * The original code is licensed under the GPL.
 */

#include <libs/red_black_tree_augmented.h>

/**
 * @brief 把节点颜色置为黑色
 *
 * @details 节点用 red_black_parent_color 同时保存父指针与颜色，最低位为
 *          RB_BLACK 标志；本函数只置位该标志，父指针部分保持不变。
 *
 * @param[in,out] rb 目标节点
 */
static inline void rb_set_black(red_black_node_t *rb)
{
    rb->red_black_parent_color |= RB_BLACK;
}

/**
 * @brief 取红节点的父节点
 *
 * @details 红节点的颜色位为 0，因此 red_black_parent_color 本身就是父
 *          指针，无需掩码。仅适用于颜色确定为红色的节点。
 *
 * @param[in] red 红节点
 *
 * @return 父节点指针，根节点返回 NULL
 */
static inline red_black_node_t *rb_red_parent(red_black_node_t *red)
{
    return (red_black_node_t *)red->red_black_parent_color;
}

/**
 * @brief 旋转后把 old 的父指针与颜色转交给 new
 *
 * @details 依次完成三件事：new 继承 old 的 parent_color（父指针加颜色）；
 *          old 的父指针改为 new 并设置新颜色；父节点的对应孩子指针（或
 *          根指针）由 old 改为 new。
 *
 * @param[in]     old   被替换下移的节点
 * @param[in]     new   上移接替的节点
 * @param[in,out] root  树根，用于更新根指针
 * @param[in]     color old 的新颜色（RB_RED 或 RB_BLACK）
 */
static inline void __rb_rotate_set_parents(red_black_node_t *old, red_black_node_t *new, red_black_root_t *root, int color)
{
    red_black_node_t *parent    = rb_parent(old);
    new->red_black_parent_color = old->red_black_parent_color;
    rb_set_parent_color(old, new, color);
    __rb_change_child(old, new, parent, root);
}

/**
 * @brief 插入节点后恢复红黑性质（核心实现）
 *
 * @details 调用前 node 已链入树中，其 parent_color 已保存父指针且颜色为
 *          红。循环中按父节点颜色分情况处理：
 *          - 父节点为黑（或是根）时结束，根被强制涂黑；
 *          - 祖父的另一个孩子为红时做颜色翻转并把当前节点上移两层；
 *          - 否则按“父节点是左孩子/右孩子”镜像地执行单旋或双旋，并同步
 *            调用 augment_rotate 维护增强信息，随后结束。
 *          这些处理保证根为黑、红节点无红孩子、各路径黑高相同。
 *
 * @param[in,out] node           新插入的红节点
 * @param[in,out] root           树根
 * @param[in]     augment_rotate 旋转时的增强信息维护回调
 */
static inline void __rb_insert(red_black_node_t *node, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new))
{
    red_black_node_t *parent = rb_red_parent(node), *gparent, *tmp;

    while (true) {
        /*
         * Loop invariant: node is red
         *
         * If there is a black parent, we are done.
         * Otherwise, take some corrective action as we don't
         * want a red root or two consecutive red nodes.
         */
        if (!parent) {
            rb_set_parent_color(node, NULL, RB_BLACK);
            break;
        } else if (rb_is_black(parent)) {
            break;
        }

        gparent = rb_red_parent(parent);

        tmp     = gparent->rb_right;

        if (parent != tmp) { /* parent == gparent->rb_left */
            if (tmp && rb_is_red(tmp)) {
                /*
                 * Case 1 - color flips
                 *
                 *       G            g
                 *      / \          / \
                 *     p   u  -->   P   U
                 *    /            /
                 *   n            N
                 *
                 * However, since g's parent might be red, and
                 * 4) does not allow this, we need to recurse
                 * at g.
                 */
                rb_set_parent_color(tmp, gparent, RB_BLACK);
                rb_set_parent_color(parent, gparent, RB_BLACK);
                node   = gparent;
                parent = rb_parent(node);
                rb_set_parent_color(node, parent, RB_RED);
                continue;
            }

            tmp = parent->rb_right;

            if (node == tmp) {
                /*
                 * Case 2 - left rotate at parent
                 *
                 *      G             G
                 *     / \           / \
                 *    p   U  -->    n   U
                 *     \           /
                 *      n         p
                 *
                 * This still leaves us in violation of 4), the
                 * continuation into Case 3 will fix that.
                 */
                parent->rb_right = tmp = node->rb_left;
                node->rb_left          = parent;

                if (tmp) {
                    rb_set_parent_color(tmp, parent, RB_BLACK);
                }

                rb_set_parent_color(parent, node, RB_RED);
                augment_rotate(parent, node);
                parent = node;
                tmp    = node->rb_right;
            }

            /*
             * Case 3 - right rotate at gparent
             *
             *        G           P
             *       / \         / \
             *      p   U  -->  n   g
             *     /                 \
             *    n                   U
             */
            gparent->rb_left = tmp; /* == parent->rb_right */
            parent->rb_right = gparent;

            if (tmp) {
                rb_set_parent_color(tmp, gparent, RB_BLACK);
            }

            __rb_rotate_set_parents(gparent, parent, root, RB_RED);
            augment_rotate(gparent, parent);
            break;
        } else {
            tmp = gparent->rb_left;

            if (tmp && rb_is_red(tmp)) {
                /* Case 1 - color flips */
                rb_set_parent_color(tmp, gparent, RB_BLACK);
                rb_set_parent_color(parent, gparent, RB_BLACK);
                node   = gparent;
                parent = rb_parent(node);
                rb_set_parent_color(node, parent, RB_RED);
                continue;
            }

            tmp = parent->rb_left;

            if (node == tmp) {
                /* Case 2 - right rotate at parent */
                parent->rb_left = tmp = node->rb_right;
                node->rb_right        = parent;

                if (tmp) {
                    rb_set_parent_color(tmp, parent, RB_BLACK);
                }

                rb_set_parent_color(parent, node, RB_RED);
                augment_rotate(parent, node);
                parent = node;
                tmp    = node->rb_left;
            }

            /* Case 3 - left rotate at gparent */
            gparent->rb_right = tmp; /* == parent->rb_left */
            parent->rb_left   = gparent;

            if (tmp) {
                rb_set_parent_color(tmp, gparent, RB_BLACK);
            }

            __rb_rotate_set_parents(gparent, parent, root, RB_RED);
            augment_rotate(gparent, parent);
            break;
        }
    }
}

/**
 * @brief 删除黑色节点后恢复红黑性质（内联核心实现）
 *
 * @details 删除使 node 一侧的黑色节点数比其他路径少 1，函数沿 parent
 *          向上回溯，用兄弟节点的颜色分四种情况处理：兄弟为红时先旋转
 *          转换；兄弟的两个孩子都为黑时做颜色翻转并上移；否则先对兄弟
 *          做一次旋转把远侄子变红，再对 parent 旋转并重新着色。回溯途中
 *          若遇到红父节点，直接涂黑即可补回黑高。
 *
 * @param[in] parent         失衡子树（缺一个黑节点）的父节点
 * @param[in] root           树根
 * @param[in] augment_rotate 旋转时的增强信息维护回调
 */
static inline void ____rb_erase_color(
    red_black_node_t *parent, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new))
{
    red_black_node_t *node = NULL, *sibling, *tmp1, *tmp2;

    while (true) {
        /*
         * Loop invariants:
         * - node is black (or NULL on first iteration)
         * - node is not the root (parent is not NULL)
         * - All leaf paths going through parent and node have a
         *   black node count that is 1 lower than other leaf paths.
         */
        sibling = parent->rb_right;

        if (node != sibling) { /* node == parent->rb_left */
            if (rb_is_red(sibling)) {
                /*
                 * Case 1 - left rotate at parent
                 *
                 *     P               S
                 *    / \             / \
                 *   N   s    -->    p   Sr
                 *      / \         / \
                 *     Sl  Sr      N   Sl
                 */
                parent->rb_right = tmp1 = sibling->rb_left;
                sibling->rb_left        = parent;
                rb_set_parent_color(tmp1, parent, RB_BLACK);
                __rb_rotate_set_parents(parent, sibling, root, RB_RED);
                augment_rotate(parent, sibling);
                sibling = tmp1;
            }

            tmp1 = sibling->rb_right;

            if (!tmp1 || rb_is_black(tmp1)) {
                tmp2 = sibling->rb_left;

                if (!tmp2 || rb_is_black(tmp2)) {
                    /*
                     * Case 2 - sibling color flip
                     * (p could be either color here)
                     *
                     *    (p)           (p)
                     *    / \           / \
                     *   N   S    -->  N   s
                     *      / \           / \
                     *     Sl  Sr        Sl  Sr
                     *
                     * This leaves us violating 5) which
                     * can be fixed by flipping p to black
                     * if it was red, or by recursing at p.
                     * p is red when coming from Case 1.
                     */
                    rb_set_parent_color(sibling, parent, RB_RED);

                    if (rb_is_red(parent)) {
                        rb_set_black(parent);
                    } else {
                        node   = parent;
                        parent = rb_parent(node);

                        if (parent) {
                            continue;
                        }
                    }

                    break;
                }

                /*
                 * Case 3 - right rotate at sibling
                 * (p could be either color here)
                 *
                 *   (p)           (p)
                 *   / \           / \
                 *  N   S    -->  N   Sl
                 *     / \             \
                 *    sl  Sr            s
                 *                       \
                 *                        Sr
                 */
                sibling->rb_left = tmp1 = tmp2->rb_right;
                tmp2->rb_right          = sibling;
                parent->rb_right        = tmp2;

                if (tmp1) {
                    rb_set_parent_color(tmp1, sibling, RB_BLACK);
                }

                augment_rotate(sibling, tmp2);
                tmp1    = sibling;
                sibling = tmp2;
            }

            /*
             * Case 4 - left rotate at parent + color flips
             * (p and sl could be either color here.
             *  After rotation, p becomes black, s acquires
             *  p's color, and sl keeps its color)
             *
             *      (p)             (s)
             *      / \             / \
             *     N   S     -->   P   Sr
             *        / \         / \
             *      (sl) sr      N  (sl)
             */
            parent->rb_right = tmp2 = sibling->rb_left;
            sibling->rb_left        = parent;
            rb_set_parent_color(tmp1, sibling, RB_BLACK);

            if (tmp2) {
                rb_set_parent(tmp2, parent);
            }

            __rb_rotate_set_parents(parent, sibling, root, RB_BLACK);
            augment_rotate(parent, sibling);
            break;
        } else {
            sibling = parent->rb_left;

            if (rb_is_red(sibling)) {
                /* Case 1 - right rotate at parent */
                parent->rb_left = tmp1 = sibling->rb_right;
                sibling->rb_right      = parent;
                rb_set_parent_color(tmp1, parent, RB_BLACK);
                __rb_rotate_set_parents(parent, sibling, root, RB_RED);
                augment_rotate(parent, sibling);
                sibling = tmp1;
            }

            tmp1 = sibling->rb_left;

            if (!tmp1 || rb_is_black(tmp1)) {
                tmp2 = sibling->rb_right;

                if (!tmp2 || rb_is_black(tmp2)) {
                    /* Case 2 - sibling color flip */
                    rb_set_parent_color(sibling, parent, RB_RED);

                    if (rb_is_red(parent)) {
                        rb_set_black(parent);
                    } else {
                        node   = parent;
                        parent = rb_parent(node);

                        if (parent) {
                            continue;
                        }
                    }

                    break;
                }

                /* Case 3 - right rotate at sibling */
                sibling->rb_right = tmp1 = tmp2->rb_left;
                tmp2->rb_left            = sibling;
                parent->rb_left          = tmp2;

                if (tmp1) {
                    rb_set_parent_color(tmp1, sibling, RB_BLACK);
                }

                augment_rotate(sibling, tmp2);
                tmp1    = sibling;
                sibling = tmp2;
            }

            /* Case 4 - left rotate at parent + color flips */
            parent->rb_left = tmp2 = sibling->rb_right;
            sibling->rb_right      = parent;
            rb_set_parent_color(tmp1, sibling, RB_BLACK);

            if (tmp2) {
                rb_set_parent(tmp2, parent);
            }

            __rb_rotate_set_parents(parent, sibling, root, RB_BLACK);
            augment_rotate(parent, sibling);
            break;
        }
    }
}

/**
 * @brief 删除黑色节点后恢复红黑性质（非内联入口）
 *
 * @details 供 rb_erase_augmented 等外部使用者调用，直接转调内联版本。
 *
 * @param[in] parent         失衡子树的父节点
 * @param[in] root           树根
 * @param[in] augment_rotate 旋转时的增强信息维护回调
 */
void __rb_erase_color(red_black_node_t *parent, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new))
{
    ____rb_erase_color(parent, root, augment_rotate);
}

/**
 * @brief 增强信息传播的空实现
 *
 * @details 非增强版本用它占位，编译器会把调用优化掉。
 *
 * @param[in] node 传播起点（未使用）
 * @param[in] stop 传播终点（未使用）
 */
static inline void dummy_propagate(red_black_node_t *node, red_black_node_t *stop) {}

/**
 * @brief 增强信息拷贝的空实现
 *
 * @param[in] old 被替换的节点（未使用）
 * @param[in] new 替换后的节点（未使用）
 */
static inline void dummy_copy(red_black_node_t *old, red_black_node_t *new) {}

/**
 * @brief 旋转时维护增强信息的空实现
 *
 * @param[in] old 被替换下移的节点（未使用）
 * @param[in] new 上移接替的节点（未使用）
 */
static inline void dummy_rotate(red_black_node_t *old, red_black_node_t *new) {}

static const struct rb_augment_callbacks dummy_callbacks = {dummy_propagate, dummy_copy, dummy_rotate};

/**
 * @brief 非增强红黑树的插入后重平衡
 *
 * @details node 必须已由调用者链入树中（父指针、左右孩子正确）且为
 *          红色，本函数通过旋转与变色恢复红黑性质。
 *
 * @param[in,out] node 新插入的节点
 * @param[in,out] root 树根
 */
void rb_insert_color(red_black_node_t *node, red_black_root_t *root)
{
    __rb_insert(node, root, dummy_rotate);
}

/**
 * @brief 非增强红黑树的节点摘除
 *
 * @details 转调 __rb_erase_augmented 完成指针摘除并取得失衡子树，若需要
 *          再调用 ____rb_erase_color 恢复黑高。node 摘除后不再被树引用。
 *
 * @param[in,out] node 待删除的节点
 * @param[in,out] root 树根
 */
void rb_erase(red_black_node_t *node, red_black_root_t *root)
{
    red_black_node_t *rebalance;
    rebalance = __rb_erase_augmented(node, root, &dummy_callbacks);

    if (rebalance) {
        ____rb_erase_color(rebalance, root, dummy_rotate);
    }
}

/**
 * @brief 增强红黑树的插入后重平衡
 *
 * @details 与 rb_insert_color 使用同一套插入算法，区别在于旋转时会调用
 *          调用者提供的 augment_rotate 维护增强信息（如子树计数、区间
 *          最大值等）。
 *
 * @param[in,out] node           新插入的节点
 * @param[in,out] root           树根
 * @param[in]     augment_rotate 旋转时的增强信息维护回调
 */
void __rb_insert_augmented(red_black_node_t *node, red_black_root_t *root, void (*augment_rotate)(red_black_node_t *old, red_black_node_t *new))
{
    __rb_insert(node, root, augment_rotate);
}

/**
 * @brief 取中序第一个（键最小）节点
 *
 * @details 从根开始一路向左，直到没有左孩子。
 *
 * @param[in] root 树根
 *
 * @return 最左节点；空树返回 NULL
 */
red_black_node_t *rb_first(const red_black_root_t *root)
{
    red_black_node_t *n;

    n = root->red_black_node;

    if (!n) {
        return NULL;
    }

    while (n->rb_left) {
        n = n->rb_left;
    }

    return n;
}

/**
 * @brief 取中序最后一个（键最大）节点
 *
 * @details 从根开始一路向右，直到没有右孩子。
 *
 * @param[in] root 树根
 *
 * @return 最右节点；空树返回 NULL
 */
red_black_node_t *rb_last(const red_black_root_t *root)
{
    red_black_node_t *n;

    n = root->red_black_node;

    if (!n) {
        return NULL;
    }

    while (n->rb_right) {
        n = n->rb_right;
    }

    return n;
}

/**
 * @brief 取中序遍历中的后继节点
 *
 * @details 有右孩子时，后继是右子树的最左节点；否则沿父指针上溯，直到
 *          当前节点是某个祖先的左孩子，该祖先即为后继。
 *
 * @param[in] node 当前节点
 *
 * @return 后继节点；已无后继或 node 为空节点时返回 NULL
 */
red_black_node_t *rb_next(const red_black_node_t *node)
{
    red_black_node_t *parent;

    if (RB_EMPTY_NODE(node)) {
        return NULL;
    }

    /*
     * If we have a right-hand child, go down and then left as far
     * as we can.
     */
    if (node->rb_right) {
        node = node->rb_right;

        while (node->rb_left) {
            node = node->rb_left;
        }

        return (red_black_node_t *)node;
    }

    /*
     * No right-hand children. Everything down and left is smaller than us,
     * so any 'next' node must be in the general direction of our parent.
     * Go up the tree; any time the ancestor is a right-hand child of its
     * parent, keep going up. First time it's a left-hand child of its
     * parent, said parent is our 'next' node.
     */
    while ((parent = rb_parent(node)) && node == parent->rb_right) {
        node = parent;
    }

    return parent;
}

/**
 * @brief 取中序遍历中的前驱节点
 *
 * @details 有左孩子时，前驱是左子树的最右节点；否则沿父指针上溯，直到
 *          当前节点是某个祖先的右孩子，该祖先即为前驱。
 *
 * @param[in] node 当前节点
 *
 * @return 前驱节点；已无前驱或 node 为空节点时返回 NULL
 */
red_black_node_t *rb_prev(const red_black_node_t *node)
{
    red_black_node_t *parent;

    if (RB_EMPTY_NODE(node)) {
        return NULL;
    }

    /*
     * If we have a left-hand child, go down and then right as far
     * as we can.
     */
    if (node->rb_left) {
        node = node->rb_left;

        while (node->rb_right) {
            node = node->rb_right;
        }

        return (red_black_node_t *)node;
    }

    /*
     * No left-hand children. Go up till we find an ancestor which
     * is a right-hand child of its parent.
     */
    while ((parent = rb_parent(node)) && node == parent->rb_left) {
        node = parent;
    }

    return parent;
}

/**
 * @brief 用 new 原地替换树中的 victim 节点
 *
 * @details 把 victim 的父指针、左右孩子以及颜色整体复制给 new，并修正
 *          父节点的孩子指针与两个孩子的父指针，使 new 占据 victim 原来
 *          的位置。victim 自身不做清理，由调用者释放。
 *
 * @param[in,out] victim 被替换的节点
 * @param[in]     new    替换后的节点，其原有链接会被覆盖
 * @param[in,out] root   树根
 */
void rb_replace_node(red_black_node_t *victim, red_black_node_t *new, red_black_root_t *root)
{
    red_black_node_t *parent = rb_parent(victim);

    /* Set the surrounding nodes to point to the replacement */
    __rb_change_child(victim, new, parent, root);

    if (victim->rb_left) {
        rb_set_parent(victim->rb_left, new);
    }

    if (victim->rb_right) {
        rb_set_parent(victim->rb_right, new);
    }

    /* Copy the pointers/colour from the victim to the replacement */
    *new = *victim;
}

/**
 * @brief 求子树中最深的左侧叶子节点（后序遍历起点）
 *
 * @details 反复优先向左、无左孩子时向右，直到成为叶子；返回的节点即该
 *          子树后序遍历的第一个节点。
 *
 * @param[in] node 子树根，不能为 NULL
 *
 * @return 后序遍历的第一个节点
 */
static red_black_node_t *rb_left_deepest_node(const red_black_node_t *node)
{
    for (;;) {
        if (node->rb_left) {
            node = node->rb_left;
        } else if (node->rb_right) {
            node = node->rb_right;
        } else {
            return (red_black_node_t *)node;
        }
    }
}

/**
 * @brief 取后序遍历中的下一个节点
 *
 * @details 若当前节点是父节点的左孩子且父节点有右孩子，则下一个节点是
 *          右子树的后序首节点（最左下的叶子）；否则下一个节点就是父节点。
 *
 * @param[in] node 当前节点
 *
 * @return 后序后继节点；node 为 NULL 或已到根时返回 NULL
 */
red_black_node_t *rb_next_postorder(const red_black_node_t *node)
{
    const red_black_node_t *parent;

    if (!node) {
        return NULL;
    }

    parent = rb_parent(node);

    /* If we're sitting on node, we've already seen our children */
    if (parent && node == parent->rb_left && parent->rb_right) {
        /* If we are the parent's left node, go to the parent's right
         * node then all the way down to the left */
        return rb_left_deepest_node(parent->rb_right);
    } else {
        /* Otherwise we are the parent's right node, and the parent
         * should be next */
        return (red_black_node_t *)parent;
    }
}

/**
 * @brief 取后序遍历的第一个节点
 *
 * @details 从根开始求最深的左侧叶子节点。
 *
 * @param[in] root 树根
 *
 * @return 后序首节点；空树返回 NULL
 */
red_black_node_t *rb_first_postorder(const red_black_root_t *root)
{
    if (!root->red_black_node) {
        return NULL;
    }

    return rb_left_deepest_node(root->red_black_node);
}
