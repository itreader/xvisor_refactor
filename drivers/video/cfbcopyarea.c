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
 * @file cfbcopyarea.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic software accelerated copyarea
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/cfbcopyarea.c
 *
 *  Generic function for frame buffer with packed pixels of any depth.
 *
 *      Copyright (C)  1999-2005 James Simmons <jsimmons@www.infradead.org>
 *
 * NOTES:
 *
 *  This is for cfb packed pixels. Iplan and such are incorporated in the
 *  drivers that need them.
 *
 *  FIXME
 *
 *  Also need to add code to deal with cards endians that are different than
 *  the native cpu endians. I also need to deal with MSB position in the word.
 *
 *  The two functions or copying forward and backward could be split up like
 *  the ones for filling, i.e. in aligned and unaligned versions. This would
 *  help moving some redundant computations and branches out of the loop, too.
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <libs/bitops.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include "fb_draw.h"

#if BITS_PER_LONG == 32
#define FB_WRITEL fb_writel
#define FB_READL  fb_readl
#else
#define FB_WRITEL fb_writeq
#define FB_READL  fb_readq
#endif

/**
 * @brief 正向逐字按位拷贝一段像素数据
 *
 * @details 以机器字长 @p bits 为单位，把源区域从位偏移 @p src_idx 开始、
 *          共 @p n 位的数据复制到目标区域位偏移 @p dst_idx 处，仅覆盖
 *          目标位的掩码范围，不破坏字内其它像素。实现按源/目标是否同
 *          对齐分为四条路径：同对齐单字、同对齐多字、异对齐单字、异
 *          异对齐多字；异对齐时通过相邻两字的移位拼接重建目标字，并在
 *          未提供硬件同步时用读-改-写写回。@p p 仅用于查询大小端及像素
 *          反序相关的移位掩码。调用者需保证源与目标不构成“目标在后”的
 *          重叠（该情形由 bitcpy_rev 处理）。
 *
 * @param[in] p 帧缓冲信息，用于获取像素序相关的移位/掩码规则
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 目标区域在 @p dst 首字内的起始位偏移
 * @param[in] src 源区域所在的字对齐基址
 * @param[in] src_idx 源区域在 @p src 首字内的起始位偏移
 * @param[in] bits 机器字长度（位），通常为 @c BITS_PER_LONG
 * @param[in] n 需要拷贝的位数
 * @param[in] bswapmask 字节内像素反序掩码，由 @c fb_compute_bswapmask 得到
 *
 * @return 无
 */

