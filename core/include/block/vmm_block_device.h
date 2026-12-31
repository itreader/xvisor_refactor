/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file vmm_block_device.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 块设备框架接口
 *
 * @details 定义块设备请求、请求队列与块设备对象，并提供请求提交/完成/
 *          失败/中止、缓存刷新、分区（子设备）管理以及按名称查找和遍历
 *          块设备的接口。
 */

#ifndef __VMM_BLOCK_DEVICE_H_
#define __VMM_BLOCK_DEVICE_H_

#include <vmm_device_driver.h>
#include <vmm_limits.h>
#include <vmm_mutex.h>
#include <vmm_notifier.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @name 块设备设备类属性
 * @{
 */
#define VMM_BLOCK_DEVICE_CLASS_NAME      "block" /**< 设备类名称 */
#define VMM_BLOCK_DEVICE_CLASS_IPRIORITY 1       /**< 设备类初始化优先级 */
/** @} */

struct vmm_request;
struct vmm_request_queue;
struct vmm_block_device;
typedef struct vmm_request       vmm_request_t;
typedef struct vmm_request_queue vmm_request_queue_t;
typedef struct vmm_block_device  vmm_block_device_t;

/**
 * @brief 块设备请求类型
 */
enum vmm_request_type {
    VMM_REQUEST_UNKNOWN = 0, /**< 未知请求类型 */
    VMM_REQUEST_READ    = 1, /**< 读请求 */
    VMM_REQUEST_WRITE   = 2  /**< 写请求 */
};

/**
 * @brief 块设备 I/O 请求
 *
 * @details 由块设备使用者在提交前填写类型、LBA、块数、数据缓冲区和
 *          完成/失败回调；block_device 字段由框架在提交时填写。
 */
struct vmm_request {
    double_list_t head;                 /**< 挂入请求队列/积压链表的节点 */

    vmm_block_device_t *block_device;   /**< 所属块设备，由 submit_request() 自动填写，调用者无需设置 */

    enum vmm_request_type type;         /**< 请求类型 */
    uint64_t              lba;          /**< 起始逻辑块地址（以块设备的 block_size 为单位） */
    uint32_t              bcnt;         /**< 请求的块数（以块设备的 block_size 为单位，不是字节数） */
    void                 *data;         /**< 数据缓冲区 */

    void (*completed)(vmm_request_t *); /**< 请求完成回调，参数为请求本身 */
    void (*failed)(vmm_request_t *);    /**< 请求失败回调，参数为请求本身 */
    void *private;                      /**< 调用者私有数据，框架不会修改 */
};

/**
 * @brief 块设备请求队列
 *
 * @details 由块设备实现提供；队列通过 peek_cache 尝试命中缓存，未命中时
 *          通过 make_request 把请求交给底层设备，挂起数达到上限的请求
 *          暂存在 backlog_list 中。
 */
struct vmm_request_queue {
    vmm_spinlock_t lock;        /**< 保护请求队列操作的自旋锁 */

    uint32_t max_pending;       /**< 允许同时挂起的最大请求数 */

    uint32_t pending_count;     /**< 当前挂起（处理中）的请求数 */

    uint32_t backlog_count;     /**< 积压队列中的请求数 */

    double_list_t backlog_list; /**< 挂起数达到上限时暂存请求的链表 */

    /**
     * @brief 尝试由缓存直接完成请求的回调
     *
     * 参数为请求队列与请求；返回 0 表示请求已由缓存成功完成，
     * 返回 VMM_ERR_NOTAVAIL 表示缓存未命中、应改走 make_request，
     * 返回其它错误表示请求失败。
     */
    int (*peek_cache)(vmm_request_queue_t *rq, vmm_request_t *r);

    /**
     * @brief 把请求交给底层设备的回调
     *
     * 参数为请求队列与请求；对每个交给它的请求，必须最终调用
     * vmm_block_device_complete_request() 或
     * vmm_block_device_fail_request()（可以异步完成）。
     */
    int (*make_request)(vmm_request_queue_t *rq, vmm_request_t *r);

    /**
     * @brief 中止已成功提交的请求的回调
     *
     * 参数为请求队列与请求；只对已成功提交的请求调用。
     */
    int (*abort_request)(vmm_request_queue_t *rq, vmm_request_t *r);

    /**
     * @brief 刷新请求队列缓存的回调（可选）
     *
     * 仅当请求队列实现块缓存时需要提供；参数为请求队列。
     */
    int (*flush_cache)(vmm_request_queue_t *rq);

    void *private; /**< 请求队列私有数据 */
};

/**
 * @brief 初始化块设备请求队列
 *
 * @details 初始化队列锁，复位挂起/积压计数与积压链表，并设置各回调；
 *          __flush_request 被写入 flush_cache 字段。
 *
 * @param __rq 请求队列指针
 * @param __max_pending 最大挂起请求数
 * @param __peek_cache 缓存查询回调
 * @param __make_request 请求生成回调
 * @param __abort_request 请求中止回调
 * @param __flush_request 缓存刷新回调
 * @param __private 请求队列私有数据指针
 */
#define INIT_REQUEST_QUEUE(__rq, __max_pending, __peek_cache, __make_request, __abort_request, __flush_request, __private)                           \
    do {                                                                                                                                             \
        INIT_SPIN_LOCK(&(__rq)->lock);                                                                                                               \
        (__rq)->max_pending   = (__max_pending);                                                                                                     \
        (__rq)->pending_count = 0;                                                                                                                   \
        (__rq)->backlog_count = 0;                                                                                                                   \
        INIT_LIST_HEAD(&(__rq)->backlog_list);                                                                                                       \
        (__rq)->peek_cache    = (__peek_cache);                                                                                                      \
        (__rq)->make_request  = (__make_request);                                                                                                    \
        (__rq)->abort_request = (__abort_request);                                                                                                   \
        (__rq)->flush_cache   = (__flush_request);                                                                                                   \
        (__rq)->private       = (__private);                                                                                                         \
    } while (0)

/** @name 块设备访问标志
 * @{
 */
/** @brief 只读设备标志（注册时与 VMM_BLOCK_DEVICE_RW 至少置位一个） */
#define VMM_BLOCK_DEVICE_RDONLY 0x00000001
/** @brief 可读写设备标志（置位后才接受写请求） */
#define VMM_BLOCK_DEVICE_RW     0x00000002

/** @} */

/**
 * @brief 块设备
 *
 * @details 既表示独立块设备，也表示父设备上的分区：分区通过 parent、
 *          start_lba 与 num_blocks 描述自身范围，并复用父设备的请求队列。
 */
struct vmm_block_device {
    double_list_t       head;               /**< 挂入父设备 child_list 的链表节点（分区设备使用） */
    vmm_block_device_t *parent;             /**< 父块设备；分区设备指向其容器设备，根设备为 NULL */

    vmm_mutex_t   child_lock;               /**< 保护 child_count 与 child_list 的互斥锁 */
    uint32_t      child_count;              /**< 已创建的子设备（分区）数量，同时用作新分区命名序号 */
    double_list_t child_list;               /**< 子设备（分区）链表 */

    char         name[VMM_FIELD_NAME_SIZE]; /**< 块设备名称（在块设备类中唯一） */
    char         desc[VMM_FIELD_DESC_SIZE]; /**< 块设备描述字符串 */
    vmm_device_t dev;                       /**< 内嵌的设备模型对象，注册时登记到块设备类 */

    uint32_t flags;                         /**< VMM_BLOCK_DEVICE_RDONLY 或 VMM_BLOCK_DEVICE_RW */
    uint64_t start_lba;                     /**< 起始逻辑块地址（绝对地址，含父设备偏移） */
    uint64_t num_blocks;                    /**< 块数量（以 block_size 为单位） */
    uint32_t block_size;                    /**< 块大小（字节） */

    vmm_request_queue_t *rq;                /**< 请求队列（分区与父设备共用） */

    /* 分区管理模块使用 part_manager_sign 与 part_manager_private；
     * part_manager_sign 对每种分区格式唯一，0 保留表示未知分区格式。
     */
    uint32_t part_manager_sign;    /**< 分区格式标识；0 表示未知格式 */
    void    *part_manager_private; /**< 分区管理模块私有上下文 */
};

/** @brief 块设备注册通知事件 */
#define VMM_BLOCK_DEVICE_EVENT_REGISTER   0x01
/** @brief 块设备注销通知事件 */
#define VMM_BLOCK_DEVICE_EVENT_UNREGISTER 0x02

/**
 * @brief 块设备事件
 *
 * 作为块设备注册/注销通知的负载数据传递。
 */
struct vmm_block_device_event {
    vmm_block_device_t *block_device; /**< 事件关联的块设备 */
    void               *data;         /**< 事件附加数据（注册/注销事件当前均置为 NULL） */
};

/**
 * @brief 注册块设备客户端
 *
 * @param nb 通知器块指针
 * @return 注册成功返回 VMM_OK，否则返回错误码
 */
int vmm_block_device_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销块设备客户端
 *
 * @param nb 通知器块指针
 * @return 注销成功返回 VMM_OK，否则返回错误码
 */
int vmm_block_device_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 获取块设备总大小
 *
 * @param block_device 块设备指针
 * @return 总字节数（num_blocks * block_size）；block_device 为 NULL 时返回 0
 */
static inline uint64_t vmm_block_device_total_size(vmm_block_device_t *block_device)
{
    return (block_device) ? block_device->num_blocks * block_device->block_size : 0;
}

/**
 * @brief 完成块设备 I/O 请求
 *
 * @details 清除请求的 block_device 字段并调用 completed 回调，然后在
 *          队列锁内递减挂起计数，并从积压队列取出下一个请求继续提交。
 *
 * @param r 已完成处理的块设备 I/O 请求指针
 * @return VMM_OK 表示成功；r、其所属块设备或请求队列为空时返回 VMM_ERR_INVALID
 */
int vmm_block_device_complete_request(vmm_request_t *r);

/**
 * @brief 使块设备 I/O 请求失败
 *
 * @details 清除请求的 block_device 字段并调用 failed 回调，然后在队列锁内
 *          递减挂起计数，并从积压队列取出下一个请求继续提交。
 *
 * @param r 处理失败的块设备 I/O 请求指针
 * @return VMM_OK 表示成功；r、其所属块设备或请求队列为空时返回 VMM_ERR_INVALID
 */
int vmm_block_device_fail_request(vmm_request_t *r);

/**
 * @brief 提交块设备 I/O 请求
 *
 * @details 先检查写权限与 LBA/块数范围；若队列提供 peek_cache 且命中缓存，
 *          则同步调用 completed 回调后返回。否则把请求交给 make_request；
 *          挂起数达到 max_pending 时请求被放入积压队列，积压已满则失败。
 *
 * @param block_device 目标块设备指针
 * @param r 待提交的块设备 I/O 请求指针
 * @return VMM_OK 表示请求已交给队列（完成/失败通过回调通知）；参数无效或
 *         队列缺少 make_request 返回 VMM_ERR_FAIL；设备不可写返回
 *         VMM_ERR_INVALID；越界返回 VMM_ERR_RANGE；积压队列已满返回
 *         VMM_ERR_NOSPC；缓存查询或 make_request 失败时返回其错误码
 */
int vmm_block_device_submit_request(vmm_block_device_t *block_device, vmm_request_t *r);

/**
 * @brief 中止块设备 I/O 请求
 *
 * @details 若队列提供 abort_request 则先在队列锁内调用；中止成功后通过
 *          vmm_block_device_fail_request() 清除请求的 block_device 字段、
 *          调用 failed 回调并递减挂起计数。
 *
 * @param r 待中止的块设备 I/O 请求指针
 * @return VMM_OK 表示请求已中止并完成失败处理；参数无效或队列中止失败时
 *         返回错误码
 */
int vmm_block_device_abort_request(vmm_request_t *r);

/**
 * @brief 刷新块设备的请求缓存
 *
 * @details 队列未提供 flush_cache 回调时直接返回 VMM_OK。
 *
 * @param block_device 块设备指针
 * @return VMM_OK 表示成功；参数无效或回调失败时返回错误码
 */
int vmm_block_device_flush_cache(vmm_block_device_t *block_device);

/**
 * @brief 执行块设备的读写操作
 *
 * @details 对未按块对齐的首尾部分采用“先读整块、修改后再写回”的方式，
 *          中间整块部分直接按块读写。
 *
 * @param block_device 块设备指针
 * @param type 请求类型（VMM_REQUEST_READ 或 VMM_REQUEST_WRITE）
 * @param buf 数据缓冲区指针
 * @param off 相对块设备起始的字节偏移
 * @param len 数据长度（字节）
 * @return 实际传输的字节数；参数非法、越界、无写权限或内存不足时返回 0
 *
 * @note 必须在调度器孤儿上下文中调用（内部有 BUG_ON 检查）。
 */
uint64_t vmm_block_device_rw(vmm_block_device_t *block_device, enum vmm_request_type type, uint8_t *buf, uint64_t off, uint64_t len);

/**
 * @brief 从块设备读取数据
 *
 * 等价于以 VMM_REQUEST_READ 调用 vmm_block_device_rw()。
 *
 * @param block_device 块设备指针
 * @param dst 接收数据的目标缓冲区
 * @param off 相对块设备起始的字节偏移
 * @param len 读取长度（字节）
 * @return 实际读取的字节数；失败返回 0
 */
#define vmm_block_device_read(block_device, dst, off, len)  vmm_block_device_rw((block_device), VMM_REQUEST_READ, (dst), (off), (len))

/**
 * @brief 向块设备写入数据
 *
 * 等价于以 VMM_REQUEST_WRITE 调用 vmm_block_device_rw()。
 *
 * @param block_device 块设备指针
 * @param src 待写入数据的源缓冲区
 * @param off 相对块设备起始的字节偏移
 * @param len 写入长度（字节）
 * @return 实际写入的字节数；失败返回 0
 */
#define vmm_block_device_write(block_device, src, off, len) vmm_block_device_rw((block_device), VMM_REQUEST_WRITE, (src), (off), (len))

/**
 * @brief 分配块设备
 *
 * @details 分配并清零块设备对象，初始化链表节点、子设备锁与子设备链表，
 *          请求队列置为 NULL。
 *
 * @return 成功返回块设备指针；内存不足返回 NULL
 */
vmm_block_device_t *vmm_block_device_alloc(void);

/**
 * @brief 释放块设备
 *
 * 仅释放块设备对象占用的内存，不注销设备，也不释放请求队列。
 *
 * @param block_device 块设备指针
 */
void vmm_block_device_free(vmm_block_device_t *block_device);

/**
 * @brief 注册块设备
 *
 * @details 要求请求队列非 NULL 且 flags 至少置位 RDONLY/RW 之一；初始化
 *          内嵌设备对象、设置设备类与私有数据后注册，并广播
 *          VMM_BLOCK_DEVICE_EVENT_REGISTER 事件。
 *
 * @param block_device 块设备指针
 * @return 成功返回 VMM_OK；参数或标志非法返回 VMM_ERR_FAIL/VMM_ERR_INVALID；
 *         名称过长返回 VMM_ERR_OVERFLOW；其它为设备注册的错误码
 */
int vmm_block_device_register(vmm_block_device_t *block_device);

/**
 * @brief 向块设备添加子设备（分区）
 *
 * @details 子设备名称格式为“<父设备名>p<child_count>”，继承父设备的
 *          flags、block_size 与请求队列，并立即注册。
 *
 * @param block_device 父块设备指针
 * @param start_lba 子设备起始逻辑块地址（绝对地址，须位于父设备范围内）
 * @param num_blocks 子设备块数量（以 block_size 为单位）
 * @return 成功返回 VMM_OK；范围非法返回 VMM_ERR_RANGE；描述过长或注册
 *         失败时返回相应错误码并释放已分配的子设备
 *
 * @note 子设备名称由 vmm_snprintf 生成，父设备名过长时会被截断；失败路径
 *       不会回退父设备的 child_count。
 */
int vmm_block_device_add_child(vmm_block_device_t *block_device, uint64_t start_lba, uint64_t num_blocks);

/**
 * @brief 注销块设备
 *
 * @details 递归注销并释放全部子设备，广播 VMM_BLOCK_DEVICE_EVENT_UNREGISTER
 *          事件，然后注销内嵌的设备对象。
 *
 * @param block_device 块设备指针
 * @return 成功返回 VMM_OK；参数无效或子设备注销失败时返回错误码
 */
int vmm_block_device_unregister(vmm_block_device_t *block_device);

/**
 * @brief 按名称查找块设备
 *
 * @param name 块设备名称
 * @return 找到时返回块设备指针，未找到返回 NULL
 */
vmm_block_device_t *vmm_block_device_find(const char *name);

/**
 * @brief 遍历块设备
 *
 * @details 对块设备类中的每个设备调用 fn，回调返回非 0 时提前结束遍历。
 *
 * @param start 遍历起始设备（NULL 表示从头开始）
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为块设备与用户数据
 * @return 最后一个回调的返回值；fn 为 NULL 或 start 不属于块设备类时
 *         返回 VMM_ERR_INVALID
 */
int vmm_block_device_iterate(vmm_block_device_t *start, void *data, int (*fn)(vmm_block_device_t *dev, void *data));

/**
 * @brief 获取块设备数量
 *
 * @return 已注册的块设备数量
 */
uint32_t vmm_block_device_count(void);

#endif /* __VMM_BLOCK_DEVICE_H_ */
