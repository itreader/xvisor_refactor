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
 * @file cfbimgblt.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic software accelerated imaging drawing
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/cfbimgblt.c
 *
 *  Generic BitBLT function for frame buffer with packed pixels of any depth.
 *
 *      Copyright (C)  June 1999 James Simmons
 *
 * NOTES:
 *
 *    This function copys a image from system memory to video memory. The
 *  image can be a bitmap where each 0 represents the background color and
 *  each 1 represents the foreground color. Great for font handling. It can
 *  also be a color image. This is determined by image_depth. The color image
 *  must be laid out exactly in the same format as the framebuffer. Yes I know
 *  their are cards with hardware that coverts images of various depths to the
 *  framebuffer depth. But not every card has this. All images must be rounded
 *  up to the nearest byte. For example a bitmap 12 bits wide must be two
 *  bytes width.
 *
 *  Tony:
 *  Incorporate mask tables similar to fbcon-cfb*.c in 2.4 API.  This speeds
 *  up the code significantly.
 *
 *  Code for depths not multiples of BITS_PER_LONG is still kludgy, which is
 *  still processed a bit at a time.
 *
 *  Also need to add code to deal with cards endians that are different than
 *  the native cpu endians. I also need to deal with MSB position in the word.
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include "fb_draw.h"

#define DEBUG

#ifdef DEBUG
#define DPRINTK(fmt, args...) vmm_printf(KERN_DEBUG "%s: " fmt, __func__, ##args)
#else
#define DPRINTK(fmt, args...)
#endif

static const uint32_t cfb_tab8_be[]  = {0x00000000, 0x000000ff, 0x0000ff00, 0x0000ffff, 0x00ff0000, 0x00ff00ff, 0x00ffff00, 0x00ffffff,
                                        0xff000000, 0xff0000ff, 0xff00ff00, 0xff00ffff, 0xffff0000, 0xffff00ff, 0xffffff00, 0xffffffff};

static const uint32_t cfb_tab8_le[]  = {0x00000000, 0xff000000, 0x00ff0000, 0xffff0000, 0x0000ff00, 0xff00ff00, 0x00ffff00, 0xffffff00,
                                        0x000000ff, 0xff0000ff, 0x00ff00ff, 0xffff00ff, 0x0000ffff, 0xff00ffff, 0x00ffffff, 0xffffffff};

static const uint32_t cfb_tab16_be[] = {0x00000000, 0x0000ffff, 0xffff0000, 0xffffffff};

static const uint32_t cfb_tab16_le[] = {0x00000000, 0xffff0000, 0x0000ffff, 0xffffffff};

static const uint32_t cfb_tab32[]    = {0x00000000, 0xffffffff};

#define FB_WRITEL fb_writel
#define FB_READL  fb_readl

/**
 * @brief 把 8 位/像素的颜色图像逐点展开到帧缓冲
 *
 * @details 用于 @c image->depth 不为 1 的彩色图像：每个源字节直接作为
 *          颜色值，若帧缓冲为 TRUECOLOR/DIRECTCOLOR 则再经
 *          @c pseudo_palette 查表换成硬件颜色值。展开按 32 位字进行，
 *          每处理一个像素就把颜色左移到位域并对齐写入当前字，字写满时
 *          通过 @c FB_WRITEL 写出；行首与行尾按 @p start_index 计算掩码
 *          做读-改-写，避免破坏相邻像素。当 @p pitch_index 非零说明行
 *          宽不是 4 字节整数倍，下一行需要根据行跨度重新对齐目标字地址。
 *
 * @param[in] image 源图像描述，@c data 按字节存放颜色索引，行按 8 位对齐
 * @param[in] p 目标帧缓冲信息，提供 @c pseudo_palette、像素序与行跨度
 * @param[in,out] dst1 本行起始写地址
 * @param[in] start_index 本行首像素在目标字内的位偏移
 * @param[in] pitch_index 行跨度相对于 4 字节对齐的余量（以位计），0 表示行首天然对齐
 *
 * @return 无
 */

