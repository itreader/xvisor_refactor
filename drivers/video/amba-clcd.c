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
 * @file amba-clcd.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM PrimeCell PL110 Color LCD Controller
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/amba-clcd.c
 *
 * Copyright (C) 2001 ARM Limited, by David A Rusling
 * Updated to 2.5, Deep Blue Solutions Ltd.
 *
 * The original code is licensed under the GPL.
 */
#include <linux/amba/bus.h>
#include <linux/amba/clcd.h>
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/frame_buffer.h>
#include <linux/hardirq.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/string.h>

#include <asm/sizes.h>

#define MODULE_DESC      "AMBA CLCD Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (FB_CLASS_IPRIORITY + 1)
#define MODULE_INIT      amba_clcdfb_init
#define MODULE_EXIT      amba_clcdfb_exit

#define to_clcd(info)    container_of(info, struct clcd_fb, fb)

/* This is limited to 16 characters when displayed by X startup */
static const char *clcd_name = "CLCD FB";

/**
 * @brief 在原子上下文与进程上下文中分别使用忙等或睡眠延时
 *
 * @details 控制器使能/关闭序列要求插入固定延时，而这两个流程既可能由
 *          进程上下文调用，也可能在中断上下文调用。函数通过 @c in_atomic
 *          判断当前上下文：原子上下文不能用 @c msleep（会睡眠），改用
 *          @c mdelay 忙等；否则使用 @c msleep 让出 CPU。
 *
 * @param[in] ms 延时毫秒数
 */
static inline void clcdfb_sleep(uint32_t ms)
{
    if (in_atomic()) {
        mdelay(ms);
    } else {
        msleep(ms);
    }
}

/**
 * @brief 依据当前帧缓冲起始地址与 yoffset 设置上/下基址寄存器
 *
 * @details 上基址 = @c smem_start + @c yoffset * @c line_length，即按当前
 *          纵向偏移平移显示起点，实现 Y 方向平移（pan）。下基址在上基址
 *          基础上再推进 @c yres * @c line_length / 2，用于 PL110/PL111 的
 *          双缓冲（半屏）显示机制；两者分别写入 @c CLCD_UBAS 与
 *          @c CLCD_LBAS 寄存器。
 *
 * @param[in] fb CLCD 帧缓冲设备
 */

static inline void clcdfb_set_start(struct clcd_fb *fb)
{
    uint64_t ustart = fb->fb.fix.smem_start;
    uint64_t lstart;

    ustart += fb->fb.var.yoffset * fb->fb.fix.line_length;
    lstart = ustart + fb->fb.var.yres * fb->fb.fix.line_length / 2;

    writel(ustart, fb->regs + CLCD_UBAS);
    writel(lstart, fb->regs + CLCD_LBAS);
}

/**
 * @brief 关闭 CLCD 控制器输出、电源与时钟
 *
 * @details 依次：回调板级 @c disable 钩子；读取控制寄存器，若 @c CNTL_LCDPWR
 *          置位则清除并回写后延时 20ms 等待面板掉电；若 @c CNTL_LCDEN 置位
 *          则清除并回写停止控制器；最后在 @c clock_enabled 为真时清零该标志
 *          并关闭时钟源。重复调用是安全的（各步骤均先判断状态）。
 *
 * @param[in] fb CLCD 帧缓冲设备
 */

static void clcdfb_disable(struct clcd_fb *fb)
{
    uint32_t val;

    if (fb->board->disable) {
        fb->board->disable(fb);
    }

    val = readl(fb->regs + fb->off_cntl);

    if (val & CNTL_LCDPWR) {
        val &= ~CNTL_LCDPWR;
        writel(val, fb->regs + fb->off_cntl);

        clcdfb_sleep(20);
    }

    if (val & CNTL_LCDEN) {
        val &= ~CNTL_LCDEN;
        writel(val, fb->regs + fb->off_cntl);
    }

    /*
     * Disable CLCD clock source.
     */
    if (fb->clock_enabled) {
        fb->clock_enabled = false;
        clock_disable(fb->clk);
    }
}

/**
 * @brief 按“时钟-使能-供电-板级”顺序启动 CLCD 输出
 *
 * @details 若时钟尚未开启则开启并置 @c clock_enabled；随后在传入的控制值
 *          上置 @c CNTL_LCDEN 写回并延时 20ms，再置 @c CNTL_LCDPWR 写回完成
 *          上电；最后调用板级 @c enable 钩子做面板侧配置。
 *
 * @param[in] fb CLCD 帧缓冲设备
 * @param[in] cntl 控制器控制寄存器值（调用者通常传入已缓存的 @c clcd_cntl）
 */

