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
 * @file virtual_screen.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于帧缓冲的虚拟屏幕捕获实现
 */

#ifndef __VSCREEN_H__
#define __VSCREEN_H__

#include <drv/frame_buffer.h>
#include <drv/input.h>
#include <vio/vmm_virtual_display.h>
#include <vio/vmm_virtual_input.h>
#include <vmm_types.h>

#define VSCREEN_IPRIORITY         (INPUT_IPRIORITY + FB_CLASS_IPRIORITY + VMM_VDISPLAY_IPRIORITY + VMM_VINPUT_IPRIORITY + 1)

#define VSCREEN_REFRESH_RATE_MIN  10
#define VSCREEN_REFRESH_RATE_GOOD 25
#define VSCREEN_REFRESH_RATE_MAX  100

/** Generic virtual screen capturing on frame buffer device */
int virtual_screen_bind(
    bool is_hard, uint32_t refresh_rate, uint32_t esc_key_code0, uint32_t esc_key_code1, uint32_t esc_key_code2, struct frame_buffer_info *info,
    struct vmm_virtual_display *vdis, struct vmm_vkeyboard *vkbd, struct vmm_vmouse *vmou);

int virtual_screen_unbind(struct frame_buffer_info *info);

/**
 * @brief 以软件方式绑定虚拟屏幕捕获
 *
 * @param[in] refresh_rate  屏幕刷新率
 * @param[in] esc_key_code0 退出组合键第 1 个键码
 * @param[in] esc_key_code1 退出组合键第 2 个键码
 * @param[in] esc_key_code2 退出组合键第 3 个键码
 * @param[in] info          帧缓冲信息
 * @param[in] vdis          虚拟显示设备
 * @param[in] vkbd          虚拟键盘
 * @param[in] vmou          虚拟鼠标
 *
 * @return 0 表示成功，否则为 VMM_ERR_xxx
 *
 * @details 以 is_hard = FALSE 调用 virtual_screen_bind，由软件完成画面抓取与刷新。
 */
static inline int virtual_screen_soft_bind(
    uint32_t refresh_rate, uint32_t esc_key_code0, uint32_t esc_key_code1, uint32_t esc_key_code2, struct frame_buffer_info *info,
    struct vmm_virtual_display *vdis, struct vmm_vkeyboard *vkbd, struct vmm_vmouse *vmou)
{
    return virtual_screen_bind(FALSE, refresh_rate, esc_key_code0, esc_key_code1, esc_key_code2, info, vdis, vkbd, vmou);
}

/**
 * @brief 以硬件辅助方式绑定虚拟屏幕捕获
 *
 * @param[in] esc_key_code0 退出组合键第 1 个键码
 * @param[in] esc_key_code1 退出组合键第 2 个键码
 * @param[in] esc_key_code2 退出组合键第 3 个键码
 * @param[in] info          帧缓冲信息
 * @param[in] vdis          虚拟显示设备
 * @param[in] vkbd          虚拟键盘
 * @param[in] vmou          虚拟鼠标
 *
 * @return 0 表示成功，否则为 VMM_ERR_xxx
 *
 * @details 以 is_hard = TRUE 调用 virtual_screen_bind，刷新率固定为
 *          VSCREEN_REFRESH_RATE_MIN。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline int virtual_screen_hard_bind(
    uint32_t esc_key_code0, uint32_t esc_key_code1, uint32_t esc_key_code2, struct frame_buffer_info *info, struct vmm_virtual_display *vdis,
    struct vmm_vkeyboard *vkbd, struct vmm_vmouse *vmou)
{
    return virtual_screen_bind(TRUE, VSCREEN_REFRESH_RATE_MIN, esc_key_code0, esc_key_code1, esc_key_code2, info, vdis, vkbd, vmou);
}

#endif /* __VSCREEN_H__ */
