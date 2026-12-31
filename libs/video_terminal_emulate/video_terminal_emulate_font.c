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
 * @file video_terminal_emulate_font.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 视频终端仿真所用字体数据库
 */

/*
 * linux/drivers/video/fonts.c -- `Soft' font definitions
 *
 *    Created 1995 by Geert Uytterhoeven
 *    Rewritten 1998 by Martin Mares <mj@ucw.cz>
 *
 *  2001 - Documented with DocBook
 *  - Brad Douglas <brad@neruo.com>
 *
 * This file is subject to the terms and conditions of the GNU General Public
 * License.  See the file COPYING in the main directory of this archive
 * for more details.
 */

#include <libs/stringlib.h>
#include <libs/video_terminal_emulate_font.h>
#include <vmm_macros.h>
#include <vmm_modules.h>

#define VIDEO_TERMINAL_EMULATE_NO_FONTS

static const struct video_terminal_emulate_font *fonts[] = {
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_8x8
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_vga_8x8,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_8x16
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_vga_8x16,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_6x11
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_vga_6x11,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_7x14
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_7x14,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_SUN8x16
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_sun_8x16,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_SUN12x22
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_sun_12x22,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_10x18
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_10x18,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_ACORN_8x8
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_acorn_8x8,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_PEARL_8x8
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_pearl_8x8,
#endif
#ifdef CONFIG_VIDEO_TERMINAL_EMULATE_FONT_MINI_4x6
#undef VIDEO_TERMINAL_EMULATE_NO_FONTS
    &font_mini_4x6,
#endif
};

#define num_fonts array_size(fonts)

#ifdef VIDEO_TERMINAL_EMULATE_NO_FONTS
#error No fonts configured for video_terminal_emulate.
#endif

/**
 * @brief 按名称查找已注册的字体
 * @details 在编译期生成的字体表 fonts[] 中按表项顺序逐个比较
 *          fonts[i]->name 与 name，返回第一个名字完全相同的字体。
 *          表中只包含被配置项选中的字体，因此某个字体能否被找到
 *          取决于编译配置而非本函数。
 * @param[in] name 字体名称字符串（如 "VGA8x16"），需以 '\0' 结尾
 * @return 找到时返回该字体的只读描述结构，未找到时返回 NULL
 */

const struct video_terminal_emulate_font *video_terminal_emulate_find_font(const char *name)
{
    uint32_t i;

    for (i = 0; i < num_fonts; i++) {
        if (!strcmp(fonts[i]->name, name)) {
            return fonts[i];
        }
    }

    return NULL;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_find_font);

/**
 * @brief 为给定屏幕尺寸挑选最合适的默认字体
 * @details 对 fonts[] 中的每个字体计算一个整型评分 c：
 *          1) 以字体自带的偏好值 pref 作为基础分；
 *          2) 若「屏高小于 400 像素」与「字体高度不超过 8 像素」同真
 *             或同假，则加 1000 分，即低分辨率屏优先选小字号，高分辨率
 *             屏优先选大字号；
 *          3) 若请求的宽度/高度位图分别包含该字体的宽度和高度
 *             （font_w 的第 width-1 位、font_h 的第 height-1 位为 1），
 *             再加 1000 分，即优先选用调用者支持的尺寸。
 *          取得分最高者返回；xres 仅参与 mc68000 平台上的特例判断，
 *          其余平台只看 yres。
 * @param[in] xres   屏幕水平分辨率（像素）
 * @param[in] yres   屏幕垂直分辨率（像素）
 * @param[in] font_w 支持的字体宽度位图，第 n 位对应宽度 n+1（1~32）
 * @param[in] font_h 支持的字体高度位图，第 n 位对应高度 n+1（1~32）
 * @return 评分最高的字体描述结构；字体表为空时返回 NULL
 * @note 位图按 1<<(f->width-1) 取值，若字体宽度大于 32 将产生未定义的
 *       移位行为，当前内置字体宽度均远小于 32，属代码现状，本批仅登记不改。
 */

const struct video_terminal_emulate_font *video_terminal_emulate_get_default_font(int xres, int yres, uint32_t font_w, uint32_t font_h)
{
    int                                       i, c, cc;
    const struct video_terminal_emulate_font *f, *g;

    g  = NULL;
    cc = -10000;

    for (i = 0; i < num_fonts; i++) {
        f = fonts[i];
        c = f->pref;
#if defined(__mc68000__)
#ifdef CONFIG_FONT_PEARL_8x8

        if (MACH_IS_AMIGA && f->idx == PEARL8x8_IDX) {
            c = 100;
        }

#endif
#ifdef CONFIG_FONT_6x11

        if (MACH_IS_MAC && xres < 640 && f->idx == VGA6x11_IDX) {
            c = 100;
        }

#endif
#endif

        if ((yres < 400) == (f->height <= 8)) {
            c += 1000;
        }

        if ((font_w & (1 << (f->width - 1))) && (font_h & (1 << (f->height - 1)))) {
            c += 1000;
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (c > cc) {
            cc = c;
            g  = f;
        }
    }

    return g;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_get_default_font);
