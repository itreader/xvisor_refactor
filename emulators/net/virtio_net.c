/**
 * Copyright (c) 2013 Pranav Sawargaonkar.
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
 * @file virtio_net.c
 * @author Pranav Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief 基于VirtIO的虚拟网卡模拟器，将客户机virtio-net设备映射到Xvisor网络端口。
 */

#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_net.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#include <net/vmm_mbuf.h>
#include <net/vmm_net.h>
#include <net/vmm_netport.h>
#include <net/vmm_netswitch.h>
#include <net/vmm_protocol.h>

#define MODULE_DESC               "VirtIO Net Emulator"
#define MODULE_AUTHOR             "Pranav Sawargaonkar"
#define MODULE_LICENSE            "GPL"
#define MODULE_IPRIORITY          (VMM_VIRTIO_IPRIORITY + 1)
#define MODULE_INIT               virtio_net_init
#define MODULE_EXIT               virtio_net_exit

/** @brief 虚拟队列深度（每队列描述符数） */
#define VIRTIO_NET_QUEUE_SIZE     256

/** @name 虚拟队列类型标识
 * @{
 */
#define VIRTIO_NET_UNK_QUEUE      0   /**< 未定义/未知队列 */
#define VIRTIO_NET_RX_QUEUE       1   /**< 接收队列 */
#define VIRTIO_NET_TX_QUEUE       2   /**< 发送队列 */
#define VIRTIO_NET_CTRL_QUEUE     3   /**< 控制队列 */
/** @} */

/** @brief 最大传输单元（单包最大字节数） */
#define VIRTIO_NET_MTU            1514

/** @brief 端口惰性发送的单次处理预算 */
#define VIRTIO_NET_TX_LAZY_BUDGET (VIRTIO_NET_QUEUE_SIZE / 4)

/**
 * @brief 虚拟网卡单个队列的运行状态
 */
struct virtio_net_queue {
    int                     num;    /**< 队列编号 */
    int                     valid;  /**< 队列是否已建立（有效） */
    int                     type;   /**< 队列类型（RX/TX/CTRL） */
    struct vmm_netport_lazy lazy;   /**< TX队列对应的端口惰性发送上下文 */
    struct vmm_virtio_queue vq;     /**< VirtIO虚拟队列实例 */
    struct vmm_virtio_iovec iov[VIRTIO_NET_QUEUE_SIZE]; /**< 描述符散聚段缓存 */
    struct virtio_net_dev  *ndev;   /**< 所属虚拟网卡设备 */
};

/**
 * @brief VirtIO虚拟网卡设备私有数据
 */
struct virtio_net_dev {
    struct vmm_virtio_device *vdev; /**< 对应的VirtIO设备实例 */

    struct virtio_net_queue     *vqs;        /**< 队列状态数组 */
    uint32_t                     cq;         /* Configuration queue number */ /**< 控制队列编号 */
    uint32_t                     max_queues; /**< 队列总数（RX/TX对*2+控制队列） */
    uint32_t                     can_receive; /**< 是否允许端口向客户机接收报文 */
    struct vmm_virtio_net_config config;     /**< 对客户机可见的配置空间 */
    uint64_t                     features;   /**< 客户机已协商特性位图 */

    int                 mode;   /**< 端口工作模式（当前未使用） */
    struct vmm_netport *port;   /**< 关联的Xvisor网络端口 */
    char                name[VMM_VIRTIO_DEVICE_MAX_NAME_LEN]; /**< 设备名称 */
};

/**
 * @brief 获取宿主端（虚拟后端）支持的特性位
 * @param dev VirtIO设备指针（未使用）
 * @return 64位特性掩码，包含MAC、RING_F_EVENT_IDX、MQ与CTRL_VQ
 * @details 校验和卸载、TSO/UFO等特性暂未启用（位于禁用分支中）。
 */
