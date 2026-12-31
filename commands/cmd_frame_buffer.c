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
 * @file cmd_frame_buffer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief `fb` 命令（帧缓冲/frame buffer 控制）的实现
 *
 * @details 向命令管理器注册 `fb` 命令，提供如下子命令：`fb help`、`fb list`、
 * `fb info <fb_name>`、`fb blank <fb_name> <value>`、
 * `fb fillrect <fb_name> <x> <y> <w> <h> <c> [<rop>]`、
 * `fb image <fb_name> <image_path> [<x>] [<y>]`。
 * 帧缓冲对象通过 `drivers/video/fbmem.c` 提供的 `fb_find()`（按名查找）与
 * `fb_iterate()`（遍历 `fb_class` 设备类）获得，具体的填充/消隐操作透传给
 * `info->fbops` 中的驱动回调；图像显示依赖 `libs/image_loader.h` 的
 * `image_load()`、`image_draw()`、`image_release()`（未启用
 * `CONFIG_IMAGE_LOADER` 时这些接口固定返回 `VMM_ERR_NOTSUPP`）。
 */

#include <drv/frame_buffer.h>
#include <libs/image_loader.h>
#include <libs/stringlib.h>
#include <vmm_command_manager.h>
#include <vmm_delay.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Command fb"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      cmd_frame_buffer_init
#define MODULE_EXIT      cmd_frame_buffer_exit

/**
 * @brief 输出 `fb` 命令的用法帮助
 *
 * @details 逐行打印 6 条用法示例（`help`、`list`、`info`、`blank`、`fillrect`、
 * `image`），仅做输出，不读取任何帧缓冲状态。该函数同时被各子命令处理函数
 * 在参数不足时复用，并作为命令描述符的 `usage` 回调。
 *
 * @param[in] cdev 接收帮助文本的字符设备（终端）
 */
static void cmd_frame_buffer_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   fb help\n");
    vmm_cdev_printf(cdev, "   fb list\n");
    vmm_cdev_printf(cdev, "   fb info <fb_name>\n");
    vmm_cdev_printf(cdev, "   fb blank <fb_name> <value>\n");
    vmm_cdev_printf(
        cdev, "   fb fillrect <fb_name> <x> <y> <w> <h> <c> "
              "[<rop>]\n");
    vmm_cdev_printf(cdev, "   fb image <fb_name> <image_path> [<x>] [<y>]\n");
}

/**
 * @brief 帧缓冲列表遍历的行回调
 *
 * @details 供 `fb_iterate()` 使用，把 `data` 还原为输出字符设备。设备路径列
 * 的取法：若该帧缓冲设备挂在某个父设备下且父设备有设备树节点，则调用
 * `vmm_device_tree_getpath()` 把节点自根开始的完整路径写入 `path`（缓冲区
 * 256 字节）；取路径失败时用 `vmm_snprintf()` 改写为
 * `----- (error <错误码>)`，无父设备或无设备树节点时填 `-----`。
 * 最终按 "名称 / fix.id / 设备路径" 三列打印一行。
 *
 * @param[in] info 当前被迭代的帧缓冲设备描述结构
 * @param[in] data 调用方传入的 `vmm_char_device_t *`（输出终端）
 * @return 恒返回 VMM_OK，即不中断迭代
 *
 * @note 回调执行期间 `fb_iterate()` 持有 `fb_class` 的互斥锁，且核心层不对
 * `info` 取引用，故回调只能做打印，不得阻塞或注销设备。
 */
static int cmd_frame_buffer_list_iter(struct frame_buffer_info *info, void *data)
{
    int                rc;
    char               path[256];
    vmm_char_device_t *cdev = data;

    if (info->dev.parent && info->dev.parent->of_node) {
        rc = vmm_device_tree_getpath(path, sizeof(path), info->dev.parent->of_node);

        if (rc) {
            vmm_snprintf(path, sizeof(path), "----- (error %d)", rc);
        }
    } else {
        strcpy(path, "-----");
    }

    vmm_cdev_printf(cdev, " %-16s %-20s %-40s\n", info->name, info->fix.id, path);

    return VMM_OK;
}

