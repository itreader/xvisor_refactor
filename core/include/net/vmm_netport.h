/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file vmm_netport.h
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 网络端口接口
 *
 * @details 定义网络端口对象及其收发回调、链接状态回调，以及把端口数据
 *          延迟提交给网络交换机下半部的懒加载结构。网络端口由网卡驱动
 *          或模拟器创建并注册，再挂接到某个网络交换机上。
 */

#ifndef __VMM_NETPORT_H_
#define __VMM_NETPORT_H_

#include <libs/list.h>
#include <vmm_device_driver.h>
#include <vmm_limits.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 网络端口设备类名称 */
#define VMM_NETPORT_CLASS_NAME     "netport"

/** @brief 端口标志：置位表示链路已连通（该宏定义的值用作位标志） */
#define VMM_NETPORT_LINK_UP        1

/** @brief 每个端口的队列长度上限 */
#define VMM_NETPORT_MAX_QUEUE_SIZE 256

/** @brief 每个端口的默认队列长度（上限的四分之一） */
#define VMM_NETPORT_DEF_QUEUE_SIZE (VMM_NETPORT_MAX_QUEUE_SIZE / 4)

struct vmm_netswitch;
struct vmm_netport;
struct vmm_mbuf;

/**
 * @brief 网络端口懒加载调度结构
 *
 * 端口可在中断等不能直接转发的上下文中调用 vmm_port2switch_xfer_lazy()，
 * 把一次延迟传输请求登记到当前 CPU 的下半部链表，由下半部线程稍后调用
 * xfer 回调处理。
 */
struct vmm_netport_lazy {
    struct vmm_netport *port;        /**< 需要处理的网络端口 */
    atomic_t            sched_count; /**< 尚未处理的调度请求计数，用于避免同一请求重复入队 */
    double_list_t       head;        /**< 挂入当前 CPU 下半部懒加载链表的节点 */
    int                 budget;      /**< 传给 xfer 回调的处理预算 */
    void               *arg;         /**< 传给 xfer 回调的私有参数 */
    /**
     * @brief 延迟传输回调
     *
     * 参数依次为所属网络端口、arg 和 budget，由 CPU 下半部线程在
     * netswitch_bh_main() 中调用。
     */
    void (*xfer)(struct vmm_netport *, void *, int);
};

/**
 * @brief 初始化网络端口懒加载调度结构
 *
 * @param __lazy 待初始化的懒加载结构指针
 * @param __port 关联的网络端口指针
 * @param __budget 传给 xfer 回调的处理预算
 * @param __arg 传给 xfer 回调的私有参数
 * @param __xfer 延迟传输回调
 */
#define INIT_NETPORT_LAZY(__lazy, __port, __budget, __arg, __xfer)                                                                                   \
    do {                                                                                                                                             \
        (__lazy)->port = (__port);                                                                                                                   \
        ARCH_ATOMIC_INIT(&(__lazy)->sched_count, 0);                                                                                                 \
        INIT_LIST_HEAD(&(__lazy)->head);                                                                                                             \
        (__lazy)->budget = (__budget);                                                                                                               \
        (__lazy)->arg    = (__arg);                                                                                                                  \
        (__lazy)->xfer   = (__xfer);                                                                                                                 \
    } while (0)

/**
 * @brief 网络端口
 *
 * 描述一个虚拟网络接口：收发回调由端口实现（网卡驱动或模拟器）提供，
 * 挂接到网络交换机后通过 nsw 字段关联交换机。
 */
struct vmm_netport {
    double_list_t         head;                      /**< 挂入所属交换机 port_list 的节点 */
    char                  name[VMM_FIELD_NAME_SIZE]; /**< 端口名称，在端口设备类中唯一 */
    uint32_t              queue_size;                /**< 分配时指定的队列长度，最大为 VMM_NETPORT_MAX_QUEUE_SIZE */
    int                   flags;                     /**< 端口标志位，VMM_NETPORT_LINK_UP 表示链路已连通 */
    int                   mtu;                       /**< 最大传输单元（字节） */
    uint8_t               macaddr[6];                /**< MAC 地址，注册时若无效则随机生成 */
    struct vmm_netswitch *nsw;                       /**< 所属网络交换机，未挂接时为 NULL */
    vmm_device_t          dev;                       /**< 内嵌的设备模型对象，注册时登记到 netport 类 */

