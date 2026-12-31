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
 * @file fbmon.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief EDID Parser & monitor helper routines
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/fbmon.c
 *
 * Copyright (C) 2002 James Simmons <jsimmons@users.sf.net>
 *
 * Credits:
 *
 * The EDID Parser is a conglomeration from the following sources:
 *
 *   1. SciTech SNAP Graphics Architecture
 *      Copyright (C) 1991-2002 SciTech Software, Inc. All rights reserved.
 *
 *   2. XFree86 4.3.0, interpret_edid.c
 *      Copyright 1998 by Egbert Eich <Egbert.Eich@Physik.TU-Darmstadt.DE>
 *
 *   3. John Fremlin <vii@users.sourceforge.net> and
 *      Ani Joshi <ajoshi@unixbox.com>
 *
 * Generalized Timing Formula is derived from:
 *
 *      GTF Spreadsheet by Andy Morrish (1/5/97)
 *      available at http://www.vesa.org
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#include <video/edid.h>

/*
 * EDID parser
 */

#undef DEBUG /* define this for verbose EDID parsing output */

#ifdef DEBUG
#define DPRINTK(fmt, args...)  vmm_printf(fmt, ##args)
#define pr_debug(fmt, args...) vmm_printf(fmt, ##args)
#else
#define DPRINTK(fmt, args...)
#define pr_debug(fmt, args...)
#endif

#define pr_warning(fmt, args...) vmm_printf(fmt, ##args)

#define FBMON_FIX_HEADER         1
#define FBMON_FIX_INPUT          2
#define FBMON_FIX_TIMINGS        3

#ifdef CONFIG_FB_MODE_HELPERS
struct broken_edid {
    uint8_t  manufacturer[4];
    uint32_t model;
    uint32_t fix;
};

static const struct broken_edid brokendb[] = {
    /* DEC FR-PCXAV-YZ */
    {
     .manufacturer = "DEC",
     .model        = 0x073a,
     .fix          = FBMON_FIX_HEADER,
     },
    /* ViewSonic PF775a */
    {
     .manufacturer = "VSC",
     .model        = 0x5a44,
     .fix          = FBMON_FIX_INPUT,
     },
    /* Sharp UXGA? */
    {
     .manufacturer = "SHP",
     .model        = 0x138e,
     .fix          = FBMON_FIX_TIMINGS,
     },
};

static const unsigned char edid_v1_header[] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};

/**
 * @brief 从 18 字节描述符中提取字符串内容并去除尾部空格
 *
 * @details 描述符前 5 字节为标签与标志，故从第 6 字节开始最多复制 13 个
 *          字符，遇到换行符 0x0A 提前结束，随后补 NUL。最后从末尾向前把
 *          连续的空格 0x20 改写为 NUL，实现右侧裁剪。
 *
 * @param[in] c 指向描述符首字节（标签）
 * @param[out] s 输出缓冲区，调用者需保证至少可容纳 14 字节
 */

static void copy_string(unsigned char *c, unsigned char *s)
{
    int i;
    c = c + 5;

    for (i = 0; (i < 13 && *c != 0x0A); i++) {
        *(s++) = *(c++);
    }

    *s = 0;

    while (i-- && (*--s == 0x20)) {
        *s = 0;
    }
}

/**
 * @brief 判断描述符是否为显示器序列号文本块
 *
 * @details EDID 显示器描述符以 00 00 00 FF 00 开头表示序列号。
 *
 * @param[in] block 18 字节描述符
 *
 * @return 1 表示是序列号块，0 表示不是
 */

