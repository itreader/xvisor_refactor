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
 * @file bitmap.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 位图抽象与操作函数
 *
 * This header file is largely adapted from linux-xxx/include/linux/bitmap.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __BITMAP_H__
#define __BITMAP_H__

#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <vmm_macros.h>
#include <vmm_types.h>

/*
 * bitmaps provide bit arrays that consume one or more unsigned
 * longs.  The bitmap interface and available operations are listed
 * here, in bitmap.h
 *
 * Function implementations generic to all architectures are in
 * libs/common/bitmap.c.
 */

/*
 * The available bitmap operations and their rough meaning in the
 * case that the bitmap is a single uint64_t are thus:
 *
 * Note that nbits should be always a compile time evaluable constant.
 * Otherwise many inlines will generate horrible code.
 *
 * bitmap_zero(dst, nbits)          *dst = 0UL
 * bitmap_fill(dst, nbits)          *dst = ~0UL
 * bitmap_copy(dst, src, nbits)         *dst = *src
 * bitmap_and(dst, src1, src2, nbits)       *dst = *src1 & *src2
 * bitmap_or(dst, src1, src2, nbits)        *dst = *src1 | *src2
 * bitmap_xor(dst, src1, src2, nbits)       *dst = *src1 ^ *src2
 * bitmap_andnot(dst, src1, src2, nbits)    *dst = *src1 & ~(*src2)
 * bitmap_complement(dst, src, nbits)       *dst = ~(*src)
 * bitmap_equal(src1, src2, nbits)      Are *src1 and *src2 equal?
 * bitmap_intersects(src1, src2, nbits)     Do *src1 and *src2 overlap?
 * bitmap_subset(src1, src2, nbits)     Is *src1 a subset of *src2?
 * bitmap_empty(src, nbits)         Are all bits zero in *src?
 * bitmap_full(src, nbits)          Are all bits set in *src?
 * bitmap_weight(src, nbits)            Hamming Weight: number set bits
 * bitmap_set(dst, pos, nbits)          Set specified bit area
 * bitmap_clear(dst, pos, nbits)        Clear specified bit area
 * bitmap_shift_right(dst, src, n, nbits)   *dst = *src >> n
 * bitmap_shift_left(dst, src, n, nbits)    *dst = *src << n
 * bitmap_find_free_region(bitmap, bits, order) Find and allocate bit region
 * bitmap_release_region(bitmap, pos, order)    Free specified bit region
 * bitmap_allocate_region(bitmap, pos, order)   Allocate specified bit region
 */
#define BITMAP_FIRST_WORD_MASK(start) (~0UL << ((start) % BITS_PER_LONG))
#define BITMAP_LAST_WORD_MASK(nbits)  (((nbits) % BITS_PER_LONG) ? (1UL << ((nbits) % BITS_PER_LONG)) - 1 : ~0UL)

#define small_const_nbits(nbits)      (__builtin_constant_p(nbits) && (nbits) <= BITS_PER_LONG)

#define DECLARE_BITMAP(name, nbits)   uint64_t name[BITS_TO_LONGS(nbits)]
#define DEFINE_BITMAP(name)           extern uint64_t name[]

/**
 * @brief 估算位图占用的字节数
 *
 * @param[in] nbits 位图位数
 *
 * @return 按 uint64_t 字对齐后的字节数
 */

static inline uint64_t bitmap_estimate_size(int nbits)
{
    return (BITS_TO_LONGS(nbits) * sizeof(uint64_t));
}

/*
 * bitmap.c provides these functions:
 */
