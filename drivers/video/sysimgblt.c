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
 * @file sysimgblt.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 1-bit/8-bit to 1-32 bit color expansion (sys-to-sys)
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/sysimgblt.c
 *
 *  Generic 1-bit or 8-bit source to 1-32 bit destination expansion
 *  for frame buffer located in system RAM with packed pixels of any depth.
 *
 *  Based almost entirely on cfbimgblt.c
 *
 *      Copyright (C)  April 2007 Antonino Daplas <adaplas@pol.net>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define DEBUG

#ifdef DEBUG
#define DPRINTK(fmt, args...) printk(KERN_DEBUG "%s: " fmt, __func__, ##args)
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

/**
 * @brief 把 8 位/像素的颜色图像逐点展开到系统内存帧缓冲
 *
 * @details 与 @c cfbimgblt.c 中的同名函数一致，但目标位于普通系统内存，
 *          直接通过指针读写而不用 @c FB_READL/@c FB_WRITEL。每个源字节
 *          作为颜色值，TRUECOLOR/DIRECTCOLOR 模式下先经 @c pseudo_palette
 *          查表；像素按 32 位字打包，字满即写出，行首/行尾用掩码合并以
 *          保留相邻像素。@p pitch_index 非零时每行都要重新对齐目标地址。
 *
 * @param[in] image 源图像描述，@c data 按字节存放颜色索引
 * @param[in] p 目标帧缓冲信息，提供 @c pseudo_palette、像素序与行跨度
 * @param[in,out] dst1 本行起始写地址
 * @param[in] start_index 本行首像素在目标字内的位偏移
 * @param[in] pitch_index 行跨度相对于 4 字节对齐的余量（以位计），0 表示行首天然对齐
 *
 * @return 无
 */

