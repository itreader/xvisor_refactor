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
 * @file vesafb.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief framebuffer driver for VBE 2.0 compliant graphic boards
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/vesafb.c
 *
 * (c) 1998 Gerd Knorr <kraxel@goldbach.in-berlin.de>
 *
 * The original code is licensed under the GPL.
 */

#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/frame_buffer.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/screen_info.h>
#include <linux/string.h>

#include <asm/io.h>
#include <asm/mtrr.h>
#include <video/vga.h>

#define MODULE_DESC      "VESA 2.0 Framebuffer Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (FB_CLASS_IPRIORITY + 1)
#define MODULE_INIT      vesafb_init
#define MODULE_EXIT      vesafb_exit

#define dac_reg          (0x3c8)
#define dac_val          (0x3c9)

/* --------------------------------------------------------------------- */

static struct frame_buffer_var_screeninfo vesafb_defined = {
    .activate     = FB_ACTIVATE_NOW,
    .height       = -1,
    .width        = -1,
    .right_margin = 32,
    .upper_margin = 16,
    .lower_margin = 4,
    .vsync_len    = 4,
    .vmode        = FB_VMODE_NONINTERLACED,
};

static struct frame_buffer_fix_screeninfo vesaframe_buffer_fix = {
    .id    = "VESA VGA",
    .type  = FB_TYPE_PACKED_PIXELS,
    .accel = FB_ACCEL_NONE,
};

static int inverse    __read_mostly;
static int mtrr       __read_mostly;     /* disable mtrr */
static int            vram_remap;        /* Set amount of memory to be used */
static int            vram_total;        /* Set total amount of memory */
static int pmi_setpal __read_mostly = 1; /* pmi for palette changes ??? */
static int ypan       __read_mostly;     /* 0..nothing, 1..ypan, 2..ywrap */
static void (*pmi_start)(void) __read_mostly;
static void (*pmi_pal)(void) __read_mostly;
static int depth      __read_mostly;
static int vga_compat __read_mostly;

static virtual_addr_t pmi_base_va;

/**
 * @brief 通过 VBE 保护模式接口切换显示起始地址
 *
 * @details 仅在 i386 上生效：把以像素为单位的目标偏移换算成以 4 字节为
 *          单位的值，然后调用 BIOS 的 0x4F07 功能（设置显示起始），
 *          高 16 位经 EDX 传入。其它架构或未启用 ypan 时（probe 会把
 *          该回调置 NULL）函数什么也不做。
 *
 * @param[in] var 新的显示参数，只用到 @c xoffset/@c yoffset
 * @param[in] info 帧缓冲信息，用于取行跨度
 *
 * @return 恒为 0
 */

static int vesafb_pan_display(struct frame_buffer_var_screeninfo *var, struct frame_buffer_info *info)
{
#ifdef CONFIG_CPU_I386
    int offset;

    offset = (var->yoffset * info->fix.line_length + var->xoffset) / 4;

    __asm__ __volatile__("call *(%%edi)"
                         :                    /* no return value */
                         : "a"(0x4f07),       /* EAX */
                           "b"(0),            /* EBX */
                           "c"(offset),       /* ECX */
                           "d"(offset >> 16), /* EDX */
                           "D"(&pmi_start));  /* EDI */
#endif
    return 0;
}

/**
 * @brief 设置单个调色板表项
 *
 * @details 先按 @c 16-depth 右移把颜色缩放到硬件位宽。若 VGA 兼容，
 *          直接写 VGA DAC 寄存器（索引 0x3C8、数据 0x3C9）设置该表项；
 *          失败（或非 VGA 兼容）且启用 @c pmi_setpal 时，在 i386 上改用
 *          保护模式接口的 0x4F09 功能一次性设置一个表项。
 *
 * @param[in] regno 调色板表项索引
 * @param[in] red 红色分量（16 位定点）
 * @param[in] green 绿色分量（16 位定点）
 * @param[in] blue 蓝色分量（16 位定点）
 *
 * @return 0 表示已通过任一途径设置成功，-EINVAL 表示两条途径都不可用
 */