static void clcdfb_enable(struct clcd_fb *fb, uint32_t cntl)
{
    /*
     * Enable the CLCD clock source.
     */
    if (!fb->clock_enabled) {
        fb->clock_enabled = true;
        clock_enable(fb->clk);
    }

    /*
     * Bring up by first enabling..
     */
    cntl |= CNTL_LCDEN;
    writel(cntl, fb->regs + fb->off_cntl);

    clcdfb_sleep(20);

    /*
     * and now apply power.
     */
    cntl |= CNTL_LCDPWR;
    writel(cntl, fb->regs + fb->off_cntl);

    /*
     * finally, enable the interface.
     */
    if (fb->board->enable) {
        fb->board->enable(fb);
    }
}

/**
 * @brief 依据面板与板级能力推导像素格式位域并写回 var
 *
 * @details 能力集取 @c panel->caps 与 @c board->caps 的交集；若二者未提供
 *          能力集，则退化为按 @c panel->cntl 的 @c CNTL_BGR 位选择 RGB/BGR，
 *          并屏蔽当年不支持的 444 模式。非 TFT 面板再屏蔽 888 模式。
 *          随后按 @c bits_per_pixel 分支：1/2/4/8 位仅接受 5551 能力；
 *          16 位在 444/5551/565 中按绿色位宽选择（无法匹配时优先 565，
 *          其次 5551，最后 444）；32 位要求 888 能力；其余位宽报错。
 *          对 16 位及以上，按能力与调用者给定的通道偏移决定 BGR 或 RGB
 *          排布（BGR 时蓝在低位，RGB 时红在低位）。
 *
 * @param[in] fb CLCD 帧缓冲设备，提供面板与板级能力
 * @param[in,out] var 帧缓冲变量，输入像素位宽与期望偏移，输出各通道位域
 *
 * @return 0 表示成功；@c -EINVAL 表示位宽或所需像素格式不被硬件支持
 */

static int clcdfb_set_bitfields(struct clcd_fb *fb, struct frame_buffer_var_screeninfo *var)
{
    uint32_t caps;
    int      ret = 0;

    if (fb->panel->caps && fb->board->caps) {
        caps = fb->panel->caps & fb->board->caps;
    } else {
        /* Old way of specifying what can be used */
        caps = fb->panel->cntl & CNTL_BGR ? CLCD_CAP_BGR : CLCD_CAP_RGB;
        /* But mask out 444 modes as they weren't supported */
        caps &= ~CLCD_CAP_444;
    }

    /* Only TFT panels can do RGB888/BGR888 */
    if (!(fb->panel->cntl & CNTL_LCDTFT)) {
        caps &= ~CLCD_CAP_888;
    }

    memset(&var->transp, 0, sizeof(var->transp));

    var->red.msb_right   = 0;
    var->green.msb_right = 0;
    var->blue.msb_right  = 0;

    switch (var->bits_per_pixel) {
        case 1:
        case 2:
        case 4:
        case 8:
            /* If we can't do 5551, reject */
            caps &= CLCD_CAP_5551;

            if (!caps) {
                ret = -EINVAL;
                break;
            }

            var->red.length   = var->bits_per_pixel;
            var->red.offset   = 0;
            var->green.length = var->bits_per_pixel;
            var->green.offset = 0;
            var->blue.length  = var->bits_per_pixel;
            var->blue.offset  = 0;
            break;

        case 16:

            /* If we can't do 444, 5551 or 565, reject */
            if (!(caps & (CLCD_CAP_444 | CLCD_CAP_5551 | CLCD_CAP_565))) {
                ret = -EINVAL;
                break;
            }

            /*
             * Green length can be 4, 5 or 6 depending whether
             * we're operating in 444, 5551 or 565 mode.
             */
            if (var->green.length == 4 && caps & CLCD_CAP_444) {
                caps &= CLCD_CAP_444;
            }

            if (var->green.length == 5 && caps & CLCD_CAP_5551) {
                caps &= CLCD_CAP_5551;
            } else if (var->green.length == 6 && caps & CLCD_CAP_565) {
                caps &= CLCD_CAP_565;
            } else {
                /*
                 * PL110 officially only supports RGB555,
                 * but may be wired up to allow RGB565.
                 */
                if (caps & CLCD_CAP_565) {
                    var->green.length = 6;
                    caps &= CLCD_CAP_565;
                } else if (caps & CLCD_CAP_5551) {
                    var->green.length = 5;
                    caps &= CLCD_CAP_5551;
                } else {
                    var->green.length = 4;
                    caps &= CLCD_CAP_444;
                }
            }

            if (var->green.length >= 5) {
                var->red.length  = 5;
                var->blue.length = 5;
            } else {
                var->red.length  = 4;
                var->blue.length = 4;
            }

            break;

        case 32:
            /* If we can't do 888, reject */
            caps &= CLCD_CAP_888;

            if (!caps) {
                ret = -EINVAL;
                break;
            }

            var->red.length   = 8;
            var->green.length = 8;
            var->blue.length  = 8;
            break;

        default:
            ret = -EINVAL;
            break;
    }

    /*
     * >= 16bpp displays have separate colour component bitfields
     * encoded in the pixel data.  Calculate their position from
     * the bitfield length defined above.
     */
    if (ret == 0 && var->bits_per_pixel >= 16) {
        bool bgr, rgb;

        bgr = caps & CLCD_CAP_BGR && var->blue.offset == 0;
        rgb = caps & CLCD_CAP_RGB && var->red.offset == 0;

        if (!bgr && !rgb) {
            /*
             * The requested format was not possible, try just
             * our capabilities.  One of BGR or RGB must be
             * supported.
             */
            bgr = caps & CLCD_CAP_BGR;
        }

        if (bgr) {
            var->blue.offset  = 0;
            var->green.offset = var->blue.offset + var->blue.length;
            var->red.offset   = var->green.offset + var->green.length;
        } else {
            var->red.offset   = 0;
            var->green.offset = var->red.offset + var->red.length;
            var->blue.offset  = var->green.offset + var->green.length;
        }
    }

    return ret;
}

