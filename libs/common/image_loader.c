/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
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
 * @file image_loader.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief 简易图像加载器
 *
 * @details 目前只支持 ASCII PPM（P3）格式：通过 VFS 打开图像文件，
 *          按文件魔数选择解析器，把 RGB 分量转换到目标 frame buffer
 *          像素格式并分配像素缓冲；另提供把图像拷贝到帧缓冲以及释放
 *          像素缓冲的辅助函数。解析器注册表为静态代码，不支持动态扩展。
 */

#include <drv/frame_buffer.h>
#include <libs/image_loader.h>
#include <libs/stringlib.h>
#include <libs/vfs.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

typedef int (*parser_func_t)(int fd, struct frame_buffer_image *image, struct image_format *fmt);

/**
 * @brief 判断字符是否为回车或换行
 *
 * @param[in] ch 待判断的字符
 *
 * @return 是 '\r' 或 '\n' 返回 1，否则返回 0
 */
static int isnewline(char ch)
{
    return (('\r' == ch) || ('\n' == ch));
}

/**
 * @brief 从文件当前位置读出一个以空白分隔的记号
 *
 * @details 每次读一个字节，先跳过空格、制表符与换行，再跳过以 '#' 开头
 *          直到行尾的注释（可跳过任意多条），随后把连续的非空白字符
 *          拷入 buf，最多 buf_len - 1 个字符并补 '\0'。用于解析 PPM
 *          这类纯文本格式。
 *
 * @param[in]  fd      已打开的文件描述符
 * @param[out] buf     保存记号的缓冲区
 * @param[in]  buf_len 缓冲区大小，必须大于 0
 *
 * @return 成功返回 VMM_OK；buf 为空或 buf_len 为 0 返回 VMM_ERR_INVALID；
 *         文件提前结束返回 VMM_ERR_NOTAVAIL
 *
 * @note vfs_read 的返回值被当作 size_t，读出错（负值）时会被当成读到
 *       很多字节，且 ch 可能未初始化就被使用。属代码现状，本批仅登记不改。
 */
static int next_token(int fd, char *buf, size_t buf_len)
{
    char   ch;
    size_t pos, rdcnt;

    if (!buf || !buf_len) {
        return VMM_ERR_INVALID;
    }

    rdcnt = vfs_read(fd, &ch, 1);

    if (!rdcnt) {
        return VMM_ERR_NOTAVAIL;
    }

    while (ch) {
        while ((ch == ' ') || (ch == '\t') || isnewline(ch)) {
            rdcnt = vfs_read(fd, &ch, 1);

            if (!rdcnt) {
                return VMM_ERR_NOTAVAIL;
            }
        }

        if (ch != '#') {
            break;
        }

        while (!isnewline(ch)) {
            rdcnt = vfs_read(fd, &ch, 1);

            if (!rdcnt) {
                return VMM_ERR_NOTAVAIL;
            }
        }
    }

    pos = 0;

    while (!isspace(ch) && (pos < (buf_len - 1))) {
        buf[pos++] = ch;
        rdcnt      = vfs_read(fd, &ch, 1);

        if (!rdcnt) {
            break;
        }
    }

    buf[pos] = '\0';

    return VMM_OK;
}

/**
 * @brief 从文件中读取一个十进制无符号数
 *
 * @details 用 next_token 取出记号后交给 strtoul 以十进制解析。
 *
 * @param[in] fd 已打开的文件描述符
 *
 * @return 解析出的数值；读取或解析失败时返回 0
 */
static uint32_t get_number(int fd)
{
    int  rc;
    char val[128];

    rc = next_token(fd, val, sizeof(val));

    if (rc != VMM_OK) {
        return 0;
    }

    return strtoul(val, NULL, 10);
}

/**
 * @brief 读取一个 PPM 颜色分量并截断到 8 位
 *
 * @param[in] fd 已打开的文件描述符
 *
 * @return 取低 8 位后的颜色值；读取失败时为 0
 */
static uint32_t get_number255(int fd)
{
    return get_number(fd) & 0xFF;
}

/**
 * @brief 解析 PPM（P3）头部中的宽、高与最大颜色值
 *
 * @details 依次读取 width、height、maxval 三个记号并写入 image；maxval
 *          大于等于 256 时判定每个分量占 2 字节，否则占 1 字节。
 *          P3 的 maxval 实际决定分量取值范围。
 *
 * @param[in]     fd          已打开的文件描述符
 * @param[in,out] image       图像描述，写入 width 与 height
 * @param[out]    color_bytes 每个颜色分量的字节数（1 或 2）
 *
 * @return 成功返回 VMM_OK；读取记号失败时返回对应的负错误码
 */