static int vesa_setpalette(int regno, unsigned red, unsigned green, unsigned blue)
{
    int shift = 16 - depth;
    int err   = -EINVAL;

    /*
     * Try VGA registers first...
     */
    if (vga_compat) {
        outb_p(regno, dac_reg);
        outb_p(red >> shift, dac_val);
        outb_p(green >> shift, dac_val);
        outb_p(blue >> shift, dac_val);
        err = 0;
    }

#ifdef CONFIG_CPU_I386

    /*
     * Fallback to the PMI....
     */
    if (err && pmi_setpal) {
        struct {
            uint8_t blue, green, red, pad;
        } entry;

        entry.red   = red >> shift;
        entry.green = green >> shift;
        entry.blue  = blue >> shift;
        entry.pad   = 0;
        __asm__ __volatile__("call *(%%esi)"
                             :                 /* no return value */
                             : "a"(0x4f09),    /* EAX */
                               "b"(0),         /* EBX */
                               "c"(1),         /* ECX */
                               "d"(regno),     /* EDX */
                               "D"(&entry),    /* EDI */
                               "S"(&pmi_pal)); /* ESI */
        err = 0;
    }

#endif

    return err;
}

/**
 * @brief 设置帧缓冲的单个颜色寄存器
 *
 * @details 索引超出 @c info->cmap.len 时返回 1 表示无效。8bpp 伪彩模式
 *          直接调用 @c vesa_setpalette 修改硬件调色板；其它位深只在
 *          @p regno 小于 16 时把颜色换算后写入 @c pseudo_palette：16bpp
 *          按时序区分 1:5:5:5 与 0:5:6:5 两种打包，24/32bpp 则按
 *          @c var 中的位域偏移移位组合。透明度参数未使用。
 *
 * @param[in] regno 颜色表索引
 * @param[in] red 红色分量（16 位定点）
 * @param[in] green 绿色分量（16 位定点）
 * @param[in] blue 蓝色分量（16 位定点）
 * @param[in] transp 透明度（本驱动忽略）
 * @param[in,out] info 帧缓冲信息，可写其 @c pseudo_palette
 *
 * @return 0 表示成功，1 表示索引越界，其余为 @c vesa_setpalette 的错误码
 */

static int vesafb_setcolreg(unsigned regno, unsigned red, unsigned green, unsigned blue, unsigned transp, struct frame_buffer_info *info)
{
    int err = 0;

    /*
     *  Set a single color register. The values supplied are
     *  already rounded down to the hardware's capabilities
     *  (according to the entries in the `var' structure). Return
     *  != 0 for invalid regno.
     */

    if (regno >= info->cmap.len) {
        return 1;
    }

    if (info->var.bits_per_pixel == 8) {
        err = vesa_setpalette(regno, red, green, blue);
    } else if (regno < 16) {
        switch (info->var.bits_per_pixel) {
            case 16:
                if (info->var.red.offset == 10) {
                    /* 1:5:5:5 */
                    ((uint32_t *)(info->pseudo_palette))[regno] = ((red & 0xf800) >> 1) | ((green & 0xf800) >> 6) | ((blue & 0xf800) >> 11);
                } else {
                    /* 0:5:6:5 */
                    ((uint32_t *)(info->pseudo_palette))[regno] = ((red & 0xf800)) | ((green & 0xfc00) >> 5) | ((blue & 0xf800) >> 11);
                }

                break;

            case 24:
            case 32:
                red >>= 8;
                green >>= 8;
                blue >>= 8;
                ((uint32_t *)(info->pseudo_palette))[regno] =
                    (red << info->var.red.offset) | (green << info->var.green.offset) | (blue << info->var.blue.offset);
                break;
            default:
                break;
        }
    }

    return err;
}

/**
 * @brief 释放帧缓冲占用的资源
 *
 * @details 依次释放调色板、解除显存映射、归还 probe 阶段申请的显存
 *          资源区间，最后调用 @c framebuffer_release 释放帧缓冲结构。
 *          注意归还区间时使用的是 @c apertures->ranges[0] 中记录的大小。
 *
 * @param[in,out] info 待销毁的帧缓冲信息
 *
 * @return 无
 */

static void vesafb_destroy(struct frame_buffer_info *info)
{
    fb_dealloc_cmap(&info->cmap);

    if (info->screen_base) {
        vmm_host_memory_unmap((virtual_addr_t)info->screen_base);
    }

    release_mem_region(info->apertures->ranges[0].base, info->apertures->ranges[0].size);
    framebuffer_release(info);
}

static struct fb_ops vesafb_ops = {
    .fb_destroy             = vesafb_destroy,
    .fb_setcolreg           = vesafb_setcolreg,
    .fb_pan_display         = vesafb_pan_display,
    .frame_buffer_fillrect  = cframe_buffer_fillrect,
    .frame_buffer_copyarea  = cframe_buffer_copyarea,
    .frame_buffer_imageblit = cframe_buffer_imageblit,
};

