/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_main.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hypervisor 启动、停止和复位主接口
 *
 * @details 提供 Hypervisor 初始化入口、初始化完成状态查询，以及系统复位/
 *          关机回调的注册与执行接口。
 */
#ifndef _VMM_MAIN_H__
#define _VMM_MAIN_H__

#include <vmm_compiler.h>
#include <vmm_types.h>

/**
 * @brief 永久挂起当前 CPU
 *
 * @details 进入不可退出的空循环，不返回。
 */
void __noreturn vmm_hang(void);

/**
 * @brief 查询 Hypervisor 是否已完成初始化
 *
 * @return 初始化完成返回 TRUE，否则返回 FALSE
 *
 * @details 该标志在系统后初始化工作（system_postinit_work）结束时置位，
 *          SMP 启动流程用它区分引导 CPU 与辅助 CPU。
 */
bool vmm_init_done(void);

/**
 * @brief 初始化 Hypervisor
 *
 * @details 对引导 CPU 执行完整的分阶段初始化（包括各子系统、初始化回调、
 *          工作队列和定时器）；对辅助 CPU 仅执行地址空间、热插拔状态和
 *          定时器等次要 CPU 所需的初始化。函数最终调用 vmm_hang()。
 */
void vmm_init(void);

/**
 * @brief 注册系统复位回调
 *
 * @param callback 复位回调函数；返回 0 表示复位成功，非 0 表示失败
 *
 * @note 仅保存单个回调，后注册者覆盖先前的回调；传入 NULL 表示取消回调。
 */
void vmm_register_system_reset(int (*callback)(void));

/**
 * @brief 执行系统复位
 *
 * @details 先停止调度器和定时器，再调用已注册的复位回调；未注册回调或
 *          回调失败时仅打印错误信息。无论结果如何，函数最后调用
 *          vmm_hang()，不会返回。
 */
void vmm_reset(void);

/**
 * @brief 注册系统关机回调
 *
 * @param callback 关机回调函数；返回 0 表示关机成功，非 0 表示失败
 *
 * @note 仅保存单个回调，后注册者覆盖先前的回调；传入 NULL 表示取消回调。
 */
void vmm_register_system_shutdown(int (*callback)(void));

/**
 * @brief 执行系统关机
 *
 * @details 先停止调度器和定时器，再调用已注册的关机回调；未注册回调或
 *          回调失败时仅打印错误信息。无论结果如何，函数最后调用
 *          vmm_hang()，不会返回。
 */
void vmm_shutdown(void);

#endif
