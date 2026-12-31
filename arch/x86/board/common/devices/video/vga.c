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
 * @file vga.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief text-mode VGA console as default terminal.
 */

#include <brd_default_terminal.h>
#include <drv/input.h>
#include <libs/fifo.h>
#include <libs/video_terminal_emulate.h>
#include <video/vga.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_params.h>
#include <vmm_types.h>

/*
 * These define our textpointer, our background and foreground
 * colors (attributes), and x and y cursor coordinates
 */
static uint16_t *textmemptr;
static uint32_t  attrib = 0x0E;
static uint32_t  csr_x = 0, csr_y = 0;
static char      esc_seq[16]   = {0};
static uint32_t  esc_seq_count = 0;

#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)
static struct fifo         *default_terminal_fifo;
static vmm_completion_t     default_terminal_fifo_cmpl;
static uint32_t             default_terminal_key_flags;
static struct input_handler default_terminal_hndl;
static bool                 default_terminal_key_handler_registered;
#endif

/**
 * @brief 用 16 位值填充 VGA 文本显存缓冲区
 *
 * @param dest 目标缓冲区首地址（文本显存中的字符单元）
 * @param val 用于填充的 16 位值（字符及其颜色属性）
 * @param count 需要填充的 16 位单元个数
 * @return 返回填充起始地址 dest
 */
static uint16_t *memsetw(uint16_t *dest, uint16_t val, size_t count)
{
    uint16_t *temp = (uint16_t *)dest;

    for (; count != 0; count--) {
        *temp++ = val;
    }

    return dest;
}

/**
 * @brief 按文本光标坐标更新 VGA 硬件光标
 *
 * @details 光标位置按 pos = csr_y*80 + csr_x 计算，先向索引端口 0x3D4 写
 *          0x0F 再从数据端口 0x3D5 写低 8 位，随后以 0x0E 写高 8 位。
 */
static void update_cursor(void)
{
    uint16_t pos = (csr_y * 80) + csr_x;

    /* cursor LOW port to vga INDEX register */
    vmm_outb(0x0F, 0x3D4);
    vmm_outb((uint8_t)(pos & 0xFF), 0x3D5);

    /* cursor HIGH port to vga INDEX register */
    vmm_outb(0x0E, 0x3D4);
    vmm_outb((uint8_t)((pos >> 8) & 0xFF), 0x3D5);
}

/**
 * @brief 将 VGA 文本屏幕上滚一行
 *
 * @details 以 csr_y 计算需要丢弃的行数 temp = csr_y-25+1，把第 temp 行起的
 *          文本整块搬到显存起始处，最后一行用"空格+当前属性"填充，并把
 *          csr_y 置为最后一行（24）。
 */
static void scroll_up_byline(void)
{
    uint8_t *dest, *src;
    uint32_t copylen;
    uint32_t blank, temp;

    /*
     * A blank is defined as a space... we need to give it
     * backcolor too
     */
    blank   = (0x20 | (attrib << 8));

    /*
     * Move the current text chunk that makes up the screen
     * back in the buffer by a line.
     */
    temp    = csr_y - 25 + 1;

    dest    = (uint8_t *)textmemptr;
    src     = (uint8_t *)(textmemptr + temp * 80);
    copylen = ((25 - temp) * 80 * 2);

    while (copylen) {
        *dest = *src;
        copylen--;
        dest++;
        src++;
    }

    /*
     * Finally, we set the chunk of memory that occupies
     *  the last line of text to our 'blank' character
     */
    memsetw(textmemptr + (25 - temp) * 80, blank, 80);
    csr_y = 25 - 1;
}

/**
 * @brief 光标越界时触发滚屏
 *
 * @details 当 csr_y >= 25（超出 25 行文本屏幕）时调用 scroll_up_byline()
 *          上滚一行。
 */
void scroll(void)
{
    /* Row 25 is the end, this means we need to scroll up */
    if (csr_y >= 25) {
        scroll_up_byline();
    }
}

