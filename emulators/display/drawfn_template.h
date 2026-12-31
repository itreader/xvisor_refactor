/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file drawfn_template.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用水面（帧缓冲）像素格式转换模板头文件
 * @details 以 SURFACE_BITS（目标位深）、RGB/bgr 分量序与 ORDER 字节序为参数，
 *          依靠本文件自包含多轮展开，成批生成各“位深×字节序”组合的逐行绘制
 *          函数，并汇总为 drawfn_surface_fntable_<bits> 绘制函数分发表。
 *
 * The header has been largely adapted from QEMU sources:
 * hw/display/pl110_template.h
 *
 * Arm PrimeCell PL110 Color LCD Controller
 *
 * Copyright (c) 2005-2009 CodeSourcery.
 * Written by Paul Brook
 *
 * Framebuffer format conversion routines.
 *
 * The original code is licensed under the GPL.
 */

#ifndef bswap32
#ifdef CONFIG_CPU_LE
#define bswap32(x) vmm_cpu_to_be32(x) /**< 小端 CPU：按大端语义读出即完成 32 位字节序翻转 */
#endif
#ifdef CONFIG_CPU_BE
#define bswap32(x) vmm_cpu_to_le32(x) /**< 大端 CPU：按小端语义读出即完成 32 位字节序翻转 */
#endif
#endif

#ifndef glue
#define xglue(x, y) x##y       /**< 两级展开后把 x、y 拼接为单个记号 */
#define glue(x, y)  xglue(x, y) /**< 先展开宏参数再交给 xglue 拼接 */
#endif

#ifndef ORDER

#if SURFACE_BITS == 8
/* 目标位深 8：以 vmm_surface_write8 写入 1 字节像素，写指针前移 1 */
#define COPY_PIXEL(s, to, from)                                                                                                                      \
    vmm_surface_write8(s, to, from);                                                                                                                 \
    to++;
#elif SURFACE_BITS == 15 || SURFACE_BITS == 16
/* 目标位深 15/16：以 vmm_surface_write16 写入 2 字节像素，写指针前移 2 */
#define COPY_PIXEL(s, to, from)                                                                                                                      \
    vmm_surface_write16(s, (uint16_t *)to, from);                                                                                                    \
    to += 2;
#elif SURFACE_BITS == 24
/* 目标位深 24：按小端拆成 3 个字节逐次调用 vmm_surface_write8，写指针共前移 3 */
#define COPY_PIXEL(s, to, from)                                                                                                                      \
    vmm_surface_write8(s, to, from);                                                                                                                 \
    to++;                                                                                                                                            \
    vmm_surface_write8(s, to, (from) >> 8);                                                                                                          \
    to++;                                                                                                                                            \
    vmm_surface_write8(s, to, (from) >> 16);                                                                                                         \
    to++;
#elif SURFACE_BITS == 32
/* 目标位深 32：以 vmm_surface_write32 写入 4 字节像素，写指针前移 4 */
#define COPY_PIXEL(s, to, from)                                                                                                                      \
    vmm_surface_write32(s, (uint32_t *)to, from);                                                                                                    \
    to += 4;
#else
#error unknown bit depth
#endif

#undef RGB
/* bgr 分量序分支：BORDER=bgr，自包含展开 ORDER 0/1/2 三轮生成绘制函数 */
#define BORDER bgr
#define ORDER  0
#include "drawfn_template.h"
#define ORDER 1
#include "drawfn_template.h"
#define ORDER 2
#include "drawfn_template.h"
#undef BORDER
#define RGB
/* rgb 分量序分支：BORDER=rgb，再次自包含展开 ORDER 0/1/2 三轮 */
#define BORDER rgb
#define ORDER  0
#include "drawfn_template.h"
#define ORDER 1
#include "drawfn_template.h"
#define ORDER 2
#include "drawfn_template.h"
#undef BORDER

/** @brief 逐行绘制函数指针类型：s 目标表面、opaque 调色板等私有数据、d 目标行指针、src 源行指针、width 像素宽度、deststep 目标行跨距 */
typedef void (*drawfn)(struct vmm_surface *, void *, uint8_t *, const uint8_t *, int, int);

