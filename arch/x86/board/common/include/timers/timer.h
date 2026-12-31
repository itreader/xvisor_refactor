/**
 * Copyright (c) 2018 Himanshu Chauhan.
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
 * @file timers.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief External Timer interface File
 */

#ifndef _TIMERS_H_
#define _TIMERS_H_

struct x86_system_timer_ops {
    int (*sys_cc_init)(void);
    int (*sys_cs_init)(void);
};

/**
 * @brief 初始化 x86 系统定时器
 *
 * 按编译配置依次尝试初始化 HPET 与 LAPIC 定时器，最先成功的即作为
 * 系统定时器；被选中的定时器驱动会自行调用
 * x86_register_system_timer_ops() 注册其操作函数集。
 *
 * @return 成功返回 VMM_OK；所有可用定时器均初始化失败返回对应错误码
 *         （无配置或全部失败时为 VMM_ERR_FAIL）
 */
int  x86_timer_init(void);

/**
 * @brief 注册系统定时器操作函数集
 *
 * 将时钟芯片与时钟源的初始化回调复制进全局 sys_timer_ops，供后续
 * arch_clock_chip_init() / arch_clocksource_init() 调用。
 *
 * @param ops 定时器驱动提供的操作函数集，其中 sys_cc_init 为时钟芯片
 *            初始化回调，sys_cs_init 为时钟源初始化回调
 */
void x86_register_system_timer_ops(struct x86_system_timer_ops *ops);

#endif