/**
 * @brief 清空 VGA 文本屏幕
 *
 * @details 用"空格+当前属性"填满 25 行、每行 80 个字符单元，并把文本光标
 *          坐标归零；硬件光标由调用者在后续输出时更新。
 */
static void cls()
{
    uint32_t i, blank;

    /*
     * Again, we need the 'short' that will be used to
     *  represent a space with color
     */
    blank = 0x20 | (attrib << 8);

    /* Sets the entire screen to spaces in our current color */
    for (i = 0; i < 25; i++) {
        memsetw(textmemptr + i * 80, blank, 80);
    }

    /*
     * Update out virtual cursor, and then move the
     *  hardware cursor
     */
    csr_x = 0;
    csr_y = 0;
}

/**
 * @brief 在 VGA 文本模式屏幕上输出单个字符
 *
 * @param c 待输出的 ASCII 字符（含转义序列、退格、制表、回车、换行等控制字符）
 * @return 始终返回 0，表示输出流程正常结束
 *
 * @details 支持 ESC [ C / ESC [ D 光标左右移动转义序列；其余控制字符按
 *          BIOS 习惯处理（'\r' 回车、'\n' 同时归位列并下移行），可打印
 *          字符写入文本显存并叠加当前颜色属性；行尾自动换行，光标越界
 *          时触发滚屏并更新硬件光标位置。
 */
int vga_putc(unsigned char c)
{
    uint16_t *where;
    uint32_t  att = attrib << 8;

    if (esc_seq_count) {
        esc_seq[esc_seq_count] = c;
        esc_seq_count++;

        if ((esc_seq_count == 2) && (esc_seq[1] == '[')) {
            /* Do nothing */
        } else if ((esc_seq_count == 3) && (esc_seq[1] == '[') && (esc_seq[2] == 'D')) {
            /* Move left */
            if (csr_x != 0) {
                csr_x--;
            }

            esc_seq_count = 0;
        } else if ((esc_seq_count == 3) && (esc_seq[1] == '[') && (esc_seq[2] == 'C')) {
            /* Move right */
            if (csr_x != 0) {
                csr_x++;
            }

            esc_seq_count = 0;
        } else {
            /* Ignore unknown escape sequences */
            esc_seq_count = 0;
        }

        goto done;
    }

    /* Handle a backspace, by moving the cursor back one space */
    if (c == '\e') {
        esc_seq_count = 1;
        esc_seq[0]    = '\e';
        goto done;
    } else if (c == '\b') {
        if (csr_x != 0) {
            csr_x--;
        }
    } else if (c == '\t') {
        /*
         * Handles a tab by incrementing the cursor's x, but only
         * to a point that will make it divisible by 8
         */
        csr_x = (csr_x + 8) & ~(8 - 1);
    } else if (c == '\r') {
        /*
         * Handles a 'Carriage Return', which simply brings the
         * cursor back to the margin
         */
        csr_x = 0;
    } else if (c == '\n') {
        /*
         * We handle our newlines the way DOS and the BIOS do: we
         *  treat it as if a 'CR' was also there, so we bring the
         *  cursor to the margin and we increment the 'y' value
         */
        csr_x = 0;
        csr_y++;
    } else if (c >= ' ') {
        /*
         * Any character greater than and including a space, is a
         *  printable character. The equation for finding the index
         *  in a linear chunk of memory can be represented by:
         *  Index = [(y * width) + x]
         */
        where  = textmemptr + (csr_y * 80 + csr_x);
        *where = c | att; /* Character AND attributes: color */
        csr_x++;
    }

    /*
     * If the cursor has reached the edge of the screen's width, we
     * insert a new line in there
     */
    if (csr_x >= 80) {
        csr_x = 0;
        csr_y++;
    }

done:
    /* Scroll the screen if needed, and finally move the cursor */
    scroll();

    /* Update cursor location */
    update_cursor();

    return 0;
}

