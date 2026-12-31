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
 * @file fbcvt.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VESA(TM) Coordinated Video Timings
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/fbcvt.c
 *
 * Copyright (C) 2005 Antonino Daplas <adaplas@pol.net>
 *
 *      Based from the VESA(TM) Coordinated Video Timing Generator by
 *      Graham Loveridge April 9, 2003 available at
 *      http://www.elo.utfsm.cl/~elo212/docs/CVTd6r1.xls
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define FB_CVT_CELLSIZE           8
#define FB_CVT_GTF_C              40
#define FB_CVT_GTF_J              20
#define FB_CVT_GTF_K              128
#define FB_CVT_GTF_M              600
#define FB_CVT_MIN_VSYNC_BP       550
#define FB_CVT_MIN_VPORCH         3
#define FB_CVT_MIN_BPORCH         6

#define FB_CVT_RB_MIN_VBLANK      460
#define FB_CVT_RB_HBLANK          160
#define FB_CVT_RB_V_FPORCH        3

#define FB_CVT_FLAG_REDUCED_BLANK 1
#define FB_CVT_FLAG_MARGINS       2
#define FB_CVT_FLAG_INTERLACED    4

struct fb_cvt_data {
    uint32_t xres;
    uint32_t yres;
    uint32_t refresh;
    uint32_t f_refresh;
    uint32_t pixclock;
    uint32_t hperiod;
    uint32_t hblank;
    uint32_t hfreq;
    uint32_t htotal;
    uint32_t vtotal;
    uint32_t vsync;
    uint32_t hsync;
    uint32_t h_front_porch;
    uint32_t h_back_porch;
    uint32_t v_front_porch;
    uint32_t v_back_porch;
    uint32_t h_margin;
    uint32_t v_margin;
    uint32_t interlace;
    uint32_t aspect_ratio;
    uint32_t active_pixels;
    uint32_t flags;
    uint32_t status;
};

static const unsigned char fb_cvt_vbi_tab[] = {
    4, /* 4:3      */
    5, /* 16:9     */
    6, /* 16:10    */
    7, /* 5:4      */
    7, /* 15:9     */
    8, /* reserved */
    9, /* reserved */
    10 /* custom   */
};

/**
 * @brief 估算行周期（单位为 1/1000 行周期）
 *
 * @details 以一帧的总时间 1e9/f_refresh 纳秒为基数，减去垂直消隐所占的
 *          时间（普通模式取 550us 最小垂直同步/后沿，缩减消隐模式取
 *          460us 最小垂直消隐），再除以每帧的总行数（含上下边距并按
 *          隔行系数折算）得到单行周期。返回值乘以 1000 便于后续整数
 *          运算保持精度。
 *
 * @param[in] cvt CVT 计算上下文，需已填好 @c f_refresh、@c yres、
 *                @c v_margin、@c interlace 和 @c flags 等字段
 *
 * @return 行周期 × 1000（单位：1/1000 行周期）
 */
static uint32_t fb_cvt_hperiod(struct fb_cvt_data *cvt)
{
    uint32_t num = udiv32(1000000000, cvt->f_refresh);
    uint32_t den;

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        num -= FB_CVT_RB_MIN_VBLANK * 1000;
        den = 2 * (udiv32(cvt->yres, cvt->interlace) + 2 * cvt->v_margin);
    } else {
        num -= FB_CVT_MIN_VSYNC_BP * 1000;
        den = 2 * (udiv32(cvt->yres, cvt->interlace) + cvt->v_margin * 2 + FB_CVT_MIN_VPORCH + cvt->interlace / 2);
    }

    return 2 * udiv32(num, den);
}

/**
 * @brief 计算理想的水平占空比 ×1000
 *
 * @details 由 GTF 常数 C'、M' 与估算行周期按公式
 *          @c (1000*C' - M'*hperiod/1000)/256 求出理想占空比，结果以
 *          千分之一为单位表示水平有效区占整行的比例。
 *
 * @param[in] cvt CVT 计算上下文，需已算出 @c hperiod
 *
 * @return 理想占空比 ×1000
 */
