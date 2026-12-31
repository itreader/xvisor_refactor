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
 * @file vmm_block_request_queue.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用块设备请求队列接口
 *
 * @details 在通用请求队列（vmm_request_queue）之上实现块设备 I/O 的
 *          异步执行：请求被封装为工作项交给专用工作队列线程，由设备
 *          操作集完成实际的读、写、缓存查询和刷新操作。
 */

#ifndef __VMM_BLOCKRQ_H__
#define __VMM_BLOCKRQ_H__

#include <block/vmm_block_device.h>
#include <libs/list.h>
#include <vmm_limits.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>
#include <vmm_workqueue.h>

struct vmm_block_request_queue;
typedef struct vmm_block_request_queue vmm_block_request_queue_t;

/**
 * @brief 块设备请求队列操作集
 *
 * 由块设备实现提供。read/write/flush 在工作队列线程上下文中调用，
 * read_cache/write_cache/abort 在提交或中止请求的调用者上下文中、
 * 持有请求队列自旋锁（关中断）时调用，因此这些回调都不得睡眠。
 */
typedef struct vmm_block_request_queue_t_ops {
    /**
     * @brief 读请求处理回调
     *
     * 参数依次为块设备请求队列、读请求和队列私有数据。返回 0 表示
     * 请求成功，非 0 表示失败；异步模式下返回值被忽略，回调必须稍后
     * 调用 vmm_block_request_queue_async_done() 报告结果。
     */
    int (*read)(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private);
    /**
     * @brief 读请求缓存命中回调
     *
     * 参数依次为块设备请求队列、读请求和队列私有数据。返回 VMM_OK
     * 表示请求已由缓存直接完成，返回 VMM_ERR_NOTAVAIL 表示未命中、
     * 应转由工作队列调用 read，其它返回值表示请求失败。
     */
    int (*read_cache)(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private);
    /**
     * @brief 写请求处理回调
     *
     * 参数依次为块设备请求队列、写请求和队列私有数据。返回 0 表示
     * 请求成功，非 0 表示失败；异步模式下返回值被忽略，回调必须稍后
     * 调用 vmm_block_request_queue_async_done() 报告结果。
     */
    int (*write)(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private);
    /**
     * @brief 写请求缓存命中回调
     *
     * 参数依次为块设备请求队列、写请求和队列私有数据。返回 VMM_OK
     * 表示请求已由缓存直接完成，返回 VMM_ERR_NOTAVAIL 表示未命中、
     * 应转由工作队列调用 write，其它返回值表示请求失败。
     */
    int (*write_cache)(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private);
    /**
     * @brief 请求中止回调
     *
     * 参数依次为块设备请求队列、待中止请求和队列私有数据。在中止流程
     * 停止并摘除对应工作项后调用，返回 0 表示中止成功，非 0 错误码
     * 会返回给中止请求的调用者。
     */
    int (*abort)(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private);
    /**
     * @brief 缓存刷新回调
     *
     * 参数依次为块设备请求队列和队列私有数据。作为通用工作项在工作
     * 队列线程中执行，无返回值。
     */
    void (*flush)(vmm_block_request_queue_t *brq, void *private);
} vmm_block_request_queue_ops_t;

/**
 * @brief 块设备请求队列
 *
 * 在通用请求队列之外维护两组固定数量的工作项（读写一组、通用工作
 * 一组）、待处理链表和专用工作队列；工作项内存来自页池。
 */
struct vmm_block_request_queue {
    char                                 name[VMM_FIELD_NAME_SIZE]; /**< 请求队列名称，同时用作工作队列名称 */
    uint32_t                             max_pending; /**< 读写工作项和通用工作项各自的池大小，同时作为 rq.max_pending */
    bool                                 async_rw;    /**< TRUE 表示读写请求由操作集异步完成，FALSE 表示回调返回即完成 */
    const vmm_block_request_queue_ops_t *ops;         /**< 操作集，创建时必须非 NULL */
    void *private;                                    /**< 私有数据，原样传给操作集回调 */

    uint32_t       wq_page_count;                     /**< 工作项数组占用的页数 */
    virtual_addr_t wq_page_va;                        /**< 工作项数组所在的页池虚拟地址 */
    vmm_spinlock_t wait_queue_lock;                   /**< 保护下面三个工作项链表的自旋锁 */
    double_list_t  wq_rw_free_list;                   /**< 空闲的读写工作项链表 */
    double_list_t  wq_w_free_list;                    /**< 空闲的通用工作项链表 */
    double_list_t  wq_pending_list;                   /**< 已提交、等待执行或正在执行的工作项链表 */