/**
 * @brief 设置后续 VGA 文本输出使用的颜色属性
 *
 * @param forecolor 前景色（低 4 位，取其与 0x0F 的掩码结果）
 * @param backcolor 背景色（高 4 位，左移 4 位后合成属性字节）
 *
 * @details 颜色属性按 VGA 文本模式约定合成：高 4 位为背景色、
 *          低 4 位为前景色，结果保存到全局 attrib 供后续输出使用。
 */
void vga_settextcolor(uint8_t forecolor, uint8_t backcolor)
{
    /*
     * Top 4 bytes are the background, bottom 4 bytes
     * are the foreground color
     */
    attrib = (backcolor << 4) | (forecolor & 0x0F);
}

/**
 * @brief 初始化 VGA 文本控制台
 *
 * @details 设置白字黑底属性，通过 vmm_host_iomap() 把 0xB8000 起的 0x4000
 *          字节文本显存映射到宿主地址空间，然后清屏。
 */
void init_vga_console(void)
{
    vga_settextcolor(15 /* White foreground */, 0 /* Black background */);
    textmemptr = (uint16_t *)vmm_host_iomap(0xB8000, 0x4000);
    cls();
}

/**
 * @brief 初始化早期 VGA 文本终端（直接引用物理显存，不建映射）
 *
 * @details 设置白底黑字颜色属性，将文本指针直接指向 0xB8000 物理显存并
 *          清屏，随后把全局 early_putc 挂接为 vga_putc，供设备树就绪前的
 *          早期打印使用。
 *
 * @return 始终返回 0，表示初始化完成
 */
int init_early_vga_console(void)
{
    vga_settextcolor(15 /* White foreground */, 0 /* Black background */);
    textmemptr = (uint16_t *)(0xB8000UL);
    cls();

    early_putc = vga_putc;

    return 0;
}

/**
 * @brief 通过 VGA 终端输出一个字符
 *
 * @param ch 待输出的字符
 * @return 始终返回 VMM_OK（vga_putc 的返回值未被检查）
 */
int arch_std_default_terminal_putc(uint8_t ch)
{
    vga_putc(ch);

    return VMM_OK;
}

/**
 * @brief 初始化 VGA 默认终端
 *
 * @details 映射 0xB8000 文本显存、设置白底黑字并清屏；启用视频终端仿真时
 *          额外分配 128 项输入 FIFO 并初始化按键完成量，FIFO 分配失败则
 *          返回错误。
 *
 * @return 成功返回 VMM_OK；输入 FIFO 分配失败返回 VMM_ERR_NOMEM
 */
int __init arch_std_default_terminal_init(void)
{
    init_vga_console();

#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)
    default_terminal_fifo = fifo_alloc(sizeof(uint8_t), 128);

    if (!default_terminal_fifo) {
        return VMM_ERR_NOMEM;
    }

    INIT_COMPLETION(&default_terminal_fifo_cmpl);

    default_terminal_key_flags              = 0;
    default_terminal_key_handler_registered = FALSE;
#endif

    return VMM_OK;
}

#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)

/**
 * @brief VGA 默认终端的输入按键事件回调
 *
 * @details value 非 0（按下或自动重复）时，把按键码转换为 flags，锁存类按键
 *          按奇偶次翻转、其余按键置位，再转换为字符串并逐字符写入输入 FIFO、
 *          完成完成量唤醒等待者；value 为 0（释放）时仅清除非锁存类按键的
 *          flags。
 *
 * @param[in] ihnd 注册的输入处理器（未使用）
 * @param[in] idev 产生事件的输入设备（未使用）
 * @param[in] type 事件类型（已按 EV_KEY 过滤）
 * @param[in] code 按键码
 * @param[in] value 0 表示释放，非 0 表示按下或自动重复
 *
 * @return 恒返回 VMM_OK
 */