/**
 * @brief 校验调用者请求的显示模式是否可被本控制器接受
 *
 * @details 先调用板级 @c check 钩子（板级可修正 var），再检查
 *          @c xres_virtual * bpp / 8 * yres_virtual 是否超过当前分配的
 *          @c smem_len，最后调用 @c clcdfb_set_bitfields 推导像素位域。
 *          任一步失败即返回，不再继续。
 *
 * @param[in,out] var 待校验/修正的帧缓冲变量
 * @param[in] info 帧缓冲设备
 *
 * @return 0 表示通过；@c -EINVAL 表示显存不足或像素格式不支持
 */

static int clcdfb_check_var(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    struct clcd_fb *fb  = to_clcd(info);
    int             ret = -EINVAL;

    if (fb->board->check) {
        ret = fb->board->check(fb, var);
    }

    if (ret == 0 && var->xres_virtual * var->bits_per_pixel / 8 * var->yres_virtual > fb->fb.fix.smem_len) {
        ret = -EINVAL;
    }

    if (ret == 0) {
        ret = clcdfb_set_bitfields(fb, var);
    }

    return ret;
}

/**
 * @brief 把当前 var 应用到 CLCD 硬件寄存器
 *
 * @details 先按 @c xres_virtual * bpp / 8 重算行跨度，并按 bpp 是否大于 8
 *          选择伪彩色或真彩色视觉类型；再调用板级 @c decode 把 var 转换为
 *          时序寄存器组，关闭控制器后写入 TIM0..TIM3，设置显存基址，按
 *          pixclock 反算像素时钟频率（1e12/pixclock Hz，整数除法）并设置
 *          时钟，缓存控制值后重新使能控制器。
 *
 * @param[in] info 帧缓冲设备
 *
 * @return 恒为 0
 */

