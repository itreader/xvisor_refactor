/**
 * Copyright (c) 2005 2005 Nokia Corporation.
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
 * @file smoothsort.c
 * @author Pekka Pessi (pekka.pessi@nokia.com)
 * @brief 平滑排序 (smoothsort) 实现
 *
 * Smoothsort 是一种原地排序算法, 最坏时间复杂度 O(N log N),
 * 最好情况 O(n)。
 *
 * @sa <a href="http://www.enterag.ch/hartwig/order/smoothsort.pdf">
 * "Smoothsort, an alternative for sorting in-situ", E.D. Dijkstra, EWD796a</a>,
 * &lt;http://www.enterag.ch/hartwig/order/smoothsort.pdf&gt;.
 *
 * Changelog:
 * (26/Nov/2011) Jean-Christophe Dubois (jcd@tribudubois.net)
 *      Adapted the file to xvisor and moved license from LGPL 2.1 to GPL 2
 */

#include <libs/libsort.h>
#include <vmm_error.h>

/** Description of current stretch */
typedef struct {
    size_t   b, c; /**< Leonardo numbers */
    uint64_t p;    /**< Concatenation codification */
} stretch;

/** Description of array */
typedef struct {
    void *m;
    int (*do_less)(void *m, size_t a, size_t b);
    void (*do_swap)(void *m, size_t a, size_t b);
} array;

/**
 * @brief 把当前伸展 (stretch) 向上扩展一级
 *
 * @details 按 Leonardo 数列 B = b + c + 1 推进 b, 旧 b 存入 c,
 *          并在 p 中右移以维护拼接编码。
 *
 * @param[in,out] s 当前伸展描述
 *
 * @return 扩展后的新 b 值, 即新伸展的根的大小
 */

static inline size_t stretch_up(stretch s[1])
{
    size_t next;

    s->p >>= 1;

    next = s->b + s->c + 1, s->c = s->b, s->b = next;

    return next;
}

/**
 * @brief 把当前伸展向下收缩一级
 *
 * @details 沿 p 的最低位记录收缩路径 (bit 追加到 p 末尾), 并按
 *          Leonardo 数列反向回退: 新 c = b - c - 1, 新 b = 旧 c。
 *
 * @param[in,out] s 当前伸展描述
 * @param[in] bit 追加到拼接编码 p 的路径位, 0 表示走左子树
 *
 * @return 收缩后的新 b 值
 */

static inline size_t stretch_down(stretch s[1], unsigned bit)
{
    size_t next;

    s->p <<= 1, s->p |= bit;

    next = s->c, s->c = s->b - s->c - 1, s->b = next;

    return next;
}

#if DEBUG_SMOOTHSORT
/**
 * @brief 把拼接编码 p 格式化为二进制字符串 (调试用)
 *
 * @details 从高位向低位填充静态缓冲区, 返回去掉前导零后的子串;
 *          p 为 0 时返回常量字符串 "0"。
 *
 * @param[in] p 待格式化的拼接编码
 *
 * @return 指向静态缓冲区的 '\0' 结尾二进制字符串
 *
 * @note 返回值指向静态缓冲区, 不可重入且非线程安全; 另外开启
 *       DEBUG_SMOOTHSORT 时各处的 DEBUG() 宏并未定义, 调试构建无法通过编译。
 *       属代码现状，本批仅登记不改。
 */

static char const *binary(uint64_t p)
{
    static char binary[65];
    int         i;

    if (p == 0) {
        return "0";
    }

    binary[64] = 0;

    for (i = 64; p; p >>= 1) {
        binary[--i] = "01"[p & 1];
    }

    return binary + i;
}
#else
#define DEBUG(x) ((void)0)
#endif

/**
 * @brief 沿伸展向下筛选, 把较小元素上移到伸展根部
 *
 * @details 在伸展内部反复比较根与其两个子伸展的根, 若根不是最大者
 *          则与较大子根交换并继续下沉, 直到满足堆序或伸展缩小到
 *          只有单个元素 (b < 3) 为止。
 *
 * @param[in] array 待排序数组的描述 (含比较与交换回调)
 * @param[in] r 当前伸展的根下标
 * @param[in] s 当前伸展描述, 按值传入并在内部收缩
 */
static void sift(array const *array, size_t r, stretch s)
{
    while (s.b >= 3) {
        size_t r2 = r - s.b + s.c;

        if (!array->do_less(array->m, r - 1, r2)) {
            r2 = r - 1;
            stretch_down(&s, 0);
        }

        if (array->do_less(array->m, r2, r)) {
            break;
        }

        DEBUG(("\tswap(%p @%zu <=> @%zu)\n", array, r, r2));

        array->do_swap(array->m, r, r2);
        r = r2;

        stretch_down(&s, 0);
    }
}

/**
 * @brief 沿伸展序列做 trinkle, 修复相邻伸展根之间的堆序
 *
 * @details 逐个考察拼接编码 p 中置位的伸展: 若根的左子伸展根更大则交换,
 *          并据伸展大小决定是直接交换单元素伸展、还是回退到右子伸展;
 *          循环结束后再调用 sift() 把根继续下沉到伸展内部。
 *
 * @param[in] array 待排序数组的描述 (含比较与交换回调)
 * @param[in] r 当前伸展的根下标
 * @param[in] s 需要拼接的伸展描述, 按值传入并在内部收缩
 */
