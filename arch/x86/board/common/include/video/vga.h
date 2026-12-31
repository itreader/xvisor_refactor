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
 * @file vga.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief Framebuffer console header file.
 */

#ifndef __VGA_H
#define __VGA_H

/**
 * @brief 向 VGA 文本控制台输出一个字符
 *
 * @param c 待输出的 ASCII 字符（含 ESC [ C / ESC [ D 光标移动转义序列
 *          与退格、制表、回车、换行等控制字符）
 *
 * @return 始终返回 0，表示输出流程正常结束
 */
int vga_putc(unsigned char c);

/**
 * @brief 设置后续 VGA 文本输出使用的颜色属性
 *
 * @param forecolor 前景色索引（取低 4 位）
 * @param backcolor 背景色索引（左移 4 位合成属性字节）
 */
void vga_settextcolor(uint8_t forecolor, uint8_t backcolor);

/**
 * @brief 初始化早期 VGA 文本终端（直接引用物理显存，不建映射）
 *
 * @return 始终返回 0，表示初始化完成并把 early_putc 挂接为 vga_putc
 */
int init_early_vga_console(void);

/**
 * @brief 获取 VGA 默认终端操作集
 *
 * @param data 调用方透传的私有数据（未使用）
 *
 * @return 返回全局 vga_ops 操作集指针；启用键盘输入时 getc 有效，
 *         否则 getc 为 NULL
 */
struct default_terminal_ops *get_vga_default_terminal_ops(void *data);

#endif