extern int      __bitmap_empty(const uint64_t *bitmap, int bits);
extern int      __bitmap_full(const uint64_t *bitmap, int bits);
extern int      __bitmap_equal(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern void     __bitmap_complement(uint64_t *dst, const uint64_t *src, int bits);
extern void     __bitmap_shift_right(uint64_t *dst, const uint64_t *src, int shift, int bits);
extern void     __bitmap_shift_left(uint64_t *dst, const uint64_t *src, int shift, int bits);
extern int      __bitmap_and(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern void     __bitmap_or(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern void     __bitmap_xor(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern int      __bitmap_andnot(uint64_t *dst, const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern int      __bitmap_intersects(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern int      __bitmap_subset(const uint64_t *bitmap1, const uint64_t *bitmap2, int bits);
extern uint32_t __bitmap_sw_hweight32(uint32_t w);
extern int      __bitmap_weight(const uint64_t *bitmap, int bits);
extern int      bitmap_find_free_region(uint64_t *bitmap, int bits, int order);
extern void     bitmap_release_region(uint64_t *bitmap, int pos, int order);
extern int      bitmap_allocate_region(uint64_t *bitmap, int pos, int order);

/**
 * @brief 测试指定比特位是否被置位
 *
 * @param[in] bmap 位图
 * @param[in] bit  位号
 *
 * @return 置位返回 TRUE，否则返回 FALSE
 *
 * @note 不做位号越界检查。属代码现状，本批仅登记不改。
 */
static inline bool bitmap_isset(uint64_t *bmap, int bit)
{
    return (bmap[BIT_WORD(bit)] & (0x1UL << BIT_WORD_OFFSET(bit))) ? TRUE : FALSE;
}

/**
 * @brief 置位指定比特位
 *
 * @param[in,out] bmap 位图
 * @param[in]     bit  位号
 *
 * @note 不做位号越界检查。属代码现状，本批仅登记不改。
 */

static inline void bitmap_setbit(uint64_t *bmap, uint64_t bit)
{
    bmap[BIT_WORD(bit)] |= (0x1UL << BIT_WORD_OFFSET(bit));
}

/**
 * @brief 清除指定比特位
 *
 * @param[in,out] bmap 位图
 * @param[in]     bit  位号
 *
 * @note 不做位号越界检查。属代码现状，本批仅登记不改。
 */

static inline void bitmap_clearbit(uint64_t *bmap, uint64_t bit)
{
    bmap[BIT_WORD(bit)] &= ~(0x1UL << BIT_WORD_OFFSET(bit));
}

/**
 * @brief 置位一段连续的比特位
 *
 * @param[in,out] bmap  位图
 * @param[in]     start 起始位号
 * @param[in]     len   连续置位的位数
 *
 * @details 逐位置位，语义等价于 [start, start + len)。
 *
 * @note 不校验 start + len 是否超出位图范围。属代码现状，本批仅登记不改。
 */

static inline void bitmap_set(uint64_t *bmap, int start, int len)
{
    int bit;

    for (bit = start; bit < (start + len); bit++) {
        bmap[BIT_WORD(bit)] |= (0x1UL << BIT_WORD_OFFSET(bit));
    }
}

/**
 * @brief 清除一段连续的比特位
 *
 * @param[in,out] bmap  位图
 * @param[in]     start 起始位号
 * @param[in]     len   连续清除的位数
 *
 * @details 逐位清除，语义等价于 [start, start + len)。
 *
 * @note 不校验 start + len 是否超出位图范围。属代码现状，本批仅登记不改。
 */

static inline void bitmap_clear(uint64_t *bmap, int start, int len)
{
    int bit;

    for (bit = start; bit < (start + len); bit++) {
        bmap[BIT_WORD(bit)] &= ~(0x1UL << BIT_WORD_OFFSET(bit));
    }
}

/**
 * @brief 把位图全部清零
 *
 * @param[out] dst   目标位图
 * @param[in]  nbits 位图位数
 *
 * @details 位数在单个字以内时直接写 0，否则按字整块 memset。
 */

static inline void bitmap_zero(uint64_t *dst, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = 0UL;
    } else {
        int len = BITS_TO_LONGS(nbits) * sizeof(uint64_t);
        memset(dst, 0, len);
    }
}

/**
 * @brief 把位图全部置一
 *
 * @param[out] dst   目标位图
 * @param[in]  nbits 位图位数
 *
 * @details 除最后一个字以外的字直接 memset 为 0xff，最后一个字用
 *          BITMAP_LAST_WORD_MASK 屏蔽掉超出 nbits 的位。
 *
 * @note nbits 为 0 时会写 dst[-1]（越界），调用者需保证 nbits >= 1。
 *       属代码现状，本批仅登记不改。
 */

static inline void bitmap_fill(uint64_t *dst, int nbits)
{
    size_t nlongs = BITS_TO_LONGS(nbits);

    if (!small_const_nbits(nbits)) {
        int len = (nlongs - 1) * sizeof(uint64_t);
        memset(dst, 0xff, len);
    }

    dst[nlongs - 1] = BITMAP_LAST_WORD_MASK(nbits);
}

/**
 * @brief 复制位图
 *
 * @param[out] dst   目标位图
 * @param[in]  src   源位图
 * @param[in]  nbits 位图位数
 */

static inline void bitmap_copy(uint64_t *dst, const uint64_t *src, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = *src;
    } else {
        int len = BITS_TO_LONGS(nbits) * sizeof(uint64_t);
        memcpy(dst, src, len);
    }
}

/**
 * @brief 两个位图按位与
 *
 * @param[out] dst   结果位图
 * @param[in]  src1  第一个源位图
 * @param[in]  src2  第二个源位图
 * @param[in]  nbits 位图位数
 *
 * @return 结果位图非空（存在置位）时返回非 0，全零返回 0
 */

static inline int bitmap_and(uint64_t *dst, const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        return (*dst = *src1 & *src2) != 0;
    }

    return __bitmap_and(dst, src1, src2, nbits);
}

/**
 * @brief 两个位图按位或
 *
 * @param[out] dst   结果位图
 * @param[in]  src1  第一个源位图
 * @param[in]  src2  第二个源位图
 * @param[in]  nbits 位图位数
 */

static inline void bitmap_or(uint64_t *dst, const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = *src1 | *src2;
    } else {
        __bitmap_or(dst, src1, src2, nbits);
    }
}

/**
 * @brief 两个位图按位异或
 *
 * @param[out] dst   结果位图
 * @param[in]  src1  第一个源位图
 * @param[in]  src2  第二个源位图
 * @param[in]  nbits 位图位数
 */

static inline void bitmap_xor(uint64_t *dst, const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = *src1 ^ *src2;
    } else {
        __bitmap_xor(dst, src1, src2, nbits);
    }
}

/**
 * @brief 计算 dst = src1 & ~src2
 *
 * @param[out] dst   结果位图
 * @param[in]  src1  第一个源位图
 * @param[in]  src2  第二个源位图（取反后参与运算）
 * @param[in]  nbits 位图位数
 *
 * @return 结果位图非空时返回非 0，全零返回 0
 */

static inline int bitmap_andnot(uint64_t *dst, const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        return (*dst = *src1 & ~(*src2)) != 0;
    }

    return __bitmap_andnot(dst, src1, src2, nbits);
}