static void color_imageblit(
    const struct frame_buffer_image *image, struct frame_buffer_info *p, void *dst1, uint32_t start_index, uint32_t pitch_index)
{
    /* Draw the penguin */
    uint32_t      *dst, *dst2;
    uint32_t       color = 0, val, shift;
    int            i, n, bpp = p->var.bits_per_pixel;
    uint32_t       null_bits = 32 - bpp;
    uint32_t      *palette   = (uint32_t *)p->pseudo_palette;
    const uint8_t *src       = (const uint8_t *)image->data;

    dst2                     = dst1;

    for (i = image->height; i--;) {
        n     = image->width;
        dst   = dst1;
        shift = 0;
        val   = 0;

        if (start_index) {
            uint32_t start_mask = ~(FB_SHIFT_HIGH(p, ~(uint32_t)0, start_index));
            val                 = *dst & start_mask;
            shift               = start_index;
        }

        while (n--) {
            if (p->fix.visual == FB_VISUAL_TRUECOLOR || p->fix.visual == FB_VISUAL_DIRECTCOLOR) {
                color = palette[*src];
            } else {
                color = *src;
            }

            color <<= FB_LEFT_POS(p, bpp);
            val |= FB_SHIFT_HIGH(p, color, shift);

            if (shift >= null_bits) {
                *dst++ = val;

                val    = (shift == null_bits) ? 0 : FB_SHIFT_LOW(p, color, 32 - shift);
            }

            shift += bpp;
            shift &= (32 - 1);
            src++;
        }

        if (shift) {
            uint32_t end_mask = FB_SHIFT_HIGH(p, ~(uint32_t)0, shift);

            *dst &= end_mask;
            *dst |= val;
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
 * @brief 以逐像素方式把 1 位黑白图像展开到系统内存帧缓冲
 *
 * @details 与 @c cfbimgblt.c 中的同名函数算法相同：逐行逐位读取源位图，
 *          按位值选择前景/背景色并拼装入 32 位字，字满写出；行首与行尾
 *          通过位掩码读-改-写，保证不破坏同一字内的其它像素。源位图每
 *          行按字节对齐，适用于任意 bpp 与任意对齐场景。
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

static void slow_imageblit(
    const struct frame_buffer_image *image, struct frame_buffer_info *p, void *dst1, uint32_t fgcolor, uint32_t bgcolor, uint32_t start_index,
    uint32_t pitch_index)
{
    uint32_t       shift, color = 0, bpp = p->var.bits_per_pixel;
    uint32_t      *dst, *dst2;
    uint32_t       val, pitch = p->fix.line_length;
    uint32_t       null_bits = 32 - bpp;
    uint32_t       spitch    = (image->width + 7) / 8;
    const uint8_t *src       = (const uint8_t *)image->data, *s;
    uint32_t       i, j, l;

    dst2 = dst1;
    fgcolor <<= FB_LEFT_POS(p, bpp);
    bgcolor <<= FB_LEFT_POS(p, bpp);

    for (i = image->height; i--;) {
        shift = val = 0;
        l           = 8;
        j           = image->width;
        dst         = dst1;
        s           = src;

        /* write leading bits */
        if (start_index) {
            uint32_t start_mask = ~(FB_SHIFT_HIGH(p, ~(uint32_t)0, start_index));
            val                 = *dst & start_mask;
            shift               = start_index;
        }

        while (j--) {
            l--;
            color = (*s & (1 << l)) ? fgcolor : bgcolor;
            val |= FB_SHIFT_HIGH(p, color, shift);

            /* Did the bitshift spill bits to the next long? */
            if (shift >= null_bits) {
                *dst++ = val;
                val    = (shift == null_bits) ? 0 : FB_SHIFT_LOW(p, color, 32 - shift);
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
            uint32_t end_mask = FB_SHIFT_HIGH(p, ~(uint32_t)0, shift);

            *dst &= end_mask;
            *dst |= val;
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
 * @details 仅用于每像素位数 8/16/32、图像宽度为每字像素数 @c ppw 的
 *          整数倍、且目标地址与行跨度均 4 字节对齐的场合。先按 @c ppw
 *          把前景/背景色复制填满整字得到 @c fgx/@c bgx 及其异或值
 *          @c eorx，再借助 @c cfb_tab* 查表把每个源字节转换为颜色掩码，
 *          以 @c (mask & eorx) ^ bgx 直接生成整字写出，省去读-改-写。
 *
 * @param[in] image 源图像描述，@c data 为按行字节对齐的 1bpp 位图
 * @param[in] p 目标帧缓冲信息，提供像素序、行跨度与每像素位数
 * @param[in,out] dst1 本行起始写地址，必须 4 字节对齐
 * @param[in] fgcolor 前景色（1 位）
 * @param[in] bgcolor 背景色（0 位）
 *
 * @return 无
 */
static void fast_imageblit(const struct frame_buffer_image *image, struct frame_buffer_info *p, void *dst1, uint32_t fgcolor, uint32_t bgcolor)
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
        dst   = dst1;
        shift = 8;
        src   = s;

        for (j = k; j--;) {
            shift -= ppw;
            end_mask = tab[(*src >> shift) & bit_mask];
            *dst++   = (end_mask & eorx) ^ bgx;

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
 * @brief 把一幅图像绘制到系统内存帧缓冲的指定位置
 *
 * @details 由目标坐标与每像素位数计算起点位偏移，拆分为 4 字节对齐
 *          基址和字内起始位偏移 @c start_index，并计算行跨度对齐余量
 *          @c pitch_index。帧缓冲状态非 RUNNING 时直接返回；否则调用
 *          驱动可选的 @c fb_sync。@c image->depth 为 1 时按视觉类型取
 *          前景/背景色，条件满足走 @c fast_imageblit，否则走
 *          @c slow_imageblit；其它深度交给 @c color_imageblit。
 *
 * @param[in] p 目标帧缓冲信息，要求 @c screen_base 与 @c fbops 已就绪
 * @param[in] image 图像描述，含目标坐标、宽高、深度、颜色与像素数据
 *
 * @return 无
 */

void sys_imageblit(struct frame_buffer_info *p, const struct frame_buffer_image *image)
{
    uint32_t fgcolor, bgcolor, start_index, bitstart, pitch_index = 0;
    uint32_t bpl = sizeof(uint32_t), bpp = p->var.bits_per_pixel;
    uint32_t width = image->width;
    uint32_t dx = image->dx, dy = image->dy;
    void    *dst1;

    if (p->state != FBINFO_STATE_RUNNING) {
        return;
    }

    bitstart    = (dy * p->fix.line_length * 8) + (dx * bpp);
    start_index = bitstart & (32 - 1);
    pitch_index = (p->fix.line_length & (bpl - 1)) * 8;

    bitstart /= 8;
    bitstart &= ~(bpl - 1);
    dst1 = (void *)p->screen_base + bitstart;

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

VMM_ERR_XPORT_SYMBOL(sys_imageblit);
