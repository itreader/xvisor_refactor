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
 * @file video_terminal_emulate.c
 * @author Anup Patel. (anup@brainfault.org)
 * @brief 视频终端仿真库的实现
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <libs/video_terminal_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "VIDEO_TERMINAL_EMULATE library"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (INPUT_IPRIORITY + FB_CLASS_IPRIORITY + 1)
#define MODULE_INIT      NULL
#define MODULE_EXIT      NULL

/**
 * @brief 由输入键码得到对应的修饰键标志
 *
 * @details 只识别左右 Ctrl、左右 Alt、左右 Shift 与 CapsLock、NumLock、
 *          ScrollLock 这些修饰键，返回其单独对应的
 *          VIDEO_TERMINAL_EMULATE_KEYFLAG_* 位（每次最多一位）；普通字符键、
 *          功能键等返回 0。
 *
 * @param[in] code 输入子系统的键码（KEY_*）
 *
 * @return 对应的修饰键标志位，非修饰键返回 0
 */
uint32_t video_terminal_emulate_key2flags(uint32_t code)
{
    uint32_t ret = 0;

    switch (code) {
        case KEY_LEFTCTRL:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_LEFTCTRL;
            break;

        case KEY_RIGHTCTRL:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_RIGHTCTRL;
            break;

        case KEY_LEFTSHIFT:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_LEFTSHIFT;
            break;

        case KEY_RIGHTSHIFT:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_RIGHTSHIFT;
            break;

        case KEY_LEFTALT:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_LEFTALT;
            break;

        case KEY_RIGHTALT:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_RIGHTALT;
            break;

        case KEY_CAPSLOCK:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_CAPSLOCK;
            break;

        case KEY_NUMLOCK:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_NUMLOCK;
            break;

        case KEY_SCROLLLOCK:
            ret = VIDEO_TERMINAL_EMULATE_KEYFLAG_SCROLLLOCK;
            break;
        default:
            break;
    }

    return ret;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_key2flags);

/**
 * @brief 把键码与修饰状态转换成要送入终端的字符序列
 *
 * @details 先根据 flags 判断是否处于「大写」状态：Shift 或 CapsLock 任一
 *          生效即按大写/上档符号输出。随后把键码翻译成可打印字符或控制
 *          字符（ESC、退格 127、制表符、回车等），方向键与 Home/End/Delete
 *          则输出 ANSI 转义序列（如 "\e[A"、"\e[3~"）；没有对应输出的键
 *          把 out 置为空串。目前只考虑 Shift/CapsLock 的影响，Ctrl/Alt 组合
 *          尚未实现（源码标注 FIXME）。
 *
 * @param[in] code 输入子系统的键码（KEY_*）
 * @param[in] flags 当前修饰键状态（VIDEO_TERMINAL_EMULATE_KEYFLAG_* 的组合）
 * @param[out] out 输出的以 '\0' 结尾的字符串，调用者需保证至少 5 字节
 *
 * @return 恒为 VMM_OK
 */
