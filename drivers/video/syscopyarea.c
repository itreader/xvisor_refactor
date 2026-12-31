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
 * @file syscopyarea.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic copyarea (sys-to-sys)
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/syscopyarea.c
 *
 *  Generic Bit Block Transfer for frame buffers located in system RAM with
 *  packed pixels of any depth.
 *
 *  Based almost entirely from cfbcopyarea.c (which is based almost entirely
 *  on Geert Uytterhoeven's copyarea routine)
 *
 *      Copyright (C)  2007 Antonino Daplas <adaplas@pol.net>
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

/**
 * @brief 正向逐字按位拷贝系统内存中的一段像素数据
 *
 * @details 与 @c cfbcopyarea.c 中的同名函数算法一致，区别在于源数据位于
 *          普通系统内存（可直接解引用），因此无需 @c FB_READL 一类的
 *          帧缓冲访问宏。复制以机器字 @p bits 为单位，只改写目标字中
 *          由掩码选中的位。根据源、目标对齐是否相同选择不同的处理路径；
 *          对齐不同时用相邻两字移位拼接，并保证重叠区域（目标在前）不会
 *          读到已被覆盖的数据。
 *
 * @param[in] p 帧缓冲信息，用于获取像素序相关的移位/掩码规则
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 目标区域在 @p dst 首字内的起始位偏移
 * @param[in] src 源区域所在的字对齐基址（只读）
 * @param[in] src_idx 源区域在 @p src 首字内的起始位偏移
 * @param[in] bits 机器字长度（位），通常为 @c BITS_PER_LONG
 * @param[in] n 需要拷贝的位数
 *
 * @return 无
 */

static void bitcpy(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, const uint64_t *src, int src_idx, int bits, unsigned n)
{
    uint64_t  first, last;
    int const shift = dst_idx - src_idx;
    int       left, right;

    first = FB_SHIFT_HIGH(p, ~0UL, dst_idx);
    last  = ~(FB_SHIFT_HIGH(p, ~0UL, umod32(dst_idx + n, bits)));

    if (!shift) {
        /* Same alignment for source and dest */
        if (dst_idx + n <= bits) {
            /* Single word */
            if (last) {
                first &= last;
            }

            *dst = comp(*src, *dst, first);
        } else {
            /* Multiple destination words */
            /* Leading bits */
            if (first != ~0UL) {
                *dst = comp(*src, *dst, first);
                dst++;
                src++;
                n -= bits - dst_idx;
            }

            /* Main chunk */
            n = udiv32(n, bits);

            while (n >= 8) {
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                *dst++ = *src++;
                n -= 8;
            }

            while (n--) {
                *dst++ = *src++;
            }

            /* Trailing bits */
            if (last) {
                *dst = comp(*src, *dst, last);
            }
        }
    } else {
        uint64_t d0, d1;
        int      m;

        /* Different alignment for source and dest */
        right = shift & (bits - 1);
        left  = -shift & (bits - 1);

        if (dst_idx + n <= bits) {
            /* Single destination word */
            if (last) {
                first &= last;
            }

            if (shift > 0) {
                /* Single source word */
                *dst = comp(*src >> right, *dst, first);
            } else if (src_idx + n <= bits) {
                /* Single source word */
                *dst = comp(*src << left, *dst, first);
            } else {
                /* 2 source words */
                d0   = *src++;
                d1   = *src;
                *dst = comp(d0 << left | d1 >> right, *dst, first);
            }
        } else {
            /* Multiple destination words */
            /** We must always remember the last value read,
                because in case SRC and DST overlap bitwise (e.g.
                when moving just one pixel in 1bpp), we always
                collect one full long for DST and that might
                overlap with the current long from SRC. We store
                this value in 'd0'. */
            d0 = *src++;

            /* Leading bits */
            if (shift > 0) {
                /* Single source word */
                *dst = comp(d0 >> right, *dst, first);
                dst++;
                n -= bits - dst_idx;
            } else {
                /* 2 source words */
                d1   = *src++;
                *dst = comp(d0 << left | *dst >> right, *dst, first);
                d0   = d1;
                dst++;
                n -= bits - dst_idx;
            }

            /* Main chunk */
            m = umod32(n, bits);
            n = udiv32(n, bits);

            while (n >= 4) {
                d1     = *src++;
                *dst++ = d0 << left | d1 >> right;
                d0     = d1;
                d1     = *src++;
                *dst++ = d0 << left | d1 >> right;
                d0     = d1;
                d1     = *src++;
                *dst++ = d0 << left | d1 >> right;
                d0     = d1;
                d1     = *src++;
                *dst++ = d0 << left | d1 >> right;
                d0     = d1;
                n -= 4;
            }

            while (n--) {
                d1     = *src++;
                *dst++ = d0 << left | d1 >> right;
                d0     = d1;
            }

            /* Trailing bits */
            if (last) {
                if (m <= right) {
                    /* Single source word */
                    *dst = comp(d0 << left, *dst, last);
                } else {
                    /* 2 source words */
                    d1   = *src;
                    *dst = comp(d0 << left | d1 >> right, *dst, last);
                }
            }
        }
    }
}

/**
 * @brief 反向逐字按位拷贝系统内存中的一段像素数据
 *
 * @details 与 @c bitcpy 语义相同，但从区间末端向起始端写回，用于源与
 *          目标重叠且目标位于源之后的情形。函数先按第 (n-1) 位定位末字
 *          并重新计算两个位偏移，再以字为单位逆序拼装、逆序写回。
 *
 * @param[in] p 帧缓冲信息，用于获取像素序相关的移位/掩码规则
 * @param[in,out] dst 目标区域末字所在的字对齐基址
 * @param[in] dst_idx 目标区域末位在对应字内的位偏移
 * @param[in] src 源区域末字所在的字对齐基址（只读）
 * @param[in] src_idx 源区域末位在对应字内的位偏移
 * @param[in] bits 机器字长度（位），通常为 @c BITS_PER_LONG
 * @param[in] n 需要拷贝的位数，必须大于 0
 *
 * @return 无
 */

static void bitcpy_rev(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, const uint64_t *src, int src_idx, int bits, unsigned n)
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

    first = FB_SHIFT_LOW(p, ~0UL, bits - 1 - dst_idx);
    last  = ~(FB_SHIFT_LOW(p, ~0UL, bits - 1 - umod32((dst_idx - n), bits)));

    if (!shift) {
        /* Same alignment for source and dest */
        if ((uint64_t)dst_idx + 1 >= n) {
            /* Single word */
            if (last) {
                first &= last;
            }

            *dst = comp(*src, *dst, first);
        } else {
            /* Multiple destination words */

            /* Leading bits */
            if (first != ~0UL) {
                *dst = comp(*src, *dst, first);
                dst--;
                src--;
                n -= dst_idx + 1;
            }

            /* Main chunk */
            n = udiv32(n, bits);

            while (n >= 8) {
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                *dst-- = *src--;
                n -= 8;
            }

            while (n--) {
                *dst-- = *src--;
            }

            /* Trailing bits */
            if (last) {
                *dst = comp(*src, *dst, last);
            }
        }
    } else {
        /* Different alignment for source and dest */

        int const left  = -shift & (bits - 1);
        int const right = shift & (bits - 1);

        if ((uint64_t)dst_idx + 1 >= n) {
            /* Single destination word */
            if (last) {
                first &= last;
            }

            if (shift < 0) {
                /* Single source word */
                *dst = comp(*src << left, *dst, first);
            } else if (1 + (uint64_t)src_idx >= n) {
                /* Single source word */
                *dst = comp(*src >> right, *dst, first);
            } else {
                /* 2 source words */
                *dst = comp(*src >> right | *(src - 1) << left, *dst, first);
            }
        } else {
            /* Multiple destination words */
            /** We must always remember the last value read,
                because in case SRC and DST overlap bitwise (e.g.
                when moving just one pixel in 1bpp), we always
                collect one full long for DST and that might
                overlap with the current long from SRC. We store
                this value in 'd0'. */
            uint64_t d0, d1;
            int      m;

            d0 = *src--;

            /* Leading bits */
            if (shift < 0) {
                /* Single source word */
                *dst = comp(d0 << left, *dst, first);
            } else {
                /* 2 source words */
                d1   = *src--;
                *dst = comp(d0 >> right | d1 << left, *dst, first);
                d0   = d1;
            }

            dst--;
            n -= dst_idx + 1;

            /* Main chunk */
            m = umod32(n, bits);
            n = udiv32(n, bits);

            while (n >= 4) {
                d1     = *src--;
                *dst-- = d0 >> right | d1 << left;
                d0     = d1;
                d1     = *src--;
                *dst-- = d0 >> right | d1 << left;
                d0     = d1;
                d1     = *src--;
                *dst-- = d0 >> right | d1 << left;
                d0     = d1;
                d1     = *src--;
                *dst-- = d0 >> right | d1 << left;
                d0     = d1;
                n -= 4;
            }

            while (n--) {
                d1     = *src--;
                *dst-- = d0 >> right | d1 << left;
                d0     = d1;
            }

            /* Trailing bits */
            if (last) {
                if (m <= left) {
                    /* Single source word */
                    *dst = comp(d0 >> right, *dst, last);
                } else {
                    /* 2 source words */
                    d1   = *src;
                    *dst = comp(d0 >> right | d1 << left, *dst, last);
                }
            }
        }
    }
}

