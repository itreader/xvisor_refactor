/**
 * Copyright (c) 2010 Himanshu Chauhan.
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
 * @file netdevice.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Pranav Sawargaonkar <pranav.sawargaonkar@gmail.com>
 * @brief Network Device framework header
 */

/**
 * @file netdevice.h
 * @brief Linux 网络设备（net_device）兼容层
 *
 * @details 把驱动侧熟悉的 net_device 模型接到 Xvisor 的 vmm_netport 与
 *          vmm_netswitch 上：设备对象里既保存驱动私有数据 private，也保存
 *          交换端口句柄 nsw_private 与 VMM 设备对象 vmm_dev；Linux 的
 *          链路状态标志在这里换成四个状态位 NETDEV_UNINITIALIZED、
 *          NETDEV_REGISTERED、NETDEV_OPEN、NETDEV_TX_ALLOWED，链路通断
 *          另用 link_state 表达。本文件的内联几乎都只是对这些位读写：
 *          发送许可只有 NETDEV_TX_ALLOWED 一个位，运行状态只看
 *          NETDEV_OPEN，载波状态只比较 link_state 是否等于
 *          NETDEV_LINK_STATE_PRESENT。接收路径由 netif_rx() 把报文交给
 *          nsw_private 指向的端口，NAPI 一组接口在 drivers/net/dev.c 里
 *          退化成把 poll 回调挂到端口的懒转移机制上。多队列尚未实现，
 *          设备内只内嵌一个 netdev_queue；队列停启、加锁与发送调度相关的
 *          四个内联函数体整段留在零恒假预处理分支里，实际是空操作。
 */
#ifndef __LINUX_NETDEVICE_H_
#define __LINUX_NETDEVICE_H_

#include <net/vmm_net.h>
#include <net/vmm_netport.h>
#include <net/vmm_netswitch.h>
#include <net/vmm_protocol.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_types.h>

#include <linux/device.h>
#include <linux/interrupt.h>
#include <linux/skbuff.h>
#include <uapi/linux/if.h>
#include <uapi/linux/if_ether.h>

#define MAX_NETDEV_NAME_LEN 32
#define MAX_NDEV_HW_ADDRESS 32

#define net_ratelimit()     1
#define NETIF_MSG_LINK      0

enum netdev_status {
    NETDEV_UNINITIALIZED = 0x1,
    NETDEV_REGISTERED    = 0x2,
    NETDEV_OPEN          = 0x4,
    NETDEV_TX_ALLOWED    = 0x8,
};

enum netdev_link_state {
    NETDEV_STATE_NOCARRIER = 0,
    NETDEV_LINK_STATE_PRESENT,
};

/* Driver transmit return codes */
enum netdev_tx {
    NETDEV_TX_OK = 0,      /* driver took care of packet */
    NETDEV_TX_BUSY,        /* driver tx path was busy*/
    NETDEV_TX_LOCKED = -1, /* driver tx lock was already taken */
};

typedef enum netdev_tx netdev_tx_t;

struct phy_device;
struct net_device;

struct netdev_queue {
    struct net_device *ndev;
};

struct net_device_ops {
    int (*ndo_init)(struct net_device *ndev);
    int (*ndo_open)(struct net_device *ndev);
    int (*ndo_stop)(struct net_device *ndev);
    int (*ndo_start_xmit)(struct sk_buff *buf, struct net_device *ndev);
    int (*ndo_validate_addr)(struct net_device *dev);
    void (*ndo_tx_timeout)(struct net_device *dev);
    int (*ndo_do_ioctl)(struct net_device *dev, struct ifreq *ifr, int cmd);
    int (*ndo_change_mtu)(struct net_device *dev, int new_mtu);
};

struct net_device_stats {
    uint64_t rx_packets; /* total packets received  */
    uint64_t tx_packets; /* total packets transmitted   */
    uint64_t rx_bytes;   /* total bytes received        */
    uint64_t tx_bytes;   /* total bytes transmitted */
    uint64_t rx_errors;  /* bad packets received        */
    uint64_t tx_errors;  /* packet transmit problems    */
    uint64_t rx_dropped; /* no space in linux buffers   */
    uint64_t tx_dropped; /* no space available in linux  */
    uint64_t multicast;  /* multicast packets received  */
    uint64_t collisions;

    /* detailed rx_errors: */
    uint64_t rx_length_errors;
    uint64_t rx_over_errors;   /* receiver ring buff overflow  */
    uint64_t rx_crc_errors;    /* recved pkt with crc error */
    uint64_t rx_frame_errors;  /* recv'd frame alignment error */
    uint64_t rx_fifo_errors;   /* recv'r fifo overrun       */
    uint64_t rx_missed_errors; /* receiver missed packet    */