/** @brief 目标位深为 SURFACE_BITS 时的绘制函数分发表：按 3 种字节序（lblp/bbbp/lbbp）× 2 种分量序（bgr/rgb）× 8 种像素格式（1/2/4/8/16_555/32/16/12 bpp）排列 */
drawfn glue(drawfn_surface_fntable_, SURFACE_BITS)[DRAWFN_FNTABLE_SIZE] = {
    glue(drawfn_line1_lblp_bgr, SURFACE_BITS),  glue(drawfn_line2_lblp_bgr, SURFACE_BITS),      glue(drawfn_line4_lblp_bgr, SURFACE_BITS),
    glue(drawfn_line8_lblp_bgr, SURFACE_BITS),  glue(drawfn_line16_555_lblp_bgr, SURFACE_BITS), glue(drawfn_line32_lblp_bgr, SURFACE_BITS),
    glue(drawfn_line16_lblp_bgr, SURFACE_BITS), glue(drawfn_line12_lblp_bgr, SURFACE_BITS),

    glue(drawfn_line1_bbbp_bgr, SURFACE_BITS),  glue(drawfn_line2_bbbp_bgr, SURFACE_BITS),      glue(drawfn_line4_bbbp_bgr, SURFACE_BITS),
    glue(drawfn_line8_bbbp_bgr, SURFACE_BITS),  glue(drawfn_line16_555_bbbp_bgr, SURFACE_BITS), glue(drawfn_line32_bbbp_bgr, SURFACE_BITS),
    glue(drawfn_line16_bbbp_bgr, SURFACE_BITS), glue(drawfn_line12_bbbp_bgr, SURFACE_BITS),

    glue(drawfn_line1_lbbp_bgr, SURFACE_BITS),  glue(drawfn_line2_lbbp_bgr, SURFACE_BITS),      glue(drawfn_line4_lbbp_bgr, SURFACE_BITS),
    glue(drawfn_line8_lbbp_bgr, SURFACE_BITS),  glue(drawfn_line16_555_lbbp_bgr, SURFACE_BITS), glue(drawfn_line32_lbbp_bgr, SURFACE_BITS),
    glue(drawfn_line16_lbbp_bgr, SURFACE_BITS), glue(drawfn_line12_lbbp_bgr, SURFACE_BITS),

    glue(drawfn_line1_lblp_rgb, SURFACE_BITS),  glue(drawfn_line2_lblp_rgb, SURFACE_BITS),      glue(drawfn_line4_lblp_rgb, SURFACE_BITS),
    glue(drawfn_line8_lblp_rgb, SURFACE_BITS),  glue(drawfn_line16_555_lblp_rgb, SURFACE_BITS), glue(drawfn_line32_lblp_rgb, SURFACE_BITS),
    glue(drawfn_line16_lblp_rgb, SURFACE_BITS), glue(drawfn_line12_lblp_rgb, SURFACE_BITS),

    glue(drawfn_line1_bbbp_rgb, SURFACE_BITS),  glue(drawfn_line2_bbbp_rgb, SURFACE_BITS),      glue(drawfn_line4_bbbp_rgb, SURFACE_BITS),
    glue(drawfn_line8_bbbp_rgb, SURFACE_BITS),  glue(drawfn_line16_555_bbbp_rgb, SURFACE_BITS), glue(drawfn_line32_bbbp_rgb, SURFACE_BITS),
    glue(drawfn_line16_bbbp_rgb, SURFACE_BITS), glue(drawfn_line12_bbbp_rgb, SURFACE_BITS),

    glue(drawfn_line1_lbbp_rgb, SURFACE_BITS),  glue(drawfn_line2_lbbp_rgb, SURFACE_BITS),      glue(drawfn_line4_lbbp_rgb, SURFACE_BITS),
    glue(drawfn_line8_lbbp_rgb, SURFACE_BITS),  glue(drawfn_line16_555_lbbp_rgb, SURFACE_BITS), glue(drawfn_line32_lbbp_rgb, SURFACE_BITS),
    glue(drawfn_line16_lbbp_rgb, SURFACE_BITS), glue(drawfn_line12_lbbp_rgb, SURFACE_BITS),
};

/* 分发表生成完毕，清理位深与像素复制宏，恢复自包含展开前提 */
#undef SURFACE_BITS
#undef COPY_PIXEL

#else

