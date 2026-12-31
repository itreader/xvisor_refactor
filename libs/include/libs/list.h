/**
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
 * @file list.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用双向链表与哈希链表（hlist）操作的抽象与实现。
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * include/linux/list.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __LIST_H__
#define __LIST_H__

#include <vmm_macros.h>
#include <vmm_types.h>

/*
 * Simple doubly linked list implementation.
 *
 * Some of the internal functions ("__xxx") are useful when
 * manipulating whole lists rather than single entries, as
 * sometimes we already know the next/prev entries and we can
 * generate better code by using them directly rather than
 * using the generic single-entry routines.
 */

/**
 * @brief 删除节点时写入 prev 字段的毒化地址
 *
 * @details 取值 0xDEADBEEF，用于在调试时暴露对已删除节点的访问。
 */
#define LIST_POISON_PREV 0xDEADBEEF

/**
 * @brief 删除节点时写入 next 字段的毒化地址
 *
 * @details 取值 0xFADEBABE，用于在调试时暴露对已删除节点的访问。
 */
#define LIST_POISON_NEXT 0xFADEBABE

struct double_list {
    struct double_list *next;
    struct double_list *prev;
};

typedef struct double_list double_list_t;

/**
 * @brief double_list 的 Linux 兼容别名
 *
 * @details 使按 Linux 风格书写的 struct list_head 代码可直接编译。
 */
#define list_head   double_list

/**
 * @brief double_list_t 的 Linux 兼容别名
 */
#define list_head_t double_list_t

/**
 * @brief 静态初始化自环链表头
 *
 * @details next 与 prev 均指向链表头自身，表示空表。
 *
 * @param[in] __lname 链表头变量名
 */
#define LIST_HEAD_INIT(__lname)                                                                                                                      \
    {                                                                                                                                                \
        &(__lname), &(__lname)                                                                                                                       \
    }

/**
 * @brief 定义并初始化一个链表头变量
 *
 * @details 展开为 double_list_t _lname = LIST_HEAD_INIT(_lname)。
 *
 * @param[in] _lname 链表头变量名
 */
#define LIST_HEAD(_lname) double_list_t _lname = LIST_HEAD_INIT(_lname)

/**
 * @brief 将已存在的链表头初始化为空表
 *
 * @details 把 next 与 prev 都指向链表头自身。
 *
 * @param[in,out] ptr 链表头指针
 *
 * @note 宏体以 `while (0);` 结尾自带分号，调用时再追加分号会产生多余空语句，
 *       在 if/else 单语句分支中可能引发编译错误。
 *       属代码现状，本批仅登记不改。
 */
#define INIT_LIST_HEAD(ptr)                                                                                                                          \
    do {                                                                                                                                             \
        (ptr)->next = ptr;                                                                                                                           \
        (ptr)->prev = ptr;                                                                                                                           \
    } while (0);

/**
 * @brief 在两个已知相邻节点之间插入新节点
 *
 * @details 直接改写 new_node、prev、next 的链接指针，不做任何合法性检查；
 *          所有链表插入操作最终都通过该函数完成。
 *
 * @param[in,out] new_node 待插入的新节点
 * @param[in,out] prev 插入位置的前驱节点
 * @param[in,out] next 插入位置的后继节点
 */
static inline void __list_add(double_list_t *new_node, double_list_t *prev, double_list_t *next)
{
    new_node->prev = prev;
    new_node->next = next;
    prev->next     = new_node;
    next->prev     = new_node;
}

/**
 * @brief 将新节点插入到链表头节点之后
 *
 * @details 等价于在 head 与 head->next 之间插入，使新节点成为首元素
 *          （LIFO/栈语义）。
 *
 * @param[in,out] new_node 待插入的新节点
 * @param[in,out] head 链表头节点
 */
static inline void list_add(double_list_t *new_node, double_list_t *head)
{
    __list_add(new_node, head, head->next);
}

/**
 * @brief 将新节点插入到指定节点之前
 *
 * @details 新节点被插到 tnode 之前；通常传入链表头 head，此时等价于追加到
 *          链表尾部（FIFO/队列语义）。
 *
 * @param[in,out] new_node 待插入的新节点
 * @param[in,out] tnode 作为插入基准的节点（通常为链表头）
 */
static inline void list_add_tail(double_list_t *new_node, double_list_t *tnode)
{
    __list_add(new_node, tnode->prev, tnode);
}

/**
 * @brief 将 prev 与 next 直接互连以摘除中间的节点
 *
 * @details 只修正前驱和后继指针，不毒化、不重新初始化被摘除的节点。
 *
 * @param[in,out] prev 待摘除节点的前驱
 * @param[in,out] next 待摘除节点的后继
 */
