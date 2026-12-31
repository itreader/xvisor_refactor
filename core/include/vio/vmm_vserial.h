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
 * @file vmm_vserial.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟串口框架接口
 *
 * @details 定义虚拟串口对象、接收器以及创建/销毁通知，提供按字节发送、
 *          接收分发、接收器注册/注销和按名称查找、遍历、计数接口。
 *          虚拟串口由串口模拟器创建：模拟器提供 send 回调，后端或命令
 *          通过 vmm_vserial_send() 把数据送入客户机；客户机输出的数据
 *          由模拟器调用 vmm_vserial_receive() 分发给已注册的接收器，
 *          没有接收器时暂存到接收 FIFO。
 */
#ifndef _VMM_VSERIAL_H__
#define _VMM_VSERIAL_H__

#include <libs/fifo.h>
#include <libs/list.h>
#include <vmm_notifier.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 虚拟串口框架模块初始化优先级 */
#define VMM_VSERIAL_IPRIORITY 0

struct vmm_vserial_receiver;
struct vmm_vserial;

/**
 * @brief 虚拟串口接收器
 *
 * 接收器挂入虚拟串口的 receiver_list。recv 可能在
 * vmm_vserial_receive() 持有 receiver_list_lock（关中断）时被调用，
 * 也可能在注册接收器后补发 FIFO 缓存数据时被调用，因此回调中不能睡眠。
 */
struct vmm_vserial_receiver {
    double_list_t head; /**< 挂入虚拟串口接收器链表的节点 */
    /**
     * @brief 单字节接收回调
     *
     * 参数依次为所属虚拟串口、注册时传入的私有数据和收到的字节。
     */
    void (*recv)(struct vmm_vserial *vser, void *private, uint8_t data);
    void *private; /**< 注册时传入的私有数据，原样传给 recv */
};

/**
 * @brief 虚拟串口设备
 *
 * 维护发送能力/发送回调、接收器链表，以及在没有接收器时缓存接收数据的
 * FIFO，并作为全局串口链表的节点。
 */
struct vmm_vserial {
    double_list_t head;                      /**< 挂入全局串口链表的节点 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 串口名称，全局唯一 */

    /**
     * @brief 发送能力查询回调
     *
     * 返回 TRUE 表示当前可以再发送一个字节；为 NULL 时
     * vmm_vserial_send() 不发送任何数据。
     */
    bool (*can_send)(struct vmm_vserial *vser);
    /**
     * @brief 单字节发送回调
     *
     * 参数为所属虚拟串口和待发送字节；返回值当前被
     * vmm_vserial_send() 忽略。为 NULL 时 vmm_vserial_send() 不发送数据。
     */
    int (*send)(struct vmm_vserial *vser, uint8_t data);

    vmm_spinlock_t receiver_list_lock; /**< 保护 receiver_list 的自旋锁 */
    double_list_t  receiver_list;      /**< 已注册的接收器链表 */
    struct fifo   *receive_fifo;       /**< 无接收器时缓存接收字节的 FIFO */
    void *private;                     /**< 私有数据，供创建者保存自身上下文 */
};

/** @name 虚拟串口通知事件
 * @{
 */
/** @brief 虚拟串口创建事件，事件数据中的 vser 为新串口指针 */
#define VMM_VSERIAL_EVENT_CREATE  0x01
/** @brief 虚拟串口销毁事件，事件数据中的 vser 为待销毁串口指针 */
#define VMM_VSERIAL_EVENT_DESTROY 0x02

/** @} */

/**
 * @brief 虚拟串口通知事件负载
 *
 * 创建或销毁串口时通过阻塞通知链广播；当前广播时 data 字段均置为 NULL。
 */
struct vmm_vserial_event {
    struct vmm_vserial *vser; /**< 事件关联的虚拟串口 */
    void               *data; /**< 事件附加数据，当前事件广播时均为 NULL */
};

/**
 * @brief 注册虚拟串口客户端
 *
 * 客户端会收到虚拟串口的创建与销毁事件；底层使用阻塞通知链，必须在
 * 进程上下文中调用。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_vserial_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销虚拟串口客户端
 *
 * 必须在进程上下文中调用，且不得在通知器回调内部调用。
 *
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回错误码
 */
int vmm_vserial_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 获取虚拟串口的私有上下文
 *
 * @param vser 虚拟串口设备指针
 * @return 私有数据指针；vser 为 NULL 时返回 NULL
 */
static inline void *vmm_vserial_private(struct vmm_vserial *vser)
{
    return (vser) ? vser->private : NULL;
}

/**
 * @brief 向虚拟串口发送数据
 *
 * 由后端或命令调用，逐字节交给串口模拟器的 send 回调（即送入客户机）。
 * 每个字节发送前先调用 can_send 检查发送能力，返回 FALSE 时立即停止；
 * send 自身的返回值被忽略。
 *
 * @param vser 虚拟串口设备指针
 * @param src 待发送数据缓冲区
 * @param len 待发送数据长度（字节）
 * @return 实际交给 send 回调的字节数；参数为 NULL 或串口未提供
 *         can_send/send 回调时返回 0
 */