#if ORDER == 0
#define NAME glue(glue(lblp_, BORDER), SURFACE_BITS) /**< ORDER 0：函数名后缀 lblp_<bgr|rgb><位深>（长像素在前） */
#ifdef CONFIG_CPU_BE
#define SWAP_WORDS 1                                 /**< 大端 CPU 下该字节序需逐 32 位字翻转 */
#endif
#elif ORDER == 1
#define NAME glue(glue(bbbp_, BORDER), SURFACE_BITS) /**< ORDER 1：函数名后缀 bbbp_<bgr|rgb><位深>（字节反序） */
#ifndef CONFIG_CPU_BE
#define SWAP_WORDS 1                                 /**< 小端 CPU 下该字节序需逐 32 位字翻转 */
#endif
#else
#define SWAP_PIXELS 1                                /**< ORDER 2：像素在字内按逆序取位 */
#define NAME        glue(glue(lbbp_, BORDER), SURFACE_BITS) /**< ORDER 2：函数名后缀 lbbp_<bgr|rgb><位深> */
#ifdef CONFIG_CPU_BE
#define SWAP_WORDS 1                                 /**< 大端 CPU 下该字节序需逐 32 位字翻转 */
#endif
#endif

/** @name FN 组展开辅助宏：按 2/4/8 个一组重复展开像素复制调用
 * @{ */
#define FN_2(x, y) FN(x, y) FN(x + 1, y)      /**< 展开 2 个像素的 FN 调用 */
#define FN_4(x, y) FN_2(x, y) FN_2(x + 2, y)  /**< 经 FN_2 展开 4 个像素的 FN 调用 */
#define FN_8(y)    FN_4(0, y) FN_4(4, y)      /**< 经 FN_4 展开 8 个像素的 FN 调用 */
/** @} */

/**
 * @brief 1bpp 索引色行绘制函数（模板生成：drawfn_line1_<字节序>_<分量序>_<位深>）
 * @details 每轮读取一个 32 位源字，用 FN/FN_8 逐位取 0/1 索引查调色板复制像素，
 *          每轮处理 32 个像素；SWAP_PIXELS 时字节内按高位在前取位，SWAP_WORDS 时
 *          按 24/16/8/0 的字节顺序处理。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，按 uint32_t 数组使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 32，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line1_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t *palette = opaque;
    uint32_t  data;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_PIXELS
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> (y + 7 - (x))) & 1]); /**< 逆序：取字节内第 (7-x) 位作为调色板索引 */
#else
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> ((x) + y)) & 1]);     /**< 正序：取字内第 (x+y) 位作为调色板索引 */
#endif
#ifdef SWAP_WORDS
        FN_8(24)
        FN_8(16)
        FN_8(8)
        FN_8(0)
#else
        FN_8(0)
        FN_8(8)
        FN_8(16)
        FN_8(24)
#endif
#undef FN
        width -= 32;
        src += 4;
    }
}

/**
 * @brief 2bpp 索引色行绘制函数（模板生成：drawfn_line2_<字节序>_<分量序>_<位深>）
 * @details 每轮读取一个 32 位源字，以 2 位为组取索引（掩码 3）查 4 色调色板，
 *          每轮处理 16 个像素；SWAP_PIXELS/SWAP_WORDS 控制取位与字节处理顺序。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，按 uint32_t 数组使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 16，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line2_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t *palette = opaque;
    uint32_t  data;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_PIXELS
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> (y + 6 - (x) * 2)) & 3]); /**< 逆序：取字节内第 (6-x*2) 起的 2 位索引 */
#else
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> ((x) * 2 + y)) & 3]);     /**< 正序：取字内第 (x*2+y) 起的 2 位索引 */
#endif
#ifdef SWAP_WORDS
        FN_4(0, 24)
        FN_4(0, 16)
        FN_4(0, 8)
        FN_4(0, 0)
#else
        FN_4(0, 0)
        FN_4(0, 8)
        FN_4(0, 16)
        FN_4(0, 24)
#endif
#undef FN
        width -= 16;
        src += 4;
    }
}

/**
 * @brief 4bpp 索引色行绘制函数（模板生成：drawfn_line4_<字节序>_<分量序>_<位深>）
 * @details 每轮读取一个 32 位源字，以 4 位为组取索引（掩码 0xF）查 16 色调色板，
 *          每轮处理 8 个像素；SWAP_PIXELS/SWAP_WORDS 控制取位与字节处理顺序。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，按 uint32_t 数组使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 8，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line4_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t *palette = opaque;
    uint32_t  data;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_PIXELS
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> (y + 4 - (x) * 4)) & 0xf]); /**< 逆序：取字节内第 (4-x*4) 起的 4 位索引 */
#else
#define FN(x, y) COPY_PIXEL(s, d, palette[(data >> ((x) * 4 + y)) & 0xf]);     /**< 正序：取字内第 (x*4+y) 起的 4 位索引 */
#endif
#ifdef SWAP_WORDS
        FN_2(0, 24)
        FN_2(0, 16)
        FN_2(0, 8)
        FN_2(0, 0)
