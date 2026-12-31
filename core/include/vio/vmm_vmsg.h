/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file vmm_vmsg.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 虚拟消息（vmsg）子系统接口
 *
 * @details 该框架用于实现客户机之间的消息仿真（例如 VirtIO RPMSG 设备），
 *          包含三个核心实体：
 *          1. vmm_vmsg：实际传输的消息；
 *          2. vmm_vmsg_node：基于消息通信的参与者；
 *          3. vmm_vmsg_domain：一组进行消息通信的参与者。
 *
 *          每个 vmm_vmsg_node 拥有唯一地址（不小于 1024）。任意节点把消息发送到
 *          0xffffffff 即可向所在 vmm_vmsg_domain 的所有节点广播。
 *
 *          此外，节点会收到同一 vmm_vmsg_domain 内其他节点就绪状态变化的通知。
 */

#ifndef __VMM_VMSG_H__
#define __VMM_VMSG_H__

#include <arch_atomic.h>
#include <libs/list.h>
#include <libs/xref.h>
#include <vmm_limits.h>
#include <vmm_mutex.h>
#include <vmm_notifier.h>
#include <vmm_types.h>

/** @brief 虚拟消息子系统初始化优先级 */
#define VMM_VMSG_IPRIORITY            0

/**
 * @name 虚拟消息节点地址约定
 * @{
 */
/** @brief 节点地址下限：自动分配从该地址开始（含），显式指定地址时必须大于该值 */
#define VMM_VMSG_NODE_ADDR_MIN        1024
/** @brief 广播地址：作为消息目标时向域内所有其他节点投递；创建节点时表示自动分配地址 */
#define VMM_VMSG_NODE_ADDR_ANY        0xFFFFFFFF
/** @} */

/**
 * @name 虚拟消息通知事件类型
 * @{
 */
/** @brief 消息域创建事件，事件数据为新创建的域 */
#define VMM_VMSG_EVENT_CREATE_DOMAIN  0x01
/** @brief 消息域销毁事件，在销毁前发出，事件数据为待销毁的域 */
#define VMM_VMSG_EVENT_DESTROY_DOMAIN 0x02
/** @brief 消息节点创建事件，事件数据为新创建的节点 */
#define VMM_VMSG_EVENT_CREATE_NODE    0x03
/** @brief 消息节点销毁事件，在销毁前发出，事件数据为待销毁的节点 */
#define VMM_VMSG_EVENT_DESTROY_NODE   0x04
/** @} */

/**
 * @brief 虚拟消息通知事件
 * @details 作为虚拟消息子系统阻塞通知器的回调参数传递，data 指向被创建
 *          或即将销毁的 vmm_vmsg_domain / vmm_vmsg_node。
 */
struct vmm_vmsg_event {
    void *data; /**< 事件关联对象指针（域或节点） */
};

/**
 * @brief 注册虚拟消息客户端
 * @details 把通知器块挂到虚拟消息子系统的阻塞通知器链上，注册成功后
 *          客户端可收到域/节点的创建与销毁事件。
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回通知器注册错误码
 */
int vmm_vmsg_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销虚拟消息客户端
 * @param nb 通知器块指针
 * @return 成功返回 VMM_OK，失败返回通知器注销错误码
 */
int vmm_vmsg_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 虚拟消息
 * @details 一条待投递的消息。消息通过引用计数在发送者与异步处理/接收路径
 *          之间共享，引用计数降为 0 时依次调用 free_data 和 free_hdr 释放资源。
 */
struct vmm_vmsg {
    struct xref ref_count; /**< 引用计数 */
    uint32_t    dst;       /**< 目标节点地址，可为 VMM_VMSG_NODE_ADDR_ANY 表示广播 */
    uint32_t    src;       /**< 源节点地址，由发送函数在投递前填写 */
    uint32_t    local;     /**< 消息携带的本地地址，含义由上层协议解释 */
    void       *data;      /**< 消息载荷缓冲区 */
    size_t      len;       /**< 消息载荷长度（字节） */
    void *private;         /**< 发送者私有数据，虚拟消息子系统不访问 */
    void (*free_data)(struct vmm_vmsg *); /**< 载荷释放回调，引用计数为 0 时先于 free_hdr 调用；可为 NULL */
    void (*free_hdr)(struct vmm_vmsg *);  /**< 消息头释放回调，引用计数为 0 时最后调用；可为 NULL */
};