/**
 * @brief 打印系统中全部帧缓冲设备的列表表格
 *
 * @details 先输出表头分隔线、表头（Name / ID / Device Path）与分隔线，再以
 * `start` 为 NULL 调用 `fb_iterate()` 从头遍历 `fb_class` 下的所有帧缓冲
 * 设备，逐行交给 `cmd_frame_buffer_list_iter()` 打印，最后输出表尾分隔线。
 * `fb_iterate()` 的返回值未检查，遍历中出错同样视为成功。
 *
 * @param[in] cdev 接收表格输出的字符设备（终端）
 */
static void cmd_frame_buffer_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-16s %-20s %-40s\n", "Name", "ID", "Device Path");
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
    fb_iterate(NULL, cdev, cmd_frame_buffer_list_iter);
    vmm_cdev_printf(
        cdev, "----------------------------------------"
              "----------------------------------------\n");
}

/**
 * @brief 打印单个帧缓冲设备的详细信息
 *
 * @details 输出名称、`fix.id`、把 `fix.type` 翻译为可读文本
 * （`FB_TYPE_PACKED_PIXELS` → Packed Pixels、`FB_TYPE_PLANES` → Non
 * interleaved planes、`FB_TYPE_INTERLEAVED_PLANES` → Interleaved planes、
 * `FB_TYPE_TEXT` → Text/attributes、`FB_TYPE_VGA_PLANES` → EGA/VGA planes，
 * 其余为 Unknown）；再按同样方式翻译 `fix.visual`（单色 MONO01/MONO10、
 * 真彩、伪彩、直彩、只读伪彩，其余 Unknown）；随后打印 `var` 中的
 * `xres`、`yres`、`bits_per_pixel`。仅当真彩或直彩视觉时才遍历 `cmap`，
 * 逐项打印 red/green/blue 值。调用方已在 `fb_iterate`/`fb_find` 之外取得
 * `info`，本函数只读取，不做任何加锁或引用操作。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] info 待打印的帧缓冲设备描述结构（不可为 NULL，函数未校验）
 * @return 恒返回 VMM_OK
 *
 * @note 颜色表遍历的循环范围是 `cmap.start <= i < cmap.len`，并直接把 `i`
 * 用作 `cmap.red[]`/`green[]`/`blue[]` 的下标；`red`/`green`/`blue` 数组按
 * `cmap.len` 项从下标 0 起分配，因此当 `cmap.start` 非 0 时会跳过前
 * `cmap.start` 项且打印出的编号与调色板项编号不一致。此行为属代码现状，
 * 本批为纯注释批次，未修改该代码。
 */
static int cmd_frame_buffer_info(vmm_char_device_t *cdev, struct frame_buffer_info *info)
{
    uint32_t    i;
    const char *str;

    vmm_cdev_printf(cdev, "Name   : %s\n", info->name);
    vmm_cdev_printf(cdev, "ID     : %s\n", info->fix.id);

    switch (info->fix.type) {
        case FB_TYPE_PACKED_PIXELS:
            str = "Packed Pixels";
            break;

        case FB_TYPE_PLANES:
            str = "Non interleaved planes";
            break;

        case FB_TYPE_INTERLEAVED_PLANES:
            str = "Interleaved planes";
            break;

        case FB_TYPE_TEXT:
            str = "Text/attributes";
            break;

        case FB_TYPE_VGA_PLANES:
            str = "EGA/VGA planes";
            break;

        default:
            str = "Unknown";
            break;
    };

    vmm_cdev_printf(cdev, "Type   : %s\n", str);

    switch (info->fix.visual) {
        case FB_VISUAL_MONO01:
            str = "Monochrome 1=Black 0=White";
            break;

        case FB_VISUAL_MONO10:
            str = "Monochrome 0=Black 1=White";
            break;

        case FB_VISUAL_TRUECOLOR:
            str = "True color";
            break;

        case FB_VISUAL_PSEUDOCOLOR:
            str = "Pseudo color";
            break;

        case FB_VISUAL_DIRECTCOLOR:
            str = "Direct color";
            break;

        case FB_VISUAL_STATIC_PSEUDOCOLOR:
            str = "Pseudo color readonly";
            break;

        default:
            str = "Unknown";
            break;
    };

    vmm_cdev_printf(cdev, "Visual : %s\n", str);

    vmm_cdev_printf(cdev, "Xres   : %d\n", info->var.xres);

    vmm_cdev_printf(cdev, "Yres   : %d\n", info->var.yres);

    vmm_cdev_printf(cdev, "BPP    : %d\n", info->var.bits_per_pixel);

    if (info->fix.visual == FB_VISUAL_TRUECOLOR || info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        vmm_cdev_printf(cdev, "CMAP   : \n");

        for (i = info->cmap.start; i < info->cmap.len; i++) {
            vmm_cdev_printf(
                cdev,
                "  color%d: red=0x%x green=0x%x "
                "blue=0x%x\n",
                i, info->cmap.red[i], info->cmap.green[i], info->cmap.blue[i]);
        }

        vmm_cdev_printf(cdev, "\n");
    }

    return VMM_OK;
}