#else
        FN_2(0, 0)
        FN_2(0, 8)
        FN_2(0, 16)
        FN_2(0, 24)
#endif
#undef FN
        width -= 8;
        src += 4;
    }
}

/**
 * @brief 8bpp 索引色行绘制函数（模板生成：drawfn_line8_<字节序>_<分量序>_<位深>）
 * @details 每轮读取一个 32 位源字，按字节取 8 位索引（掩码 0xFF）查 256 色调色板，
 *          每轮处理 4 个像素；SWAP_WORDS 时按 24/16/8/0 的字节顺序处理。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，按 uint32_t 数组使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 4，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line8_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t *palette = opaque;
    uint32_t  data;

    while (width > 0) {
        data = *(uint32_t *)src;
#define FN(x) COPY_PIXEL(s, d, palette[(data >> (x)) & 0xff]); /**< 取字内第 x 位起的 8 位作为调色板索引 */
#ifdef SWAP_WORDS
        FN(24)
        FN(16)
        FN(8)
        FN(0)
#else
        FN(0)
        FN(8)
        FN(16)
        FN(24)
#endif
#undef FN
        width -= 4;
        src += 4;
    }
}

/**
 * @brief RGB565 真彩色行绘制函数（模板生成：drawfn_line16_<字节序>_<分量序>_<位深>）
 * @details 每轮从 32 位源字中连续解出两个 5-6-5 像素：低位/高位分量掩码 0x1F 左移
 *          3 位、绿色掩码 0x3F 左移 2 位补齐到 8 位精度，经
 *          rgb_to_pixel<SURFACE_BITS>() 合成目标格式写入；SWAP_WORDS 时先翻转字
 *          节序；RGB 未定义（bgr）时 LSB/MSB 分别指向 b/r，否则指向 r/b。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，真彩色格式不使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 2，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line16_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t data;
    uint32_t r, g, b;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_WORDS
        data = bswap32(data);
#endif
        /* 低位/高位分量宏随分量序切换：rgb 序 LSB=r、MSB=b；bgr 序反之 */
#ifdef RGB
#define LSB r
#define MSB b
#else
#define LSB b
#define MSB r
#endif
#if 0
        LSB = data & 0x1f;
        data >>= 5;
        g = data & 0x3f;
        data >>= 6;
        MSB = data & 0x1f;
        data >>= 5;
#else
        LSB = (data & 0x1f) << 3;
        data >>= 5;
        g = (data & 0x3f) << 2;
        data >>= 6;
        MSB = (data & 0x1f) << 3;
        data >>= 5;
#endif
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
        LSB = (data & 0x1f) << 3;
        data >>= 5;
        g = (data & 0x3f) << 2;
        data >>= 6;
        MSB = (data & 0x1f) << 3;
        data >>= 5;
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
#undef MSB
#undef LSB
        width -= 2;
        src += 4;
    }
}

/**
 * @brief RGB8888（32 位）真彩色行绘制函数（模板生成：drawfn_line32_<字节序>_<分量序>_<位深>）
 * @details 每轮读取一个 32 位源字即一个像素，按 8 位段拆出 R/G/B（不翻转时字节
 *          顺序为 LSB、G、MSB；SWAP_WORDS 时按 24/16/8 位段反向拆解），经
 *          rgb_to_pixel<SURFACE_BITS>() 合成目标格式写入；LSB/MSB 宏随 RGB 定义
 *          在 r/b 间切换。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，真彩色格式不使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 1，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line32_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    uint32_t data;
    uint32_t r, g, b;

    while (width > 0) {
        data = *(uint32_t *)src;
        /* 低位/高位分量宏随分量序切换：rgb 序 LSB=r、MSB=b；bgr 序反之 */
#ifdef RGB
#define LSB r
#define MSB b
#else
#define LSB b
#define MSB r
#endif
#ifndef SWAP_WORDS
        LSB = data & 0xff;
        g   = (data >> 8) & 0xff;
        MSB = (data >> 16) & 0xff;
