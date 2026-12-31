/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file virtio_console.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于 VirtIO 的控制台模拟器
 *
 * @details 本文件实现 Virtio 控制台（ID_VIRTIO_CONSOLE）设备端模拟器：
 *          以 RX/TX 两个虚拟队列分别承载主机输入（送客户机）与客户机
 *          输出（经虚拟串口分发），并支持规范中的紧急写寄存器 emerg_wr
 *          （写入字符直接输出、读取字符取自紧急读 FIFO）。
 */

#include <libs/fifo.h>
#include <libs/stringlib.h>
#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_console.h>
#include <vio/vmm_vserial.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_modules.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC                    "VirtIO Console Emulator"
#define MODULE_AUTHOR                  "Anup Patel"
#define MODULE_LICENSE                 "GPL"
#define MODULE_IPRIORITY               (VMM_VSERIAL_IPRIORITY + VMM_VIRTIO_IPRIORITY + 1)
#define MODULE_INIT                    virtio_console_init
#define MODULE_EXIT                    virtio_console_exit

/** @name VirtIO 控制台队列与缓冲常量
 *  @{
 */
#define VIRTIO_CONSOLE_QUEUE_SIZE      128   /* 收发队列的固定深度（描述符个数） */
#define VIRTIO_CONSOLE_NUM_QUEUES      2     /* 队列总数：RX 与 TX */
#define VIRTIO_CONSOLE_RX_QUEUE        0     /* RX 队列索引：主机输入送客户机 */
#define VIRTIO_CONSOLE_TX_QUEUE        1     /* TX 队列索引：客户机输出送主机 */

#define VIRTIO_CONSOLE_VSERIAL_FIFO_SZ 1024  /* 虚拟串口接收 FIFO 及紧急读 FIFO 的深度（字节） */
/** @} */

/**
 * @brief VirtIO 控制台模拟器私有状态
 *
 * @details 保存设备指针、收发队列及其 iovec 缓存、控制台配置空间、
 *          协商特性、所属虚拟串口与紧急读 FIFO。
 */
struct virtio_console_dev {
    struct vmm_virtio_device *vdev; /**< 所属 VirtIO 设备实例 */

    struct vmm_virtio_queue          vqs[VIRTIO_CONSOLE_NUM_QUEUES];      /**< RX/TX 虚拟队列 */
    struct vmm_virtio_iovec          rx_iov[VIRTIO_CONSOLE_QUEUE_SIZE];   /**< RX 队列描述符链解析缓存 */
    struct vmm_virtio_iovec          tx_iov[VIRTIO_CONSOLE_QUEUE_SIZE];   /**< TX 队列描述符链解析缓存 */
    struct vmm_virtio_console_config config;                              /**< 控制台配置空间（cols/rows/max_nr_ports/emerg_wr） */
    uint64_t                         features;                            /**< 协商特性存储（当前实现未使用） */

    char                name[VMM_VIRTIO_DEVICE_MAX_NAME_LEN]; /**< 与设备名一致的串口名称 */
    struct vmm_vserial *vser;                               /**< 关联的虚拟串口实例 */
    struct fifo        *emerg_rd;                           /**< 紧急读 FIFO：暂存待经 emerg_wr 读回的字节 */
};

/**
 * @brief          查询主机（设备端）支持的 VirtIO 特性位
 *
 * @param[in]      dev  VirtIO 设备实例（本实现未使用）
 *
 * @return         特性位掩码：置位 VMM_VIRTIO_RING_F_EVENT_IDX（支持
 *                 EVENT_IDX 通知抑制）与 VMM_VIRTIO_CONSOLE_F_EMERG_WRITE
 *                 （支持紧急写寄存器）
 */
static uint64_t virtio_console_get_host_features(struct vmm_virtio_device *dev)
{
    /* 本模拟器额外支持紧急写 */
    return 1UL << VMM_VIRTIO_RING_F_EVENT_IDX | 1UL << VMM_VIRTIO_CONSOLE_F_EMERG_WRITE;
}

/**
 * @brief          记录客户机协商的 VirtIO 特性（本实现为空操作）
 *
 * @param[in]      dev      VirtIO 设备实例（未使用）
 * @param[in]      select   特性字选择：0 为低 32 位、1 为高 32 位（未使用）
 * @param[in]      features 客户机写入的特性值（未使用）
 *
 * @note           控制台模拟器不依赖任何客户机特性，直接忽略协商结果。
 */