/**
 * @brief 位图按位取反
 *
 * @param[out] dst   结果位图
 * @param[in]  src   源位图
 * @param[in]  nbits 位图位数
 *
 * @details 单字路径会用 BITMAP_LAST_WORD_MASK 屏蔽超出 nbits 的位。
 */

static inline void bitmap_complement(uint64_t *dst, const uint64_t *src, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = ~(*src) & BITMAP_LAST_WORD_MASK(nbits);
    } else {
        __bitmap_complement(dst, src, nbits);
    }
}

/**
 * @brief 判断两个位图是否相同
 *
 * @param[in] src1  第一个位图
 * @param[in] src2  第二个位图
 * @param[in] nbits 位图位数
 *
 * @return 相同返回 1，不同返回 0
 */

static inline int bitmap_equal(const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        return !((*src1 ^ *src2) & BITMAP_LAST_WORD_MASK(nbits));
    } else {
        return __bitmap_equal(src1, src2, nbits);
    }
}

/**
 * @brief 判断两个位图是否有交集
 *
 * @param[in] src1  第一个位图
 * @param[in] src2  第二个位图
 * @param[in] nbits 位图位数
 *
 * @return 存在同时置位的位返回非 0，否则返回 0
 */

static inline int bitmap_intersects(const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        return ((*src1 & *src2) & BITMAP_LAST_WORD_MASK(nbits)) != 0;
    } else {
        return __bitmap_intersects(src1, src2, nbits);
    }
}

