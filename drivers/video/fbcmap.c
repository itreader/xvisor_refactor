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
 * @file fbcmap.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Colormap handling for frame buffer devices
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/fbcmap.c
 *
 *  Created 15 Jun 1997 by Geert Uytterhoeven
 *
 *  2001 - Documented with DocBook
 *  - Brad Douglas <brad@neruo.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

static uint16_t red2[] __read_mostly                    = {0x0000, 0xaaaa};
static uint16_t green2[] __read_mostly                  = {0x0000, 0xaaaa};
static uint16_t blue2[] __read_mostly                   = {0x0000, 0xaaaa};

static uint16_t red4[] __read_mostly                    = {0x0000, 0xaaaa, 0x5555, 0xffff};
static uint16_t green4[] __read_mostly                  = {0x0000, 0xaaaa, 0x5555, 0xffff};
static uint16_t blue4[] __read_mostly                   = {0x0000, 0xaaaa, 0x5555, 0xffff};

static uint16_t red8[] __read_mostly                    = {0x0000, 0x0000, 0x0000, 0x0000, 0xaaaa, 0xaaaa, 0xaaaa, 0xaaaa};
static uint16_t green8[] __read_mostly                  = {0x0000, 0x0000, 0xaaaa, 0xaaaa, 0x0000, 0x0000, 0x5555, 0xaaaa};
static uint16_t blue8[] __read_mostly                   = {0x0000, 0xaaaa, 0x0000, 0xaaaa, 0x0000, 0xaaaa, 0x0000, 0xaaaa};

static uint16_t red16[] __read_mostly                   = {0x0000, 0x0000, 0x0000, 0x0000, 0xaaaa, 0xaaaa, 0xaaaa, 0xaaaa,
                                                           0x5555, 0x5555, 0x5555, 0x5555, 0xffff, 0xffff, 0xffff, 0xffff};
static uint16_t green16[] __read_mostly                 = {0x0000, 0x0000, 0xaaaa, 0xaaaa, 0x0000, 0x0000, 0x5555, 0xaaaa,
                                                           0x5555, 0x5555, 0xffff, 0xffff, 0x5555, 0x5555, 0xffff, 0xffff};
static uint16_t blue16[] __read_mostly                  = {0x0000, 0xaaaa, 0x0000, 0xaaaa, 0x0000, 0xaaaa, 0x0000, 0xaaaa,
                                                           0x5555, 0xffff, 0x5555, 0xffff, 0x5555, 0xffff, 0x5555, 0xffff};

static const struct frame_buffer_cmap default_2_colors  = {.len = 2, .red = red2, .green = green2, .blue = blue2};
static const struct frame_buffer_cmap default_8_colors  = {.len = 8, .red = red8, .green = green8, .blue = blue8};
static const struct frame_buffer_cmap default_4_colors  = {.len = 4, .red = red4, .green = green4, .blue = blue4};
static const struct frame_buffer_cmap default_16_colors = {.len = 16, .red = red16, .green = green16, .blue = blue16};

/**
 * @brief 为帧缓冲分配并初始化一张调色板
 *
 * @details 当 @p cmap 现有长度与 @p len 不同时，先释放旧内存，再分别为
 *          red/green/blue（以及按需的 transp）分配 @p len 个 16 位表项；
 *          分配失败则释放已分配的部分并返回错误。成功分配后用
 *          @c fb_default_cmap 给出的默认调色板内容初始化。@p len 为 0 时
 *          仅释放并返回成功。@p cmap 长度已等于 @p len 时不会重新分配，
 *          只重设起点并重新拷贝默认颜色。
 *
 * @param[in,out] cmap 待分配的调色板结构，@c len 字段用于判断是否需重建
 * @param[in] len 调色板表项个数
 * @param[in] transp 非 0 表示同时分配透明度数组，0 表示不分配
 *
 * @return 0 表示成功，负值为 VMM 错误码（内存不足或默认色拷贝失败）
 */