static inline void __list_del(double_list_t *prev, double_list_t *next)
{
    prev->next = next;
    next->prev = prev;
}

/**
 * @brief 根据节点自身的 prev/next 将其从链表中摘除
 *
 * @details 复用 __list_del()，不毒化也不重新初始化 entry。
 *
 * @param[in,out] entry 待摘除的节点
 */
static inline void __list_del_entry(double_list_t *entry)
{
    __list_del(entry->prev, entry->next);
}

/**
 * @brief 从链表中删除指定节点并毒化其链接指针
 *
 * @details 删除后把 entry->next 与 entry->prev 分别写成
 *          LIST_POISON_NEXT、LIST_POISON_PREV，以便尽早暴露对已删除节点的访问；
 *          被删节点不可再解引用 next/prev，若需复用请改用 list_del_init()。
 *
 * @param[in,out] entry 待删除的节点
 */
static inline void list_del(double_list_t *entry)
{
    __list_del(entry->prev, entry->next);
    entry->next = (void *)LIST_POISON_NEXT;
    entry->prev = (void *)LIST_POISON_PREV;
}

/**
 * @brief 取走并返回链表尾节点
 *
 * @details 通过 head->prev 定位尾节点，调用 list_del() 摘除后返回该节点。
 *
 * @param[in,out] head 链表头节点
 *
 * @return 被摘除的尾节点指针
 *
 * @note 调用者必须保证链表非空：空表时 head->prev 指向 head 自身，
 *       会把头节点当作尾节点删除并毒化，导致链表头损坏。
 *       属代码现状，本批仅登记不改。
 */
static inline double_list_t *list_pop_tail(double_list_t *head)
{
    double_list_t *dnode = head->prev;
    list_del(head->prev);
    return dnode;
}

/**
 * @brief 取走并返回链表首节点
 *
 * @details 通过 head->next 定位首节点，调用 list_del() 摘除后返回该节点。
 *
 * @param[in,out] head 链表头节点
 *
 * @return 被摘除的首节点指针
 *
 * @note 调用者必须保证链表非空：空表时 head->next 指向 head 自身，
 *       会把头节点当作首节点删除并毒化，导致链表头损坏。
 *       属代码现状，本批仅登记不改。
 */
static inline double_list_t *list_pop(double_list_t *head)
{
    double_list_t *dnode = head->next;
    list_del(head->next);
    return dnode;
}

/**
 * @brief 返回链表首节点
 *
 * @details 直接返回 head->next，不对空表做特殊处理。
 *
 * @param[in] head 链表头节点
 *
 * @return 首节点指针；链表为空时返回 head 自身
 */
static inline double_list_t *list_first(double_list_t *head)
{
    return head->next;
}

/**
 * @brief 用新节点替换链表中旧节点的位置
 *
 * @details 新节点接管旧节点的前驱和后继，旧节点的链接字段被覆盖且不会被重置。
 *
 * @param[in,out] old 被替换的节点
 * @param[in,out] new_node 用于替换的新节点
 */
static inline void list_replace(double_list_t *old, double_list_t *new_node)
{
    new_node->next       = old->next;
    new_node->next->prev = new_node;
    new_node->prev       = old->prev;
    new_node->prev->next = new_node;
}

/**
 * @brief 用新节点替换旧节点并将旧节点重置为空表头
 *
 * @details 先调用 list_replace() 完成位置替换，再用 INIT_LIST_HEAD(old)
 *          把 old 初始化为自环的空链表头。
 *
 * @param[in,out] old 被替换并复用的节点
 * @param[in,out] new_node 用于替换的新节点
 */
static inline void list_replace_init(double_list_t *old, double_list_t *new_node)
{
    list_replace(old, new_node);
    INIT_LIST_HEAD(old);
}

/**
 * @brief 从链表删除节点并将其重新初始化为空表头
 *
 * @details 先按 entry 自身的链接摘除，再把 entry 的 next/prev 指向自身，
 *          使其可以再次被插入；不会写入毒化指针。
 *
 * @param[in,out] entry 待删除并重新初始化的节点
 */
static inline void list_del_init(double_list_t *entry)
{
    __list_del_entry(entry);
    INIT_LIST_HEAD(entry);
}

/**
 * @brief 将节点从原链表移到另一链表的头部
 *
 * @details 先从当前位置摘除，再插入到 head 之后。
 *
 * @param[in,out] list 待移动的节点
 * @param[in,out] head 目标链表头节点
 */
static inline void list_move(double_list_t *list, double_list_t *head)
{
    __list_del_entry(list);
    list_add(list, head);
}

/**
 * @brief 将节点从原链表移到另一链表的尾部
 *
 * @details 先从当前位置摘除，再插入到 head 之前。
 *
 * @param[in,out] list 待移动的节点
 * @param[in,out] head 目标链表头节点
 */