/**
 * @brief 在帧缓冲上用指定颜色填充一个矩形
 *
 * @details 对应 `fb fillrect <fb_name> <x> <y> <w> <h> <c> [<rop>]`，调用方
 * 已去掉命令名、子命令与设备名，故此处 `argv[0]`..`argv[5]` 依次是
 * x、y、w、h、颜色、可选的 `rop`。处理步骤：
 * - `argc < 5` 时打印用法并失败（颜色为必填项）；
 * - 清零 `frame_buffer_fillrect` 后，x/y/w/h 用 `strtoul(..., NULL, 10)` 按
 *   十进制解析，颜色用 `strtoul(..., NULL, 16)` 按十六进制解析，`rop` 仅在
 *   `argc > 5` 时用 `strtol(..., NULL, 10)` 按十进制解析（缺省为 0，即
 *   `ROP_COPY`）；解析均不检查非法字符或溢出，超大值会被截断为 `uint32_t`；
 * - 坐标校验要求 `dx < xres`、`dy < yres`、`dx + width < xres`、
 *   `dy + height < yres`（后两项为严格小于）；
 * - 颜色范围校验：真彩/直彩视觉时合法区间为
 *   [`cmap.start`, `cmap.start + cmap.len`)，否则为
 *   [0, `1 << bits_per_pixel`)，越界则打印区间提示。
 *
 * 校验通过后先打印矩形参数，再调用 `info->fbops->frame_buffer_fillrect()`
 * 执行实际填充。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] info  目标帧缓冲设备描述结构
 * @param[in] argc  子命令剩余参数个数
 * @param[in] argv  子命令剩余参数数组
 * @return 成功返回 VMM_OK；参数不足返回 VMM_ERR_FAIL；坐标或颜色非法返回
 *         VMM_ERR_INVALID；驱动未提供 fillrect 回调返回 VMM_ERR_NOTAVAIL
 *
 * @note `frame_buffer_fillrect` 回调在 `fb_ops` 中是 void 返回，命令无法得知
 * 填充是否真正落盘，故一律返回 VMM_OK。
 * @note 坐标判定为 `xres <= dx + width` 即报错，因此宽度恰好铺满到屏幕右边界
 * （`dx + width == xres`）的合法矩形会被拒绝；`y`/`height` 同理。属代码现状，
 * 本批为纯注释批次，未修改该代码。
 */