static int edid_is_serial_block(unsigned char *block)
{
    if ((block[0] == 0x00) && (block[1] == 0x00) && (block[2] == 0x00) && (block[3] == 0xff) && (block[4] == 0x00)) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 判断描述符是否为未指定 ASCII 文本块
 *
 * @details 以 00 00 00 FE 00 开头表示 ASCII 字符串描述符。
 *
 * @param[in] block 18 字节描述符
 *
 * @return 1 表示是 ASCII 文本块，0 表示不是
 */

static int edid_is_ascii_block(unsigned char *block)
{
    if ((block[0] == 0x00) && (block[1] == 0x00) && (block[2] == 0x00) && (block[3] == 0xfe) && (block[4] == 0x00)) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 判断描述符是否为显示器工作范围（limits）块
 *
 * @details 以 00 00 00 FD 00 开头表示范围限制描述符，其中包含行频、场频、
 *          最大像素时钟与 GTF 支持标志。
 *
 * @param[in] block 18 字节描述符
 *
 * @return 1 表示是范围限制块，0 表示不是
 */

static int edid_is_limits_block(unsigned char *block)
{
    if ((block[0] == 0x00) && (block[1] == 0x00) && (block[2] == 0x00) && (block[3] == 0xfd) && (block[4] == 0x00)) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 判断描述符是否为显示器名称块
 *
 * @details 以 00 00 00 FC 00 开头表示显示器名称描述符。
 *
 * @param[in] block 18 字节描述符
 *
 * @return 1 表示是名称块，0 表示不是
 */

static int edid_is_monitor_block(unsigned char *block)
{
    if ((block[0] == 0x00) && (block[1] == 0x00) && (block[2] == 0x00) && (block[3] == 0xfc) && (block[4] == 0x00)) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 判断描述符是否为详细时序（DTD）块
 *
 * @details 只要前 3 字节或第 5 字节（像素时钟高字节）任一非 0，即视为
 *          详细时序描述符；全 0 则属于显示器描述符（文本或范围限制）。
 *
 * @param[in] block 18 字节描述符
 *
 * @return 1 表示是详细时序块，0 表示不是
 */

static int edid_is_timing_block(unsigned char *block)
{
    if ((block[0] != 0x00) || (block[1] != 0x00) || (block[2] != 0x00) || (block[4] != 0x00)) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 查询已知缺陷 EDID 数据库，判断该 EDID 需要哪种修补
 *
 * @details 由制造商 ID 区（偏移 8）解出 3 字母厂商代码与 16 位型号，
 *          在 @c brokendb 中查找完全匹配项，命中则按记录的类型检查：
 *          头损坏（校验 8 字节头）、输入类型错误（GTF 能力且声明为数字
 *          输入）、时序损坏（4 个描述符中找不到范围限制块）。命中并确认
 *          问题时打印告警并返回修补类型。
 *
 * @param[in] edid 128 字节 EDID 数据
 *
 * @return 需要修补时返回 @c FBMON_FIX_xxx；无需修补返回 0
 */

static int check_edid(unsigned char *edid)
{
    unsigned char *block = edid + ID_MANUFACTURER_NAME, manufacturer[4];
    unsigned char *b;
    uint32_t       model;
    int            i, fix = 0, ret = 0;

    manufacturer[0] = ((block[0] & 0x7c) >> 2) + '@';
    manufacturer[1] = ((block[0] & 0x03) << 3) + ((block[1] & 0xe0) >> 5) + '@';
    manufacturer[2] = (block[1] & 0x1f) + '@';
    manufacturer[3] = 0;
    model           = block[2] + (block[3] << 8);

    for (i = 0; i < array_size(brokendb); i++) {
        if (!strncmp((char *)manufacturer, (char *)brokendb[i].manufacturer, 4) && brokendb[i].model == model) {
            fix = brokendb[i].fix;
            break;
        }
    }

    switch (fix) {
        case FBMON_FIX_HEADER:
            for (i = 0; i < 8; i++) {
                if (edid[i] != edid_v1_header[i]) {
                    ret = fix;
                    break;
                }
            }

            break;

        case FBMON_FIX_INPUT:
            b = edid + EDID_STRUCT_DISPLAY;

            /* Only if display is GTF capable will
               the input type be reset to analog */
            if (b[4] & 0x01 && b[0] & 0x80) {
                ret = fix;
            }

            break;

        case FBMON_FIX_TIMINGS:
            b   = edid + DETAILED_TIMING_DESCRIPTIONS_START;
            ret = fix;

            for (i = 0; i < 4; i++) {
                if (edid_is_limits_block(b)) {
                    ret = 0;
                    break;
                }

                b += DETAILED_TIMING_DESCRIPTION_SIZE;
            }

            break;
        default:
            break;
    }

    if (ret) {
        vmm_printf(
            "fbmon: The EDID Block of "
            "Manufacturer: %s Model: 0x%x is known to "
            "be broken,\n",
            manufacturer, model);
    }

    return ret;
}

/**
 * @brief 按修补类型就地修复 EDID 数据
 *
 * @details 头损坏：把前 8 字节改写为标准头。输入类型错误：清除显示
 *          参数块首字节的数字输入位，并在校验和字节上加 0x80 以抵消。
 *          时序损坏：找到第一个既非序列号/ASCII/名称也非时序的描述符，
 *          将其改写为范围限制块（场频 60..60Hz、行频 30..75kHz、最大
 *          像素时钟 170MHz、不支持 GTF），随后重算校验和。
 *
 * @param[in,out] edid 128 字节 EDID 数据，将被就地修改
 * @param[in] fix 修补类型（@c FBMON_FIX_xxx）
 */

static void fix_edid(unsigned char *edid, int fix)
{
    int            i;
    unsigned char *b, csum = 0;

    switch (fix) {
        case FBMON_FIX_HEADER:
            vmm_printf("fbmon: trying a header reconstruct\n");
            memcpy(edid, edid_v1_header, 8);
            break;

        case FBMON_FIX_INPUT:
            vmm_printf("fbmon: trying to fix input type\n");
            b = edid + EDID_STRUCT_DISPLAY;
            b[0] &= ~0x80;
            edid[127] += 0x80;
            break;

        case FBMON_FIX_TIMINGS:
            vmm_printf("fbmon: trying to fix monitor timings\n");
            b = edid + DETAILED_TIMING_DESCRIPTIONS_START;

            for (i = 0; i < 4; i++) {
                if (!(edid_is_serial_block(b) || edid_is_ascii_block(b) || edid_is_monitor_block(b) || edid_is_timing_block(b))) {
                    b[0]  = 0x00;
                    b[1]  = 0x00;
                    b[2]  = 0x00;
                    b[3]  = 0xfd;
                    b[4]  = 0x00;
                    b[5]  = 60; /* vfmin */
                    b[6]  = 60; /* vfmax */
                    b[7]  = 30; /* hfmin */
                    b[8]  = 75; /* hfmax */
                    b[9]  = 17; /* pixclock - 170 MHz*/
                    b[10] = 0;  /* GTF */
                    break;
                }

                b += DETAILED_TIMING_DESCRIPTION_SIZE;
            }

            for (i = 0; i < EDID_LENGTH - 1; i++) {
                csum += edid[i];
            }

            edid[127] = 256 - csum;
            break;
        default:
            break;
    }
}

/**
 * @brief 校验 EDID 块校验和（必要时先修补）
 *
 * @details 先调用 @c check_edid 判定缺陷并用 @c fix_edid 修补，然后累加
 *          全部 128 字节并同时按位或出“是否全 0”。仅当累加和为 0 且数据
 *          并非全 0 时视为有效。
 *
 * @param[in] edid 128 字节 EDID 数据（可能被就地修补）
 *
 * @return 1 表示校验通过，0 表示无效
 */

static int edid_checksum(unsigned char *edid)
{
    unsigned char csum = 0, all_null = 0;
    int           i, err = 0, fix = check_edid(edid);

    if (fix) {
        fix_edid(edid, fix);
    }

    for (i = 0; i < EDID_LENGTH; i++) {
        csum += edid[i];
        all_null |= edid[i];
    }

    if (csum == 0x00 && all_null) {
        /* checksum passed, everything's good */
        err = 1;
    }

    return err;
}

/**
 * @brief 校验 EDID 头部标识（必要时先修补）
 *
 * @details 同样先按缺陷库修补，再逐字节比较前 8 字节是否等于标准头
 *          @c edid_v1_header。
 *
 * @param[in] edid 128 字节 EDID 数据（可能被就地修补）
 *
 * @return 1 表示头部正确，0 表示不是
 */

static int edid_check_header(unsigned char *edid)
{
    int i, err = 1, fix = check_edid(edid);

    if (fix) {
        fix_edid(edid, fix);
    }

    for (i = 0; i < 8; i++) {
        if (edid[i] != edid_v1_header[i]) {
            err = 0;
        }
    }

    return err;
}

/**
 * @brief 解析厂商/产品标识块
 *
 * @details 由 2 字节压缩的 5 位字母编码还原 3 个厂商字母（以 '@' 为基数），
 *          读取 16 位型号、32 位序列号，以及生产周（第 9 字节）与年份
 *          （第 10 字节加 1990）。
 *
 * @param[in] block 指向 EDID 偏移 8 的厂商标识块
 * @param[out] specs 显示器参数，写入厂商、型号、序列号、年份与周
 */

static void parse_vendor_block(unsigned char *block, struct fb_monspecs *specs)
{
    specs->manufacturer[0] = ((block[0] & 0x7c) >> 2) + '@';
    specs->manufacturer[1] = ((block[0] & 0x03) << 3) + ((block[1] & 0xe0) >> 5) + '@';
    specs->manufacturer[2] = (block[1] & 0x1f) + '@';
    specs->manufacturer[3] = 0;
    specs->model           = block[2] + (block[3] << 8);
    specs->serial          = block[4] + (block[5] << 8) + (block[6] << 16) + (block[7] << 24);
    specs->year            = block[9] + 1990;
    specs->week            = block[8];
    DPRINTK("   Manufacturer: %s\n", specs->manufacturer);
    DPRINTK("   Model: %x\n", specs->model);
    DPRINTK("   Serial#: %u\n", specs->serial);
    DPRINTK("   Year: %u Week %u\n", specs->year, specs->week);
}

/**
 * @brief 解析 DPMS 电源管理能力位
 *
 * @details 先把 @c specs->dpms 清零，再按 EDID 显示参数块第 5 字节中的
 *          主动关断、挂起、待机三个位映射为 @c FB_DPMS_xxx 标志。
 *
 * @param[in] flags 显示参数块第 5 字节（DPMS 与显示类型位）
 * @param[out] specs 显示器参数，写入 @c dpms
 */

static void get_dpms_capabilities(unsigned char flags, struct fb_monspecs *specs)
{
    specs->dpms = 0;

    if (flags & DPMS_ACTIVE_OFF) {
        specs->dpms |= FB_DPMS_ACTIVE_OFF;
    }

    if (flags & DPMS_SUSPEND) {
        specs->dpms |= FB_DPMS_SUSPEND;
    }

    if (flags & DPMS_STANDBY) {
        specs->dpms |= FB_DPMS_STANDBY;
    }

    DPRINTK(
        "      DPMS: Active %s, Suspend %s, Standby %s\n", (flags & DPMS_ACTIVE_OFF) ? "yes" : "no", (flags & DPMS_SUSPEND) ? "yes" : "no",
        (flags & DPMS_STANDBY) ? "yes" : "no");
}

/**
 * @brief 解析显示器色度坐标
 *
 * @details 8 个坐标（红/绿/蓝/白各 x、y）各为 10 位：高 2 位分散在显示
 *          参数块第 6、7 字节，低 8 位分别位于第 8 至 15 字节。计算时先
 *          拼成 10 位值，乘 1000 加 512 后除 1024，得到千分之一的定点
 *          表示并写入 @c specs->chroma。
 *
 * @param[in] block 显示参数块起始地址（18 字节）
 * @param[out] specs 显示器参数，写入 @c chroma
 */

static void get_chroma(unsigned char *block, struct fb_monspecs *specs)
{
    int tmp;

    DPRINTK("      Chroma\n");
    /* Chromaticity data */
    tmp = ((block[5] & (3 << 6)) >> 6) | (block[0x7] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.redx = tmp / 1024;
    DPRINTK("         RedX:     0.%03d ", specs->chroma.redx);

    tmp = ((block[5] & (3 << 4)) >> 4) | (block[0x8] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.redy = tmp / 1024;
    DPRINTK("RedY:     0.%03d\n", specs->chroma.redy);

    tmp = ((block[5] & (3 << 2)) >> 2) | (block[0x9] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.greenx = tmp / 1024;
    DPRINTK("         GreenX:   0.%03d ", specs->chroma.greenx);

    tmp = (block[5] & 3) | (block[0xa] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.greeny = tmp / 1024;
    DPRINTK("GreenY:   0.%03d\n", specs->chroma.greeny);

    tmp = ((block[6] & (3 << 6)) >> 6) | (block[0xb] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.bluex = tmp / 1024;
    DPRINTK("         BlueX:    0.%03d ", specs->chroma.bluex);

    tmp = ((block[6] & (3 << 4)) >> 4) | (block[0xc] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.bluey = tmp / 1024;
    DPRINTK("BlueY:    0.%03d\n", specs->chroma.bluey);

    tmp = ((block[6] & (3 << 2)) >> 2) | (block[0xd] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.whitex = tmp / 1024;
    DPRINTK("         WhiteX:   0.%03d ", specs->chroma.whitex);

    tmp = (block[6] & 3) | (block[0xe] << 2);
    tmp *= 1000;
    tmp += 512;
    specs->chroma.whitey = tmp / 1024;
    DPRINTK("WhiteY:   0.%03d\n", specs->chroma.whitey);
}

/**
 * @brief 用 GTF 由分辨率与刷新率反算完整时序
 *
 * @details 临时分配一个 var，填入分辨率后调用 @c fb_get_mode
 *          （@c FB_VSYNCTIMINGS 与 @c FB_IGNOREMON，即忽略显示器范围限制），
 *          再把得到的像素时钟与各消隐参数写入 @p mode，并清零 vmode/sync。
 *          临时内存分配失败时不做任何写入，@p mode 保持原值。
 *
 * @param[in] xres 水平可见像素
 * @param[in] yres 垂直可见行数
 * @param[in] refresh 期望场频（Hz）
 * @param[out] mode 输出时序
 */

static void calc_mode_timings(int xres, int yres, int refresh, struct fb_videomode *mode)
{
    struct frame_buffer_var_screeninfo *var;

    var = vmm_zalloc(sizeof(struct frame_buffer_var_screeninfo));

    if (var) {
        var->xres = xres;
        var->yres = yres;
        fb_get_mode(FB_VSYNCTIMINGS | FB_IGNOREMON, refresh, var, NULL);
        mode->xres         = xres;
        mode->yres         = yres;
        mode->pixclock     = var->pixclock;
        mode->refresh      = refresh;
        mode->left_margin  = var->left_margin;
        mode->right_margin = var->right_margin;
        mode->upper_margin = var->upper_margin;
        mode->lower_margin = var->lower_margin;
        mode->hsync_len    = var->hsync_len;
        mode->vsync_len    = var->vsync_len;
        mode->vmode        = 0;
        mode->sync         = 0;
        vmm_free(var);
    }
}

/**
 * @brief 解析 EDID 的“已建立时序”三个字节
 *
 * @details 按位展开厂商预置的经典模式：标准模式直接查 @c vesa_modes
 *          拷贝，非标准组合（720x400@70/88、640x480@67、832x624@75）用 GTF
 *          现算并标记 @c FB_MODE_IS_CALCULATED。每个置位最多产生一项，
 *          结果连续写入 @p mode。
 *
 * @param[in] block 指向已建立时序起始字节
 * @param[out] mode 模式数组，容量至少 17 项
 *
 * @return 解析出的模式数量
 */

static int get_est_timing(unsigned char *block, struct fb_videomode *mode)
{
    int           num = 0;
    unsigned char c;

    c = block[0];

    if (c & 0x80) {
        calc_mode_timings(720, 400, 70, &mode[num]);
        mode[num++].flag = FB_MODE_IS_CALCULATED;
        DPRINTK("      720x400@70Hz\n");
    }

    if (c & 0x40) {
        calc_mode_timings(720, 400, 88, &mode[num]);
        mode[num++].flag = FB_MODE_IS_CALCULATED;
        DPRINTK("      720x400@88Hz\n");
    }

    if (c & 0x20) {
        mode[num++] = vesa_modes[3];
        DPRINTK("      640x480@60Hz\n");
    }

    if (c & 0x10) {
        calc_mode_timings(640, 480, 67, &mode[num]);
        mode[num++].flag = FB_MODE_IS_CALCULATED;
        DPRINTK("      640x480@67Hz\n");
    }

    if (c & 0x08) {
        mode[num++] = vesa_modes[4];
        DPRINTK("      640x480@72Hz\n");
    }

    if (c & 0x04) {
        mode[num++] = vesa_modes[5];
        DPRINTK("      640x480@75Hz\n");
    }

    if (c & 0x02) {
        mode[num++] = vesa_modes[7];
        DPRINTK("      800x600@56Hz\n");
    }

    if (c & 0x01) {
        mode[num++] = vesa_modes[8];
        DPRINTK("      800x600@60Hz\n");
    }

    c = block[1];

    if (c & 0x80) {
        mode[num++] = vesa_modes[9];
        DPRINTK("      800x600@72Hz\n");
    }

    if (c & 0x40) {
        mode[num++] = vesa_modes[10];
        DPRINTK("      800x600@75Hz\n");
    }

    if (c & 0x20) {
        calc_mode_timings(832, 624, 75, &mode[num]);
        mode[num++].flag = FB_MODE_IS_CALCULATED;
        DPRINTK("      832x624@75Hz\n");
    }

    if (c & 0x10) {
        mode[num++] = vesa_modes[12];
        DPRINTK("      1024x768@87Hz Interlaced\n");
    }

    if (c & 0x08) {
        mode[num++] = vesa_modes[13];
        DPRINTK("      1024x768@60Hz\n");
    }

    if (c & 0x04) {
        mode[num++] = vesa_modes[14];
        DPRINTK("      1024x768@70Hz\n");
    }

    if (c & 0x02) {
        mode[num++] = vesa_modes[15];
        DPRINTK("      1024x768@75Hz\n");
    }

    if (c & 0x01) {
        mode[num++] = vesa_modes[21];
        DPRINTK("      1280x1024@75Hz\n");
    }

    c = block[2];

    if (c & 0x80) {
        mode[num++] = vesa_modes[17];
        DPRINTK("      1152x870@75Hz\n");
    }

    DPRINTK("      Manufacturer's mask: %x\n", c & 0x7F);
    return num;
}

/**
 * @brief 解析一个标准时序描述符（2 字节）
 *
 * @details 水平分辨率为 (首字节+31)*8，不超过 256 视为未使用并返回 0；
 *          纵横比由次字节高 2 位决定（1:1、3:4、4:5、9:16）；刷新率为
 *          低 6 位加 60。先在与 VESA 模式库精确匹配时直接拷贝并标记
 *          @c FB_MODE_IS_STANDARD，否则用 GTF 现算。
 *
 * @param[in] block 2 字节标准时序
 * @param[out] mode 输出时序
 *
 * @return 1 表示生成了模式，0 表示该条目未使用
 */

static int get_std_timing(unsigned char *block, struct fb_videomode *mode)
{
    int xres, yres = 0, refresh, ratio, i;

    xres = (block[0] + 31) * 8;

    if (xres <= 256) {
        return 0;
    }

    ratio = (block[1] & 0xc0) >> 6;

    switch (ratio) {
        case 0:
            yres = xres;
            break;

        case 1:
            yres = (xres * 3) / 4;
            break;

        case 2:
            yres = (xres * 4) / 5;
            break;

        case 3:
            yres = (xres * 9) / 16;
            break;
        default:
            break;
    }

    refresh = (block[1] & 0x3f) + 60;

    DPRINTK("      %dx%d@%dHz\n", xres, yres, refresh);

    for (i = 0; i < VESA_MODEDB_SIZE; i++) {
        if (vesa_modes[i].xres == xres && vesa_modes[i].yres == yres && vesa_modes[i].refresh == refresh) {
            *mode = vesa_modes[i];
            mode->flag |= FB_MODE_IS_STANDARD;
            return 1;
        }
    }

    calc_mode_timings(xres, yres, refresh, mode);
    return 1;
}

/**
 * @brief 解析“额外标准时序”描述符中的 6 个标准时序
 *
 * @details 描述符前 5 字节为标签，因此从 @p block 加 5 开始，按 2 字节
 *          步长依次调用 @c get_std_timing，遇到未使用条目不计入。
 *
 * @param[in] block 18 字节描述符起始地址
 * @param[out] mode 输出模式数组，容量至少 6 项
 *
 * @return 生成的模式数量（0..6）
 */

static int get_dst_timing(unsigned char *block, struct fb_videomode *mode)
{
    int j, num = 0;

    for (j = 0; j < 6; j++, block += STD_TIMING_DESCRIPTION_SIZE) {
        num += get_std_timing(block, &mode[num]);
    }

    return num;
}

/**
 * @brief 解析一个 18 字节详细时序描述符（DTD）
 *
 * @details 通过 @c edid.h 中的字段宏取出可见区、消隐区、同步偏移与宽度、
 *          像素时钟：像素时钟先转 kHz 再由 @c KHZ2PICOS 转回皮秒。边距
 *          按“右/下边距取同步偏移、左/上边距取消隐减去同步偏移与宽度”
 *          的方式换算；同步极性位映射为 @c FB_SYNC_xxx。刷新率由像素时钟
 *          除以总像素数与总行数得到；隔行模式把垂直方向参数翻倍并置
 *          @c FB_VMODE_INTERLACED。最后标记 @c FB_MODE_IS_DETAILED。
 *
 * @param[in] block 18 字节 DTD
 * @param[out] mode 输出时序
 */

static void get_detailed_timing(unsigned char *block, struct fb_videomode *mode)
{
    mode->xres     = H_ACTIVE;
    mode->yres     = V_ACTIVE;
    mode->pixclock = PIXEL_CLOCK;
    mode->pixclock /= 1000;
    mode->pixclock     = KHZ2PICOS(mode->pixclock);
    mode->right_margin = H_SYNC_OFFSET;
    mode->left_margin  = (H_ACTIVE + H_BLANKING) - (H_ACTIVE + H_SYNC_OFFSET + H_SYNC_WIDTH);
    mode->upper_margin = V_BLANKING - V_SYNC_OFFSET - V_SYNC_WIDTH;
    mode->lower_margin = V_SYNC_OFFSET;
    mode->hsync_len    = H_SYNC_WIDTH;
    mode->vsync_len    = V_SYNC_WIDTH;

    if (HSYNC_POSITIVE) {
        mode->sync |= FB_SYNC_HOR_HIGH_ACT;
    }

    if (VSYNC_POSITIVE) {
        mode->sync |= FB_SYNC_VERT_HIGH_ACT;
    }

    mode->refresh = udiv32(PIXEL_CLOCK, (H_ACTIVE + H_BLANKING) * (V_ACTIVE + V_BLANKING));

    if (INTERLACED) {
        mode->yres *= 2;
        mode->upper_margin *= 2;
        mode->lower_margin *= 2;
        mode->vsync_len *= 2;
        mode->vmode |= FB_VMODE_INTERLACED;
    }

    mode->flag = FB_MODE_IS_DETAILED;

    DPRINTK("      %d MHz ", PIXEL_CLOCK / 1000000);
    DPRINTK("%d %d %d %d ", H_ACTIVE, H_ACTIVE + H_SYNC_OFFSET, H_ACTIVE + H_SYNC_OFFSET + H_SYNC_WIDTH, H_ACTIVE + H_BLANKING);
    DPRINTK("%d %d %d %d ", V_ACTIVE, V_ACTIVE + V_SYNC_OFFSET, V_ACTIVE + V_SYNC_OFFSET + V_SYNC_WIDTH, V_ACTIVE + V_BLANKING);
    DPRINTK("%sHSync %sVSync\n\n", (HSYNC_POSITIVE) ? "+" : "-", (VSYNC_POSITIVE) ? "+" : "-");
}

/**
 * @brief 由 EDID 构建视频模式数据库
 *
 * @details 先按 50 项上限临时分配；EDID 为空、校验和或头部无效则释放并
 *          返回 NULL。随后依次解析：4 个详细时序（首个标记
 *          @c FB_MODE_IS_FIRST）、已建立时序、8 个标准时序，以及内容为
 *          0xFA 的描述符中的 6 个额外标准时序。若一项都没得到视为 EDID
 *          无用，释放后返回 NULL；否则按实际数量重新分配精确大小的数组并
 *          拷贝（重分配失败时返回临时数组）。
 *
 * @param[in] edid 128 字节 EDID 数据
 * @param[out] dbsize 返回模式数量
 *
 * @return 模式数组，失败返回 NULL
 */
static struct fb_videomode *fb_create_modedb(unsigned char *edid, int *dbsize)
{
    struct fb_videomode *mode, *m;
    unsigned char       *block;
    int                  num = 0, i, first = 1;

    mode = vmm_zalloc(50 * sizeof(struct fb_videomode));

    if (mode == NULL) {
        return NULL;
    }

    if (edid == NULL || !edid_checksum(edid) || !edid_check_header(edid)) {
        vmm_free(mode);
        return NULL;
    }

    *dbsize = 0;

    DPRINTK("   Detailed Timings\n");
    block = edid + DETAILED_TIMING_DESCRIPTIONS_START;

    for (i = 0; i < 4; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (!(block[0] == 0x00 && block[1] == 0x00)) {
            get_detailed_timing(block, &mode[num]);

            if (first) {
                mode[num].flag |= FB_MODE_IS_FIRST;
                first = 0;
            }

            num++;
        }
    }

    DPRINTK("   Supported VESA Modes\n");
    block = edid + ESTABLISHED_TIMING_1;
    num += get_est_timing(block, &mode[num]);

    DPRINTK("   Standard Timings\n");
    block = edid + STD_TIMING_DESCRIPTIONS_START;

    for (i = 0; i < STD_TIMING; i++, block += STD_TIMING_DESCRIPTION_SIZE) {
        num += get_std_timing(block, &mode[num]);
    }

    block = edid + DETAILED_TIMING_DESCRIPTIONS_START;

    for (i = 0; i < 4; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (block[0] == 0x00 && block[1] == 0x00 && block[3] == 0xfa) {
            num += get_dst_timing(block + 5, &mode[num]);
        }
    }

    /* Yikes, EDID data is totally useless */
    if (!num) {
        vmm_free(mode);
        return NULL;
    }

    *dbsize = num;
    m       = vmm_malloc(num * sizeof(struct fb_videomode));

    if (!m) {
        return mode;
    }

    memmove(m, mode, num * sizeof(struct fb_videomode));
    vmm_free(mode);
    return m;
}

/**
 * @brief 释放由 @c fb_create_modedb 或 EDID 解析创建的模式数据库
 *
 * @param[in] modedb 模式数组，可为 NULL
 */
void fb_destroy_modedb(struct fb_videomode *modedb)
{
    vmm_free(modedb);
}

VMM_ERR_XPORT_SYMBOL(fb_destroy_modedb);

/**
 * @brief 获取或推算显示器支持的行频/场频/像素时钟范围
 *
 * @details 优先在 4 个描述符中查找范围限制块，命中则直接采用其中的
 *          行频（kHz 转 Hz）、场频与最大像素时钟，并按 GTF 支持位置 1。
 *          未找到时用 @c fb_create_modedb 取得模式表，逐项按行总数与帧
 *          总数反算行频（取整到 kHz 并对齐到 1kHz）与场频，据此扩展各
 *          最小/最大值。隔行模式帧行数减半、双扫描模式翻倍。
 *
 * @param[in] edid 128 字节 EDID 数据
 * @param[in,out] specs 显示器参数，范围字段被更新
 *
 * @return 0 表示成功；1 表示既无范围限制块也无法建立模式表
 */

static int fb_get_monitor_limits(unsigned char *edid, struct fb_monspecs *specs)
{
    int            i, retval = 1;
    unsigned char *block;

    block = edid + DETAILED_TIMING_DESCRIPTIONS_START;

    DPRINTK("      Monitor Operating Limits: ");

    for (i = 0; i < 4; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (edid_is_limits_block(block)) {
            specs->hfmin   = H_MIN_RATE * 1000;
            specs->hfmax   = H_MAX_RATE * 1000;
            specs->vfmin   = V_MIN_RATE;
            specs->vfmax   = V_MAX_RATE;
            specs->dclkmax = MAX_PIXEL_CLOCK * 1000000;
            specs->gtf     = (GTF_SUPPORT) ? 1 : 0;
            retval         = 0;
            DPRINTK("From EDID\n");
            break;
        }
    }

    /* estimate monitor limits based on modes supported */
    if (retval) {
        struct fb_videomode *modes, *mode;
        int                  num_modes, hz, hscan, pixclock;
        int                  vtotal, htotal;

        modes = fb_create_modedb(edid, &num_modes);

        if (!modes) {
            DPRINTK("None Available\n");
            return 1;
        }

        retval = 0;

        for (i = 0; i < num_modes; i++) {
            mode     = &modes[i];
            pixclock = PICOS2KHZ(modes[i].pixclock) * 1000;
            htotal   = mode->xres + mode->right_margin + mode->hsync_len + mode->left_margin;
            vtotal   = mode->yres + mode->lower_margin + mode->vsync_len + mode->upper_margin;

            if (mode->vmode & FB_VMODE_INTERLACED) {
                vtotal /= 2;
            }

            if (mode->vmode & FB_VMODE_DOUBLE) {
                vtotal *= 2;
            }

            hscan = udiv32((pixclock + htotal / 2), htotal);
            hscan = (hscan + 500) / 1000 * 1000;
            hz    = udiv32((hscan + vtotal / 2), vtotal);

            if (specs->dclkmax == 0 || specs->dclkmax < pixclock) {
                specs->dclkmax = pixclock;
            }

            if (specs->dclkmin == 0 || specs->dclkmin > pixclock) {
                specs->dclkmin = pixclock;
            }

            if (specs->hfmax == 0 || specs->hfmax < hscan) {
                specs->hfmax = hscan;
            }

            if (specs->hfmin == 0 || specs->hfmin > hscan) {
                specs->hfmin = hscan;
            }

            if (specs->vfmax == 0 || specs->vfmax < hz) {
                specs->vfmax = hz;
            }

            if (specs->vfmin == 0 || specs->vfmin > hz) {
                specs->vfmin = hz;
            }
        }

        DPRINTK("Extrapolated\n");
        fb_destroy_modedb(modes);
    }

    DPRINTK(
        "           H: %d-%dKHz V: %d-%dHz DCLK: %dMHz\n", specs->hfmin / 1000, specs->hfmax / 1000, specs->vfmin, specs->vfmax,
        specs->dclkmax / 1000000);
    return retval;
}

/**
 * @brief 解析 EDID 显示参数块，填充显示器能力
 *
 * @details 先取得频率与时序范围（@c fb_get_monitor_limits），再解析：
 *          数字/模拟输入及模拟电压等级、同步方式位、最大水平/垂直尺寸、
 *          gamma（EDID 值加 100）、DPMS 能力、显示类型（单色/RGB/多色），
 *          色度坐标，以及杂项位（主色默认格式、首个详细时序为首选、
 *          GTF 能力）。
 *
 * @param[in] edid 128 字节 EDID 数据
 * @param[out] specs 显示器参数，本函数只写入不预先清零
 *
 * @note 属代码现状，本批仅登记不改：同步方式取自 4 位掩码
 *       （@c block[0] 与 0x0f），随后却判断第 4 位，导致
 *       @c FB_SIGNAL_BLANK_BLANK 永远不会被置位。
 */

static void get_monspecs(unsigned char *edid, struct fb_monspecs *specs)
{
    unsigned char c, *block;

    block = edid + EDID_STRUCT_DISPLAY;

    fb_get_monitor_limits(edid, specs);

    c            = block[0] & 0x80;
    specs->input = 0;

    if (c) {
        specs->input |= FB_DISP_DDI;
        DPRINTK("      Digital Display Input");
    } else {
        DPRINTK("      Analog Display Input: Input Voltage - ");

        switch ((block[0] & 0x60) >> 5) {
            case 0:
                DPRINTK("0.700V/0.300V");
                specs->input |= FB_DISP_ANA_700_300;
                break;

            case 1:
                DPRINTK("0.714V/0.286V");
                specs->input |= FB_DISP_ANA_714_286;
                break;

            case 2:
                DPRINTK("1.000V/0.400V");
                specs->input |= FB_DISP_ANA_1000_400;
                break;

            case 3:
                DPRINTK("0.700V/0.000V");
                specs->input |= FB_DISP_ANA_700_000;
                break;
            default:
                break;
        }
    }

    DPRINTK("\n      Sync: ");
    c = block[0] & 0x10;

    if (c) {
        DPRINTK("      Configurable signal level\n");
    }

    c             = block[0] & 0x0f;
    specs->signal = 0;

    if (c & 0x10) {
        DPRINTK("Blank to Blank ");
        specs->signal |= FB_SIGNAL_BLANK_BLANK;
    }

    if (c & 0x08) {
        DPRINTK("Separate ");
        specs->signal |= FB_SIGNAL_SEPARATE;
    }

    if (c & 0x04) {
        DPRINTK("Composite ");
        specs->signal |= FB_SIGNAL_COMPOSITE;
    }

    if (c & 0x02) {
        DPRINTK("Sync on Green ");
        specs->signal |= FB_SIGNAL_SYNC_ON_GREEN;
    }

    if (c & 0x01) {
        DPRINTK("Serration on ");
        specs->signal |= FB_SIGNAL_SERRATION_ON;
    }

    DPRINTK("\n");
    specs->max_x = block[1];
    specs->max_y = block[2];
    DPRINTK("      Max H-size in cm: ");

    if (specs->max_x) {
        DPRINTK("%d\n", specs->max_x);
    } else {
        DPRINTK("variable\n");
    }

    DPRINTK("      Max V-size in cm: ");

    if (specs->max_y) {
        DPRINTK("%d\n", specs->max_y);
    } else {
        DPRINTK("variable\n");
    }

    c            = block[3];
    specs->gamma = c + 100;
    DPRINTK("      Gamma: ");
    DPRINTK("%d.%d\n", specs->gamma / 100, specs->gamma % 100);

    get_dpms_capabilities(block[4], specs);

    switch ((block[4] & 0x18) >> 3) {
        case 0:
            DPRINTK("      Monochrome/Grayscale\n");
            specs->input |= FB_DISP_MONO;
            break;

        case 1:
            DPRINTK("      RGB Color Display\n");
            specs->input |= FB_DISP_RGB;
            break;

        case 2:
            DPRINTK("      Non-RGB Multicolor Display\n");
            specs->input |= FB_DISP_MULTI;
            break;

        default:
            DPRINTK("      Unknown\n");
            specs->input |= FB_DISP_UNKNOWN;
            break;
    }

    get_chroma(block, specs);

    specs->misc = 0;
    c           = block[4] & 0x7;

    if (c & 0x04) {
        DPRINTK("      Default color format is primary\n");
        specs->misc |= FB_MISC_PRIM_COLOR;
    }

    if (c & 0x02) {
        DPRINTK("      First DETAILED Timing is preferred\n");
        specs->misc |= FB_MISC_1ST_DETAIL;
    }

    if (c & 0x01) {
        DPRINTK("      Display is GTF capable\n");
        specs->gtf = 1;
    }
}

/**
 * @brief 由 EDID 解析首个详细时序并填充显示变量
 *
 * @details 参数为空、校验和或头部无效均返回失败。随后扫描 4 个描述符，
 *          遇到第一个详细时序块时写入可见分辨率（同时作为虚拟分辨率）、
 *          边距、同步宽度、像素时钟（kHz 转皮秒），并按极性置
 *          @c FB_SYNC_xxx 位；高度/宽度清零。@c var->sync 只置位不清零，
 *          因此要求调用者传入已清零的变量。
 *
 * @param[in] edid 128 字节 EDID 数据
 * @param[out] var 输出显示变量
 *
 * @return 0 表示解析成功；1 表示参数无效、EDID 无效或无详细时序
 */

int fb_parse_edid(unsigned char *edid, struct frame_buffer_var_screeninfo *var)
{
    int            i;
    unsigned char *block;

    if (edid == NULL || var == NULL) {
        return 1;
    }

    if (!(edid_checksum(edid))) {
        return 1;
    }

    if (!(edid_check_header(edid))) {
        return 1;
    }

    block = edid + DETAILED_TIMING_DESCRIPTIONS_START;

    for (i = 0; i < 4; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (edid_is_timing_block(block)) {
            var->xres = var->xres_virtual = H_ACTIVE;
            var->yres = var->yres_virtual = V_ACTIVE;
            var->height = var->width = 0;
            var->right_margin        = H_SYNC_OFFSET;
            var->left_margin         = (H_ACTIVE + H_BLANKING) - (H_ACTIVE + H_SYNC_OFFSET + H_SYNC_WIDTH);
            var->upper_margin        = V_BLANKING - V_SYNC_OFFSET - V_SYNC_WIDTH;
            var->lower_margin        = V_SYNC_OFFSET;
            var->hsync_len           = H_SYNC_WIDTH;
            var->vsync_len           = V_SYNC_WIDTH;
            var->pixclock            = PIXEL_CLOCK;
            var->pixclock /= 1000;
            var->pixclock = KHZ2PICOS(var->pixclock);

            if (HSYNC_POSITIVE) {
                var->sync |= FB_SYNC_HOR_HIGH_ACT;
            }

            if (VSYNC_POSITIVE) {
                var->sync |= FB_SYNC_VERT_HIGH_ACT;
            }

            return 0;
        }
    }

    return 1;
}

VMM_ERR_XPORT_SYMBOL(fb_parse_edid);

/**
 * @brief 把完整 EDID 解析为显示器参数与模式数据库
 *
 * @details EDID 为空、校验和或头部无效时直接返回且不改动 @p specs。
 *          否则先整体清零 @p specs，记录 EDID 版本与修订号，解析厂商块，
 *          扫描 4 个描述符分别提取序列号、ASCII 文本与显示器名称，再解析
 *          显示参数块，最后用 @c fb_create_modedb 生成模式表。若模式表中
 *          实际没有详细时序，则清除“首个详细时序为首选”的杂项标志，
 *          以兼容声明了首选时序却未给出 DTD 的坏 EDID。
 *
 * @param[in] edid 128 字节 EDID 数据
 * @param[out] specs 输出显示器参数，包含模式表指针与长度
 */

void fb_edid_to_monspecs(unsigned char *edid, struct fb_monspecs *specs)
{
    unsigned char *block;
    int            i, found = 0;

    if (edid == NULL) {
        return;
    }

    if (!(edid_checksum(edid))) {
        return;
    }

    if (!(edid_check_header(edid))) {
        return;
    }

    memset(specs, 0, sizeof(struct fb_monspecs));

    specs->version  = edid[EDID_STRUCT_VERSION];
    specs->revision = edid[EDID_STRUCT_REVISION];

    DPRINTK("========================================\n");
    DPRINTK("Display Information (EDID)\n");
    DPRINTK("========================================\n");
    DPRINTK("   EDID Version %d.%d\n", (int)specs->version, (int)specs->revision);

    parse_vendor_block(edid + ID_MANUFACTURER_NAME, specs);

    block = edid + DETAILED_TIMING_DESCRIPTIONS_START;

    for (i = 0; i < 4; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (edid_is_serial_block(block)) {
            copy_string(block, specs->serial_no);
            DPRINTK("   Serial Number: %s\n", specs->serial_no);
        } else if (edid_is_ascii_block(block)) {
            copy_string(block, specs->ascii);
            DPRINTK("   ASCII Block: %s\n", specs->ascii);
        } else if (edid_is_monitor_block(block)) {
            copy_string(block, specs->monitor);
            DPRINTK("   Monitor Name: %s\n", specs->monitor);
        }
    }

    DPRINTK("   Display Characteristics:\n");
    get_monspecs(edid, specs);

    specs->modedb = fb_create_modedb(edid, (int *)&specs->modedb_len);

    /*
     * Workaround for buggy EDIDs that sets that the first
     * detailed timing is preferred but has not detailed
     * timing specified
     */
    for (i = 0; i < specs->modedb_len; i++) {
        if (specs->modedb[i].flag & FB_MODE_IS_DETAILED) {
            found = 1;
            break;
        }
    }

    if (!found) {
        specs->misc &= ~FB_MISC_1ST_DETAIL;
    }

    DPRINTK("========================================\n");
}

VMM_ERR_XPORT_SYMBOL(fb_edid_to_monspecs);

/**
 * @brief 由 E-EDID 扩展块追加时序到现有模式表
 *
 * @details 仅处理扩展块：校验和需通过，且首字节为 0x02（CEA 扩展）、
 *          数据块结束偏移合法。先遍历数据块，把类型 2（视频数据块）中的
 *          短视频描述符索引收集起来；再从数据块结束处开始收集像素时钟
 *          非 0 的扩展详细时序。两者都没有则直接返回。随后分配
 *          “原模式数 + 新增详细时序 + SVD”大小的新数组，复制原模式，
 *          解析新增详细时序（首个标记为首选），按 SVD 索引从 @c cea_modes
 *          拷贝模式（0 与大于 63 的保留码、超出表范围或未实现的条目只
 *          告警不添加），最后释放旧数组并更新模式表指针与长度。
 *
 * @param[in] edid 128 字节 E-EDID 扩展块
 * @param[in,out] specs 显示器参数，模式表被替换与扩展
 *
 * @note 属代码现状，本批仅登记不改：收集 SVD 时以 @c pos 加循环变量
 *       作为下标读取，相当于在块内二次偏移，会读入块外数据。
 */
void fb_edid_add_monspecs(unsigned char *edid, struct fb_monspecs *specs)
{
    unsigned char       *block;
    struct fb_videomode *m;
    int                  num = 0, i;
    uint8_t              svd[64], edt[(128 - 4) / DETAILED_TIMING_DESCRIPTION_SIZE];
    uint8_t              pos = 4, svd_n = 0;

    if (!edid) {
        return;
    }

    if (!edid_checksum(edid)) {
        return;
    }

    if (edid[0] != 0x2 || edid[2] < 4 || edid[2] > 128 - DETAILED_TIMING_DESCRIPTION_SIZE) {
        return;
    }

    DPRINTK("  Short Video Descriptors\n");

    while (pos < edid[2]) {
        uint8_t len = edid[pos] & 0x1f, type = (edid[pos] >> 5) & 7;
        pr_debug("Data block %u of %u bytes\n", type, len);

        if (type == 2) {
            for (i = pos; i < pos + len; i++) {
                uint8_t idx  = edid[pos + i] & 0x7f;
                svd[svd_n++] = idx;
                pr_debug("N%sative mode #%d\n", edid[pos + i] & 0x80 ? "" : "on-n", idx);
            }
        }

        pos += len + 1;
    }

    block = edid + edid[2];

    DPRINTK("  Extended Detailed Timings\n");

    for (i = 0; i < (128 - edid[2]) / DETAILED_TIMING_DESCRIPTION_SIZE; i++, block += DETAILED_TIMING_DESCRIPTION_SIZE) {
        if (PIXEL_CLOCK != 0) {
            edt[num++] = block - edid;
        }
    }

    /* Yikes, EDID data is totally useless */
    if (!(num + svd_n)) {
        return;
    }

    m = vmm_zalloc((specs->modedb_len + num + svd_n) * sizeof(struct fb_videomode));

    if (!m) {
        return;
    }

    memcpy(m, specs->modedb, specs->modedb_len * sizeof(struct fb_videomode));

    for (i = specs->modedb_len; i < specs->modedb_len + num; i++) {
        get_detailed_timing(edid + edt[i - specs->modedb_len], &m[i]);

        if (i == specs->modedb_len) {
            m[i].flag |= FB_MODE_IS_FIRST;
        }

        pr_debug("Adding %ux%u@%u\n", m[i].xres, m[i].yres, m[i].refresh);
    }

    for (i = specs->modedb_len + num; i < specs->modedb_len + num + svd_n; i++) {
        int idx = svd[i - specs->modedb_len - num];

        if (!idx || idx > 63) {
            pr_warning("Reserved SVD code %d\n", idx);
        } else if (idx > array_size(cea_modes) || !cea_modes[idx].xres) {
            pr_warning("Unimplemented SVD code %d\n", idx);
        } else {
            memcpy(&m[i], cea_modes + idx, sizeof(m[i]));
            pr_debug("Adding SVD #%d: %ux%u@%u\n", idx, m[i].xres, m[i].yres, m[i].refresh);
        }
    }

    vmm_free(specs->modedb);
    specs->modedb     = m;
    specs->modedb_len = specs->modedb_len + num + svd_n;
}

VMM_ERR_XPORT_SYMBOL(fb_edid_add_monspecs);

/*
 * VESA Generalized Timing Formula (GTF)
 */

#define FLYBACK       550
#define V_FRONTPORCH  1
#define H_OFFSET      40
#define H_SCALEFACTOR 20
#define H_BLANKSCALE  128
#define H_GRADIENT    600
#define C_VAL         30
#define M_VAL         300

struct __fb_timings {
    uint32_t dclk;
    uint32_t hfreq;
    uint32_t vfreq;
    uint32_t hactive;
    uint32_t vactive;
    uint32_t hblank;
    uint32_t vblank;
    uint32_t htotal;
    uint32_t vtotal;
};

/**
 * @brief 按 GTF 由行频估算垂直消隐行数
 *
 * @details 回扫时间 550us 折算为行数：先算 @c hfreq*550/1000，再四舍五入
 *          （加 500 后除 1000），最后加上前肩 1 行。
 *
 * @param[in] hfreq 行频（Hz）
 *
 * @return 垂直消隐总行数
 */
static uint32_t fb_get_vblank(uint32_t hfreq)
{
    uint32_t vblank;

    vblank = (hfreq * FLYBACK) / 1000;
    vblank = (vblank + 500) / 1000;
    return (vblank + V_FRONTPORCH);
}

/**
 * @brief 按 GTF 由行频与水平分辨率计算水平消隐像素数
 *
 * @details 占空比常量 C 与斜率 M 由宏换算成定点值：C = 30（即 30000/1000），
 *          M = 300；再由 M 与行频算出占空比 duty = C - M*1e6/hfreq，
 *          最终 hblank = xres*duty/(100000-duty)。@p hfreq 不能为 0。
 *
 * @param[in] hfreq 行频（Hz）
 * @param[in] xres 水平可见像素
 *
 * @return 水平消隐像素数
 */
static uint32_t fb_get_hblank_by_hfreq(uint32_t hfreq, uint32_t xres)
{
    uint32_t c_val, m_val, duty_cycle, hblank;

    c_val      = (((H_OFFSET - H_SCALEFACTOR) * H_BLANKSCALE) / 256 + H_SCALEFACTOR) * 1000;
    m_val      = (H_BLANKSCALE * H_GRADIENT) / 256;
    m_val      = udiv32((m_val * 1000000), hfreq);
    duty_cycle = c_val - m_val;
    hblank     = udiv32((xres * duty_cycle), (100000 - duty_cycle));
    return (hblank);
}

/**
 * @brief 按 GTF 由像素时钟与水平分辨率计算水平消隐像素数
 *
 * @details 用整数运算求解 GTF 的二次方程：先算行周期中间量（含
 *          M*xres*2*1000/(5*dclk)），开方后减去常数项并换算占空比，
 *          得到 hblank 后加 8 再向下对齐到 16 像素的整数倍（GTF 要求
 *          水平消隐为字符宽度的整数倍）。@p dclk 为 0 会导致除零。
 *
 * @param[in] dclk 像素时钟（Hz）
 * @param[in] xres 水平可见像素
 *
 * @return 按 16 像素对齐的水平消隐像素数
 */
static uint32_t fb_get_hblank_by_dclk(uint32_t dclk, uint32_t xres)
{
    uint32_t duty_cycle, h_period, hblank;

    dclk /= 1000;
    h_period = 100 - C_VAL;
    h_period *= h_period;
    h_period += udiv32((M_VAL * xres * 2 * 1000), (5 * dclk));
    h_period *= 10000;

    h_period = int_sqrt(h_period);
    h_period -= (100 - C_VAL) * 100;
    h_period *= 1000;
    h_period /= 2 * M_VAL;

    duty_cycle = C_VAL * 1000 - (M_VAL * h_period) / 100;
    hblank     = udiv32((xres * duty_cycle), (100000 - duty_cycle)) + 8;
    hblank &= ~15;
    return (hblank);
}

/**
 * @brief 按 GTF 由场频与垂直分辨率估算行频
 *
 * @details 分母为扣除回扫时间后的可用时间 (1e6 - vfreq*550)/1000，分子为
 *          总行数（可见行加 1 行前肩）乘场频再放大 1000 倍，两者相除
 *          得到行频。@p vfreq 过大使分母为 0 时行为未定义。
 *
 * @param[in] vfreq 场频（Hz）
 * @param[in] yres 垂直可见行数
 *
 * @return 行频（Hz）
 */

static uint32_t fb_get_hfreq(uint32_t vfreq, uint32_t yres)
{
    uint32_t divisor, hfreq;

    divisor = (1000000 - (vfreq * FLYBACK)) / 1000;
    hfreq   = (yres + V_FRONTPORCH) * vfreq * 1000;
    return udiv32(hfreq, divisor);
}

/**
 * @brief 以场频为已知量补全其余时序参数
 *
 * @details 由 @c vfreq 与 @c vactive 求行频，进而求垂直消隐与总行数、
 *          水平消隐与总像素数，最后由总像素数乘行频得到像素时钟。
 *
 * @param[in,out] timings 时序中间结果，需已填 @c vfreq 与 @c vactive，
 *                其余字段被计算填写
 */

static void fb_timings_vfreq(struct __fb_timings *timings)
{
    timings->hfreq  = fb_get_hfreq(timings->vfreq, timings->vactive);
    timings->vblank = fb_get_vblank(timings->hfreq);
    timings->vtotal = timings->vactive + timings->vblank;
    timings->hblank = fb_get_hblank_by_hfreq(timings->hfreq, timings->hactive);
    timings->htotal = timings->hactive + timings->hblank;
    timings->dclk   = timings->htotal * timings->hfreq;
}

/**
 * @brief 以行频为已知量补全其余时序参数
 *
 * @details 由 @c hfreq 求垂直消隐、总行数与场频，再求水平消隐与总像素数，
 *          最后算像素时钟。与 @c fb_timings_vfreq 的区别是场频由除法得出。
 *
 * @param[in,out] timings 时序中间结果，需已填 @c hfreq 与 @c vactive，
 *                其余字段被计算填写
 */

static void fb_timings_hfreq(struct __fb_timings *timings)
{
    timings->vblank = fb_get_vblank(timings->hfreq);
    timings->vtotal = timings->vactive + timings->vblank;
    timings->vfreq  = udiv32(timings->hfreq, timings->vtotal);
    timings->hblank = fb_get_hblank_by_hfreq(timings->hfreq, timings->hactive);
    timings->htotal = timings->hactive + timings->hblank;
    timings->dclk   = timings->htotal * timings->hfreq;
}

/**
 * @brief 以像素时钟为已知量补全其余时序参数
 *
 * @details 先由像素时钟与 @c hactive 求水平消隐与总像素数，再得行频、
 *          垂直消隐、总行数与场频。水平消隐使用
 *          @c fb_get_hblank_by_dclk 的二次方程解法。
 *
 * @param[in,out] timings 时序中间结果，需已填 @c dclk 与 @c hactive，
 *                其余字段被计算填写
 */

static void fb_timings_dclk(struct __fb_timings *timings)
{
    timings->hblank = fb_get_hblank_by_dclk(timings->dclk, timings->hactive);
    timings->htotal = timings->hactive + timings->hblank;
    timings->hfreq  = udiv32(timings->dclk, timings->htotal);
    timings->vblank = fb_get_vblank(timings->hfreq);
    timings->vtotal = timings->vactive + timings->vblank;
    timings->vfreq  = udiv32(timings->hfreq, timings->vtotal);
}

/**
 * @brief 用 VESA GTF 计算视频时序并写回显示变量
 *
 * @details 分配时序中间结构后，若 @p info 为空或 @c monspecs 范围缺失/
 *          自相矛盾，则采用恰好支持 640x480@60 的安全范围。以 @p var 的
 *          xres/yres 作为可见区，隔行时行数减半、双扫描时翻倍，并记录
 *          隔行/双扫描系数。随后按 @p flags（去掉 @c FB_IGNOREMON）选择
 *          推算方式：@c FB_MAXTIMINGS 从最大行频出发并依次把场频、像素
 *          时钟压回上限；@c FB_VSYNCTIMINGS 以 @p val 为场频；
 *          @c FB_HSYNCTIMINGS 以 @p val 为行频；@c FB_DCLKTIMINGS 以
 *          @p val（皮秒）为像素时钟；其它取值报错。未指定
 *          @c FB_IGNOREMON 时还要校验三个频率均落在显示器范围内，
 *          任一环节失败返回 @c VMM_ERR_INVALID 且不修改 @p var。
 *          成功时写回像素时钟（kHz 转皮秒）、同步宽度取总像素的 8%、
 *          左右边距由余量分摊，垂直方向参数按隔行/双扫描系数缩放。
 *
 * @param[in] flags 推算方式与 @c FB_IGNOREMON 标志
 * @param[in] val 方式对应的输入值（场频、行频或皮秒像素时钟）
 * @param[in,out] var 输入可见分辨率与 vmode，输出完整时序
 * @param[in] info 帧缓冲设备，提供 monspecs，可为 NULL
 *
 * @return 0 表示成功；@c VMM_ERR_INVALID 表示方式非法或超出显示器范围；
 *         @c VMM_ERR_NOMEM 表示中间结构分配失败
 */
int fb_get_mode(int flags, uint32_t val, struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    struct __fb_timings *timings;
    uint32_t             interlace = 1, dscan = 1;
    uint32_t             hfmin, hfmax, vfmin, vfmax, dclkmin, dclkmax, err = 0;

    timings = vmm_zalloc(sizeof(struct __fb_timings));

    if (!timings) {
        return VMM_ERR_NOMEM;
    }

    /*
     * If monspecs are invalid, use values that are enough
     * for 640x480@60
     */
    if (!info || !info->monspecs.hfmax || !info->monspecs.vfmax || !info->monspecs.dclkmax || info->monspecs.hfmax < info->monspecs.hfmin ||
        info->monspecs.vfmax < info->monspecs.vfmin || info->monspecs.dclkmax < info->monspecs.dclkmin) {
        hfmin   = 29000;
        hfmax   = 30000;
        vfmin   = 60;
        vfmax   = 60;
        dclkmin = 0;
        dclkmax = 25000000;
    } else {
        hfmin   = info->monspecs.hfmin;
        hfmax   = info->monspecs.hfmax;
        vfmin   = info->monspecs.vfmin;
        vfmax   = info->monspecs.vfmax;
        dclkmin = info->monspecs.dclkmin;
        dclkmax = info->monspecs.dclkmax;
    }

    timings->hactive = var->xres;
    timings->vactive = var->yres;

    if (var->vmode & FB_VMODE_INTERLACED) {
        timings->vactive /= 2;
        interlace = 2;
    }

    if (var->vmode & FB_VMODE_DOUBLE) {
        timings->vactive *= 2;
        dscan = 2;
    }

    switch (flags & ~FB_IGNOREMON) {
        case FB_MAXTIMINGS: /* maximize refresh rate */
            timings->hfreq = hfmax;
            fb_timings_hfreq(timings);

            if (timings->vfreq > vfmax) {
                timings->vfreq = vfmax;
                fb_timings_vfreq(timings);
            }

            if (timings->dclk > dclkmax) {
                timings->dclk = dclkmax;
                fb_timings_dclk(timings);
            }

            break;

        case FB_VSYNCTIMINGS: /* vrefresh driven */
            timings->vfreq = val;
            fb_timings_vfreq(timings);
            break;

        case FB_HSYNCTIMINGS: /* hsync driven */
            timings->hfreq = val;
            fb_timings_hfreq(timings);
            break;

        case FB_DCLKTIMINGS: /* pixelclock driven */
            timings->dclk = PICOS2KHZ(val) * 1000;
            fb_timings_dclk(timings);
            break;

        default:
            err = VMM_ERR_INVALID;
    }

    if (err || (!(flags & FB_IGNOREMON) && (timings->vfreq < vfmin || timings->vfreq > vfmax || timings->hfreq < hfmin || timings->hfreq > hfmax ||
                                            timings->dclk < dclkmin || timings->dclk > dclkmax))) {
        err = VMM_ERR_INVALID;
    } else {
        var->pixclock     = KHZ2PICOS(timings->dclk / 1000);
        var->hsync_len    = (timings->htotal * 8) / 100;
        var->right_margin = (timings->hblank / 2) - var->hsync_len;
        var->left_margin  = timings->hblank - var->right_margin - var->hsync_len;
        var->vsync_len    = udiv32((3 * interlace), dscan);
        var->lower_margin = udiv32((1 * interlace), dscan);
        var->upper_margin = udiv32((timings->vblank * interlace), dscan) - (var->vsync_len + var->lower_margin);
    }

    vmm_free(timings);
    return err;
}

VMM_ERR_XPORT_SYMBOL(fb_get_mode);
#else
/**
 * @brief 未启用 @c CONFIG_FB_MODE_HELPERS 时的 EDID 解析占位实现
 *
 * @details 不解析任何数据，直接报告失败。
 *
 * @param[in] edid EDID 数据（未使用）
 * @param[out] var 显示变量（未使用）
 *
 * @return 恒为 1（失败）
 */

int fb_parse_edid(unsigned char *edid, struct frame_buffer_var_screeninfo *var)
{
    return 1;
}

VMM_ERR_XPORT_SYMBOL(fb_parse_edid);

/**
 * @brief 未启用 @c CONFIG_FB_MODE_HELPERS 时的空实现
 *
 * @param[in] edid EDID 数据（未使用）
 * @param[out] specs 显示器参数（未使用）
 */

void fb_edid_to_monspecs(unsigned char *edid, struct fb_monspecs *specs) {}

VMM_ERR_XPORT_SYMBOL(fb_edid_to_monspecs);

/**
 * @brief 未启用 @c CONFIG_FB_MODE_HELPERS 时的空实现
 *
 * @param[in] edid E-EDID 数据（未使用）
 * @param[in,out] specs 显示器参数（未使用）
 */

void fb_edid_add_monspecs(unsigned char *edid, struct fb_monspecs *specs) {}

VMM_ERR_XPORT_SYMBOL(fb_edid_add_monspecs);

/**
 * @brief 未启用 @c CONFIG_FB_MODE_HELPERS 时的空实现
 *
 * @details 该配置下不存在由 EDID 解析生成的模式表，因此无需释放。
 *
 * @param[in] modedb 模式数组（未使用）
 */

void fb_destroy_modedb(struct fb_videomode *modedb) {}

VMM_ERR_XPORT_SYMBOL(fb_destroy_modedb);

/**
 * @brief 未启用 @c CONFIG_FB_MODE_HELPERS 时的 GTF 计算占位实现
 *
 * @details 不做任何计算，直接返回错误，调用者需自行提供时序。
 *
 * @param[in] flags 推算方式（未使用）
 * @param[in] val 输入值（未使用）
 * @param[in,out] var 显示变量（未使用）
 * @param[in] info 帧缓冲设备（未使用）
 *
 * @return 恒为 @c VMM_ERR_INVALID
 */

int fb_get_mode(int flags, uint32_t val, struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    return VMM_ERR_INVALID;
}

VMM_ERR_XPORT_SYMBOL(fb_get_mode);
#endif /* CONFIG_FB_MODE_HELPERS */

/**
 * @brief 按显示器能力校验给定显示变量是否可显示
 *
 * @details @c monspecs 无效时采用 640x480@60 的安全范围。像素时钟为 0
 *          直接判失败；否则由像素时钟、水平总数与帧总数（隔行减半、
 *          双扫描翻倍）反算行频（取整到 1kHz）与场频，再与行频、场频、
 *          像素时钟的上下限比较。
 *
 * @param[in] var 待校验的显示变量
 * @param[in] info 帧缓冲设备，提供 monspecs
 *
 * @return 0 表示模式在显示器能力范围内；@c VMM_ERR_INVALID 表示超范围
 *         或像素时钟为 0
 */
int fb_validate_mode(const struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    uint32_t hfreq, vfreq, htotal, vtotal, pixclock;
    uint32_t hfmin, hfmax, vfmin, vfmax, dclkmin, dclkmax;

    /*
     * If monspecs are invalid, use values that are enough
     * for 640x480@60
     */
    if (!info->monspecs.hfmax || !info->monspecs.vfmax || !info->monspecs.dclkmax || info->monspecs.hfmax < info->monspecs.hfmin ||
        info->monspecs.vfmax < info->monspecs.vfmin || info->monspecs.dclkmax < info->monspecs.dclkmin) {
        hfmin   = 29000;
        hfmax   = 30000;
        vfmin   = 60;
        vfmax   = 60;
        dclkmin = 0;
        dclkmax = 25000000;
    } else {
        hfmin   = info->monspecs.hfmin;
        hfmax   = info->monspecs.hfmax;
        vfmin   = info->monspecs.vfmin;
        vfmax   = info->monspecs.vfmax;
        dclkmin = info->monspecs.dclkmin;
        dclkmax = info->monspecs.dclkmax;
    }

    if (!var->pixclock) {
        return VMM_ERR_INVALID;
    }

    pixclock = PICOS2KHZ(var->pixclock) * 1000;

    htotal   = var->xres + var->right_margin + var->hsync_len + var->left_margin;
    vtotal   = var->yres + var->lower_margin + var->vsync_len + var->upper_margin;

    if (var->vmode & FB_VMODE_INTERLACED) {
        vtotal /= 2;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (var->vmode & FB_VMODE_DOUBLE) {
        vtotal *= 2;
    }

    hfreq = udiv32(pixclock, htotal);
    hfreq = (hfreq + 500) / 1000 * 1000;

    vfreq = udiv32(hfreq, vtotal);

    return (vfreq < vfmin || vfreq > vfmax || hfreq < hfmin || hfreq > hfmax || pixclock < dclkmin || pixclock > dclkmax) ? VMM_ERR_INVALID : 0;
}

VMM_ERR_XPORT_SYMBOL(fb_validate_mode);