uint32_t vmm_vserial_send(struct vmm_vserial *vser, uint8_t *src, uint32_t len);

/**
 * @brief 分发虚拟串口收到的数据
 *
 * 由串口模拟器在客户机输出数据时调用。没有已注册接收器时，数据被写入
 * receive_fifo（允许覆盖旧数据）；存在接收器时，每个字节依次分发给
 * 所有接收器的 recv 回调，不使用 FIFO。
 *
 * @param vser 虚拟串口设备指针
 * @param dst 待分发或缓存的数据缓冲区
 * @param len 数据长度（字节）
 * @return 处理的字节数（正常情况下等于 len）；参数为 NULL 时返回 0
 */
uint32_t vmm_vserial_receive(struct vmm_vserial *vser, uint8_t *dst, uint32_t len);

/**
 * @brief 注册虚拟串口接收器
 *
 * 仅按 recv 回调判重（不比较 private），因此同一回调不能以不同私有数据
 * 重复注册。注册成功后会把 receive_fifo 中缓存的字节补发给所有接收器。
 *
 * @param vser 虚拟串口设备指针
 * @param recv 单字节接收回调
 * @param private 传给回调的私有数据
 * @return 成功返回 VMM_OK；参数为 NULL 或内存分配失败返回 VMM_ERR_FAIL；
 *         recv 回调已注册返回 VMM_ERR_INVALID
 */
int vmm_vserial_register_receiver(struct vmm_vserial *vser, void (*recv)(struct vmm_vserial *, void *, uint8_t), void *private);

/**
 * @brief 注销虚拟串口接收器
 *
 * 按 (recv, private) 组合查找并移除接收器，与注册时的判重规则不同。
 *
 * @param vser 虚拟串口设备指针
 * @param recv 单字节接收回调
 * @param private 注册时提供的私有数据
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_FAIL；未找到匹配
 *         的接收器返回 VMM_ERR_INVALID
 */
int vmm_vserial_unregister_receiver(struct vmm_vserial *vser, void (*recv)(struct vmm_vserial *, void *, uint8_t), void *private);

/**
 * @brief 创建虚拟串口
 *
 * 名称必须非 NULL 且不能与已注册串口重名。创建时分配 receive_fifo_size
 * 字节的接收 FIFO；创建成功后加入全局链表并广播
 * VMM_VSERIAL_EVENT_CREATE 事件。
 *
 * @param name 虚拟串口名称，拷贝到对象内部；过长时创建失败
 * @param can_send 发送能力查询回调，可为 NULL
 * @param send 单字节发送回调，可为 NULL
 * @param receive_fifo_size 接收 FIFO 大小（字节）
 * @param private 私有数据，可通过 vmm_vserial_private() 获取
 * @return 成功返回虚拟串口指针；名称为 NULL、重名、内存或 FIFO 分配
 *         失败、名称过长时返回 NULL
 */
struct vmm_vserial *vmm_vserial_create(
    const char *name, bool (*can_send)(struct vmm_vserial *), int (*send)(struct vmm_vserial *, uint8_t), uint32_t receive_fifo_size, void *private);

/**
 * @brief 销毁虚拟串口
 *
 * 先广播 VMM_VSERIAL_EVENT_DESTROY 事件，再按名称从全局链表摘除，
 * 释放接收 FIFO 和串口对象。传入指针仅用于取名称和广播事件，实际释放
 * 的是链表中同名对象。
 *
 * @param vser 虚拟串口设备指针
 * @return 成功返回 VMM_OK；vser 为 NULL 或全局串口链表为空返回
 *         VMM_ERR_FAIL；未找到同名串口返回 VMM_ERR_NOTAVAIL
 */
int vmm_vserial_destroy(struct vmm_vserial *vser);

/**
 * @brief 按名称查找虚拟串口
 *
 * @param name 虚拟串口名称
 * @return 成功返回虚拟串口指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_vserial *vmm_vserial_find(const char *name);

/**
 * @brief 遍历虚拟串口
 *
 * 从 start 开始（含 start）依次调用 fn，回调返回非 0 时提前结束遍历。
 * 回调在持有全局串口链表互斥锁期间调用，不得再调用会获取该锁的接口。
 *
 * @param start 遍历起始串口，NULL 表示从链表头开始
 * @param data 传给回调的用户数据指针
 * @param fn 遍历回调，参数为串口与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL
 *         返回 VMM_ERR_INVALID
 */
int vmm_vserial_iterate(struct vmm_vserial *start, void *data, int (*fn)(struct vmm_vserial *vser, void *data));

/**
 * @brief 获取虚拟串口的数量
 *
 * @return 全局串口链表中的串口数量
 */
uint32_t vmm_vserial_count(void);

#endif