/**
 * @brief 判断 src1 是否为 src2 的子集
 *
 * @param[in] src1  待检查的位图
 * @param[in] src2  参照位图
 * @param[in] nbits 位图位数
 *
 * @return src1 中所有置位的位在 src2 中也都置位时返回非 0，否则返回 0
 *
 * @details 实现为 src1 & ~src2 == 0。
 */

static inline int bitmap_subset(const uint64_t *src1, const uint64_t *src2, int nbits)
{
    if (small_const_nbits(nbits)) {
        return !((*src1 & ~(*src2)) & BITMAP_LAST_WORD_MASK(nbits));
    } else {
        return __bitmap_subset(src1, src2, nbits);
    }
}

/**
 * @brief 判断位图是否为空（全部为 0）
 *
 * @param[in] src   位图
 * @param[in] nbits 位图位数
 *
 * @return 全为 0 返回非 0，否则返回 0
 */

static inline int bitmap_empty(const uint64_t *src, int nbits)
{
    if (small_const_nbits(nbits)) {
        return !(*src & BITMAP_LAST_WORD_MASK(nbits));
    } else {
        return __bitmap_empty(src, nbits);
    }
}

/**
 * @brief 判断位图是否已满（全部为 1）
 *
 * @param[in] src   位图
 * @param[in] nbits 位图位数
 *
 * @return 有效位全为 1 返回非 0，否则返回 0
 */

static inline int bitmap_full(const uint64_t *src, int nbits)
{
    if (small_const_nbits(nbits)) {
        return !(~(*src) & BITMAP_LAST_WORD_MASK(nbits));
    } else {
        return __bitmap_full(src, nbits);
    }
}

/**
 * @brief 统计位图中置位的比特数（汉明重量）
 *
 * @param[in] src   位图
 * @param[in] nbits 位图位数
 *
 * @return 置位的位数
 *
 * @note 单字快捷路径调用 __bitmap_sw_hweight32，只统计低 32 位；
 *       ARCH_BITS_PER_LONG 为 64 时高 32 位会被丢弃。属代码现状，本批仅登记不改。
 */

static inline int bitmap_weight(const uint64_t *src, int nbits)
{
    if (small_const_nbits(nbits)) {
        return __bitmap_sw_hweight32(*src & BITMAP_LAST_WORD_MASK(nbits));
    }

    return __bitmap_weight(src, nbits);
}

/**
 * @brief 位图整体右移
 *
 * @param[out] dst   结果位图
 * @param[in]  src   源位图
 * @param[in]  n     右移位数
 * @param[in]  nbits 位图位数
 */

static inline void bitmap_shift_right(uint64_t *dst, const uint64_t *src, int n, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = *src >> n;
    } else {
        __bitmap_shift_right(dst, src, n, nbits);
    }
}

/**
 * @brief 位图整体左移
 *
 * @param[out] dst   结果位图
 * @param[in]  src   源位图
 * @param[in]  n     左移位数
 * @param[in]  nbits 位图位数
 *
 * @details 单字路径会用 BITMAP_LAST_WORD_MASK 丢弃移出 nbits 的位。
 */

static inline void bitmap_shift_left(uint64_t *dst, const uint64_t *src, int n, int nbits)
{
    if (small_const_nbits(nbits)) {
        *dst = (*src << n) & BITMAP_LAST_WORD_MASK(nbits);
    } else {
        __bitmap_shift_left(dst, src, n, nbits);
    }
}

#endif /* __BITMAP_H__ */