int video_terminal_emulate_key2str(uint32_t code, uint32_t flags, char *out)
{
    bool uc = FALSE;

    if (flags & (VIDEO_TERMINAL_EMULATE_KEYFLAG_LEFTSHIFT | VIDEO_TERMINAL_EMULATE_KEYFLAG_RIGHTSHIFT)) {
        uc = TRUE;
    }

    if (flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_CAPSLOCK) {
        uc = TRUE;
    }

    switch (code) {
        case KEY_ESC:
            out[0] = '\e';
            out[1] = '\0';
            break;

        case KEY_1:
            out[0] = (uc) ? '!' : '1';
            out[1] = '\0';
            break;

        case KEY_2:
            out[0] = (uc) ? '@' : '2';
            out[1] = '\0';
            break;

        case KEY_3:
            out[0] = (uc) ? '#' : '3';
            out[1] = '\0';
            break;

        case KEY_4:
            out[0] = (uc) ? '$' : '4';
            out[1] = '\0';
            break;

        case KEY_5:
            out[0] = (uc) ? '%' : '5';
            out[1] = '\0';
            break;

        case KEY_6:
            out[0] = (uc) ? '^' : '6';
            out[1] = '\0';
            break;

        case KEY_7:
            out[0] = (uc) ? '&' : '7';
            out[1] = '\0';
            break;

        case KEY_8:
            out[0] = (uc) ? '*' : '8';
            out[1] = '\0';
            break;

        case KEY_9:
            out[0] = (uc) ? '(' : '9';
            out[1] = '\0';
            break;

        case KEY_0:
            out[0] = (uc) ? ')' : '0';
            out[1] = '\0';
            break;

        case KEY_MINUS:
            out[0] = (uc) ? '_' : '-';
            out[1] = '\0';
            break;

        case KEY_EQUAL:
            out[0] = (uc) ? '+' : '=';
            out[1] = '\0';
            break;

        case KEY_BACKSPACE:
            out[0] = 127;
            out[1] = '\0';
            break;

        case KEY_TAB:
            out[0] = '\t';
            out[1] = '\0';
            break;

        case KEY_Q:
            out[0] = (uc) ? 'Q' : 'q';
            out[1] = '\0';
            break;

        case KEY_W:
            out[0] = (uc) ? 'W' : 'w';
            out[1] = '\0';
            break;

        case KEY_E:
            out[0] = (uc) ? 'E' : 'e';
            out[1] = '\0';
            break;

        case KEY_R:
            out[0] = (uc) ? 'R' : 'r';
            out[1] = '\0';
            break;

        case KEY_T:
            out[0] = (uc) ? 'T' : 't';
            out[1] = '\0';
            break;

        case KEY_Y:
            out[0] = (uc) ? 'Y' : 'y';
            out[1] = '\0';
            break;

        case KEY_U:
            out[0] = (uc) ? 'U' : 'u';
            out[1] = '\0';
            break;

        case KEY_I:
            out[0] = (uc) ? 'I' : 'i';
            out[1] = '\0';
            break;

        case KEY_O:
            out[0] = (uc) ? 'O' : 'o';
            out[1] = '\0';
            break;

        case KEY_P:
            out[0] = (uc) ? 'P' : 'p';
            out[1] = '\0';
            break;

        case KEY_LEFTBRACE:
            out[0] = (uc) ? '{' : '[';
            out[1] = '\0';
            break;

        case KEY_RIGHTBRACE:
            out[0] = (uc) ? '}' : ']';
            out[1] = '\0';
            break;

        case KEY_ENTER:
            out[0] = '\n';
            out[1] = '\0';
            break;

        case KEY_A:
            out[0] = (uc) ? 'A' : 'a';
            out[1] = '\0';
            break;

        case KEY_S:
            out[0] = (uc) ? 'S' : 's';
            out[1] = '\0';
            break;

        case KEY_D:
            out[0] = (uc) ? 'D' : 'd';
            out[1] = '\0';
            break;

        case KEY_F:
            out[0] = (uc) ? 'F' : 'f';
            out[1] = '\0';
            break;

        case KEY_G:
            out[0] = (uc) ? 'G' : 'g';
            out[1] = '\0';
            break;

        case KEY_H:
            out[0] = (uc) ? 'H' : 'h';
            out[1] = '\0';
            break;

        case KEY_J:
            out[0] = (uc) ? 'J' : 'j';
            out[1] = '\0';
            break;

        case KEY_K:
            out[0] = (uc) ? 'K' : 'k';
            out[1] = '\0';
            break;

        case KEY_L:
            out[0] = (uc) ? 'L' : 'l';
            out[1] = '\0';
            break;

        case KEY_SEMICOLON:
            out[0] = (uc) ? ':' : ';';
            out[1] = '\0';
            break;

        case KEY_APOSTROPHE:
            out[0] = (uc) ? '\"' : '\'';
            out[1] = '\0';
            break;

        case KEY_GRAVE:
            out[0] = (uc) ? '~' : '`';
            out[1] = '\0';
            break;

        case KEY_BACKSLASH:
            out[0] = (uc) ? '|' : '\\';
            out[1] = '\0';
            break;

        case KEY_Z:
            out[0] = (uc) ? 'Z' : 'z';
            out[1] = '\0';
            break;

        case KEY_X:
            out[0] = (uc) ? 'X' : 'x';
            out[1] = '\0';
            break;

        case KEY_C:
            out[0] = (uc) ? 'C' : 'c';
            out[1] = '\0';
            break;

        case KEY_V:
            out[0] = (uc) ? 'V' : 'v';
            out[1] = '\0';
            break;

        case KEY_B:
            out[0] = (uc) ? 'B' : 'b';
            out[1] = '\0';
            break;

        case KEY_N:
            out[0] = (uc) ? 'N' : 'n';
            out[1] = '\0';
            break;

        case KEY_M:
            out[0] = (uc) ? 'M' : 'm';
            out[1] = '\0';
            break;

        case KEY_COMMA:
            out[0] = (uc) ? '<' : ',';
            out[1] = '\0';
            break;

        case KEY_DOT:
            out[0] = (uc) ? '>' : '.';
            out[1] = '\0';
            break;

        case KEY_SLASH:
            out[0] = (uc) ? '?' : '/';
            out[1] = '\0';
            break;

        case KEY_KPASTERISK:
            out[0] = '*';
            out[1] = '\0';
            break;

        case KEY_SPACE:
            out[0] = ' ';
            out[1] = '\0';
            break;

        case KEY_KP7:
            out[0] = '7';
            out[1] = '\0';
            break;

        case KEY_KP8:
            out[0] = '8';
            out[1] = '\0';
            break;

        case KEY_KP9:
            out[0] = '9';
            out[1] = '\0';
            break;

        case KEY_KPMINUS:
            out[0] = '-';
            out[1] = '\0';
            break;

        case KEY_KP4:
            out[0] = '4';
            out[1] = '\0';
            break;

        case KEY_KP5:
            out[0] = '5';
            out[1] = '\0';
            break;

        case KEY_KP6:
            out[0] = '6';
            out[1] = '\0';
            break;

        case KEY_KPPLUS:
            out[0] = '+';
            out[1] = '\0';
            break;

        case KEY_KP1:
            out[0] = '1';
            out[1] = '\0';
            break;

        case KEY_KP2:
            out[0] = '2';
            out[1] = '\0';
            break;

        case KEY_KP3:
            out[0] = '3';
            out[1] = '\0';
            break;

        case KEY_KP0:
            out[0] = '0';
            out[1] = '\0';
            break;

        case KEY_KPDOT:
            out[0] = '.';
            out[1] = '\0';
            break;

        case KEY_KPENTER:
            out[0] = '\n';
            out[1] = '\0';
            break;

        case KEY_KPSLASH:
            out[0] = '/';
            out[1] = '\0';
            break;

        case KEY_HOME:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'H';
            out[3] = '\0';
            break;

        case KEY_UP:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'A';
            out[3] = '\0';
            break;

        case KEY_LEFT:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'D';
            out[3] = '\0';
            break;

        case KEY_RIGHT:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'C';
            out[3] = '\0';
            break;

        case KEY_END:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'F';
            out[3] = '\0';
            break;

        case KEY_DOWN:
            out[0] = '\e';
            out[1] = '[';
            out[2] = 'B';
            out[3] = '\0';
            break;

        case KEY_DELETE:
            out[0] = '\e';
            out[1] = '[';
            out[2] = '3';
            out[3] = '~';
            out[4] = '\0';
            break;

        default:
            out[0] = '\0';
            break;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_key2str);

/**
 * @brief 把字符串逐字节送入终端的输入 FIFO
 *
 * @details 以阻塞方式把 str 中的每个 ASCII 字符入队 in_fifo；只要字符串非空
 *          就调用 vmm_completion_complete_all() 唤醒正在 read() 上等待的读者。
 *
 * @param[in,out] v 终端实例，其 in_fifo 为输入队列
 * @param[in] str 以 '\0' 结尾、待送入的字符串
 *
 * @return 恒为 VMM_OK
 */
static int video_terminal_emulate_add_input(struct video_terminal_emulate *v, char *str)
{
    int i;

    /* Add ascii characters to input fifo */
    i = 0;

    while (str[i] != '\0') {
        fifo_enqueue(v->in_fifo, &str[i], TRUE);
        i++;
    }

    /* Signal completion if we added characters to input buffer */
    if (str[0] != '\0') {
        vmm_completion_complete_all(&v->in_done);
    }

    return VMM_OK;
}

/**
 * @brief 键盘事件回调：维护修饰键状态并产生终端输入
 *
 * @details value 非 0（按下或自动重复）时先更新 v->in_key_flags：锁存类键
 *          （Caps/Num/Scroll Lock）按异或翻转，其它修饰键直接置位；再用
 *          video_terminal_emulate_key2str() 得到字符序列并投入输入 FIFO。
 *          value 为 0（释放）时，只清除非锁存键对应的标志位，锁存键状态保持。
 *
 * @param[in] ihnd 输入处理器，其 private 字段指向终端实例
 * @param[in] idev 产生事件的输入设备（本函数未使用）
 * @param[in] type 事件类型（本函数未使用）
 * @param[in] code 输入子系统的键码（KEY_*）
 * @param[in] value 键状态：0 释放、1 按下、2 自动重复
 *
 * @return 恒为 VMM_OK
 */
static int video_terminal_emulate_key_event(struct input_handler *ihnd, input_device_t *idev, uint32_t type, uint32_t code, int value)
{
    int                            rc;
    char                           str[16];
    uint32_t                       key_flags;
    struct video_terminal_emulate *v = ihnd->private;

    if (value) { /* value=1 (key-press) or value=2 (auto-repeat) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if ((key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS) && (v->in_key_flags & key_flags)) {
            v->in_key_flags &= ~key_flags;
        } else {
            v->in_key_flags |= key_flags;
        }

        /* Retrive input key string */
        rc = video_terminal_emulate_key2str(code, v->in_key_flags, str);

        if (rc) {
            return VMM_OK;
        }

        /* Add input key string to input buffer */
        video_terminal_emulate_add_input(v, str);
    } else { /* value=0 (key-release) */
        /* Update input key flags */
        key_flags = video_terminal_emulate_key2flags(code);

        if (!(key_flags & VIDEO_TERMINAL_EMULATE_KEYFLAG_LOCKS)) {
            v->in_key_flags &= ~key_flags;
        }
    }

    return VMM_OK;
}

/**
 * @brief 字符设备读回调：从输入 FIFO 取按键字符
 *
 * @details 最多循环 len 次，每轮先检查 FIFO 是否为空：为空且 sleep 为真时
 *          重新初始化 in_done 并等待完成量（阻塞到有按键为止），为空且
 *          sleep 为假则立即结束，否则从 FIFO 取一个字节写到 dest[i]。
 *
 * @param[in] cdev 字符设备，其 private 字段指向终端实例
 * @param[out] dest 接收数据的缓冲区
 * @param[in] len dest 的容量（字节）
 * @param[in] off 文件偏移，本实现未使用
 * @param[in] sleep 为真时在无数据时阻塞等待，为假时立即返回
 *
 * @return 实际读到的字节数（可能小于 len）
 *
 * @note 等待完成量返回后没有重新判断 FIFO 是否为空，也没有检查
 *       fifo_dequeue() 的返回值；而 complete_all 会唤醒所有读者，多个读者
 *       竞争少量字符时，可能有读者在取出失败的情况下仍让计数 i 递增。
 *       属代码现状，本批仅登记不改。
 */
static uint32_t video_terminal_emulate_read(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t __unused *off, bool sleep)
{
    uint32_t                       i;
    struct video_terminal_emulate *v = cdev->private;

    if (!v) {
        return 0;
    }

    for (i = 0; i < len; i++) {
        if (fifo_isempty(v->in_fifo)) {
            if (sleep) {
                REINIT_COMPLETION(&v->in_done);
                vmm_completion_wait(&v->in_done);
            } else {
                break;
            }
        }

        fifo_dequeue(v->in_fifo, &dest[i]);
    }

    return i;
}

#define VIDEO_TERMINAL_EMULATE_ERASE_CHAR     '\0'
#define VIDEO_TERMINAL_EMULATE_TABSPACE_COUNT 5

/**
 * @brief 用背景色擦除整个屏幕
 *
 * @details 以像素坐标 (0,0) 为起点、xres_virtual × yres_virtual 为尺寸构造
 *          填充矩形，颜色取 v->bc、ROP 为 ROP_COPY，调用
 *          frame_buffer_fillrect() 填充；freeze 为真时不写显存。
 *
 * @param[in] v 终端实例
 */
static void video_terminal_emulate_blank_display(struct video_terminal_emulate *v)
{
    struct frame_buffer_fillrect rect;

    /* Blank frame buffer */
    rect.dx     = 0;
    rect.dy     = 0;
    rect.width  = v->info->var.xres_virtual;
    rect.height = v->info->var.yres_virtual;
    rect.color  = v->bc;
    rect.rop    = ROP_COPY;

    if (!v->freeze) {
        v->info->fbops->frame_buffer_fillrect(v->info, &rect);
    }
}

/**
 * @brief 把一个单元格的字形绘制到屏幕上
 *
 * @details 坐标约定：单元格 (x, y) 以字符为单位，x 是列、y 是自终端首行算起
 *          的行号（含已滚出屏幕的行）。若 y 不在可见区间
 *          [start_y, start_y + h) 内则直接返回；否则像素坐标为
 *          dx = x * font->width、dy = (y - start_y) * font->height，字形数据
 *          取 font->data + font_img_sz * ch，以 1bpp 深度、单元格自身的前景
 *          色与背景色通过 frame_buffer_imageblit() 输出；freeze 时不写显存。
 *
 * @param[in] v 终端实例
 * @param[in] vcell 待绘制的单元格
 */
static void video_terminal_emulate_cell_draw(struct video_terminal_emulate *v, struct video_terminal_emulate_cell *vcell)
{
    struct frame_buffer_image img;

    if ((vcell->y < v->start_y) || ((v->start_y + v->h) <= vcell->y)) {
        return;
    }

    img.dx          = vcell->x * v->font->width;
    img.dy          = (vcell->y - v->start_y) * v->font->height;
    img.width       = v->font->width;
    img.height      = v->font->height;
    img.fg_color    = vcell->fc;
    img.bg_color    = vcell->bc;
    img.depth       = 1;
    img.data        = v->font->data + v->font_img_sz * vcell->ch;
    img.cmap.start  = 0;
    img.cmap.len    = 0;
    img.cmap.red    = NULL;
    img.cmap.green  = NULL;
    img.cmap.blue   = NULL;
    img.cmap.transp = NULL;

    if (!v->freeze) {
        v->info->fbops->frame_buffer_imageblit(v->info, &img);
    }
}

/**
 * @brief 擦除光标：把备份的像素写回显存
 *
 * @details 光标行不可见（y >= start_y + h）时直接返回；光标画在字符格倒数
 *          第二像素行，因此像素 y 取 (y - start_y + 1) * font->height - 2、
 *          像素 x 取 x * font->width，按
 *          (py * xres_virtual + px) * bits_per_pixel / 8 换算为字节偏移，再用
 *          fb_memcpy_tofb() 把 cursor_bkp 中的原始像素写回；freeze 时不写。
 *
 * @param[in] v 终端实例
 */
static void video_terminal_emulate_cursor_erase(struct video_terminal_emulate *v)
{
    uint8_t *fbdst;
    uint32_t dx, dy, fboffset;

    if ((v->start_y + v->h) <= v->y) {
        return;
    }

    dx       = v->x * v->font->width;
    dy       = (v->y - v->start_y + 1) * v->font->height - 2;
    fboffset = ((dy * v->info->var.xres_virtual) + dx) * v->info->var.bits_per_pixel;
    fboffset = fboffset / 8;
    fbdst    = (uint8_t *)v->info->screen_base + fboffset;

    if (!v->freeze) {
        fb_memcpy_tofb(fbdst, v->cursor_bkp, v->cursor_bkp_size);
    }
}

/**
 * @brief 绘制光标：先备份像素再用前景色画下划线
 *
 * @details 光标行不可见时直接返回；光标位于字符格倒数第二像素行，像素坐标
 *          为 dx = x * font->width、dy = (y - start_y + 1) * font->height - 2。
 *          先用 fb_memcpy_fromfb() 把该行 font->width × 1 像素的原始内容备份到
 *          cursor_bkp（供 cursor_erase 还原），再以 v->fc 为颜色、ROP_COPY
 *          填充一条 1 像素高的矩形；freeze 时备份与绘制都不做。
 *
 * @param[in] v 终端实例
 */
static void video_terminal_emulate_cursor_draw(struct video_terminal_emulate *v)
{
    uint8_t                     *fbsrc;
    uint32_t                     fboffset;
    struct frame_buffer_fillrect rect;

    if ((v->start_y + v->h) <= v->y) {
        return;
    }

    rect.dx     = v->x * v->font->width;
    rect.dy     = (v->y - v->start_y + 1) * v->font->height - 2;
    rect.width  = v->font->width;
    rect.height = 1;
    rect.color  = v->fc;
    rect.rop    = ROP_COPY;

    fboffset    = ((rect.dy * v->info->var.xres_virtual) + rect.dx) * v->info->var.bits_per_pixel;
    fboffset    = fboffset / 8;
    fbsrc       = (uint8_t *)v->info->screen_base + fboffset;

    if (!v->freeze) {
        fb_memcpy_fromfb(v->cursor_bkp, fbsrc, v->cursor_bkp_size);
        v->info->fbops->frame_buffer_fillrect(v->info, &rect);
    }
}

/**
 * @brief 从光标处向下清屏
 *
 * @details 光标行不可见时直接返回；否则用背景色填充矩形：起点为
 *          (x * font->width, (y - start_y) * font->height)，宽为
 *          (w - x) * font->width、高为 (h - y + start_y) * font->height，
 *          随后重画光标；最后遍历环形单元格数组，把列、行都不小于光标位置的
 *          单元格字符置为 VIDEO_TERMINAL_EMULATE_ERASE_CHAR（'\0'），使后续
 *          整屏重绘时这些位置为空。
 *
 * @param[in,out] v 终端实例
 */
static void video_terminal_emulate_cursor_clear_down(struct video_terminal_emulate *v)
{
    uint32_t                     pos, c;
    struct frame_buffer_fillrect rect;

    if ((v->start_y + v->h) <= v->y) {
        return;
    }

    rect.dx     = v->x * v->font->width;
    rect.dy     = (v->y - v->start_y) * v->font->height;
    rect.width  = (v->w - v->x) * v->font->width;
    rect.height = (v->h - v->y + v->start_y) * v->font->height;
    rect.color  = v->bc;
    rect.rop    = ROP_COPY;

    if (!v->freeze) {
        v->info->fbops->frame_buffer_fillrect(v->info, &rect);
    }

    video_terminal_emulate_cursor_draw(v);

    pos = v->cell_head;

    for (c = 0; c < v->cell_count; c++) {
        if ((v->x <= v->cell[pos].x) && (v->y <= v->cell[pos].y)) {
            v->cell[pos].ch = VIDEO_TERMINAL_EMULATE_ERASE_CHAR;
        }

        pos++;

        if (pos == v->cell_len) {
            pos = 0;
        }
    }
}

/**
 * @brief 屏幕内容向上滚动指定行数
 *
 * @details lines 为 0 时直接返回。先把源区域 (0, lines * font->height) 起的
 *          (w - lines) × (h - lines) 个字符拷贝到 (0,0)（frame_buffer_copyarea），
 *          再用背景色填充底部 lines 行，并将 start_y 增加 lines（可见窗口整体
 *          下移）；随后遍历环形单元格数组，把滚动之后仍可见
 *          （y >= start_y + h - lines）的单元格重画一遍。注意 lines 既作为
 *          行数，也隐含要求不大于屏幕列数 w。
 *
 * @param[in,out] v 终端实例
 * @param[in] lines 要滚动的字符行数
 */
static void video_terminal_emulate_scroll_down(struct video_terminal_emulate *v, uint32_t lines)
{
    uint32_t                     c, pos;
    struct frame_buffer_copyarea reg;
    struct frame_buffer_fillrect rect;

    if (!lines) {
        return;
    }

    reg.dx     = 0;
    reg.dy     = 0;
    reg.width  = (v->w - lines) * v->font->width;
    reg.height = (v->h - lines) * v->font->height;
    reg.sx     = 0;
    reg.sy     = lines * v->font->height;

    if (!v->freeze) {
        v->info->fbops->frame_buffer_copyarea(v->info, &reg);
    }

    rect.dx     = 0;
    rect.dy     = (v->h - lines) * v->font->height;
    rect.width  = v->w * v->font->width;
    rect.height = lines * v->font->height;
    rect.color  = v->bc;
    rect.rop    = ROP_COPY;

    if (!v->freeze) {
        v->info->fbops->frame_buffer_fillrect(v->info, &rect);
    }

    v->start_y += lines;

    pos = v->cell_head;

    for (c = 0; c < v->cell_count; c++) {
        if ((v->start_y + v->h - lines) <= v->cell[pos].y) {
            video_terminal_emulate_cell_draw(v, &v->cell[pos]);
        }

        pos++;

        if (pos == v->cell_len) {
            pos = 0;
        }
    }
}

/**
 * @brief 整屏重绘：擦除后重画所有单元格与光标
 *
 * @details 先用背景色擦屏，再按环形缓冲顺序（从 cell_head 起共 cell_count 个）
 *          逐个调用 video_terminal_emulate_cell_draw() 重画，最后绘制光标；
 *          用于帧缓冲被归还后恢复画面。
 *
 * @param[in] v 终端实例
 */
static void video_terminal_emulate_redraw_display(struct video_terminal_emulate *v)
{
    uint32_t c, pos;

    /* Blank frame buffer */
    video_terminal_emulate_blank_display(v);

    /* Redraw all cells */
    pos = v->cell_head;

    for (c = 0; c < v->cell_count; c++) {
        video_terminal_emulate_cell_draw(v, &v->cell[pos]);
        pos++;

        if (pos == v->cell_len) {
            pos = 0;
        }
    }

    /* Draw cursor */
    video_terminal_emulate_cursor_draw(v);
}

/**
 * @brief 输出一个字符并按需推进光标、滚屏
 *
 * @details 先擦除光标，再按字符分派：'\t' 前进
 *          VIDEO_TERMINAL_EMULATE_TABSPACE_COUNT（5）列，到达行尾则换行并在
 *          触底时滚屏；'\b' 列减一（不跨行）；'\r' 归零列；'\n' 行加一并在
 *          触底时滚屏；其余字符先检查环形单元格缓冲是否已满（尾追头且计数
 *          等于容量），满则丢弃最旧的一个单元格，然后写入 ch 与当前
 *          (x, y)、前景/背景色并立即绘制，尾指针、计数与列坐标前移，列满
 *          则归零换行、触底滚屏。最后重画光标。
 *
 * @param[in,out] v 终端实例
 * @param[in] ch 待输出的字符
 *
 * @return 恒为 VMM_OK
 */
static int video_terminal_emulate_putchar(struct video_terminal_emulate *v, uint8_t ch)
{
    uint32_t i;

    /* Erase cursor */
    video_terminal_emulate_cursor_erase(v);

    switch (ch) {
        case '\t':

            /* Update location */
            for (i = 0; i < VIDEO_TERMINAL_EMULATE_TABSPACE_COUNT; i++) {
                if (v->x == v->w) {
                    break;
                }

                v->x++;
            }

            if (v->x == v->w) {
                v->x = 0;
                v->y++;

                if (v->y == (v->start_y + v->h)) {
                    video_terminal_emulate_scroll_down(v, 1);
                }
            }

            break;

        case '\b':

            /* Update location */
            if (v->x) {
                v->x--;
            }

            break;

        case '\r':
            /* Update location */
            v->x = 0;

            break;

        case '\n':
            /* Update location */
            v->y++;

            if (v->y == (v->start_y + v->h)) {
                video_terminal_emulate_scroll_down(v, 1);
            }

            break;

        default:

            /* Pop cell if full */
            if ((v->cell_tail == v->cell_head) && (v->cell_count == v->cell_len)) {
                v->cell_head++;

                if (v->cell_head == v->cell_len) {
                    v->cell_head = 0;
                }

                v->cell_count--;
            }

            /* Save character to cell */
            v->cell[v->cell_tail].ch = ch;
            v->cell[v->cell_tail].x  = v->x;
            v->cell[v->cell_tail].y  = v->y;
            v->cell[v->cell_tail].fc = v->fc;
            v->cell[v->cell_tail].bc = v->bc;

            /* Draw cell */
            video_terminal_emulate_cell_draw(v, &v->cell[v->cell_tail]);

            /* Next cell */
            v->cell_tail++;

            if (v->cell_tail == v->cell_len) {
                v->cell_tail = 0;
            }

            v->cell_count++;

            /* Update location */
            v->x++;

            if (v->x == v->w) {
                v->x = 0;
                v->y++;

                if (v->y == (v->start_y + v->h)) {
                    video_terminal_emulate_scroll_down(v, 1);
                }
            }

            break;
    };

    /* Draw cursor */
    video_terminal_emulate_cursor_draw(v);

    return VMM_OK;
}

/**
 * @brief 开始收集一个转义序列
 *
 * @details 收到 ESC 后置 esc_cmd_active 为真，清零命令字符计数与属性参数
 *          计数，并把第一个属性参数初始化为 0。
 *
 * @param[in,out] v 终端实例
 *
 * @return 恒为 VMM_OK
 */
static int video_terminal_emulate_startesc(struct video_terminal_emulate *v)
{
    v->esc_cmd_active   = TRUE;
    v->esc_cmd_count    = 0;
    v->esc_attrib_count = 0;
    v->esc_attrib[0]    = 0;
    return VMM_OK;
}

/**
 * @brief 收集并解释 ESC 之后的命令字符
 *
 * @details 先把 ch 追加到 esc_cmd[]（超过 VIDEO_TERMINAL_EMULATE_ESCMD_SIZE
 *          则放弃本次序列），再按第一个字符分派：'c' 复位前景/背景色（源码
 *          标注 FIXME，仅部分实现）；'r'/'D'/'M'/'E' 尚未实现，直接结束序列；
 *          '7'/'8' 保存与恢复光标位置及颜色；'[' 进入 CSI 解析——数字字符累积
 *          到 esc_attrib[] 作为参数、';' 分隔下一个参数，终结字符支持
 *          'D'/'C'/'B'/'A' 移动光标、'm' 设置显示属性（0 复位、7 反显、
 *          30~37 前景色、40~47 背景色、49 恢复默认背景）、'c' 回送终端类型
 *          "\e[?1;0c"、'n' 回送状态或光标位置、's'/'u' 保存与恢复光标位置、
 *          'H'/'f' 定位光标、'J' 向下清屏。无法识别的命令统一走 unhandled 结束
 *          序列。无论走哪条分支，处理完都把 esc_cmd_active 置回 FALSE。
 *
 * @param[in,out] v 终端实例
 * @param[in] ch 本次收到的命令字符
 *
 * @return 恒为 VMM_OK
 *
 * @note 'm' 分支的「反显」（属性 7）分支把循环变量 tmp 当作交换临时变量
 *       使用，循环推进时 tmp++ 会用颜色值覆盖循环下标，导致后续属性被跳过
 *       或循环提前结束。属代码现状，本批仅登记不改。
 *
 * @note CSI 'B'（Move Down）分支的循环条件只判断是否已到屏幕底部、完全忽略
 *       参数 tmp，并且退出条件使 v->y 落到 start_y + h，即光标停在可见区
 *       之外的一行。属代码现状，本批仅登记不改。
 */
static int video_terminal_emulate_putesc(struct video_terminal_emulate *v, uint8_t ch)
{
    uint32_t tmp;
    char     str[16];

    if (v->esc_cmd_count < VIDEO_TERMINAL_EMULATE_ESCMD_SIZE) {
        v->esc_cmd[v->esc_cmd_count] = ch;
        v->esc_cmd_count++;
    } else {
        v->esc_cmd_active = FALSE;
        return VMM_OK;
    }

    switch (v->esc_cmd[0]) {
        case 'c': /* Reset */
            /* FIXME */
            v->fc             = VIDEO_TERMINAL_EMULATE_DEFAULT_FC;
            v->bc             = VIDEO_TERMINAL_EMULATE_DEFAULT_BC;
            v->esc_cmd_active = FALSE;
            break;

        case 'r': /* Enable Scrolling */
        case 'D': /* Scroll Down one line or linefeed */
        case 'M': /* Scroll Up one line or reverse-linefeed */
            /* FIXME */
            v->esc_cmd_active = FALSE;
            break;

        case 'E': /* Newline */
            /* FIXME */
            v->esc_cmd_active = FALSE;
            break;

        case '7': /* Save Cursor Position and Attrs */
            v->saved_x        = v->x;
            v->saved_y        = v->y;
            v->saved_fc       = v->fc;
            v->saved_bc       = v->bc;
            v->esc_cmd_active = FALSE;
            break;

        case '8': /* Restore Cursor Position and Attrs */
            v->x              = v->saved_x;
            v->y              = v->saved_y;
            v->fc             = v->saved_fc;
            v->bc             = v->saved_bc;
            v->esc_cmd_active = FALSE;
            break;

        case '[': /* CSI codes */
            if (v->esc_cmd_count == 1) {
                break;
            }

            switch (v->esc_cmd[v->esc_cmd_count - 1]) {
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7':
                case '8':
                case '9':
                    v->esc_attrib[v->esc_attrib_count] *= 10;
                    v->esc_attrib[v->esc_attrib_count] += (v->esc_cmd[v->esc_cmd_count - 1] - '0');
                    break;

                case ';':
                    v->esc_attrib_count++;
                    v->esc_attrib[v->esc_attrib_count] = 0;
                    break;

                case 'D': /* Move Left */
                    tmp = v->esc_attrib[0];
                    tmp = (tmp) ? tmp : 1;

                    video_terminal_emulate_cursor_erase(v);

                    while (v->x && tmp) {
                        v->x--;
                        tmp--;
                    }

                    v->esc_cmd_active = FALSE;

                    video_terminal_emulate_cursor_draw(v);
                    break;

                case 'C': /* Move Right */
                    tmp = v->esc_attrib[0];
                    tmp = (tmp) ? tmp : 1;

                    video_terminal_emulate_cursor_erase(v);

                    while (tmp) {
                        v->x++;

                        if (v->x == v->w) {
                            v->x = 0;
                            v->y++;

                            if (v->y == (v->start_y + v->h)) {
                                video_terminal_emulate_scroll_down(v, 1);
                            }
                        }

                        tmp--;
                    }

                    v->esc_cmd_active = FALSE;

                    video_terminal_emulate_cursor_draw(v);
                    break;

                case 'B': /* Move Down */
                    tmp = v->esc_attrib[0];
                    tmp = (tmp) ? tmp : 1;

                    video_terminal_emulate_cursor_erase(v);

                    while ((v->y - v->start_y) < v->h) {
                        v->y++;
                        tmp--;
                    }

                    v->esc_cmd_active = FALSE;

                    video_terminal_emulate_cursor_draw(v);
                    break;

                case 'A': /* Move Up */
                    tmp = v->esc_attrib[0];
                    tmp = (tmp) ? tmp : 1;

                    video_terminal_emulate_cursor_erase(v);

                    while ((v->y - v->start_y) && tmp) {
                        v->y--;
                        tmp--;
                    }

                    v->esc_cmd_active = FALSE;

                    video_terminal_emulate_cursor_draw(v);
                    break;

                case 'm':           /* Set Display Attributes */
                    for (tmp = 0; tmp <= v->esc_attrib_count; tmp++) {
                        switch (v->esc_attrib[tmp]) {
                            case 0: /* Reset all attribs */
                                v->fc = VIDEO_TERMINAL_EMULATE_DEFAULT_FC;
                                v->bc = VIDEO_TERMINAL_EMULATE_DEFAULT_BC;
                                break;

                            case 1: /* Bold or Bright */
                            case 2: /* Dim */
                            case 4: /* Underscore */
                            case 5: /* Blink */
                                break;

                            case 7: /* Reverse */
                                tmp   = v->fc;
                                v->fc = v->bc;
                                v->bc = tmp;
                                break;

                            case 30: /* Set FG color */
                            case 31:
                            case 32:
                            case 33:
                            case 34:
                            case 35:
                            case 36:
                            case 37:
                                v->fc = (v->esc_attrib[tmp] - 30);
                                break;

                            case 40: /* Set BG color */
                            case 41:
                            case 42:
                            case 43:
                            case 44:
                            case 45:
                            case 46:
                            case 47:
                                v->bc = (v->esc_attrib[tmp] - 40);
                                break;

                            case 49:
                                v->bc = VIDEO_TERMINAL_EMULATE_DEFAULT_BC;
                                break;
                            default:
                                break;
                        };
                    }

                    v->esc_cmd_active = FALSE;
                    break;

                case 'c':                         /* Request Terminal Type */
                    vmm_sprintf(str, "\e[?1;0c"); /* Type VT100 */
                    video_terminal_emulate_add_input(v, str);
                    v->esc_cmd_active = FALSE;
                    break;

                case 'n':
                    switch (v->esc_attrib[0]) {
                        case 5:                        /* Request Terminal Status */
                            vmm_sprintf(str, "\e[0n"); /* status OK */
                            video_terminal_emulate_add_input(v, str);
                            break;

                        case 6: /* Request Cursor Position */
                            vmm_sprintf(str, "\e[%d;%dR", v->y - v->start_y + 1, v->x + 1);
                            video_terminal_emulate_add_input(v, str);
                            break;
                        default:
                            break;
                    };

                    v->esc_cmd_active = FALSE;

                    break;

                case 's': /* Save Cursor Position */
                    v->saved_x        = v->x;
                    v->saved_y        = v->y;
                    v->esc_cmd_active = FALSE;
                    break;

                case 'u': /* Restore Cursor Position */
                    v->x              = v->saved_x;
                    v->y              = v->saved_y;
                    v->esc_cmd_active = FALSE;
                    break;

                case 'H': /* Cursor Home */
                case 'f': /* Force Cursor Position */
                    if (v->esc_attrib_count == 0) {
                        v->y = v->start_y;
                        v->x = 0;
                    } else {
                        v->y = (v->esc_attrib[0] < v->h) ? (v->esc_attrib[0] + v->start_y) : (v->start_y + v->h - 1);
                        v->x = (v->esc_attrib[1] < v->w) ? v->esc_attrib[1] : (v->w - 1);
                    }

                    v->esc_cmd_active = FALSE;
                    break;

                case 'J': /* Clear screen */
                    /* FIXME: */
                    video_terminal_emulate_cursor_clear_down(v);
                    v->esc_cmd_active = FALSE;
                    break;

                default:
                    goto unhandled;
            }

            break;

        default:
            goto unhandled;
    };

    return VMM_OK;

unhandled:
    v->esc_cmd_active = FALSE;

    return VMM_OK;
}

/**
 * @brief 字符设备写回调：把字节流渲染到屏幕
 *
 * @details 逐字节处理：处于转义序列收集态时交给
 *          video_terminal_emulate_putesc()；遇到 '\e' 则调用
 *          video_terminal_emulate_startesc() 进入收集态；其余字符交给
 *          video_terminal_emulate_putchar() 输出。任一步返回非 0 即中止循环。
 *
 * @param[in] cdev 字符设备，其 private 字段指向终端实例
 * @param[in] src 待显示的字节流
 * @param[in] len 字节数
 * @param[in] off 文件偏移，本实现未使用
 * @param[in] sleep 是否可睡眠，本实现未使用（写路径不阻塞）
 *
 * @return 已处理的字节数
 */
static uint32_t video_terminal_emulate_write(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t __unused *off, bool sleep)
{
    int                            rc;
    uint32_t                       i;
    struct video_terminal_emulate *v = cdev->private;

    if (!v) {
        return 0;
    }

    for (i = 0; i < len; i++) {
        if (v->esc_cmd_active) {
            rc = video_terminal_emulate_putesc(v, src[i]);
        } else if (src[i] == '\e') {
            rc = video_terminal_emulate_startesc(v);
        } else {
            rc = video_terminal_emulate_putchar(v, src[i]);
        }

        if (rc) {
            break;
        }
    }

    return i;
}

/**
 * @brief 帧缓冲被抢占时的保存回调
 *
 * @details 由 fb_open() 注册，依次断开输入处理器、用背景色擦除屏幕，最后把
 *          freeze 置为 TRUE（必须放在最后，否则擦屏会被 freeze 拦下）。
 *
 * @param[in] info 被接管的帧缓冲，本函数未使用
 * @param[in] private 对应的终端实例
 */
static void video_terminal_emulate_save(struct frame_buffer_info *info, void *private)
{
    struct video_terminal_emulate *v = private;

    /* Disconnect input handler */
    input_disconnect_handler(&v->hndl);

    /* Erase display */
    video_terminal_emulate_blank_display(v);

    /* Set freeze state (Must be last step) */
    v->freeze = TRUE;
}

/**
 * @brief 帧缓冲归还后的恢复回调
 *
 * @details 先把 freeze 清零（必须放在最前，否则后续绘制不会真正落到显存），
 *          恢复先前保存的 variable screen info；若为真彩色或直接色模式再恢复
 *          颜色表；随后调用 video_terminal_emulate_redraw_display() 整体重绘
 *          单元格与光标，最后重新连接输入处理器。
 *
 * @param[in] info 归还的帧缓冲，本函数未使用
 * @param[in] private 对应的终端实例
 */
static void video_terminal_emulate_restore(struct frame_buffer_info *info, void *private)
{
    struct video_terminal_emulate *v = private;

    /* Clear freeze state (Must be first step) */
    v->freeze                        = FALSE;

    /* Set current variable screen info */
    fb_set_var(v->info, &v->var);

    /* Set current color map (if required) */
    if (v->info->fix.visual == FB_VISUAL_TRUECOLOR || v->info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        fb_set_cmap(&v->cmap, v->info);
    }

    /* Redraw display */
    video_terminal_emulate_redraw_display(v);

    /* Connect input handler */
    input_connect_handler(&v->hndl);
}

/**
 * @brief 创建并初始化一个视频终端仿真实例
 *
 * @details 校验参数后分配实例，注册伪字符设备（read/write 指向本文件的实现），
 *          注册并连接只订阅 EV_KEY 的输入处理器，fb_open() 挂上 save/restore
 *          回调；选择不小于当前分辨率的视频模式并 fb_check_var()/fb_set_var()；
 *          真彩/直接色模式下分配并填充 8 色颜色表；按 font_name 查找字体（为
 *          NULL 时按屏幕尺寸挑选默认字体），计算单个字形位图字节数 font_img_sz；
 *          以字符为单位换算屏幕列数 w、行数 h，光标初始置于 (0,0)、start_y 为 0；
 *          分配容量为 w*h 的环形单元格数组（初始 x/y 置 0xFFFFFFFF 表示空），
 *          按字体高度与位深分配光标像素备份区，初始化 ESC 状态与输入 FIFO，
 *          最后擦屏并画出光标。任一步失败都沿 goto 标签回滚并返回 NULL。
 *
 * @param[in] name 字符设备名（同时作为输入处理器名）
 * @param[in] info 终端要使用的帧缓冲
 * @param[in] font_name 期望使用的字体名，为 NULL 时自动选择默认字体
 *
 * @return 成功返回终端实例指针，失败返回 NULL
 */
struct video_terminal_emulate *video_terminal_emulate_create(const char *name, struct frame_buffer_info *info, const char *font_name)
{
    uint32_t                       c;
    struct video_terminal_emulate *v;

    /* Sanity check */
    if (!name || !info) {
        return NULL;
    }

    /* Allocate new video terminal */
    v = vmm_zalloc(sizeof(*v));

    if (!v) {
        return NULL;
    }

    /* Setup pseudo character device */
    if (strlcpy(v->cdev.name, name, sizeof(v->cdev.name)) >= sizeof(v->cdev.name)) {
        goto free_video_terminal_emulate;
    }

    v->cdev.read    = video_terminal_emulate_read;
    v->cdev.write   = video_terminal_emulate_write;
    v->cdev.private = v;

    if (vmm_char_device_register(&v->cdev)) {
        goto free_video_terminal_emulate;
    }

    /* Setup input handler */
    v->hndl.name = v->cdev.name;
    v->hndl.evbit[0] |= BIT_MASK(EV_KEY);
    v->hndl.event   = video_terminal_emulate_key_event;
    v->hndl.private = v;

    if (input_register_handler(&v->hndl)) {
        goto unreg_char_device;
    }

    /* Connect input handler */
    if (input_connect_handler(&v->hndl)) {
        goto unreg_ihndl;
    }

    /* Open frame buffer*/
    v->info = info;

    if (fb_open(v->info, video_terminal_emulate_save, video_terminal_emulate_restore, v)) {
        goto discon_ihndl;
    }

    /* Find video mode with equal or greater resolution */
    v->mode = fb_find_best_mode(&v->info->var, &v->info->modelist);

    if (!v->mode) {
        goto release_fb;
    }

    /* Convert video mode to variable screen info */
    fb_videomode_to_var(&v->var, v->mode);
    v->var.bits_per_pixel = v->info->var.bits_per_pixel;
    v->var.activate       = FB_ACTIVATE_NOW;

    /* Check and update variable screen info */
    if (fb_check_var(v->info, &v->var)) {
        goto release_fb;
    }

    /* Set current variable screen info */
    if (fb_set_var(v->info, &v->var)) {
        goto release_fb;
    }

    /* Alloc color map (if required) */
    if (v->info->fix.visual == FB_VISUAL_TRUECOLOR || v->info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        if (fb_alloc_cmap(&v->cmap, 8, 0)) {
            goto release_fb;
        }

        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_BLACK]     = 0x0000;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_BLACK]   = 0x0000;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_BLACK]    = 0x0000;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_RED]       = 0xffff;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_RED]     = 0x0000;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_RED]      = 0x0000;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_GREEN]     = 0x0000;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_GREEN]   = 0xffff;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_GREEN]    = 0x0000;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_YELLOW]    = 0xffff;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_YELLOW]  = 0xffff;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_YELLOW]   = 0x0000;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_BLUE]      = 0x0000;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_BLUE]    = 0x0000;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_BLUE]     = 0xffff;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_MAGENTA]   = 0xffff;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_MAGENTA] = 0x0000;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_MAGENTA]  = 0xffff;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_CYAN]      = 0x0000;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_CYAN]    = 0xffff;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_CYAN]     = 0xffff;
        v->cmap.red[VIDEO_TERMINAL_EMULATE_COLOR_WHITE]     = 0xffff;
        v->cmap.green[VIDEO_TERMINAL_EMULATE_COLOR_WHITE]   = 0xffff;
        v->cmap.blue[VIDEO_TERMINAL_EMULATE_COLOR_WHITE]    = 0xffff;
        v->fc                                               = VIDEO_TERMINAL_EMULATE_DEFAULT_FC;
        v->bc                                               = VIDEO_TERMINAL_EMULATE_DEFAULT_BC;
    } else {
        /* Don't require color map for pseudo colors */
        v->fc = 0xFFFFFFFF; /* White foreground color (default) */
        v->bc = 0x00000000; /* Black background color (default) */
    }

    /* Set color map (if required) */
    if (v->info->fix.visual == FB_VISUAL_TRUECOLOR || v->info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        if (fb_set_cmap(&v->cmap, v->info)) {
            goto dealloc_cmap;
        }
    }

    /* Find suitable monochrome fonts */
    if (font_name) {
        v->font = video_terminal_emulate_find_font(font_name);
    } else {
        v->font = video_terminal_emulate_get_default_font(v->info->var.xres_virtual, v->info->var.yres_virtual, 8, 8);
    }

    if (!v->font) {
        goto dealloc_cmap;
    }

    if (v->font->width <= 8) {
        v->font_img_sz = 1;
    } else {
        v->font_img_sz = v->font->width / 8;

        if (v->font->width % 8) {
            v->font_img_sz++;
        }
    }

    v->font_img_sz *= v->font->height;

    /* Setup screen parameters */
    v->w          = udiv32(v->info->var.xres_virtual, v->font->width);
    v->h          = udiv32(v->info->var.yres_virtual, v->font->height);
    v->x          = 0;
    v->y          = 0;
    v->start_y    = 0;
    v->freeze     = FALSE;

    /* Setup screen data */
    v->cell_head  = 0;
    v->cell_tail  = 0;
    v->cell_count = 0;
    v->cell_len   = v->w * v->h;
    v->cell       = vmm_zalloc(v->cell_len * sizeof(struct video_terminal_emulate_cell));

    if (!v->cell) {
        goto dealloc_cmap;
    }

    for (c = 0; c < v->cell_len; c++) {
        v->cell[c].x = 0xFFFFFFFF;
        v->cell[c].y = 0xFFFFFFFF;
    }

    v->cursor_bkp_size = v->font->height * v->info->var.bits_per_pixel;
    v->cursor_bkp_size = v->cursor_bkp_size / 8;
    v->cursor_bkp      = vmm_zalloc(v->cursor_bkp_size);

    if (!v->cursor_bkp) {
        goto free_cells;
    }

    v->esc_cmd_active   = FALSE;
    v->esc_cmd_count    = 0;
    v->esc_attrib_count = 0;
    v->esc_attrib[0]    = 0;

    /* Setup input data */
    v->in_key_flags     = 0;
    v->in_fifo          = fifo_alloc(sizeof(uint8_t), VIDEO_TERMINAL_EMULATE_INBUF_SIZE);

    if (!v->in_fifo) {
        goto free_cursor_bkp;
    }

    INIT_COMPLETION(&v->in_done);

    /* Erase everything */
    video_terminal_emulate_blank_display(v);

    /* Draw cursor */
    video_terminal_emulate_cursor_draw(v);

    return v;