/**
 * @brief 初始化虚拟消息结构
 * @details 仅初始化引用计数并按参数填充各字段，不做合法性检查，也不复制
 *          或接管 data 指向的缓冲区；其所有权由调用者提供的回调决定。
 *          参数依次为：待初始化的消息、目标地址、源地址、本地地址、载荷
 *          缓冲区、载荷长度、私有数据、载荷释放回调、消息头释放回调。
 */
#define INIT_VMSG(__m, __dst, __src, __local, __d, __l, __p, __fd, __fh)                                                                             \
    do {                                                                                                                                             \
        xref_init(&(__m)->ref_count);                                                                                                                \
        (__m)->dst       = (__dst);                                                                                                                  \
        (__m)->src       = (__src);                                                                                                                  \
        (__m)->local     = (__local);                                                                                                                \
        (__m)->data      = (__d);                                                                                                                    \
        (__m)->len       = (__l);                                                                                                                    \
        (__m)->private   = (__p);                                                                                                                    \
        (__m)->free_data = (__fd);                                                                                                                   \
        (__m)->free_hdr  = (__fh);                                                                                                                   \
    } while (0)

/**
 * @brief 虚拟消息域
 * @details 表示一组进行消息通信的节点。域通过 head 挂入全局域链表，通过
 *          node_list 维护本域内的节点，node_lock 保护 node_list 以及快速
 *          收发路径。
 */
struct vmm_vmsg_domain {
    double_list_t head;                      /**< 全局域链表的链表节点 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 域名，在全部域中唯一 */
    void *private;                           /**< 域私有数据，虚拟消息子系统不访问 */
    vmm_mutex_t   node_lock;                 /**< 保护 node_list 及节点快速收发路径的互斥锁 */
    double_list_t node_list;                 /**< 本域节点链表，节点通过 domain_head 挂入 */
};

struct vmm_vmsg_node;

/**
 * @brief 虚拟消息节点的延迟传输调度器
 * @details 用于把节点的批量传输推迟到 vmsg 工作线程执行。调用 start 接口时
 *          sched_count 递增，仅第一次递增会把本结构挂入当前 CPU 的延迟链表；
 *          工作线程取出后以 (node, arg, budget) 调用 xfer，并在 sched_count
 *          仍大于 0 时重新挂回链表，从而实现可重复调度的批量处理。
 */
struct vmm_vmsg_node_lazy {
    struct vmm_vmsg_node *node;                        /**< 所属节点，调度时必须非 NULL */
    atomic_t              sched_count;                 /**< 尚未处理的调度请求计数，工作线程每执行一次 xfer 递减 */
    double_list_t         head;                        /**< 挂入当前 CPU 延迟链表的链表节点 */
    int                   budget;                      /**< 每次调用 xfer 时传入的工作量上限 */
    void                 *arg;                         /**< 调用 xfer 时原样传入的私有参数 */
    void (*xfer)(struct vmm_vmsg_node *, void *, int); /**< 在 vmsg 工作线程中执行的传输回调，参数为节点、arg 和 budget */
};

/**
 * @brief 初始化虚拟消息节点的延迟传输调度器
 * @details 参数依次为：待初始化的调度器、所属节点、每次传输的工作量上限、
 *          传给 xfer 的私有参数、传输回调。仅填充字段，不启动调度。
 */
#define INIT_VMM_VMSG_NODE_LAZY(__lazy, __node, __budget, __arg, __xfer)                                                                             \
    do {                                                                                                                                             \
        (__lazy)->node = (__node);                                                                                                                   \
        ARCH_ATOMIC_INIT(&(__lazy)->sched_count, 0);                                                                                                 \
        INIT_LIST_HEAD(&(__lazy)->head);                                                                                                             \
        (__lazy)->budget = (__budget);                                                                                                               \
        (__lazy)->arg    = (__arg);                                                                                                                  \
        (__lazy)->xfer   = (__xfer);                                                                                                                 \
    } while (0)

/**
 * @brief 虚拟消息节点操作接口
 * @details 由节点创建者提供，用于感知对端上下线并接收消息。除特别说明外，
 *          各回调均在 vmsg 工作线程中异步执行，且执行时持有节点所属域的
 *          node_lock，回调内不得再次获取该锁。
 */
