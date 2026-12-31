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
 * @file serial.h
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief UART access functions declarations
 */

#ifndef __SERIAL_H
#define __SERIAL_H

/**
 * @brief 根据命令行参数初始化早期串口控制台
 *
 * 以 '@' 为分隔符解析 setup_string：先确认首段匹配串口控制台名称，
 * 再解析后随段的基地址、波特率、时钟，并据此配置早期串口控制台。
 *
 * @param setup_string 命令行传入的串口控制台配置字符串（会被 strtok_r 就地拆分）
 * @return 成功配置一个串口返回 VMM_OK；格式非法或未找到配置返回 VMM_ERR_FAIL
 */
int                          init_early_serial_console(char *setup_string);

/**
 * @brief 获取默认终端（串口）的操作函数集
 *
 * 在设备树 chosen 节点中根据命令行控制台名（serial@0 / serial@1）写入
 * 并读出 console 属性，定位串口节点后按 compatible 匹配对应 UART 驱动，
 * 并把节点 reg 中的基地址填入 uart8250_port。
 *
 * @param data 命令行指定的控制台名称字符串（按 char* 使用）
 * @return 成功返回匹配的 default_terminal_ops 指针；设备树或匹配失败返回 NULL
 */
struct default_terminal_ops *get_serial_default_terminal_ops(void *data);

#endif
