/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file vmm_device_resource.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 设备驱动资源管理接口
 *
 * @details 提供设备资源的分配、添加、查找、移除、销毁接口，以及
 *          随设备自动释放的托管（devm）内存和托管动作接口。
 */

#ifndef __VMM_DEVRES_H_
#define __VMM_DEVRES_H_

#include <vmm_types.h>

struct vmm_device;
typedef struct vmm_device vmm_device_t;

/**
 * @brief 设备资源释放回调
 *
 * 参数为资源所属设备和资源数据区指针；在资源被释放时调用，
 * 用于释放资源自身持有的其它对象。
 */
typedef void (*vmm_device_resource_release_t)(vmm_device_t *dev, void *res);

/**
 * @brief 设备资源匹配回调
 *
 * 参数为资源所属设备、资源数据区指针和调用者提供的匹配数据；
 * 返回非 0 表示匹配成功。
 */
typedef int (*vmm_device_resource_match_t)(vmm_device_t *dev, void *res, void *match_data);

/**
 * @brief 分配设备资源
 *
 * @param release 资源释放回调，记录在资源节点中
 * @param size 资源数据区大小（字节）
 * @return 成功返回已清零的资源数据区指针，失败返回 NULL
 */
void *vmm_device_resource_alloc(vmm_device_resource_release_t release, size_t size);

/**
 * @brief 遍历设备资源并对匹配项调用回调
 *
 * @param dev 设备结构体指针
 * @param release 仅遍历释放回调等于该值的资源
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @param fn 对每个匹配资源调用的函数，参数依次为设备、资源数据区
 *           和 data
 * @param data 传给 fn 的用户数据
 *
 * @note 遍历按资源添加的逆序进行，并在持有设备资源锁（关中断）
 *       期间调用 fn，因此 fn 中不得睡眠
 */
void vmm_device_resource_for_each_resource(
    vmm_device_t *dev, vmm_device_resource_release_t release, vmm_device_resource_match_t match, void *match_data,
    void (*fn)(vmm_device_t *, void *, void *), void *data);

/**
 * @brief 释放独立的设备资源
 *
 * @param res 资源数据区指针，可为 NULL
 *
 * @note 资源必须尚未加入任何设备的资源链表
 */
void vmm_device_resource_free(void *res);

/**
 * @brief 将资源加入设备资源链表
 *
 * @param dev 设备结构体指针
 * @param res 资源数据区指针
 */
void vmm_device_resource_add(vmm_device_t *dev, void *res);

/**
 * @brief 查找匹配的设备资源
 *
 * @param dev 设备结构体指针
 * @param release 释放回调过滤条件
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @return 匹配资源的数据区指针；未找到返回 NULL
 */
void *vmm_device_resource_find(vmm_device_t *dev, vmm_device_resource_release_t release, vmm_device_resource_match_t match, void *match_data);

/**
 * @brief 获取匹配的设备资源，不存在时添加候选资源
 *
 * @param dev 设备结构体指针
 * @param new_res 候选资源数据区指针；若已存在匹配资源则释放该候选
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @return 匹配资源的数据区指针
 */
void *vmm_device_resource_get(vmm_device_t *dev, void *new_res, vmm_device_resource_match_t match, void *match_data);

/**
 * @brief 从设备资源链表中移除匹配资源
 *
 * 仅将资源从链表摘除，不调用释放回调也不释放内存。
 *
 * @param dev 设备结构体指针
 * @param release 释放回调过滤条件
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @return 被移除资源的数据区指针；未找到返回 NULL
 */
void *vmm_device_resource_remove(vmm_device_t *dev, vmm_device_resource_release_t release, vmm_device_resource_match_t match, void *match_data);

/**
 * @brief 移除并释放匹配的设备资源
 *
 * 不调用资源的释放回调。
 *
 * @param dev 设备结构体指针
 * @param release 释放回调过滤条件
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @return 成功返回 VMM_OK；未找到匹配资源返回 VMM_ERR_NOENT
 */
