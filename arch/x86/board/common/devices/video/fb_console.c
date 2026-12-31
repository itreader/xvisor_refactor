/**
 * Copyright (c) 2021 Himanshu Chauhan.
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
 * @file fb_console.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief Framebuffer console.
 */

#include <brd_default_terminal.h>
#include <drv/input.h>
#include <libs/fifo.h>
#include <libs/video_terminal_emulate.h>
#include <multiboot.h>
#include <video/fb_console.h>
#include <video/svga.h>
#include <video/ter-i16b.h>
#include <video/ter-i16n.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_params.h>
#include <vmm_types.h>

#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)

static struct fifo         *fb_fifo;
static vmm_completion_t     fb_fifo_cmpl;
static uint32_t             fb_key_flags;
static struct input_handler fb_hndl;
static bool                 fb_key_handler_registered;

// static void fb_console_putpixel_24bpp(uint8_t* screen, int x, int y, uint32_t color);
static void fb_console_scroll_up(uint32_t num_rows);

/* Pointers to fonts */
static uint8_t *font_reg, *font_bold;
/* Video mode info */
static uint16_t width, height, depth, bytesPerLine;
static void    *video_base;  //, video_size;
/* Cursor location (in text cells) */
static uint16_t col, row;
/* Set by escape sequences */
static uint8_t  fg_colour, bg_colour;
/* Used to parse escape codes */
static bool     next_char_is_escape_seq, is_bold;

/* Colour code -> 24bpp RGB (converted to 16bpp on output) */
static uint32_t fb_console_col_map[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,

                                          0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};

/**
 * @brief 将指定内存区域清零
 *
 * @param[out] area 待清零区域首地址
 * @param[in] size 清零字节数
 */
static void memclr(void *area, uint32_t size)
{
    memset(area, 0, size);
}

/**
 * @brief 帧缓冲终端的输入按键事件回调
 *
 * @details value 非 0（按下或自动重复）时，把按键码转换为 flags，锁存类按键
 *          （Caps/Num 等）按奇偶次翻转、其余按键置位，再转换为字符串并逐字符
 *          写入输入 FIFO、完成一次完成量唤醒等待者；value 为 0（释放）时仅
 *          清除非锁存类按键的 flags。
 *
 * @param[in] ihnd 注册的输入处理器（未使用）
 * @param[in] idev 产生事件的输入设备（未使用）
 * @param[in] type 事件类型（已按 EV_KEY 过滤）
 * @param[in] code 按键码
 * @param[in] value 0 表示释放，非 0 表示按下或自动重复
 *
 * @return 恒返回 VMM_OK
 */
