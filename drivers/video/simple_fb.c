/**
 * Copyright (c) 2019 Ashutosh Sharma.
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
 * @file simple_fb.c
 * @author Ashutosh Sharma (ashutosh.sharma.0204@gmail.com)
 * @brief  simple Framebuffer Driver
 *
 * This source is largely adapted from Linux sources:
 * drivers/video/simple_fb.c in the Linux kernel tree
 *
 * Copyright (C) 2010 Broadcom
 *
 * The original code is licensed under the GPL.
 */

#include <asm/sizes.h>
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

#define MODULE_DESC      "Simple Framebuffer Driver"
#define MODULE_AUTHOR    "Ashutosh Sharma"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (FB_CLASS_IPRIORITY + 1)
#define MODULE_INIT      simple_fb_init
#define MODULE_EXIT      simple_fb_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

static const char *simple_name = "Simple FB";

struct simple_frame_buffer_info {
    uint32_t       xres, yres, xres_virtual, yres_virtual;
    uint32_t       pitch, bpp;
    uint32_t       xoffset, yoffset;
    virtual_addr_t base;
    uint32_t       screen_size;
    uint16_t       cmap[256];
};

/* save simple framebuffer parameters received from device tree */
struct simple_fb_data {
    uint32_t reg, width, height, depth, stride;
    char     status[8];
    char     format[16];
};

struct simple_fb {
    struct frame_buffer_info        fb;
    struct platform_device         *dev;
    struct simple_fb_data           data;
    struct simple_frame_buffer_info info;
    virtual_addr_t                  dma;
    uint32_t                        cmap[16];
};

#define to_simple(info) container_of(info, struct simple_fb, fb)

/**
 * @brief 依据每像素位数填写颜色位域
 *
 * @details 先清零透明色并清除三个颜色分量的 @c msb_right 标志，再按
 *          @p var 的 @c bits_per_pixel 设置各分量长度：1/2/4/8bpp 三分量
 *          长度都等于整像素位数；16bpp 时红蓝固定 5 位、绿保留 5 或 6 位
 *          （否则取 6）；24bpp 三分量各 8 位；32bpp 另加 8 位透明。
 *          最后按位宽推出各分量的偏移：24bpp 以上按红、绿、蓝、透明
 *          从低位起排列，16bpp 则按蓝、绿、红、透明排列。
 *
 * @param[in,out] var 待填写的显示参数，其 @c bits_per_pixel 决定分支
 *
 * @return 0 表示成功，-EINVAL 表示不支持该像素位宽
 */