static int clcdfb_set_par(struct frame_buffer_info *info)
{
    struct clcd_fb  *fb = to_clcd(info);
    struct clcd_regs regs;

    fb->fb.fix.line_length = fb->fb.var.xres_virtual * fb->fb.var.bits_per_pixel / 8;

    if (fb->fb.var.bits_per_pixel <= 8) {
        fb->fb.fix.visual = FB_VISUAL_PSEUDOCOLOR;
    } else {
        fb->fb.fix.visual = FB_VISUAL_TRUECOLOR;
    }

    fb->board->decode(fb, &regs);

    clcdfb_disable(fb);

    writel(regs.tim0, fb->regs + CLCD_TIM0);
    writel(regs.tim1, fb->regs + CLCD_TIM1);
    writel(regs.tim2, fb->regs + CLCD_TIM2);
    writel(regs.tim3, fb->regs + CLCD_TIM3);

    clcdfb_set_start(fb);

    clock_set_rate(fb->clk, udiv32(1000000000, regs.pixclock) * 1000);

    fb->clcd_cntl = regs.cntl;

    clcdfb_enable(fb, regs.cntl);

#ifdef DEBUG
    printk(
        KERN_INFO "CLCD: Registers set to\n"
                  "  %08x %08x %08x %08x\n"
                  "  %08x %08x %08x %08x\n",
        readl(fb->regs + CLCD_TIM0), readl(fb->regs + CLCD_TIM1), readl(fb->regs + CLCD_TIM2), readl(fb->regs + CLCD_TIM3),
        readl(fb->regs + CLCD_UBAS), readl(fb->regs + CLCD_LBAS), readl(fb->regs + fb->off_ienb), readl(fb->regs + fb->off_cntl));
#endif

    return 0;
}

/**
 * @brief 切换帧缓冲使用的物理显存区域
 *
 * @details 先检查当前虚拟分辨率所需字节数是否不超过新的 @p len，超出则
 *          拒绝；随后关闭控制器，更新 @c smem_start 与 @c smem_len，按新基址
 *          重设上/下基址寄存器，并用缓存的控制值重新使能。
 *
 * @param[in] info 帧缓冲设备
 * @param[in] start 新显存的物理起始地址
 * @param[in] len 新显存长度（字节）
 *
 * @return 0 表示成功；@c -EINVAL 表示新显存容纳不下当前分辨率
 */

static int clcdfb_set_smem(struct frame_buffer_info *info, uint64_t start, uint32_t len)
{
    struct clcd_fb *fb = to_clcd(info);

    if (info->var.xres_virtual * info->var.bits_per_pixel / 8 * info->var.yres_virtual > len) {
        return -EINVAL;
    }

    clcdfb_disable(fb);

    fb->fb.fix.smem_start = start;
    fb->fb.fix.smem_len   = len;

    clcdfb_set_start(fb);

    clcdfb_enable(fb, fb->clcd_cntl);

    return 0;
}

/**
 * @brief 把 16 位颜色分量压缩并移位到像素字中的目标位域
 *
 * @details 输入按 16 位精度给出（0..65535），先取高 @c length 位
 *          （右移 16-length 后与 (1<<length)-1 相与），再左移到
 *          @c bf->offset 指定的位置。若位宽为 0，移位量 16 属于未定义行为，
 *          调用者需保证位域已初始化。
 *
 * @param[in] val 16 位精度的颜色分量值
 * @param[in] bf 目标位域描述（长度与偏移）
 *
 * @return 可直接按位或进像素值的已移位分量
 */

static inline uint32_t convert_bitfield(int val, struct frame_buffer_bitfield *bf)
{
    uint32_t mask = (1 << bf->length) - 1;

    return (val >> (16 - bf->length) & mask) << bf->offset;
}

/**
 * @brief 设置调色板项：软件伪调色板与硬件 CLUT 双写
 *
 * @details 输入各分量均为 16 位精度。@p regno 小于 16 时，按当前像素位域
 *          把透明/蓝/绿/红打包写入驱动的 @c cmap 软件调色板。当视觉类型为
 *          @c FB_VISUAL_PSEUDOCOLOR 且 @p regno 小于 256 时，另把 RGB 各取
 *          高 5 位组成 15 位值写入硬件 CLUT：CLUT 寄存器按 32 位成对存放，
 *          偶/奇索引分别位于低/高 16 位，故先读-改-写保留另一半；若控制
 *          寄存器 @c CNTL_BEBO 置位（大端字节序），索引需异或 1 交换位置。
 *
 * @param[in] regno 调色板索引
 * @param[in] red 红色分量（16 位精度）
 * @param[in] green 绿色分量（16 位精度）
 * @param[in] blue 蓝色分量（16 位精度）
 * @param[in] transp 透明分量（16 位精度）
 * @param[in] info 帧缓冲设备
 *
 * @return 0 表示索引有效；非 0（即 @p regno 大于 255）表示索引越界
 */