static inline void color_imageblit(
    const struct frame_buffer_image *image, struct frame_buffer_info *p, uint8_t *dst1, uint32_t start_index, uint32_t pitch_index)
{
    /* Draw the penguin */
    uint32_t      *dst, *dst2;
    uint32_t       color = 0, val, shift;
    int            i, n, bpp = p->var.bits_per_pixel;
    uint32_t       null_bits = 32 - bpp;
    uint32_t      *palette   = (uint32_t *)p->pseudo_palette;
    const uint8_t *src       = (uint8_t *)image->data;
    uint32_t       bswapmask = fb_compute_bswapmask(p);

    dst2                     = (uint32_t *)dst1;

    for (i = image->height; i--;) {
        n     = image->width;
        dst   = (uint32_t *)dst1;
        shift = 0;
        val   = 0;

        if (start_index) {
            uint32_t start_mask = ~fb_shifted_pixels_mask_u32(p, start_index, bswapmask);
            val                 = FB_READL(dst) & start_mask;
            shift               = start_index;
        }

        while (n--) {
            if (p->fix.visual == FB_VISUAL_TRUECOLOR || p->fix.visual == FB_VISUAL_DIRECTCOLOR) {
                color = palette[*src];
            } else {
                color = *src;
            }

            color <<= FB_LEFT_POS(p, bpp);
            val |= FB_SHIFT_HIGH(p, color, shift ^ bswapmask);

            if (shift >= null_bits) {
                FB_WRITEL(val, dst++);

                val = (shift == null_bits) ? 0 : FB_SHIFT_LOW(p, color, 32 - shift);
            }

            shift += bpp;
            shift &= (32 - 1);
            src++;
        }

        if (shift) {
            uint32_t end_mask = fb_shifted_pixels_mask_u32(p, shift, bswapmask);

            FB_WRITEL((FB_READL(dst) & end_mask) | val, dst);
        }

        dst1 += p->fix.line_length;

        if (pitch_index) {
            dst2 += p->fix.line_length;
            dst1 = (uint8_t *)((long)dst2 & ~(sizeof(uint32_t) - 1));

            start_index += pitch_index;
            start_index &= 32 - 1;
        }
    }
}

/**
 * @brief 以逐像素方式把 1 位黑白图像展开为彩色像素
 *
 * @details 逐行逐点读取源位图的每一个 bit，按该位为 1 还是 0 选择
 *          @p fgcolor 或 @p bgcolor（两者已按 @c FB_LEFT_POS 移到像素域
 *          高位），拼装入 32 位字并在字满时写出；行首与行尾使用位掩码
 *          读出原值再合并，保留同一字内的其它像素。源位图每行按字节
 *          对齐（@c (width+7)/8 字节）。该路径适用于任意 bpp 与任意对齐，
 *          是 @c fast_imageblit 不满足条件时的通用回退。
 *
 * @param[in] image 源图像描述，@c data 为按行字节对齐的 1bpp 位图
 * @param[in] p 目标帧缓冲信息，提供像素序、行跨度与每像素位数
 * @param[in,out] dst1 本行起始写地址
 * @param[in] fgcolor 前景色（1 位）
 * @param[in] bgcolor 背景色（0 位）
 * @param[in] start_index 本行首像素在目标字内的位偏移
 * @param[in] pitch_index 行跨度相对于 4 字节对齐的余量（以位计），0 表示行首天然对齐
 *
 * @return 无
 */