/**
 * @brief 解析驱动启动选项字符串
 *
 * @details 选项以逗号分隔并就地切分，逐项匹配：@c inverse 打开反色、
 *          @c redraw/@c ypan/@c ywrap 设置滚动方式（ypan 取 0/1/2）、
 *          @c vgapal/@c pmipal 选择调色板设置途径、@c mtrr: 加数值与
 *          @c nomtrr 设置 MTRR 类型、@c vtotal: 加数值（MB）与
 *          @c vremap: 加数值（MB）覆盖显存总量与映射量。无法识别的选项被
 *          静默忽略。
 *
 * @param[in] options 以 NUL 结尾的选项字符串，可为 NULL
 *
 * @return 恒为 0
 */

static int vesafb_setup(char *options)
{
    char *this_opt;

    if (!options || !*options) {
        return 0;
    }

    while ((this_opt = strsep(&options, ",")) != NULL) {
        if (!*this_opt) {
            continue;
        }

        if (!strcmp(this_opt, "inverse")) {
            inverse = 1;
        } else if (!strcmp(this_opt, "redraw")) {
            ypan = 0;
        } else if (!strcmp(this_opt, "ypan")) {
            ypan = 1;
        } else if (!strcmp(this_opt, "ywrap")) {
            ypan = 2;
        } else if (!strcmp(this_opt, "vgapal")) {
            pmi_setpal = 0;
        } else if (!strcmp(this_opt, "pmipal")) {
            pmi_setpal = 1;
        } else if (!strncmp(this_opt, "mtrr:", 5)) {
            mtrr = strtoull(this_opt + 5, NULL, 0);
        } else if (!strcmp(this_opt, "nomtrr")) {
            mtrr = 0;
        } else if (!strncmp(this_opt, "vtotal:", 7)) {
            vram_total = strtoull(this_opt + 7, NULL, 0);
        } else if (!strncmp(this_opt, "vremap:", 7)) {
            vram_remap = strtoull(this_opt + 7, NULL, 0);
        }
    }

    return 0;
}

/**
 * @brief 探测并注册 VESA 帧缓冲设备
 *
 * @details 仅当 @c screen_info 表明当前显示为 VESA VBE 线性帧缓冲
 *          时才继续，否则返回 -ENODEV；随后从设备树读取 @c options
 *          交给 @c vesafb_setup 解析。接着由 @c screen_info 填充
 *          @c vesafb_defined 与 @c vesaframe_buffer_fix（模式尺寸、行跨度、
 *          颜色位域），按“当前模式所需内存/显存总量/映射量”三个尺寸做
 *          下限夹取并申请显存资源区间。分配帧缓冲并设置
 *          @c pseudo_palette 与 APERTURE 后，处理保护模式接口信息
 *          （映射 PMI 段、取得 set-display-start/set-palette 入口、
 *          检测不支持的端口表）、确定滚动方式与 @c yres_virtual，
 *          填好虚拟分辨率与伪时序参数。最后按 @c mtrr 选项选择缓存属性
 *          映射显存、分配调色板并调用 @c register_framebuffer 注册。
 *          任一失败路径都会回滚已申请的资源。
 *
 * @param[in] dev 匹配到的平台设备，其设备树节点提供 @c options 属性
 *
 * @return 0 表示注册成功，负值为错误码（-ENODEV/-ENOMEM/-EIO/-EINVAL 等）
 */