static int clcdfb_setcolreg(uint32_t regno, uint32_t red, uint32_t green, uint32_t blue, uint32_t transp, struct frame_buffer_info *info)
{
    struct clcd_fb *fb = to_clcd(info);

    if (regno < 16) {
        fb->cmap[regno] = convert_bitfield(transp, &fb->fb.var.transp) | convert_bitfield(blue, &fb->fb.var.blue) |
                          convert_bitfield(green, &fb->fb.var.green) | convert_bitfield(red, &fb->fb.var.red);
    }

    if (fb->fb.fix.visual == FB_VISUAL_PSEUDOCOLOR && regno < 256) {
        int      hw_reg = CLCD_PALETTE + ((regno * 2) & ~3);
        uint32_t val, mask, newval;

        newval = (red >> 11) & 0x001f;
        newval |= (green >> 6) & 0x03e0;
        newval |= (blue >> 1) & 0x7c00;

        /*
         * 3.2.11: if we're configured for big endian
         * byte order, the palette entries are swapped.
         */
        if (fb->clcd_cntl & CNTL_BEBO) {
            regno ^= 1;
        }

        if (regno & 1) {
            newval <<= 16;
            mask = 0x0000ffff;
        } else {
            mask = 0xffff0000;
        }

        val = readl(fb->regs + hw_reg) & mask;
        writel(val | newval, fb->regs + hw_reg);
    }

    return regno > 255;
}

/**
 * @brief 依据 blank_mode 直接关闭或重新使能显示输出
 *
 * @details 实现是二值的：@p blank_mode 为 0（FB_BLANK_UNBLANK）时用缓存的
 *          控制值重新使能控制器，其它值一律关闭控制器。并未实现 VESA 的
 *          分级消隐（仅挂起 vsync/hsync 或省电模式），任何非 0 值效果相同。
 *
 * @param[in] blank_mode 消隐模式，0 表示取消消隐
 * @param[in] info 帧缓冲设备
 *
 * @return 恒为 0
 */
static int clcdfb_blank(int blank_mode, struct frame_buffer_info *info)
{
    struct clcd_fb *fb = to_clcd(info);

    if (blank_mode != 0) {
        clcdfb_disable(fb);
    } else {
        clcdfb_enable(fb, fb->clcd_cntl);
    }

    return 0;
}

static struct fb_ops clcdfb_ops = {
    .fb_check_var           = clcdfb_check_var,
    .fb_set_par             = clcdfb_set_par,
    .fb_set_smem            = clcdfb_set_smem,
    .fb_setcolreg           = clcdfb_setcolreg,
    .fb_blank               = clcdfb_blank,
    .frame_buffer_fillrect  = cframe_buffer_fillrect,
    .frame_buffer_copyarea  = cframe_buffer_copyarea,
    .frame_buffer_imageblit = cframe_buffer_imageblit,
};

/**
 * @brief 完成 CLCD 设备注册：映射寄存器、初始化变量并注册帧缓冲
 *
 * @details 若为 PL111（厂商 0x41、部件号 0x111）则固定 IENB/CNTL 偏移，
 *          否则按 @p is_versatile 在 PL111 与 PL110 的偏移布局间选择。
 *          之后获取并使能时钟、从设备树读取寄存器物理地址与长度、映射
 *          寄存器，填充 @c fb_ops、标志、伪调色板与 fix 字段，由面板模式
 *          初始化 var，设置显示器频率范围，推导像素位域，分配 256 项
 *          调色板，屏蔽中断，调用 @c fb_set_var 应用模式并注册帧缓冲。
 *          失败时按获取顺序反向释放：调色板、寄存器映射、时钟。
 *
 * @param[in] fb 已由板级 setup 初始化的 CLCD 设备
 * @param[in] is_versatile 是否为 Versatile 平台（影响寄存器偏移选择）
 *
 * @return 0 表示注册成功；否则为负的错误码（时钟、设备树、映射、内存
 *         或注册失败）
 */