static int ppm_header(int fd, struct frame_buffer_image *image, int *color_bytes)
{
    char val[128];
    int  rc, colors = 0;

    rc = next_token(fd, val, sizeof(val));

    if (rc != VMM_OK) {
        return rc;
    }

    image->width = strtoul(val, NULL, 10);

    rc           = next_token(fd, val, sizeof(val));

    if (rc != VMM_OK) {
        return rc;
    }

    image->height = strtoul(val, NULL, 10);

    rc            = next_token(fd, val, sizeof(val));

    if (rc != VMM_OK) {
        return rc;
    }

    colors = strtoul(val, NULL, 10);

    DPRINTF("Width: %d\n", (int)image->width);
    DPRINTF("Height: %d\n", (int)image->height);
    DPRINTF("Maxval: %d\n", colors);

    if (colors >= 256) {
        *color_bytes = 2;
    } else {
        *color_bytes = 1;
    }

    return VMM_OK;
}

/**
 * @brief 解析 PPM（P3）像素数据并转换到目标像素格式
 *
 * @details 先解析头部，仅支持每个分量 1 字节（maxval < 256）的图像；
 *          随后按 width × height 逐个读取 R、G、B 十进制分量，按
 *          fmt 中各颜色分量的长度右移截断，再按偏移拼成一个像素值，
 *          依 bits_per_pixel 写 8/16/24 位缓冲。缓冲区大小按
 *          width × height × bits_per_pixel / 8 申请。
 *
 * @param[in]     fd    已打开的文件描述符，位置需在 P3 魔数之后
 * @param[in,out] image 图像描述，写入 depth 与 data
 * @param[in]     fmt   目标像素格式（各分量偏移与长度）
 *
 * @return 成功返回 VMM_OK；头部解析失败返回其错误码；2 字节分量返回
 *         VMM_ERR_NOTSUPP；申请像素缓冲失败返回 VMM_ERR_NOMEM
 *
 * @note 24bpp 时缓冲区按每像素 3 字节申请，却用 ((uint32_t *)out)[i]
 *       按 4 字节步长写入，每个像素多写 1 字节，最后一个像素会越界写
 *       堆内存，像素排布也与 3 字节紧凑格式不符。属代码现状，本批仅登记不改。
 */
static int ppm_parser(int fd, struct frame_buffer_image *image, struct image_format *fmt)
{
    int           err, color_bytes = 0;
    size_t        i, size;
    unsigned char red, green, blue;
    uint32_t      outv;
    void         *out = NULL;

    err               = ppm_header(fd, image, &color_bytes);

    if (err != VMM_OK) {
        return err;
    }

    if (color_bytes != 1) {
        return VMM_ERR_NOTSUPP;
    }

    size         = image->width * image->height;
    image->depth = fmt->bits_per_pixel;
    out          = vmm_zalloc(size * (fmt->bits_per_pixel / 8));

    if (!out) {
        return VMM_ERR_NOMEM;
    }

    image->data = out;

    for (i = 0; i < size; i++) {
        red   = get_number255(fd);
        red   = red >> (8 - fmt->red.length);
        green = get_number255(fd);
        green = green >> (8 - fmt->green.length);
        blue  = get_number255(fd);
        blue  = blue >> (8 - fmt->blue.length);
        outv  = red << fmt->red.offset | green << fmt->green.offset | blue << fmt->blue.offset;
        DPRINTF("pos=%d red=0x%x green=0x%x blue=0x%x outv=0x%x\n", i, red, green, blue, outv);

        switch (fmt->bits_per_pixel) {
            case 8:
                ((uint8_t *)out)[i] = (uint8_t)outv;
                break;

            case 16:
                ((uint16_t *)out)[i] = (uint16_t)outv;
                break;

            case 24:
                ((uint32_t *)out)[i] = (uint32_t)outv;
                break;

            default:
                break;
        };
    }

    return VMM_OK;
}

/**
 * @brief 根据文件开头的魔数选择解析函数
 *
 * @details 从文件当前位置读 2 个字节，识别 "P3"（ASCII PPM）后返回
 *          ppm_parser。识别时已消费掉魔数，后续解析从头部字段开始。
 *
 * @param[in] fd 已打开的文件描述符
 *
 * @return 匹配的解析函数指针；读到不足 2 字节或格式不支持时返回 NULL
 */
static parser_func_t parser_get(int fd)
{
    char   ch[2];
    size_t rdcnt;

    rdcnt = vfs_read(fd, ch, sizeof(ch));

    if (rdcnt < 2) {
        return NULL;
    }

    switch (ch[0]) {
        case 'P':
            if (ch[1] == '3') {
                return ppm_parser;
            }

            break;

        default:
            break;
    }

    return NULL;
}