static int default_terminal_key_event(struct input_handler *ihnd, input_device_t *idev, uint32_t type, uint32_t code, int value)
{
    int      rc, i, len;
    char     str[16];
    uint32_t key_flags;

    if (value) { /* value=1 (key-down) or value=2 (auto-repeat) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if ((key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS) && (default_terminal_key_flags & key_flags)) {
            default_terminal_key_flags &= ~key_flags;
        } else {
            default_terminal_key_flags |= key_flags;
        }

        /* Retrive input key string */
        rc = video_terminal_emulate_key2str(code, default_terminal_key_flags, str);

        if (rc) {
            return VMM_OK;
        }

        /* Add input key string to input buffer */
        len = strlen(str);

        for (i = 0; i < len; i++) {
            fifo_enqueue(default_terminal_fifo, &str[i], TRUE);
            vmm_completion_complete(&default_terminal_fifo_cmpl);
        }
    } else { /* value=0 (key-up) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if (!(key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS)) {
            default_terminal_key_flags &= ~key_flags;
        }
    }

    return VMM_OK;
}

/**
 * @brief 从 VGA 默认终端读取一个字符
 *
 * @details 首次调用时注册名为 "default_terminal"、仅订阅 EV_KEY 的输入处理器
 *          并连接输入设备；随后在输入 FIFO 上等待完成量，被唤醒后出队一个
 *          字节。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK；出队失败返回 VMM_ERR_NOTAVAIL；输入 FIFO 未
 *         初始化返回 VMM_ERR_FAIL；注册或连接输入处理器失败时返回其错误码
 */
int arch_std_default_terminal_getc(uint8_t *ch)
{
    int rc;

    if (!default_terminal_key_handler_registered) {
        memset(&default_terminal_hndl, 0, sizeof(default_terminal_hndl));
        default_terminal_hndl.name = "default_terminal";
        default_terminal_hndl.evbit[0] |= BIT_MASK(EV_KEY);
        default_terminal_hndl.event   = default_terminal_key_event;
        default_terminal_hndl.private = NULL;

        rc                            = input_register_handler(&default_terminal_hndl);

        if (rc) {
            return rc;
        }

        rc = input_connect_handler(&default_terminal_hndl);

        if (rc) {
            return rc;
        }

        default_terminal_key_handler_registered = TRUE;
    }

    if (default_terminal_fifo) {
        /* Assume that we are always called from
         * Orphan (or Thread) context hence we can
         * sleep waiting for input characters.
         */
        vmm_completion_wait(&default_terminal_fifo_cmpl);

        /* Try to dequeue from default_terminal fifo */
        if (!fifo_dequeue(default_terminal_fifo, ch)) {
            return VMM_ERR_NOTAVAIL;
        }

        return VMM_OK;
    }

    return VMM_ERR_FAIL;
}

static struct default_terminal_ops vga_ops = {
    .putc = arch_std_default_terminal_putc, .getc = arch_std_default_terminal_getc, .init = arch_std_default_terminal_init};

/**
 * @brief 获取 VGA 默认终端操作集（含键盘输入支持）
 *
 * @param data 调用方透传的私有数据（未使用）
 * @return 返回 vga_ops 操作集指针（putc/getc/init 均已填充）
 */
struct default_terminal_ops *get_vga_default_terminal_ops(void *data)
{
    return &vga_ops;
}
#else
static struct default_terminal_ops vga_ops = {.putc = arch_std_default_terminal_putc, .getc = NULL, .init = arch_std_default_terminal_init};

/**
 * @brief 获取 VGA 默认终端操作集（无输入支持）
 *
 * @param data 调用方透传的私有数据（未使用）
 * @return 返回 vga_ops 操作集指针（putc/init 有效，getc 为 NULL）
 */
struct default_terminal_ops *get_vga_default_terminal_ops(void *data)
{
    return &vga_ops;
}
#endif