#else
        LSB = (data >> 24) & 0xff;
        g   = (data >> 16) & 0xff;
        MSB = (data >> 8) & 0xff;
#endif
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
#undef MSB
#undef LSB
        width--;
        src += 4;
    }
}

/**
 * @brief RGB555 真彩色行绘制函数（模板生成：drawfn_line16_555_<字节序>_<分量序>_<位深>）
 * @details 每轮从 32 位源字中连续解出两个 5-5-5 像素：三段各以掩码 0x1F 提取并
 *          左移 3 位补齐到 8 位精度，第 16 位亮度位忽略不用，经
 *          rgb_to_pixel<SURFACE_BITS>() 合成目标格式写入；SWAP_WORDS 时先翻转
 *          字节序，LSB/MSB 宏随 RGB 定义在 r/b 间切换。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，真彩色格式不使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 2，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line16_555_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    /* RGB555 格式：每像素另带 1 位亮度位，本实现忽略该位 */
    uint32_t data;
    uint32_t r, g, b;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_WORDS
        data = bswap32(data);
#endif
        /* 低位/高位分量宏随分量序切换：rgb 序 LSB=r、MSB=b；bgr 序反之 */
#ifdef RGB
#define LSB r
#define MSB b
#else
#define LSB b
#define MSB r
#endif
        LSB = (data & 0x1f) << 3;
        data >>= 5;
        g = (data & 0x1f) << 3;
        data >>= 5;
        MSB = (data & 0x1f) << 3;
        data >>= 5;
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
        LSB = (data & 0x1f) << 3;
        data >>= 5;
        g = (data & 0x1f) << 3;
        data >>= 5;
        MSB = (data & 0x1f) << 3;
        data >>= 6;
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
#undef MSB
#undef LSB
        width -= 2;
        src += 4;
    }
}

/**
 * @brief RGB444 真彩色行绘制函数（模板生成：drawfn_line12_<字节序>_<分量序>_<位深>）
 * @details 每轮从 32 位源字中连续解出两个 4-4-4 像素：三段各以掩码 0xF 提取并
 *          左移 4 位补齐到 8 位精度，解完 MSB 后右移 8 位跳过该半字高 4 位的
 *          填充 0（即低 12 位为像素、高 4 位填充），经 rgb_to_pixel<SURFACE_BITS>()
 *          合成目标格式写入；SWAP_WORDS 时先翻转字节序。
 * @param s 目标帧缓冲表面 [in]
 * @param opaque 调色板指针 [in]，真彩色格式不使用
 * @param d 目标行写指针 [in,out]，由 COPY_PIXEL 依目标位深前移
 * @param src 源行读指针 [in,out]，每轮前进 4 字节
 * @param width 剩余像素宽度 [in]，每轮减 2，小于等于 0 时结束
 * @param deststep 目标行跨距 [in]，本实现未使用
 */
static void glue(drawfn_line12_, NAME)(struct vmm_surface *s, void *opaque, uint8_t *d, const uint8_t *src, int width, int deststep)
{
    /* RGB444 格式：每个半字的高 4 位恒为填充 0 */
    uint32_t data;
    uint32_t r, g, b;

    while (width > 0) {
        data = *(uint32_t *)src;
#ifdef SWAP_WORDS
        data = bswap32(data);
#endif
        /* 低位/高位分量宏随分量序切换：rgb 序 LSB=r、MSB=b；bgr 序反之 */
#ifdef RGB
#define LSB r
#define MSB b
#else
#define LSB b
#define MSB r
#endif
        LSB = (data & 0xf) << 4;
        data >>= 4;
        g = (data & 0xf) << 4;
        data >>= 4;
        MSB = (data & 0xf) << 4;
        data >>= 8;
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
        LSB = (data & 0xf) << 4;
        data >>= 4;
        g = (data & 0xf) << 4;
        data >>= 4;
        MSB = (data & 0xf) << 4;
        data >>= 8;
        COPY_PIXEL(s, d, glue(rgb_to_pixel, SURFACE_BITS)(r, g, b));
#undef MSB
#undef LSB
        width -= 2;
        src += 4;
    }
}

/* 清理本轮展开使用的字节序/命名临时宏，供下一轮自包含展开复用 */
#undef SWAP_PIXELS
#undef NAME
#undef SWAP_WORDS
#undef ORDER

#endif
