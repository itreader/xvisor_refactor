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
 * @file virtio_rpmsg.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于 VirtIO 的 rpmsg 模拟器
 *
 * @details 本文件实现 VirtIO rpmsg 设备：以 RX/TX 两个虚拟队列在宿主机
 *          vmsg 节点与 guest rpmsg 驱动之间搬运消息；guest 侧写入 TX
 *          队列的消息被解析并转发给 vmsg 节点，宿主机侧的消息经 RX 队列
 *          加上 rpmsg 头后回写 guest；同时在节点上下线时按协商的 F_NS
 *          特性向 guest 通告名字空间 CREATE/DESTROY 事件。
 */

#include <libs/mempool.h>
#include <libs/stringlib.h>
#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_rpmsg.h>
#include <vio/vmm_vmsg.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_macros.h>
#include <vmm_modules.h>

#undef DEBUG /* 默认关闭逐条消息的跟踪打印 */

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg) /* 开启 DEBUG 时输出跟踪信息 */
#else
#define DPRINTF(msg...)                 /* 未开启 DEBUG 时为空操作 */
#endif

#define MODULE_DESC                     "VirtIO Rpmsg Emulator"
#define MODULE_AUTHOR                   "Anup Patel"
#define MODULE_LICENSE                  "GPL"
#define MODULE_IPRIORITY                (VMM_VMSG_IPRIORITY + VMM_VIRTIO_IPRIORITY + 1)
#define MODULE_INIT                     virtio_rpmsg_init
#define MODULE_EXIT                     virtio_rpmsg_exit

/**
 * @name VirtIO RPMSG 缓冲区与队列常量
 * @{
 */
#define VIRTIO_RPMSG_MAX_BUFF_SIZE      512      /* 单条 TX 缓冲（含 rpmsg 头）的最大字节数 */
#define VIRTIO_RPMSG_NODE_MAX_BUFF_SIZE (VIRTIO_RPMSG_MAX_BUFF_SIZE - sizeof(struct vmm_rpmsg_hdr))
                                                 /* vmsg 节点可承载的最大净负载字节数 */

#define VIRTIO_RPMSG_QUEUE_SIZE         256      /* RX/TX 每个虚拟队列的描述符深度 */
#define VIRTIO_RPMSG_NUM_QUEUES         2        /* 队列个数：一个 RX、一个 TX */
#define VIRTIO_RPMSG_RX_QUEUE           0        /* RX 队列（宿主→guest）索引 */
#define VIRTIO_RPMSG_TX_QUEUE           1        /* TX 队列（guest→宿主）索引 */

#define VIRTIO_RPMSG_BUF_SET_USED_TX    (1 << 0) /* 缓冲释放时需写回 TX used 环 */
#define VIRTIO_RPMSG_BUF_NOTIFY_TX      (1 << 1) /* 缓冲释放后可能需通知 guest */
/** @} */

/** @brief 从 TX 池分配的发送缓冲：携带 rpmsg 头信息、used 环回写参数与 vmsg 消息体 */
struct virtio_rpmsg_buf {
    uint32_t        flags;      /**< VIRTIO_RPMSG_BUF_* 释放行为标志 */
    uint16_t        head;       /**< 对应 TX avail 环描述符链的表头索引 */
    uint32_t        total_len;  /**< 回写 used 环时的总写入长度 */
    struct vmm_vmsg msg;        /**< 嵌入的 vmsg 消息（data 指向本缓冲 data[]） */
    char            data[VIRTIO_RPMSG_MAX_BUFF_SIZE]; /**< 消息净负载暂存区 */
};

/** @brief VirtIO rpmsg 模拟器私有状态：队列、IOV 暂存、TX 缓冲池与 vmsg 节点 */
struct virtio_rpmsg_dev {
    struct vmm_virtio_device *vdev; /**< 所属 VirtIO 设备反向指针 */

    struct vmm_virtio_queue vqs[VIRTIO_RPMSG_NUM_QUEUES]; /**< RX/TX 虚拟队列 */
    struct vmm_virtio_iovec rx_iov[VIRTIO_RPMSG_QUEUE_SIZE]; /**< RX 队列 IOV 暂存 */
    struct vmm_virtio_iovec tx_iov[VIRTIO_RPMSG_QUEUE_SIZE]; /**< TX 队列 IOV 暂存 */