static inline void list_move_tail(double_list_t *list, double_list_t *head)
{
    __list_del_entry(list);
    list_add_tail(list, head);
}

/**
 * @brief 判断节点是否为链表首元素
 *
 * @details 通过 list->prev == head 判定。
 *
 * @param[in] list 待判断的节点
 * @param[in] head 链表头节点
 *
 * @return 非零表示 list 是首元素，0 表示不是
 */
static inline int list_is_first(const double_list_t *list, const double_list_t *head)
{
    return list->prev == head;
}

/**
 * @brief 判断节点是否为链表尾元素
 *
 * @details 通过 list->next == head 判定。
 *
 * @param[in] list 待判断的节点
 * @param[in] head 链表头节点
 *
 * @return 非零表示 list 是尾元素，0 表示不是
 */
static inline int list_is_last(const double_list_t *list, const double_list_t *head)
{
    return list->next == head;
}

/**
 * @brief 判断链表是否为空
 *
 * @details 对自环头节点而言，head->next == head 即为空。
 *
 * @param[in] head 待判断的链表头节点
 *
 * @return 非零表示链表为空，0 表示非空
 */
static inline int list_empty(const double_list_t *head)
{
    return head->next == head;
}

/**
 * @brief 判断链表是否为空且未被并发修改
 *
 * @details 同时检查 head->next == head 和 head->next == head->prev，
 *          即确认两个链接指针都指向头节点自身。无同步保护时该检查只在
 *          此链表唯一的并发操作是 list_del_init() 时才可靠。
 *
 * @param[in] head 待判断的链表头节点
 *
 * @return 非零表示链表为空且 next/prev 一致，0 表示非空或正在被修改
 */
static inline int list_empty_careful(const double_list_t *head)
{
    double_list_t *next = head->next;
    return (next == head) && (next == head->prev);
}

/**
 * @brief 将链表左旋一个位置
 *
 * @details 若链表非空，则把首节点移动到尾部；空表不做任何操作。
 *
 * @param[in,out] head 链表头节点
 */
static inline void list_rotate_left(double_list_t *head)
{
    double_list_t *first;

    if (!list_empty(head)) {
        first = head->next;
        list_move_tail(first, head);
    }
}

/**
 * @brief 判断链表是否恰好只有一个元素
 *
 * @details 需同时满足非空且 head->next == head->prev。
 *
 * @param[in] head 待判断的链表头节点
 *
 * @return 非零表示链表只有一个元素，0 表示空表或有多个元素
 */
static inline int list_is_singular(const double_list_t *head)
{
    return !list_empty(head) && (head->next == head->prev);
}

/**
 * @brief 把 head 开头到 entry（含）的一段移动到 list
 *
 * @details 假设 head 非空且 entry 位于 head 上；直接改写链接指针，
 *          由调用者保证前置条件。
 *
 * @param[out] list 接收被切下节点的空链表头
 * @param[in,out] head 源链表头
 * @param[in,out] entry 切分结束位置的节点（会被包含在 list 中）
 */
static inline void __list_cut_position(double_list_t *list, double_list_t *head, double_list_t *entry)
{
    double_list_t *new_first = entry->next;
    list->next               = head->next;
    list->next->prev         = list;
    list->prev               = entry;
    entry->next              = list;
    head->next               = new_first;
    new_first->prev          = head;
}

/**
 * @brief 将链表切成两段，把开头至 entry（含）的部分移到新链表
 *
 * @details 前置检查：head 为空时直接返回（list 保持原状，不会被初始化）；
 *          head 仅有一个元素且 entry 既不是该元素也不是 head 时也直接返回；
 *          entry == head 时只把 list 初始化为空表，不移动任何节点；
 *          否则调用 __list_cut_position() 完成移动。
 *
 * @param[out] list 接收被切下节点的链表，应为空表或可丢弃其内容
 * @param[in,out] head 源链表头
 * @param[in,out] entry 切分结束位置的节点，必须在 head 上，可以与 head 相同
 */
static inline void list_cut_position(double_list_t *list, double_list_t *head, double_list_t *entry)
{
    if (list_empty(head)) {
        return;
    }

    if (list_is_singular(head) && (head->next != entry && head != entry)) {
        return;
    }

    if (entry == head) {
        INIT_LIST_HEAD(list);
    } else {
        __list_cut_position(list, head, entry);
    }
}

/**
 * @brief 将整个链表插入到 prev 与 next 之间
 *
 * @details 直接连接首尾节点，不修改 list 自身的头节点，也不重置 list。
 *
 * @param[in] list 待插入的源链表头
 * @param[in,out] prev 插入位置的前驱
 * @param[in,out] next 插入位置的后继
 */
