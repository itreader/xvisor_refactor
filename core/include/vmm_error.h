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
 * @file vmm_error.h
 * @author Anup Patel (anup@brainfault.org)
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief VMM 错误码与错误指针辅助接口
 *
 * @details 定义 Xvisor 统一使用的负值错误码、错误号上限，以及把错误码
 *          编码为小整数指针（错误指针）并在指针与错误码之间转换的内联函数。
 */
#ifndef _VMM_ERR_RROR_H__
#define _VMM_ERR_RROR_H__

#include "vmm_types.h"

/** @name 通用错误码
 *
 * 除 VMM_OK 外均为负值，可直接作为函数返回值使用；对应的 POSIX 名称
 * 参见 drivers/include/asm/errno.h。
 * @{
 */
#define VMM_OK                 0   /**< 操作成功 */
#define VMM_ERR_FAIL           -1  /**< 一般性失败 */
#define VMM_ERR_UNKNOWN        -2  /**< 未知错误 */
#define VMM_ERR_NOTAVAIL       -3  /**< 资源或功能当前不可用 */
#define VMM_ERR_ALREADY        -4  /**< 操作已执行或对象已处于目标状态 */
#define VMM_ERR_INVALID        -5  /**< 参数或状态无效 */
#define VMM_ERR_OVERFLOW       -6  /**< 数值溢出 */
#define VMM_ERR_NOMEM          -7  /**< 内存不足 */
#define VMM_ERR_NODEV          -8  /**< 设备不存在 */
#define VMM_ERR_BUSY           -9  /**< 设备或资源忙 */
#define VMM_ERR_EXIST          -10 /**< 对象已存在 */
#define VMM_ERR_TIMEDOUT       -11 /**< 操作超时 */
#define VMM_ERR_ACCESS         -12 /**< 访问被拒绝 */
#define VMM_ERR_NOEXEC         -13 /**< 不可执行（如模块 ELF 格式或架构校验失败） */
#define VMM_ERR_NOENT          -14 /**< 条目不存在 */
#define VMM_ERR_NOSYS          -15 /**< 功能未实现 */
#define VMM_ERR_IO             -16 /**< I/O 错误 */
#define VMM_ERR_TIME           -17 /**< 时间错误（定时器已到期） */
#define VMM_ERR_RANGE          -18 /**< 结果超出范围 */
#define VMM_ERR_ILSEQ          -19 /**< 非法字节序列 */
#define VMM_ERR_OPNOTSUPP      -20 /**< 操作不被支持 */
#define VMM_ERR_NOSPC          -21 /**< 空间不足 */
#define VMM_ERR_NODATA         -22 /**< 无可用数据 */
#define VMM_ERR_FAULT          -23 /**< 地址错误（bad address） */
#define VMM_ERR_NXIO           -24 /**< 设备或地址不存在 */
#define VMM_ERR_PROTONOSUPPORT -25 /**< 协议不被支持 */
#define VMM_ERR_PROBE_DEFER    -26 /**< 驱动探测需要延后重试 */
#define VMM_ERR_SHUTDOWN       -27 /**< 系统或通道已关闭 */
#define VMM_ERR_REMOTEIO       -28 /**< 远程 I/O 错误 */
#define VMM_ERR_INPROGRESS     -29 /**< 操作正在进行 */
#define VMM_ERR_ROFS           -30 /**< 只读文件系统 */
#define VMM_ERR_BADMSG         -31 /**< 不是数据消息 */
#define VMM_ERR_UCLEAN         -32 /**< 结构需要清理（数据损坏） */
#define VMM_ERR_NOTSUPP        -33 /**< 不支持该功能 */
#define VMM_ERR_AGAIN          -34 /**< 资源暂时不可用，可重试 */
#define VMM_ERR_PROTO          -35 /**< 协议错误 */
/** @} */

/** @brief 错误号上限，VMM_IS_ERR_VALUE() 以该值作为错误指针的上界 */
#define VMM_MAX_ERRNO          4095

/** @brief 判断 x 是否为错误指针编码值：x 非零且不大于 VMM_MAX_ERRNO */
#define VMM_IS_ERR_VALUE(x)    ((x) && ((uint64_t)(x) <= (uint64_t)VMM_MAX_ERRNO))

/**
 * @brief 把负值错误码编码为错误指针
 *
 * 当 error 为负且其绝对值小于 VMM_MAX_ERRNO 时，返回以该绝对值为
 * 地址的错误指针；其它情况（含 error 为 0 或正值）返回 NULL。
 *
 * @param error 待编码的错误码，通常为 VMM_ERR_xxx 负值
 * @return 编码后的错误指针；error 不在有效范围时返回 NULL
 */
static inline void *VMM_ERR_RR_PTR(long error)
{
    if (0 < (-error) && (-error) < VMM_MAX_ERRNO) {
        return (void *)(-error);
    }

    return (void *)0;
}

/**
 * @brief 从错误指针还原错误码
 *
 * 返回错误指针所编码的负值错误码；ptr 为 NULL 时返回 VMM_ERR_FAIL。
 * 本函数不校验 ptr 是否落在错误指针的有效范围内。
 *
 * @param ptr 待还原的指针
 * @return ptr 非空时返回 -(long)ptr，否则返回 VMM_ERR_FAIL
 */
static inline long VMM_PTR_ERR(const void *ptr)
{
    return (ptr) ? -((long)ptr) : VMM_ERR_FAIL;
}

/**
 * @brief 判断指针是否为错误指针
 *
 * @param ptr 待检查的指针
 * @return ptr 的数值非零且不大于 VMM_MAX_ERRNO 时返回 1，否则返回 0
 */
static inline long VMM_IS_ERR(const void *ptr)
{
    return VMM_IS_ERR_VALUE((uint64_t)ptr);
}

/**
 * @brief 判断指针是否为空或错误指针
 *
 * @param ptr 待检查的指针
 * @return ptr 为 NULL 或错误指针时返回 1，否则返回 0
 */
static inline long VMM_IS_ERR_OR_NULL(const void *ptr)
{
    return !ptr || VMM_IS_ERR_VALUE((uint64_t)ptr);
}

/**
 * @brief 去掉指针的 const 限定
 *
 * @param ptr 带 const 限定的指针
 * @return 与 ptr 地址相同的非 const 指针
 */
static inline void *VMM_ERR_RR_CAST(const void *ptr)
{
    /* 去掉 const 限定 */
    return (void *)ptr;
}

/**
 * @brief 把返回指针的接口转换为返回错误码的接口
 *
 * ptr 为错误指针时返回其编码的错误码；NULL 不被视为错误，返回 VMM_OK。
 *
 * @param ptr 待检查的指针
 * @return 错误指针对应的负值错误码，或 VMM_OK
 */
static inline int VMM_PTR_RET(const void *ptr)
{
    if (VMM_IS_ERR(ptr)) {
        return VMM_PTR_ERR(ptr);
    } else {
        return 0;
    }
}

#endif
