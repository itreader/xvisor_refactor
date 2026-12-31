/**
 * Copyright (c) 2010 Pranav Sawargaonkar.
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
 * @file vmm_netswitch.h
 * @author Pranav Sawargaonkar <pranav.sawargaonkar@gmail.com>
 * @author Sukanto Ghosh <sukantoghosh@gmail.com>
 * @brief 通用网络交换机接口
 *
 * @details 定义网络交换机、交换机策略及端口到交换机/交换机到端口的
 *          数据转发接口。交换机由具体策略（hub、bridge 等）创建并注册，
 *          端口挂接到交换机后即可收发 mbuf；端口到交换机的转发默认在
 *          每个 CPU 的下半部线程中完成。
 */

#ifndef __VMM_NETSWITCH_H_
#define __VMM_NETSWITCH_H_

#include <libs/list.h>
#include <vmm_device_driver.h>
#include <vmm_limits.h>
#include <vmm_types.h>

/** @brief 网络交换机设备类名称 */
#define VMM_NETSWITCH_CLASS_NAME "netswitch"

struct vmm_netswitch_policy;
struct vmm_netswitch;
struct vmm_netport;
struct vmm_netport_lazy;
struct vmm_mbuf;

/**
 * @brief 网络交换机
 *
 * 维护已挂接端口链表和交换机操作回调，并作为交换机设备类中的设备对象。
 */
struct vmm_netswitch {
    /* === Private members === */
    /* Underly class device */
    vmm_device_t                 dev; /**< 内嵌的设备模型对象，注册时登记到 netswitch 类 */
    /* Lock to protect port list */
    vmm_rwlock_t                 port_list_lock; /**< 保护 port_list 的读写锁 */
    /* List of ports */
    double_list_t                port_list; /**< 已挂接的网络端口链表 */
    /* === Public members === */
    /* Policy */
    struct vmm_netswitch_policy *policy; /**< 创建本交换机的策略，销毁时使用 */
    /* Name */
    char                         name[VMM_FIELD_NAME_SIZE]; /**< 交换机名称，在交换机设备类中唯一 */
    /* Flags */
    int                          flags; /**< 交换机标志位，由具体策略定义和使用 */
    /**
     * @brief 端口到交换机的转发回调
     *
     * 参数依次为交换机、源端口和待转发的 mbuf。由每个 CPU 的下半部
     * 线程在取出 mbuf 后调用，调用时 port_list_lock 未持有；返回值当前
     * 被调用者忽略。交换机实现必须提供该回调。
     */
    int (*port2switch_xfer)(struct vmm_netswitch *, struct vmm_netport *, struct vmm_mbuf *);
    /**
     * @brief 端口挂接回调
     *
     * 参数依次为交换机和待挂接端口。由 vmm_netswitch_port_add() 在把
     * 端口加入 port_list 之前调用，调用时 port_list_lock 未持有；
     * 返回非 0 时挂接中止，端口不会加入链表、nsw 也不会被设置。
     */
    int (*port_add)(struct vmm_netswitch *, struct vmm_netport *);
    /**
     * @brief 端口摘除回调
     *
     * 参数依次为交换机和已摘除端口。由 netswitch_port_remove() 在清除
     * 链路标志、port->nsw 并从 port_list 删除之后调用，返回值被忽略。
     */
    int (*port_remove)(struct vmm_netswitch *, struct vmm_netport *);
    /* Switch private data */
    void *private; /**< 交换机私有数据，由创建策略使用 */
};

/**
 * @brief 网络交换机策略
 *
 * 描述一类交换机（如 hub、bridge）的创建与销毁方法，策略实例注册到
 * 全局策略链表后即可按名称创建交换机。
 */
struct vmm_netswitch_policy {
    /* === Private members === */
    double_list_t head; /**< 挂入全局策略链表的节点 */
    /* === Public members === */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 策略名称，全局唯一 */
    /**
     * @brief 创建交换机实例回调
     *
     * 参数依次为所属策略、新交换机名称、附加参数个数和参数数组。
     * 由 vmm_netswitch_policy_create_switch() 在持有全局策略链表锁时
     * 调用，返回新交换机指针，失败返回 NULL。
     */
    struct vmm_netswitch *(*create)(struct vmm_netswitch_policy *policy, const char *name, int argc, char **argv);
    /**
     * @brief 销毁交换机实例回调
     *
     * 参数依次为所属策略和待销毁交换机。由
     * vmm_netswitch_policy_destroy_switch() 及策略注销流程在持有全局
     * 策略链表锁时调用，无返回值。
     */
    void (*destroy)(struct vmm_netswitch_policy *policy, struct vmm_netswitch *nsw);
};

