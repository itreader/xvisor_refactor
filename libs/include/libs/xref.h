/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file xref.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 简单的引用计数封装接口
 */

#ifndef __XREF_H__
#define __XREF_H__

#include <arch_atomic.h>
#include <vmm_types.h>

struct xref {
    atomic_t ref;
};

/**
 * @brief 初始化引用计数为 1
 *
 * @param[out] __x 待初始化的引用计数对象
 *
 * @details 同时起到“创建引用”的作用，因此初始值为 1。
 */

static inline void xref_init(struct xref *__x)
{
    ARCH_ATOMIC_INIT(&__x->ref, 1);
}

/**
 * @brief 读取当前引用计数值
 *
 * @param[in] __x 引用计数对象
 *
 * @return 当前引用计数
 */

static inline long xref_val(struct xref *__x)
{
    return arch_atomic_read(&__x->ref);
}

/**
 * @brief 增加一次引用
 *
 * @param[in,out] __x 引用计数对象
 *
 * @return 增加之后的引用计数
 */

static inline long xref_get(struct xref *__x)
{
    return arch_atomic_add_return(&__x->ref, 1);
}

/**
 * @brief 释放一次引用，计数归零时回调销毁
 *
 * @param[in,out] __x 引用计数对象
 * @param[in]     __r 引用计数减到 0 时调用的释放回调
 *
 * @details 减一后若结果非 0 直接返回；否则调用 __r 释放资源。
 *          因此最后一个引用者负责销毁对象。
 */

static inline void xref_put(struct xref *__x, void (*__r)(struct xref *))
{
    if (arch_atomic_sub_return(&__x->ref, 1)) {
        return;
    }

    __r(__x);
}

#endif