    struct mempool *tx_buf_pool; /**< TX 消息暂存缓冲池（virtio_rpmsg_buf） */

    uint64_t features;           /**< guest 侧已协商的 VirtIO 特性位 */

    char                      name[VMM_VIRTIO_DEVICE_MAX_NAME_LEN]; /**< 设备名（保留字段） */
    bool                      node_ns_name_avail;                   /**< node_ns_name 是否由设备树提供 */
    char                      node_ns_name[VMM_VIRTIO_RPMSG_NS_NAME_SIZE]; /**< 名字空间通告用的节点名 */
    struct vmm_vmsg_node     *node;                                 /**< 关联的 vmsg 节点 */
    struct vmm_vmsg_node_lazy tx_lazy;                              /**< TX 惰性消费任务（队列未排空时延后处理） */
};

/**
 * @brief          获取宿主侧支持的 VirtIO 特性位
 *
 * @param[in]      dev  VirtIO 设备指针（本实现未使用）
 *
 * @return         仅声明支持 VMM_VIRTIO_RPMSG_F_NS（名字空间通告）特性
 */
static uint64_t virtio_rpmsg_get_host_features(struct vmm_virtio_device *dev)
{
    return 1UL << VMM_VIRTIO_RPMSG_F_NS;
}

/**
 * @brief          记录 guest 协商的某个 32 位特性窗口
 *
 * @param[in]      dev      VirtIO 设备指针，私有数据为 rdev
 * @param[in]      select   特性窗口序号（每个窗口宽 32 位）
 * @param[in]      features 该窗口内 guest 写回的特性位
 *
 * @details        先清除 rdev->features 中第 select 窗口对应的 32 位，
 *                 再写入新值；select 大于 1 时忽略本次写入。
 */
static void virtio_rpmsg_set_guest_features(struct vmm_virtio_device *dev, uint32_t select, uint32_t features)
{
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    if (1 < select) {
        return;
    }

    rdev->features &= ~((uint64_t)UINT_MAX << (select * 32));
    rdev->features |= ((uint64_t)features << (select * 32));
}

/**
 * @brief          按 guest 提供的队列地址建立 RX/TX 虚拟队列
 *
 * @param[in]      dev       VirtIO 设备指针
 * @param[in]      vq        队列索引（VIRTIO_RPMSG_RX_QUEUE 或 VIRTIO_RPMSG_TX_QUEUE）
 * @param[in]      page_size guest 页大小
 * @param[in]      align     队列对齐要求
 * @param[in]      pfn       队列在 guest 物理地址空间的起始页框号
 *
 * @return         VMM_OK 表示队列建立成功；VMM_ERR_INVALID 表示队列索引非法
 */
static int virtio_rpmsg_init_vq(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn)
{
    int                      rc;
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_RPMSG_RX_QUEUE:
        case VIRTIO_RPMSG_TX_QUEUE:
            rc = vmm_virtio_queue_setup(&rdev->vqs[vq], dev->guest, pfn, page_size, VIRTIO_RPMSG_QUEUE_SIZE, align);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          查询指定虚拟队列在 guest 侧的起始页框号
 *
 * @param[in]      dev  VirtIO 设备指针
 * @param[in]      vq   队列索引（RX 或 TX）
 *
 * @return         成功返回队列起始 PFN；队列索引非法时返回 VMM_ERR_INVALID
 */
static int virtio_rpmsg_get_pfn_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                      rc;
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_RPMSG_RX_QUEUE:
        case VIRTIO_RPMSG_TX_QUEUE:
            rc = vmm_virtio_queue_guest_pfn(&rdev->vqs[vq]);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          查询指定虚拟队列的深度
 *
 * @param[in]      dev  VirtIO 设备指针（未使用）
 * @param[in]      vq   队列索引（RX 或 TX）
 *
 * @return         合法队列返回固定深度 VIRTIO_RPMSG_QUEUE_SIZE，非法索引返回 0
 */
static int virtio_rpmsg_get_size_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int rc;

    switch (vq) {
        case VIRTIO_RPMSG_RX_QUEUE:
        case VIRTIO_RPMSG_TX_QUEUE:
            rc = VIRTIO_RPMSG_QUEUE_SIZE;
            break;

        default:
            rc = 0;
            break;
    };

    return rc;
}