static void virtio_console_set_guest_features(struct vmm_virtio_device *dev, uint32_t select, uint32_t features)
{
    /* 主机无特性依赖，忽略客户机特性写入 */
}

/**
 * @brief          按客户机写入的 QueuePFN 建立指定虚拟队列
 *
 * @param[in]      dev       VirtIO 设备实例，emu_data 指向私有状态
 * @param[in]      vq        队列索引：RX 或 TX
 * @param[in]      page_size 客户机页大小
 * @param[in]      align     队列环的对齐要求
 * @param[in]      pfn       队列环所在客户机物理页框号
 *
 * @return         RX/TX 队列返回 vmm_virtio_queue_setup() 的结果
 *                 （成功为 VMM_OK）；其它索引返回 VMM_ERR_INVALID
 */
static int virtio_console_init_vq(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn)
{
    int                        rc;
    struct virtio_console_dev *cdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_CONSOLE_RX_QUEUE:
        case VIRTIO_CONSOLE_TX_QUEUE:
            rc = vmm_virtio_queue_setup(&cdev->vqs[vq], dev->guest, pfn, page_size, VIRTIO_CONSOLE_QUEUE_SIZE, align);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          获取指定队列当前的客户机物理页框号（QueuePFN）
 *
 * @param[in]      dev VirtIO 设备实例，emu_data 指向私有状态
 * @param[in]      vq  队列索引：RX 或 TX
 *
 * @return         RX/TX 队列返回 vmm_virtio_queue_guest_pfn() 得到的
 *                 客户机页框号；其它索引返回 VMM_ERR_INVALID
 */
static int virtio_console_get_pfn_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                        rc;
    struct virtio_console_dev *cdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_CONSOLE_RX_QUEUE:
        case VIRTIO_CONSOLE_TX_QUEUE:
            rc = vmm_virtio_queue_guest_pfn(&cdev->vqs[vq]);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          获取指定队列的深度（描述符个数）
 *
 * @param[in]      dev VirtIO 设备实例（本实现未使用）
 * @param[in]      vq  队列索引：RX 或 TX
 *
 * @return         RX/TX 队列恒为 VIRTIO_CONSOLE_QUEUE_SIZE（128）；
 *                 其它索引返回 0
 */
static int virtio_console_get_size_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int rc;

    switch (vq) {
        case VIRTIO_CONSOLE_RX_QUEUE:
        case VIRTIO_CONSOLE_TX_QUEUE:
            rc = VIRTIO_CONSOLE_QUEUE_SIZE;
            break;

        default:
            rc = 0;
            break;
    };

    return rc;
}

/**
 * @brief          设置指定队列的深度（当前不支持动态调整）
 *
 * @param[in]      dev  VirtIO 设备实例（未使用）
 * @param[in]      vq   队列索引（未使用）
 * @param[in]      size 客户机期望的队列深度
 *
 * @return         原样回显 size，即接受任意写入但实际深度不变
 */
static int virtio_console_set_size_vq(struct vmm_virtio_device *dev, uint32_t vq, int size)
{
    /* FIXME：暂不支持动态队列深度 */
    return size;
}

/**
 * @brief          排空 TX 队列，把客户机输出字节送入虚拟串口
 *
 * @param[in]      dev   VirtIO 设备实例，用于读取客户机内存及上报中断
 * @param[in,out]  cdev  模拟器私有状态，提供 TX 队列与虚拟串口
 *
 * @details        循环取出 TX 队列中的可用描述符链，逐字节从 iovec
 *                 读入并经 vmm_vserial_receive() 分发给串口接收器；
 *                 整条链处理完后写回 used 环；若按 EVENT_IDX 判定需要
 *                 通知，则调用 tra->notify() 就 TX 队列的使用完成向
 *                 客户机发起中断。
 *
 * @return         恒为 VMM_OK（get_iovec 失败仅打印错误并跳过该链）
 */