free_cursor_bkp:
    vmm_free(v->cursor_bkp);
free_cells:
    vmm_free(v->cell);
dealloc_cmap:

    if (v->info->fix.visual == FB_VISUAL_TRUECOLOR || v->info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        fb_dealloc_cmap(&v->cmap);
    }

release_fb:
    fb_release(v->info);
discon_ihndl:
    input_disconnect_handler(&v->hndl);
unreg_ihndl:
    input_unregister_handler(&v->hndl);
unreg_char_device:
    vmm_char_device_unregister(&v->cdev);
free_video_terminal_emulate:
    vmm_free(v);
    return NULL;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_create);

/**
 * @brief 销毁视频终端仿真实例
 *
 * @details v 为空时返回 VMM_ERR_FAIL；否则先置 freeze 防止并发绘制，再释放
 *          输入 FIFO、光标备份与单元格数组，真彩/直接色模式下释放颜色表，
 *          随后 fb_release()、断开并注销输入处理器、注销字符设备，最后释放
 *          实例本身；错误码按 fb_release -> 断开 -> 注销处理器 -> 注销设备
 *          的顺序返回第一个非零值。
 *
 * @param[in,out] v 待销毁的终端实例
 *
 * @return VMM_OK 表示全部成功，否则返回首个错误码
 */