/**
 * @brief          设置指定虚拟队列的深度
 *
 * @param[in]      dev   VirtIO 设备指针（未使用）
 * @param[in]      vq    队列索引（未使用）
 * @param[in]      size  guest 请求的队列深度
 *
 * @return         原样返回 size
 *
 * @note           队列深度固定为 VIRTIO_RPMSG_QUEUE_SIZE，未实现动态调整
 *                 （见源码 FIXME），返回值仅用于告知 guest 实际深度。
 */
static int virtio_rpmsg_set_size_vq(struct vmm_virtio_device *dev, uint32_t vq, int size)
{
    /* FIXME: dynamic */
    return size;
}

/**
 * @brief          释放 TX 发送缓冲（vmsg 引用计数归零时的回调）
 *
 * @param[in]      m  待释放的 vmsg 消息，其 private 指向 rdev，
 *                    所在缓冲由 container_of 反推得到
 *
 * @details        若缓冲带 VIRTIO_RPMSG_BUF_SET_USED_TX 标志则把对应描述符链
 *                 写回 TX used 环；带 VIRTIO_RPMSG_BUF_NOTIFY_TX 标志且队列
 *                 需要通知时踢一次 guest；最后将缓冲归还 TX 内存池。
 */
static void virtio_rpmsg_free_hdr(struct vmm_vmsg *m)
{
    struct virtio_rpmsg_dev  *rdev = m->private;
    struct virtio_rpmsg_buf  *buf  = container_of(m, struct virtio_rpmsg_buf, msg);
    struct vmm_virtio_queue  *vq   = &rdev->vqs[VIRTIO_RPMSG_TX_QUEUE];
    struct vmm_virtio_device *dev  = rdev->vdev;

    if (buf->flags & VIRTIO_RPMSG_BUF_SET_USED_TX) {
        vmm_virtio_queue_set_used_elem(vq, buf->head, buf->total_len);
    }

    if (buf->flags & VIRTIO_RPMSG_BUF_NOTIFY_TX) {
        if (vmm_virtio_queue_should_signal(vq)) {
            dev->tra->notify(dev, VIRTIO_RPMSG_TX_QUEUE);
        }
    }

    mempool_free(rdev->tx_buf_pool, buf);
}

/**
 * @brief          排空 TX 队列：把 guest 发来的 rpmsg 消息转发给 vmsg 节点
 *
 * @param[in]      node   TX 惰性任务对应的 vmsg 节点（仅用于跟踪打印）
 * @param[in]      data   惰性任务私有数据，即 rdev
 * @param[in]      budget 本次最多处理的 avail 描述符链条数
 *
 * @details        逐条取出 TX avail 环描述符链的 IOV，校验并解析 rpmsg 头后
 *                 从 guest 内存读出净负载到 TX 池缓冲，经 INIT_VMSG 组装消息
 *                 并由 vmm_vmsg_node_send_fast 送出；链首（i==0）的缓冲记录
 *                 used 环回写参数，其余缓冲释放时不回写。
 *
 * @note           退出时若队列仍有剩余消息则重新挂起惰性任务延后处理，
 *                 并在 should_signal 成立时通知 guest 回收描述符。
 */