int fb_alloc_cmap(struct frame_buffer_cmap *cmap, int len, int transp)
{
    int size = len * sizeof(uint16_t);
    int ret  = VMM_ERR_NOMEM;

    if (cmap->len != len) {
        fb_dealloc_cmap(cmap);

        if (!len) {
            return 0;
        }

        cmap->red = vmm_malloc(size);

        if (!cmap->red) {
            goto fail;
        }

        cmap->green = vmm_malloc(size);

        if (!cmap->green) {
            goto fail;
        }

        cmap->blue = vmm_malloc(size);

        if (!cmap->blue) {
            goto fail;
        }

        if (transp) {
            cmap->transp = vmm_malloc(size);

            if (!cmap->transp) {
                goto fail;
            }
        } else {
            cmap->transp = NULL;
        }
    }

    cmap->start = 0;
    cmap->len   = len;
    ret         = fb_copy_cmap(fb_default_cmap(len), cmap);

    if (ret) {
        goto fail;
    }

    return 0;

fail:
    fb_dealloc_cmap(cmap);
    return ret;
}

VMM_ERR_XPORT_SYMBOL(fb_alloc_cmap);

/**
 * @brief 释放调色板占用的内存
 *
 * @details 逐个释放 red/green/blue/transp 四个数组（NULL 则跳过），并把
 *          指针全部置 NULL、长度清零，使结构回到未分配状态。长度为 0
 *          时直接返回，可安全地对同一结构重复调用。
 *
 * @param[in,out] cmap 待释放的调色板结构
 *
 * @return 无
 */

void fb_dealloc_cmap(struct frame_buffer_cmap *cmap)
{
    if (!cmap->len) {
        return;
    }

    if (cmap->red) {
        vmm_free(cmap->red);
    }

    if (cmap->green) {
        vmm_free(cmap->green);
    }

    if (cmap->blue) {
        vmm_free(cmap->blue);
    }

    if (cmap->transp) {
        vmm_free(cmap->transp);
    }

    cmap->red = cmap->green = cmap->blue = cmap->transp = NULL;
    cmap->len                                           = 0;
}

VMM_ERR_XPORT_SYMBOL(fb_dealloc_cmap);

/**
 * @brief 按各自起始索引把一张调色板的内容拷贝到另一张
 *
 * @details 先由 @c start 的差值算出让源、目标对齐的偏移，取两者可用
 *          表项的较小值作为拷贝长度，再按 16 位为单位分别拷贝
 *          red/green/blue；仅当源与目标都带透明度数组时才拷贝 transp。
 *          计算出的可拷贝长度为非正数时不做任何写入并返回错误。
 *
 * @param[in] from 源调色板
 * @param[in,out] to 目标调色板，其 @c start/@c len 决定写入窗口
 *
 * @return 0 表示成功，@c VMM_ERR_INVALID 表示两者区间没有重叠可拷贝
 */

int fb_copy_cmap(const struct frame_buffer_cmap *from, struct frame_buffer_cmap *to)
{
    int tooff = 0, fromoff = 0;
    int size;

    if (to->start > from->start) {
        fromoff = to->start - from->start;
    } else {
        tooff = from->start - to->start;
    }

    size = to->len - tooff;

    if (size > (int)(from->len - fromoff)) {
        size = from->len - fromoff;
    }

    if (size <= 0) {
        return VMM_ERR_INVALID;
    }

    size *= sizeof(uint16_t);

    memcpy(to->red + tooff, from->red + fromoff, size);
    memcpy(to->green + tooff, from->green + fromoff, size);
    memcpy(to->blue + tooff, from->blue + fromoff, size);

    if (from->transp && to->transp) {
        memcpy(to->transp + tooff, from->transp + fromoff, size);
    }

    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_copy_cmap);