/**
 * @brief 加载图像文件并解码到内存
 *
 * @details 以只读方式打开文件，确认是普通文件后按魔数选择解析器，再
 *          调用解析器把像素数据解码到 image->data。无论成功与否都会
 *          关闭文件描述符。
 *
 * @param[in]  path  图像文件路径，不能为 NULL
 * @param[in]  fmt   目标像素格式
 * @param[out] image 解码结果，成功时 data 指向 vmm_zalloc 分配的缓冲，
 *                   需由 image_release 释放
 *
 * @return 成功返回 VMM_OK；path 为 NULL 或不是普通文件、格式不支持时
 *         返回 VMM_ERR_INVALID；打开失败时透传 vfs_open 的负错误码；
 *         解码失败透传解析器的错误码
 *
 * @note 普通文件判断用的是 (st_mode & S_IFREG) 而非 S_ISREG，符号链接
 *       与套接字等类型的 S_IFMT 位与其有交集，会被误判为普通文件。
 *       属代码现状，本批仅登记不改。
 */
int image_load(const char *path, struct image_format *fmt, struct frame_buffer_image *image)
{
    int           fd = 0, err = 0;
    struct stat   st;
    parser_func_t parse_func;

    if (!path) {
        return VMM_ERR_INVALID;
    }

    if ((fd = vfs_open(path, O_RDONLY, 0)) < 0) {
        return fd;
    }

    if ((err = vfs_fstat(fd, &st)) != VMM_OK) {
        goto out;
    }

    if (!(st.st_mode & S_IFREG)) {
        DPRINTF("Cannot read %s\n", path);
        err = VMM_ERR_INVALID;
        goto out;
    }

    if (!(parse_func = parser_get(fd))) {
        DPRINTF("Unsupported format\n");
        err = VMM_ERR_INVALID;
        goto out;
    }

    err = parse_func(fd, image, fmt);

out:

    if (fd >= 0) {
        vfs_close(fd);
    }

    return err;
}

VMM_ERR_XPORT_SYMBOL(image_load);

/**
 * @brief 释放 image_load 分配的像素缓冲
 *
 * @details 释放 image->data 并把指针置 NULL，避免重复释放；宽高等字段
 *          保持不变。
 *
 * @param[in,out] image 图像描述，可为 NULL（此时直接返回）
 */
void image_release(struct frame_buffer_image *image)
{
    if (!image) {
        return;
    }

    if (image->data) {
        vmm_free((void *)image->data);
    }

    image->data = NULL;
}

VMM_ERR_XPORT_SYMBOL(image_release);

/**
 * @brief 把图像数据拷贝到帧缓冲指定位置
 *
 * @details 图像与帧缓冲必须使用相同的颜色空间与调色板。x 以像素为单位
 *          换算成字节偏移；w 为 0 时表示整行（按图像行字节数），否则按
 *          像素宽度换算并限制不超过帧缓冲行字节数；h 为 0 时表示整幅
 *          图像高度。随后逐行 memcpy，源按图像行跨距、目的按屏幕行跨距
 *          推进。
 *
 * @param[in]  info  帧缓冲信息
 * @param[in]  image 待显示的图像
 * @param[in]  x     起始列（像素）
 * @param[in]  y     起始行（像素）
 * @param[in]  w     显示宽度（像素），0 表示图像整行
 * @param[in]  h     显示高度（行），0 表示图像整高
 *
 * @return 固定返回 VMM_OK
 *
 * @note 只把 w 限制在屏幕行宽内，未校验 x + w 是否超出屏幕行宽、y + h
 *       是否超出屏幕高度，也未校验源数据长度，参数越界时 memcpy 会写到
 *       帧缓冲之外。属代码现状，本批仅登记不改。
 */
int image_draw(struct frame_buffer_info *info, const struct frame_buffer_image *image, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    const char *data          = image->data;
    char       *screen        = info->screen_base;
    uint32_t    img_stride    = image->width * image->depth / 8;
    uint32_t    screen_stride = info->fix.line_length;

    x *= image->depth / 8;

    if (0 == w) {
        w = img_stride;
    } else {
        w *= image->depth / 8;
    }

    if (unlikely(w > screen_stride)) {
        w = screen_stride;
    }

    if (0 == h) {
        h = image->height;
    }

    screen += screen_stride * y;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









while (h--) {
        memcpy(screen + x, data, w);
        data += img_stride;
        screen += screen_stride;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(image_draw);

VMM_DECLARE_MODULE("Image loader library", "Jimmy Durand Wesolowski", "GPL", IMAGE_LOADER_IPRIORITY, NULL, NULL);