    /**
     * @brief 链路状态变化回调
     *
     * 参数为端口自身。交换机在挂接/摘除端口时先更新
     * VMM_NETPORT_LINK_UP 标志，再调用本回调；端口实现必须提供该回调。
     */
    void (*link_changed)(struct vmm_netport *);
    /**
     * @brief 接收能力查询回调
     *
     * 参数为端口自身，返回非 0 表示端口当前可以接收数据。可为 NULL，
     * 为 NULL 时 vmm_switch2port_xfer_mbuf() 视为始终可以接收。
     */
    int (*can_receive)(struct vmm_netport *);
    vmm_spinlock_t switch2port_xfer_lock; /**< 保护 switch2port_xfer 调用的自旋锁 */
    /**
     * @brief 交换机到端口的转发回调
     *
     * 参数为端口自身和待转发的 mbuf，用于把数据交给端口实现（例如写入
     * 网卡接收队列）。由 vmm_switch2port_xfer_mbuf() 在持有
     * switch2port_xfer_lock 的上下文中调用，端口实现必须提供该回调。
     */
    int (*switch2port_xfer)(struct vmm_netport *, struct vmm_mbuf *);
    void *private; /**< 私有数据，供端口实现保存自身上下文 */
};

/**
 * @brief 从交换机端口链表节点获取所属网络端口
 *
 * @param node 端口内嵌的 head 链表节点指针
 * @return 包含该节点的网络端口指针
 */
#define list_port(node) (container_of((node), struct vmm_netport, head))

/**
 * @brief 分配并初始化网络端口
 *
 * 分配零初始化端口对象，设置名称、队列长度（超过上限时截断为上限），
 * 并初始化链表节点和 switch2port_xfer_lock。设备注册等其余工作由
 * vmm_netport_register() 完成。
 *
 * @param name 网络端口名称，必须非 NULL，拷贝到对象内部；过长时分配失败
 * @param queue_size 发送队列长度，最大为 VMM_NETPORT_MAX_QUEUE_SIZE
 * @return 成功返回网络端口指针；内存不足或名称过长返回 NULL
 */
struct vmm_netport *vmm_netport_alloc(char *name, uint32_t queue_size);

/**
 * @brief 释放网络端口
 *
 * 仅释放端口对象内存，不注销设备，也不从交换机摘除端口。
 *
 * @param port 网络端口结构体指针
 * @return 成功返回 VMM_OK；port 为 NULL 返回 VMM_ERR_FAIL
 */
int vmm_netport_free(struct vmm_netport *port);

/**
 * @brief 注册网络端口
 *
 * 若 MAC 地址无效则生成随机地址，然后初始化内嵌设备对象、设置设备类
 * 和私有数据，并登记到 netport 设备类。
 *
 * @param port 网络端口结构体指针
 * @return 成功返回 VMM_OK；port 为 NULL 返回 VMM_ERR_FAIL；名称过长
 *         返回 VMM_ERR_OVERFLOW；其余为设备注册错误码
 */
int vmm_netport_register(struct vmm_netport *port);

/**
 * @brief 注销网络端口
 *
 * 先把端口从所属交换机摘除（未挂接交换机时该步骤直接成功），再注销
 * 内嵌的设备对象。
 *
 * @param port 网络端口结构体指针
 * @return 成功返回 VMM_OK；port 为 NULL 或摘除端口失败返回错误码；
 *         否则返回设备注销错误码
 */
int vmm_netport_unregister(struct vmm_netport *port);

/**
 * @brief 按名称查找网络端口
 *
 * @param name 网络端口名称
 * @return 找到返回网络端口指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_netport *vmm_netport_find(const char *name);

/**
 * @brief 遍历网络端口
 *
 * 从 start 开始（含 start）依次调用 fn；start 必须属于 netport 设备类。
 * 回调返回非 0 时提前结束遍历，回调在持有设备类互斥锁期间执行。
 *
 * @param start 遍历起始端口，NULL 表示从链表头开始
 * @param data 用户自定义数据指针
 * @param fn 遍历回调，参数为端口与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL 或
 *         start 不属于 netport 类时返回 VMM_ERR_INVALID
 */
int vmm_netport_iterate(struct vmm_netport *start, void *data, int (*fn)(struct vmm_netport *dev, void *data));

/**
 * @brief 获取网络端口的数量
 *
 * @return netport 设备类中已注册的端口数量
 */
uint32_t vmm_netport_count(void);

/**
 * @brief 获取网络端口的 MAC 地址
 *
 * @param port 网络端口结构体指针
 * @return 指向端口 6 字节 MAC 地址的指针，不检查 port 是否为 NULL
 */
#define vmm_netport_mac(port) ((port)->macaddr)

#endif /* __VMM_NETPORT_H_ */