/**
 * @brief 在系统内存型帧缓冲中复制一块矩形像素区域
 *
 * @details 按行把 @p area 描述的源矩形复制到目标矩形。目标行号大于源
 *          行号，或同行且目标列更靠右时按行逆序使用 @c bitcpy_rev，
 *          以规避重叠覆盖；否则正序使用 @c bitcpy。帧缓冲状态非
 *          RUNNING 时不做任何事；每行搬运前会调用驱动可选的
 *          @c fb_sync 回调。
 *
 * @param[in] p 目标帧缓冲信息，要求 @c screen_base、@c fix.line_length、
 *              @c var.bits_per_pixel 与 @c fbops 均已初始化
 * @param[in] area 复制区域描述，坐标与宽高均以像素为单位
 *
 * @return 无
 */

void sys_copyarea(struct frame_buffer_info *p, const struct frame_buffer_copyarea *area)
{
    uint32_t       dx = area->dx, dy = area->dy, sx = area->sx, sy = area->sy;
    uint32_t       height = area->height, width = area->width;
    uint64_t const bits_per_line = p->fix.line_length * 8u;
    uint64_t      *dst = NULL, *src = NULL;
    int            bits = BITS_PER_LONG, bytes = bits >> 3;
    int            dst_idx = 0, src_idx = 0, rev_copy = 0;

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

    /* split the base of the framebuffer into a long-aligned address and
       the index of the first bit */
    dst = src = (uint64_t *)((uint64_t)p->screen_base & ~(bytes - 1));
    dst_idx = src_idx = 8 * ((uint64_t)p->screen_base & (bytes - 1));
    /* add offset of source and target area */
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
            bitcpy_rev(p, dst, dst_idx, src, src_idx, bits, width * p->var.bits_per_pixel);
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
            bitcpy(p, dst, dst_idx, src, src_idx, bits, width * p->var.bits_per_pixel);
            dst_idx += bits_per_line;
            src_idx += bits_per_line;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(sys_copyarea);