static inline void __list_splice(const double_list_t *list, double_list_t *prev, double_list_t *next)
{
    double_list_t *first = list->next;
    double_list_t *last  = list->prev;

    first->prev          = prev;
    prev->next           = first;

    last->next           = next;
    next->prev           = last;
}

/**
 * @brief 将一个链表的所有节点并入另一链表的头部
 *
 * @details list 非空时，把其全部节点插入到 head 之后；list 自身不会被重置，
 *          仍指向原来的节点。
 *
 * @param[in] list 待并入的源链表头
 * @param[in,out] head 目标链表头
 */
static inline void list_splice(const double_list_t *list, double_list_t *head)
{
    if (!list_empty(list)) {
        __list_splice(list, head, head->next);
    }
}

/**
 * @brief 将一个链表的所有节点并入另一链表的尾部
 *
 * @details list 非空时，把其全部节点插入到 head 之前；list 自身不会被重置。
 *
 * @param[in] list 待并入的源链表头
 * @param[in,out] head 目标链表头
 */
static inline void list_splice_tail(double_list_t *list, double_list_t *head)
{
    if (!list_empty(list)) {
        __list_splice(list, head->prev, head);
    }
}

/**
 * @brief 将链表并入另一链表头部并重置源链表
 *
 * @details 把 list 的全部节点插入到 head 之后，然后用 INIT_LIST_HEAD(list)
 *          将源链表重置为空表。
 *
 * @param[in,out] list 待并入的源链表头，操作后变为空表
 * @param[in,out] head 目标链表头
 */
static inline void list_splice_init(double_list_t *list, double_list_t *head)
{
    if (!list_empty(list)) {
        __list_splice(list, head, head->next);
        INIT_LIST_HEAD(list);
    }
}

/**
 * @brief 将链表并入另一链表尾部并重置源链表
 *
 * @details 把 list 的全部节点插入到 head 之前，然后用 INIT_LIST_HEAD(list)
 *          将源链表重置为空表。
 *
 * @param[in,out] list 待并入的源链表头，操作后变为空表
 * @param[in,out] head 目标链表头
 */
static inline void list_splice_tail_init(double_list_t *list, double_list_t *head)
{
    if (!list_empty(list)) {
        __list_splice(list, head->prev, head);
        INIT_LIST_HEAD(list);
    }
}

/**
 * @brief 由链表节点指针取得宿主结构指针
 *
 * @details 等价于 container_of(ptr, type, member)。
 *
 * @param[in] ptr 指向宿主结构中 member 成员的指针
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_entry(ptr, type, member)               container_of(ptr, type, member)

/**
 * @brief 取得链表首元素对应的宿主结构指针
 *
 * @details 以 (ptr)->next 作为节点做 container_of；调用者须保证链表非空，
 *          否则会把头节点误当作元素。
 *
 * @param[in] ptr 链表头节点指针
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_first_entry(ptr, type, member)         list_entry((ptr)->next, type, member)

/**
 * @brief 取得链表尾元素对应的宿主结构指针
 *
 * @details 以 (ptr)->prev 作为节点做 container_of；调用者须保证链表非空。
 *
 * @param[in] ptr 链表头节点指针
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_last_entry(ptr, type, member)          list_entry((ptr)->prev, type, member)

/**
 * @brief 取得链表首元素对应的宿主结构指针，空表返回 NULL
 *
 * @details 先以 list_empty() 判断，非空时取首元素，否则返回 NULL。
 *
 * @param[in] ptr 链表头节点指针
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中链表节点的成员名
 *
 * @return 首元素宿主指针；链表为空时返回 NULL
 */
#define list_first_entry_or_null(ptr, type, member) (!list_empty(ptr) ? list_first_entry(ptr, type, member) : NULL)

/**
 * @brief 取得链表中当前元素的下一个元素
 *
 * @details 以 pos->member.next 做 container_of，不检查是否越过表头。
 *
 * @param[in] pos 当前元素的宿主结构指针
 * @param[in] member 宿主结构中链表节点的成员名
 *
 * @return 下一个元素的宿主结构指针
 */
#define list_next_entry(pos, member)                list_entry((pos)->member.next, typeof(*(pos)), member)

/**
 * @brief 取得链表中当前元素的上一个元素
 *
 * @details 以 pos->member.prev 做 container_of，不检查是否越过表头。
 *
 * @param[in] pos 当前元素的宿主结构指针
 * @param[in] member 宿主结构中链表节点的成员名
 *
 * @return 上一个元素的宿主结构指针
 */
#define list_prev_entry(pos, member)                list_entry((pos)->member.prev, typeof(*(pos)), member)