static uint64_t virtio_net_get_host_features(struct vmm_virtio_device *dev)
{
    return 1UL << VMM_VIRTIO_NET_F_MAC
#if 0
           | 1UL << VMM_VIRTIO_NET_F_CSUM
           | 1UL << VMM_VIRTIO_NET_F_HOST_UFO
           | 1UL << VMM_VIRTIO_NET_F_HOST_TSO4
           | 1UL << VMM_VIRTIO_NET_F_HOST_TSO6
           | 1UL << VMM_VIRTIO_NET_F_GUEST_UFO
           | 1UL << VMM_VIRTIO_NET_F_GUEST_TSO4
           | 1UL << VMM_VIRTIO_NET_F_GUEST_TSO6
#endif
           | 1UL << VMM_VIRTIO_RING_F_EVENT_IDX
#if 0
           | 1UL << VMM_VIRTIO_RING_F_INDIRECT_DESC
#endif
           | 1UL << VMM_VIRTIO_NET_F_MQ | 1UL << VMM_VIRTIO_NET_F_CTRL_VQ;
}

/**
 * @brief 记录客户机驱动协商的特性位
 * @param dev      VirtIO设备指针
 * @param select   特性字序号（0或1，选择64位特性的低/高32位；更大值直接返回）
 * @param features 该32位字的客户机特性位
 */
static void virtio_net_set_guest_features(struct vmm_virtio_device *dev, uint32_t select, uint32_t features)
{
    struct virtio_net_dev *ndev = dev->emu_data;

    if (1 < select) {
        return;
    }

    ndev->features &= ~((uint64_t)UINT_MAX << (select * 32));
    ndev->features |= ((uint64_t)features << (select * 32));
}

/**
 * @brief 建立（初始化）指定虚拟队列
 * @param dev       VirtIO设备指针
 * @param vq        虚拟队列索引
 * @param page_size 客户机页大小
 * @param align     环形缓冲对齐要求
 * @param pfn       队列环形缓冲所在客户机物理页号
 * @return 建立成功返回VMM_OK并将队列标记为有效，否则返回错误码
 */
static int virtio_net_init_vq(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn)
{
    int                    rc;
    struct virtio_net_dev *ndev = dev->emu_data;

    rc                          = vmm_virtio_queue_setup(&ndev->vqs[vq].vq, dev->guest, pfn, page_size, VIRTIO_NET_QUEUE_SIZE, align);

    if (rc == VMM_OK) {
        ndev->vqs[vq].valid = 1;
    }

    return rc;
}

/**
 * @brief 获取虚拟队列环形缓冲的客户机物理页号
 * @param dev VirtIO设备指针
 * @param vq  虚拟队列索引
 * @return 成功时返回队列PFN并将队列标记为有效，失败时返回错误码
 */
static int virtio_net_get_pfn_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                    rc;
    struct virtio_net_dev *ndev = dev->emu_data;

    rc                          = vmm_virtio_queue_guest_pfn(&ndev->vqs[vq].vq);

    if (rc == VMM_OK) {
        ndev->vqs[vq].num   = vq;
        ndev->vqs[vq].valid = 1;
    }

    return rc;
}

/**
 * @brief 获取虚拟队列深度
 * @param dev VirtIO设备指针（未使用）
 * @param vq  虚拟队列索引（未使用）
 * @return 固定队列深度VIRTIO_NET_QUEUE_SIZE
 */
static int virtio_net_get_size_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    return VIRTIO_NET_QUEUE_SIZE;
}

/**
 * @brief 设置虚拟队列深度
 * @param dev  VirtIO设备指针（未使用）
 * @param vq   虚拟队列索引（未使用）
 * @param size 请求的队列深度
 * @return 直接返回传入的size（不支持动态调整，队列深度固定）
 */
static int virtio_net_set_size_vq(struct vmm_virtio_device *dev, uint32_t vq, int size)
{
    /* FIXME: dynamic */
    return size;
}

static void virtio_net_tx_poke(struct virtio_net_dev *ndev, uint32_t vq);

/**
 * @brief 端口惰性发送回调：消费TX虚拟队列中待发送的报文
 * @param port   网络端口指针（未使用，实际端口取自队列所属设备）
 * @param arg    建立惰性发送时登记的virtio_net_queue指针
 * @param budget 本次最多处理的报文数
 * @details 逐个取出可用描述符，跳过iov[0]卸载头后将报文拷入mbuf并转发到网络交换器，
 *          回填已用链；如需通知则回调传输层notify，最后再次探测队列是否仍有数据。
 */