static int virtio_console_do_tx(struct vmm_virtio_device *dev, struct virtio_console_dev *cdev)
{
    int                      rc;
    uint8_t                  buf[8];
    uint16_t                 head = 0;
    uint32_t                 i, len, iov_cnt = 0, total_len = 0;
    struct vmm_virtio_queue *vq  = &cdev->vqs[VIRTIO_CONSOLE_TX_QUEUE];
    struct vmm_virtio_iovec *iov = cdev->tx_iov;
    struct vmm_virtio_iovec  tiov;

    while (vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        for (i = 0; i < iov_cnt; i++) {
            memcpy(&tiov, &iov[i], sizeof(tiov));

            while (tiov.len) {
                len = vmm_virtio_iovec_to_buf_read(dev, &tiov, 1, &buf, sizeof(buf));
                vmm_vserial_receive(cdev->vser, buf, len);
                tiov.addr += len;
                tiov.len -= len;
            }
        }

        vmm_virtio_queue_set_used_elem(vq, head, total_len);
    }

    if (vmm_virtio_queue_should_signal(vq)) {
        dev->tra->notify(dev, VIRTIO_CONSOLE_TX_QUEUE);
    }

    return VMM_OK;
}

/**
 * @brief          处理客户机对指定队列的 doorbell 通知
 *
 * @param[in]      dev VirtIO 设备实例，emu_data 指向私有状态
 * @param[in]      vq  被通知的队列索引
 *
 * @return         TX 队列执行 virtio_console_do_tx() 并返回其结果；
 *                 RX 队列无需处理返回 VMM_OK；其它索引返回 VMM_ERR_INVALID
 */
static int virtio_console_notify_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                        rc   = VMM_OK;
    struct virtio_console_dev *cdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_CONSOLE_TX_QUEUE:
            rc = virtio_console_do_tx(dev, cdev);
            break;

        case VIRTIO_CONSOLE_RX_QUEUE:
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    }

    return rc;
}

/**
 * @brief          设备状态位变化回调（本实现为空操作）
 *
 * @param[in]      dev        VirtIO 设备实例（未使用）
 * @param[in]      new_status 变更后的设备状态位（未使用）
 */
static void virtio_console_status_changed(struct vmm_virtio_device *dev, uint32_t new_status)
{
    /* 无需处理状态变化 */
}

/**
 * @brief          查询虚拟串口当前是否可继续发送
 *
 * @param[in]      vser 虚拟串口实例（未使用）
 *
 * @details        发送数据总是先入紧急读 FIFO，必要时再入 VirtIO RX
 *                 队列，因此不会阻塞。
 *
 * @return         恒为 TRUE
 */
static bool virtio_console_vserial_can_send(struct vmm_vserial *vser)
{
    /* 恒返回 TRUE：数据总是先入紧急读 FIFO；
     * 若 VirtIO RX 队列可用，则同时入 RX 队列。
     */
    return TRUE;
}

/**
 * @brief          把主机发往客户机的一个字节送入控制台
 *
 * @param[in]      vser 虚拟串口实例，其私有数据指向 cdev
 * @param[in]      data 待发送的字节
 *
 * @details        先无条件写入紧急读 FIFO（供 emerg_wr 寄存器读回）；
 *                 若 RX 队列可用则取出描述符链，把字节写入第一个 iovec
 *                 并写回 used 环（used 长度记 1），必要时按 EVENT_IDX
 *                 判定后就 RX 队列向客户机发起中断。
 *
 * @return         获取 iovec 失败时返回其错误码；其余情况返回 VMM_OK
 */
static int virtio_console_vserial_send(struct vmm_vserial *vser, uint8_t data)
{
    int                        rc;
    uint16_t                   head    = 0;
    uint32_t                   iov_cnt = 0, total_len = 0;
    struct virtio_console_dev *cdev = vmm_vserial_private(vser);
    struct vmm_virtio_queue   *vq   = &cdev->vqs[VIRTIO_CONSOLE_RX_QUEUE];
    struct vmm_virtio_iovec   *iov  = cdev->rx_iov;
    struct vmm_virtio_device  *dev  = cdev->vdev;

    fifo_enqueue(cdev->emerg_rd, &data, TRUE);

    if (vmm_virtio_queue_available(vq)) {
        rc = vmm_virtio_queue_get_iovec(vq, iov, &iov_cnt, &total_len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            return rc;
        }

        if (iov_cnt) {
            vmm_virtio_buf_to_iovec_write(dev, &iov[0], 1, &data, 1);

            vmm_virtio_queue_set_used_elem(vq, head, 1);

            if (vmm_virtio_queue_should_signal(vq)) {
                dev->tra->notify(dev, VIRTIO_CONSOLE_RX_QUEUE);
            }
        }
    }

    return VMM_OK;
}