/**
 * @brief 把一张调色板写入硬件并同步到帧缓冲信息
 *
 * @details 起始索引为负、且驱动既未提供 @c fb_setcolreg 也未提供
 *          @c fb_setcmap 时直接返回错误。驱动提供 @c fb_setcmap 时整体
 *          交给它处理；否则逐项调用 @c fb_setcolreg，遇到第一次失败即
 *          停止循环（返回值被忽略，仍以 @c rc 为准）。成功后调用
 *          @c fb_copy_cmap 把内容同步到 @c info->cmap，作为软件侧副本。
 *
 * @param[in] cmap 待下发的调色板
 * @param[in,out] info 目标帧缓冲信息，成功时其 @c cmap 被更新
 *
 * @return 0 表示成功，@c VMM_ERR_INVALID 表示参数或驱动能力无效
 */

int fb_set_cmap(struct frame_buffer_cmap *cmap, struct frame_buffer_info *info)
{
    int       i, start, rc = 0;
    uint16_t *red, *green, *blue, *transp;
    unsigned  hred, hgreen, hblue, htransp = 0xffff;

    red    = cmap->red;
    green  = cmap->green;
    blue   = cmap->blue;
    transp = cmap->transp;
    start  = cmap->start;

    if (start < 0 || (!info->fbops->fb_setcolreg && !info->fbops->fb_setcmap)) {
        return VMM_ERR_INVALID;
    }

    if (info->fbops->fb_setcmap) {
        rc = info->fbops->fb_setcmap(cmap, info);
    } else {
        for (i = 0; i < cmap->len; i++) {
            hred   = *red++;
            hgreen = *green++;
            hblue  = *blue++;

            if (transp) {
                htransp = *transp++;
            }

            if (info->fbops->fb_setcolreg(start++, hred, hgreen, hblue, htransp, info)) {
                break;
            }
        }
    }

    if (rc == 0) {
        fb_copy_cmap(cmap, &info->cmap);
    }

    return rc;
}

VMM_ERR_XPORT_SYMBOL(fb_set_cmap);

/**
 * @brief 取得给定表项规模对应的默认调色板
 *
 * @details 按 @p len 落入的区间返回内置的 2/4/8/16 色默认调色板，区间
 *          判定使用“小于等于”上界，因此大于 16 的 @p len 也返回 16 色
 *          调色板，调用者拷贝时由 @c fb_copy_cmap 按实际长度截断。
 *
 * @param[in] len 期望的调色板表项个数
 *
 * @return 指向只读默认调色板结构的常量指针
 */

const struct frame_buffer_cmap *fb_default_cmap(int len)
{
    if (len <= 2) {
        return &default_2_colors;
    }

    if (len <= 4) {
        return &default_4_colors;
    }

    if (len <= 8) {
        return &default_8_colors;
    }

    return &default_16_colors;
}

VMM_ERR_XPORT_SYMBOL(fb_default_cmap);

/**
 * @brief 就地反转所有内置默认调色板的颜色值
 *
 * @details 对 2/4/8/16 色默认调色板的 red/green/blue 数组逐项按位取反，
 *          用于反色显示模式。修改的是文件内静态数组，因此会持续影响
 *          之后所有通过 @c fb_default_cmap 获取默认调色板的调用者。
 *
 * @return 无
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void fb_invert_cmaps(void)
{
    unsigned i;

    for (i = 0; i < array_size(red2); i++) {
        red2[i]   = ~red2[i];
        green2[i] = ~green2[i];
        blue2[i]  = ~blue2[i];
    }

    for (i = 0; i < array_size(red4); i++) {
        red4[i]   = ~red4[i];
        green4[i] = ~green4[i];
        blue4[i]  = ~blue4[i];
    }

    for (i = 0; i < array_size(red8); i++) {
        red8[i]   = ~red8[i];
        green8[i] = ~green8[i];
        blue8[i]  = ~blue8[i];
    }

    for (i = 0; i < array_size(red16); i++) {
        red16[i]   = ~red16[i];
        green16[i] = ~green16[i];
        blue16[i]  = ~blue16[i];
    }
}

VMM_ERR_XPORT_SYMBOL(fb_invert_cmaps);