static uint32_t fb_cvt_ideal_duty_cycle(struct fb_cvt_data *cvt)
{
    uint32_t c_prime      = (FB_CVT_GTF_C - FB_CVT_GTF_J) * (FB_CVT_GTF_K) + 256 * FB_CVT_GTF_J;
    uint32_t m_prime      = (FB_CVT_GTF_K * FB_CVT_GTF_M);
    uint32_t h_period_est = cvt->hperiod;

    return (1000 * c_prime - ((m_prime * h_period_est) / 1000)) / 256;
}

/**
 * @brief 计算水平消隐像素数
 *
 * @details 缩减消隐模式固定取 160 像素；普通模式按理想占空比反推：
 *          占空比低于 20% 时按最低 20% 计算，否则按
 *          @c active*D/(100000-D) 计算（D 为千分比）。最后把结果向下
 *          对齐到 2 个单元（16 像素）的整数倍。
 *
 * @param[in] cvt CVT 计算上下文，需已算出 @c active_pixels 与 @c hperiod
 *
 * @return 水平消隐像素数（已按单元大小对齐）
 */

static uint32_t fb_cvt_hblank(struct fb_cvt_data *cvt)
{
    uint32_t hblank = 0;

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        hblank = FB_CVT_RB_HBLANK;
    } else {
        uint32_t ideal_duty_cycle = fb_cvt_ideal_duty_cycle(cvt);
        uint32_t active_pixels    = cvt->active_pixels;

        if (ideal_duty_cycle < 20000) {
            hblank = (active_pixels * 20000) / (100000 - 20000);
        } else {
            hblank = udiv32((active_pixels * ideal_duty_cycle), (100000 - ideal_duty_cycle));
        }
    }

    hblank &= ~((2 * FB_CVT_CELLSIZE) - 1);

    return hblank;
}

/**
 * @brief 计算水平同步脉冲宽度
 *
 * @details 缩减消隐模式固定为 32 像素；普通模式取行总像素的 8%
 *          （@c 8*htotal/100）。结果都向下对齐到单元大小 8 像素。
 *
 * @param[in] cvt CVT 计算上下文，普通模式需已算出 @c htotal
 *
 * @return 水平同步脉冲宽度（像素）
 */

static uint32_t fb_cvt_hsync(struct fb_cvt_data *cvt)
{
    uint32_t hsync;

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        hsync = 32;
    } else {
        hsync = (FB_CVT_CELLSIZE * cvt->htotal) / 100;
    }

    hsync &= ~(FB_CVT_CELLSIZE - 1);
    return hsync;
}

/**
 * @brief 计算垂直消隐行数
 *
 * @details 缩减消隐模式以 460us 最小垂直消隐除以行周期再加 1 行；普通
 *          模式以 550us 最小同步/后沿时间折算后再加最小前廊。得到的结果
 *          还要与“同步宽度 + 最小后廊 + 最小前廊”的硬性下限比较，取
 *          两者较大值，避免消隐区不足以容纳同步脉冲。
 *
 * @param[in] cvt CVT 计算上下文，需已算出 @c hperiod 与 @c vsync
 *
 * @return 垂直消隐行数
 */

static uint32_t fb_cvt_vbi_lines(struct fb_cvt_data *cvt)
{
    uint32_t vbi_lines, min_vbi_lines, act_vbi_lines;

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        vbi_lines     = udiv32((1000 * FB_CVT_RB_MIN_VBLANK), cvt->hperiod) + 1;
        min_vbi_lines = FB_CVT_RB_V_FPORCH + cvt->vsync + FB_CVT_MIN_BPORCH;

    } else {
        vbi_lines     = udiv32((FB_CVT_MIN_VSYNC_BP * 1000), cvt->hperiod) + 1 + FB_CVT_MIN_VPORCH;
        min_vbi_lines = cvt->vsync + FB_CVT_MIN_BPORCH + FB_CVT_MIN_VPORCH;
    }

    if (vbi_lines < min_vbi_lines) {
        act_vbi_lines = min_vbi_lines;
    } else {
        act_vbi_lines = vbi_lines;
    }

    return act_vbi_lines;
}

