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
 * @file fb_console.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief Framebuffer console header file.
 */

#ifndef __FRAMEBUFFER_CONSOLE_H
#define __FRAMEBUFFER_CONSOLE_H

#define CHAR_HEIGHT 16
#define CHAR_WIDTH  8

/**
 * @brief 设置帧缓冲控制台使用的常规字体与粗体字体
 *
 * 分别把非空的字体指针保存到内部全局 font_reg / font_bold，
 * 传 NULL 的项保持原字体不变。
 *
 * @param reg 常规位图字体数据指针（如 ter_i16n_raw），NULL 表示忽略
 * @param bold 粗体位图字体数据指针（如 ter_i16b_raw），NULL 表示忽略
 */
void fb_console_set_font(void *reg, void *bold);

/**
 * @brief 获取帧缓冲默认终端的操作函数集
 *
 * 启用 CONFIG_VT_EMU 时返回帧缓冲 putc/getc/init 操作集 fb_ops；
 * 未启用时该函数为桩实现。
 *
 * @param data 保留参数，当前实现未使用（调用方传 NULL）
 * @return 启用 VT_EMU 时返回 fb_ops 指针；未启用时返回 NULL
 */
struct default_terminal_ops *get_fb_default_terminal_ops(void *data);

#endif /* __FRAMEBUFFER_CONSOLE_H */
