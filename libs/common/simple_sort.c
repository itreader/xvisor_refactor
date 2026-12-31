/**
 * Copyright (c) 2015 Himanshu Chauhan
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
 * @file simple_sort.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief 快速、小巧、非递归的 O(n log n) 排序
 *
 * This has been adapted from linux kernel. The implemenation
 * in Linux is done by
 * Jan 23 2005  Matt Mackall <mpm@selenic.com>
 */

#include <libs/libsort.h>
#include <vmm_error.h>
#include <vmm_types.h>

/**
 * @brief 以 32 位字为单位交换两个元素
 *
 * @details 元素大小为 4 字节时使用的快速交换实现, 只交换首字。
 *
 * @param[in,out] a 指向第一个元素
 * @param[in,out] b 指向第二个元素
 * @param[in] size 元素字节数; 本函数固定按 4 字节处理, 不读取该参数
 */

static void u32_swap(void *a, void *b, int size)
{
    uint32_t t     = *(uint32_t *)a;
    *(uint32_t *)a = *(uint32_t *)b;
    *(uint32_t *)b = t;
}

/**
 * @brief 按字节逐个交换两个任意大小的元素
 *
 * @details 由尾向前逐字节交换, 共处理 size 个字节, 适用于
 *          大小不是 4 字节的元素。
 *
 * @param[in,out] a 指向第一个元素
 * @param[in,out] b 指向第二个元素
 * @param[in] size 元素字节数
 *
 * @note size 小于等于 0 时 do-while 仍会执行一次, 即多交换 1 个字节,
 *       调用者必须保证 size > 0。属代码现状，本批仅登记不改。
 */

static void generic_swap(void *a, void *b, int size)
{
    char t;

    do {
        t            = *(char *)a;
        *(char *)a++ = *(char *)b;
        *(char *)b++ = t;
    } while (--size > 0);
}

/**
 * @brief 对数组做堆排序 (heapsort)
 *
 * @details 先用自底向上的方式建大顶堆, 再反复把堆顶换到末尾并下沉调整,
 *          平均与最坏时间复杂度均为 O(n log n), 且不需要额外内存。
 *          swap_func 为 NULL 时按元素大小自动选择 u32_swap() 或
 *          generic_swap()。
 *
 * @param[in,out] base 待排序数组首地址
 * @param[in] num 元素个数
 * @param[in] size 单个元素的字节数
 * @param[in] cmp_func 比较函数, 返回负数表示第一个参数应排在前面
 * @param[in] swap_func 可选的元素交换函数, 为 NULL 时使用内置实现
 *
 * @note 内部以下标偏移用 int 保存 num * size, 元素总字节数超过
 *       INT_MAX 时会溢出。属代码现状，本批仅登记不改。
 */

void simple_sort(void *base, size_t num, size_t size, int (*cmp_func)(const void *, const void *), void (*swap_func)(void *, void *, int size))
{
    /* pre-scale counters for performance */
    int i = (num / 2 - 1) * size, n = num * size, c, r;

    if (!swap_func) {
        swap_func = (size == 4 ? u32_swap : generic_swap);
    }

    /* heapify */
    for (; i >= 0; i -= size) {
        for (r = i; r * 2 + size < n; r = c) {
            c = r * 2 + size;

            if (c < n - size && cmp_func(base + c, base + c + size) < 0) {
                c += size;
            }

            if (cmp_func(base + r, base + c) >= 0) {
                break;
            }

            swap_func(base + r, base + c, size);
        }
    }

    /* sort */
    for (i = n - size; i > 0; i -= size) {
        swap_func(base, base + i, size);

        for (r = 0; r * 2 + size < i; r = c) {
            c = r * 2 + size;

            if (c < i - size && cmp_func(base + c, base + c + size) < 0) {
                c += size;
            }

            if (cmp_func(base + r, base + c) >= 0) {
                break;
            }

            swap_func(base + r, base + c, size);
        }
    }
}
