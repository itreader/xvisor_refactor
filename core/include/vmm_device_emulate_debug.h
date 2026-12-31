/**
 * Copyright (c) 2016 Open Wide
 *               2016 Institut de Recherche Technologique SystemX
 *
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
 * @file vmm_device_emulate_debug.h
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief 设备模拟调试框架接口
 *
 * @details 定义通过设备树 debug 属性配置的模拟设备调试标志，以及查询这些
 *          标志的内联辅助函数。
 */
#ifndef _VMM_DEVICE_EMULATE_DEBUG_H__
#define _VMM_DEVICE_EMULATE_DEBUG_H__

#include <vmm_device_emulate.h>

/**
 * @brief 设备模拟调试标志
 *
 * 这些标志可通过描述 hypervisor 与客户机之间接口的设备树节点中的
 * debug 属性设置。除 VMM_DEVICE_EMULATE_DEBUG_IRQ 外，其余标志均由
 * Xvisor 核心自动处理；VMM_DEVICE_EMULATE_DEBUG_IRQ 由具体模拟器决定
 * 是否支持，模拟器可用它输出更详细的中断调试信息，但并不保证所有
 * 模拟器都实现该标志。
 *
 * 模拟器可以使用 bit[31:16] 传递实现私有的调试信息；bit[15:0] 保留给
 * Xvisor 核心（当前已使用 bit0~bit6）。
 *
 * 示例：
 * @code
 * node {
 *  debug = <0x7>; // PROBE | RESET | REMOVE
 * };
 * @endcode
 */
enum vmm_device_emulate_debug {
    VMM_DEVICE_EMULATE_DEBUG_NONE   = 0,        /**< 不输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_PROBE  = (1 << 0), /**< 探测设备时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_RESET  = (1 << 1), /**< 复位设备时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_SYNC   = (1 << 2), /**< 同步设备状态时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_REMOVE = (1 << 3), /**< 移除设备时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_READ   = (1 << 4), /**< 模拟读操作时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_WRITE  = (1 << 5), /**< 模拟写操作时输出调试信息 */
    VMM_DEVICE_EMULATE_DEBUG_IRQ    = (1 << 6), /**< 模拟中断时输出调试信息（由具体模拟器决定是否实现） */
    /* (1 << 7)  暂未使用 */
    /* (1 << 8)  暂未使用 */
    /* (1 << 9)  暂未使用 */
    /* (1 << 10) 暂未使用 */
    /* (1 << 11) 暂未使用 */
    /* (1 << 12) 暂未使用 */
    /* (1 << 13) 暂未使用 */
    /* (1 << 14) 暂未使用 */
    /* (1 << 15) 暂未使用 */
    /* Xvisor 核心已无更多可用的调试位 */
};

/*
 * 当 CONFIG_DEVICE_EMULATE_DEBUG 使能时，vmm_emulate_device 结构体中会
 * 增加 debug_info 字段保存调试标志。下面的函数是操作该字段的唯一正确
 * 方式，因为在未使能该配置时字段并不存在。
 *
 * 这些函数为内联函数，使用它们的分支可被编译器优化掉，因此在关闭
 * CONFIG_DEVICE_EMULATE_DEBUG 时不会带来额外开销。
 */

/**
 * @brief 获取模拟设备的调试标志
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志位图；未启用 CONFIG_DEVICE_EMULATE_DEBUG 时始终返回 0
 */
static inline uint32_t vmm_device_emulate_get_debug_info(const vmm_emulate_device_t *edev);

#ifdef CONFIG_DEVICE_EMULATE_DEBUG
static inline uint32_t vmm_device_emulate_get_debug_info(const vmm_emulate_device_t *edev)
{
    return edev->debug_info;
}
#else  /* ! CONFIG_DEVICE_EMULATE_DEBUG */
static inline uint32_t vmm_device_emulate_get_debug_info(const vmm_emulate_device_t *edev)
{
    return 0;
}
#endif /* CONFIG_DEVICE_EMULATE_DEBUG */

/**
 * @brief 判断是否启用设备探测调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_PROBE 时返回 true
 */
static inline bool vmm_device_emulate_debug_probe(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_PROBE);
}

/**
 * @brief 判断是否启用设备复位调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_RESET 时返回 true
 */
static inline bool vmm_device_emulate_debug_reset(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_RESET);
}

/**
 * @brief 判断是否启用设备同步调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_SYNC 时返回 true
 */
static inline bool vmm_device_emulate_debug_sync(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_SYNC);
}

/**
 * @brief 判断是否启用设备移除调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_REMOVE 时返回 true
 */
static inline bool vmm_device_emulate_debug_remove(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_REMOVE);
}

/**
 * @brief 判断是否启用设备读操作调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_READ 时返回 true
 */
static inline bool vmm_device_emulate_debug_read(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_READ);
}

/**
 * @brief 判断是否启用设备写操作调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_WRITE 时返回 true
 */
static inline bool vmm_device_emulate_debug_write(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_WRITE);
}

/**
 * @brief 判断是否启用设备中断模拟调试
 *
 * @param edev 模拟设备实例指针
 * @return 调试标志包含 VMM_DEVICE_EMULATE_DEBUG_IRQ 时返回 true
 *
 * @note Xvisor 核心不解释该标志，是否使用由具体模拟器决定。
 */
static inline bool vmm_device_emulate_debug_irq(const vmm_emulate_device_t *edev)
{
    return (vmm_device_emulate_get_debug_info(edev) & VMM_DEVICE_EMULATE_DEBUG_IRQ);
}

#endif /* ! _VMM_DEVICE_EMULATE_DEBUG_H__ */