static int clcdfb_register(struct clcd_fb *fb, bool is_versatile)
{
    int             ret;
    physical_addr_t mmio_pa;
    physical_size_t mmio_sz;

    /*
     * ARM PL111 always has IENB at 0x1c; it's only PL110
     * which is reversed on some platforms.
     */
    if (amba_manf(fb->dev) == 0x41 && amba_part(fb->dev) == 0x111) {
        fb->off_ienb = CLCD_PL111_IENB;
        fb->off_cntl = CLCD_PL111_CNTL;
    } else {
        if (is_versatile) {
            fb->off_ienb = CLCD_PL111_IENB;
            fb->off_cntl = CLCD_PL111_CNTL;
        } else {
            fb->off_ienb = CLCD_PL110_IENB;
            fb->off_cntl = CLCD_PL110_CNTL;
        }
    }

    fb->clk = clock_get(fb->dev, NULL);

    if (IS_ERR(fb->clk)) {
        ret = PTR_ERR(fb->clk);
        goto out;
    }

    ret = clock_prepare(fb->clk);

    if (ret) {
        goto free_clock;
    }

    fb->fb.dev.parent = fb->dev;

    ret               = vmm_device_tree_regaddr(fb->dev->of_node, &mmio_pa, 0);

    if (ret) {
        goto clock_unprep;
    }

    fb->fb.fix.mmio_start = mmio_pa;

    ret                   = vmm_device_tree_regsize(fb->dev->of_node, &mmio_sz, 0);

    if (ret) {
        goto clock_unprep;
    }

    fb->fb.fix.mmio_len = mmio_sz;

    ret                 = vmm_device_tree_request_regmap(fb->dev->of_node, (virtual_addr_t *)&fb->regs, 0, "AMBA CLCD");

    if (ret) {
        printk(KERN_ERR "CLCD: unable to map registers\n");
        ret = -ENOMEM;
        goto clock_unprep;
    }

    fb->fb.fbops          = &clcdfb_ops;
    fb->fb.flags          = FBINFO_FLAG_DEFAULT;
    fb->fb.pseudo_palette = fb->cmap;

    if (strlcpy(fb->fb.fix.id, clcd_name, sizeof(fb->fb.fix.id)) >= sizeof(fb->fb.fix.id)) {
        ret = -EOVERFLOW;
        goto unmap;
    }

    fb->fb.fix.type           = FB_TYPE_PACKED_PIXELS;
    fb->fb.fix.type_aux       = 0;
    fb->fb.fix.xpanstep       = 0;
    fb->fb.fix.ypanstep       = 0;
    fb->fb.fix.ywrapstep      = 0;
    fb->fb.fix.accel          = FB_ACCEL_NONE;

    fb->fb.var.xres           = fb->panel->mode.xres;
    fb->fb.var.yres           = fb->panel->mode.yres;
    fb->fb.var.xres_virtual   = fb->panel->mode.xres;
    fb->fb.var.yres_virtual   = fb->panel->mode.yres;
    fb->fb.var.bits_per_pixel = fb->panel->bpp;
    fb->fb.var.grayscale      = fb->panel->grayscale;
    fb->fb.var.pixclock       = fb->panel->mode.pixclock;
    fb->fb.var.left_margin    = fb->panel->mode.left_margin;
    fb->fb.var.right_margin   = fb->panel->mode.right_margin;
    fb->fb.var.upper_margin   = fb->panel->mode.upper_margin;
    fb->fb.var.lower_margin   = fb->panel->mode.lower_margin;
    fb->fb.var.hsync_len      = fb->panel->mode.hsync_len;
    fb->fb.var.vsync_len      = fb->panel->mode.vsync_len;
    fb->fb.var.sync           = fb->panel->mode.sync;
    fb->fb.var.vmode          = fb->panel->mode.vmode;
    fb->fb.var.activate       = FB_ACTIVATE_NOW;
    fb->fb.var.nonstd         = 0;
    fb->fb.var.height         = fb->panel->height;
    fb->fb.var.width          = fb->panel->width;
    fb->fb.var.accel_flags    = 0;

    fb->fb.monspecs.hfmin     = 0;
    fb->fb.monspecs.hfmax     = 100000;
    fb->fb.monspecs.vfmin     = 0;
    fb->fb.monspecs.vfmax     = 400;
    fb->fb.monspecs.dclkmin   = 1000000;
    fb->fb.monspecs.dclkmax   = 100000000;

    /*
     * Make sure that the bitfields are set appropriately.
     */
    clcdfb_set_bitfields(fb, &fb->fb.var);

    /*
     * Allocate colourmap.
     */
    ret = fb_alloc_cmap(&fb->fb.cmap, 256, 0);

    if (ret) {
        goto unmap;
    }

    /*
     * Ensure interrupts are disabled.
     */
    writel(0, fb->regs + fb->off_ienb);

    fb_set_var(&fb->fb, &fb->fb.var);

    dev_info(fb->dev, "%s hardware, %s display\n", fb->board->name, fb->panel->mode.name);

    ret = register_framebuffer(&fb->fb);

    if (ret == 0) {
        goto out;
    }

    printk(KERN_ERR "CLCD: cannot register framebuffer (%d)\n", ret);

    fb_dealloc_cmap(&fb->fb.cmap);
unmap:
    vmm_device_tree_regunmap_release(fb->dev->of_node, (virtual_addr_t)fb->regs, 0);
clock_unprep:
    clock_unprepare(fb->clk);
free_clock:
    clock_put(fb->clk);
out:
    return ret;
}