/**
 * @brief          读取控制台配置空间
 *
 * @param[in]      dev     VirtIO 设备实例，emu_data 指向私有状态
 * @param[in]      offset  配置空间内偏移
 * @param[out]     dst     输出缓冲区，按 dst_len 宽度写入
 * @param[in]      dst_len 读取宽度（1、2 或 4 字节）
 *
 * @details        偏移恰为 emerg_wr 时走紧急读路径：紧急读 FIFO 非空
 *                 则取出一个字节并置 bit31（数据有效标志），否则读回 0；
 *                 按 dst_len 截断写入 dst。其余偏移逐字节复制 config
 *                 内容，超出配置空间尾部的位置不写入。
 *
 * @return         恒为 VMM_OK
 *
 * @note           dst_len 非 1/2/4 时不写 dst（缓冲区保持调用者原值）。
 */
static int virtio_console_read_config(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len)
{
    struct virtio_console_dev *cdev = dev->emu_data;
    uint8_t                    data8, *src = (uint8_t *)&cdev->config;
    uint32_t                   i, data, src_len = sizeof(cdev->config);

    if (offset == offsetof(struct vmm_virtio_console_config, emerg_wr)) {
        if (fifo_dequeue(cdev->emerg_rd, &data8)) {
            data = (1 << 31) | data8;
        } else {
            data = 0x0;
        }

        switch (dst_len) {
            case 1:
                *(uint8_t *)dst = (uint8_t)data;
                break;

            case 2:
                *(uint16_t *)dst = (uint16_t)data;
                break;

            case 4:
                *(uint32_t *)dst = (uint32_t)data;
                break;

            default:
                data = 0x0;
                break;
        };
    } else {
        for (i = 0; (i < dst_len) && ((offset + i) < src_len); i++) {
            *((uint8_t *)dst + i) = src[offset + i];
        }
    }

    return VMM_OK;
}

/**
 * @brief          写入控制台配置空间（仅处理紧急写寄存器）
 *
 * @param[in]      dev     VirtIO 设备实例，emu_data 指向私有状态
 * @param[in]      offset  配置空间内偏移
 * @param[in]      src     输入缓冲区，按 src_len 宽度取出
 * @param[in]      src_len 写入宽度（1、2 或 4 字节）
 *
 * @details        偏移恰为 emerg_wr 时：按 src_len 取出一个字节
 *                 （宽度非法时按 0 处理），经 vmm_vserial_receive()
 *                 作为客户机输出分发；其余配置空间写入一律忽略。
 *
 * @return         恒为 VMM_OK
 */
static int virtio_console_write_config(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len)
{
    uint8_t                    data;
    struct virtio_console_dev *cdev = dev->emu_data;

    if (offset == offsetof(struct vmm_virtio_console_config, emerg_wr)) {
        switch (src_len) {
            case 1:
                data = *(uint8_t *)src;
                break;

            case 2:
                data = *(uint16_t *)src;
                break;

            case 4:
                data = *(uint32_t *)src;
                break;

            default:
                data = 0x0;
                break;
        };

        vmm_vserial_receive(cdev->vser, &data, 1);
    }

    /* 其余配置空间写入一律忽略 */

    return VMM_OK;
}

/**
 * @brief          复位设备：清空紧急读 FIFO 并销毁收发队列
 *
 * @param[in]      dev VirtIO 设备实例，emu_data 指向私有状态
 *
 * @details        依次清空紧急读 FIFO、清理 RX 队列与 TX 队列，
 *                 任一步失败即中止并返回对应错误码。
 *
 * @return         成功返回 VMM_OK；FIFO 清空失败返回 VMM_ERR_FAIL；
 *                 队列清理失败返回 vmm_virtio_queue_cleanup() 的错误码
 */