struct vmm_vmsg_node_ops {
    /**
     * 对端节点就绪通知。
     * 当某节点被标记就绪时异步调用：该节点会收到域内每个已就绪对端的通知，
     * 每个已就绪节点也会收到新就绪节点的通知。参数为 node（接收通知的节点）、
     * peer_name（对端名称）、peer_addr（对端地址）。无返回值。
     */
    void (*peer_up)(struct vmm_vmsg_node *node, const char *peer_name, uint32_t peer_addr);
    /**
     * 对端节点下线通知。
     * 当某节点被销毁或被标记为未就绪时异步调用，通知域内除下线节点外的
     * 所有已就绪节点。参数为 node（接收通知的节点）、peer_name（下线节点
     * 名称）、peer_addr（下线节点地址）。无返回值。
     */
    void (*peer_down)(struct vmm_vmsg_node *node, const char *peer_name, uint32_t peer_addr);
    /**
     * 接收能力查询。
     * 在发送上下文（快速发送路径）或 vmsg 工作线程中调用，用于判断节点当前
     * 能否接收消息。参数为待检查的节点，返回 true 表示可以接收。该回调与
     * recv_msg 任一为 NULL 时，节点不会收到任何消息。
     */
    bool (*can_recv_msg)(struct vmm_vmsg_node *node);
    /**
     * 直接投递消息。
     * 在 can_recv_msg 返回 true 后调用，参数为接收节点和待投递的消息；消息
     * 仅在本回调执行期间借用，所有权不转移。返回 VMM_OK 表示接收成功；
     * 返回其他值只会被记录日志，不影响广播继续投递其他节点，也不会触发重试。
     */
    int (*recv_msg)(struct vmm_vmsg_node *node, struct vmm_vmsg *msg);
};

/**
 * @brief 虚拟消息节点
 * @details 域内的一个消息端点，拥有唯一地址；创建时通过 head 和 domain_head
 *          分别挂入全局节点链表和所属域的节点链表。
 */
struct vmm_vmsg_node {
    uint32_t      addr;                      /**< 节点地址，在全部节点中唯一 */
    double_list_t head;                      /**< 全局节点链表的链表节点 */
    double_list_t domain_head;               /**< 所属域 node_list 的链表节点 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 节点名称，在全部节点中唯一 */
    uint32_t      max_data_len;              /**< 可接收消息的最大载荷长度（字节） */
    void *private;                           /**< 节点私有数据，虚拟消息子系统不访问 */
    atomic_t                  is_ready;      /**< 就绪标志，原子访问；新建节点初始为未就绪 */
    struct vmm_vmsg_domain   *domain;        /**< 所属消息域，创建时确定且此后不再改变 */
    struct vmm_vmsg_node_ops *ops;           /**< 节点操作接口，创建时必须非 NULL */
};

/**
 * @brief 增加虚拟消息引用计数
 * @param msg 虚拟消息指针；为 NULL 时直接返回
 */
void vmm_vmsg_ref(struct vmm_vmsg *msg);

/**
 * @brief 减少虚拟消息引用计数
 * @details 引用计数降为 0 时依次调用消息的 free_data 和 free_hdr 回调
 *          完成资源释放。
 * @param msg 虚拟消息指针；为 NULL 时直接返回
 */
void vmm_vmsg_dref(struct vmm_vmsg *msg);

/**
 * @brief 使用外部数据缓冲区创建虚拟消息
 * @details 仅分配消息头，载荷缓冲区由调用者提供且不复制；消息头的释放
 *          回调固定为子系统内部的释放函数，载荷的释放方式由调用者通过
 *          free_data 指定。本函数不做任何参数合法性检查。
 * @param dst 目标节点地址
 * @param src 源节点地址
 * @param local 本地地址
 * @param data 外部载荷缓冲区指针
 * @param len 载荷长度（字节）
 * @param private 私有数据指针
 * @param free_data 载荷释放回调，引用计数为 0 时调用；可为 NULL
 * @return 成功返回虚拟消息指针，消息头分配失败返回 NULL
 */
struct vmm_vmsg *vmm_vmsg_alloc_ext(
    uint32_t dst, uint32_t src, uint32_t local, void *data, size_t len, void *private, void (*free_data)(struct vmm_vmsg *));

/**
 * @brief 从堆中分配虚拟消息及载荷缓冲区
 * @details len 为 0 时直接返回 NULL；载荷缓冲区分配后内容未初始化。
 *          若消息头分配失败，会释放已分配的载荷缓冲区。
 * @param dst 目标节点地址
 * @param src 源节点地址
 * @param local 本地地址
 * @param len 载荷长度（字节），必须非 0
 * @param private 私有数据指针
 * @return 成功返回虚拟消息指针，载荷或消息头分配失败返回 NULL
 */
