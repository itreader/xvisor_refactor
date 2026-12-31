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
 * @file vmm_char_device.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 字符设备框架接口
 *
 * @details 字符设备通过通用设备模型注册到名为 "char" 的设备类中，
 *          并提供可选的 ioctl、read、write 回调供上层访问。
 */

#ifndef __VMM_CHARDEV_H_
#define __VMM_CHARDEV_H_

#include <vmm_device_driver.h>
#include <vmm_limits.h>
#include <vmm_types.h>

/** @brief 字符设备类名称 */
#define VMM_CHARDEV_CLASS_NAME "char"
struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 字符设备
 *
 * 保存设备名称、内嵌的通用设备实例以及字符设备操作回调。
 */
struct vmm_char_device {
    char         name[VMM_FIELD_NAME_SIZE]; /**< 字符设备名称，注册时复制到 dev.name */
    vmm_device_t dev;                       /**< 内嵌的通用设备实例，注册时使用 */
    /**
     * @brief ioctl 控制回调
     *
     * 参数依次为字符设备、命令号和命令参数；返回 VMM_OK 表示成功，
     * 其它值为错误码。回调为 NULL 时控制操作不可用。
     */
    int (*ioctl)(vmm_char_device_t *cdev, int cmd, void *arg);
    /**
     * @brief 读回调
     *
     * 参数依次为字符设备、接收缓冲区、请求字节数、读写偏移指针和
     * 是否允许睡眠；返回实际读取的字节数。回调为 NULL 时读操作不可用。
     */
    uint32_t (*read)(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t *off, bool sleep);
    /**
     * @brief 写回调
     *
     * 参数依次为字符设备、源缓冲区、请求字节数、读写偏移指针和
     * 是否允许睡眠；返回实际写入的字节数。回调为 NULL 时写操作不可用。
     */
    uint32_t (*write)(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t *off, bool sleep);
    void *private; /**< 驱动私有数据 */
};

/**
 * @brief 执行字符设备的 ioctl 控制操作
 *
 * @param cdev 字符设备指针
 * @param cmd 命令号
 * @param arg 命令参数，含义由具体命令决定
 * @return 底层 ioctl 回调的返回值；字符设备为空或未提供 ioctl 回调时
 *         返回 VMM_ERR_FAIL
 */
int vmm_char_device_doioctl(vmm_char_device_t *cdev, int cmd, void *arg);

/**
 * @brief 从字符设备读取数据
 *
 * @param cdev 字符设备指针
 * @param dest 接收数据的缓冲区
 * @param len 请求读取的字节数
 * @param off 读写偏移量指针，具体语义由驱动定义
 * @param block 为 TRUE 时循环读取直到读满 len 字节，否则只调用一次读回调
 * @return 实际读取的字节数；字符设备为空或未提供 read 回调时返回 0
 *
 * @note block 为 TRUE 时，在孤儿上下文中允许读回调睡眠等待数据。
 */
uint32_t vmm_char_device_doread(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t *off, bool block);

/**
 * @brief 向字符设备写入数据
 *
 * @param cdev 字符设备指针
 * @param src 待写入数据的源缓冲区
 * @param len 请求写入的字节数
 * @param off 读写偏移量指针，具体语义由驱动定义
 * @param block 为 TRUE 时循环写入直到写满 len 字节，否则只调用一次写回调
 * @return 实际写入的字节数；字符设备为空或未提供 write 回调时返回 0
 *
 * @note block 为 TRUE 时，在孤儿上下文中允许写回调睡眠等待缓冲区可写。
 */
uint32_t vmm_char_device_dowrite(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t *off, bool block);

/**
 * @brief 注册字符设备
 *
 * @param cdev 要注册的字符设备指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cdev、read 或 write 回调
 *         缺失；VMM_ERR_OVERFLOW 表示设备名过长；其它为设备注册错误码
 */
int vmm_char_device_register(vmm_char_device_t *cdev);

/**
 * @brief 注销字符设备
 *
 * @param cdev 要注销的字符设备指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cdev 为空；其它为设备
 *         注销错误码
 */
int vmm_char_device_unregister(vmm_char_device_t *cdev);

/**
 * @brief 按名称查找字符设备
 *
 * @param name 字符设备名称
 * @return 匹配的字符设备指针；未找到时返回 NULL
 */
vmm_char_device_t *vmm_char_device_find(const char *name);

/**
 * @brief 遍历字符设备
 *
 * @param start 起始字符设备指针，从该设备开始遍历（包含该设备）；
 *              为 NULL 时从头开始
 * @param data 传给回调函数的用户数据
 * @param fn 对每个字符设备调用的回调，参数为字符设备和 data，
 *           返回非 0 时提前结束遍历
 * @return VMM_OK 表示遍历完成；VMM_ERR_INVALID 表示 fn 为空或 start
 *         不属于字符设备类；否则返回提前结束时的回调返回值
 */
int vmm_char_device_iterate(vmm_char_device_t *start, void *data, int (*fn)(vmm_char_device_t *dev, void *data));

/**
 * @brief 获取已注册的字符设备数量
 *
 * @return 字符设备数量
 */
uint32_t vmm_char_device_count(void);

/**
 * @brief 初始化字符设备框架并注册字符设备类
 *
 * @return VMM_OK 表示成功；其它为设备类注册错误码
 */
int vmm_char_device_init(void);

#endif /* __VMM_CHARDEV_H_ */