/**
 * @brief 正向遍历链表节点
 *
 * @details pos 从 head->next 开始，沿 next 指针直到回到 head 为止。
 *
 * @param[in,out] pos 遍历游标（double_list_t *）
 * @param[in] head 链表头节点
 */
#define list_for_each(pos, head)                    for (pos = (head)->next; pos != (head); pos = pos->next)

/**
 * @brief 正向遍历链表节点（与 list_for_each 等价）
 *
 * @details 该变体已不再做预取优化，展开结果与 list_for_each() 相同。
 *
 * @param[in,out] pos 遍历游标（double_list_t *）
 * @param[in] head 链表头节点
 */
#define __list_for_each(pos, head)                  for (pos = (head)->next; pos != (head); pos = pos->next)

/**
 * @brief 反向遍历链表节点
 *
 * @details pos 从 head->prev 开始，沿 prev 指针直到回到 head 为止。
 *
 * @param[in,out] pos 遍历游标（double_list_t *）
 * @param[in] head 链表头节点
 */
#define list_for_each_prev(pos, head)               for (pos = (head)->prev; pos != (head); pos = pos->prev)

/**
 * @brief 正向遍历链表且允许在循环体内删除当前节点
 *
 * @details 先用 n 暂存 pos 的后继，再进入循环；删除 pos 后仍可继续迭代。
 *
 * @param[in,out] pos 遍历游标（double_list_t *）
 * @param[out] n 暂存后继节点的临时指针
 * @param[in] head 链表头节点
 */
#define list_for_each_safe(pos, n, head)            for (pos = (head)->next, n = pos->next; pos != (head); pos = n, n = pos->next)

/**
 * @brief 反向遍历链表且允许在循环体内删除当前节点
 *
 * @details 先用 n 暂存 pos 的前驱，再进入循环；删除 pos 后仍可继续迭代。
 *
 * @param[in,out] pos 遍历游标（double_list_t *）
 * @param[out] n 暂存前驱节点的临时指针
 * @param[in] head 链表头节点
 */
#define list_for_each_prev_safe(pos, n, head)       for (pos = (head)->prev, n = pos->prev; pos != (head); pos = n, n = pos->prev)

/**
 * @brief 按宿主结构类型正向遍历链表
 *
 * @details 由链表节点反复做 container_of 得到宿主指针，直到成员地址回到 head。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry(pos, head, member)                                                                                                       \
    for (pos = list_entry((head)->next, typeof(*pos), member); &pos->member != (head); pos = list_entry(pos->member.next, typeof(*pos), member))

/**
 * @brief 按宿主结构类型反向遍历链表
 *
 * @details 从 head->prev 开始沿 prev 方向做 container_of，直到成员地址回到 head。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_reverse(pos, head, member)                                                                                               \
    for (pos = list_entry((head)->prev, typeof(*pos), member); &pos->member != (head); pos = list_entry(pos->member.prev, typeof(*pos), member))

/**
 * @brief 为 continue 系列遍历准备起始游标
 *
 * @details 若 pos 非空则原样返回；否则返回由 head 做 container_of 得到的
 *          容器指针（使用 GNU 的 ?: 扩展）。
 *
 * @param[in] pos 可能为空的宿主结构指针
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 *
 * @return 可安全用于 list_for_each_entry_continue() 的起始游标
 */
#define list_prepare_entry(pos, head, member) ((pos) ?: list_entry(head, typeof(*pos), member))