    /* detailed tx_errors */
    uint64_t tx_aborted_errors;
    uint64_t tx_carrier_errors;
    uint64_t tx_fifo_errors;
    uint64_t tx_heartbeat_errors;
    uint64_t tx_window_errors;

    /* for cslip etc */
    uint64_t rx_compressed;
    uint64_t tx_compressed;
};

struct net_device {
    char                         name[MAX_NETDEV_NAME_LEN];
    vmm_device_t                *dev;
    const struct net_device_ops *netdev_ops;
    const struct ethtool_ops    *ethtool_ops;
    uint32_t                     state;
    uint32_t                     link_state;
    void *private;                       /* Driver specific private data */
    void                   *nsw_private; /* VMM virtual packet switching layer
                                          * specific private data.
                                          */
    void                   *net_private; /* VMM specific private data -
                                          * Usecase is currently undefined
                                          */
    unsigned char           dev_addr[MAX_NDEV_HW_ADDRESS];
    uint32_t                hw_addr_len;
    uint32_t                mtu;
    uint32_t                flags;
    uint64_t                last_rx;
    uint32_t                irq;
    physical_addr_t         base_addr;
    unsigned char           dma; /* DMA channel     */
    struct net_device_stats stats;
    struct phy_device      *phydev;
    uint64_t                trans_start;
    int                     watchdog_timeo;

    vmm_device_t       *vmm_dev;
    struct netdev_queue _tx;
};

/*
 * Structure for NAPI scheduling similar to tasklet but with weighting
 */
struct napi_struct {
#if 0
    /* The poll_list must only be managed by the entity which
     * changes the state of the NAPI_STATE_SCHED bit.  This means
     * whoever atomically sets that bit can add this napi_struct
     * to the per-cpu poll_list, and whoever clears that bit
     * can remove from the list right before clearing the bit.
     */
    list_head_t poll_list;

    uint64_t        state;
    int         weight;
    uint32_t        gro_count;
#endif /* 0 */
    int (*poll)(struct napi_struct *, int);
#if 0
#ifdef CONFIG_NETPOLL
    spinlock_t      poll_lock;
    int         poll_owner;
#endif
#endif /* 0 */
    struct net_device *dev;
#if 0
    struct sk_buff      *gro_list;
    struct sk_buff      *skb;
    list_head_t dev_list;
    struct hlist_node   napi_hash_node;
    uint32_t        napi_id;
#else  /* 0 */
    struct vmm_netport_lazy lazy;
#endif /* 0 */
};

enum gro_result {
    GRO_MERGED,
    GRO_MERGED_FREE,
    GRO_HELD,
    GRO_NORMAL,
    GRO_DROP,
};
typedef enum gro_result gro_result_t;

#define NETDEV_ALIGN 32

#include <linux/ethtool.h>

/* No harm in enabling these debug messages. */
/**
 * @brief 网卡上电调试开关：恒为真
 *
 * 本层把大多数 netif_msg_* 调试宏折叠成常量，展开结果与传入的驱动私有
 * 数据无关，因此这些调试信息无法在运行期关闭。
 */
#define netif_msg_ifup(db)      1
#define netif_msg_ifdown(db)    1
#define netif_msg_timer(db)     1
#define netif_msg_rx_err(db)    1
#define netif_msg_tx_err(db)    1

/* These debug messages will throw too may prints, disabling them by default */
/**
 * @brief 中断调试开关：恒为假
 *
 * 中断、发送完成、接收状态与入队四类调试信息打印量太大，这里默认折叠成
 * 常量 0，相关打印在编译期即被消掉。
 */
#define netif_msg_intr(db)      0
#define netif_msg_tx_done(db)   0
#define netif_msg_rx_status(db) 0
#define netif_msg_tx_queued(db) 0

/**
 * @brief 查询设备链路载波是否存在
 *
 * 只把 dev->link_state 与 NETDEV_LINK_STATE_PRESENT 比较，不读端口状态、
 * 不调物理层，也不检查入参是否为空指针。
 *
 * @param[in] dev 目标网络设备
 *
 * @return 载波存在返回 1，否则返回 0
 */