static int cmd_frame_buffer_fillrect(vmm_char_device_t *cdev, struct frame_buffer_info *info, int argc, char **argv)
{
    uint32_t                     color_start, color_len;
    struct frame_buffer_fillrect rect;

    if (argc < 5) {
        cmd_frame_buffer_usage(cdev);
        return VMM_ERR_FAIL;
    }

    memset(&rect, 0, sizeof(struct frame_buffer_fillrect));
    rect.dx     = strtoul(argv[0], NULL, 10);
    rect.dy     = strtoul(argv[1], NULL, 10);
    rect.width  = strtoul(argv[2], NULL, 10);
    rect.height = strtoul(argv[3], NULL, 10);
    rect.color  = strtoul(argv[4], NULL, 16);

    if (info->var.xres <= rect.dx) {
        vmm_cdev_printf(cdev, "Error: x should be less than %d\n", info->var.xres);
        return VMM_ERR_INVALID;
    }

    if (info->var.yres <= rect.dy) {
        vmm_cdev_printf(cdev, "Error: y should be less than %d\n", info->var.yres);
        return VMM_ERR_INVALID;
    }

    if (info->var.xres <= (rect.dx + rect.width)) {
        vmm_cdev_printf(cdev, "Error: x+width should be less than %d\n", info->var.xres);
        return VMM_ERR_INVALID;
    }

    if (info->var.yres <= (rect.dy + rect.height)) {
        vmm_cdev_printf(cdev, "Error: y+height should be less than %d\n", info->var.yres);
        return VMM_ERR_INVALID;
    }

    if (info->fix.visual == FB_VISUAL_TRUECOLOR || info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        color_start = info->cmap.start;
        color_len   = info->cmap.len;
    } else {
        color_start = 0;
        color_len   = (1 << info->var.bits_per_pixel);
    }

    if ((rect.color < color_start) || ((color_start + color_len) <= rect.color)) {
        vmm_cdev_printf(
            cdev,
            "Color error, it should be "
            "0x%x <= color < 0x%x\n",
            color_start, color_start + color_len);
        return VMM_ERR_INVALID;
    }

    if (argc > 5) {
        rect.rop = strtol(argv[5], NULL, 10);
    }

    if (!info->fbops || !info->fbops->frame_buffer_fillrect) {
        vmm_cdev_printf(cdev, "FB fillrect operation not defined\n");
        return VMM_ERR_NOTAVAIL;
    }

    vmm_cdev_printf(cdev, "X: %d, Y: %d, W: %d, H: %d, color: %d\n", rect.dx, rect.dy, rect.width, rect.height, rect.color);
    info->fbops->frame_buffer_fillrect(info, &rect);

    return VMM_OK;
}

/**
 * @brief 把图像文件解码并绘制到帧缓冲上
 *
 * @details 对应 `fb image <fb_name> <image_path> [<x>] [<y>]`，此处 `argv[0]`
 * 是镜像文件路径，`argv[1]`、`argv[2]` 为可选的绘制坐标。流程：
 * - `argc < 1`（缺路径）时打印用法并返回 VMM_ERR_FAIL；
 * - 用 `info->var` 的 `bits_per_pixel` 与 red/green/blue/transp 各分量的
 *   offset、length、msb_right 组装目标 `image_format`；
 * - 调用 `image_load()` 从文件系统读取并解码（当前库仅支持 PPM P3 文本格式），
 *   失败时打印错误并透传其错误码；未启用 `CONFIG_IMAGE_LOADER` 时该接口固定
 *   返回 `VMM_ERR_NOTSUPP`；
 * - 坐标：给了 `<x>` 则 `image.dx = strtol(argv[1], NULL, 10)`，否则图像宽度
 *   小于屏宽时水平居中、置 0；`<y>` 与垂直方向同理；
 * - 绘制宽高取 `min(图像宽, xres - 1)` 与 `min(图像高, yres - 1)`（按像素，
 *   并留出一行/列），传给 `image_draw()` 逐行 memcpy 到 `info->screen_base`；
 * - 最后调用 `image_release()` 释放解码时分配的 `image.data`。
 *
 * @param[in] cdev  接收输出文本的字符设备（终端）
 * @param[in] info  目标帧缓冲设备描述结构
 * @param[in] argc  子命令剩余参数个数
 * @param[in] argv  子命令剩余参数数组
 * @return 成功返回 `image_draw()` 的返回值（VMM_OK）；参数不足返回
 *         VMM_ERR_FAIL；加载失败透传 `image_load()` 的错误码
 *
 * @note 与 `cmd_frame_buffer_fillrect()` 不同，本函数不校验 `image.dx`/
 * `image.dy` 是否落在屏幕范围内；`strtol()` 解析出的负值会被截断成极大的
 * `uint32_t`，而 `image_draw()` 直接按 `screen_base + line_length * y + x`
 * 逐行 memcpy，因此可能写穿帧缓冲之外的内存。属代码现状，本批为纯注释批次，
 * 未修改该代码。
 */