/**
 * @brief 从当前位置之后继续按宿主类型遍历链表
 *
 * @details 从 pos->member.next 开始，不包含 pos 自身，直到回到 head。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_continue(pos, head, member)                                                                                              \
    for (pos = list_entry(pos->member.next, typeof(*pos), member); &pos->member != (head); pos = list_entry(pos->member.next, typeof(*pos), member))

/**
 * @brief 从当前位置之前反向继续按宿主类型遍历链表
 *
 * @details 从 pos->member.prev 开始沿 prev 方向，不包含 pos 自身，直到回到 head。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_continue_reverse(pos, head, member)                                                                                      \
    for (pos = list_entry(pos->member.prev, typeof(*pos), member); &pos->member != (head); pos = list_entry(pos->member.prev, typeof(*pos), member))

/**
 * @brief 从当前位置开始按宿主类型遍历链表
 *
 * @details 包含 pos 自身，沿 next 方向直到成员地址回到 head。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_from(pos, head, member) for (; &pos->member != (head); pos = list_entry(pos->member.next, typeof(*pos), member))

/**
 * @brief 按宿主类型遍历链表且允许删除当前元素
 *
 * @details 进入循环前先用 n 暂存 pos 的后继元素，循环体可安全删除 pos。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[out] n 暂存后继元素的临时宿主指针
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_safe(pos, n, head, member)                                                                                               \
    for (pos = list_entry((head)->next, typeof(*pos), member), n = list_entry(pos->member.next, typeof(*pos), member); &pos->member != (head);       \
         pos = n, n = list_entry(n->member.next, typeof(*n), member))

/**
 * @brief 从当前位置之后继续遍历且允许删除当前元素
 *
 * @details pos 与 n 均从 pos->member.next 开始，随后 n 始终保存下一个元素。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[out] n 暂存后继元素的临时宿主指针
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_safe_continue(pos, n, head, member)                                                                                      \
    for (pos = list_entry(pos->member.next, typeof(*pos), member), n = list_entry(pos->member.next, typeof(*pos), member); &pos->member != (head);   \
         pos = n, n = list_entry(n->member.next, typeof(*n), member))

/**
 * @brief 从当前位置开始遍历且允许删除当前元素
 *
 * @details 包含 pos 自身；先用 n 暂存 pos 的后继，再进入循环。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[out] n 暂存后继元素的临时宿主指针
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_safe_from(pos, n, head, member)                                                                                          \
    for (n = list_entry(pos->member.next, typeof(*pos), member); &pos->member != (head); pos = n, n = list_entry(n->member.next, typeof(*n), member))

/**
 * @brief 反向遍历且允许删除当前元素
 *
 * @details 从 head->prev 开始，n 暂存前驱元素，循环体可安全删除 pos。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[out] n 暂存前驱元素的临时宿主指针
 * @param[in] head 链表头节点指针
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_for_each_entry_safe_reverse(pos, n, head, member)                                                                                       \
    for (pos = list_entry((head)->prev, typeof(*pos), member), n = list_entry(pos->member.prev, typeof(*pos), member); &pos->member != (head);       \
         pos = n, n = list_entry(n->member.prev, typeof(*n), member))

/**
 * @brief 重新设置安全遍历暂存的后继指针
 *
 * @details 令 n = container_of(pos->member.next)，用于在循环体中途释放锁后
 *          恢复 list_for_each_entry_safe 的迭代状态；若链表可能被并发修改则不
 *          安全，仅当 pos 被固定在链表中且重新加锁后调用才成立。
 *
 * @param[in] pos 当前遍历游标
 * @param[out] n 待重置的暂存后继
 * @param[in] member 宿主结构中链表节点的成员名
 */
#define list_safe_reset_next(pos, n, member) n = list_entry(pos->member.next, typeof(*pos), member)

/*
 * Double linked lists with a single pointer list head.
 * Mostly useful for hash tables where the two pointer list head is
 * too wasteful.
 * You lose the ability to access the tail in O(1).
 */

/*
 * These are non-NULL pointers that will result in page faults
 * under normal circumstances, used to verify that nobody uses
 * non-initialized list entries.
 */

/**
 * @brief hlist 删除节点时写入 next 字段的毒化地址
 *
 * @details 取值 0xDEADBEEF，正常访问会触发缺页，用于发现使用未初始化
 *          或已删除的节点。
 */
#define LIST_POISON1                         ((void *)0xDEADBEEF)

/**
 * @brief hlist 删除节点时写入 pprev 字段的毒化地址
 *
 * @details 取值 0xFADEBABE，作用同 LIST_POISON1。
 */
#define LIST_POISON2                         ((void *)0xFADEBABE)

struct hlist_head {
    struct hlist_node *first;
};

struct hlist_node {
    struct hlist_node *next, **pprev;
};

/**
 * @brief 静态初始化空的哈希链表表头
 *
 * @details 将 first 置为 NULL。
 */
#define HLIST_HEAD_INIT                                                                                                                              \
    {                                                                                                                                                \
        .first = NULL                                                                                                                                \
    }

/**
 * @brief 定义并初始化一个哈希链表表头变量
 *
 * @param[in] name 表头变量名
 */
#define HLIST_HEAD(name)     struct hlist_head name = {.first = NULL}

/**
 * @brief 将哈希链表表头重置为空
 *
 * @details 展开为赋值表达式 ((ptr)->first = NULL)。
 *
 * @param[in,out] ptr 哈希链表表头指针
 */
#define INIT_HLIST_HEAD(ptr) ((ptr)->first = NULL)

/**
 * @brief 初始化哈希链表节点为未挂接状态
 *
 * @details next 与 pprev 均置为 NULL，表示该节点不属于任何哈希链表。
 *
 * @param[out] h 待初始化的哈希链表节点
 */
static inline void INIT_HLIST_NODE(struct hlist_node *h)
{
    h->next  = NULL;
    h->pprev = NULL;
}