struct vmm_vmsg *vmm_vmsg_alloc(uint32_t dst, uint32_t src, uint32_t local, size_t len, void *private);

/**
 * @brief 释放虚拟消息引用
 * @details 等价于 vmm_vmsg_dref()，引用计数为 0 时回收消息。
 * @param msg 虚拟消息指针；可为 NULL
 */
static inline void vmm_vmsg_free(struct vmm_vmsg *msg)
{
    vmm_vmsg_dref(msg);
}

/**
 * @brief 创建虚拟消息域
 * @details 域名在全部域中必须唯一，超长部分会被截断。域创建成功后向
 *          通知器链发送 VMM_VMSG_EVENT_CREATE_DOMAIN 事件。
 * @param name 域名，必须非 NULL
 * @param private 域私有数据指针
 * @return 成功返回虚拟消息域指针；name 为 NULL、域名已存在或分配失败
 *         返回 NULL
 */
struct vmm_vmsg_domain *vmm_vmsg_domain_create(const char *name, void *private);

/**
 * @brief 销毁虚拟消息域
 * @details 先向通知器链发送 VMM_VMSG_EVENT_DESTROY_DOMAIN 事件，再检查
 *          域内是否还有节点，因此即使后续销毁失败，该事件也已发出。
 * @param domain 待销毁的虚拟消息域指针
 * @return 成功返回 VMM_OK；domain 为 NULL 返回 VMM_ERR_INVALID；域内仍有
 *         节点返回 VMM_ERR_BUSY；在全局域链表中找不到该域返回 VMM_ERR_NOTAVAIL
 */
int vmm_vmsg_domain_destroy(struct vmm_vmsg_domain *domain);

/**
 * @brief 从指定域开始遍历虚拟消息域
 * @details 遍历期间持有全局域锁，回调中不得再调用会获取该锁的接口。
 * @param start 起始域，遍历从该域开始（含）；为 NULL 时从第一个域开始
 * @param data 传递给回调的用户数据
 * @param fn 遍历回调，返回非 0 时停止遍历
 * @return 返回最后一次回调的返回值；回调全部返回 0 时返回 VMM_OK；
 *         fn 为 NULL 返回 VMM_ERR_INVALID。start 不为 NULL 且不在链表中时
 *         不调用任何回调并返回 VMM_OK
 */
int vmm_vmsg_domain_iterate(struct vmm_vmsg_domain *start, void *data, int (*fn)(struct vmm_vmsg_domain *, void *));

/**
 * @brief 按名称查找虚拟消息域
 * @param name 域名
 * @return 找到返回虚拟消息域指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_vmsg_domain *vmm_vmsg_domain_find(const char *name);

/**
 * @brief 获取消息域的数量
 * @return 当前全局域链表中的域数量
 */
uint32_t vmm_vmsg_domain_count(void);

/**
 * @brief 遍历指定域内的虚拟消息节点
 * @details 遍历期间持有 domain->node_lock，回调中不得再调用会获取该锁的接口。
 * @param domain 目标虚拟消息域，必须非 NULL
 * @param start 起始节点，遍历从该节点开始（含）；为 NULL 时从第一个节点开始
 * @param data 传递给回调的用户数据
 * @param fn 遍历回调，返回非 0 时停止遍历
 * @return 返回最后一次回调的返回值；回调全部返回 0 时返回 VMM_OK；
 *         domain 或 fn 为 NULL 返回 VMM_ERR_INVALID。start 不为 NULL 且不在
 *         域内时不调用任何回调并返回 VMM_OK
 */
int vmm_vmsg_domain_node_iterate(struct vmm_vmsg_domain *domain, struct vmm_vmsg_node *start, void *data, int (*fn)(struct vmm_vmsg_node *, void *));

/**
 * @brief 获取消息域的名称
 * @param domain 虚拟消息域指针
 * @return 返回消息域名称；domain 为 NULL 返回 NULL
 */
const char *vmm_vmsg_domain_get_name(struct vmm_vmsg_domain *domain);