void virtio_rpmsg_tx_msgs(struct vmm_vmsg_node *node, void *data, int budget)
{
    int                       rc;
    uint16_t                  head = 0;
    uint32_t                  i, len, iov_cnt = 0, total_len = 0;
    struct virtio_rpmsg_dev  *rdev = data;
    struct vmm_virtio_device *dev  = rdev->vdev;
    struct vmm_virtio_queue  *vq   = &rdev->vqs[VIRTIO_RPMSG_TX_QUEUE];
    struct vmm_virtio_iovec  *iov  = rdev->tx_iov;
    struct vmm_virtio_iovec   tiov;
    struct vmm_rpmsg_hdr      hdr;
    struct virtio_rpmsg_buf  *buf;
    struct vmm_vmsg          *msg;

    while ((budget > 0) && vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        DPRINTF("%s: node=%s iov_cnt=%d total_len=0x%x\n", __func__, rdev->node->name, iov_cnt, total_len);

        for (i = 0; i < iov_cnt; i++) {
            memcpy(&tiov, &iov[i], sizeof(tiov));

            if ((tiov.len < sizeof(hdr)) || (VIRTIO_RPMSG_MAX_BUFF_SIZE < tiov.len)) {
                continue;
            }

            len = vmm_virtio_iovec_to_buf_read(dev, &tiov, 1, &hdr, sizeof(hdr));

            if (len != sizeof(hdr)) {
                continue;
            }

            tiov.addr += len;
            tiov.len -= len;

            if (!tiov.len || (hdr.dst < VMM_VMSG_NODE_ADDR_MIN) || (hdr.len != tiov.len)) {
                continue;
            }

            buf = mempool_malloc(rdev->tx_buf_pool);

            if (!buf) {
                vmm_printf("%s: node=%s failed to alloc buf\n", __func__, rdev->node->name);
                continue;
            }

            msg = &buf->msg;

            if (i == 0) {
                buf->flags     = VIRTIO_RPMSG_BUF_SET_USED_TX;
                buf->head      = head;
                buf->total_len = total_len;
            } else {
                buf->flags     = 0;
                buf->head      = 0;
                buf->total_len = 0;
            }

            INIT_VMSG(msg, hdr.dst, rdev->node->addr, hdr.src, &buf->data[0], hdr.len, rdev, NULL, virtio_rpmsg_free_hdr);

            len = vmm_virtio_iovec_to_buf_read(dev, &tiov, 1, msg->data, msg->len);

            if (len != msg->len) {
                goto skip_msg;
            }

            DPRINTF(
                "%s: node=%s addr=0x%x src=0x%x dst=0x%x "
                "local=0x%x len=0x%zx\n",
                __func__, rdev->node->name, rdev->node->addr, msg->src, msg->dst, msg->local, msg->len);

            vmm_vmsg_node_send_fast(rdev->node, msg);

        skip_msg:
            vmm_vmsg_dref(msg);
        }

        budget--;
    }

    if (vmm_virtio_queue_available(vq)) {
        vmm_vmsg_node_start_lazy(&rdev->tx_lazy);
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, VIRTIO_RPMSG_TX_QUEUE);
    }

    return;
}

/**
 * @brief          处理 guest 对虚拟队列的踢腿（notify）
 *
 * @param[in]      dev  VirtIO 设备指针
 * @param[in]      vq   被踢的队列索引
 *
 * @return         成功返回 VMM_OK；队列索引非法返回 VMM_ERR_INVALID；
 *                 踢 TX 队列时挂起惰性任务延后排空并返回 VMM_OK
 */
static int virtio_rpmsg_notify_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                      rc   = VMM_OK;
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_RPMSG_TX_QUEUE:
            vmm_vmsg_node_start_lazy(&rdev->tx_lazy);
            break;

        case VIRTIO_RPMSG_RX_QUEUE:
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    }

    return rc;
}

/**
 * @brief          响应 guest 设备状态变化，同步 vmsg 节点就绪态
 *
 * @param[in]      dev         VirtIO 设备指针
 * @param[in]      new_status  guest 写入的新状态位
 *
 * @details        状态含 VMM_VIRTIO_CONFIG_S_DRIVER_OK 时置节点 ready，
 *                 否则置 notready。
 */
static void virtio_rpmsg_status_changed(struct vmm_virtio_device *dev, uint32_t new_status)
{
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    if (new_status & VMM_VIRTIO_CONFIG_S_DRIVER_OK) {
        vmm_vmsg_node_ready(rdev->node);
    } else {
        vmm_vmsg_node_notready(rdev->node);
    }
}

/**
 * @brief          经 RX 队列向 guest 写入一条带 rpmsg 头的消息
 *
 * @param[in]      rdev              rpmsg 模拟器私有状态
 * @param[in]      src               rpmsg 头源地址
 * @param[in]      dst               rpmsg 头目的地址
 * @param[in]      local             本地（宿主侧）地址，use_local_as_dst 为 TRUE 时改用作目的地址
 * @param[in]      msg               净负载数据指针
 * @param[in]      len               净负载字节数
 * @param[in]      use_local_as_dst  是否用 local 覆盖 dst
 *
 * @details        从 RX avail 环取出一条描述符链，先写入 vmm_rpmsg_hdr，
 *                 再写入净负载，随后写回 used 环并按需通知 guest。
 *
 * @return         VMM_OK 表示写入成功；VMM_ERR_NOSPC 表示 RX 队列无可用
 *                 描述符或首段空间不足；其它为取 IOV 失败的错误码
 *
 * @note           写回 used 环时长度实参为 1（应为 sizeof(hdr)+len），
 *                 guest 侧统计的单条已用长度因此不准确，见代码问题报告。
 */