static void bitcpy(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t *src, int src_idx, int bits, unsigned n, uint32_t bswapmask)
{
    uint64_t  first, last;
    int const shift = dst_idx - src_idx;
    int       left, right;

    first = fb_shifted_pixels_mask_long(p, dst_idx, bswapmask);
    last  = ~fb_shifted_pixels_mask_long(p, umod32(dst_idx + n, bits), bswapmask);

    if (!shift) {
        // Same alignment for source and dest

        if (dst_idx + n <= bits) {
            // Single word
            if (last) {
                first &= last;
            }

            FB_WRITEL(comp(FB_READL(src), FB_READL(dst), first), dst);
        } else {
            // Multiple destination words

            // Leading bits
            if (first != ~0UL) {
                FB_WRITEL(comp(FB_READL(src), FB_READL(dst), first), dst);
                dst++;
                src++;
                n -= bits - dst_idx;
            }

            // Main chunk
            n = udiv32(n, bits);

            while (n >= 8) {
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                FB_WRITEL(FB_READL(src++), dst++);
                n -= 8;
            }

            while (n--) {
                FB_WRITEL(FB_READL(src++), dst++);
            }

            // Trailing bits
            if (last) {
                FB_WRITEL(comp(FB_READL(src), FB_READL(dst), last), dst);
            }
        }
    } else {
        /* Different alignment for source and dest */
        uint64_t d0, d1;
        int      m;

        right = shift & (bits - 1);
        left  = -shift & (bits - 1);
        bswapmask &= shift;

        if (dst_idx + n <= bits) {
            // Single destination word
            if (last) {
                first &= last;
            }

            d0 = FB_READL(src);
            d0 = fb_rev_pixels_in_long(d0, bswapmask);

            if (shift > 0) {
                // Single source word
                d0 >>= right;
            } else if (src_idx + n <= bits) {
                // Single source word
                d0 <<= left;
            } else {
                // 2 source words
                d1 = FB_READL(src + 1);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);
                d0 = d0 << left | d1 >> right;
            }

            d0 = fb_rev_pixels_in_long(d0, bswapmask);
            FB_WRITEL(comp(d0, FB_READL(dst), first), dst);
        } else {
            // Multiple destination words
            /** We must always remember the last value read, because in case
            SRC and DST overlap bitwise (e.g. when moving just one pixel in
            1bpp), we always collect one full long for DST and that might
            overlap with the current long from SRC. We store this value in
            'd0'. */
            d0 = FB_READL(src++);
            d0 = fb_rev_pixels_in_long(d0, bswapmask);

            // Leading bits
            if (shift > 0) {
                // Single source word
                d1 = d0;
                d0 >>= right;
                dst++;
                n -= bits - dst_idx;
            } else {
                // 2 source words
                d1 = FB_READL(src++);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);

                d0 = d0 << left | d1 >> right;
                dst++;
                n -= bits - dst_idx;
            }

            d0 = fb_rev_pixels_in_long(d0, bswapmask);
            FB_WRITEL(comp(d0, FB_READL(dst), first), dst);
            d0 = d1;

            // Main chunk
            m  = umod32(n, bits);
            n  = udiv32(n, bits);

            while ((n >= 4) && !bswapmask) {
                d1 = FB_READL(src++);
                FB_WRITEL(d0 << left | d1 >> right, dst++);
                d0 = d1;
                d1 = FB_READL(src++);
                FB_WRITEL(d0 << left | d1 >> right, dst++);
                d0 = d1;
                d1 = FB_READL(src++);
                FB_WRITEL(d0 << left | d1 >> right, dst++);
                d0 = d1;
                d1 = FB_READL(src++);
                FB_WRITEL(d0 << left | d1 >> right, dst++);
                d0 = d1;
                n -= 4;
            }

            while (n--) {
                d1 = FB_READL(src++);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);
                d0 = d0 << left | d1 >> right;
                d0 = fb_rev_pixels_in_long(d0, bswapmask);
                FB_WRITEL(d0, dst++);
                d0 = d1;
            }

            // Trailing bits
            if (last) {
                if (m <= right) {
                    // Single source word
                    d0 <<= left;
                } else {
                    // 2 source words
                    d1 = FB_READL(src);
                    d1 = fb_rev_pixels_in_long(d1, bswapmask);
                    d0 = d0 << left | d1 >> right;
                }

                d0 = fb_rev_pixels_in_long(d0, bswapmask);
                FB_WRITEL(comp(d0, FB_READL(dst), last), dst);
            }
        }
    }
}

/**
 * @brief 反向（从高位端向低位端）逐字按位拷贝一段像素数据
 *
 * @details 语义与 @c bitcpy 相同，但先把指针推进到区间末字并从后向前
 *          写回，用于目标区域与源区域重叠且目标位于源之后（右移或下移）
 *          的场景，避免尚未读取的源数据被提前覆盖。函数开头先把 @p dst
 *          与 @p src 推进到第 (n-1) 位所在字，并据此重算两个位偏移。
 *
 * @param[in] p 帧缓冲信息，用于获取像素序相关的移位/掩码规则
 * @param[in,out] dst 目标区域末字所在的字对齐基址
 * @param[in] dst_idx 目标区域末位在对应字内的位偏移
 * @param[in] src 源区域末字所在的字对齐基址
 * @param[in] src_idx 源区域末位在对应字内的位偏移
 * @param[in] bits 机器字长度（位），通常为 @c BITS_PER_LONG
 * @param[in] n 需要拷贝的位数，必须大于 0
 * @param[in] bswapmask 字节内像素反序掩码，由 @c fb_compute_bswapmask 得到
 *
 * @return 无
 */