static void virtio_net_tx_lazy(struct vmm_netport *port, void *arg, int budget)
{
    int                       rc;
    uint16_t                  head    = 0;
    uint32_t                  iov_cnt = 0, pkt_len = 0, total_len = 0;
    struct virtio_net_queue  *q    = arg;
    struct virtio_net_dev    *ndev = q->ndev;
    struct vmm_virtio_queue  *vq   = &q->vq;
    struct vmm_virtio_device *dev  = ndev->vdev;
    struct vmm_virtio_iovec  *iov  = q->iov;
    struct vmm_mbuf          *mb;

    while ((budget > 0) && vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        /* iov[0] is offload info */
        pkt_len = total_len - iov[0].len;

        if (pkt_len <= VIRTIO_NET_MTU) {
            MGETHDR(mb, 0, 0);
            MEXTMALLOC(mb, pkt_len, 0);
            vmm_virtio_iovec_to_buf_read(dev, &iov[1], iov_cnt - 1, M_BUFADDR(mb), pkt_len);
            mb->m_len = mb->m_pktlen = pkt_len;
            vmm_port2switch_xfer_mbuf(ndev->port, mb);
        }

        vmm_virtio_queue_set_used_elem(vq, head, total_len);

        budget--;
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, q->num);
    }

    virtio_net_tx_poke(ndev, q->num);
}

/**
 * @brief 探测TX队列并在有待发数据时调度惰性发送
 * @param ndev VirtIO网卡私有数据
 * @param vq   虚拟队列索引
 */
static void virtio_net_tx_poke(struct virtio_net_dev *ndev, uint32_t vq)
{
    struct virtio_net_queue *q = &ndev->vqs[vq];

    if (vmm_virtio_queue_available(&q->vq)) {
        vmm_port2switch_xfer_lazy(&q->lazy);
    }
}

/**
 * @brief 处理控制队列中的多队列（MQ）控制命令
 * @param ndev  VirtIO网卡私有数据
 * @param qnum  控制队列索引
 * @details 仅支持VIRTIO_NET_CTRL_MQ类命令：校验virtqueue_pairs小于max_queues后
 *          回写OK否则回写ERR；ack写入IOV末段并回填已用链，必要时通知客户机。
 */
static void virtio_net_handle_ctrl(struct virtio_net_dev *ndev, uint32_t qnum)
{
    int                            rc;
    uint16_t                       head    = 0;
    uint32_t                       iov_cnt = 0, total_len = 0;
    struct virtio_net_queue       *q   = &ndev->vqs[qnum];
    struct vmm_virtio_queue       *vq  = &q->vq;
    struct vmm_virtio_iovec       *iov = q->iov;
    struct vmm_virtio_device      *dev = ndev->vdev;
    struct vmm_virtio_net_ctrl_hdr ctrl_hdr;
    struct vmm_virtio_net_ctrl_mq  ctrl_mq;
    vmm_virtio_net_ctrl_ack_t      status;

    while (vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        status = VMM_VIRTIO_NET_ERR;

        if ((iov_cnt < 2) || (iov[0].len < sizeof(ctrl_hdr)) || (iov[iov_cnt - 1].len < sizeof(status))) {
            vmm_printf("%s: invalid ctrl IOV\n", __func__);
            goto skip;
        }

        vmm_virtio_iovec_to_buf_read(dev, &iov[0], 1, &ctrl_hdr, sizeof(ctrl_hdr));

        switch (ctrl_hdr.class) {
            case VMM_VIRTIO_NET_CTRL_MQ:
                if ((iov_cnt < 3) || (iov[1].len < sizeof(ctrl_mq))) {
                    vmm_printf("%s: invalid ctrl mq IOV\n", __func__);
                    goto skip;
                }

                vmm_virtio_iovec_to_buf_read(dev, &iov[1], 1, &ctrl_mq, sizeof(ctrl_mq));

                if (ctrl_mq.virtqueue_pairs < ndev->max_queues) {
                    status = VMM_VIRTIO_NET_OK;
                }

                break;

            default:
                vmm_printf("%s: IOV Class %d is not handled\n", __func__, ctrl_hdr.class);
                break;
        };

    skip:
        vmm_virtio_buf_to_iovec_write(dev, &iov[iov_cnt - 1], 1, &status, 1);

        vmm_virtio_queue_set_used_elem(vq, head, total_len);
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, q->num);
    }
}

/**
 * @brief 客户机敲击（kick）指定虚拟队列的处理入口
 * @param dev VirtIO设备指针
 * @param vq  虚拟队列索引
 * @return 成功返回VMM_OK；队列类型未知（非RX/TX/CTRL）返回VMM_ERR_INVALID
 * @details TX队列触发发送探测，CTRL队列执行控制命令处理，RX队列无需动作。
 */