/**
 * @brief 计算每帧总行数
 *
 * @details 在有效行数（按隔行系数折算）基础上叠加上下边距、隔行补偿
 *          与垂直消隐行数；最后用按位或保证在隔行模式下总行数为奇数
 *          （隔行要求半帧行数为整数）。
 *
 * @param[in] cvt CVT 计算上下文，需已算出 @c yres、@c v_margin、
 *                @c interlace 与 @c vsync
 *
 * @return 每帧总行数
 */

static uint32_t fb_cvt_vtotal(struct fb_cvt_data *cvt)
{
    uint32_t vtotal = udiv32(cvt->yres, cvt->interlace);

    vtotal += 2 * cvt->v_margin + cvt->interlace / 2 + fb_cvt_vbi_lines(cvt);
    vtotal |= cvt->interlace / 2;

    return vtotal;
}

/**
 * @brief 计算像素时钟频率
 *
 * @details 缩减消隐模式用 @c f_refresh*vtotal*htotal/1000 直接算出 kHz
 *          值；普通模式用 @c htotal*1000000/hperiod 换算。随后把结果
 *          向下取整到 250kHz 的整数倍，再乘 1000 换算成 Hz 返回。
 *
 * @param[in] cvt CVT 计算上下文，需已算出 @c htotal、@c vtotal、
 *                @c f_refresh 与 @c hperiod
 *
 * @return 像素时钟（Hz，250kHz 对齐）
 */

static uint32_t fb_cvt_pixclock(struct fb_cvt_data *cvt)
{
    uint32_t pixclock;

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        pixclock = (cvt->f_refresh * cvt->vtotal * cvt->htotal) / 1000;
    } else {
        pixclock = udiv32((cvt->htotal * 1000000), cvt->hperiod);
    }

    pixclock /= 250;
    pixclock *= 250;
    pixclock *= 1000;

    return pixclock;
}

/**
 * @brief 判定分辨率对应的 CVT 标准宽高比
 *
 * @details 依次按 4:3、16:9、16:10、5:4、15:9 精确整除关系匹配，
 *          命中即返回对应的编号（0..4，与 @c fb_cvt_vbi_tab 下标对应）。
 *          都不匹配时打印提示、返回保留编号 7（自定义），并把
 *          @c cvt->status 置 1 表示非标准时序。
 *
 * @param[in,out] cvt CVT 计算上下文，非标准时会写 @c status
 *
 * @return 宽高比编号 0..4，7 表示非 CVT 标准
 */

static uint32_t fb_cvt_aspect_ratio(struct fb_cvt_data *cvt)
{
    uint32_t xres   = cvt->xres;
    uint32_t yres   = cvt->yres;
    uint32_t aspect = -1;

    if (xres == (yres * 4) / 3 && !((yres * 4) % 3)) {
        aspect = 0;
    } else if (xres == (yres * 16) / 9 && !((yres * 16) % 9)) {
        aspect = 1;
    } else if (xres == (yres * 16) / 10 && !((yres * 16) % 10)) {
        aspect = 2;
    } else if (xres == (yres * 5) / 4 && !((yres * 5) % 4)) {
        aspect = 3;
    } else if (xres == (yres * 15) / 9 && !((yres * 15) % 9)) {
        aspect = 4;
    } else {
        vmm_printf("fbcvt: Aspect ratio not CVT standard\n");
        aspect      = 7;
        cvt->status = 1;
    }

    return aspect;
}

/**
 * @brief 按 CVT 命名规则打印模式名称
 *
 * @details 先以兆像素（保留三位小数）描述分辨率与刷新率，非标准时序
 *          直接输出 "Not a CVT standard" 形式；标准时序则依次拼接兆像素
 *          整数部分、".xxxM"、宽高比字符（3/4/9/A）以及缩减消隐时的
 *          "-R" 后缀，最后整行打印。缓冲区从堆上申请 256 字节，申请失败
 *          时静默返回。
 *
 * @param[in] cvt CVT 计算上下文
 *
 * @return 无
 */