static int virtio_console_reset(struct vmm_virtio_device *dev)
{
    int                        rc;
    struct virtio_console_dev *cdev = dev->emu_data;

    if (!fifo_clear(cdev->emerg_rd)) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_virtio_queue_cleanup(&cdev->vqs[VIRTIO_CONSOLE_RX_QUEUE]);

    if (rc) {
        return rc;
    }

    rc = vmm_virtio_queue_cleanup(&cdev->vqs[VIRTIO_CONSOLE_TX_QUEUE]);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          设备连接回调：分配并初始化模拟器私有状态
 *
 * @param[in]      dev VirtIO 设备实例
 * @param[in]      emu VirtIO 模拟器描述表（未使用）
 *
 * @details        分配 cdev 后创建同名虚拟串口（绑定本文件的
 *                 can_send/send 回调，私有数据指向 cdev），再分配
 *                 紧急读 FIFO；预置配置空间 cols=80、rows=24、
 *                 max_nr_ports=1，最后把 cdev 挂到 dev->emu_data。
 *
 * @return         成功返回 VMM_OK；cdev 分配失败返回 VMM_ERR_NOMEM；
 *                 虚拟串口创建失败返回 VMM_ERR_FAIL；
 *                 紧急 FIFO 分配失败返回 VMM_ERR_NOMEM
 *
 * @note           虚拟串口创建失败的路径未释放已分配的 cdev。
 */
static int virtio_console_connect(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu)
{
    struct virtio_console_dev *cdev;

    cdev = vmm_zalloc(sizeof(struct virtio_console_dev));

    if (!cdev) {
        vmm_printf("Failed to allocate virtio console device....\n");
        return VMM_ERR_NOMEM;
    }

    cdev->vdev = dev;

    vmm_snprintf(cdev->name, VMM_VIRTIO_DEVICE_MAX_NAME_LEN, "%s", dev->name);
    cdev->vser = vmm_vserial_create(cdev->name, &virtio_console_vserial_can_send, &virtio_console_vserial_send, VIRTIO_CONSOLE_VSERIAL_FIFO_SZ, cdev);

    if (!cdev->vser) {
        return VMM_ERR_FAIL;
    }

    cdev->emerg_rd = fifo_alloc(1, VIRTIO_CONSOLE_VSERIAL_FIFO_SZ);

    if (!cdev->emerg_rd) {
        vmm_vserial_destroy(cdev->vser);
        return VMM_ERR_NOMEM;
    }

    cdev->config.cols         = 80;
    cdev->config.rows         = 24;
    cdev->config.max_nr_ports = 1;

    dev->emu_data             = cdev;

    return VMM_OK;
}

/**
 * @brief          设备断开回调：释放模拟器私有状态
 *
 * @param[in]      dev VirtIO 设备实例，emu_data 指向私有状态
 *
 * @details        释放紧急读 FIFO、销毁虚拟串口并释放 cdev；
 *                 不修改 dev->emu_data 指针本身。
 */
static void virtio_console_disconnect(struct vmm_virtio_device *dev)
{
    struct virtio_console_dev *cdev = dev->emu_data;

    fifo_free(cdev->emerg_rd);
    vmm_vserial_destroy(cdev->vser);
    vmm_free(cdev);
}

/** VirtIO 控制台模拟器的设备 ID 匹配表（仅匹配 CONSOLE 类型） */
struct vmm_virtio_device_id virtio_console_emu_id[] = {
    {.type = VMM_VIRTIO_ID_CONSOLE},
    {},
};

/** VirtIO 控制台模拟器操作表，挂接本文件实现的各回调 */
struct vmm_virtio_emulator virtio_console = {
    .name               = "virtio_console",
    .id_table           = virtio_console_emu_id,

    /* VirtIO 队列与特性操作 */
    .get_host_features  = virtio_console_get_host_features,
    .set_guest_features = virtio_console_set_guest_features,
    .init_vq            = virtio_console_init_vq,
    .get_pfn_vq         = virtio_console_get_pfn_vq,
    .get_size_vq        = virtio_console_get_size_vq,
    .set_size_vq        = virtio_console_set_size_vq,
    .notify_vq          = virtio_console_notify_vq,
    .status_changed     = virtio_console_status_changed,

    /* 模拟器（配置空间/生命周期）操作 */
    .read_config        = virtio_console_read_config,
    .write_config       = virtio_console_write_config,
    .reset              = virtio_console_reset,
    .connect            = virtio_console_connect,
    .disconnect         = virtio_console_disconnect,
};

/**
 * @brief          模块初始化：注册 VirtIO 控制台模拟器
 *
 * @return         返回 vmm_virtio_register_emulator() 的结果
 */
static int __init virtio_console_init(void)
{
    return vmm_virtio_register_emulator(&virtio_console);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit virtio_console_exit(void)
{
    vmm_virtio_unregister_emulator(&virtio_console);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