static int virtio_net_notify_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                    rc   = VMM_OK;
    struct virtio_net_dev *ndev = dev->emu_data;

    switch (ndev->vqs[vq].type) {
        case VIRTIO_NET_TX_QUEUE:
            virtio_net_tx_poke(ndev, vq);
            break;

        case VIRTIO_NET_RX_QUEUE:
            break;

        case VIRTIO_NET_CTRL_QUEUE:
            virtio_net_handle_ctrl(ndev, vq);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    }

    return rc;
}

/**
 * @brief 设备状态变更回调
 * @param dev       VirtIO设备指针
 * @param new_status 客户机写入的新设备状态
 * @details 仅当存在有效RX队列且状态含DRIVER_OK位时允许端口向客户机接收报文。
 */
static void virtio_net_status_changed(struct vmm_virtio_device *dev, uint32_t new_status)
{
    uint32_t               i, have_rx_queue = 0;
    struct virtio_net_dev *ndev = dev->emu_data;

    for (i = 0; i < ndev->max_queues; i++) {
        if (ndev->vqs[i].valid && (ndev->vqs[i].type == VIRTIO_NET_RX_QUEUE)) {
            have_rx_queue++;
        }
    }

    if (have_rx_queue && (new_status & VMM_VIRTIO_CONFIG_S_DRIVER_OK)) {
        ndev->can_receive = 1;
    } else {
        ndev->can_receive = 0;
    }
}

/**
 * @brief 端口链路状态变更回调
 * @param p 网络端口指针（未使用）
 * @details 本设备使用固定链路（dummy link），无需处理。
 */
static void virtio_net_link_changed(struct vmm_netport *p)
{
    /* Nothing to do here because we have dummy link. */
}

/**
 * @brief 查询端口当前是否可向客户机接收报文
 * @param p 网络端口指针
 * @return 可接收返回1，否则返回0（取自私有数据can_receive标志）
 */
static int virtio_net_can_receive(struct vmm_netport *p)
{
    struct virtio_net_dev *ndev = p->private;

    return ndev->can_receive;
}

/**
 * @brief 交换器到端口方向收发：将报文投递到客户机RX队列
 * @param p  网络端口指针
 * @param mb 待发送的报文mbuf
 * @return 成功返回VMM_OK；取iovec失败时返回其错误码
 * @details 先写入清零的virtio-net头（按单段/多段描述符分别处理）再写入报文本体，
 *          回填已用链并在需要时通知客户机，最后释放mbuf。
 */
static int virtio_net_switch2port_xfer(struct vmm_netport *p, struct vmm_mbuf *mb)
{
    int                       rc;
    uint16_t                  head = 0;
    uint64_t                  iov0_addr;
    uint32_t                  iov_cnt = 0, iov0_len, total_len = 0, pkt_len = 0;
    struct virtio_net_dev    *ndev = p->private;
    /* FIXME: Select correct RX queue here  */
    struct virtio_net_queue  *q    = &ndev->vqs[0];
    struct vmm_virtio_queue  *vq   = &q->vq;
    struct vmm_virtio_iovec  *iov  = q->iov;
    struct vmm_virtio_device *dev  = ndev->vdev;
    struct vmm_virtio_net_hdr hdr;

    pkt_len = min(VIRTIO_NET_MTU, mb->m_pktlen);

    if (vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            return rc;
        }
    }

    memset(&hdr, 0, sizeof(hdr));

    if (iov_cnt == 1) {
        vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, &hdr, sizeof(hdr));
        iov0_addr = iov[0].addr;
        iov0_len  = iov[0].len;
        iov[0].addr += sizeof(hdr);
        iov[0].len -= sizeof(hdr);
        vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, M_BUFADDR(mb), pkt_len);
        vmm_virtio_queue_set_used_elem(vq, head, sizeof(hdr) + pkt_len);
        iov[0].addr = iov0_addr;
        iov[0].len  = iov0_len;
    } else if (iov_cnt > 1) {
        vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, &hdr, sizeof(hdr));
        vmm_virtio_buf_to_iovec_write(dev, &iov[1], iov_cnt - 1, M_BUFADDR(mb), pkt_len);
        vmm_virtio_queue_set_used_elem(vq, head, iov[0].len + pkt_len);
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        /* FIXME: Select correct RX queue here  */
        dev->tra->notify(dev, 0);
    }

    m_freem(mb);

    return VMM_OK;
}