static int virtio_rpmsg_rx_msg(
    struct virtio_rpmsg_dev *rdev, uint32_t src, uint32_t dst, uint32_t local, void *msg, uint16_t len, bool use_local_as_dst)
{
    int                       rc;
    uint16_t                  head = 0;
    uint32_t                  pos, iov_cnt = 0, total_len = 0;
    struct vmm_virtio_queue  *vq  = &rdev->vqs[VIRTIO_RPMSG_RX_QUEUE];
    struct vmm_virtio_iovec  *iov = rdev->rx_iov;
    struct vmm_virtio_device *dev = rdev->vdev;
    struct vmm_rpmsg_hdr      hdr;

    DPRINTF(
        "%s: node=%s src=0x%x dst=0x%x local=0x%x len=0x%x "
        "use_local_as_dst=%d\n",
        __func__, rdev->node->name, src, dst, local, len, use_local_as_dst);

    if (!vmm_virtio_queue_available(vq)) {
        return VMM_ERR_NOSPC;
    }

    rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

    if (rc) {
        vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
        return rc;
    }

    if (!iov_cnt || (iov->len < (sizeof(hdr) + len))) {
        return VMM_ERR_NOSPC;
    }

    if (use_local_as_dst) {
        dst = local;
    }

    hdr.src      = src;
    hdr.dst      = dst;
    hdr.reserved = 0;
    hdr.len      = len;
    hdr.flags    = 0;

    pos          = vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, &hdr, sizeof(hdr));
    iov[0].addr += pos;
    iov[0].len -= pos;

    vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, msg, len);

    vmm_virtio_queue_set_used_elem(vq, head, 1);

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, VIRTIO_RPMSG_RX_QUEUE);
    }

    return VMM_OK;
}

/**
 * @brief          对端节点上线时向 guest 通告名字空间 CREATE 事件
 *
 * @param[in]      node       本设备对应的 vmsg 节点
 * @param[in]      peer_name  对端节点名（设备树未提供 node_ns_name 时使用）
 * @param[in]      peer_addr  对端 rpmsg 地址
 *
 * @details        仅当 guest 已协商 F_NS 特性时构造 vmm_rpmsg_ns_msg
 *                 （flags 为 VMM_VIRTIO_RPMSG_NS_CREATE），经 rx_msg 以固定
 *                 端点 VMM_VIRTIO_RPMSG_NS_ADDR 写入 guest。
 */
static void virtio_rpmsg_peer_up(struct vmm_vmsg_node *node, const char *peer_name, uint32_t peer_addr)
{
    int                      rc;
    struct vmm_rpmsg_ns_msg  nsmsg;
    struct virtio_rpmsg_dev *rdev = vmm_vmsg_node_private(node);

    if (!(rdev->features & (1UL << VMM_VIRTIO_RPMSG_F_NS))) {
        return;
    }

    memset(&nsmsg, 0, sizeof(nsmsg));

    if (rdev->node_ns_name_avail) {
        strncpy(nsmsg.name, rdev->node_ns_name, sizeof(nsmsg.name));
    } else {
        strncpy(nsmsg.name, peer_name, sizeof(nsmsg.name));
    }

    nsmsg.addr  = peer_addr;
    nsmsg.flags = VMM_VIRTIO_RPMSG_NS_CREATE;

    DPRINTF("%s: node=%s peer=%s nsmsg.name=%s nsmsg.addr=0x%x\n", __func__, node->name, peer_name, nsmsg.name, nsmsg.addr);

    rc = virtio_rpmsg_rx_msg(rdev, VMM_VIRTIO_RPMSG_NS_ADDR, VMM_VIRTIO_RPMSG_NS_ADDR, VMM_VIRTIO_RPMSG_NS_ADDR, &nsmsg, sizeof(nsmsg), FALSE);

    if (rc) {
        vmm_printf("%s: Failed to rx message (error %d)\n", __func__, rc);
        return;
    }
}

