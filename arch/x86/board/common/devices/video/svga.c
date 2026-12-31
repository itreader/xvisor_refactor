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
 * @file svga.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief SVGA initialization
 */

#include <brd_default_terminal.h>
#include <drv/input.h>
#include <libs/fifo.h>
#include <libs/video_terminal_emulate.h>
#include <multiboot.h>
#include <video/svga.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_params.h>
#include <vmm_types.h>

extern struct multiboot_info boot_info;
svga_mode_info_t             svga_mode_info;

/**
 * @brief 切换 SVGA 显示模式
 *
 * @details 当前实现未支持模式切换，仅打印提示信息。
 *
 * @param mode 期望切换到的 SVGA 模式编号
 */
void svga_change_mode(uint16_t mode)
{
    vmm_printf("Changing SVGA mode not supported (mode = 0x%X)\n", mode);
}

/**
 * @brief 获取指定 SVGA 模式的信息
 *
 * @details 当前实现忽略参数，始终返回全局的 svga_mode_info。
 *
 * @param mode 期望查询的 SVGA 模式编号
 * @return 指向 svga_mode_info_t 的指针
 */
svga_mode_info_t *svga_mode_get_info(uint16_t mode)
{
    return &svga_mode_info;
}

/**
 * @brief 将物理帧缓冲映射到逻辑地址空间
 *
 * @details 先将 fb_length 向上取整到页大小，再通过
 *          vmm_host_memory_map 以 IO 属性映射物理地址 real_addr。
 *
 * @param real_addr 物理帧缓冲起始地址
 * @param fb_length 需要映射的帧缓冲字节数
 * @return 映射后的虚拟地址；失败时返回 0
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
virtual_addr_t svga_map_fb(physical_addr_t real_addr, virtual_size_t fb_length)
{
    virtual_addr_t fb_base;

    /* Align framebuffer length to page boundaries */
    fb_length = VMM_ROUNDUP2_PAGE_SIZE(fb_length);

    vmm_printf("%s: physical: 0x%lx size: 0x%lx\n", __func__, real_addr, fb_length);
    fb_base = vmm_host_memory_map(real_addr, fb_length, VMM_MEMORY_FLAGS_IO);

    return fb_base;
}