/**
 * @brief 把端口的 mbuf 提交给网络交换机
 *
 * 校验参数后把源端口记录到 mbuf->m_list_private，并加入当前 CPU 的
 * 下半部 mbuf 链表，由下半部线程稍后调用交换机的 port2switch_xfer。
 *
 * @param src 源网络端口指针，必须已挂接到某交换机
 * @param mbuf 网络消息缓冲区指针
 * @return 成功返回 VMM_OK；mbuf 为 NULL、src 为 NULL 或 src 未挂接
 *         交换机返回 VMM_ERR_FAIL（此时 mbuf 已被释放）；入队失败时
 *         返回对应错误码并清除 m_list_private
 */
int vmm_port2switch_xfer_mbuf(struct vmm_netport *src, struct vmm_mbuf *mbuf);

/**
 * @brief 延迟提交网络端口的传输请求
 *
 * 递增 lazy->sched_count 原子计数；仅当计数由 0 变为 1 时把该 lazy
 * 结构加入当前 CPU 的下半部懒加载链表。下半部处理完请求后递减计数，
 * 仍大于 0 时会重新入队。
 *
 * @param lazy 网络端口懒加载结构指针
 * @return 成功提交或请求已在队列中返回 VMM_OK；本次未入队（计数大于 1）
 *         返回 VMM_ERR_BUSY；参数无效返回 VMM_ERR_INVALID；入队失败
 *         返回对应错误码
 */
int vmm_port2switch_xfer_lazy(struct vmm_netport_lazy *lazy);

/**
 * @brief 把 mbuf 从网络交换机转发到指定端口
 *
 * 先询问端口的 can_receive 回调（若提供），不可接收时直接返回且不消耗
 * mbuf；否则增加 mbuf 引用计数，在 switch2port_xfer_lock 保护下调用端口
 * 的 switch2port_xfer 回调。
 *
 * @param nsw 网络交换机结构体指针
 * @param dst 目标网络端口指针
 * @param mbuf 网络消息缓冲区指针
 * @return 成功返回 VMM_OK（包括端口暂时不可接收的情况）；参数为 NULL
 *         返回 VMM_ERR_FAIL；否则返回端口 switch2port_xfer 的返回值
 */
int vmm_switch2port_xfer_mbuf(struct vmm_netswitch *nsw, struct vmm_netport *dst, struct vmm_mbuf *mbuf);

/**
 * @brief 分配网络交换机对象
 *
 * 供交换机策略使用：分配零初始化对象，绑定策略、复制名称并初始化
 * 端口链表锁和链表。对象注册由策略通过 vmm_netswitch_register() 完成。
 *
 * @param nsp 网络交换机策略指针
 * @param name 网络交换机名称
 * @return 成功返回网络交换机指针；参数为 NULL 或内存不足返回 NULL
 */
struct vmm_netswitch *vmm_netswitch_alloc(struct vmm_netswitch_policy *nsp, const char *name);

/**
 * @brief 释放网络交换机对象
 *
 * 仅释放对象内存，不注销设备，也不摘除已挂接端口。
 *
 * @param nsw 网络交换机结构体指针；为 NULL 时忽略
 */
void vmm_netswitch_free(struct vmm_netswitch *nsw);

/**
 * @brief 把端口挂接到网络交换机
 *
 * 若交换机提供 port_add 回调则先调用；回调成功后才把端口加入
 * port_list、设置 port->nsw、置位 VMM_NETPORT_LINK_UP 并调用端口的
 * link_changed 回调。
 *
 * @param nsw 网络交换机结构体指针
 * @param port 网络端口结构体指针
 * @return 成功返回 VMM_OK；参数为 NULL 返回 VMM_ERR_FAIL；否则返回
 *         port_add 回调的错误码（此时端口不会被挂接）
 */
int vmm_netswitch_port_add(struct vmm_netswitch *nsw, struct vmm_netport *port);

/**
 * @brief 从网络交换机摘除端口
 *
 * 清除端口的 VMM_NETPORT_LINK_UP 标志并调用 link_changed，清空
 * port->nsw，刷新各 CPU 下半部队列中属于该端口的请求，从 port_list
 * 删除后再调用交换机的 port_remove 回调。
 *
 * @param port 网络端口结构体指针
 * @return 成功返回 VMM_OK（端口未挂接交换机时也返回 VMM_OK）；port 为
 *         NULL 返回 VMM_ERR_FAIL
 */
int vmm_netswitch_port_remove(struct vmm_netport *port);

/**
 * @brief 注册网络交换机
 *
 * 要求交换机已绑定策略；初始化内嵌设备对象、设置名称/父设备/设备类/
 * 私有数据后登记到 netswitch 设备类。
 *
 * @param nsw 网络交换机结构体指针
 * @param parent 父设备指针，可为 NULL
 * @param private 交换机私有数据指针
 * @return 成功返回 VMM_OK；nsw 或其 policy 为 NULL 返回 VMM_ERR_INVALID；
 *         名称过长返回 VMM_ERR_OVERFLOW；其余为设备注册错误码
 */
int vmm_netswitch_register(struct vmm_netswitch *nsw, vmm_device_t *parent, void *private);