/**
 * @brief 读取设备配置空间（virtio_net_config）
 * @param dev     VirtIO设备指针
 * @param offset  配置空间起始偏移
 * @param dst     输出缓冲区
 * @param dst_len 读取长度
 * @return 恒为VMM_OK；超出配置长度的部分不填充
 */
static int virtio_net_read_config(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len)
{
    struct virtio_net_dev *ndev = dev->emu_data;
    uint8_t               *src  = (uint8_t *)&ndev->config;
    uint32_t               i, src_len = sizeof(ndev->config);

    for (i = 0; (i < dst_len) && ((offset + i) < src_len); i++) {
        ((uint8_t *)dst)[i] = src[offset + i];
    }

    return VMM_OK;
}

/**
 * @brief 写入设备配置空间（virtio_net_config）
 * @param dev     VirtIO设备指针
 * @param offset  配置空间起始偏移
 * @param src     输入数据
 * @param src_len 写入长度
 * @return 恒为VMM_OK；超出配置长度的部分被忽略
 */
static int virtio_net_write_config(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len)
{
    struct virtio_net_dev *ndev = dev->emu_data;
    uint8_t               *dst  = (uint8_t *)&ndev->config;
    uint32_t               i, dst_len = sizeof(ndev->config);

    for (i = 0; (i < src_len) && ((offset + i) < dst_len); i++) {
        dst[offset + i] = ((uint8_t *)src)[i];
    }

    return VMM_OK;
}

/**
 * @brief 复位设备
 * @param dev VirtIO设备指针
 * @return 成功返回VMM_OK；清理队列失败时返回其错误码
 * @details 清理所有有效虚拟队列并置为无效，同时关闭接收使能标志。
 */
static int virtio_net_reset(struct vmm_virtio_device *dev)
{
    int                    rc, i;
    struct virtio_net_dev *ndev = dev->emu_data;

    for (i = 0; i < ndev->max_queues; i++) {
        if (ndev->vqs[i].valid) {
            rc = vmm_virtio_queue_cleanup(&ndev->vqs[i].vq);

            if (rc) {
                return rc;
            }
        }

        ndev->vqs[i].valid = 0;
    }

    ndev->can_receive = 0;

    return VMM_OK;
}

/**
 * @brief 创建VirtIO网卡设备时的连接回调
 * @param dev VirtIO设备指针
 * @param emu VirtIO模拟器（驱动侧ops）指针（未使用）
 * @return 成功返回VMM_OK；分配私有数据失败返回VMM_ERR_FAIL，
 *         端口或队列数组分配失败返回VMM_ERR_NOMEM，端口注册失败返回其错误码
 * @details 分配私有数据与网络端口，按客户机vCPU数排布RX/TX队列对及末尾控制队列，
 *          注册端口、回填端口MAC到配置空间，并在设备树提供"switch"属性时加入对应交换器。
 */