static int vesafb_probe(vmm_device_t *dev)
{
    struct frame_buffer_info *info;
    int                       i, err;
    const char               *options = NULL;
    uint32_t                  size_vmode;
    uint32_t                  size_remap;
    uint32_t                  size_total;

    if (screen_info.orig_video_isVGA != VIDEO_TYPE_VLFB) {
        return -ENODEV;
    }

    vmm_device_tree_read_string(dev->of_node, "options", &options);

    if (!options) {
        return -ENODEV;
    }

    err = vesafb_setup((char *)options);

    if (err) {
        return err;
    }

    vga_compat                      = (screen_info.capabilities & 2) ? 0 : 1;
    vesaframe_buffer_fix.smem_start = screen_info.lfb_base;
    vesafb_defined.bits_per_pixel   = screen_info.lfb_depth;

    if (15 == vesafb_defined.bits_per_pixel) {
        vesafb_defined.bits_per_pixel = 16;
    }

    vesafb_defined.xres              = screen_info.lfb_width;
    vesafb_defined.yres              = screen_info.lfb_height;
    vesaframe_buffer_fix.line_length = screen_info.lfb_linelength;
    vesaframe_buffer_fix.visual      = (vesafb_defined.bits_per_pixel == 8) ? FB_VISUAL_PSEUDOCOLOR : FB_VISUAL_TRUECOLOR;

    /*   size_vmode -- that is the amount of memory needed for the
     *                 used video mode, i.e. the minimum amount of
     *                 memory we need. */
    size_vmode                       = vesafb_defined.yres * vesaframe_buffer_fix.line_length;

    /*   size_total -- all video memory we have. Used for mtrr
     *                 entries, resource allocation and bounds
     *                 checking. */
    size_total                       = screen_info.lfb_size * 65536;

    if (vram_total) {
        size_total = vram_total * 1024 * 1024;
    }

    if (size_total < size_vmode) {
        size_total = size_vmode;
    }

    /*   size_remap -- the amount of video memory we are going to
     *                 use for vesafb.  With modern cards it is no
     *                 option to simply use size_total as that
     *                 wastes plenty of kernel address space. */
    size_remap = size_vmode * 2;

    if (vram_remap) {
        size_remap = vram_remap * 1024 * 1024;
    }

    if (size_remap < size_vmode) {
        size_remap = size_vmode;
    }

    if (size_remap > size_total) {
        size_remap = size_total;
    }

    vesaframe_buffer_fix.smem_len = size_remap;

#ifndef CONFIG_CPU_I386
    screen_info.vesapm_seg = 0;
#endif

    if (!request_mem_region(vesaframe_buffer_fix.smem_start, size_total, "vesafb")) {
        printk(KERN_WARNING "vesafb: cannot reserve video memory at 0x%lx\n", vesaframe_buffer_fix.smem_start);
        /* We cannot make this fatal. Sometimes this comes from magic
           spaces our resource handlers simply don't know about */
    }

    info = framebuffer_alloc(sizeof(uint32_t) * 256, dev);

    if (!info) {
        release_mem_region(vesaframe_buffer_fix.smem_start, size_total);
        return -ENOMEM;
    }

    info->pseudo_palette = info->par;
    info->par            = NULL;

    /* set vesafb aperture size for generic probing */
    info->apertures      = alloc_apertures(1);

    if (!info->apertures) {
        err = -ENOMEM;
        goto err;
    }

    info->apertures->ranges[0].base = screen_info.lfb_base;
    info->apertures->ranges[0].size = size_total;

    printk(
        KERN_INFO "vesafb: mode is %dx%dx%d, linelength=%d, pages=%d\n", vesafb_defined.xres, vesafb_defined.yres, vesafb_defined.bits_per_pixel,
        vesaframe_buffer_fix.line_length, screen_info.pages);

    if (screen_info.vesapm_seg) {
        printk(KERN_INFO "vesafb: protected mode interface info at %04x:%04x\n", screen_info.vesapm_seg, screen_info.vesapm_off);
    }

    if (screen_info.vesapm_seg < 0xc000) {
        ypan = pmi_setpal = 0; /* not available or some DOS TSR ... */
    }

    if (ypan || pmi_setpal) {
        unsigned short *pmi_base;
        pmi_base_va = vmm_host_memory_map(((uint64_t)screen_info.vesapm_seg << 4) + screen_info.vesapm_off, 0x10000, VMM_MEMORY_FLAGS_NORMAL);
        pmi_base    = (unsigned short *)pmi_base_va;
        pmi_start   = (void *)((char *)pmi_base + pmi_base[1]);
        pmi_pal     = (void *)((char *)pmi_base + pmi_base[2]);
        printk(KERN_INFO "vesafb: pmi: set display start = %p, set palette = %p\n", pmi_start, pmi_pal);

        if (pmi_base[3]) {
            printk(KERN_INFO "vesafb: pmi: ports = ");

            for (i = pmi_base[3] / 2; pmi_base[i] != 0xffff; i++) {
                printk("%x ", pmi_base[i]);
            }

            printk("\n");

            if (pmi_base[i] != 0xffff) {
                /*
                 * memory areas not supported (yet?)
                 *
                 * Rules are: we have to set up a descriptor for the requested
                 * memory area and pass it in the ES register to the BIOS function.
                 */
                printk(KERN_INFO "vesafb: can't handle memory requests, pmi disabled\n");
                ypan = pmi_setpal = 0;
            }
        }
    }

    if (vesafb_defined.bits_per_pixel == 8 && !pmi_setpal && !vga_compat) {
        printk(KERN_WARNING "vesafb: hardware palette is unchangeable,\n"
                            "        colors may be incorrect\n");
        vesaframe_buffer_fix.visual = FB_VISUAL_STATIC_PSEUDOCOLOR;
    }

    vesafb_defined.xres_virtual = vesafb_defined.xres;
    vesafb_defined.yres_virtual = vesaframe_buffer_fix.smem_len / vesaframe_buffer_fix.line_length;

    if (ypan && vesafb_defined.yres_virtual > vesafb_defined.yres) {
        printk(
            KERN_INFO "vesafb: scrolling: %s using protected mode interface, yres_virtual=%d\n", (ypan > 1) ? "ywrap" : "ypan",
            vesafb_defined.yres_virtual);
    } else {
        printk(KERN_INFO "vesafb: scrolling: redraw\n");
        vesafb_defined.yres_virtual = vesafb_defined.yres;
        ypan                        = 0;
    }

    /* some dummy values for timing to make fbset happy */
    vesafb_defined.pixclock      = 10000000 / vesafb_defined.xres * 1000 / vesafb_defined.yres;
    vesafb_defined.left_margin   = (vesafb_defined.xres / 8) & 0xf8;
    vesafb_defined.hsync_len     = (vesafb_defined.xres / 8) & 0xf8;

    vesafb_defined.red.offset    = screen_info.red_pos;
    vesafb_defined.red.length    = screen_info.red_size;
    vesafb_defined.green.offset  = screen_info.green_pos;
    vesafb_defined.green.length  = screen_info.green_size;
    vesafb_defined.blue.offset   = screen_info.blue_pos;
    vesafb_defined.blue.length   = screen_info.blue_size;
    vesafb_defined.transp.offset = screen_info.rsvd_pos;
    vesafb_defined.transp.length = screen_info.rsvd_size;

    if (vesafb_defined.bits_per_pixel <= 8) {
        depth                     = vesafb_defined.green.length;
        vesafb_defined.red.length = vesafb_defined.green.length = vesafb_defined.blue.length = vesafb_defined.bits_per_pixel;
    }

    printk(
        KERN_INFO "vesafb: %s: "
                  "size=%d:%d:%d:%d, shift=%d:%d:%d:%d\n",
        (vesafb_defined.bits_per_pixel > 8) ? "Truecolor"
        : (vga_compat || pmi_setpal)        ? "Pseudocolor"
                                            : "Static Pseudocolor",
        screen_info.rsvd_size, screen_info.red_size, screen_info.green_size, screen_info.blue_size, screen_info.rsvd_pos, screen_info.red_pos,
        screen_info.green_pos, screen_info.blue_pos);

    vesaframe_buffer_fix.ypanstep  = ypan ? 1 : 0;
    vesaframe_buffer_fix.ywrapstep = (ypan > 1) ? 1 : 0;

    /* request failure does not faze us, as vgacon probably has this
     * region already (FIXME) */
    request_region(0x3c0, 32, "vesafb");

#ifdef CONFIG_MTRR

    if (mtrr) {
        uint32_t temp_size = size_total;
        uint32_t type      = 0;

        switch (mtrr) {
            case 1:
                type = MTRR_TYPE_UNCACHABLE;
                break;

            case 2:
                type = MTRR_TYPE_WRBACK;
                break;

            case 3:
                type = MTRR_TYPE_WRCOMB;
                break;

            case 4:
                type = MTRR_TYPE_WRTHROUGH;
                break;

            default:
                type = 0;
                break;
        }

        if (type) {
            int rc;

            /* Find the largest power-of-two */
            temp_size = roundup_pow_of_two(temp_size);

            /* Try and find a power of two to add */
            do {
                rc = mtrr_add(vesaframe_buffer_fix.smem_start, temp_size, type, 1);
                temp_size >>= 1;
            } while (temp_size >= PAGE_SIZE && rc == -EINVAL);
        }
    }

#endif

    switch (mtrr) {
        case 1: /* uncachable */
            info->screen_base = (char *)vmm_host_memory_map(vesaframe_buffer_fix.smem_start, vesaframe_buffer_fix.smem_len, VMM_MEMORY_FLAGS_IO);
            break;

        case 2: /* write-back */
            info->screen_base = (char *)vmm_host_memory_map(vesaframe_buffer_fix.smem_start, vesaframe_buffer_fix.smem_len, VMM_MEMORY_FLAGS_NORMAL);
            break;

        case 3: /* FIXME: write-combining */
            info->screen_base = (char *)vmm_host_memory_map(vesaframe_buffer_fix.smem_start, vesaframe_buffer_fix.smem_len, VMM_MEMORY_FLAGS_IO);
            break;

        case 4: /* write-through */
        default:
            info->screen_base =
                (char *)vmm_host_memory_map(vesaframe_buffer_fix.smem_start, vesaframe_buffer_fix.smem_len, VMM_MEMORY_FLAGS_NORMAL_WT);
            break;
    }

    if (!info->screen_base) {
        printk(KERN_ERR "vesafb: abort, cannot ioremap video memory 0x%x @ 0x%lx\n", vesaframe_buffer_fix.smem_len, vesaframe_buffer_fix.smem_start);
        err = -EIO;
        goto err;
    }

    info->screen_size = vesaframe_buffer_fix.smem_len;

    printk(
        KERN_INFO "vesafb: framebuffer at 0x%lx, mapped to 0x%p, "
                  "using %dk, total %dk\n",
        vesaframe_buffer_fix.smem_start, info->screen_base, size_remap / 1024, size_total / 1024);

    info->fbops = &vesafb_ops;
    info->var   = vesafb_defined;
    info->fix   = vesaframe_buffer_fix;
    info->flags = FBINFO_FLAG_DEFAULT | FBINFO_MISC_FIRMWARE | (ypan ? FBINFO_HWACCEL_YPAN : 0);

    if (!ypan) {
        info->fbops->fb_pan_display = NULL;
    }

    if (fb_alloc_cmap(&info->cmap, 256, 0) < 0) {
        err = -ENOMEM;
        goto err;
    }

    if (register_framebuffer(info) < 0) {
        err = -EINVAL;
        fb_dealloc_cmap(&info->cmap);
        goto err;
    }

    printk(KERN_INFO "vesafb: registered %s frame buffer device\n", dev_name(&info->dev));
    return 0;
err:

    if (info->screen_base) {
        vmm_host_memory_unmap((virtual_addr_t)info->screen_base);
    }

    framebuffer_release(info);
    release_mem_region(vesaframe_buffer_fix.smem_start, size_total);
    return err;
}

