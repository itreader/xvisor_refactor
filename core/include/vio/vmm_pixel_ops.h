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
 * @file vmm_pixel_ops.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 像素格式转换辅助接口
 *
 * @details 提供把 8 位 R、G、B 分量打包为 8/15/16/24/32 位像素值的内联
 *          函数，供虚拟显示后端在 RGB 与 BGR 两种通道顺序之间转换。
 *
 * The header has been largely adapted from QEMU sources:
 * include/ui/pixel_ops.h
 *
 * The original source is licensed under GPL.
 */

#ifndef __VMM_PIXEL_OPS_H_
#define __VMM_PIXEL_OPS_H_
#include "vmm_types.h"

/**
 * @brief 将 RGB 分量打包为 8 位像素（3-3-2）
 *
 * @details 结果位域为 R[7:5]、G[4:2]、B[1:0]；各分量只保留高位，
 *          低位被丢弃，实现不做范围截断。
 *
 * @param r 8 位红色分量（仅高 3 位有效）
 * @param g 8 位绿色分量（仅高 3 位有效）
 * @param b 8 位蓝色分量（仅高 2 位有效）
 * @return 打包后的 8 位像素值
 */
static inline uint32_t rgb_to_pixel8(uint32_t r, uint32_t g, uint32_t b)
{
    return ((r >> 5) << 5) | ((g >> 5) << 2) | (b >> 6);
}

/**
 * @brief 将 RGB 分量打包为 15 位像素（5-5-5，RGB 顺序）
 *
 * @details 结果位域为 R[14:10]、G[9:5]、B[4:0]。
 *
 * @param r 8 位红色分量（仅高 5 位有效）
 * @param g 8 位绿色分量（仅高 5 位有效）
 * @param b 8 位蓝色分量（仅高 5 位有效）
 * @return 打包后的 15 位像素值，存放在 32 位整数低 15 位
 */
static inline uint32_t rgb_to_pixel15(uint32_t r, uint32_t g, uint32_t b)
{
    return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
}

/**
 * @brief 将 RGB 分量按 BGR 顺序打包为 15 位像素（5-5-5）
 *
 * @details 结果位域为 B[14:10]、G[9:5]、R[4:0]。
 *
 * @param r 8 位红色分量（仅高 5 位有效）
 * @param g 8 位绿色分量（仅高 5 位有效）
 * @param b 8 位蓝色分量（仅高 5 位有效）
 * @return 打包后的 15 位像素值，存放在 32 位整数低 15 位
 */
static inline uint32_t rgb_to_pixel15bgr(uint32_t r, uint32_t g, uint32_t b)
{
    return ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3);
}

/**
 * @brief 将 RGB 分量打包为 16 位像素（5-6-5，RGB 顺序）
 *
 * @details 结果位域为 R[15:11]、G[10:5]、B[4:0]。
 *
 * @param r 8 位红色分量（仅高 5 位有效）
 * @param g 8 位绿色分量（仅高 6 位有效）
 * @param b 8 位蓝色分量（仅高 5 位有效）
 * @return 打包后的 16 位像素值，存放在 32 位整数低 16 位
 */
static inline uint32_t rgb_to_pixel16(uint32_t r, uint32_t g, uint32_t b)
{
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
}

/**
 * @brief 将 RGB 分量按 BGR 顺序打包为 16 位像素（5-6-5）
 *
 * @details 结果位域为 B[15:11]、G[10:5]、R[4:0]。
 *
 * @param r 8 位红色分量（仅高 5 位有效）
 * @param g 8 位绿色分量（仅高 6 位有效）
 * @param b 8 位蓝色分量（仅高 5 位有效）
 * @return 打包后的 16 位像素值，存放在 32 位整数低 16 位
 */
static inline uint32_t rgb_to_pixel16bgr(uint32_t r, uint32_t g, uint32_t b)
{
    return ((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3);
}

/**
 * @brief 将 RGB 分量打包为 24 位像素（RGB 顺序）
 *
 * @details 结果位域为 R[23:16]、G[15:8]、B[7:0]。
 *
 * @param r 8 位红色分量
 * @param g 8 位绿色分量
 * @param b 8 位蓝色分量
 * @return 打包后的 24 位像素值，存放在 32 位整数低 24 位
 */
static inline uint32_t rgb_to_pixel24(uint32_t r, uint32_t g, uint32_t b)
{
    return (r << 16) | (g << 8) | b;
}

/**
 * @brief 将 RGB 分量按 BGR 顺序打包为 24 位像素
 *
 * @details 结果位域为 B[23:16]、G[15:8]、R[7:0]。
 *
 * @param r 8 位红色分量
 * @param g 8 位绿色分量
 * @param b 8 位蓝色分量
 * @return 打包后的 24 位像素值，存放在 32 位整数低 24 位
 */
static inline uint32_t rgb_to_pixel24bgr(uint32_t r, uint32_t g, uint32_t b)
{
    return (b << 16) | (g << 8) | r;
}

/**
 * @brief 将 RGB 分量打包为 32 位像素（RGB 顺序）
 *
 * @details 结果位域为 R[23:16]、G[15:8]、B[7:0]；高 8 位（[31:24]）
 *          为 0，不包含 alpha 通道。
 *
 * @param r 8 位红色分量
 * @param g 8 位绿色分量
 * @param b 8 位蓝色分量
 * @return 打包后的 32 位像素值
 */
static inline uint32_t rgb_to_pixel32(uint32_t r, uint32_t g, uint32_t b)
{
    return (r << 16) | (g << 8) | b;
}

/**
 * @brief 将 RGB 分量按 BGR 顺序打包为 32 位像素
 *
 * @details 结果位域为 B[23:16]、G[15:8]、R[7:0]；高 8 位（[31:24]）
 *          为 0，不包含 alpha 通道。
 *
 * @param r 8 位红色分量
 * @param g 8 位绿色分量
 * @param b 8 位蓝色分量
 * @return 打包后的 32 位像素值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline uint32_t rgb_to_pixel32bgr(uint32_t r, uint32_t g, uint32_t b)
{
    return (b << 16) | (g << 8) | r;
}

#endif /* __VMM_PIXEL_OPS_H_ */