/**
 * @brief 创建虚拟消息节点
 * @details 节点名称在全部节点中必须唯一，超长部分会被截断；新节点初始为
 *          未就绪。地址处理规则：
 *          - addr 为 VMM_VMSG_NODE_ADDR_ANY 时，由 IDA 从
 *            VMM_VMSG_NODE_ADDR_MIN（含）开始自动分配空闲地址；
 *          - addr 大于 VMM_VMSG_NODE_ADDR_MIN 时，必须分配到该确切地址；
 *          - addr 小于或等于 VMM_VMSG_NODE_ADDR_MIN 时创建失败。
 *          创建成功后节点被加入全局节点链表和所属域，并向通知器链发送
 *          VMM_VMSG_EVENT_CREATE_NODE 事件。
 * @param name 节点名称，必须非 NULL
 * @param addr 节点地址，或 VMM_VMSG_NODE_ADDR_ANY
 * @param max_data_len 节点可接收消息的最大载荷长度（字节）
 * @param ops 节点操作接口，必须非 NULL
 * @param domain 节点所属消息域；为 NULL 时使用默认域 "vmsg_default"
 * @param private 节点私有数据指针
 * @return 成功返回虚拟消息节点指针；参数非法、名称重复、地址非法或
 *         分配失败返回 NULL
 */
struct vmm_vmsg_node *vmm_vmsg_node_create(
    const char *name, uint32_t addr, uint32_t max_data_len, struct vmm_vmsg_node_ops *ops, struct vmm_vmsg_domain *domain, void *private);

/**
 * @brief 销毁虚拟消息节点
 * @details 若节点当前处于就绪状态，先把就绪标志原子清零，并异步通知域内
 *          其他就绪节点该节点已下线；通知入队失败时销毁中止。随后发送
 *          VMM_VMSG_EVENT_DESTROY_NODE 事件，把节点从全局链表和所属域中
 *          摘除、归还地址并释放内存。
 * @param node 待销毁的虚拟消息节点指针
 * @return 成功返回 VMM_OK；node 为 NULL 返回 VMM_ERR_INVALID；下线通知
 *         入队失败时返回对应错误码，此时节点不会被销毁
 */
int vmm_vmsg_node_destroy(struct vmm_vmsg_node *node);

/**
 * @brief 获取虚拟消息节点的私有上下文
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 节点私有数据指针；node 为 NULL 时返回 NULL
 */
static inline void *vmm_vmsg_node_private(struct vmm_vmsg_node *node)
{
    return (node) ? node->private : NULL;
}

/**
 * @brief 从指定节点开始遍历全局虚拟消息节点链表
 * @details 遍历期间持有全局域锁，回调中不得再调用会获取该锁的接口。
 * @param start 起始节点，遍历从该节点开始（含）；为 NULL 时从第一个节点开始
 * @param data 传递给回调的用户数据
 * @param fn 遍历回调，返回非 0 时停止遍历
 * @return 返回最后一次回调的返回值；回调全部返回 0 时返回 VMM_OK；
 *         fn 为 NULL 返回 VMM_ERR_INVALID。start 不为 NULL 且不在链表中时
 *         不调用任何回调并返回 VMM_OK
 */
int vmm_vmsg_node_iterate(struct vmm_vmsg_node *start, void *data, int (*fn)(struct vmm_vmsg_node *, void *));

/**
 * @brief 按名称查找虚拟消息节点
 * @param name 节点名称
 * @return 找到返回虚拟消息节点指针；name 为 NULL 或未找到返回 NULL
 */
struct vmm_vmsg_node *vmm_vmsg_node_find(const char *name);

/**
 * @brief 获取消息节点的数量
 * @return 当前全局节点链表中的节点数量
 */
uint32_t vmm_vmsg_node_count(void);

/**
 * @brief 异步发送虚拟消息
 * @details 校验参数后把消息的源地址设置为 node->addr，并将投递工作加入
 *          当前 CPU 的 vmsg 工作队列，由工作线程在稍后调用接收回调；入队
 *          时会对消息增加引用，调用者可在本函数返回后释放自己的引用。
 *          目标地址为 VMM_VMSG_NODE_ADDR_ANY 时向域内所有节点广播。
 * @param node 发送方虚拟消息节点指针
 * @param msg 待发送的虚拟消息指针，其 data 和 len 必须非 0
 * @return 成功入队返回 VMM_OK；node 或 msg 为 NULL、节点未关联消息域、
 *         消息字段非法、目标地址等于发送方地址或小于 VMM_VMSG_NODE_ADDR_MIN
 *         时返回 VMM_ERR_INVALID；工作项分配失败返回 VMM_ERR_NOMEM
 */
int vmm_vmsg_node_send(struct vmm_vmsg_node *node, struct vmm_vmsg *msg);