static void bitcpy_rev(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t *src, int src_idx, int bits, unsigned n, uint32_t bswapmask)
{
    uint64_t first, last;
    int      shift;

    dst += udiv32((n - 1), bits);
    src += udiv32((n - 1), bits);

    if (umod32((n - 1), bits)) {
        dst_idx += umod32((n - 1), bits);
        dst += dst_idx >> (ffs(bits) - 1);
        dst_idx &= bits - 1;
        src_idx += umod32((n - 1), bits);
        src += src_idx >> (ffs(bits) - 1);
        src_idx &= bits - 1;
    }

    shift = dst_idx - src_idx;

    first = fb_shifted_pixels_mask_long(p, bits - 1 - dst_idx, bswapmask);
    last  = ~fb_shifted_pixels_mask_long(p, bits - 1 - umod32((dst_idx - n), bits), bswapmask);

    if (!shift) {
        // Same alignment for source and dest

        if ((uint64_t)dst_idx + 1 >= n) {
            // Single word
            if (last) {
                first &= last;
            }

            FB_WRITEL(comp(FB_READL(src), FB_READL(dst), first), dst);
        } else {
            // Multiple destination words

            // Leading bits
            if (first != ~0UL) {
                FB_WRITEL(comp(FB_READL(src), FB_READL(dst), first), dst);
                dst--;
                src--;
                n -= dst_idx + 1;
            }

            // Main chunk
            n = udiv32(n, bits);

            while (n >= 8) {
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                FB_WRITEL(FB_READL(src--), dst--);
                n -= 8;
            }

            while (n--) {
                FB_WRITEL(FB_READL(src--), dst--);
            }

            // Trailing bits
            if (last) {
                FB_WRITEL(comp(FB_READL(src), FB_READL(dst), last), dst);
            }
        }
    } else {
        // Different alignment for source and dest
        uint64_t d0, d1;
        int      m;

        int const left  = -shift & (bits - 1);
        int const right = shift & (bits - 1);
        bswapmask &= shift;

        if ((uint64_t)dst_idx + 1 >= n) {
            // Single destination word
            if (last) {
                first &= last;
            }

            d0 = FB_READL(src);

            if (shift < 0) {
                // Single source word
                d0 <<= left;
            } else if (1 + (uint64_t)src_idx >= n) {
                // Single source word
                d0 >>= right;
            } else {
                // 2 source words
                d1 = FB_READL(src - 1);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);
                d0 = d0 >> right | d1 << left;
            }

            d0 = fb_rev_pixels_in_long(d0, bswapmask);
            FB_WRITEL(comp(d0, FB_READL(dst), first), dst);
        } else {
            // Multiple destination words
            /** We must always remember the last value read, because in case
            SRC and DST overlap bitwise (e.g. when moving just one pixel in
            1bpp), we always collect one full long for DST and that might
            overlap with the current long from SRC. We store this value in
            'd0'. */

            d0 = FB_READL(src--);
            d0 = fb_rev_pixels_in_long(d0, bswapmask);

            // Leading bits
            if (shift < 0) {
                // Single source word
                d1 = d0;
                d0 <<= left;
            } else {
                // 2 source words
                d1 = FB_READL(src--);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);
                d0 = d0 >> right | d1 << left;
            }

            d0 = fb_rev_pixels_in_long(d0, bswapmask);
            FB_WRITEL(comp(d0, FB_READL(dst), first), dst);
            d0 = d1;
            dst--;
            n -= dst_idx + 1;

            // Main chunk
            m = umod32(n, bits);
            n = udiv32(n, bits);

            while ((n >= 4) && !bswapmask) {
                d1 = FB_READL(src--);
                FB_WRITEL(d0 >> right | d1 << left, dst--);
                d0 = d1;
                d1 = FB_READL(src--);
                FB_WRITEL(d0 >> right | d1 << left, dst--);
                d0 = d1;
                d1 = FB_READL(src--);
                FB_WRITEL(d0 >> right | d1 << left, dst--);
                d0 = d1;
                d1 = FB_READL(src--);
                FB_WRITEL(d0 >> right | d1 << left, dst--);
                d0 = d1;
                n -= 4;
            }

            while (n--) {
                d1 = FB_READL(src--);
                d1 = fb_rev_pixels_in_long(d1, bswapmask);
                d0 = d0 >> right | d1 << left;
                d0 = fb_rev_pixels_in_long(d0, bswapmask);
                FB_WRITEL(d0, dst--);
                d0 = d1;
            }

            // Trailing bits
            if (last) {
                if (m <= left) {
                    // Single source word
                    d0 >>= right;
                } else {
                    // 2 source words
                    d1 = FB_READL(src);
                    d1 = fb_rev_pixels_in_long(d1, bswapmask);
                    d0 = d0 >> right | d1 << left;
                }

                d0 = fb_rev_pixels_in_long(d0, bswapmask);
                FB_WRITEL(comp(d0, FB_READL(dst), last), dst);
            }
        }
    }
}