/**
 * @brief 注销网络交换机
 *
 * 先摘除仍挂接在该交换机上的所有端口，再注销内嵌的设备对象。
 *
 * @param nsw 网络交换机结构体指针
 * @return 成功返回 VMM_OK；nsw 为 NULL 返回 VMM_ERR_FAIL；否则返回
 *         设备注销错误码
 */
int vmm_netswitch_unregister(struct vmm_netswitch *nsw);

/**
 * @brief 按名称查找网络交换机
 *
 * @param name 网络交换机名称
 * @return 找到返回网络交换机指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_netswitch *vmm_netswitch_find(const char *name);

/**
 * @brief 遍历网络交换机
 *
 * 从 start 开始（含 start）依次调用 fn；start 必须属于 netswitch
 * 设备类。回调返回非 0 时提前结束，回调在持有设备类互斥锁期间执行。
 *
 * @param start 遍历起始交换机，NULL 表示从链表头开始
 * @param data 用户自定义数据指针
 * @param fn 遍历回调，参数为交换机与用户数据；返回非 0 时停止遍历
 * @return 最后一个回调的返回值（VMM_OK 表示完整遍历）；fn 为 NULL 或
 *         start 不属于 netswitch 类时返回 VMM_ERR_INVALID
 */
int vmm_netswitch_iterate(struct vmm_netswitch *start, void *data, int (*fn)(struct vmm_netswitch *nsw, void *data));

/**
 * @brief 获取默认网络交换机
 *
 * 返回遍历到的第一个交换机；当前实现没有额外的优先级或默认标记。
 *
 * @return 默认网络交换机指针；不存在任何交换机时返回 NULL
 */
struct vmm_netswitch *vmm_netswitch_default(void);

/**
 * @brief 获取网络交换机的数量
 *
 * @return netswitch 设备类中已注册的交换机数量
 */
uint32_t vmm_netswitch_count(void);

/**
 * @brief 注册网络交换机策略
 *
 * 要求策略名称、create 和 destroy 回调均有效，且名称不与已注册策略
 * 重复。
 *
 * @param nsp 网络交换机策略指针
 * @return 成功返回 VMM_OK；参数或回调无效返回 VMM_ERR_INVALID；名称
 *         已存在返回 VMM_ERR_EXIST
 */
int vmm_netswitch_policy_register(struct vmm_netswitch_policy *nsp);

/**
 * @brief 注销网络交换机策略
 *
 * 反复查找并调用策略的 destroy 回调销毁该策略创建的所有交换机，最后
 * 把策略从全局链表摘除。调用者必须保证策略已注册。
 *
 * @param nsp 网络交换机策略指针；为 NULL 时直接返回
 */
void vmm_netswitch_policy_unregister(struct vmm_netswitch_policy *nsp);

/**
 * @brief 遍历网络交换机策略
 *
 * 从 start 开始（含 start）依次调用 fn。与交换机遍历不同，若 start
 * 不为 NULL 且不在链表中，不会调用任何回调，仍返回 VMM_OK。回调返回
 * 非 0 时提前结束遍历。
 *
 * @param start 遍历起始策略，NULL 表示从链表头开始
 * @param data 用户自定义数据指针
 * @param fn 遍历回调，参数为策略与用户数据；返回非 0 时停止遍历
 * @return 成功（含 start 未找到）返回 VMM_OK；回调返回非 0 时返回该值
 */
int vmm_netswitch_policy_iterate(struct vmm_netswitch_policy *start, void *data, int (*fn)(struct vmm_netswitch_policy *, void *));

/**
 * @brief 按名称查找网络交换机策略
 *
 * @param name 网络交换机策略名称
 * @return 找到返回策略指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_netswitch_policy *vmm_netswitch_policy_find(const char *name);

/**
 * @brief 获取网络交换机策略的数量
 *
 * @return 已注册的策略数量
 */
uint32_t vmm_netswitch_policy_count(void);

/**
 * @brief 按策略创建网络交换机实例
 *
 * 在全局策略链表中按名称查找策略，并在持有策略链表锁的情况下调用其
 * create 回调。
 *
 * @param policy_name 网络交换机策略名称
 * @param switch_name 交换机名称
 * @param argc 附加参数个数
 * @param argv 附加参数数组；argc 大于 0 时必须非 NULL
 * @return 成功返回 VMM_OK；参数无效或找不到策略返回 VMM_ERR_INVALID；
 *         策略的 create 回调返回 NULL 时返回 VMM_ERR_FAIL
 */
int vmm_netswitch_policy_create_switch(const char *policy_name, const char *switch_name, int argc, char **argv);

/**
 * @brief 按策略销毁网络交换机实例
 *
 * 在持有全局策略链表锁的情况下调用交换机所属策略的 destroy 回调。
 *
 * @param nsw 网络交换机结构体指针
 * @return 成功返回 VMM_OK；nsw 为 NULL 或未绑定策略返回 VMM_ERR_INVALID
 */
int vmm_netswitch_policy_destroy_switch(struct vmm_netswitch *nsw);

#endif /* __VMM_NETSWITCH_H_ */