    struct vmm_workqueue *wait_queue;                 /**< 执行工作项的专用工作队列 */

    vmm_request_queue_t rq;                           /**< 内嵌的通用请求队列，回调指向本模块的包装函数 */
};

/**
 * @brief 通过内嵌的通用请求队列获取所属的块设备请求队列
 *
 * @param __rq 通用请求队列指针（必须是某个块设备请求队列的 rq 成员）
 * @return 返回块设备请求队列指针
 */
#define vmm_rq_to_block_request_queue(__rq) container_of(__rq, vmm_block_request_queue_t, rq)

/**
 * @brief 从通用请求队列指针获取块设备请求队列
 *
 * 读取 rq->private（由 INIT_REQUEST_QUEUE 设置为块设备请求队列指针），
 * 不使用 container_of，与 vmm_rq_to_block_request_queue() 的实现方式不同。
 *
 * @param rq 通用请求队列指针
 * @return 返回块设备请求队列指针
 */
static inline vmm_block_request_queue_t *vmm_block_request_queue_from_rq(vmm_request_queue_t *rq)
{
    return (vmm_block_request_queue_t *)rq->private;
}

/**
 * @brief 从块设备请求队列获取通用请求队列指针
 *
 * @param brq 块设备请求队列指针
 * @return 返回内嵌的通用请求队列指针
 */
static inline vmm_request_queue_t *vmm_block_request_queue_to_rq(vmm_block_request_queue_t *brq)
{
    return &brq->rq;
}

/**
 * @brief 通知块设备请求队列异步读写已完成
 *
 * 仅用于 async_rw 为 TRUE 的队列：由 read/write 回调在异步操作结束后
 * 调用，取出请求对应的工作项，恢复请求的 private 字段，并按 error
 * 调用 vmm_block_device_complete_request() 或
 * vmm_block_device_fail_request()。
 *
 * @param brq 块设备请求队列指针
 * @param r 已完成的块设备 I/O 请求指针
 * @param error 0 表示成功，非 0 表示失败
 */
void vmm_block_request_queue_async_done(vmm_block_request_queue_t *brq, vmm_request_t *r, int error);

/**
 * @brief 向块设备请求队列提交一个通用工作项
 *
 * 从通用工作项池取一个空闲项，记录回调与私有数据后交给工作队列线程
 * 执行；工作项执行完毕后自动归还池中。
 *
 * @param brq 块设备请求队列指针
 * @param w_func 工作处理函数，参数为请求队列和 w_private
 * @param w_private 传给工作处理函数的私有数据指针
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_INVALID；空闲工作
 *         项已耗尽返回 VMM_ERR_NOMEM
 */
int vmm_block_request_queue_queue_work(vmm_block_request_queue_t *brq, void (*w_func)(vmm_block_request_queue_t *, void *), void *w_private);

/**
 * @brief 销毁块设备请求队列
 *
 * 先销毁专用工作队列（其中会停止并清理待处理工作项），再释放工作项
 * 页池和请求队列对象。
 *
 * @param brq 块设备请求队列指针
 * @return 成功返回 VMM_OK；brq 为 NULL 返回 VMM_ERR_INVALID；否则返回
 *         工作队列销毁错误码（此时请求队列对象不会被释放）
 */
int vmm_block_request_queue_destroy(vmm_block_request_queue_t *brq);

/**
 * @brief 创建块设备请求队列
 *
 * 分配请求队列对象和可容纳 2 * max_pending 个工作项的页池，初始化两组
 * 空闲链表，创建工作队列，并用本模块的包装函数初始化内嵌的通用请求
 * 队列。
 *
 * @param name 请求队列名称，同时用作工作队列名称；过长时创建失败
 * @param max_pending 读写工作项池和通用工作项池各自的容量，必须非 0
 * @param async_rw TRUE 表示读写请求异步完成，FALSE 表示回调返回即完成
 * @param ops 请求队列操作集，必须非 NULL
 * @param private 私有数据，原样传给操作集回调
 * @return 成功返回请求队列指针；参数非法、内存/页池/工作队列分配失败
 *         或名称过长时返回 NULL
 *
 * @note 内部会创建并启动工作队列线程，通常在进程/线程上下文（例如
 *       调度器孤儿上下文）中调用。
 */
vmm_block_request_queue_t *vmm_block_request_queue_create(
    const char *name, uint32_t max_pending, bool async_rw, const vmm_block_request_queue_ops_t *ops, void *private);

#endif