/**
 * @brief          对端节点下线时向 guest 通告名字空间 DESTROY 事件
 *
 * @param[in]      node       本设备对应的 vmsg 节点
 * @param[in]      peer_name  对端节点名（设备树未提供 node_ns_name 时使用）
 * @param[in]      peer_addr  对端 rpmsg 地址
 *
 * @details        仅当 guest 已协商 F_NS 特性时构造 vmm_rpmsg_ns_msg
 *                 （flags 为 VMM_VIRTIO_RPMSG_NS_DESTROY），经 rx_msg 以固定
 *                 端点 VMM_VIRTIO_RPMSG_NS_ADDR 写入 guest。
 */
static void virtio_rpmsg_peer_down(struct vmm_vmsg_node *node, const char *peer_name, uint32_t peer_addr)
{
    int                      rc;
    struct vmm_rpmsg_ns_msg  nsmsg;
    struct virtio_rpmsg_dev *rdev = vmm_vmsg_node_private(node);

    if (!(rdev->features & (1UL << VMM_VIRTIO_RPMSG_F_NS))) {
        return;
    }

    memset(&nsmsg, 0, sizeof(nsmsg));

    if (rdev->node_ns_name_avail) {
        strncpy(nsmsg.name, rdev->node_ns_name, sizeof(nsmsg.name));
    } else {
        strncpy(nsmsg.name, peer_name, sizeof(nsmsg.name));
    }

    nsmsg.addr  = peer_addr;
    nsmsg.flags = VMM_VIRTIO_RPMSG_NS_DESTROY;

    DPRINTF("%s: node=%s peer=%s nsmsg.name=%s nsmsg.addr=0x%x\n", __func__, node->name, peer_name, nsmsg.name, nsmsg.addr);

    rc = virtio_rpmsg_rx_msg(rdev, VMM_VIRTIO_RPMSG_NS_ADDR, VMM_VIRTIO_RPMSG_NS_ADDR, VMM_VIRTIO_RPMSG_NS_ADDR, &nsmsg, sizeof(nsmsg), FALSE);

    if (rc) {
        vmm_printf("%s: Failed to rx message (error %d)\n", __func__, rc);
    }
}

/**
 * @brief          查询本节点当前是否能接收消息
 *
 * @details        作为 vmm_vmsg_node_ops.can_recv_msg 回调，判据是 RX 队列
 *                 是否还有游客可用的描述符。
 *
 * @param[in]      node  rpmsg 消息节点，其 private 指向 virtio_rpmsg_dev
 *
 * @return         true 表示 RX 队列有可用描述符，false 表示队列已满
 */
static bool virtio_rpmsg_can_recv_msg(struct vmm_vmsg_node *node)
{
    struct virtio_rpmsg_dev *rdev = vmm_vmsg_node_private(node);
    struct vmm_virtio_queue *vq   = &rdev->vqs[VIRTIO_RPMSG_RX_QUEUE];

    return vmm_virtio_queue_available(vq);
}

/**
 * @brief          把一条消息经 RX 队列投递给游客
 *
 * @details        作为 vmm_vmsg_node_ops.recv_msg 回调，直接透传消息头里的
 *                 源/目的/本地地址与数据长度，调用 virtio_rpmsg_rx_msg() 完成
 *                 入队；最后一个实参 TRUE 表示需要通知游客队列。
 *
 * @param[in]      node  rpmsg 消息节点，其 private 指向 virtio_rpmsg_dev
 * @param[in]      msg   待投递的消息，提供 src、dst、local、data、len 字段
 *
 * @return         返回 virtio_rpmsg_rx_msg() 的执行结果
 */
static int virtio_rpmsg_recv_msg(struct vmm_vmsg_node *node, struct vmm_vmsg *msg)
{
    struct virtio_rpmsg_dev *rdev = vmm_vmsg_node_private(node);

    return virtio_rpmsg_rx_msg(rdev, msg->src, msg->dst, msg->local, msg->data, (uint32_t)msg->len, TRUE);
}

/**
 * @brief          VirtIO 配置空间读回调（本设备不支持）
 *
 * @details        rpmsg 设备无配置空间，形参 dev、offset、dst、dst_len 均未使用。
 *
 * @param[in]      dev     VirtIO 设备指针（未使用）
 * @param[in]      offset  配置空间偏移（未使用）
 * @param[out]     dst     读取缓冲区（未使用）
 * @param[in]      dst_len 读取长度（未使用）
 *
 * @return         恒为 VMM_ERR_INVALID
 */
static int virtio_rpmsg_read_config(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len)
{
    /* No config reads */

    return VMM_ERR_INVALID;
}

