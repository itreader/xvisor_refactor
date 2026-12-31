/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file fbnotify.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief frame buffer notification APIs
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/video/fb_notify.c
 *
 *  Copyright (C) 2006 Antonino Daplas <adaplas@pol.net>
 *
 *  2001 - Documented with DocBook
 *  - Brad Douglas <brad@neruo.com>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/frame_buffer.h>
#include <vmm_error.h>
#include <vmm_modules.h>

static BLOCKING_NOTIFIER_CHAIN(fb_notifier_list);

/**
 * @brief 向帧缓冲事件通知链注册一个客户端
 *
 * @details 将调用者提供的通知块挂接到模块内的阻塞式通知链
 *          @c fb_notifier_list 上，此后帧缓冲事件发生时该客户端会被回调。
 *          注册必须成功，否则不应对通知块做任何后续注销操作。
 *
 * @param[in] nb 待注册的通知块，由调用者持有并保证生命周期
 *
 * @return @c VMM_OK 表示注册成功，其余负值为 VMM 错误码
 */
int fb_register_client(vmm_notifier_block_t *nb)
{
    return vmm_blocking_notifier_register(&fb_notifier_list, nb);
}

VMM_ERR_XPORT_SYMBOL(fb_register_client);

/**
 * @brief 从帧缓冲事件通知链注销一个客户端
 *
 * @details 将先前通过 @c fb_register_client 注册的通知块从
 *          @c fb_notifier_list 中移除，注销后不再收到帧缓冲事件回调。
 *
 * @param[in] nb 待注销的通知块，必须与注册时传入的是同一个对象
 *
 * @return @c VMM_OK 表示注销成功，其余负值为 VMM 错误码
 */
int fb_unregister_client(vmm_notifier_block_t *nb)
{
    return vmm_blocking_notifier_unregister(&fb_notifier_list, nb);
}

VMM_ERR_XPORT_SYMBOL(fb_unregister_client);

/**
 * @brief 向所有已注册客户端广播一个帧缓冲事件
 *
 * @details 以阻塞方式遍历 @c fb_notifier_list，把事件编号 @p val 与
 *          事件数据 @p v 依次传递给每个通知块的回调函数。
 *
 * @param[in] val 事件编号，取值为 @c FB_EVENT_* 系列宏
 * @param[in] v 事件附带的数据指针，具体类型由事件编号决定，可为 NULL
 *
 * @return 通知链最后一个回调的返回值；无客户端时由通知链框架返回
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int fb_notifier_call_chain(uint64_t val, void *v)
{
    return vmm_blocking_notifier_call(&fb_notifier_list, val, v);
}

VMM_ERR_XPORT_SYMBOL(fb_notifier_call_chain);
