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
 * @file cfbfillrect.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic software accelerated fill rectangle
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/cfbfillrect.c
 *
 *  Generic fillrect for frame buffers with packed pixels of any depth.
 *
 *      Copyright (C)  2000 James Simmons (jsimmons@linux-fbdev.org)
 *
 * NOTES:
 *
 *  Also need to add code to deal with cards endians that are different than
 *  the native cpu endians. I also need to deal with MSB position in the word.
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
 * @brief 以重复模式对齐填充一段连续像素位
 *
 * @details 从 @p dst 首字的位偏移 @p dst_idx 开始，用整字模式 @p pat
 *          覆盖共 @p n 位。首字与末字通过 @c fb_shifted_pixels_mask_long
 *          生成掩码做读-改-写，中间的完整字直接写入，因此不会破坏区间
 *          之外的相邻像素。@p p 仅用于取得像素序相关的掩码规则，@p bits
 *          为字长（通常 @c BITS_PER_LONG）。@p n 为 0 时立即返回。
 *
 * @param[in] p 帧缓冲信息，用于像素序掩码计算
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 起始位偏移（位于 @p dst 首字内）
 * @param[in] pat 已按当前像素格式展开的整字填充模式
 * @param[in] n 需要填充的位数
 * @param[in] bits 机器字长度（位）
 * @param[in] bswapmask 字节内像素反序掩码
 *
 * @return 无
 */

static void bitfill_aligned(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, unsigned n, int bits, uint32_t bswapmask)
{
    uint64_t first, last;

    if (!n) {
        return;
    }

    first = fb_shifted_pixels_mask_long(p, dst_idx, bswapmask);
    last  = ~fb_shifted_pixels_mask_long(p, umod32(dst_idx + n, bits), bswapmask);

    if (dst_idx + n <= bits) {
        // Single word
        if (last) {
            first &= last;
        }

        FB_WRITEL(comp(pat, FB_READL(dst), first), dst);
    } else {
        // Multiple destination words

        // Leading bits
        if (first != ~0UL) {
            FB_WRITEL(comp(pat, FB_READL(dst), first), dst);
            dst++;
            n -= bits - dst_idx;
        }

        // Main chunk
        n = udiv32(n, bits);

        while (n >= 8) {
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            FB_WRITEL(pat, dst++);
            n -= 8;
        }

        while (n--) {
            FB_WRITEL(pat, dst++);
        }

        // Trailing bits
        if (last) {
            FB_WRITEL(comp(pat, FB_READL(dst), last), dst);
        }
    }
}

/**
 * @brief 以重复模式非对齐填充一段连续像素位
 *
 * @details 适用于每字无法容纳整数个像素（@c BITS_PER_LONG % bpp != 0）
 *          的格式。先用掩码改写首个不完整字，随后每写一个字就把模式
 *          循环移位 @c pat << left | pat >> right，使像素边界跟随字边界
 *          移动；末字同样用掩码读-改-写。@p n 为 0 时立即返回。
 *
 * @param[in] p 帧缓冲信息，用于像素序掩码计算
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 起始位偏移（位于 @p dst 首字内）
 * @param[in] pat 已旋转到起始位置的整字填充模式
 * @param[in] left 写入下一个字时的左移位数
 * @param[in] right 写入下一个字时的右移位数
 * @param[in] n 需要填充的位数
 * @param[in] bits 机器字长度（位）
 *
 * @return 无
 */

static void bitfill_unaligned(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, int left, int right, unsigned n, int bits)
{
    uint64_t first, last;

    if (!n) {
        return;
    }

    first = FB_SHIFT_HIGH(p, ~0UL, dst_idx);
    last  = ~(FB_SHIFT_HIGH(p, ~0UL, umod32(dst_idx + n, bits)));

    if (dst_idx + n <= bits) {
        // Single word
        if (last) {
            first &= last;
        }

        FB_WRITEL(comp(pat, FB_READL(dst), first), dst);
    } else {
        // Multiple destination words
        // Leading bits
        if (first) {
            FB_WRITEL(comp(pat, FB_READL(dst), first), dst);
            dst++;
            pat = pat << left | pat >> right;
            n -= bits - dst_idx;
        }

        // Main chunk
        n = udiv32(n, bits);

        while (n >= 4) {
            FB_WRITEL(pat, dst++);
            pat = pat << left | pat >> right;
            FB_WRITEL(pat, dst++);
            pat = pat << left | pat >> right;
            FB_WRITEL(pat, dst++);
            pat = pat << left | pat >> right;
            FB_WRITEL(pat, dst++);
            pat = pat << left | pat >> right;
            n -= 4;
        }

        while (n--) {
            FB_WRITEL(pat, dst++);
            pat = pat << left | pat >> right;
        }

        // Trailing bits
        if (last) {
            FB_WRITEL(comp(pat, FB_READL(dst), last), dst);
        }
    }
}