static inline void slow_imageblit(
    const struct frame_buffer_image *image, struct frame_buffer_info *p, uint8_t *dst1, uint32_t fgcolor, uint32_t bgcolor, uint32_t start_index,
    uint32_t pitch_index)
{
    uint32_t       shift, color = 0, bpp = p->var.bits_per_pixel;
    uint32_t      *dst, *dst2;
    uint32_t       val, pitch = p->fix.line_length;
    uint32_t       null_bits = 32 - bpp;
    uint32_t       spitch    = (image->width + 7) / 8;
    const uint8_t *src       = (uint8_t *)image->data, *s;
    uint32_t       i, j, l;
    uint32_t       bswapmask = fb_compute_bswapmask(p);

    dst2                     = (uint32_t *)dst1;
    fgcolor <<= FB_LEFT_POS(p, bpp);
    bgcolor <<= FB_LEFT_POS(p, bpp);

    for (i = image->height; i--;) {
        shift = val = 0;
        l           = 8;
        j           = image->width;
        dst         = (uint32_t *)dst1;
        s           = src;

        /* write leading bits */
        if (start_index) {
            uint32_t start_mask = ~fb_shifted_pixels_mask_u32(p, start_index, bswapmask);
            val                 = FB_READL(dst) & start_mask;
            shift               = start_index;
        }

        while (j--) {
            l--;
            color = (*s & (1 << l)) ? fgcolor : bgcolor;
            val |= FB_SHIFT_HIGH(p, color, shift ^ bswapmask);

            /* Did the bitshift spill bits to the next long? */
            if (shift >= null_bits) {
                FB_WRITEL(val, dst++);
                val = (shift == null_bits) ? 0 : FB_SHIFT_LOW(p, color, 32 - shift);
            }

            shift += bpp;
            shift &= (32 - 1);

            if (!l) {
                l = 8;
                s++;
            };
        }

        /* write trailing bits */
        if (shift) {
            uint32_t end_mask = fb_shifted_pixels_mask_u32(p, shift, bswapmask);

            FB_WRITEL((FB_READL(dst) & end_mask) | val, dst);
        }

        dst1 += pitch;
        src += spitch;

        if (pitch_index) {
            dst2 += pitch;
            dst1 = (uint8_t *)((long)dst2 & ~(sizeof(uint32_t) - 1));
            start_index += pitch_index;
            start_index &= 32 - 1;
        }
    }
}

/**
 * @brief 在满足对齐与位宽前提时批量展开 1 位黑白图像
 *
 * @details 仅当每像素位数为 8/16/32、图像宽度是每字像素数 @c ppw 的
 *          整数倍、且 @p dst1 与行跨度均已 4 字节对齐时使用。做法是先把
 *          前景/背景色复制填充成整字模板 @c fgx/@c bgx，求出异或值
 *          @c eorx，再用查表 @c cfb_tab* 把每个源字节展开成覆盖掩码，
 *          通过 @c (mask & eorx) ^ bgx 一次性生成整字，无需读-改-写。
 *          查表按 @c fb_be_math 区分为大端/小端两组。
 *
 * @param[in] image 源图像描述，@c data 为按行字节对齐的 1bpp 位图
 * @param[in] p 目标帧缓冲信息，提供像素序、行跨度与每像素位数
 * @param[in,out] dst1 本行起始写地址，必须 4 字节对齐
 * @param[in] fgcolor 前景色（1 位）
 * @param[in] bgcolor 背景色（0 位）
 *
 * @return 无
 */