static void fb_cvt_print_name(struct fb_cvt_data *cvt)
{
    uint32_t pixcount, pixcount_mod;
    int      cnt = 255, offset = 0, read = 0;
    char    *buf = vmm_zalloc(256);

    if (!buf) {
        return;
    }

    pixcount     = (cvt->xres * udiv32(cvt->yres, cvt->interlace)) / 1000000;
    pixcount_mod = (cvt->xres * udiv32(cvt->yres, cvt->interlace)) % 1000000;
    pixcount_mod /= 1000;

    read = vmm_snprintf(buf + offset, cnt, "fbcvt: %dx%d@%d: CVT Name - ", cvt->xres, cvt->yres, cvt->refresh);
    offset += read;
    cnt -= read;

    if (cvt->status) {
        vmm_snprintf(
            buf + offset, cnt,
            "Not a CVT standard - %d.%03d Mega "
            "Pixel Image\n",
            pixcount, pixcount_mod);
    } else {
        if (pixcount) {
            read = vmm_snprintf(buf + offset, cnt, "%d", pixcount);
            cnt -= read;
            offset += read;
        }

        read = vmm_snprintf(buf + offset, cnt, ".%03dM", pixcount_mod);
        cnt -= read;
        offset += read;

        if (cvt->aspect_ratio == 0) {
            read = vmm_snprintf(buf + offset, cnt, "3");
        } else if (cvt->aspect_ratio == 3) {
            read = vmm_snprintf(buf + offset, cnt, "4");
        } else if (cvt->aspect_ratio == 1 || cvt->aspect_ratio == 4) {
            read = vmm_snprintf(buf + offset, cnt, "9");
        } else if (cvt->aspect_ratio == 2) {
            read = vmm_snprintf(buf + offset, cnt, "A");
        } else {
            read = 0;
        }

        cnt -= read;
        offset += read;

        if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
            read = vmm_snprintf(buf + offset, cnt, "-R");
            cnt -= read;
            offset += read;
        }
    }

    vmm_printf("%s\n", buf);
    vmm_free(buf);
}

/**
 * @brief 把 CVT 计算结果写回显示模式结构
 *
 * @details 填充刷新率、像素时钟（由 Hz 换算成皮秒）、四个边距与两个
 *          同步宽度；同步极性先清除两个 HIGH_ACT 位，缩减消隐模式置
 *          水平正极性，否则置垂直正极性。@c xres/@c yres 不改动。
 *
 * @param[in] cvt 已算出全部时序参数的 CVT 上下文
 * @param[in,out] mode 待填充的显示模式
 *
 * @return 无
 */

static void fb_cvt_convert_to_mode(struct fb_cvt_data *cvt, struct fb_videomode *mode)
{
    mode->refresh      = cvt->f_refresh;
    mode->pixclock     = KHZ2PICOS(cvt->pixclock / 1000);
    mode->left_margin  = cvt->h_back_porch;
    mode->right_margin = cvt->h_front_porch;
    mode->hsync_len    = cvt->hsync;
    mode->upper_margin = cvt->v_back_porch;
    mode->lower_margin = cvt->v_front_porch;
    mode->vsync_len    = cvt->vsync;

    mode->sync &= ~(FB_SYNC_HOR_HIGH_ACT | FB_SYNC_VERT_HIGH_ACT);

    if (cvt->flags & FB_CVT_FLAG_REDUCED_BLANK) {
        mode->sync |= FB_SYNC_HOR_HIGH_ACT;
    } else {
        mode->sync |= FB_SYNC_VERT_HIGH_ACT;
    }
}