/**
 * @brief 在帧缓冲中把一块矩形像素区域复制到另一位置
 *
 * @details 逐行把 @p area 指定的源矩形（@c sx/@c sy 起，宽 @c width、
 *          高 @c height）复制到目标位置（@c dx/@c dy）。若目标行号更大，
 *          或同一行而目标列更靠右，则按行逆序调用 @c bitcpy_rev 处理，
 *          否则按行正序调用 @c bitcpy。帧缓冲状态不是 RUNNING 时直接返回。
 *          每行开始前把像素坐标换算成“字基址 + 字内位偏移”，并在真正
 *          搬运前调用驱动可选的 @c fb_sync 回调冲刷未决写入。
 *
 * @param[in] p 目标帧缓冲信息，要求 @c screen_base、@c fix.line_length、
 *              @c var.bits_per_pixel 与 @c fbops 均已初始化
 * @param[in] area 复制区域描述，坐标以像素为单位且含宽高
 *
 * @return 无
 */

void cframe_buffer_copyarea(struct frame_buffer_info *p, const struct frame_buffer_copyarea *area)
{
    uint32_t       dx = area->dx, dy = area->dy, sx = area->sx, sy = area->sy;
    uint32_t       height = area->height, width = area->width;
    uint64_t const bits_per_line = p->fix.line_length * 8u;
    uint64_t      *dst = NULL, *src = NULL;
    int            bits = BITS_PER_LONG, bytes = bits >> 3;
    int            dst_idx = 0, src_idx = 0, rev_copy = 0;
    uint32_t       bswapmask = fb_compute_bswapmask(p);

    if (p->state != FBINFO_STATE_RUNNING) {
        return;
    }

    /* if the beginning of the target area might overlap with the end of
    the source area, be have to copy the area reverse. */
    if ((dy == sy && dx > sx) || (dy > sy)) {
        dy += height;
        sy += height;
        rev_copy = 1;
    }

    // split the base of the framebuffer into a long-aligned address and the
    // index of the first bit
    dst = src = (uint64_t *)((uint64_t)p->screen_base & ~(bytes - 1));
    dst_idx = src_idx = 8 * ((uint64_t)p->screen_base & (bytes - 1));
    // add offset of source and target area
    dst_idx += dy * bits_per_line + dx * p->var.bits_per_pixel;
    src_idx += sy * bits_per_line + sx * p->var.bits_per_pixel;

    if (p->fbops->fb_sync) {
        p->fbops->fb_sync(p);
    }

    if (rev_copy) {
        while (height--) {
            dst_idx -= bits_per_line;
            src_idx -= bits_per_line;
            dst += dst_idx >> (ffs(bits) - 1);
            dst_idx &= (bytes - 1);
            src += src_idx >> (ffs(bits) - 1);
            src_idx &= (bytes - 1);
            bitcpy_rev(p, dst, dst_idx, src, src_idx, bits, width * p->var.bits_per_pixel, bswapmask);
        }
    } else {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (height--) {
            dst += dst_idx >> (ffs(bits) - 1);
            dst_idx &= (bytes - 1);
            src += src_idx >> (ffs(bits) - 1);
            src_idx &= (bytes - 1);
            bitcpy(p, dst, dst_idx, src, src_idx, bits, width * p->var.bits_per_pixel, bswapmask);
            dst_idx += bits_per_line;
            src_idx += bits_per_line;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(cframe_buffer_copyarea);