/**
 * @brief 判断哈希链表节点是否未挂接
 *
 * @details 以 pprev 是否为 NULL 作为判定依据。
 *
 * @param[in] h 待判断的哈希链表节点
 *
 * @return 非零表示节点未挂接，0 表示已挂接
 */
static inline int hlist_unhashed(const struct hlist_node *h)
{
    return !h->pprev;
}

/**
 * @brief 判断哈希链表是否为空
 *
 * @details 以表头的 first 是否为 NULL 作为判定依据。
 *
 * @param[in] h 哈希链表表头
 *
 * @return 非零表示链表为空，0 表示非空
 */
static inline int hlist_empty(const struct hlist_head *h)
{
    return !h->first;
}

/**
 * @brief 从哈希链表中摘除节点
 *
 * @details 用 n->next 顶替 n 的位置，并在存在后继时修正后继的 pprev；
 *          不毒化、不重新初始化 n。调用者须保证 n 已挂接（pprev 非 NULL）。
 *
 * @param[in,out] n 待摘除的已挂接节点
 */
static inline void __hlist_del(struct hlist_node *n)
{
    struct hlist_node  *next  = n->next;
    struct hlist_node **pprev = n->pprev;
    *pprev                    = next;

    if (next) {
        next->pprev = pprev;
    }
}

/**
 * @brief 从哈希链表删除节点并毒化其链接字段
 *
 * @details 摘除后把 n->next 置为 LIST_POISON1、n->pprev 置为 LIST_POISON2，
 *          以便暴露对已删除节点的访问。
 *
 * @param[in,out] n 待删除的已挂接节点
 */
static inline void hlist_del(struct hlist_node *n)
{
    __hlist_del(n);
    n->next  = LIST_POISON1;
    n->pprev = LIST_POISON2;
}

/**
 * @brief 删除哈希链表节点并将其重新初始化为未挂接状态
 *
 * @details 节点已挂接时才执行摘除并调用 INIT_HLIST_NODE()；未挂接时直接返回。
 *
 * @param[in,out] n 待删除的哈希链表节点
 */
static inline void hlist_del_init(struct hlist_node *n)
{
    if (!hlist_unhashed(n)) {
        __hlist_del(n);
        INIT_HLIST_NODE(n);
    }
}

/**
 * @brief 将节点插入为哈希链表的首节点
 *
 * @details 新节点的 next 指向原首节点，原首节点的 pprev 指向 n->next，
 *          并令表头 first 与 n->pprev 指向新节点。
 *
 * @param[in,out] n 待插入的节点
 * @param[in,out] h 目标哈希链表表头
 */
static inline void hlist_add_head(struct hlist_node *n, struct hlist_head *h)
{
    struct hlist_node *first = h->first;
    n->next                  = first;

    if (first) {
        first->pprev = &n->next;
    }

    h->first = n;
    n->pprev = &h->first;
}

/**
 * @brief 将节点插入到指定节点之前
 *
 * @details 借助 next->pprev 定位前驱并完成插入，同时修正 next->pprev。
 *
 * @param[in,out] n 待插入的新节点
 * @param[in,out] next 插入位置的参照节点，必须非 NULL 且已挂接
 */
static inline void hlist_add_before(struct hlist_node *n, struct hlist_node *next)
{
    n->pprev    = next->pprev;
    n->next     = next;
    next->pprev = &n->next;
    *(n->pprev) = n;
}

/**
 * @brief 将新节点插入到指定节点之后
 *
 * @details n 是链表中已存在的节点，next 才是被插入的新节点；
 *          插入后修正后继节点的 pprev（若存在）。
 *
 * @param[in,out] n 链表中已存在的参照节点
 * @param[in,out] next 待插入的新节点
 */
static inline void hlist_add_after(struct hlist_node *n, struct hlist_node *next)
{
    next->next  = n->next;
    n->next     = next;
    next->pprev = &n->next;

    if (next->next) {
        next->next->pprev = &next->next;
    }
}

/**
 * @brief 将节点伪装成已挂接状态
 *
 * @details 只设置 n->pprev = &n->next，使 hlist_del() 可以对其操作，
 *          但并不真正加入任何哈希链表。
 *
 * @param[in,out] n 待伪装的节点
 */
static inline void hlist_add_fake(struct hlist_node *n)
{
    n->pprev = &n->next;
}

/*
 * Move a list from one list head to another. Fixup the pprev
 * reference of the first entry if it exists.
 */

/**
 * @brief 将哈希链表的所有节点迁移到另一个表头
 *
 * @details 目标表头接管源表头的 first，并在存在首节点时修正其 pprev；
 *          源表头的 first 被置为 NULL。
 *
 * @param[in,out] old 源哈希链表表头，操作后变为空表
 * @param[out] new_node 目标哈希链表表头（参数名为历史命名）
 */