/**
 * @brief 按 VESA CVT 规则计算一套显示时序
 *
 * @details 以 @p mode 中预填的 @c xres/@c yres/@c refresh/@c vmode 为输入，
 *          依次求出宽高比、行周期、垂直同步宽度、总行数、水平消隐与
 *          同步宽度、像素时钟及前后廊，再把结果回填到 @p mode。隔行模式
 *          下内部按半帧计算、@c f_refresh 加倍，填回的 @c refresh 为场频。
 *          输入为 0 时打印错误并返回 1；刷新率不是 50/60/70/85Hz、
 *          缩减消隐却非 60Hz、或宽高比非标准时仅告警并把内部 @c status
 *          置 1，仍继续计算。@p margins 打开时按分辨率的 1.8% 增加边距。
 *
 * @param[in,out] mode 输入期望分辨率/刷新率，输出完整时序
 * @param[in] margins 非 0 表示计算 1.8% 的显示边距
 * @param[in] rb 非 0 表示使用缩减消隐（适合平板显示器）
 *
 * @return 0 表示成功，1 表示输入参数无效
 */
int fb_find_mode_cvt(struct fb_videomode *mode, int margins, int rb)
{
    struct fb_cvt_data cvt;

    memset(&cvt, 0, sizeof(cvt));

    if (margins) {
        cvt.flags |= FB_CVT_FLAG_MARGINS;
    }

    if (rb) {
        cvt.flags |= FB_CVT_FLAG_REDUCED_BLANK;
    }

    if (mode->vmode & FB_VMODE_INTERLACED) {
        cvt.flags |= FB_CVT_FLAG_INTERLACED;
    }

    cvt.xres      = mode->xres;
    cvt.yres      = mode->yres;
    cvt.refresh   = mode->refresh;
    cvt.f_refresh = cvt.refresh;
    cvt.interlace = 1;

    if (!cvt.xres || !cvt.yres || !cvt.refresh) {
        vmm_printf("fbcvt: Invalid input parameters\n");
        return 1;
    }

    if (!(cvt.refresh == 50 || cvt.refresh == 60 || cvt.refresh == 70 || cvt.refresh == 85)) {
        vmm_printf("fbcvt: Refresh rate not CVT standard\n");
        cvt.status = 1;
    }

    cvt.xres &= ~(FB_CVT_CELLSIZE - 1);

    if (cvt.flags & FB_CVT_FLAG_INTERLACED) {
        cvt.interlace = 2;
        cvt.f_refresh *= 2;
    }

    if (cvt.flags & FB_CVT_FLAG_REDUCED_BLANK) {
        if (cvt.refresh != 60) {
            vmm_printf("fbcvt: 60Hz refresh rate "
                       "advised for reduced blanking\n");
            cvt.status = 1;
        }
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cvt.flags & FB_CVT_FLAG_MARGINS) {
        cvt.h_margin = (cvt.xres * 18) / 1000;
        cvt.h_margin &= ~(FB_CVT_CELLSIZE - 1);
        cvt.v_margin = (udiv32(cvt.yres, cvt.interlace) * 18) / 1000;
    }

    cvt.aspect_ratio  = fb_cvt_aspect_ratio(&cvt);
    cvt.active_pixels = cvt.xres + 2 * cvt.h_margin;
    cvt.hperiod       = fb_cvt_hperiod(&cvt);
    cvt.vsync         = fb_cvt_vbi_tab[cvt.aspect_ratio];
    cvt.vtotal        = fb_cvt_vtotal(&cvt);
    cvt.hblank        = fb_cvt_hblank(&cvt);
    cvt.htotal        = cvt.active_pixels + cvt.hblank;
    cvt.hsync         = fb_cvt_hsync(&cvt);
    cvt.pixclock      = fb_cvt_pixclock(&cvt);
    cvt.hfreq         = udiv32(cvt.pixclock, cvt.htotal);
    cvt.h_back_porch  = cvt.hblank / 2 + cvt.h_margin;
    cvt.h_front_porch = cvt.hblank - cvt.hsync - cvt.h_back_porch + 2 * cvt.h_margin;
    cvt.v_back_porch  = 3 + cvt.v_margin;
    cvt.v_front_porch = cvt.vtotal - udiv32(cvt.yres, cvt.interlace) - cvt.v_back_porch - cvt.vsync;
    fb_cvt_print_name(&cvt);
    fb_cvt_convert_to_mode(&cvt, mode);

    return 0;
}

VMM_ERR_XPORT_SYMBOL(fb_find_mode_cvt);