static int cmd_frame_buffer_image(vmm_char_device_t *cdev, struct frame_buffer_info *info, int argc, char **argv)
{
    int                       err = VMM_OK;
    uint32_t                  w   = 0;
    uint32_t                  h   = 0;
    struct frame_buffer_image image;
    struct image_format       fmt;

    if (argc < 1) {
        cmd_frame_buffer_usage(cdev);
        return VMM_ERR_FAIL;
    }

    memset(&image, 0, sizeof(image));
    memset(&fmt, 0, sizeof(fmt));

    fmt.bits_per_pixel   = info->var.bits_per_pixel;
    fmt.red.offset       = info->var.red.offset;
    fmt.red.length       = info->var.red.length;
    fmt.red.msb_right    = info->var.red.msb_right;
    fmt.blue.offset      = info->var.blue.offset;
    fmt.blue.length      = info->var.blue.length;
    fmt.blue.msb_right   = info->var.blue.msb_right;
    fmt.green.offset     = info->var.green.offset;
    fmt.green.length     = info->var.green.length;
    fmt.green.msb_right  = info->var.green.msb_right;
    fmt.transp.offset    = info->var.transp.offset;
    fmt.transp.length    = info->var.transp.length;
    fmt.transp.msb_right = info->var.transp.msb_right;

    if (VMM_OK != (err = image_load(argv[0], &fmt, &image))) {
        vmm_cdev_printf(cdev, "Error, failed to load image \"%s\" (%d)\n", argv[0], err);
        return err;
    }

    if (argc >= 2) {
        image.dx = strtol(argv[1], NULL, 10);
    } else if (image.width < info->var.xres) {
        image.dx = (info->var.xres - image.width) / 2;
    } else {
        image.dx = 0;
    }

    if (argc >= 3) {
        image.dy = strtol(argv[2], NULL, 10);
    } else if (image.height < info->var.yres) {
        image.dy = (info->var.yres - image.height) / 2;
    } else {
        image.dy = 0;
    }

    if (image.width < info->var.xres) {
        w = image.width;
    } else {
        w = info->var.xres - 1;
    }

    if (image.height < info->var.yres) {
        h = image.height;
    } else {
        h = info->var.yres - 1;
    }

    err = image_draw(info, &image, image.dx, image.dy, w, h);

    image_release(&image);

    return err;
}

/**
 * @brief 设置帧缓冲的消隐（blank）级别
 *
 * @details 对应 `fb blank <fb_name> <value>`，此处 `argv[0]` 是消隐值，
 * `argc < 1` 时打印用法并失败。先用 `strtol(argv[0], NULL, 10)` 按十进制解析
 * 消隐值（非法字符与溢出均未检查），再按 VESA 消隐级别打印一条说明文本：
 * `FB_BLANK_POWERDOWN`（关闭电源）、`FB_BLANK_VSYNC_SUSPEND`、
 * `FB_BLANK_HSYNC_SUSPEND`、`FB_BLANK_NORMAL`（黑屏但同步保持）、
 * `FB_BLANK_UNBLANK`（恢复正常显示）；其余取值不打印说明。最后调用
 * `info->fbops->fb_blank(blank, info)` 把级别交给驱动执行。
 *
 * @param[in] cdev  接收输出文本的字符设备（终端）
 * @param[in] info  目标帧缓冲设备描述结构
 * @param[in] argc  子命令剩余参数个数
 * @param[in] argv  子命令剩余参数数组
 * @return 成功返回 VMM_OK；参数不足、驱动未实现 `fb_blank` 回调或回调返回
 *         非 0 时返回 VMM_ERR_FAIL
 *
 * @note 消隐值未做范围校验，任意整数都会原样传给驱动回调。
 */