/**
 * @brief          VirtIO 配置空间写回调（本设备不支持）
 *
 * @details        rpmsg 设备无配置空间，形参 dev、offset、src、src_len 均未使用。
 *
 * @param[in]      dev     VirtIO 设备指针（未使用）
 * @param[in]      offset  配置空间偏移（未使用）
 * @param[in]      src     写入缓冲区（未使用）
 * @param[in]      src_len 写入长度（未使用）
 *
 * @return         恒为 VMM_ERR_INVALID
 */
static int virtio_rpmsg_write_config(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len)
{
    /* No config writes */

    return VMM_ERR_INVALID;
}

/**
 * @brief          VirtIO 设备复位回调
 *
 * @details        先停止 TX 惰性发送并把节点置为 notready，随后依次清理
 *                 RX、TX 队列；任一队列清理失败即提前返回该错误码，此时后一个
 *                 队列不会被清理。
 *
 * @param[in,out]  dev  待复位的 VirtIO 设备，其 emu_data 指向 virtio_rpmsg_dev
 *
 * @return         成功返回 VMM_OK；队列清理失败时返回对应的错误码
 */
static int virtio_rpmsg_reset(struct vmm_virtio_device *dev)
{
    int                      rc;
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    vmm_vmsg_node_stop_lazy(&rdev->tx_lazy);

    vmm_vmsg_node_notready(rdev->node);

    rc = vmm_virtio_queue_cleanup(&rdev->vqs[VIRTIO_RPMSG_RX_QUEUE]);

    if (rc) {
        return rc;
    }

    rc = vmm_virtio_queue_cleanup(&rdev->vqs[VIRTIO_RPMSG_TX_QUEUE]);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

static struct vmm_vmsg_node_ops virtio_rpmsg_ops = {
    .peer_up      = virtio_rpmsg_peer_up,
    .peer_down    = virtio_rpmsg_peer_down,
    .can_recv_msg = virtio_rpmsg_can_recv_msg,
    .recv_msg     = virtio_rpmsg_recv_msg,
};

/**
 * @brief          VirtIO 设备连接回调：创建 rpmsg 节点并绑定设备
 *
 * @details        分配并初始化 virtio_rpmsg_dev 后：
 *                 - 从设备树读取 domain 名称，读取失败或未提供则 dom 为 NULL，
 *                   交由 vmsg 子系统选择默认域；
 *                 - 读取节点 ns_name 属性，成功则记录名称并置 node_ns_name_avail
 *                   为 TRUE，失败则置 FALSE（稍后由节点自动分配地址）；
 *                 - 读取 addr 属性，缺省使用 VMM_VMSG_NODE_ADDR_ANY；
 *                 - 按队列深度创建 TX 报文内存池；
 *                 - 用 virtio_rpmsg_ops 注册 vmsg 节点，并初始化 TX 惰性发送对象，
 *                   批量回调为 virtio_rpmsg_tx_msgs；
 *                 - 最后把 rdev 挂到 dev->emu_data。
 *                 失败路径逐级回滚已分配的资源。
 *
 * @param[in,out]  dev  正在连接的 VirtIO 设备，成功时其 emu_data 被填写
 * @param[in]      emu  注册该设备的 VirtIO 模拟器描述符（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；rdev 或 TX 内存池分配失败返回 VMM_ERR_NOMEM；
 *                 vmsg 节点创建失败返回 VMM_ERR_FAIL
 */
static int virtio_rpmsg_connect(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu)
{
    uint32_t                 addr, page_count;
    const char              *dom_name = NULL;
    const char              *ns_name  = NULL;
    struct vmm_vmsg_domain  *dom;
    struct virtio_rpmsg_dev *rdev;

    rdev = vmm_zalloc(sizeof(struct virtio_rpmsg_dev));

    if (!rdev) {
        vmm_printf("%s: Failed to alloc virtio rpmsg device....\n", __func__);
        return VMM_ERR_NOMEM;
    }

    rdev->vdev = dev;

    if (vmm_device_tree_read_string(dev->edev->node, VMM_DEVICE_TREE_DOMAIN_ATTR_NAME, &dom_name)) {
        dom_name = NULL;
    }

    if (dom_name) {
        dom = vmm_vmsg_domain_find(dom_name);
    } else {
        dom = NULL;
    }

    if (vmm_device_tree_read_string(dev->edev->node, VMM_DEVICE_TREE_NODE_NS_NAME_ATTR_NAME, &ns_name)) {
        rdev->node_ns_name_avail = FALSE;
    } else {
        strncpy(rdev->node_ns_name, ns_name, sizeof(rdev->node_ns_name));
        rdev->node_ns_name_avail = TRUE;
    }

    if (vmm_device_tree_read_u32(dev->edev->node, VMM_DEVICE_TREE_NODE_ADDR_ATTR_NAME, &addr)) {
        addr = VMM_VMSG_NODE_ADDR_ANY;
    }

    page_count        = VMM_SIZE_TO_PAGE(sizeof(struct virtio_rpmsg_buf) * VIRTIO_RPMSG_QUEUE_SIZE);
    rdev->tx_buf_pool = mempool_ram_create(sizeof(struct virtio_rpmsg_buf), page_count, VMM_PAGE_POOL_NORMAL);

    if (!rdev->tx_buf_pool) {
        vmm_free(rdev);
        return VMM_ERR_NOMEM;
    }

    rdev->node = vmm_vmsg_node_create(dev->name, addr, VIRTIO_RPMSG_NODE_MAX_BUFF_SIZE, &virtio_rpmsg_ops, dom, rdev);

    if (!rdev->node) {
        mempool_destroy(rdev->tx_buf_pool);
        vmm_free(rdev);
        return VMM_ERR_FAIL;
    }

    INIT_VMM_VMSG_NODE_LAZY(&rdev->tx_lazy, rdev->node, VIRTIO_RPMSG_QUEUE_SIZE / 16, rdev, virtio_rpmsg_tx_msgs);

    dev->emu_data = rdev;

    return VMM_OK;
}

/**
 * @brief          VirtIO 设备断开回调：释放连接时创建的全部资源
 *
 * @details        依次销毁 vmsg 节点、TX 报文内存池并释放 virtio_rpmsg_dev，
 *                 但未清空 dev->emu_data。
 *
 * @param[in,out]  dev  正在断开的 VirtIO 设备，其 emu_data 指向 virtio_rpmsg_dev
 */
static void virtio_rpmsg_disconnect(struct vmm_virtio_device *dev)
{
    struct virtio_rpmsg_dev *rdev = dev->emu_data;

    vmm_vmsg_node_destroy(rdev->node);
    mempool_destroy(rdev->tx_buf_pool);
    vmm_free(rdev);
}

struct vmm_virtio_device_id virtio_rpmsg_emu_id[] = {
    {.type = VMM_VIRTIO_ID_RPMSG},
    {},
};

struct vmm_virtio_emulator virtio_rpmsg = {
    .name               = "virtio_rpmsg",
    .id_table           = virtio_rpmsg_emu_id,

    /* VirtIO operations */
    .get_host_features  = virtio_rpmsg_get_host_features,
    .set_guest_features = virtio_rpmsg_set_guest_features,
    .init_vq            = virtio_rpmsg_init_vq,
    .get_pfn_vq         = virtio_rpmsg_get_pfn_vq,
    .get_size_vq        = virtio_rpmsg_get_size_vq,
    .set_size_vq        = virtio_rpmsg_set_size_vq,
    .notify_vq          = virtio_rpmsg_notify_vq,
    .status_changed     = virtio_rpmsg_status_changed,

    /* Emulator operations */
    .read_config        = virtio_rpmsg_read_config,
    .write_config       = virtio_rpmsg_write_config,
    .reset              = virtio_rpmsg_reset,
    .connect            = virtio_rpmsg_connect,
    .disconnect         = virtio_rpmsg_disconnect,
};

/**
 * @brief          模块入口：注册 virtio_rpmsg VirtIO 模拟器
 *
 * @details        由 VMM_DECLARE_MODULE 的 MODULE_INIT 引用。
 *
 * @return         返回 vmm_virtio_register_emulator 的执行结果
 */
static int __init virtio_rpmsg_init(void)
{
    return vmm_virtio_register_emulator(&virtio_rpmsg);
}

/**
 * @brief          模块退出：注销 virtio_rpmsg VirtIO 模拟器
 *
 * @details        注销结果未向上传递；由 VMM_DECLARE_MODULE 的 MODULE_EXIT 引用。
 */
static void __exit virtio_rpmsg_exit(void)
{
    vmm_virtio_unregister_emulator(&virtio_rpmsg);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