/**
 * @brief CLCD 驱动探测：分配设备结构并交给注册流程
 *
 * @details 板级信息取自设备树节点的 @c system_data，缺失即返回
 *          @c -EINVAL；随后按兼容字符串 “arm,pl110,versatile” 判定平台
 *          变体，分配并清零 @c clcd_fb，保存设备与板级指针，调用板级
 *          @c setup 完成引脚/面板配置，再调用 @c clcdfb_register。成功时
 *          把设备私有数据指向该结构；失败时回调板级 @c remove 并释放内存。
 *
 * @param[in] dev 匹配到的虚拟化设备
 *
 * @return 0 表示成功；否则为负的错误码
 */

static int clcdfb_probe(vmm_device_t *dev)
{
    struct clcd_board *board = dev->of_node->system_data;
    struct clcd_fb    *fb;
    bool               is_versatile;
    int                ret;

    if (!board) {
        return -EINVAL;
    }

    if (vmm_device_tree_is_compatible(dev->of_node, "arm,pl110,versatile")) {
        is_versatile = TRUE;
    } else {
        is_versatile = FALSE;
    }

    fb = kzalloc(sizeof(struct clcd_fb), GFP_KERNEL);

    if (!fb) {
        printk(KERN_INFO "CLCD: could not allocate new clcd_fb struct\n");
        ret = -ENOMEM;
        goto out;
    }

    fb->dev   = dev;
    fb->board = board;

    dev_info(fb->dev, "PL%03x rev%u\n", amba_part(dev), amba_rev(dev));

    ret = fb->board->setup(fb);

    if (ret) {
        goto free_fb;
    }

    ret = clcdfb_register(fb, is_versatile);

    if (ret == 0) {
        dev->private = fb;
        goto out;
    }

    fb->board->remove(fb);
free_fb:
    kfree(fb);
out:
    return ret;
}

/**
 * @brief CLCD 驱动卸载：注销帧缓冲并释放全部资源
 *
 * @details 先清空设备私有指针，关闭控制器，注销帧缓冲，若调色板非空则
 *          释放，然后解除寄存器映射、取消时钟准备并释放时钟，最后回调
 *          板级 @c remove 并释放设备结构。
 *
 * @param[in] dev 要移除的虚拟化设备
 *
 * @return 恒为 0
 */

static int clcdfb_remove(vmm_device_t *dev)
{
    struct clcd_fb *fb = dev->private;

    dev->private       = NULL;

    clcdfb_disable(fb);
    unregister_framebuffer(&fb->fb);

    if (fb->fb.cmap.len) {
        fb_dealloc_cmap(&fb->fb.cmap);
    }

    vmm_device_tree_regunmap_release(fb->dev->of_node, (virtual_addr_t)fb->regs, 0);
    clock_unprepare(fb->clk);
    clock_put(fb->clk);

    fb->board->remove(fb);

    kfree(fb);

    return 0;
}

static struct vmm_device_tree_nodeid clcdfb_devid_table[] = {
    {.compatible = "arm,pl110"},
    {.compatible = "arm,pl110,versatile"},
    {.compatible = "arm,pl111"},
    {/* end of list */},
};

static vmm_driver_t clcdfb_driver = {
    .name        = "clcdfb-pl110",
    .match_table = clcdfb_devid_table,
    .probe       = clcdfb_probe,
    .remove      = clcdfb_remove,
};

/**
 * @brief 模块初始化入口：向 VMM 注册 CLCD 平台驱动
 *
 * @return 0 表示注册成功；否则为驱动注册失败的错误码
 */

static int __init amba_clcdfb_init(void)
{
    return vmm_device_driver_register_driver(&clcdfb_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit amba_clcdfb_exit(void)
{
    vmm_device_driver_unregister_driver(&clcdfb_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