static void trinkle(array const *array, size_t r, stretch s)
{
    DEBUG(("trinkle(%p, %zu, (%u, %s))\n", array, r, s.b, binary(s.p)));

    while (s.p != 0) {
        size_t r2, r3;

        while ((s.p & 1) == 0) {
            stretch_up(&s);
        }

        if (s.p == 1) {
            break;
        }

        r3 = r - s.b;

        if (array->do_less(array->m, r3, r)) {
            break;
        }

        s.p--;

        if (s.b < 3) {
            DEBUG(("\tswap(%p @%zu <=> @%zu b=%u)\n", array, r, r3, s.b));
            array->do_swap(array->m, r, r3);
            r = r3;
            continue;
        }

        r2 = r - s.b + s.c;

        if (array->do_less(array->m, r2, r - 1)) {
            r2 = r - 1;
            stretch_down(&s, 0);
        }

        if (array->do_less(array->m, r2, r3)) {
            DEBUG(("swap(%p [%zu]=[%zu])\n", array, r, r3));
            array->do_swap(array->m, r, r3);
            r = r3;
            continue;
        }

        DEBUG(("\tswap(%p @%zu <=> @%zu b=%u)\n", array, r, r2, s.b));
        array->do_swap(array->m, r, r2);
        r = r2;
        stretch_down(&s, 0);
        break;
    }

    sift(array, r, s);
}

/**
 * @brief 在相邻伸展已保证有序时做半 trinkle
 *
 * @details 只需比较根与其左子伸展根, 若顺序错误则交换后调用
 *          trinkle() 继续修复, 省去完整 trinkle 的开销。
 *
 * @param[in] array 待排序数组的描述 (含比较与交换回调)
 * @param[in] r 当前伸展的根下标
 * @param[in] s 当前伸展描述
 */
static void semitrinkle(array const *array, size_t r, stretch s)
{
    size_t r1 = r - s.c;

    DEBUG(("semitrinkle(%p, %zu, (%u, %s))\n", array, r, s.b, binary(s.p)));

    if (array->do_less(array->m, r, r1)) {
        DEBUG(("\tswap(%p @%zu <=> @%zu b=%u)\n", array, r, r1, s.b));
        array->do_swap(array->m, r, r1);
        trinkle(array, r1, s);
    }
}

/**
 * @brief 用 smoothsort (平滑排序) 原地排序数组
 *
 * @details 按 Leonardo 堆构造伸展序列: 第一轮从左到右逐个加入元素并
 *          用 sift()/trinkle() 修复相邻伸展根的顺序, 第二轮从右到左
 *          逐个弹出堆顶, 借助 semitrinkle() 恢复有序区间。
 *          最坏 O(N log N), 最好 O(N), 且只需常数级额外空间。
 *
 * @param[in,out] base 数组首地址
 * @param[in] r 起始下标 (通常是 0)
 * @param[in] N 参与排序的元素个数
 * @param[in] do_less 比较回调, m[a] < m[b] 时返回非零
 * @param[in] do_swap 交换回调, 交换 m[a] 与 m[b]
 *
 * @return VMM_OK 表示排序完成, 参数非法或内部状态异常时返回 VMM_ERR_FAIL
 *
 * @note 当内部拼接编码 p 出现非预期模式时函数会中途返回错误, 此时数组
 *       可能只完成部分排序; 参数校验也对 do_less/do_swap 重复检查了两次。
 *       属代码现状，本批仅登记不改。
 */
int libsort_smoothsort(void *base, size_t r, size_t N, int (*do_less)(void *m, size_t a, size_t b), void (*do_swap)(void *m, size_t a, size_t b))
{
    stretch s = {1, 1, 1};
    size_t  q;

    array        array_i;
    array *const array = &array_i;

    if (!do_less || !do_swap) {
        return VMM_ERR_FAIL;
    }

    array->do_less = do_less;
    array->do_swap = do_swap;
    array->m       = base;

    if (base == NULL || N <= 1 || do_less == NULL || do_swap == NULL) {
        return VMM_ERR_FAIL;
    }

    DEBUG(("\nsmoothsort(%p, %zu)\n", array, nmemb));

    for (q = 1; q != N; q++, r++, s.p++) {
        DEBUG(("loop0 q=%zu, b=%u, p=%s \n", q, s.b, binary(s.p)));

        if ((s.p & 7) == 3) {
            sift(array, r, s), stretch_up(&s), stretch_up(&s);
        } else if ((s.p & 3) == 1) {
            if (q + s.c < N) {
                sift(array, r, s);
            } else {
                trinkle(array, r, s);
            }

            while (stretch_down(&s, 0) > 1)
                ;
        } else {
            return VMM_ERR_FAIL;
        }
    }

    trinkle(array, r, s);

    for (; q > 1; q--) {
        s.p--;

        DEBUG(("loop1 q=%zu: b=%u p=%s\n", q, s.b, binary(s.p)));

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (s.b <= 1) {
            while ((s.p & 1) == 0) {
                stretch_up(&s);
            }

            --r;
        } else { /* if b >= 3 */

            if (s.p) {
                semitrinkle(array, r - (s.b - s.c), s);
            }

            stretch_down(&s, 1);
            semitrinkle(array, --r, s);
            stretch_down(&s, 1);
        }
    }

    return VMM_OK;
}