static int cmd_frame_buffer_blank(vmm_char_device_t *cdev, struct frame_buffer_info *info, int argc, char **argv)
{
    int blank = 0;

    if (argc < 1) {
        cmd_frame_buffer_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (!info->fbops || !info->fbops->fb_blank) {
        vmm_cdev_printf(cdev, "FB 'blank' operation not defined\n");
        return VMM_ERR_FAIL;
    }

    blank = strtol(argv[0], NULL, 10);

    switch (blank) {
        case FB_BLANK_POWERDOWN:
            vmm_cdev_printf(cdev, "Setting '%s' blank to power down\n", info->name);
            break;

        case FB_BLANK_VSYNC_SUSPEND:
            vmm_cdev_printf(cdev, "Setting '%s' blank to vsync suspend\n", info->name);
            break;

        case FB_BLANK_HSYNC_SUSPEND:
            vmm_cdev_printf(cdev, "Setting '%s' blank to hsync suspend\n", info->name);
            break;

        case FB_BLANK_NORMAL:
            vmm_cdev_printf(cdev, "Setting '%s' blank to normal\n", info->name);
            break;

        case FB_BLANK_UNBLANK:
            vmm_cdev_printf(cdev, "Setting '%s' blank to unblank\n", info->name);
            break;
        default:
            break;
    }

    if (info->fbops->fb_blank(blank, info)) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief `fb` 命令的分发入口
 *
 * @details `argv[0]` 是命令名 `fb`，`argv[1]` 是子命令。分发规则：
 * - `fb help`、`fb list` 要求 `argc == 2`，分别打印用法或设备列表表格，
 *   返回 VMM_OK；
 * - `argc <= 2` 的其他情况（含只输入 `fb`、或 `fb help <多余参数>`）打印用法
 *   并返回 VMM_ERR_FAIL；
 * - 其余子命令（`info`、`blank`、`fillrect`、`image`）要求 `argc > 2`，
 *   `argv[2]` 是帧缓冲名称，先用 `fb_find()` 查找，找不到打印
 *   `Error: Invalid FB <name>` 并返回 VMM_ERR_FAIL；
 * - `info` 直接把 `info` 交给详情函数，忽略其后的多余参数；`blank`、
 *   `fillrect`、`image` 以 `argc - 3`、`argv + 3`（去掉名称与设备名后的剩余
 *   参数）调用对应处理函数，由这些函数自行校验参数个数；
 * - 子命令名不属于以上任何一种时返回 VMM_ERR_FAIL（此时不再打印用法）。
 *
 * @param[in] cdev 接收输出文本的字符设备（终端）
 * @param[in] argc 命令行参数个数（含命令名本身）
 * @param[in] argv 命令行参数数组
 * @return 透传各子命令处理函数的返回值；用法不符或设备不存在返回 VMM_ERR_FAIL
 *
 * @note `fb_find()` 只在类互斥锁保护下做一次名称匹配，返回时已释放锁且不取
 * 引用，因此本函数后续直接使用返回的 `frame_buffer_info *`；命令执行期间若
 * 该帧缓冲被注销则指针失效。属代码现状，本批为纯注释批次，未修改该代码。
 */
static int cmd_frame_buffer_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    struct frame_buffer_info *info = NULL;

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_frame_buffer_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_frame_buffer_list(cdev);
            return VMM_OK;
        }
    }

    if (argc <= 2) {
        cmd_frame_buffer_usage(cdev);
        return VMM_ERR_FAIL;
    }

    info = fb_find(argv[2]);

    if (!info) {
        vmm_cdev_printf(cdev, "Error: Invalid FB %s\n", argv[2]);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "info") == 0) {
        return cmd_frame_buffer_info(cdev, info);
    } else if (0 == strcmp(argv[1], "blank")) {
        return cmd_frame_buffer_blank(cdev, info, argc - 3, argv + 3);
    } else if (0 == strcmp(argv[1], "fillrect")) {
        return cmd_frame_buffer_fillrect(cdev, info, argc - 3, argv + 3);
    } else if (0 == strcmp(argv[1], "image")) {
        return cmd_frame_buffer_image(cdev, info, argc - 3, argv + 3);
    }

    return VMM_ERR_FAIL;
}

/** @brief `fb` 命令的描述符，注册到命令管理器 */
static vmm_command_t cmd_frame_buffer = {
    .name  = "fb",                      /**< 命令名称 */
    .desc  = "frame buffer commands",   /**< 命令描述：帧缓冲命令 */
    .usage = cmd_frame_buffer_usage,    /**< 用法输出回调 */
    .exec  = cmd_frame_buffer_exec,     /**< 命令执行回调 */
};

/**
 * @brief 模块初始化：向命令管理器注册 `fb` 命令
 *
 * @return 透传 `vmm_command_manager_register_cmd()` 的返回值
 */
static int __init cmd_frame_buffer_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_frame_buffer);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_frame_buffer_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_frame_buffer);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