/**
 * @brief 卸载 VESA 帧缓冲设备
 *
 * @details 从设备私有数据取出帧缓冲信息并清空，注销帧缓冲、释放调色板
 *          与显存映射，最后释放帧缓冲结构并归还显存资源区间。
 *
 * @param[in,out] dev 待移除的平台设备，其 @c private 指向帧缓冲信息
 *
 * @return 恒为 0
 */

static int vesafb_remove(vmm_device_t *dev)
{
    struct frame_buffer_info *info = dev->private;

    dev->private                   = NULL;

    unregister_framebuffer(info);

    if (info->cmap.len) {
        fb_dealloc_cmap(&info->cmap);
    }

    if (info->screen_base) {
        vmm_host_memory_unmap((virtual_addr_t)info->screen_base);
    }

    framebuffer_release(info);
    release_mem_region(vesaframe_buffer_fix.smem_start, vesaframe_buffer_fix.smem_len);

    return 0;
}

static struct vmm_device_tree_nodeid vesafb_devid_table[] = {
    {.compatible = "vesafb"},
    {/* end of list */},
};

static vmm_driver_t vesafb_driver = {
    .name        = "vesafb",
    .match_table = vesafb_devid_table,
    .probe       = vesafb_probe,
    .remove      = vesafb_remove,
};

/**
 * @brief 模块初始化入口
 *
 * @details 向设备驱动框架注册 @c vesafb_driver，注册后由框架按
 *          兼容字符串 "vesafb" 匹配设备并调用 @c vesafb_probe。
 *
 * @return 驱动注册结果，0 表示成功
 */

static int __init vesafb_init(void)
{
    return vmm_device_driver_register_driver(&vesafb_driver);
}

/**
 * @brief 模块退出入口
 *
 * @details 从设备驱动框架注销 @c vesafb_driver，已绑定设备会先触发
 *          @c vesafb_remove。
 *
 * @return 无
 */

static void __exit vesafb_exit(void)
{
    vmm_device_driver_unregister_driver(&vesafb_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
