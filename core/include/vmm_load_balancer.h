/**
 * Copyright (c) 2013 Jean-Christophe Dubois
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
 * @file vmm_load_balancer.h
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hypervisor 负载均衡器（Load Balancer）接口
 *
 * @details 负载均衡器周期性地调用当前生效算法的 balance 回调，在多个
 *          在线 CPU 之间迁移就绪 VCPU。算法按 rating 评分，评分最高者
 *          被启用。
 */

#ifndef __VMM_LOAD_BALANCER_H__
#define __VMM_LOAD_BALANCER_H__

#include <libs/list.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_types.h>

/**
 * @brief 负载均衡算法接口
 *
 * 描述一个可注册的负载均衡算法及其启动、均衡、停止回调。
 */
struct vmm_load_balancer_algo {
    double_list_t head;                               /**< 算法链表节点（由负载均衡器维护） */
    uint32_t      rating;                             /**< 算法评分，评分越高越优先被启用 */
    char          name[VMM_FIELD_NAME_SIZE];          /**< 算法名称 */
    int (*start)(struct vmm_load_balancer_algo *);    /**< 算法启动回调，algo 为算法自身；返回 0 表示成功 */
    void (*balance)(struct vmm_load_balancer_algo *); /**< 执行一次负载均衡，algo 为算法自身 */
    void (*stop)(struct vmm_load_balancer_algo *);    /**< 算法停止回调，algo 为算法自身 */
    void *private;                                    /**< 算法私有数据 */
};

/**
 * @brief 设置算法的私有数据
 *
 * @param lbalgo 负载均衡算法指针；为 NULL 时不做任何操作
 * @param private 私有数据指针
 */
static inline void vmm_load_balancer_set_algo_private(struct vmm_load_balancer_algo *lbalgo, void *private)
{
    if (lbalgo) {
        lbalgo->private = private;
    }
}

/**
 * @brief 获取算法的私有数据
 *
 * @param lbalgo 负载均衡算法指针
 * @return 算法保存的私有数据；lbalgo 为 NULL 时返回 NULL
 */
static inline void *vmm_load_balancer_get_algo_private(struct vmm_load_balancer_algo *lbalgo)
{
    return (lbalgo) ? lbalgo->private : NULL;
}

/**
 * @brief 获取当前生效的负载均衡算法
 *
 * @return 当前算法指针；尚未启用任何算法时返回 NULL
 *
 * @note 函数内部使用互斥锁，必须从 Orphan（或线程）上下文调用。
 */
struct vmm_load_balancer_algo *vmm_load_balancer_current_algo(void);

/**
 * @brief 注册负载均衡算法
 *
 * @param lbalgo 待注册的算法指针
 * @return 成功返回 VMM_OK；lbalgo 为 NULL 返回 VMM_ERR_FAIL；算法已注册
 *         返回 VMM_ERR_EXIST；其它为启用新算法时 start 回调的错误码
 *
 * @details 注册后重新选择评分最高的算法；若最高评分算法发生变化，先启动
 *          新算法，成功后再停止原算法。
 */
int vmm_load_balancer_register_algo(struct vmm_load_balancer_algo *lbalgo);

/**
 * @brief 注销负载均衡算法
 *
 * @param lbalgo 待注销的算法指针
 * @return 成功返回 VMM_OK；lbalgo 为 NULL 或未提供 balance 回调返回
 *         VMM_ERR_FAIL；算法未注册返回 VMM_ERR_NOTAVAIL；其它为启用
 *         剩余算法时 start 回调的错误码
 *
 * @details 注销后重新选择评分最高的算法；若注销的是当前算法，先调用其
 *          stop 回调。
 */
int vmm_load_balancer_unregister_algo(struct vmm_load_balancer_algo *lbalgo);

/**
 * @brief 初始化负载均衡器
 *
 * @return 成功返回 VMM_OK；线程创建失败返回 VMM_ERR_FAIL；其它为线程
 *         亲和性设置或启动错误码
 *
 * @details 初始化互斥锁、算法链表和完成量，创建负载均衡线程并将其绑定到
 *          当前 CPU。
 */
int vmm_load_balancer_init(void);

#endif /* __VMM_LOADBAL_H__ */