static int simple_fb_set_bitfields(struct frame_buffer_var_screeninfo *var)
{
    int ret = 0;

    memset(&var->transp, 0, sizeof(var->transp));

    var->red.msb_right   = 0;
    var->green.msb_right = 0;
    var->blue.msb_right  = 0;

    switch (var->bits_per_pixel) {
        case 1:
        case 2:
        case 4:
        case 8:
            var->red.length   = var->bits_per_pixel;
            var->red.offset   = 0;
            var->green.length = var->bits_per_pixel;
            var->green.offset = 0;
            var->blue.length  = var->bits_per_pixel;
            var->blue.offset  = 0;
            break;

        case 16:
            var->red.length  = 5;
            var->blue.length = 5;

            /*
             * Green length can be 5 or 6 depending whether
             * we're operating in RGB555 or RGB565 mode.
             */
            if (var->green.length != 5 && var->green.length != 6) {
                var->green.length = 6;
            }

            break;

        case 24:
            var->red.length   = 8;
            var->blue.length  = 8;
            var->green.length = 8;
            break;

        case 32:
            var->red.length    = 8;
            var->green.length  = 8;
            var->blue.length   = 8;
            var->transp.length = 8;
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
    if (ret == 0 && var->bits_per_pixel >= 24) {
        var->red.offset    = 0;
        var->green.offset  = var->red.offset + var->red.length;
        var->blue.offset   = var->green.offset + var->green.length;
        var->transp.offset = var->blue.offset + var->blue.length;
    } else if (ret == 0 && var->bits_per_pixel >= 16) {
        var->blue.offset   = 0;
        var->green.offset  = var->blue.offset + var->blue.length;
        var->red.offset    = var->green.offset + var->green.length;
        var->transp.offset = var->red.offset + var->red.length;
    }

    return ret;
}

/**
 * @brief 校验并修正用户请求的显示参数
 *
 * @details 位宽为 0 时默认按 32bpp 处理，随后调用
 *          @c simple_fb_set_bitfields 生成颜色位域，失败即返回 -EINVAL。
 *          虚拟分辨率小于实际分辨率时抬高到实际值，@c yres_virtual 为
 *          -1 时取 480 作为“最大虚拟分辨率”；负的偏移量归零，过大的
 *          偏移量截断到虚拟分辨率减实际分辨率。最后按 @c vmode 折算
 *          垂直总行数（双扫翻倍、隔行减半），超过 1200 行时报错拒绝。
 *
 * @param[in,out] var 用户请求的显示参数，函数会就地修正
 * @param[in] info 当前帧缓冲信息（仅用于调试输出）
 *
 * @return 0 表示参数可接受，-EINVAL 表示位宽或垂直总行数不支持
 */

static int simple_fb_check_var(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
    /* info input, var output */
    int yres;

    /* info input, var output */
    DPRINTF(
        "%s: info(%p) %dx%d (%dx%d), %d, %d\n", __func__, info, info->var.xres, info->var.yres, info->var.xres_virtual, info->var.yres_virtual,
        (int)info->screen_size, info->var.bits_per_pixel);
    DPRINTF("%s: var(%p) %dx%d (%dx%d), %d\n", __func__, var, var->xres, var->yres, var->xres_virtual, var->yres_virtual, var->bits_per_pixel);

    if (!var->bits_per_pixel) {
        var->bits_per_pixel = 32;  // 16;
    }

    if (simple_fb_set_bitfields(var) != 0) {
        vmm_printf("simple_fb_check_var: invalid bits_per_pixel %d\n", var->bits_per_pixel);
        return -EINVAL;
    }

    if (var->xres_virtual < var->xres) {
        var->xres_virtual = var->xres;
    }

    /* use highest possible virtual resolution */
    if (var->yres_virtual == -1) {
        var->yres_virtual = 480;
        DPRINTF("%s: virtual resolution set to maximum of %dx%d\n", __func__, var->xres_virtual, var->yres_virtual);
    }

    if (var->yres_virtual < var->yres) {
        var->yres_virtual = var->yres;
    }

    if (var->xoffset < 0) {
        var->xoffset = 0;
    }

    if (var->yoffset < 0) {
        var->yoffset = 0;
    }

    /* truncate xoffset and yoffset to maximum if too high */
    if (var->xoffset > var->xres_virtual - var->xres) {
        var->xoffset = var->xres_virtual - var->xres - 1;
    }

    if (var->yoffset > var->yres_virtual - var->yres) {
        var->yoffset = var->yres_virtual - var->yres - 1;
    }

    yres = var->yres;

    if (var->vmode & FB_VMODE_DOUBLE) {
        yres *= 2;
    } else if (var->vmode & FB_VMODE_INTERLACED) {
        yres = (yres + 1) / 2;
    }

    if (yres > 1200) {
        vmm_printf(
            "%s: ERROR: VerticalTotal >= 1200; "
            "special treatment required! (TODO)\n",
            __func__);
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 应用新的显示参数到设备与帧缓冲固定参数
 *
 * @details 把 @p info 中当前的分辨率、虚拟分辨率、位宽、偏移保存到
 *          驱动私有结构，并记录显存物理地址与设备树给出的行跨度；
 *          同时更新 @c fix 中的 @c line_length、@c smem_start、@c smem_len、
 *          @c screen_size 与 @c screen_base，并按位宽选择伪彩或真彩视觉
 *          类型。@c screen_base 为空时直接触发 @c BUG。
 *
 * @param[in,out] info 帧缓冲信息，其 @c var 为输入、@c fix 被更新
 *
 * @return 恒为 0
 */

static int simple_fb_set_par(struct frame_buffer_info *info)
{
    struct simple_fb                *fb     = to_simple(info);
    struct simple_frame_buffer_info *fbinfo = &fb->info;

    fbinfo->xres                            = info->var.xres;
    fbinfo->yres                            = info->var.yres;
    fbinfo->xres_virtual                    = info->var.xres_virtual;
    fbinfo->yres_virtual                    = info->var.yres_virtual;
    fbinfo->bpp                             = info->var.bits_per_pixel;
    fbinfo->xoffset                         = info->var.xoffset;
    fbinfo->yoffset                         = info->var.yoffset;
    fbinfo->base                            = fb->dma;
    fbinfo->pitch                           = fb->data.stride;

    DPRINTF(
        "%s: info(%p) %dx%d (%dx%d), %d, %d\n", __func__, info, info->var.xres, info->var.yres, info->var.xres_virtual, info->var.yres_virtual,
        (int)info->screen_size, info->var.bits_per_pixel);

    fb->fb.fix.line_length = fbinfo->pitch;

    if (info->var.bits_per_pixel <= 8) {
        fb->fb.fix.visual = FB_VISUAL_PSEUDOCOLOR;
    } else {
        fb->fb.fix.visual = FB_VISUAL_TRUECOLOR;
    }

    fb->fb.fix.smem_start = fb->dma;
    fb->fb.fix.smem_len   = fbinfo->pitch * fbinfo->yres_virtual;
    fb->fb.screen_size    = fbinfo->screen_size;
    fb->fb.screen_base    = (void *)fb->dma;

    if (!fb->fb.screen_base) {
        BUG(); /* what can we do here */
    }

    fb->fb.screen_size = fbinfo->xres * fbinfo->yres;
    DPRINTF(
        "%s: start= %p,%p width=%d, height=%d, bpp=%d, "
        "pitch=%d size=%d\n",
        __func__, (void *)fb->fb.screen_base, (void *)fb->fb.fix.smem_start, fbinfo->xres, fbinfo->yres, fbinfo->bpp, fbinfo->pitch,
        fb->fb.screen_size);

    return 0;
}

/**
 * @brief 把 16 位定点颜色分量压缩进目标位域
 *
 * @details 先按“右移 16-length 位再与 (1<<length)-1 相与”的方式把
 *          @p val 的高位截取为 @p bf 描述的长度，然后左移到 @p bf 的
 *          偏移处，得到可直接或入像素字的值。
 *
 * @param[in] val 16 位定点颜色分量
 * @param[in] bf 目标颜色位域（长度与偏移）
 *
 * @return 已移位到目标位置的颜色值
 */

static inline uint32_t convert_bitfield(int val, struct frame_buffer_bitfield *bf)
{
    uint32_t mask = (1 << bf->length) - 1;
    return (val >> (16 - bf->length) & mask) << bf->offset;
}

/**
 * @brief 设置单个调色板表项
 *
 * @details 位宽不超过 8 时把颜色打包成 blue[0:4]、green[5:10]、
 *          red[11:15] 的 16 位格式写入驱动的 @c cmap（索引需小于 256），
 *          并在索引为 15 或 255 时调用 @c simple_fb_set_par 通知硬件
 *          （避免为 256 个表项逐次调用带来的开销）。位宽更大时仅对
 *          前 16 项按位域填充 @c pseudo_palette。
 *
 * @param[in] regno 颜色表索引
 * @param[in] red 红色分量（16 位定点）
 * @param[in] green 绿色分量（16 位定点）
 * @param[in] blue 蓝色分量（16 位定点）
 * @param[in] transp 透明度（16 位定点）
 * @param[in,out] info 帧缓冲信息
 *
 * @return 0 表示成功，非 0 表示索引超出 255
 */

static int simple_fb_setcolreg(uint32_t regno, uint32_t red, uint32_t green, uint32_t blue, uint32_t transp, struct frame_buffer_info *info)
{
    struct simple_fb *fb = to_simple(info);

    DPRINTF("%s: setcolreg %d:(%02x,%02x,%02x,%02x) %x\n", __func__, regno, red, green, blue, transp, fb->fb.fix.visual);

    if (fb->fb.var.bits_per_pixel <= 8) {
        if (regno < 256) {
            /* blue [0:4], green [5:10], red [11:15] */
            fb->info.cmap[regno] = ((red >> (16 - 5)) & 0x1f) << 11 | ((green >> (16 - 6)) & 0x3f) << 5 | ((blue >> (16 - 5)) & 0x1f) << 0;
        }

        /* Hack: we need to tell GPU the palette has changed, but currently
         * simple_fb_set_par takes noticable time when called for every (256)
         * colour. So just call it for what looks like the last colour in a
         * list for now.
         */
        if (regno == 15 || regno == 255) {
            simple_fb_set_par(info);
        }
    } else if (regno < 16) {
        fb->cmap[regno] = convert_bitfield(transp, &fb->fb.var.transp) | convert_bitfield(blue, &fb->fb.var.blue) |
                          convert_bitfield(green, &fb->fb.var.green) | convert_bitfield(red, &fb->fb.var.red);
    }

    return regno > 255;
}

/**
 * @brief 消隐屏幕（清屏）
 *
 * @details 该驱动无法改变显示控制器状态，因此无论 @p blank_mode 为何值
 *          都只是把可视区按字节清零：清零长度取 @c screen_size 与
 *          “每像素字节数”的乘积，逐字节写 0。
 *
 * @param[in] blank_mode 消隐模式（本实现忽略）
 * @param[in,out] info 帧缓冲信息，@c screen_base 为被清零的显存
 *
 * @return 恒为 @c VMM_OK
 */

static int simple_fb_blank(int blank_mode, struct frame_buffer_info *info)
{
    uint32_t i, screen_size;

    /*
     * We cannot change FB hardware state so just clear
     * the screen by writing zeros.
     */
    screen_size = info->screen_size * (info->var.bits_per_pixel >> 3);

    for (i = 0; i < screen_size; i++) {
        info->screen_base[i] = 0;
    }

    return VMM_OK;
}

static struct fb_ops simple_fb_ops = {
    .fb_check_var           = simple_fb_check_var,
    .fb_set_par             = simple_fb_set_par,
    .fb_setcolreg           = simple_fb_setcolreg,
    .fb_blank               = simple_fb_blank,
    .frame_buffer_fillrect  = cframe_buffer_fillrect,
    .frame_buffer_copyarea  = cframe_buffer_copyarea,
    .frame_buffer_imageblit = cframe_buffer_imageblit,
};

/**
 * @brief 初始化并注册简单帧缓冲设备
 *
 * @details 绑定操作集、默认标志与伪调色板，填写固定参数（标识、类型、
 *          平移/回绕步长、加速器）、可变参数（由设备树得到的宽高与
 *          位宽、非隔行、立即生效）、显示器频率范围，并按位宽生成颜色
 *          位域。随后分配 256 项调色板并调用 @c fb_set_var 应用初始
 *          模式，最后调用 @c register_framebuffer 完成注册。
 *
 * @param[in,out] fb 驱动私有结构，其内嵌的 @c fb 会被初始化并注册
 *
 * @return 0 表示注册成功，负值为调色板分配或注册失败的错误码
 */

static int simple_fb_register(struct simple_fb *fb)
{
    int ret;

    fb->fb.fbops          = &simple_fb_ops;
    fb->fb.flags          = FBINFO_FLAG_DEFAULT;
    fb->fb.pseudo_palette = fb->cmap;

    strncpy(fb->fb.fix.id, simple_name, sizeof(fb->fb.fix.id));
    fb->fb.fix.type           = FB_TYPE_PACKED_PIXELS;
    fb->fb.fix.type_aux       = 0;
    fb->fb.fix.xpanstep       = 0;
    fb->fb.fix.ypanstep       = 0;
    fb->fb.fix.ywrapstep      = 0;
    fb->fb.fix.accel          = FB_ACCEL_NONE;

    fb->fb.var.xres           = fb->data.width;
    fb->fb.var.yres           = fb->data.height;
    fb->fb.var.xres_virtual   = fb->data.width;
    fb->fb.var.yres_virtual   = fb->data.height;
    fb->fb.var.bits_per_pixel = fb->data.depth;
    fb->fb.var.vmode          = FB_VMODE_NONINTERLACED;
    fb->fb.var.activate       = FB_ACTIVATE_NOW;
    fb->fb.var.nonstd         = 0;
    fb->fb.var.height         = -1; /* height of picture in mm */
    fb->fb.var.width          = -1; /* width of picture in mm */
    fb->fb.var.accel_flags    = 0;

    fb->fb.monspecs.hfmin     = 0;
    fb->fb.monspecs.hfmax     = 100000;
    fb->fb.monspecs.vfmin     = 0;
    fb->fb.monspecs.vfmax     = 400;
    fb->fb.monspecs.dclkmin   = 1000000;
    fb->fb.monspecs.dclkmax   = 100000000;

    simple_fb_set_bitfields(&fb->fb.var);

    /* Allocate colourmap. */
    ret = fb_alloc_cmap(&fb->fb.cmap, 256, 0);

    if (ret) {
        vmm_printf("fb_alloc_cmap fail\n");
        goto out;
    }

    fb_set_var(&fb->fb, &fb->fb.var);

    ret = register_framebuffer(&fb->fb);

    if (ret == 0) {
        goto out;
    }

    vmm_linfo("simple_fb", "registered framebuffer (%dx%d@%d)\n", fb->data.width, fb->data.height, fb->data.depth);
out:
    return ret;
}

/**
 * @brief 探测并注册设备树描述的简单帧缓冲
 *
 * @details 分配并清零驱动私有结构后，从设备树依次取得显存地址
 *          （regmap 第 0 项）、@c status（要求为 "okay"）、@c width、
 *          @c height、@c stride 与 @c format；目前仅接受 "a8r8g8b8"
 *          格式并据此设定位宽 32，其余格式报错退出。全部成功后调用
 *          @c simple_fb_register，注册成功则把私有结构挂到设备上。
 *          任一失败路径都会释放已分配的私有结构。
 *
 * @param[in] dev 匹配到的平台设备，其设备树节点提供上述属性
 *
 * @return 0 表示成功，负值为错误码（含 -ENOMEM 与设备树读取错误）
 *
 * @note 格式不受支持时的日志把 @c format 与 @c simple_name 的实参顺序
 *       写反了（格式串为 "%s: [%s]"）。属代码现状，本批仅登记不改。
 */

static int simple_fb_probe(vmm_device_t *dev)
{
    int               ret = VMM_OK;
    struct simple_fb *fb;
    const char       *format;
    const char       *status;

    fb = kmalloc(sizeof(struct simple_fb), GFP_KERNEL);

    if (!fb) {
        vmm_printf("Could not allocate new simple_fb struct\n");
        ret = -ENOMEM;
        goto out;
    }

    memset(fb, 0, sizeof(struct simple_fb));

    fb->dev = dev;

    /* Get base address of simple framebuffer */
    ret     = vmm_device_tree_request_regmap(dev->of_node, &fb->dma, 0, "SIMPLE_FB");

    if (ret) {
        vmm_printf("%s: Could get base address\n", simple_name);
        goto fail_destroy_fb;
    }

    /* Get simple framebuffer parameters */
    format = fb->data.format;
    status = fb->data.status;

    ret    = of_property_read_string(dev->of_node, "status", &status);

    if (ret) {
        vmm_printf("%s: Not able to get status\n", simple_name);
        goto fail_destroy_fb;
    }

    /* make sure status is okay */
    if (strcmp(status, "okay") != 0) {
        vmm_printf("%s: status: %s", simple_name, status);
        goto fail_destroy_fb;
    }

    ret = of_property_read_u32(dev->of_node, "width", &fb->data.width);

    if (ret) {
        vmm_printf("%s: Not able to get width\n", simple_name);
        goto fail_destroy_fb;
    }

    ret = of_property_read_u32(dev->of_node, "height", &fb->data.height);

    if (ret) {
        vmm_printf("%s: Not able to get height\n", simple_name);
        goto fail_destroy_fb;
    }

    ret = of_property_read_u32(dev->of_node, "stride", &fb->data.stride);

    if (ret) {
        vmm_printf("%s: Not able to get stride/pitch\n", simple_name);
        goto fail_destroy_fb;
    }

    ret = of_property_read_string(dev->of_node, "format", &format);

    if (ret) {
        vmm_printf("%s: Not able to get fb format\n", simple_name);
        goto fail_destroy_fb;
    }

    /* add support for more graphics options */
    if (strcmp(format, "a8r8g8b8") == 0) {
        fb->data.depth = 32;
    } else {
        vmm_printf("%s: [%s] format not supported by this driver\n", format, simple_name);
        goto fail_destroy_fb;
    }

    ret = simple_fb_register(fb);

    if (ret == 0) {
        platform_set_drvdata(dev, fb);
        goto out;
    }

fail_destroy_fb:
    kfree(fb);
out:
    return ret;
}

/**
 * @brief 卸载简单帧缓冲设备
 *
 * @details 取出并清空设备私有数据，注销帧缓冲、释放调色板，最后释放
 *          驱动私有结构。
 *
 * @param[in,out] dev 待移除的平台设备
 *
 * @return 恒为 0
 */

static int simple_fb_remove(vmm_device_t *dev)
{
    struct simple_fb *fb = platform_get_drvdata(dev);

    platform_set_drvdata(dev, NULL);

    unregister_framebuffer(&fb->fb);
    fb_dealloc_cmap(&fb->fb.cmap);
    kfree(fb);

    return 0;
}

static struct vmm_device_tree_nodeid simple_fb_devid_table[] = {
    {.compatible = "simple-framebuffer"},
    {/* end of list */},
};

static vmm_driver_t simple_fb_driver = {
    .name        = "simple_fb",
    .match_table = simple_fb_devid_table,
    .probe       = simple_fb_probe,
    .remove      = simple_fb_remove,
};

/**
 * @brief 模块初始化入口
 *
 * @details 向设备驱动框架注册 @c simple_fb_driver，由框架按兼容字符串
 *          "simple-framebuffer" 匹配设备后调用 probe。
 *
 * @return 驱动注册结果，0 表示成功
 */

static int __init simple_fb_init(void)
{
    return vmm_device_driver_register_driver(&simple_fb_driver);
}

/**
 * @brief 模块退出入口
 *
 * @details 从设备驱动框架注销 @c simple_fb_driver，已绑定设备会先触发
 *          remove。
 *
 * @return 无
 */

static void __exit simple_fb_exit(void)
{
    vmm_device_driver_unregister_driver(&simple_fb_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