static int virtio_net_connect(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu)
{
    int                    i, rc;
    const char            *attr;
    struct virtio_net_dev *ndev;
    struct vmm_netswitch  *nsw;

    ndev = vmm_zalloc(sizeof(struct virtio_net_dev));

    if (!ndev) {
        vmm_printf("Failed to allocate virtio net device....\n");
        return VMM_ERR_FAIL;
    }

    ndev->vdev = dev;
    vmm_snprintf(ndev->name, VMM_VIRTIO_DEVICE_MAX_NAME_LEN, "%s", dev->name);
    ndev->port = vmm_netport_alloc(ndev->name, VIRTIO_NET_QUEUE_SIZE);

    if (!ndev->port) {
        vmm_free(ndev);
        return VMM_ERR_NOMEM;
    }

    ndev->port->mtu                  = VIRTIO_NET_MTU;
    ndev->port->link_changed         = virtio_net_link_changed;
    ndev->port->can_receive          = virtio_net_can_receive;
    ndev->port->switch2port_xfer     = virtio_net_switch2port_xfer;
    ndev->port->private              = ndev;

    ndev->config.max_virtqueue_pairs = dev->guest->vcpu_count;
    /* Total queus: max_virtqueue_pairs * 2 + 1 this is nothing but
     *  (RX VQ + TX VQ) * 2 + CONFIG VQ.
     */
    ndev->vqs                        = vmm_zalloc(sizeof(struct virtio_net_queue) * ((ndev->config.max_virtqueue_pairs * 2) + 1));

    if (!ndev->vqs) {
        vmm_netport_free(ndev->port);
        vmm_free(ndev);
        return VMM_ERR_NOMEM;
    }

    ndev->config.status = VMM_VIRTIO_NET_S_LINK_UP;
    ndev->cq            = ndev->config.max_virtqueue_pairs * 2;
    ndev->max_queues    = ndev->config.max_virtqueue_pairs * 2 + 1;
    dev->emu_data       = ndev;

    for (i = 0; i < ndev->max_queues; i++) {
        ndev->vqs[i].num   = i;
        ndev->vqs[i].valid = 0;
        ndev->vqs[i].ndev  = ndev;

        if (i == ndev->cq) {
            ndev->vqs[i].type = VIRTIO_NET_CTRL_QUEUE;
        } else {
            if (i % 2) {
                INIT_NETPORT_LAZY(&ndev->vqs[i].lazy, ndev->port, VIRTIO_NET_TX_LAZY_BUDGET, &ndev->vqs[i], virtio_net_tx_lazy);
                ndev->vqs[i].type = VIRTIO_NET_TX_QUEUE;
            } else {
                ndev->vqs[i].type = VIRTIO_NET_RX_QUEUE;
            }
        }
    }

    rc = vmm_netport_register(ndev->port);

    if (rc) {
        vmm_free(ndev->vqs);
        vmm_netport_free(ndev->port);
        vmm_free(ndev);
        return rc;
    }

    for (i = 0; i < 6; i++) {
        ndev->config.mac[i] = vmm_netport_mac(ndev->port)[i];
    }

    if (vmm_device_tree_read_string(dev->edev->node, "switch", &attr) == VMM_OK) {
        nsw = vmm_netswitch_find(attr);

        if (!nsw) {
            vmm_printf("%s: Cannot find netswitch \"%s\"\n", __func__, attr);
        } else {
            vmm_netswitch_port_add(nsw, ndev->port);
        }
    }

    return VMM_OK;
}

/**
 * @brief 销毁VirtIO网卡设备时的断开回调
 * @param dev VirtIO设备指针
 * @details 注销并释放网络端口与队列数组，最后释放私有数据。
 */
static void virtio_net_disconnect(struct vmm_virtio_device *dev)
{
    struct virtio_net_dev *ndev = dev->emu_data;

    vmm_netport_unregister(ndev->port);
    vmm_free(ndev->vqs);
    vmm_netport_free(ndev->port);
    vmm_free(ndev);
}

/** @brief 本模拟器匹配的设备ID表（仅VirtIO网卡） */
struct vmm_virtio_device_id virtio_net_emu_id[] = {
    {.type = VMM_VIRTIO_ID_NET},
    {},
};

/** @brief VirtIO网卡模拟器操作表，注册到VirtIO核心 */
struct vmm_virtio_emulator virtio_net = {
    .name               = "virtio_net",
    .id_table           = virtio_net_emu_id,

    /* VirtIO operations */
    .get_host_features  = virtio_net_get_host_features,
    .set_guest_features = virtio_net_set_guest_features,
    .init_vq            = virtio_net_init_vq,
    .get_pfn_vq         = virtio_net_get_pfn_vq,
    .get_size_vq        = virtio_net_get_size_vq,
    .set_size_vq        = virtio_net_set_size_vq,
    .notify_vq          = virtio_net_notify_vq,
    .status_changed     = virtio_net_status_changed,

    /* Emulator operations */
    .read_config        = virtio_net_read_config,
    .write_config       = virtio_net_write_config,
    .reset              = virtio_net_reset,
    .connect            = virtio_net_connect,
    .disconnect         = virtio_net_disconnect,
};

/**
 * @brief 模块初始化：注册VirtIO网卡模拟器
 * @return vmm_virtio_register_emulator的注册结果（成功为VMM_OK）
 */
static int __init virtio_net_init(void)
{
    return vmm_virtio_register_emulator(&virtio_net);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit virtio_net_exit(void)
{
    vmm_virtio_unregister_emulator(&virtio_net);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