int video_terminal_emulate_destroy(struct video_terminal_emulate *v)
{
    int rc, rc1, rc2, rc3;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!v) {
        return VMM_ERR_FAIL;
    }

    /* Set freeze state (for sanity) */
    v->freeze = TRUE;

    /* Free input FIFO and screen data */
    fifo_free(v->in_fifo);
    vmm_free(v->cursor_bkp);
    vmm_free(v->cell);

    /* Dealloc color map (if required) */
    if (v->info->fix.visual == FB_VISUAL_TRUECOLOR || v->info->fix.visual == FB_VISUAL_DIRECTCOLOR) {
        fb_dealloc_cmap(&v->cmap);
    }

    /* Release frame buffer */
    rc  = fb_release(v->info);

    /* Disconnect input handler */
    rc1 = input_disconnect_handler(&v->hndl);

    /* Unregister input handler */
    rc2 = input_unregister_handler(&v->hndl);

    /* Unregister character device */
    rc3 = vmm_char_device_unregister(&v->cdev);

    /* Free video terminal */
    vmm_free(v);

    if (rc) {
        return rc;
    } else if (rc1) {
        return rc1;
    } else if (rc2) {
        return rc2;
    } else if (rc3) {
        return rc3;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(video_terminal_emulate_destroy);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