static int fb_key_event(struct input_handler *ihnd, input_device_t *idev, uint32_t type, uint32_t code, int value)
{
    int      rc, i, len;
    char     str[16];
    uint32_t key_flags;

    if (value) { /* value=1 (key-down) or value=2 (auto-repeat) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if ((key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS) && (fb_key_flags & key_flags)) {
            fb_key_flags &= ~key_flags;
        } else {
            fb_key_flags |= key_flags;
        }

        /* Retrive input key string */
        rc = video_terminal_emulate_key2str(code, fb_key_flags, str);

        if (rc) {
            return VMM_OK;
        }

        /* Add input key string to input buffer */
        len = strlen(str);

        for (i = 0; i < len; i++) {
            fifo_enqueue(fb_fifo, &str[i], TRUE);
            vmm_completion_complete(&fb_fifo_cmpl);
        }
    } else { /* value=0 (key-up) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if (!(key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS)) {
            fb_key_flags &= ~key_flags;
        }
    }

    return VMM_OK;
}

/**
 * @brief 从帧缓冲终端读取一个字符
 *
 * @details 首次调用时注册名为 "fbterm"、仅订阅 EV_KEY 的输入处理器并连接到
 *          输入设备；随后在输入 FIFO 上等待完成量，被唤醒后出队一个字节。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK；出队失败返回 VMM_ERR_NOTAVAIL；输入 FIFO 未
 *         初始化返回 VMM_ERR_FAIL；注册或连接输入处理器失败时返回其错误码
 */
int fb_default_terminal_getc(uint8_t *ch)
{
    int rc;

    if (!fb_key_handler_registered) {
        memset(&fb_hndl, 0, sizeof(fb_hndl));
        fb_hndl.name = "fbterm";
        fb_hndl.evbit[0] |= BIT_MASK(EV_KEY);
        fb_hndl.event   = fb_key_event;
        fb_hndl.private = NULL;

        rc              = input_register_handler(&fb_hndl);

        if (rc) {
            return rc;
        }

        rc = input_connect_handler(&fb_hndl);

        if (rc) {
            return rc;
        }

        fb_key_handler_registered = TRUE;
    }

    if (fb_fifo) {
        /* Assume that we are always called from
         * Orphan (or Thread) context hence we can
         * sleep waiting for input characters.
         */
        vmm_completion_wait(&fb_fifo_cmpl);

        /* Try to dequeue from default_terminal fifo */
        if (!fifo_dequeue(fb_fifo, ch)) {
            return VMM_ERR_NOTAVAIL;
        }

        return VMM_OK;
    }

    return VMM_ERR_FAIL;
}

extern struct multiboot_info boot_info;

/**
 * @brief 初始化帧缓冲默认终端
 *
 * @details 分配 128 字节输入 FIFO 并初始化完成量与按键状态，从 multiboot 信息
 *          取得 pitch、宽、高与色深（bpp/8），映射整屏显存，装载 i16n/i16b
 *          字体，清屏并复位前景/背景色、粗体与转义序列状态以及文本光标。
 *
 * @return 成功返回 VMM_OK，输入 FIFO 分配失败返回 VMM_ERR_NOMEM
 */
int fb_default_terminal_init(void)
{
    vmm_printf("%s: init\n", __func__);

    fb_fifo = fifo_alloc(sizeof(uint8_t), 128);

    if (!fb_fifo) {
        vmm_printf("%s: No memory for fifo\n", __func__);
        return VMM_ERR_NOMEM;
    }

    INIT_COMPLETION(&fb_fifo_cmpl);

    fb_key_flags              = 0;
    fb_key_handler_registered = FALSE;

    bytesPerLine              = boot_info.framebuffer_pitch;
    width                     = boot_info.framebuffer_width;
    height                    = boot_info.framebuffer_height;
    depth                     = boot_info.framebuffer_bpp / 8;
    vmm_printf("%s: BPL: %d width: %d height: %d depth: %d\n", __func__, bytesPerLine, width, height, depth);

    video_base = (void *)svga_map_fb(boot_info.framebuffer_addr, bytesPerLine * height);
    vmm_printf("%s: Video base: %p\n", __func__, video_base);
    fb_console_set_font(&ter_i16n_raw, &ter_i16b_raw);

    /* Clear screen */
    memclr((void *)video_base, bytesPerLine * height);

    is_bold                 = false;
    next_char_is_escape_seq = false;
    fg_colour               = 0x0F;
    bg_colour               = 0x00;

    col = row = 0;

    return VMM_OK;
}

/**
 * @brief 处理帧缓冲终端的控制字符
 *
 * @details 仅处理换行：列号归零；若光标已在最后一行则整体上滚一行，否则行号
 *          加一。其余控制字符被忽略。
 *
 * @param[in] c 控制字符
 */
void fb_console_control(unsigned char c)
{
    switch (c) {
        case '\n':
            col = 0;

            /* We're on the last row, a newline should only scroll the viewport up */
            if (row == (height / CHAR_HEIGHT) - 1) {
                fb_console_scroll_up(1);
            } else {
                row++;
            }

            break;

        default:
            break;
    }
}

/**
 * @brief 向帧缓冲终端输出一个字符
 *
 * @details 换行交给 fb_console_control()；0x01 置位转义序列标志；转义序列中
 *          0x00-0x0F 设置前景色，0x10/0x11 关闭/开启粗体；普通字符按 8x16
 *          字模逐行取位，depth 为 4（32bpp）时逐像素写入，depth 为 2
 *          （16bpp）时每两个像素合成一个 32 位写入，颜色取自
 *          fb_console_col_map；输出后列号加一，超过最大列数时换行。
 *
 * @param[in] c 待输出字符
 *
 * @return 恒返回 VMM_OK
 *
 * @note 换行判定使用 col > width/CHAR_WIDTH，列号等于最大列数时不会换行，
 *       下一个字符会写到屏幕右边界之外，属代码现状，本批仅登记不改。
 */
int fb_default_terminal_putc(unsigned char c)
{
    if (c == '\n') {
        fb_console_control('\n');
        return VMM_OK;
    }

    if (c == 0x01) {
        next_char_is_escape_seq = true;
        return VMM_OK;
    }

    /* Check if the following character is part of an escape sequence */
    if (next_char_is_escape_seq) {
        /* Codes 0x00 to 0x0F are colours */
        if (c >= 0x00 && c <= 0x0F) {
            fg_colour               = c;
            next_char_is_escape_seq = false;
        } else if (c == 0x10 || c == 0x11) {
            is_bold                 = (c == 0x11) ? true : false;

            next_char_is_escape_seq = false;
        } else {
            next_char_is_escape_seq = false;
        }
    } else { /* Handle printing of a regular character */
        /* Characters are 16 px tall, i.e. 0x10 bytes in stored rep */
        uint8_t  *read_ptr = (uint8_t *)((is_bold) ? font_bold : font_reg) + (c * CHAR_HEIGHT);
        uint32_t *write_base;

        const uint8_t x_to_bitmap[CHAR_WIDTH] = {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01};
        uint8_t       fontChar                = 0;
        uint32_t      out                     = 0;

        for (uint8_t y = 0; y < CHAR_HEIGHT; y++) {
            fontChar = read_ptr[y];

            /* Process one column at a time */
            if (depth == 4) {
                write_base = (uint32_t *)(video_base) + (((bytesPerLine / 4) * CHAR_HEIGHT * row)) + (CHAR_WIDTH * col);

                for (uint8_t x = 0; x < CHAR_WIDTH; x++) {
                    if (x_to_bitmap[x] & fontChar) {
                        write_base[x + (y * (bytesPerLine / 4))] = fb_console_col_map[fg_colour];
                    }
                }
            } else if (depth == 2) {
                write_base = (uint32_t *)(video_base) + (((bytesPerLine / 4) * CHAR_HEIGHT * row)) + ((CHAR_WIDTH * (col)) >> 1);

                /* In 16bpp, process two pixels at once */
                for (uint8_t x = 0; x < CHAR_WIDTH; x += 2) {
                    out = 0;

                    if (x_to_bitmap[x] & fontChar) {
                        out = ((SVGA_24TO16BPP(fb_console_col_map[fg_colour])) & 0xFFFF) << 16;
                    }

                    if (x_to_bitmap[x + 1] & fontChar) {
                        out |= ((SVGA_24TO16BPP(fb_console_col_map[fg_colour])) & 0xFFFF);
                    }

                    write_base[(x >> 1) + (y * (bytesPerLine / 4))] = out;
                }
            }
        }

        /* Increment column and check row */
        col++;

        if (col > (width / CHAR_WIDTH)) {
            fb_console_control('\n');
        }
    }

    return VMM_OK;
}

/**
 * @brief 设置帧缓冲终端使用的常规字体与粗体字体
 *
 * @details 指针为 NULL 时保留原有字体不变。
 *
 * @param[in] reg 常规字体位图首地址，可为 NULL
 * @param[in] bold 粗体字体位图首地址，可为 NULL
 */
void fb_console_set_font(void *reg, void *bold)
{
    if (reg) {
        font_reg = reg;
    }

    if (bold) {
        font_bold = bold;
    }
}

/**
 * @brief 将帧缓冲内容整体上滚若干字符行
 *
 * @details 把从第 num_rows 行开始的显存内容整块拷贝到显存起始处，再把底部
 *          num_rows 行（num_rows*CHAR_HEIGHT 条扫描线）清零，文本光标保持不变。
 *
 * @param[in] num_rows 上滚的字符行数
 */
static void fb_console_scroll_up(uint32_t num_rows)
{
    /* Copy rows upwards */
    uint8_t *read_ptr  = (uint8_t *)video_base + ((num_rows * CHAR_HEIGHT) * bytesPerLine);
    uint8_t *write_ptr = (uint8_t *)video_base;
    uint32_t num_bytes = (bytesPerLine * height) - (bytesPerLine * (num_rows * CHAR_HEIGHT));
    memcpy(write_ptr, read_ptr, num_bytes);

    /* Clear the rows at the end */
    read_ptr = (uint8_t *)(video_base + (bytesPerLine * height) - (bytesPerLine * (num_rows * CHAR_HEIGHT)));
    memclr(read_ptr, bytesPerLine * (num_rows * CHAR_HEIGHT));
}

#if 0
/*
 * Plots a pixel in 24bpp mode.
 */
static void fb_console_putpixel_24bpp(uint8_t* screen, int x, int y, uint32_t color)
{
    int where = (x * depth) + (y * bytesPerLine);
    screen[where] = color & 255;              // BLUE
    screen[where + 1] = (color >> 8) & 255;   // GREEN
    screen[where + 2] = (color >> 16) & 255;  // RED
}
#endif

static struct default_terminal_ops fb_ops = {.putc = fb_default_terminal_putc, .getc = fb_default_terminal_getc, .init = fb_default_terminal_init};

/**
 * @brief 获取帧缓冲默认终端的操作函数集
 *
 * @param data 保留参数，当前实现未使用（调用方传 NULL）
 * @return 返回帧缓冲终端操作集 fb_ops 的指针
 */
struct default_terminal_ops *get_fb_default_terminal_ops(void *data)
{
    return &fb_ops;
}

#else /* !CONFIG_VT_EMU */

/**
 * @brief 获取帧缓冲默认终端操作函数集（未启用 VT_EMU 时的桩）
 *
 * @param data 保留参数，当前实现未使用
 * @return 恒返回 NULL，表示当前配置不提供帧缓冲终端
 */
struct default_terminal_ops *get_fb_default_terminal_ops(void *data)
{
    return NULL;
}
#endif