static inline void hlist_move_list(struct hlist_head *old, struct hlist_head *new_node)
{
    new_node->first = old->first;

    if (new_node->first) {
        new_node->first->pprev = &new_node->first;
    }

    old->first = NULL;
}

/**
 * @brief 由哈希链表节点指针取得宿主结构指针
 *
 * @details 等价于 container_of(ptr, type, member)。
 *
 * @param[in] ptr 指向宿主结构中 member 成员的指针
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中 hlist_node 的成员名
 */
#define hlist_entry(ptr, type, member) container_of(ptr, type, member)

/**
 * @brief 正向遍历哈希链表节点
 *
 * @details pos 从 head->first 开始，沿 next 直到 NULL。
 *
 * @param[in,out] pos 遍历游标（struct hlist_node *）
 * @param[in] head 哈希链表表头
 */
#define hlist_for_each(pos, head)      for (pos = (head)->first; pos; pos = pos->next)

/**
 * @brief 正向遍历哈希链表且允许删除当前节点
 *
 * @details 使用 GNU 语句表达式在循环条件中先用 n 暂存 pos->next。
 *
 * @param[in,out] pos 遍历游标（struct hlist_node *）
 * @param[out] n 暂存后继节点的临时指针
 * @param[in] head 哈希链表表头
 */
#define hlist_for_each_safe(pos, n, head)                                                                                                            \
    for (pos = (head)->first; pos && ({                                                                                                              \
                                  n = pos->next;                                                                                                     \
                                  1;                                                                                                                 \
                              });                                                                                                                    \
         pos = n)

/**
 * @brief 安全地由哈希链表节点取得宿主结构指针
 *
 * @details 使用 GNU 语句表达式：ptr 为 NULL 时返回 NULL，否则执行
 *          container_of(ptr, type, member)。
 *
 * @param[in] ptr 哈希链表节点指针，可为 NULL
 * @param[in] type 宿主结构类型
 * @param[in] member 宿主结构中 hlist_node 的成员名
 *
 * @return 宿主结构指针；ptr 为 NULL 时返回 NULL
 */
#define hlist_entry_safe(ptr, type, member)                                                                                                          \
    ({                                                                                                                                               \
        typeof(ptr) ____ptr = (ptr);                                                                                                                 \
        ____ptr ? hlist_entry(____ptr, type, member) : NULL;                                                                                         \
    })

/**
 * @brief 按宿主结构类型遍历哈希链表
 *
 * @details 借助 hlist_entry_safe() 从 head->first 开始迭代，直到 pos 为 NULL。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] head 哈希链表表头
 * @param[in] member 宿主结构中 hlist_node 的成员名
 */
#define hlist_for_each_entry(pos, head, member)                                                                                                      \
    for (pos = hlist_entry_safe((head)->first, typeof(*(pos)), member); pos; pos = hlist_entry_safe((pos)->member.next, typeof(*(pos)), member))

/**
 * @brief 从当前位置之后继续按宿主类型遍历哈希链表
 *
 * @details 从 pos->member.next 开始，不包含 pos 自身，直到 pos 为 NULL。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] member 宿主结构中 hlist_node 的成员名
 */
#define hlist_for_each_entry_continue(pos, member)                                                                                                   \
    for (pos = hlist_entry_safe((pos)->member.next, typeof(*(pos)), member); pos; pos = hlist_entry_safe((pos)->member.next, typeof(*(pos)), member))

/**
 * @brief 从当前位置开始按宿主类型遍历哈希链表
 *
 * @details 包含 pos 自身，沿 next 方向迭代直到 pos 为 NULL。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[in] member 宿主结构中 hlist_node 的成员名
 */
#define hlist_for_each_entry_from(pos, member) for (; pos; pos = hlist_entry_safe((pos)->member.next, typeof(*(pos)), member))

/**
 * @brief 按宿主类型遍历哈希链表且允许删除当前元素
 *
 * @details 使用 GNU 语句表达式在循环条件中用 n 暂存 pos->member.next，
 *          循环体可安全删除 pos。
 *
 * @param[in,out] pos 宿主结构指针游标
 * @param[out] n 暂存后继 hlist_node 的临时指针
 * @param[in] head 哈希链表表头
 * @param[in] member 宿主结构中 hlist_node 的成员名
 */
#define hlist_for_each_entry_safe(pos, n, head, member)                                                                                              \
    for (pos = hlist_entry_safe((head)->first, typeof(*pos), member); pos && ({                                                                      \
                                                                          n = pos->member.next;                                                      \
                                                                          1;                                                                         \
                                                                      });                                                                            \
         pos = hlist_entry_safe(n, typeof(*pos), member))

#endif /* __LIST_H__ */