/**
 * @brief 快速发送虚拟消息
 * @details 优先在调用者上下文中持有 domain->node_lock 直接调用接收回调。
 *          广播时会向所有就绪且长度不超过 max_data_len 的节点尝试投递，
 *          即使 can_recv_msg 返回 false 也不重试；单播目标暂时不可接收
 *          （can_recv_msg 返回 false）时自动退化为 vmm_vmsg_node_send()
 *          的异步投递。接收回调返回的错误只记录日志。目标节点未提供
 *          can_recv_msg/recv_msg 时，该节点被静默跳过。
 * @param node 发送方虚拟消息节点指针
 * @param msg 待发送的虚拟消息指针，其 data 和 len 必须非 0
 * @return 完成直接投递或成功转入异步队列返回 VMM_OK；参数非法返回
 *         VMM_ERR_INVALID；异步入队失败返回 VMM_ERR_NOMEM
 */
int vmm_vmsg_node_send_fast(struct vmm_vmsg_node *node, struct vmm_vmsg *msg);

/**
 * @brief 启动（或续期）延迟传输调度
 * @details 每次调用都会递增 sched_count；只有从 0 变为 1 的这次调用会把
 *          调度器挂入当前 CPU 的延迟链表，由 vmsg 工作线程调用 xfer。
 * @param lazy 延迟传输调度器指针，node 和 xfer 必须非 NULL
 * @return 本次调用成功入队返回 VMM_OK；此前已有待处理调度（计数已大于 0）
 *         返回 VMM_ERR_BUSY；参数非法返回 VMM_ERR_INVALID；入队失败返回
 *         对应错误码
 */
int vmm_vmsg_node_start_lazy(struct vmm_vmsg_node_lazy *lazy);

/**
 * @brief 停止延迟传输调度
 * @details 从在线 CPU 的延迟链表中强制移除该调度器并清零 sched_count，
 *          使工作线程不再重新调度其 xfer；已在执行中的一次 xfer 调用
 *          不受影响。
 * @param lazy 延迟传输调度器指针，node 和 xfer 必须非 NULL
 * @return 参数合法时返回 VMM_OK；参数非法返回 VMM_ERR_INVALID
 */
int vmm_vmsg_node_stop_lazy(struct vmm_vmsg_node_lazy *lazy);

/**
 * @brief 将虚拟消息节点标记为就绪
 * @details 仅在该节点此前未就绪时生效：原子地设置就绪标志，并异步通知
 *          域内其他就绪节点以及本节点。
 * @param node 虚拟消息节点指针；为 NULL 时直接返回
 * @note 通知工作项入队失败会触发 BUG_ON。
 */
void vmm_vmsg_node_ready(struct vmm_vmsg_node *node);

/**
 * @brief 将虚拟消息节点标记为未就绪
 * @details 仅在该节点此前已就绪时生效：原子地清除就绪标志，并异步通知
 *          域内其他就绪节点。
 * @param node 虚拟消息节点指针；为 NULL 时直接返回
 * @note 通知工作项入队失败会触发 BUG_ON。
 */
void vmm_vmsg_node_notready(struct vmm_vmsg_node *node);

/**
 * @brief 检查虚拟消息节点是否就绪
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 已就绪返回 TRUE；未就绪或 node 为 NULL 返回 FALSE
 */
bool vmm_vmsg_node_is_ready(struct vmm_vmsg_node *node);

/**
 * @brief 获取消息节点的名称
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 返回节点名称；node 为 NULL 返回 NULL
 */
const char *vmm_vmsg_node_get_name(struct vmm_vmsg_node *node);

/**
 * @brief 获取虚拟消息节点的地址
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 返回节点地址；node 为 NULL 返回 VMM_VMSG_NODE_ADDR_ANY
 */
uint32_t vmm_vmsg_node_get_addr(struct vmm_vmsg_node *node);

/**
 * @brief 获取消息节点的最大数据长度
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 返回最大载荷长度（字节）；node 为 NULL 返回 0
 */
uint32_t vmm_vmsg_node_get_max_data_len(struct vmm_vmsg_node *node);

/**
 * @brief 获取虚拟消息节点所属的消息域
 * @param node 虚拟消息节点指针；可为 NULL
 * @return 所属消息域指针；node 为 NULL 返回 NULL
 */
struct vmm_vmsg_domain *vmm_vmsg_node_get_domain(struct vmm_vmsg_node *node);

#endif /* __VMM_VMSG_H__ */
