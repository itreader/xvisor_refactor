/**
 * @file tests/common/basic/libfdt/libfdt_internal.h
 * @brief 中文简要说明
 */
#ifndef _LIBFDT_INTERNAL_H
#define _LIBFDT_INTERNAL_H
/*
 * libfdt - Flat Device Tree manipulation
 * Copyright (C) 2006 David Gibson, IBM Corporation.
 *
 * libfdt is dual licensed: you can use it either under the terms of
 * the GPL, or the BSD license, at your option.
 *
 *  a) This library is free software; you can redistribute it and/or
 *     modify it under the terms of the GNU General Public License as
 *     published by the Free Software Foundation; either version 2 of the
 *     License, or (at your option) any later version.
 *
 *     This library is distributed in the hope that it will be useful,
 *     but WITHOUT ANY WARRANTY; without even the implied warranty of
 *     MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *     GNU General Public License for more details.
 *
 *     You should have received a copy of the GNU General Public
 *     License along with this library; if not, write to the Free
 *     Software Foundation, Inc., 51 Franklin St, Fifth Floor, Boston,
 *     MA 02110-1301 USA
 *
 * Alternatively,
 *
 *  b) Redistribution and use in source and binary forms, with or
 *     without modification, are permitted provided that the following
 *     conditions are met:
 *
 *     1. Redistributions of source code must retain the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer.
 *     2. Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials
 *        provided with the distribution.
 *
 *     THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND
 *     CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
 *     INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 *     MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 *     DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 *     CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 *     SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 *     NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
 *     LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *     HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 *     CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *     OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
 *     EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

/**
 * @file libfdt_internal.h
 * @author David Gibson (david@gibson.dropbear.id.au)
 * @brief libfdt 内部辅助宏与内联访问器
 *
 * @details 仅供 libfdt 自身的 .c 文件包含，不对外发布：提供按标签对齐的
 *          `FDT_ALIGN()`/`FDT_TAGALIGN()`、统一的头部校验宏
 *          `FDT_CHECK_HEADER()`、把偏移换算成真实指针的
 *          `_fdt_offset_ptr()`/`_fdt_offset_ptr_w()` 与预留内存表项访问器
 *          `_fdt_mem_rsv()`/`_fdt_mem_rsv_w()`，并声明 `_fdt_check_node_offset()`
 *          等跨文件使用的私有函数。写入模式使用的幻数由 `FDT_SW_MAGIC` 定义。
 */
#include <libfdt/fdt.h>

/** @name 对齐辅助
 *  @{ */
#define FDT_ALIGN(x, a)   (((x) + (a) - 1) & ~((a) - 1))            /**< 把 `x` 向上对齐到 `a` 的整数倍 */
#define FDT_TAGALIGN(x)   (FDT_ALIGN((x), FDT_TAGSIZE))            /**< 把 `x` 向上对齐到一个 FDT 标签（4 字节） */
/**@}*/

/**
 * @brief 校验设备树头部，失败时直接把错误码返回给调用者
 *
 * @details 展开为一个语句块：调用 `fdt_check_header(fdt)`，返回值非 0 时
 *          立即 `return err`，因此只能用在返回 `int` 错误码的函数中。
 */
#define FDT_CHECK_HEADER(fdt)                                                                                                                        \
    {                                                                                                                                                \
        int err;                                                                                                                                     \
        if ((err = fdt_check_header(fdt)) != 0)                                                                                                      \
            return err;                                                                                                                              \
    }

/** @brief 检查并返回合法的节点偏移 */
int         _fdt_check_node_offset(const void *fdt, int offset);
/** @brief 检查并返回合法的属性偏移 */
int         _fdt_check_prop_offset(const void *fdt, int offset);
/** @brief 在字符串表中查找指定名称 */
const char *_fdt_find_string(const char *strtab, int tabsize, const char *s);
/** @brief 计算节点结束处的偏移 */
int         _fdt_node_end_offset(void *fdt, int nodeoffset);

/**
 * @brief 把设备树内的相对偏移换算为只读指针
 *
 * @details 偏移以结构块（struct block）起始处为 0 点，故基址为
 *          `fdt` 加上头部记录的 `off_dt_struct`。本函数不做任何边界检查，
 *          调用前须由 `_fdt_check_*_offset()` 等校验偏移合法。
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] offset 相对结构块起始处的字节偏移
 * @return 指向该偏移处字节的只读指针
 */
static inline const void *_fdt_offset_ptr(const void *fdt, int offset)
{
    return (const char *)fdt + fdt_off_device_tree_struct(fdt) + offset;
}

/**
 * @brief `_fdt_offset_ptr()` 的可写版本
 *
 * @details 先按只读方式换算地址，再通过 `uintptr_t` 去掉 `const` 限定。
 *
 * @param[in] fdt    设备树blob起始地址
 * @param[in] offset 相对结构块起始处的字节偏移
 * @return 指向该偏移处字节的可写指针
 */
static inline void *_fdt_offset_ptr_w(void *fdt, int offset)
{
    return (void *)(uintptr_t)_fdt_offset_ptr(fdt, offset);
}

/**
 * @brief 按序号取预留内存表项（只读）
 *
 * @details 表基址由头部记录的 `off_mem_rsvmap` 给出，第 `n` 项即基址加
 *          `n` 个 `struct fdt_reserve_entry`；不检查 `n` 是否超出表长。
 *
 * @param[in] fdt 设备树blob起始地址
 * @param[in] n   表项序号（从 0 开始）
 * @return 指向第 `n` 个预留内存表项的只读指针
 */
static inline const struct fdt_reserve_entry *_fdt_mem_rsv(const void *fdt, int n)
{
    const struct fdt_reserve_entry *rsv_table = (const struct fdt_reserve_entry *)((const char *)fdt + fdt_off_mem_rsvmap(fdt));

    return rsv_table + n;
}

/**
 * @brief `_fdt_mem_rsv()` 的可写版本
 *
 * @details 先按只读方式取表项地址，再通过 `uintptr_t` 去掉 `const` 限定。
 *
 * @param[in] fdt 设备树blob起始地址
 * @param[in] n   表项序号（从 0 开始）
 * @return 指向第 `n` 个预留内存表项的可写指针
 */
static inline struct fdt_reserve_entry *_fdt_mem_rsv_w(void *fdt, int n)
{
    return (void *)(uintptr_t)_fdt_mem_rsv(fdt, n);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










#define FDT_SW_MAGIC (~FDT_MAGIC)

#endif /* _LIBFDT_INTERNAL_H */
