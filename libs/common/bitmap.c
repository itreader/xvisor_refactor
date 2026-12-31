/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file bitmap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 位图（bitmap）抽象操作实现
 *
 * @details 位图以 uint64_t 数组存储，有效位数不必是 BITS_PER_LONG 的整数倍；
 *          末尾不足一个整字的多余位是“无关位”，所有返回布尔值或计数值的
 *          操作都会屏蔽这些位，避免其影响结果。
 *
 * The source has been largely adapted from linux-xxx/lib/bitmap.c
 *
 * The original code is licensed under the GPL.
 */

#include <libs/bitmap.h>
#include <vmm_error.h>

/**
 * @brief 判断位图的有效位是否全为 0
 *
 * @details 先按整字检查前 bits / BITS_PER_LONG 个字，最后一个不完整字用
 *          BITMAP_LAST_WORD_MASK 屏蔽掉无效位后再判断。
 *
 * @param[in] bitmap 位图（以 uint64_t 数组存储）
 * @param[in] bits   有效位数，可以不是 BITS_PER_LONG 的整数倍
 *
 * @return 全为 0 返回 1，否则返回 0
 */
int __bitmap_empty(const uint64_t *bitmap, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        if (bitmap[k]) {
            return 0;
        }
    }

    if (bits % BITS_PER_LONG) {
        if (bitmap[k] & BITMAP_LAST_WORD_MASK(bits)) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 判断位图的有效位是否全为 1
 *
 * @details 逐字判断是否全 1，最后一个不完整字只检查有效位。
 *
 * @param[in] bitmap 位图（以 uint64_t 数组存储）
 * @param[in] bits   有效位数
 *
 * @return 有效位全为 1 返回 1，否则返回 0
 */
int __bitmap_full(const uint64_t *bitmap, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        if (~bitmap[k]) {
            return 0;
        }
    }

    if (bits % BITS_PER_LONG) {
        if (~bitmap[k] & BITMAP_LAST_WORD_MASK(bits)) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 比较两个位图的有效位是否完全相同
 *
 * @details 逐字比较，最后一个不完整字先异或再用 BITMAP_LAST_WORD_MASK
 *          屏蔽无效位，因此末字中“无关位”的差异不会影响结果。
 *
 * @param[in] bitmap1 第一个位图
 * @param[in] bitmap2 第二个位图
 * @param[in] bits    有效位数
 *
 * @return 有效位相同返回 1，否则返回 0
 */
int __bitmap_equal(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        if (bitmap1[k] != bitmap2[k]) {
            return 0;
        }
    }

    if (bits % BITS_PER_LONG) {
        if ((bitmap1[k] ^ bitmap2[k]) & BITMAP_LAST_WORD_MASK(bits)) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 按位取反一个位图
 *
 * @details 逐字取反；最后一个不完整字取反后再用 BITMAP_LAST_WORD_MASK
 *          清零无效位，保证结果中无效位始终为 0。
 *
 * @param[out] dst  结果位图，可以与 src 相同（原地取反）
 * @param[in]  src  源位图
 * @param[in]  bits 有效位数
 */
void __bitmap_complement(uint64_t *dst, const uint64_t *src, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        dst[k] = ~src[k];
    }

    if (bits % BITS_PER_LONG) {
        dst[k] = ~src[k] & BITMAP_LAST_WORD_MASK(bits);
    }
}

/**
 * @brief 位图逻辑右移，空出的高位补 0
 *
 * @details 按整字偏移 off = shift / BITS_PER_LONG 与位偏移
 *          rem = shift % BITS_PER_LONG 组合搬运：每个结果字由源字
 *          src[off + k] 的低位与 src[off + k + 1] 的高 rem 位拼接而成；
 *          末尾不完整字统一屏蔽无效位，最后 off 个字清零。
 *
 * @param[out] dst   结果位图，可以与 src 相同
 * @param[in]  src   源位图
 * @param[in]  shift 右移位数
 * @param[in]  bits  位图有效位数
 *
 * @note shift 大于等于 bits 时 off 可能不小于 lim，末尾
 *       memset(&dst[lim - off], ...) 的起始下标为负，会越界写入。
 *       属代码现状，本批仅登记不改。
 */
void __bitmap_shift_right(uint64_t *dst, const uint64_t *src, int shift, int bits)
{
    int      k, lim = BITS_TO_LONGS(bits), left = bits % BITS_PER_LONG;
    int      off = shift / BITS_PER_LONG, rem = shift % BITS_PER_LONG;
    uint64_t mask = (1UL << left) - 1;

    for (k = 0; off + k < lim; ++k) {
        uint64_t upper, lower;

        /*
         * If shift is not word aligned, take lower rem bits of
         * word above and make them the top rem bits of result.
         */
        if (!rem || off + k + 1 >= lim) {
            upper = 0;
        } else {
            upper = src[off + k + 1];

            if (off + k + 1 == lim - 1 && left) {
                upper &= mask;
            }
        }

        lower = src[off + k];

        if (left && off + k == lim - 1) {
            lower &= mask;
        }

        dst[k] = upper << (BITS_PER_LONG - rem) | lower >> rem;

        if (left && k == lim - 1) {
            dst[k] &= mask;
        }
    }

    if (off) {
        memset(&dst[lim - off], 0, off * sizeof(uint64_t));
    }
}

/**
 * @brief 位图逻辑左移，空出的低位补 0
 *
 * @details 从高字向低字倒序处理：结果字 dst[k + off] 由源字 src[k] 的
 *          高位与 src[k - 1] 的低位拼接而成；最高不完整字先屏蔽无效位，
 *          最后把低 off 个字清零。
 *
 * @param[out] dst   结果位图，可以与 src 相同
 * @param[in]  src   源位图
 * @param[in]  shift 左移位数
 * @param[in]  bits  位图有效位数
 *
 * @note 与右移同理，shift 大于等于 bits 时写 dst[k + off] 会越过位图
 *       末尾。属代码现状，本批仅登记不改。
 */
void __bitmap_shift_left(uint64_t *dst, const uint64_t *src, int shift, int bits)
{
    int k, lim = BITS_TO_LONGS(bits), left = bits % BITS_PER_LONG;
    int off = shift / BITS_PER_LONG, rem = shift % BITS_PER_LONG;

    for (k = lim - off - 1; k >= 0; --k) {
        uint64_t upper, lower;

        /*
         * If shift is not word aligned, take upper rem bits of
         * word below and make them the bottom rem bits of result.
         */
        if (rem && k > 0) {
            lower = src[k - 1];
        } else {
            lower = 0;
        }

        upper = src[k];

        if (left && k == lim - 1) {
            upper &= (1UL << left) - 1;
        }

        dst[k + off] = lower >> (BITS_PER_LONG - rem) | upper << rem;

        if (left && k + off == lim - 1) {
            dst[k + off] &= (1UL << left) - 1;
        }
    }

    if (off) {
        memset(dst, 0, off * sizeof(uint64_t));
    }
}

/**
 * @brief 两个位图按位与，结果写入 dst
 *
 * @details 按 BITS_TO_LONGS(bits) 个整字处理，最后一个字的无效位不额外
 *          屏蔽（输入无效位为 0 时结果也为 0）。
 *
 * @param[out] dst     结果位图
 * @param[in]  bitmap1 第一个操作数
 * @param[in]  bitmap2 第二个操作数
 * @param[in]  bits    有效位数
 *
 * @return 结果中存在置位时返回 1，否则返回 0
 */
int __bitmap_and(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int      k;
    int      nr     = BITS_TO_LONGS(bits);
    uint64_t result = 0;

    for (k = 0; k < nr; k++) {
        result |= (dst[k] = bitmap1[k] & bitmap2[k]);
    }

    return result != 0;
}

/**
 * @brief 两个位图按位或，结果写入 dst
 *
 * @param[out] dst     结果位图
 * @param[in]  bitmap1 第一个操作数
 * @param[in]  bitmap2 第二个操作数
 * @param[in]  bits    有效位数
 */
void __bitmap_or(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int k;
    int nr = BITS_TO_LONGS(bits);

    for (k = 0; k < nr; k++) {
        dst[k] = bitmap1[k] | bitmap2[k];
    }
}

/**
 * @brief 两个位图按位异或，结果写入 dst
 *
 * @param[out] dst     结果位图
 * @param[in]  bitmap1 第一个操作数
 * @param[in]  bitmap2 第二个操作数
 * @param[in]  bits    有效位数
 */
void __bitmap_xor(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int k;
    int nr = BITS_TO_LONGS(bits);

    for (k = 0; k < nr; k++) {
        dst[k] = bitmap1[k] ^ bitmap2[k];
    }
}

/**
 * @brief 计算 bitmap1 & ~bitmap2，结果写入 dst
 *
 * @param[out] dst     结果位图
 * @param[in]  bitmap1 被保留的位图
 * @param[in]  bitmap2 被扣除的位图
 * @param[in]  bits    有效位数
 *
 * @return 结果中存在置位时返回 1，否则返回 0
 */
int __bitmap_andnot(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int      k;
    int      nr     = BITS_TO_LONGS(bits);
    uint64_t result = 0;

    for (k = 0; k < nr; k++) {
        result |= (dst[k] = bitmap1[k] & ~bitmap2[k]);
    }

    return result != 0;
}

/**
 * @brief 判断两个位图是否存在共同置位
 *
 * @details 逐字做与运算，最后一个不完整字屏蔽无效位后再判断。
 *
 * @param[in] bitmap1 第一个位图
 * @param[in] bitmap2 第二个位图
 * @param[in] bits    有效位数
 *
 * @return 至少有一位同时为 1 时返回 1，否则返回 0
 */
int __bitmap_intersects(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        if (bitmap1[k] & bitmap2[k]) {
            return 1;
        }
    }

    if (bits % BITS_PER_LONG) {
        if ((bitmap1[k] & bitmap2[k]) & BITMAP_LAST_WORD_MASK(bits)) {
            return 1;
        }
    }

    return 0;
}

/**
 * @brief 判断 bitmap1 是否为 bitmap2 的子集
 *
 * @details 逐字检查 bitmap1 中是否有 bitmap2 未置位的位，最后一个不完整
 *          字屏蔽无效位。
 *
 * @param[in] bitmap1 候选子集
 * @param[in] bitmap2 候选超集
 * @param[in] bits    有效位数
 *
 * @return bitmap1 的置位全部包含于 bitmap2 时返回 1，否则返回 0
 */
int __bitmap_subset(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits)
{
    int k, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; ++k) {
        if (bitmap1[k] & ~bitmap2[k]) {
            return 0;
        }
    }

    if (bits % BITS_PER_LONG) {
        if ((bitmap1[k] & ~bitmap2[k]) & BITMAP_LAST_WORD_MASK(bits)) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 软件方式统计 32 位字的置位个数（汉明重量）
 *
 * @details 采用经典的移位-掩码并行累加算法：先把相邻 2 位、4 位、8 位
 *          的置位合并，最后把 4 个字节的和相加得到结果。定义了
 *          ARCH_HAS_FAST_MULTIPLIER 时用乘法一次完成字节求和。
 *
 * @param[in] w 待统计的 32 位字
 *
 * @return w 中值为 1 的比特个数（0 到 32）
 */
uint32_t __bitmap_sw_hweight32(uint32_t w)
{
#ifdef ARCH_HAS_FAST_MULTIPLIER
    w -= (w >> 1) & 0x55555555;
    w = (w & 0x33333333) + ((w >> 2) & 0x33333333);
    w = (w + (w >> 4)) & 0x0f0f0f0f;
    return (w * 0x01010101) >> 24;
#else
    uint32_t res = w - ((w >> 1) & 0x55555555);
    res          = (res & 0x33333333) + ((res >> 2) & 0x33333333);
    res          = (res + (res >> 4)) & 0x0F0F0F0F;
    res          = res + (res >> 8);
    return (res + (res >> 16)) & 0x000000FF;
#endif
}

/**
 * @brief 统计位图有效位中置位的个数
 *
 * @details 逐字调用 __bitmap_sw_hweight32 累加，最后一个不完整字先屏蔽
 *          无效位。
 *
 * @param[in] bitmap 位图
 * @param[in] bits   有效位数
 *
 * @return 置位总数
 *
 * @note 每个 uint64_t 字被隐式截断成 32 位后统计，ARCH_BITS_PER_LONG
 *       为 64 时每个字的高 32 位被丢弃，结果偏小。属代码现状，本批仅登记不改。
 */
int __bitmap_weight(const uint64_t *bitmap, int bits)
{
    int k, w = 0, lim = bits / BITS_PER_LONG;

    for (k = 0; k < lim; k++) {
        w += __bitmap_sw_hweight32(bitmap[k]);
    }

    if (bits % BITS_PER_LONG) {
        w += __bitmap_sw_hweight32(bitmap[k] & BITMAP_LAST_WORD_MASK(bits));
    }

    return w;
}

/*
 * Common code for bitmap_*_region() routines.
 *  bitmap: array of unsigned longs corresponding to the bitmap
 *  pos: the beginning of the region
 *  order: region size (log base 2 of number of bits)
 *  reg_op: operation(s) to perform on that region of bitmap
 *
 * Can set, verify and/or release a region of bits in a bitmap,
 * depending on which combination of REG_OP_* flag bits is set.
 *
 * A region of a bitmap is a sequence of bits in the bitmap, of
 * some size '1 << order' (a power of two), aligned to that same
 * '1 << order' power of two.
 *
 * Returns 1 if REG_OP_ISFREE succeeds (region is all zero bits).
 * Returns 0 in all other cases and reg_ops.
 */

enum {
    REG_OP_ISFREE,  /* true if region is all zero bits */
    REG_OP_ALLOC,   /* set all bits in region */
    REG_OP_RELEASE, /* clear all bits in region */
};

/**
 * @brief 对位图中按 2^order 对齐的连续区域做查询/置位/清零
 *
 * @details 区域起始位为 pos，长度 nbits_reg = 1 << order，因对齐要求
 *          pos 必须是 1 << order 的整数倍。函数先算出区域覆盖的字数
 *          nlongs_reg 与单字掩码 mask，再按 reg_op 逐字处理。
 *
 * @param[in,out] bitmap 位图
 * @param[in]     pos    区域起始位
 * @param[in]     order  区域大小（以 2 为底的对数，单位为位）
 * @param[in]     reg_op 操作类型：REG_OP_ISFREE 查询、REG_OP_ALLOC 置位、
 *                       REG_OP_RELEASE 清零
 *
 * @return 仅 REG_OP_ISFREE 有意义：区域全 0 返回 1，否则返回 0；
 *         其它操作返回 0
 */
static int __reg_op(uint64_t *bitmap, int pos, int order, int reg_op)
{
    int      nbits_reg;   /* number of bits in region */
    int      index;       /* index first uint64_t of region in bitmap */
    int      offset;      /* bit offset region in bitmap[index] */
    int      nlongs_reg;  /* num longs spanned by region in bitmap */
    int      nbitsinlong; /* num bits of region in each spanned uint64_t */
    uint64_t mask;        /* bitmask for one uint64_t of region */
    int      i;           /* scans bitmap by unsigned longs */
    int      ret = 0;     /* return value */

    /*
     * Either nlongs_reg == 1 (for small orders that fit in one long)
     * or (offset == 0 && mask == ~0UL) (for larger multiword orders.)
     */
    nbits_reg    = 1 << order;
    index        = pos / BITS_PER_LONG;
    offset       = pos - (index * BITS_PER_LONG);
    nlongs_reg   = BITS_TO_LONGS(nbits_reg);
    nbitsinlong  = min(nbits_reg, BITS_PER_LONG);

    /*
     * Can't do "mask = (1UL << nbitsinlong) - 1", as that
     * overflows if nbitsinlong == BITS_PER_LONG.
     */
    mask         = (1UL << (nbitsinlong - 1));
    mask += mask - 1;
    mask <<= offset;

    switch (reg_op) {
        case REG_OP_ISFREE:
            for (i = 0; i < nlongs_reg; i++) {
                if (bitmap[index + i] & mask) {
                    goto done;
                }
            }

            ret = 1; /* all bits in region free (zero) */
            break;

        case REG_OP_ALLOC:
            for (i = 0; i < nlongs_reg; i++) {
                bitmap[index + i] |= mask;
            }

            break;

        case REG_OP_RELEASE:
            for (i = 0; i < nlongs_reg; i++) {
                bitmap[index + i] &= ~mask;
            }

            break;
        default:
            break;
    }

done:
    return ret;
}

/**
 * @brief 在位图中查找并占用一块按 2^order 对齐的空闲区域
 *
 * @details 从 0 开始按区域大小 1 << order 步进扫描，找到全 0 区域后把
 *          该区域全部置 1 并返回其起始位。由于按区域对齐扫描，
 *          只考虑长度与对齐均为 2^order 的区域，从而避免逐位搜索。
 *
 * @param[in,out] bitmap 位图
 * @param[in]     bits   位图有效位数
 * @param[in]     order  区域大小（以 2 为底的对数，单位为位）
 *
 * @return 成功时返回分配区域的起始位；没有足够大的空闲区域时返回
 *         VMM_ERR_NOMEM（负错误码）
 */
int bitmap_find_free_region(uint64_t *bitmap, int bits, int order)
{
    int pos, end; /* scans bitmap by regions of size order */

    for (pos = 0; (end = pos + (1 << order)) <= bits; pos = end) {
        if (!__reg_op(bitmap, pos, order, REG_OP_ISFREE)) {
            continue;
        }

        __reg_op(bitmap, pos, order, REG_OP_ALLOC);
        return pos;
    }

    return VMM_ERR_NOMEM;
}

/**
 * @brief 释放 bitmap_find_free_region 占用的区域
 *
 * @details 把从 pos 开始、长度为 1 << order 的区域清零，是
 *          bitmap_find_free_region 的逆操作。
 *
 * @param[in,out] bitmap 位图
 * @param[in]     pos    区域起始位，必须与分配时一致
 * @param[in]     order  区域大小（以 2 为底的对数，单位为位）
 */
void bitmap_release_region(uint64_t *bitmap, int pos, int order)
{
    __reg_op(bitmap, pos, order, REG_OP_RELEASE);
}

/**
 * @brief 占用位图中指定的区域
 *
 * @details 先检查该区域是否全 0，是则整块置 1。
 *
 * @param[in,out] bitmap 位图
 * @param[in]     pos    区域起始位
 * @param[in]     order  区域大小（以 2 为底的对数，单位为位）
 *
 * @return 成功返回 0；区域已被占用（存在非 0 位）时返回
 *         VMM_ERR_NOTAVAIL（负错误码）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int bitmap_allocate_region(uint64_t *bitmap, int pos, int order)
{
    if (!__reg_op(bitmap, pos, order, REG_OP_ISFREE)) {
        return VMM_ERR_NOTAVAIL;
    }

    __reg_op(bitmap, pos, order, REG_OP_ALLOC);
    return 0;
}
