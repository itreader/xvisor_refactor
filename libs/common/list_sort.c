/**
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
 * This is an implementation adapted from Linux's list sort library.
 * Original author is unknown atleast not mentioned in linux/lib/list_sort.c
 * Our sincere thanks to whoever wrote it. :)
 *
 * @file list_sort.c
 * @brief 双向链表归并排序 (list merge sort) 实现
 */
#include <libs/libsort.h>
#include <libs/list.h>
#include <libs/stringlib.h>
#include <vmm_error.h>

#define MAX_LIST_LENGTH_BITS 20
#define ARRAY_SIZE(arr)      (sizeof(arr) / sizeof((arr)[0]))

/**
 * @brief 归并两个有序链表片段
 *
 * @details 返回单链表形式的结果: 以 NULL 结尾、不含哨兵头节点,
 *          且不维护 prev 指针, 以便结果可继续参与链式归并。
 *          比较结果相等时优先取第一个片段的节点, 从而保持排序稳定。
 *
 * @param[in] private 传给比较函数的不透明私有数据
 * @param[in] cmp 比较函数, 返回负数表示 a 排在 b 之前
 * @param[in] a 第一个有序片段的头节点
 * @param[in] b 第二个有序片段的头节点
 *
 * @return 归并后链表的首节点, 两者均为空时返回 NULL
 */
static double_list_t *merge(void *private, int (*cmp)(void *private, double_list_t *a, double_list_t *b), double_list_t *a, double_list_t *b)
{
    double_list_t head, *tail = &head;

    while (a && b) {
        /* if equal, take 'a' -- important for sort stability */
        if ((*cmp)(private, a, b) <= 0) {
            tail->next = a;
            a          = a->next;
        } else {
            tail->next = b;
            b          = b->next;
        }

        tail = tail->next;
    }

    tail->next = a ?: b;
    return head.next;
}

/**
 * @brief 归并最后两个有序片段并恢复双向链表的 prev 指针
 *
 * @details 归并逻辑与 merge() 相同, 但边归并边补 prev 链接;
 *          归并结束后继续遍历剩余节点补全 prev, 最后把尾节点接回
 *          head, 使链表恢复为以 head 为哨兵的循环双向链表。
 *
 * @param[in] private 传给比较函数的不透明私有数据
 * @param[in] cmp 比较函数, 返回负数表示 a 排在 b 之前
 * @param[in,out] head 链表哨兵节点, 返回后 next/prev 分别指向首尾元素
 * @param[in] a 第一个有序片段的头节点
 * @param[in] b 第二个有序片段的头节点
 *
 * @note 补全 prev 的过程中会以两个相同指针调用 cmp, 比较函数不能假定
 *       a != b, 并且需要容忍这种无实际比较意义的调用。
 */
static void merge_and_restore_back_links(
    void *private, int (*cmp)(void *private, double_list_t *a, double_list_t *b), double_list_t *head, double_list_t *a, double_list_t *b)
{
    double_list_t *tail = head;

    while (a && b) {
        /* if equal, take 'a' -- important for sort stability */
        if ((*cmp)(private, a, b) <= 0) {
            tail->next = a;
            a->prev    = tail;
            a          = a->next;
        } else {
            tail->next = b;
            b->prev    = tail;
            b          = b->next;
        }

        tail = tail->next;
    }

    tail->next = a ?: b;

    do {
        /*
         * In worst cases this loop may run many iterations.
         * Continue callbacks to the client even though no
         * element comparison is needed, so the client's cmp()
         * routine can invoke cond_resched() periodically.
         */
        (*cmp)(private, tail->next, tail->next);

        tail->next->prev = tail;
        tail             = tail->next;
    } while (tail->next);

    tail->next = head;
    head->prev = tail;
}

/**
 * @brief 对双向循环链表进行稳定归并排序
 *
 * @details 采用自底向上的归并: 逐个摘下节点, 按二进制进位方式与
 *          part[] 中已有片段两两合并, 结束后再由低到高合并剩余片段。
 *          时间复杂度 O(n log n), 额外空间仅为一个 21 项的指针数组。
 *
 * @param[in] private 传给比较函数的不透明私有数据
 * @param[in,out] head 链表哨兵节点, 排序后就地重排链接关系
 * @param[in] cmp 比较函数, 返回负数表示 a 应排在 b 之前, 相等返回 0
 *
 * @note head 必须是已初始化的循环双向链表哨兵; 空链表直接返回。
 *       链表长度超过 2^MAX_LIST_LENGTH_BITS 时仅影响效率并打印提示。
 */
void list_mergesort(void *private, double_list_t *head, int (*cmp)(void *private, double_list_t *a, double_list_t *b))
{
    double_list_t *part[MAX_LIST_LENGTH_BITS + 1]; /* sorted partial lists
                          -- last slot is a sentinel */
    int            lev;                            /* index into part[] */
    int            max_lev = 0;
    double_list_t *list;

    if (list_empty(head)) {
        return;
    }

    memset(part, 0, sizeof(part));

    head->prev->next = NULL;
    list             = head->next;

    while (list) {
        double_list_t *cur = list;
        list               = list->next;
        cur->next          = NULL;

        for (lev = 0; part[lev]; lev++) {
            cur       = merge(private, cmp, part[lev], cur);
            part[lev] = NULL;
        }

        if (lev > max_lev) {
            if (lev >= ARRAY_SIZE(part) - 1) {
                vmm_printf("The list passed to list_sort() is too long for efficiency.\n");
                lev--;
            }

            max_lev = lev;
        }

        part[lev] = cur;
    }

    for (lev = 0; lev < max_lev; lev++) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (part[lev]) {
            list = merge(private, cmp, part[lev], list);
        }
    }

    merge_and_restore_back_links(private, cmp, head, part[max_lev], list);
}