static inline int netif_carrier_ok(const struct net_device *dev)
{
    if (dev->link_state == NETDEV_LINK_STATE_PRESENT) {
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief 宣告设备链路载波出现
 *
 * 仅把 link_state 写成 NETDEV_LINK_STATE_PRESENT，既不通知 vmm_netport，
 * 也不触发驱动的 ndo_open 回调。
 *
 * @param[in] dev 目标网络设备
 */
static inline void netif_carrier_on(struct net_device *dev)
{
    dev->link_state = NETDEV_LINK_STATE_PRESENT;
}

/**
 * @brief 宣告设备链路载波丢失
 *
 * 把 link_state 写成 NETDEV_STATE_NOCARRIER；不清 NETDEV_OPEN，所以
 * netif_running() 的结果与本函数无关。
 *
 * @param[in] dev 目标网络设备
 */
static inline void netif_carrier_off(struct net_device *dev)
{
    dev->link_state = NETDEV_STATE_NOCARRIER;
}

/**
 * @brief 打开设备的发送许可
 *
 * 在 state 上以按位或方式置起 NETDEV_TX_ALLOWED，此外没有任何副作用，
 * 不会主动把设备交给发送调度。
 *
 * @param[in] dev 目标网络设备
 */
static inline void netif_start_queue(struct net_device *dev)
{
    dev->state |= NETDEV_TX_ALLOWED;
}

/**
 * @brief 关闭设备的发送许可
 *
 * 用取反掩码从 state 中清掉 NETDEV_TX_ALLOWED 一个位，其余状态位原样
 * 保留；本层没有 Linux 那种按队列独立的停止位。
 *
 * @param[in] dev 目标网络设备
 */
static inline void netif_stop_queue(struct net_device *dev)
{
    dev->state &= ~NETDEV_TX_ALLOWED;
}

/**
 * @brief 恢复设备的发送许可
 *
 * 实现与 netif_start_queue() 逐字相同：只置起 NETDEV_TX_ALLOWED，
 * 不会把设备重新挂进任何发送调度队列。
 *
 * @param[in] dev 目标网络设备
 *
 * @note 缺少 Linux 版本唤醒队列后的重新调度动作，只靠置位无法让已经
 *       停住的队列再次被触发发送。属代码现状，本批仅登记不改。
 */
static inline void netif_wake_queue(struct net_device *dev)
{
    dev->state |= NETDEV_TX_ALLOWED;
}

/**
 * @brief 查询设备发送许可是否被停住
 *
 * 测 NETDEV_TX_ALLOWED 位：该位置起说明允许发送，返回 0；该位为 0
 * 才认为队列处于停止状态。
 *
 * @param[in] dev 目标网络设备
 *
 * @return 队列已停止返回 1，仍在允许发送返回 0
 */
static inline int netif_queue_stopped(struct net_device *dev)
{
    if (dev->state & NETDEV_TX_ALLOWED) {
        return 0;
    } else {
        return 1;
    }
}

/**
 * @brief 查询设备是否已经打开
 *
 * 只看 NETDEV_OPEN 位。该位由 netdev_set_link() 在链路置起且驱动的
 * ndo_open 返回成功后写入，链路断开或 ndo_open 失败时清掉。
 *
 * @param[in] dev 目标网络设备
 *
 * @return 设备已打开返回真，否则返回假
 */
static inline bool netif_running(struct net_device *dev)
{
    if (dev->state & NETDEV_OPEN) {
        return true;
    }

    return false;
}

/* Multi-queue is not managed yet */
/**
 * @brief 唤醒设备所有发送队列（退化为单队列版本）
 *
 * 展开为对 netif_wake_queue(dev) 的调用，只置设备的一个状态位；
 * 多队列尚未实现，因此没有逐队列遍历。
 */
#define netif_tx_wake_all_queues(dev)  netif_wake_queue(dev)
/**
 * @brief 启动设备所有发送队列（退化为单队列版本）
 *
 * 展开结果与 netif_start_queue(dev) 相同，同样只置 NETDEV_TX_ALLOWED。
 */
#define netif_tx_start_all_queues(dev) netif_start_queue(dev)

/**
 * @brief 判断设备是否仍注册在系统里
 *
 * 测 NETDEV_REGISTERED 位：register_netdev() 置起它，netdev_unregister()
 * 清掉它。返回值是该位与 state 相与的结果，非零即真，并不保证等于 1。
 *
 * @param[in] dev 目标网络设备
 *
 * @return 设备仍在系统中返回真，已摘除返回假
 */
static inline bool netif_device_present(struct net_device *dev)
{
    return (NETDEV_REGISTERED & dev->state);
}

/**
 * @brief 按以太网默认值初始化设备的地址长度与 MTU
 *
 * 只写两个字段：hw_addr_len 置为 ETH_ALEN、mtu 置为 ETH_DATA_LEN。
 * Linux 版本还会设置的报文类型、设备标志、头部组装与组播过滤等一概没有
 * 对应动作，私有数据与交换端口也不涉及。
 *
 * @param[in] dev 待初始化的网络设备
 */
static inline void ether_setup(struct net_device *dev)
{
    dev->hw_addr_len = ETH_ALEN;
    dev->mtu         = ETH_DATA_LEN;
}

/**
 * @brief 校验并设置以太网设备的 MTU
 *
 * 下界用字面量 68（IPv4 最小报文长度），上界用 ETH_DATA_LEN，两端都算
 * 合法；只有落在闭区间内才把 new_mtu 写入 dev->mtu。
 *
 * @param[in] dev     目标网络设备
 * @param[in] new_mtu 请求的新 MTU，为负数时同样落进下界不满足的分支
 *
 * @return 设置成功返回 0，越界返回 -EINVAL
 */
static inline int eth_change_mtu(struct net_device *dev, int new_mtu)
{
    if (new_mtu < 68 || new_mtu > ETH_DATA_LEN) {
        return -EINVAL;
    }

    dev->mtu = new_mtu;
    return 0;
}

/**
 * @brief 保存驱动私有数据指针
 *
 * 设备指针与私有指针两者都非空才写入 ndev->private；任一为空则静默返回，
 * 不报错也不清空原有值。
 *
 * @param[in] ndev    目标网络设备
 * @param[in] private 驱动自己的私有数据，本层不管理其生命周期
 */
static inline void netdev_set_private(struct net_device *ndev, void *private)
{
    if (ndev && private) {
        ndev->private = private;
    }
}

/**
 * @brief 取回驱动私有数据指针
 *
 * @param[in] ndev 目标网络设备，允许为空
 *
 * @return 设备非空时返回其 private 字段，设备为空时返回空指针
 */
static inline void *netdev_private(struct net_device *ndev)
{
    if (ndev) {
        return ndev->private;
    }

    return NULL;
}

/**
 * @brief 把收到的报文交给虚拟包交换层
 *
 * 从 dev->nsw_private 取出注册阶段建立的 vmm_netport：端口为空时用
 * vmm_printf() 打印函数名与设备名、调用 m_freem() 释放整条报文链并返回
 * VMM_ERR_INVALID；端口有效时调用 vmm_port2switch_xfer_mbuf() 把报文送进
 * 该端口所属的 netswitch 并返回 VMM_OK。设备指针与报文指针本身都不做
 * 空检查，报文的归属在本函数内发生转移。
 *
 * @param[in] mb  收到的报文，所有权转交交换层或在本函数内释放
 * @param[in] dev 收到该报文的网络设备，需已完成注册
 *
 * @return 成功转交返回 VMM_OK，设备没有挂交换端口返回 VMM_ERR_INVALID
 */
static inline int netif_rx(struct sk_buff *mb, struct net_device *dev)
{
    struct vmm_netport *port = dev->nsw_private;

    if (!port) {
        vmm_printf("%s Net dev %s has no switch attached\n", __func__, dev->name);
        m_freem(mb);
        return VMM_ERR_INVALID;
    }

    vmm_port2switch_xfer_mbuf(port, mb);

    return VMM_OK;
}

/**
 * @brief 释放网络设备对象本身
 *
 * 只调用 vmm_free() 归还 net_device 占用的内存：不先注销设备，也不释放
 * private、nsw_private、vmm_dev 等附属对象，端口与驱动私有数据是否回收
 * 完全由调用方负责。
 *
 * @param[in] dev 先前分配得到的网络设备
 */
static inline void free_netdev(struct net_device *dev)
{
    vmm_free(dev);
}

/**
 * @brief 取设备的发送队列对象
 *
 * 多队列尚未实现：不论 index 为何值都返回设备内唯一内嵌的 _tx 成员地址，
 * index 参数不参与任何计算或校验。
 *
 * @param[in] dev   目标网络设备
 * @param[in] index 队列编号，本层忽略不用
 *
 * @return 指向 dev 内嵌 _tx 队列对象的指针
 *
 * @note struct netdev_queue 只有回指设备的 ndev 字段，而本仓从未给
 *       _tx.ndev 赋值，依赖该字段的 netif_tx_stop_queue() 等接口会
 *       解引用空指针。属代码现状，本批仅登记不改。
 */
static inline struct netdev_queue *netdev_get_tx_queue(struct net_device *dev, uint32_t index)
{
    return &dev->_tx;
}

/**
 * @brief 停止一个发送队列的发送许可
 *
 * 取出 dev_queue->ndev 后转调 netif_stop_queue()，即清掉该设备的
 * NETDEV_TX_ALLOWED 位；队列对象自身不记录停止状态。
 *
 * @param[in] dev_queue 待停止的发送队列，其 ndev 必须指向有效设备
 */
static inline void netif_tx_stop_queue(struct netdev_queue *dev_queue)
{
    netif_stop_queue(dev_queue->ndev);
}

/**
 * @brief 恢复一个发送队列的发送许可
 *
 * 取出 dev_queue->ndev 后转调 netif_wake_queue()，与停止接口对称，
 * 同样只改设备的一个状态位而不做发送调度。
 *
 * @param[in] dev_queue 待唤醒的发送队列，其 ndev 必须指向有效设备
 */
static inline void netif_tx_wake_queue(struct netdev_queue *dev_queue)
{
    netif_wake_queue(dev_queue->ndev);
}

/**
 * @brief 链路调试开关：恒为假
 *
 * 展开为常量 0，与驱动私有数据结构无关。
 */
#define netif_msg_link(x)          0
/**
 * @brief 把 VMM 设备对象挂到网络设备上
 *
 * 展开成一条赋值表达式 ndev->vmm_dev = (void *)pdev，本身不带分号也不做
 * 空检查；pdev 由调用方保证是 vmm_device_t 对象，注册阶段会用它的设备树
 * 节点查找要挂接的 netswitch。
 */
#define SET_NETDEV_DEV(ndev, pdev) ndev->vmm_dev = (void *)pdev
/**
 * @brief 注销网络设备的别名宏
 *
 * 直接展开为 netdev_unregister(ndev)，语义与该函数一致：只清状态位，
 * 不停设备也不摘端口。
 */
#define unregister_netdev(ndev)    netdev_unregister(ndev)

/**
 * @brief 分配并初始化一个尚未注册的网络设备
 *
 * 实现在 drivers/net/netdevice.c：先用 vmm_zalloc() 取得全零的
 * net_device，再用 strlcpy() 拷入设备名；名字被截断时立即 vmm_free()
 * 回收并返回空指针，成功后把 state 置为 NETDEV_UNINITIALIZED。
 * 不分配驱动私有数据，也不建立交换端口。
 *
 * @param[in] name 设备名，长度上限为 MAX_NETDEV_NAME_LEN
 *
 * @return 成功返回新设备对象，内存不足或设备名过长返回空指针
 */
struct net_device *netdev_alloc(const char *name);

/**
 * @brief 按 Linux 签名声明的多队列设备分配接口（本仓没有实现）
 *
 * 参数含义沿用 Linux：sizeof_private 是驱动私有数据字节数，name 是设备名
 * 模板，name_assign_type 说明名字来源，setup 是分配完成后的初始化回调，
 * txqs 与 rxqs 是收发队列个数；本层设备只有一个内嵌发送队列，因此即便
 * 有实现也无法支持多队列。
 *
 * @param[in] sizeof_private   驱动私有数据字节数
 * @param[in] name             设备名模板
 * @param[in] name_assign_type 设备名来源类型
 * @param[in] setup            分配完成后执行的初始化回调
 * @param[in] txqs             发送队列个数
 * @param[in] rxqs             接收队列个数
 *
 * @return 按声明应返回新设备或空指针
 *
 * @note 整个源码树只有这条声明，没有定义，任何调用都会在链接期失败。
 *       属代码现状，本批仅登记不改。
 */
struct net_device *alloc_netdev_mqs(
    int sizeof_private, const char *name, unsigned char name_assign_type, void (*setup)(struct net_device *), uint32_t txqs, uint32_t rxqs);

/**
 * @brief 注册网络设备并建立其交换端口
 *
 * 实现在 drivers/net/netdevice.c：入参为空直接返回 VMM_ERR_FAIL；
 * 若驱动提供了 ndo_init 则先执行，失败时原样返回其错误码且不改动状态位；
 * 成功后清 NETDEV_UNINITIALIZED、置 NETDEV_REGISTERED，再分配
 * vmm_netport、把设备的 mtu 与 MAC 拷进端口、填好 link_changed、
 * can_receive、switch2port_xfer 三个回调并把端口的 private 指回设备，
 * 注册端口后按设备树的 switch 属性（没有该属性时用默认 netswitch）
 * 把端口挂到交换机上。
 *
 * @param[in] ndev 已填好 netdev_ops 与 mtu、dev_addr 的网络设备
 *
 * @return 成功返回 VMM_OK，设备为空返回 VMM_ERR_FAIL，驱动初始化或
 *         端口分配失败返回相应错误码
 *
 * @note NETDEV_REGISTERED 在端口注册之前就已置起，端口分配失败时不会
 *       回滚，设备会停留在「已注册但没有端口」的状态。
 *       属代码现状，本批仅登记不改。
 */
int register_netdev(struct net_device *ndev);

/**
 * @brief 注销网络设备
 *
 * 实现在 drivers/net/netdevice.c：入参为空返回 VMM_ERR_FAIL，否则只在
 * state 中清掉 NETDEV_REGISTERED 与 NETDEV_TX_ALLOWED 两个位。
 * 宏 unregister_netdev() 即转发到本函数。
 *
 * @param[in] ndev 待注销的网络设备
 *
 * @return 成功返回 VMM_OK，设备为空返回 VMM_ERR_FAIL
 *
 * @note 不调用驱动的 ndo_stop，也不把端口从 netswitch 摘除或释放
 *       vmm_netport，之后若继续收包仍会走发送回调。
 *       属代码现状，本批仅登记不改。
 */
int netdev_unregister(struct net_device *ndev);

/**
 * @brief 端口链路状态变化时同步设备的打开状态
 *
 * 作为 vmm_netport 的 link_changed 回调注册：把 port->private 当作
 * net_device，端口标志含 VMM_NETPORT_LINK_UP 时调用驱动的 ndo_open()，
 * 返回 0 才置 NETDEV_OPEN，非 0 则清掉该位；链路未置起时调用 ndo_stop()
 * 并清 NETDEV_OPEN。
 *
 * @param[in] port 状态发生变化的交换端口，其 private 必须指回设备
 *
 * @note 本函数不写 link_state，因此 netif_carrier_ok() 反映不了链路通断。
 *       属代码现状，本批仅登记不改。
 */
void               netdev_set_link(struct vmm_netport *port);
/**
 * @brief 判断设备当前能否接收报文
 *
 * 作为端口的 can_receive 回调：把 port->private 当作 net_device，
 * 判据只有 netif_queue_stopped() 一项，即发送许可被停住时拒绝接收。
 *
 * @param[in] port 询问接收能力的交换端口
 *
 * @return 可以接收返回 1，队列已停止返回 0
 */
int                netdev_can_receive(struct vmm_netport *port);
/**
 * @brief 把交换层下发的报文交给驱动的发送入口
 *
 * 作为端口的 switch2port_xfer 回调：从 port->private 取回设备；若报文是
 * 非线性链（m_next 非空），先取 dev->mtu 与 m_pktlen 的较小值作为长度，
 * 用 vmm_malloc() 分配堆缓冲、m_copydata() 线性化拷贝、m_freem() 释放
 * 原链，再用 MGETHDR 与 MEXTADD 组装一个新的报文头挂上拷贝结果；
 * 最后调用 ndo_start_xmit() 投递给驱动。
 *
 * @param[in] port 目标端口，其 private 必须指回网络设备
 * @param[in] mbuf 待投递的报文，非线性时原链在本函数内被释放并重建
 *
 * @return 恒为 VMM_OK
 *
 * @note ndo_start_xmit() 的返回值被丢弃，堆缓冲分配也没有判空，
 *       失败时仍会继续拷贝并投递。属代码现状，本批仅登记不改。
 */
int                netdev_switch2port_xfer(struct vmm_netport *port, struct vmm_mbuf *mbuf);
/**
 * @brief 分配一个以太网设备及其驱动私有数据
 *
 * 实现在 drivers/net/netdevice.c：先 vmm_zalloc() 取得 net_device，
 * 再按 sizeof_private 单独零初始化分配一块内存挂到 private，私有数据
 * 分配失败时回收设备对象并返回空指针，最后把 state 置为
 * NETDEV_UNINITIALIZED。与 ether_setup() 不同，本函数不填 hw_addr_len
 * 与 mtu，需要调用方自行设置。
 *
 * @param[in] sizeof_private 驱动私有数据字节数
 *
 * @return 成功返回新设备，任一分配失败返回空指针
 */
struct net_device *alloc_etherdev(int sizeof_private);

/**
 * @brief 按设备名打印一条指定级别的日志
 *
 * 展开为 do-while 零循环包一次 vmm_lprintf()，把 ndev->name 作为前缀、
 * msg 原样透传为可变参数；宏体末尾自带一个分号，调用点再写分号只会多出
 * 一条空语句。变参宏本身不做级别过滤，也不检查 ndev 是否为空。
 */
#define netdev_msg(level, ndev, msg...)                                                                                                              \
    do {                                                                                                                                             \
        vmm_lprintf(level, ndev->name, msg);                                                                                                         \
    } while (0);

/**
 * @brief 以信息级别打印设备日志
 *
 * 展开为 netdev_msg(VMM_LOGLEVEL_INFO, ndev, msg)，可变参数原样转发。
 */
#define netdev_info(ndev, msg...) netdev_msg(VMM_LOGLEVEL_INFO, ndev, msg)
/**
 * @brief 以错误级别打印设备日志
 *
 * 展开为 netdev_msg(VMM_LOGLEVEL_ERROR, ndev, msg)，可变参数原样转发。
 */
#define netdev_err(ndev, msg...)  netdev_msg(VMM_LOGLEVEL_ERROR, ndev, msg)

/* FIXME: Implement */
/**
 * @brief rtnl 大锁的占位宏（什么都不做）
 *
 * 本层没有实现 rtnl 锁，宏展开为空，因此依赖它保护设备链表与地址变更的
 * 代码在这里完全没有互斥保护；文件里的 FIXME 标注了这一点。
 */
#define rtnl_lock()
/**
 * @brief rtnl 大锁解锁的占位宏（什么都不做）
 *
 * 与 rtnl_lock() 成对出现，同样展开为空。
 */
#define rtnl_unlock()

/**
 * @brief 关闭设备全部发送队列（空实现）
 *
 * 函数体整段位于零恒假预处理分支内，编译后什么都不做：既不遍历队列、
 * 不加队列锁，也不屏蔽软中断。
 *
 * @param[in] dev 目标网络设备，本层忽略不用
 */
static inline void netif_tx_disable(struct net_device *dev)
{
#if 0
    uint32_t i;
    int cpu;

    local_bh_disable();
    cpu = smp_processor_id();

    for (i = 0; i < dev->num_tx_queues; i++) {
        struct netdev_queue *txq = netdev_get_tx_queue(dev, i);

        __netif_tx_lock(txq, cpu);
        netif_tx_stop_queue(txq);
        __netif_tx_unlock(txq);
    }

    local_bh_enable();
#endif /* 0 */
}

/**
 * @brief 解除设备发送侧冻结并重新调度（空实现）
 *
 * 原本的逐队列清冻结位、调用发送队列调度以及释放全局发送锁全部留在
 * 零恒假预处理分支里，实际编出一个不碰 dev 的空函数。
 *
 * @param[in] dev 目标网络设备，本层忽略不用
 */
static inline void netif_tx_unlock(struct net_device *dev)
{
#if 0
    uint32_t i;

    for (i = 0; i < dev->num_tx_queues; i++) {
        struct netdev_queue *txq = netdev_get_tx_queue(dev, i);

        /* No need to grab the _xmit_lock here.  If the
         * queue is not stopped for another reason, we
         * force a schedule.
         */
        clear_bit(__QUEUE_STATE_FROZEN, &txq->state);
        netif_schedule_queue(txq);
    }

    spin_unlock(&dev->tx_global_lock);
#endif /* 0 */
}

/**
 * @brief 以屏蔽软中断的方式获取发送锁（空实现）
 *
 * 屏蔽软中断与取发送锁两步都在零恒假预处理分支里，因此本内联不产生
 * 任何临界区保护。
 *
 * @param[in] dev 目标网络设备，本层忽略不用
 */
static inline void netif_tx_lock_bh(struct net_device *dev)
{
#if 0
    local_bh_disable();
    netif_tx_lock(dev);
#endif /* 0 */
}

/**
 * @brief 释放发送锁并恢复软中断（空实现）
 *
 * 与 netif_tx_lock_bh() 配对存在但同样为空：解锁与恢复软中断的代码
 * 留在零恒假预处理分支里没有启用。
 *
 * @param[in] dev 目标网络设备，本层忽略不用
 */
static inline void netif_tx_unlock_bh(struct net_device *dev)
{
#if 0
    netif_tx_unlock(dev);
    local_bh_enable();
#endif /* 0 */
}

/* Default NAPI poll() weight
 * Device drivers are strongly advised to not use bigger value
 */
/**
 * @brief NAPI 单次轮询的默认预算上限（常量 64）
 *
 * netif_napi_add() 用它判断 weight 是否偏大，只打印告警、不做截断；
 * 实际每次轮询可用的预算来自全局变量 netdev_budget。
 */
#define NAPI_POLL_WEIGHT 64
/**
 * @brief 一次 NAPI 轮询允许处理的报文总数
 *
 * 定义在 drivers/net/dev.c，初值 300；netif_napi_add() 用它初始化每个
 * 上下文的懒转移预算。
 */
extern int netdev_budget;

/**
 * @brief 初始化一个 NAPI 上下文
 *
 * 实现在 drivers/net/dev.c：weight 大于 NAPI_POLL_WEIGHT 时先用
 * pr_err_once() 打印一次告警；随后把 napi->dev 指向设备、napi->poll
 * 指向驱动提供的轮询函数，并以 dev->nsw_private 的端口为对象执行
 * INIT_NETPORT_LAZY()，把预算设为全局 netdev_budget、回调设为内部的
 * 懒转移轮询封装。struct napi_struct 的 weight 成员位于零恒假预处理
 * 分支中，因此 weight 只用于告警判断、并不会被保存。
 * netif_napi_add() 必须在其它 napi 相关接口之前调用。
 *
 * @param[in] dev    与该上下文绑定的网络设备
 * @param[in] napi   待初始化的 NAPI 上下文
 * @param[in] poll   驱动的轮询函数，入参为上下文与本次预算
 * @param[in] weight 单次轮询处理的报文上限，超过 64 会触发告警
 *
 * @note 设备尚无交换端口时仍会以空端口初始化懒转移结构，本函数不报错。
 *       属代码现状，本批仅登记不改。
 */
void netif_napi_add(struct net_device *dev, struct napi_struct *napi, int (*poll)(struct napi_struct *, int), int weight);

/**
 * @brief 摘除一个 NAPI 上下文
 *
 * 实现在 drivers/net/dev.c：只把上下文懒转移结构里的调度计数原子清零，
 * 既不从设备的上下文链表上摘除节点，也不复位 dev 与 poll 指针。
 *
 * @param[in] napi 待摘除的 NAPI 上下文
 */
void netif_napi_del(struct napi_struct *napi);

/**
 * @brief 标记一次 NAPI 轮询结束（内部版本）
 *
 * 实现在 drivers/net/dev.c，函数体整段位于零恒假预处理分支内，编译结果
 * 是空操作：不做断言检查，也不清调度位或把上下文移出轮询链表。
 *
 * @param[in] n NAPI 上下文
 */
void __napi_complete(struct napi_struct *n);
/**
 * @brief 标记一次 NAPI 轮询结束
 *
 * 与 __napi_complete() 一样编成空操作，Linux 版本里的网络轮询服务判断、
 * GRO 刷新以及开关中断保护全部留在零恒假预处理分支中没有启用。
 *
 * @param[in] n NAPI 上下文
 */
void napi_complete(struct napi_struct *n);

/**
 * @brief 阻止 NAPI 继续被调度（空实现）
 *
 * 实现在 drivers/net/dev.c：设置禁止位、自旋等待正在执行的轮询结束、
 * 清除禁止位这套逻辑整段留在零恒假预处理分支里，因此调用后 NAPI
 * 仍可能被懒转移回调触发。
 *
 * @param[in] n NAPI 上下文
 */
void napi_disable(struct napi_struct *n);

/**
 * @brief 恢复 NAPI 调度（空实现）
 *
 * 与 napi_disable() 配对声明，但原本的断言与清除调度位同样留在零恒假
 * 预处理分支里，本函数不产生任何效果。
 *
 * @param[in] n NAPI 上下文
 */
void napi_enable(struct napi_struct *n);

/**
 * @brief 调度一次 NAPI 轮询
 *
 * 实现在 drivers/net/dev.c：取 napi->dev 的 nsw_private 端口，端口为空
 * 或尚未挂到 netswitch 时打印错误并直接返回；否则调用
 * vmm_port2switch_xfer_lazy() 把该上下文的懒转移结构挂进端口队列，
 * 由交换层在合适时机回调 napi->poll。重复调用只是把同一结构再次投递。
 *
 * @param[in] n NAPI 上下文，其 dev 必须已绑定且端口已挂交换机
 */
void napi_schedule(struct napi_struct *n);

/**
 * @brief 以 NAPI 名义接收一个报文
 *
 * 不做任何 GRO 聚合或保持判断，直接调用 netif_rx(skb, napi->dev)
 * 把报文交给设备的交换端口，并原样返回其结果。
 *
 * @param[in] napi 提供 dev 反查的 NAPI 上下文，其 dev 必须已绑定设备
 * @param[in] skb  待接收的报文，所有权交给 netif_rx()
 *
 * @return 实际返回 netif_rx() 的结果，即 VMM_OK 或 VMM_ERR_INVALID
 *
 * @note 返回值被当作 gro_result_t 枚举使用，而 VMM_ERR_INVALID 并不在
 *       该枚举取值范围内，调用方无法区分失败与正常聚合结果。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static inline gro_result_t napi_gro_receive(struct napi_struct *napi, struct sk_buff *skb)
{
    return netif_rx(skb, napi->dev);
}

#endif /* __LINUX_NETDEVICE_H_ */