/**
 * @brief 以重复模式对齐异或（反色）填充一段连续像素位
 *
 * @details 对应 @c ROP_XOR 光栅操作：把目标区间的原有内容与整字模式
 *          @p pat 逐位异或，而非直接覆盖。首字与末字使用
 *          @c fb_shifted_pixels_mask_long 生成的掩码只翻转目标位，中间
 *          完整字直接读出后异或写回。@p n 为 0 时立即返回。
 *
 * @param[in] p 帧缓冲信息，用于像素序掩码计算
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 起始位偏移（位于 @p dst 首字内）
 * @param[in] pat 参与异或的整字模式
 * @param[in] n 需要处理的位数
 * @param[in] bits 机器字长度（位）
 * @param[in] bswapmask 字节内像素反序掩码
 *
 * @return 无
 */
static void bitfill_aligned_rev(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, unsigned n, int bits, uint32_t bswapmask)
{
    uint64_t val = pat, dat;
    uint64_t first, last;

    if (!n) {
        return;
    }

    first = fb_shifted_pixels_mask_long(p, dst_idx, bswapmask);
    last  = ~fb_shifted_pixels_mask_long(p, umod32(dst_idx + n, bits), bswapmask);

    if (dst_idx + n <= bits) {
        // Single word
        if (last) {
            first &= last;
        }

        dat = FB_READL(dst);
        FB_WRITEL(comp(dat ^ val, dat, first), dst);
    } else {
        // Multiple destination words
        // Leading bits
        if (first != 0UL) {
            dat = FB_READL(dst);
            FB_WRITEL(comp(dat ^ val, dat, first), dst);
            dst++;
            n -= bits - dst_idx;
        }

        // Main chunk
        n = udiv32(n, bits);

        while (n >= 8) {
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
            n -= 8;
        }

        while (n--) {
            FB_WRITEL(FB_READL(dst) ^ val, dst);
            dst++;
        }

        // Trailing bits
        if (last) {
            dat = FB_READL(dst);
            FB_WRITEL(comp(dat ^ val, dat, last), dst);
        }
    }
}

/**
 * @brief 非对齐地以重复模式异或（反色）填充一段连续像素位
 *
 * @details 与 @c bitfill_unaligned 相同地按 @p left/@p right 逐字循环
 *          移位模式，区别是每个字执行“读-异或-写”而不是覆盖，对应
 *          @c ROP_XOR。首字与末字仍通过掩码限制只翻转目标位。
 *
 * @param[in] p 帧缓冲信息，用于像素序掩码计算
 * @param[in,out] dst 目标区域所在的字对齐基址
 * @param[in] dst_idx 起始位偏移（位于 @p dst 首字内）
 * @param[in] pat 已旋转到起始位置的异或模式
 * @param[in] left 写入下一个字时的左移位数
 * @param[in] right 写入下一个字时的右移位数
 * @param[in] n 需要处理的位数
 * @param[in] bits 机器字长度（位）
 *
 * @return 无
 */

static void bitfill_unaligned_rev(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, int left, int right, unsigned n, int bits)
{
    uint64_t first, last, dat;

    if (!n) {
        return;
    }

    first = FB_SHIFT_HIGH(p, ~0UL, dst_idx);
    last  = ~(FB_SHIFT_HIGH(p, ~0UL, umod32(dst_idx + n, bits)));

    if (dst_idx + n <= bits) {
        // Single word
        if (last) {
            first &= last;
        }

        dat = FB_READL(dst);
        FB_WRITEL(comp(dat ^ pat, dat, first), dst);
    } else {
        // Multiple destination words

        // Leading bits
        if (first != 0UL) {
            dat = FB_READL(dst);
            FB_WRITEL(comp(dat ^ pat, dat, first), dst);
            dst++;
            pat = pat << left | pat >> right;
            n -= bits - dst_idx;
        }

        // Main chunk
        n = udiv32(n, bits);

        while (n >= 4) {
            FB_WRITEL(FB_READL(dst) ^ pat, dst);
            dst++;
            pat = pat << left | pat >> right;
            FB_WRITEL(FB_READL(dst) ^ pat, dst);
            dst++;
            pat = pat << left | pat >> right;
            FB_WRITEL(FB_READL(dst) ^ pat, dst);
            dst++;
            pat = pat << left | pat >> right;
            FB_WRITEL(FB_READL(dst) ^ pat, dst);
            dst++;
            pat = pat << left | pat >> right;
            n -= 4;
        }

        while (n--) {
            FB_WRITEL(FB_READL(dst) ^ pat, dst);
            dst++;
            pat = pat << left | pat >> right;
        }

        // Trailing bits
        if (last) {
            dat = FB_READL(dst);
            FB_WRITEL(comp(dat ^ pat, dat, last), dst);
        }
    }
}