int vmm_device_resource_destroy(vmm_device_t *dev, vmm_device_resource_release_t release, vmm_device_resource_match_t match, void *match_data);

/**
 * @brief 释放设备的指定资源
 *
 * 先移除匹配资源，再调用其释放回调并释放资源内存。
 *
 * @param dev 设备结构体指针
 * @param release 释放回调过滤条件
 * @param match 匹配回调，为 NULL 表示不进行额外筛选
 * @param match_data 传给 match 的匹配数据
 * @return 成功返回 VMM_OK；未找到匹配资源返回 VMM_ERR_NOENT
 */
int vmm_device_resource_release(vmm_device_t *dev, vmm_device_resource_release_t release, vmm_device_resource_match_t match, void *match_data);

/**
 * @brief 释放设备的所有资源
 *
 * @param dev 设备结构体指针
 * @return 成功返回 VMM_OK；设备资源链表未初始化返回 VMM_ERR_NODEV
 *
 * @note 当前实现中 release_nodes() 遍历的是空链表，实际不会释放
 *       任何设备资源
 */
int vmm_device_resource_release_all(vmm_device_t *dev);

/**
 * @brief 分配设备托管内存
 *
 * @param dev 设备结构体指针
 * @param size 请求的字节数
 * @return 成功返回内存指针，失败返回 NULL；内存随设备资源一并释放
 */
void *vmm_devm_malloc(vmm_device_t *dev, size_t size);

/**
 * @brief 分配并清零设备托管内存
 *
 * @param dev 设备结构体指针
 * @param size 请求的字节数
 * @return 成功返回已清零的内存指针，失败返回 NULL
 */
void *vmm_devm_zalloc(vmm_device_t *dev, size_t size);

/**
 * @brief 分配设备托管的数组内存
 *
 * @param dev 设备结构体指针
 * @param n 元素个数
 * @param size 每个元素的字节数
 * @return 成功返回内存指针，失败或 n * size 溢出时返回 NULL
 */
void *vmm_devm_malloc_array(vmm_device_t *dev, size_t n, size_t size);

/**
 * @brief 分配并清零设备托管的数组内存
 *
 * @param dev 设备结构体指针
 * @param n 元素个数
 * @param size 每个元素的字节数
 * @return 成功返回已清零的内存指针，失败返回 NULL
 */
void *vmm_devm_calloc(vmm_device_t *dev, size_t n, size_t size);

/**
 * @brief 复制字符串并交由设备托管
 *
 * @param dev 设备结构体指针
 * @param s 待复制的字符串
 * @return 成功返回新字符串指针；s 为 NULL 或分配失败返回 NULL
 */
char *vmm_devm_strdup(vmm_device_t *dev, const char *s);

/**
 * @brief 释放设备托管内存
 *
 * @param dev 设备结构体指针
 * @param p 由 vmm_devm_malloc 等接口返回的指针
 *
 * @note 找不到对应资源时触发 WARN_ON
 */
void vmm_devm_free(vmm_device_t *dev, void *p);

/**
 * @brief 注册设备托管动作
 *
 * 动作在设备资源释放时以 data 为参数被调用。
 *
 * @param dev 设备结构体指针
 * @param action 释放时调用的动作函数
 * @param data 传给动作函数的数据
 * @return 成功返回 VMM_OK；分配动作资源失败返回 VMM_ERR_NOMEM
 */
int vmm_devm_add_action(vmm_device_t *dev, void (*action)(void *), void *data);

/**
 * @brief 注销设备托管动作
 *
 * @param dev 设备结构体指针
 * @param action 动作函数
 * @param data 动作数据
 *
 * @note 找不到匹配的动作时触发 WARN_ON
 */
void vmm_devm_remove_action(vmm_device_t *dev, void (*action)(void *), void *data);

#endif /* __VMM_DEVRES_H_ */