static inline void fast_imageblit(
    const struct frame_buffer_image *image, struct frame_buffer_info *p, uint8_t *dst1, uint32_t fgcolor, uint32_t bgcolor)
{
    uint32_t        fgx = fgcolor, bgx = bgcolor, bpp = p->var.bits_per_pixel;
    uint32_t        ppw = udiv32(32, bpp), spitch = (image->width + 7) / 8;
    uint32_t        bit_mask, end_mask, eorx, shift;
    const char     *s = image->data, *src;
    uint32_t       *dst;
    const uint32_t *tab = NULL;
    int             i, j, k;

    switch (bpp) {
        case 8:
            tab = fb_be_math(p) ? cfb_tab8_be : cfb_tab8_le;
            break;

        case 16:
            tab = fb_be_math(p) ? cfb_tab16_be : cfb_tab16_le;
            break;

        case 32:
        default:
            tab = cfb_tab32;
            break;
    }

    for (i = ppw - 1; i--;) {
        fgx <<= bpp;
        bgx <<= bpp;
        fgx |= fgcolor;
        bgx |= bgcolor;
    }

    bit_mask = (1 << ppw) - 1;
    eorx     = fgx ^ bgx;
    k        = udiv32(image->width, ppw);

    for (i = image->height; i--;) {
        dst = (uint32_t *)dst1, shift = 8;
        src = s;

        for (j = k; j--;) {
            shift -= ppw;
            end_mask = tab[(*src >> shift) & bit_mask];
            FB_WRITEL((end_mask & eorx) ^ bgx, dst++);

            if (!shift) {
                shift = 8;
                src++;
            }
        }

        dst1 += p->fix.line_length;
        s += spitch;
    }
}

/**
 * @brief 把一幅图像绘制到帧缓冲的指定位置
 *
 * @details 先由目标坐标 @c dx/@c dy 与每像素位数算出起点位偏移
 *          @c bitstart，拆成“4 字节对齐基址”和“字内起始位偏移
 *          @c start_index”，同时求出 @c pitch_index 表示行跨度是否
 *          4 字节对齐。帧缓冲状态非 RUNNING 时直接返回；否则先调用
 *          驱动可选的 @c fb_sync 冲刷未决写入。@c image->depth 为 1 时
 *          按 TRUECOLOR/DIRECTCOLOR 从 @c pseudo_palette 取前景/背景色，
 *          满足条件走 @c fast_imageblit，否则走 @c slow_imageblit；
 *          其它深度一律按彩色图像交给 @c color_imageblit。
 *
 * @param[in] p 目标帧缓冲信息，要求 @c screen_base 与 @c fbops 已就绪
 * @param[in] image 图像描述，含目标坐标、宽高、深度、颜色与像素数据
 *
 * @return 无
 */

void cframe_buffer_imageblit(struct frame_buffer_info *p, const struct frame_buffer_image *image)
{
    uint32_t fgcolor, bgcolor, start_index, bitstart, pitch_index = 0;
    uint32_t bpl = sizeof(uint32_t), bpp = p->var.bits_per_pixel;
    uint32_t width = image->width;
    uint32_t dx = image->dx, dy = image->dy;
    uint8_t *dst1;

    if (p->state != FBINFO_STATE_RUNNING) {
        return;
    }

    bitstart    = (dy * p->fix.line_length * 8) + (dx * bpp);
    start_index = bitstart & (32 - 1);
    pitch_index = (p->fix.line_length & (bpl - 1)) * 8;

    bitstart /= 8;
    bitstart &= ~(bpl - 1);
    dst1 = (uint8_t *)(p->screen_base + bitstart);

    if (p->fbops->fb_sync) {
        p->fbops->fb_sync(p);
    }

    if (image->depth == 1) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (p->fix.visual == FB_VISUAL_TRUECOLOR || p->fix.visual == FB_VISUAL_DIRECTCOLOR) {
            fgcolor = ((uint32_t *)(p->pseudo_palette))[image->fg_color];
            bgcolor = ((uint32_t *)(p->pseudo_palette))[image->bg_color];
        } else {
            fgcolor = image->fg_color;
            bgcolor = image->bg_color;
        }

        if (umod32(32, bpp) == 0 && !start_index && !pitch_index && ((width & (udiv32(32, bpp) - 1)) == 0) && bpp >= 8 && bpp <= 32) {
            fast_imageblit(image, p, dst1, fgcolor, bgcolor);
        } else {
            slow_imageblit(image, p, dst1, fgcolor, bgcolor, start_index, pitch_index);
        }
    } else {
        color_imageblit(image, p, dst1, start_index, pitch_index);
    }
}

VMM_ERR_XPORT_SYMBOL(cframe_buffer_imageblit);