/**
 * @brief 用纯色填充帧缓冲中的一块矩形区域
 *
 * @details 先把 @p rect 的颜色值按视觉类型换算成硬件颜色（TRUECOLOR/
 *          DIRECTCOLOR 需查 @c pseudo_palette），再用 @c pixel_to_pat
 *          展开成整字模式，然后逐行填充。若字长能被每像素位数整除则
 *          走对齐路径（无需逐字旋转模式），否则走非对齐路径并在每行
 *          按起始位偏移旋转模式。@c rect->rop 为 @c ROP_XOR 时做异或
 *          填充，其余（含未知值）按 @c ROP_COPY 覆盖填充并打印告警。
 *          帧缓冲状态非 RUNNING 时直接返回，填充前会调用可选的
 *          @c fb_sync。
 *
 * @param[in] p 目标帧缓冲信息，要求 @c screen_base、@c fix.line_length、
 *              @c var.bits_per_pixel 与 @c fbops 已初始化
 * @param[in] rect 填充区域描述，含左上角坐标、宽高、颜色与光栅操作
 *
 * @return 无
 */

void cframe_buffer_fillrect(struct frame_buffer_info *p, const struct frame_buffer_fillrect *rect)
{
    uint64_t  pat, pat2, fg;
    uint64_t  width = rect->width, height = rect->height;
    int       bits = BITS_PER_LONG, bytes = bits >> 3;
    uint32_t  bpp = p->var.bits_per_pixel;
    uint64_t *dst;
    int       dst_idx, left;

    if (p->state != FBINFO_STATE_RUNNING) {
        return;
    }

    if (p->fix.visual == FB_VISUAL_TRUECOLOR || p->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        fg = ((uint32_t *)(p->pseudo_palette))[rect->color];
    } else {
        fg = rect->color;
    }

    pat     = pixel_to_pat(bpp, fg);

    dst     = (uint64_t *)((uint64_t)p->screen_base & ~(bytes - 1));
    dst_idx = ((uint64_t)p->screen_base & (bytes - 1)) * 8;
    dst_idx += rect->dy * p->fix.line_length * 8 + rect->dx * bpp;
    /* FIXME For now we support 1-32 bpp only */
    left = umod32(bits, bpp);

    if (p->fbops->fb_sync) {
        p->fbops->fb_sync(p);
    }

    if (!left) {
        uint32_t bswapmask = fb_compute_bswapmask(p);
        void (*fill_op32)(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, unsigned n, int bits, uint32_t bswapmask) = NULL;

        switch (rect->rop) {
            case ROP_XOR:
                fill_op32 = bitfill_aligned_rev;
                break;

            case ROP_COPY:
                fill_op32 = bitfill_aligned;
                break;

            default:
                vmm_printf("cframe_buffer_fillrect(): unknown rop, defaulting to ROP_COPY\n");
                fill_op32 = bitfill_aligned;
                break;
        }

        while (height--) {
            dst += dst_idx >> (ffs(bits) - 1);
            dst_idx &= (bits - 1);
            fill_op32(p, dst, dst_idx, pat, width * bpp, bits, bswapmask);
            dst_idx += p->fix.line_length * 8;
        }
    } else {
        int right, r;
        void (*fill_op)(struct frame_buffer_info *p, uint64_t *dst, int dst_idx, uint64_t pat, int left, int right, unsigned n, int bits) = NULL;
#ifdef CONFIG_CPU_LE
        right = left;
        left  = bpp - right;
#else
        right = bpp - left;
#endif

        switch (rect->rop) {
            case ROP_XOR:
                fill_op = bitfill_unaligned_rev;
                break;

            case ROP_COPY:
                fill_op = bitfill_unaligned;
                break;

            default:
                vmm_printf("cframe_buffer_fillrect(): unknown rop, defaulting to ROP_COPY\n");
                fill_op = bitfill_unaligned;
                break;
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (height--) {
            dst += udiv32(dst_idx, bits);
            dst_idx &= (bits - 1);
            r    = umod32(dst_idx, bpp);
            /* rotate pattern to the correct start position */
            pat2 = le_long_to_cpu(rolx(cpu_to_le_long(pat), r, bpp));
            fill_op(p, dst, dst_idx, pat2, left, right, width * bpp, bits);
            dst_idx += p->fix.line_length * 8;
        }
    }
}

VMM_ERR_XPORT_SYMBOL(cframe_buffer_fillrect);
