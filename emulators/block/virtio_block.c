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
 * @file virtio_block.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 基于 VirtIO 的块设备模拟器
 *
 * @details 本源文件实现 VirtIO 块设备（virtio-blk）前端模拟：向 guest 协商
 *          主机特性、建立单一 I/O 队列、解析描述符链中的读写/刷新/取 ID
 *          请求并转交给虚拟磁盘后端，同时提供配置空间读写与设备连接、
 *          断开、复位的回调。
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vio/vmm_virtio.h>
#include <vio/vmm_virtio_block.h>
#include <vio/vmm_virtual_disk.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/* 调试打印开关：打开 DEBUG 后 DPRINTF() 输出到控制台，否则编译为空 */
#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用（比 VirtIO 核心晚一级初始化） */
#define MODULE_DESC             "VirtIO Block Emulator"
#define MODULE_AUTHOR           "Anup Patel"
#define MODULE_LICENSE          "GPL"
#define MODULE_IPRIORITY        (VMM_VIRTIO_IPRIORITY + 1)
#define MODULE_INIT             virtio_block_init
#define MODULE_EXIT             virtio_block_exit

/** @name VirtIO 块设备模拟器容量与队列常量
 *  @{
 */
#define VIRTIO_BLK_QUEUE_SIZE   128                             /**< 单一 I/O 队列的描述符数量 */
#define VIRTIO_BLK_IO_QUEUE     0                               /**< 块设备唯一的请求队列编号 */
#define VIRTIO_BLK_NUM_QUEUES   1                               /**< 模拟器实现的队列个数 */
#define VIRTIO_BLK_SECTOR_SIZE  512                             /**< 扇区大小，亦为逻辑块大小默认值 */
#define VIRTIO_BLK_DISK_SEG_MAX (VIRTIO_BLK_QUEUE_SIZE - 2)     /**< 单请求可用数据段上限（去掉请求头与状态字节） */
/** @} */

/**
 * @brief 块设备模拟器的单个请求上下文
 *
 * @details 作为块设备私有状态的内嵌数组按 VIRTIO_BLK_QUEUE_SIZE 一次性分配，
 *          以描述符链头索引作为下标复用；虚拟磁盘请求 r 内嵌其中，
 *          回调时再用 container_of() 取回本结构。
 */
struct virtio_block_dev_req {
    struct vmm_virtio_queue        *vq;            /**< 请求所属的 VirtIO 队列 */
    uint16_t                        head;          /**< 请求在描述符链中的链头索引，用于回填已用环 */
    struct vmm_virtio_iovec        *read_iov;      /**< 读请求的目标散列表（guest 可写段），非读请求为 NULL */
    uint32_t                        read_iov_cnt;  /**< read_iov 的元素个数 */
    uint32_t                        len;           /**< 本次请求的数据长度（字节），GET_ID 时固定为标识长度 */
    struct vmm_virtio_iovec         status_iov;    /**< 请求尾部用于回填状态字节的 guest 段 */
    void                           *data;          /**< 主机侧暂存读写数据的缓冲区，完成后释放 */
    struct vmm_virtual_disk_request r;             /**< 提交给虚拟磁盘后端的请求描述，回调时反查本结构 */
};

/**
 * @brief 块设备模拟器的私有状态
 *
 * @details connect() 时一次性分配，挂到 vdev->emu_data；请求上下文与
 *          散列表均为内嵌数组，随结构一起释放。
 */
struct virtio_block_dev {
    struct vmm_virtio_device *vdev; /**< 关联的 VirtIO 设备实例，用于注入通知与访问 guest 内存 */

    struct vmm_virtio_queue     vqs[VIRTIO_BLK_NUM_QUEUES]; /**< I/O 队列数组（仅 1 个） */
    struct vmm_virtio_iovec     iov[VIRTIO_BLK_QUEUE_SIZE]; /**< 解析描述符链的临时散列表工作区 */
    struct virtio_block_dev_req reqs[VIRTIO_BLK_QUEUE_SIZE]; /**< 按链头索引复用的请求上下文池 */
    uint64_t                    features;                   /**< guest 协商后的特性位图，按 select 分段更新 */

    struct vmm_virtio_block_config config; /**< 对外暴露的配置空间（容量、段上限、块大小） */
    struct vmm_virtual_disk       *virtual_disk; /**< 绑定的虚拟磁盘后端 */
};

/**
 * @brief          返回块设备模拟器支持的主机特性位图
 *
 * @param[in]      dev  VirtIO 设备实例，本函数未使用
 *
 * @return         64 位主机特性位图，由传输层按 select 取低/高 32 位交给 guest
 *
 * @details        声明支持 SEG_MAX（配置空间给出段上限）、BLK_SIZE（给出逻辑块
 *                 大小）、FLUSH（支持刷新命令）以及 VirtIO 环的 EVENT_IDX
 *                 中断抑制机制。
 *
 * @note           被 `#if 0` 屏蔽的 INDIRECT_DESC（间接描述符）未启用。
 */
static uint64_t virtio_block_get_host_features(struct vmm_virtio_device *dev)
{
    return 1UL << VMM_VIRTIO_BLK_F_SEG_MAX | 1UL << VMM_VIRTIO_BLK_F_BLK_SIZE | 1UL << VMM_VIRTIO_BLK_F_FLUSH | 1UL << VMM_VIRTIO_RING_F_EVENT_IDX;
#if 0
    | 1UL << VMM_VIRTIO_RING_F_INDIRECT_DESC;
#endif
}

/**
 * @brief          记录 guest 协商下来的 VirtIO 特性位
 *
 * @param[in,out]  dev       VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      select    特性位图的 32 位分段号：0 为低 32 位，1 为高 32 位
 * @param[in]      features  guest 写入的该段特性位图
 *
 * @details        先把 features 覆盖到 vbdev->features 的对应 32 位段，其余段
 *                 保持不变；即 guest 清掉的位会被真正丢弃。
 *
 * @note           select 大于 1 时直接返回，不做任何记录（也不报错，因为回调
 *                 无返回值）。
 */
static void virtio_block_set_guest_features(struct vmm_virtio_device *dev, uint32_t select, uint32_t features)
{
    struct virtio_block_dev *vbdev = dev->emu_data;

    if (1 < select) {
        return;
    }

    vbdev->features &= ~((uint64_t)UINT_MAX << (select * 32));
    vbdev->features |= ((uint64_t)features << (select * 32));
}

/**
 * @brief          按 guest 给出的页帧号建立指定队列
 *
 * @param[in]      dev        VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      vq         队列编号，仅 VIRTIO_BLK_IO_QUEUE（0）有效
 * @param[in]      page_size  guest 侧 vring 的页大小
 * @param[in]      align      guest 侧 vring 的对齐值
 * @param[in]      pfn        guest 侧 vring 起始页帧号
 *
 * @return         队列 0 返回 vmm_virtio_queue_setup() 的结果；其他队列返回
 *                 VMM_ERR_INVALID
 *
 * @note           队列深度固定使用 VIRTIO_BLK_QUEUE_SIZE，忽略 guest 期望的大小。
 */
static int virtio_block_init_vq(struct vmm_virtio_device *dev, uint32_t vq, uint32_t page_size, uint32_t align, uint32_t pfn)
{
    int                      rc;
    struct virtio_block_dev *vbdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_BLK_IO_QUEUE:
            rc = vmm_virtio_queue_setup(&vbdev->vqs[vq], dev->guest, pfn, page_size, VIRTIO_BLK_QUEUE_SIZE, align);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          查询指定队列在 guest 侧的页帧号
 *
 * @param[in]      dev  VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      vq   队列编号，仅 VIRTIO_BLK_IO_QUEUE（0）有效
 *
 * @return         队列 0 返回 vmm_virtio_queue_guest_pfn() 得到的页帧号；
 *                 其他队列返回 VMM_ERR_INVALID
 *
 * @note           队列尚未建立时页帧号为 0，与错误码无法区分；
 *                 vmm_virtio_queue_guest_pfn() 返回物理地址类型，此处按 int
 *                 接收，高位被截断且可能与负错误码混淆。
 */
static int virtio_block_get_pfn_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                      rc;
    struct virtio_block_dev *vbdev = dev->emu_data;

    switch (vq) {
        case VIRTIO_BLK_IO_QUEUE:
            rc = vmm_virtio_queue_guest_pfn(&vbdev->vqs[vq]);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          返回指定队列的最大描述符数量
 *
 * @param[in]      dev  VirtIO 设备实例，本函数未使用
 * @param[in]      vq   队列编号，仅 VIRTIO_BLK_IO_QUEUE（0）有效
 *
 * @return         队列 0 返回 VIRTIO_BLK_QUEUE_SIZE；其他队列返回 0
 */
static int virtio_block_get_size_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int rc;

    switch (vq) {
        case VIRTIO_BLK_IO_QUEUE:
            rc = VIRTIO_BLK_QUEUE_SIZE;
            break;

        default:
            rc = 0;
            break;
    };

    return rc;
}

/**
 * @brief          接受 guest 请求的队列大小
 *
 * @param[in]      dev   VirtIO 设备实例，本函数未使用
 * @param[in]      vq    队列编号，本函数未使用
 * @param[in]      size  guest 请求的队列大小
 *
 * @return         原样返回 size
 *
 * @note           队列深度是静态分配的，此处既不校验也不真正调整大小
 *                 （源码中的 FIXME 表示动态调整尚未实现）。
 */
static int virtio_block_set_size_vq(struct vmm_virtio_device *dev, uint32_t vq, int size)
{
    /* FIXME: dynamic */
    return size;
}

/**
 * @brief          结束一个块设备请求并回填 guest 侧结果
 *
 * @param[in]      vbdev   块设备私有状态，提供设备实例与队列数组
 * @param[in,out]  req     待结束的请求上下文；释放其 read_iov 与 data 并把
 *                         指针置空，请求类型改为 UNKNOWN
 * @param[in]      status  写回 guest 状态字节的取值，取 VMM_VIRTIO_BLK_S_*
 *
 * @details        若本次是成功的读请求且存在目标散列表，先把主机缓冲区 data
 *                 写入 guest 的可写段；随后释放 read_iov 与 data，把 status
 *                 单字节写入请求尾部的 status_iov，按 req->len 把链头登记到
 *                 已用环，并在队列需要通知时调用传输层 notify()（队列号由
 *                 req->vq 在 vqs[] 中的偏移算出）。
 *
 * @note           已用环登记的长度为数据长度，不含状态字节；读请求的数据
 *                 回写发生在状态字节写入之前，二者都依赖 guest 内存可访问。
 */
static void virtio_block_req_done(struct virtio_block_dev *vbdev, struct virtio_block_dev_req *req, uint8_t status)
{
    struct vmm_virtio_device *dev     = vbdev->vdev;
    int                       queueid = req->vq - vbdev->vqs;

    if (req->read_iov && req->len && req->data && (status == VMM_VIRTIO_BLK_S_OK) &&
        (vmm_virtual_disk_get_request_type(&req->r) == VMM_VIRTUAL_DISK_REQUEST_READ)) {
        vmm_virtio_buf_to_iovec_write(dev, req->read_iov, req->read_iov_cnt, req->data, req->len);
    }

    if (req->read_iov) {
        vmm_free(req->read_iov);
        req->read_iov     = NULL;
        req->read_iov_cnt = 0;
    }

    vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_UNKNOWN);

    if (req->data) {
        vmm_free(req->data);
        req->data = NULL;
    }

    vmm_virtio_buf_to_iovec_write(dev, &req->status_iov, 1, &status, 1);

    vmm_virtio_queue_set_used_elem(req->vq, req->head, req->len);

    if (vmm_virtio_queue_should_signal(req->vq)) {
        dev->tra->notify(dev, queueid);
    }
}

/**
 * @brief          虚拟磁盘挂上后端块设备时的回调
 *
 * @param[in]      virtual_disk  完成挂载的虚拟磁盘，其私有数据是块设备模拟器状态
 *
 * @details        从虚拟磁盘读出容量与逻辑块大小，连同固定的段上限
 *                 VIRTIO_BLK_DISK_SEG_MAX 一起写入配置空间，使 guest 看到
 *                 后端设备的尺寸。
 *
 * @note           容量与块大小取自 vbdev->virtual_disk 而非入参 virtual_disk，
 *                 两者由 connect() 保证一致；回调无返回值，出错无法上报。
 */
static void virtio_block_attached(struct vmm_virtual_disk *virtual_disk)
{
    struct virtio_block_dev *vbdev = vmm_virtual_disk_private(virtual_disk);

    DPRINTF("%s: virtual_disk=%s\n", __func__, vmm_virtual_disk_name(virtual_disk));

    vbdev->config.capacity = vmm_virtual_disk_capacity(vbdev->virtual_disk);
    vbdev->config.seg_max = VIRTIO_BLK_DISK_SEG_MAX, vbdev->config.block_size = vmm_virtual_disk_block_size(vbdev->virtual_disk);
}

/**
 * @brief          虚拟磁盘与后端块设备解绑时的回调
 *
 * @param[in]      virtual_disk  已解绑的虚拟磁盘，其私有数据是块设备模拟器状态
 *
 * @details        把配置空间的容量清零、逻辑块大小恢复为默认的扇区大小
 *                 VIRTIO_BLK_SECTOR_SIZE，段上限保持 VIRTIO_BLK_DISK_SEG_MAX 不变，
 *                 使 guest 在拔盘后读到空设备。
 *
 * @note           与 attached 回调一样按逗号表达式一次写两个字段；容量清零后
 *                 已排队的请求不会被撤销。
 */
static void virtio_block_detached(struct vmm_virtual_disk *virtual_disk)
{
    struct virtio_block_dev *vbdev = vmm_virtual_disk_private(virtual_disk);

    DPRINTF("%s: virtual_disk=%s\n", __func__, vmm_virtual_disk_name(virtual_disk));

    vbdev->config.capacity = 0;
    vbdev->config.seg_max = VIRTIO_BLK_DISK_SEG_MAX, vbdev->config.block_size = VIRTIO_BLK_SECTOR_SIZE;
}

/**
 * @brief          虚拟磁盘请求成功完成的回调
 *
 * @param[in]      virtual_disk  完成请求的虚拟磁盘，其私有数据是块设备模拟器状态
 * @param[in]      vreq          已完成的虚拟磁盘请求，内嵌于块设备请求上下文
 *
 * @details        用 container_of() 从 vreq 反查出 virtio_block_dev_req，
 *                 以 VMM_VIRTIO_BLK_S_OK 状态调用 virtio_block_req_done()
 *                 收尾（读请求的数据在此回写 guest）。
 */
static void virtio_block_req_completed(struct vmm_virtual_disk *virtual_disk, struct vmm_virtual_disk_request *vreq)
{
    DPRINTF("%s: virtual_disk=%s\n", __func__, vmm_virtual_disk_name(virtual_disk));

    virtio_block_req_done(vmm_virtual_disk_private(virtual_disk), container_of(vreq, struct virtio_block_dev_req, r), VMM_VIRTIO_BLK_S_OK);
}

/**
 * @brief          虚拟磁盘请求失败的回调
 *
 * @param[in]      virtual_disk  请求失败的虚拟磁盘，其私有数据是块设备模拟器状态
 * @param[in]      vreq          失败的虚拟磁盘请求，内嵌于块设备请求上下文
 *
 * @details        同样反查出块设备请求上下文，但以 VMM_VIRTIO_BLK_S_IOERR
 *                 状态收尾，guest 驱动据此判定该请求为 I/O 错误；失败时不再
 *                 回写数据缓冲区。
 */
static void virtio_block_req_failed(struct vmm_virtual_disk *virtual_disk, struct vmm_virtual_disk_request *vreq)
{
    DPRINTF("%s: virtual_disk=%s\n", __func__, vmm_virtual_disk_name(virtual_disk));

    virtio_block_req_done(vmm_virtual_disk_private(virtual_disk), container_of(vreq, struct virtio_block_dev_req, r), VMM_VIRTIO_BLK_S_IOERR);
}

/**
 * @brief          消费 I/O 队列可用环并提交块设备请求
 *
 * @param[in]      dev    VirtIO 设备实例，用于读写 guest 内存与打印设备名
 * @param[in,out]  vbdev  块设备私有状态，提供队列、请求池、散列表工作区与虚拟磁盘
 *
 * @details        循环直到可用环为空：弹出链头并以该索引取到请求上下文
 *                 （reqs[] 与队列深度同尺寸，故链头即下标），把描述符链解析到
 *                 vbdev->iov；链首段是请求头 vmm_virtio_block_outhdr，末段是
 *                 状态字节，中间各段为数据，据此累加出数据长度 req->len 并记录
 *                 status_iov。随后读出请求头并按 type 分派：
 *                 T_IN 申请主机缓冲区与读散列表后提交读请求（异步，由
 *                 completed/failed 回调收尾）；T_OUT 把 guest 数据读入缓冲区后
 *                 提交写请求；T_FLUSH 直接刷新虚拟磁盘缓存并同步收尾；
 *                 T_GET_ID 以 VMM_VIRTIO_BLK_ID_BYTES 为长度取回后端设备标识
 *                 并写入 guest 段后收尾。
 *
 * @note           解析失败（get_head_iovec 返回错误）只跳过该链头，不登记已用环；
 *                 请求头长度不足时以长度 0 登记已用环但不写状态字节；未识别的
 *                 type 分支既不收尾也不登记已用环，guest 将永远等不到该请求的完成。
 *                 异步提交（T_IN/T_OUT）的收尾工作留给虚拟磁盘回调完成。
 */
static void virtio_block_do_io(struct vmm_virtio_device *dev, struct virtio_block_dev *vbdev)
{
    int                            rc;
    uint16_t                       head, thead;
    uint32_t                       i, iov_cnt, len;
    struct virtio_block_dev_req   *req;
    struct vmm_virtio_queue       *vq = &vbdev->vqs[VIRTIO_BLK_IO_QUEUE];
    struct vmm_virtio_block_outhdr hdr;

    while (vmm_virtio_queue_available(vq)) {
        thead = vmm_virtio_queue_pop(vq);
        req   = &vbdev->reqs[thead];
        rc    = vmm_virtio_queue_get_head_iovec(vq, thead, vbdev->iov, &iov_cnt, &len, &head);

        if (rc) {
            vmm_printf("%s: failed to get iovec (error %d)\n", __func__, rc);
            continue;
        }

        req->vq           = vq;
        req->head         = head;
        req->read_iov     = NULL;
        req->read_iov_cnt = 0;
        req->len          = 0;

        for (i = 1; i < (iov_cnt - 1); i++) {
            req->len += vbdev->iov[i].len;
        }

        req->status_iov.addr = vbdev->iov[iov_cnt - 1].addr;
        req->status_iov.len  = vbdev->iov[iov_cnt - 1].len;
        vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_UNKNOWN);

        len = vmm_virtio_iovec_to_buf_read(dev, &vbdev->iov[0], 1, &hdr, sizeof(hdr));

        if (len < sizeof(hdr)) {
            vmm_virtio_queue_set_used_elem(req->vq, req->head, 0);
            continue;
        }

        switch (hdr.type) {
            case VMM_VIRTIO_BLK_T_IN:
                vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_READ);
                req->data = vmm_malloc(req->len);

                if (!req->data) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                    continue;
                }

                len           = sizeof(struct vmm_virtio_iovec) * (iov_cnt - 2);
                req->read_iov = vmm_malloc(len);

                if (!req->read_iov) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                    continue;
                }

                req->read_iov_cnt = iov_cnt - 2;

                for (i = 0; i < req->read_iov_cnt; i++) {
                    req->read_iov[i].addr = vbdev->iov[i + 1].addr;
                    req->read_iov[i].len  = vbdev->iov[i + 1].len;
                }

                DPRINTF(
                    "%s: VIRTIO_BLK_T_IN dev=%s "
                    "hdr.sector=%" PRIu64 " req->len=%d\n",
                    __func__, dev->name, (uint64_t)hdr.sector, req->len);
                /* Note: We will get failed() or complete() callback
                 * even when no block device attached to virtual disk
                 */
                vmm_virtual_disk_submit_request(vbdev->virtual_disk, &req->r, VMM_VIRTUAL_DISK_REQUEST_READ, hdr.sector, req->data, req->len);
                break;

            case VMM_VIRTIO_BLK_T_OUT:
                vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_WRITE);
                req->data = vmm_malloc(req->len);

                if (!req->data) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                    continue;
                } else {
                    vmm_virtio_iovec_to_buf_read(dev, &vbdev->iov[1], iov_cnt - 2, req->data, req->len);
                }

                DPRINTF(
                    "%s: VIRTIO_BLK_T_OUT dev=%s "
                    "hdr.sector=%" PRIu64 " req->len=%d\n",
                    __func__, dev->name, (uint64_t)hdr.sector, req->len);
                /* Note: We will get failed() or complete() callback
                 * even when no block device attached to virtual disk
                 */
                vmm_virtual_disk_submit_request(vbdev->virtual_disk, &req->r, VMM_VIRTUAL_DISK_REQUEST_WRITE, hdr.sector, req->data, req->len);
                break;

            case VMM_VIRTIO_BLK_T_FLUSH:
                vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_WRITE);
                DPRINTF("%s: VIRTIO_BLK_T_FLUSH dev=%s\n", __func__, dev->name);

                if (vmm_virtual_disk_flush_cache(vbdev->virtual_disk)) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                } else {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_OK);
                }

                break;

            case VMM_VIRTIO_BLK_T_GET_ID:
                vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_READ);
                req->len  = VMM_VIRTIO_BLK_ID_BYTES;
                req->data = vmm_zalloc(req->len);

                if (!req->data) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                    continue;
                }

                req->read_iov = vmm_malloc(sizeof(struct vmm_virtio_iovec));

                if (!req->read_iov) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                    continue;
                }

                req->read_iov_cnt     = 1;
                req->read_iov[0].addr = vbdev->iov[1].addr;
                req->read_iov[0].len  = vbdev->iov[1].len;
                DPRINTF("%s: VIRTIO_BLK_T_GET_ID dev=%s req->len=%d\n", __func__, dev->name, req->len);

                if (vmm_virtual_disk_current_block_device(vbdev->virtual_disk, req->data, req->len)) {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_IOERR);
                } else {
                    virtio_block_req_done(vbdev, req, VMM_VIRTIO_BLK_S_OK);
                }

                break;

            default:
                vmm_printf("%s: unhandled hdr.type=%d\n", __func__, hdr.type);
                break;
        };
    }
}

/**
 * @brief          guest 敲门铃（QueueNotify）时的回调
 *
 * @param[in]      dev  VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      vq   被通知的队列编号，仅 VIRTIO_BLK_IO_QUEUE（0）有效
 *
 * @return         队列 0 处理完一轮请求后返回 VMM_OK；其他队列返回 VMM_ERR_INVALID
 *
 * @note           队列 0 分支只调用 virtio_block_do_io()，该函数无返回值，
 *                 因此请求解析或提交的失败不会反映到本回调的返回值上。
 */
static int virtio_block_notify_vq(struct vmm_virtio_device *dev, uint32_t vq)
{
    int                      rc    = VMM_OK;
    struct virtio_block_dev *vbdev = dev->emu_data;

    DPRINTF("%s: dev=%s vq=%d\n", __func__, dev->name, vq);

    switch (vq) {
        case VIRTIO_BLK_IO_QUEUE:
            virtio_block_do_io(dev, vbdev);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    return rc;
}

/**
 * @brief          guest 改写设备状态字时的回调
 *
 * @param[in]      dev        VirtIO 设备实例，本函数未使用
 * @param[in]      new_status guest 写入的完整状态字，本函数未使用
 *
 * @note           块设备模拟器不依赖 ACK/DRIVER/FEATURES_OK 等状态推进流程，
 *                 故函数体为空，队列与请求的状态全由 init_vq/notify_vq 驱动。
 */
static void virtio_block_status_changed(struct vmm_virtio_device *dev, uint32_t new_status)
{
    /* Nothing to do here. */
}

/**
 * @brief          把配置空间指定偏移起的字节读出给 guest
 *
 * @param[in]      dev      VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      offset   配置空间内的起始偏移（字节）
 * @param[out]     dst      guest 侧缓冲区，按字节顺序收到配置内容
 * @param[in]      dst_len  期望读取的字节数
 *
 * @return         恒为 VMM_OK
 *
 * @details        从 vbdev->config 的首字节开始逐字节复制到 dst，复制长度取
 *                 dst_len 与「配置结构剩余长度」中的较小者，因此越界的偏移
 *                 只会导致实际不拷贝任何字节。
 */
static int virtio_block_read_config(struct vmm_virtio_device *dev, uint32_t offset, void *dst, uint32_t dst_len)
{
    uint32_t                 i;
    struct virtio_block_dev *vbdev = dev->emu_data;
    uint8_t                 *src   = (uint8_t *)&vbdev->config;

    DPRINTF("%s: dev=%s offset=%d dst=%p dst_len=%d\n", __func__, dev->name, offset, dst, dst_len);

    for (i = 0; (i < dst_len) && ((offset + i) < sizeof(vbdev->config)); i++) {
        ((uint8_t *)dst)[i] = src[offset + i];
    }

    return VMM_OK;
}

/**
 * @brief          把 guest 写入的字节覆盖到配置空间
 *
 * @param[in]      dev      VirtIO 设备实例，其 emu_data 指向块设备私有状态
 * @param[in]      offset   配置空间内的起始偏移（字节）
 * @param[in]      src      guest 侧数据源，逐字节写入配置结构
 * @param[in]      src_len  期望写入的字节数
 *
 * @return         恒为 VMM_OK
 *
 * @details        与 read_config 对称：按 src_len 与「配置结构剩余长度」的较小
 *                 者逐字节写入 vbdev->config。
 *
 * @note           容量、块大小等只应由主机设定的字段同样可被 guest 改写，
 *                 写回后 attached/detached 回调才会重新覆盖这些字段。
 */
static int virtio_block_write_config(struct vmm_virtio_device *dev, uint32_t offset, void *src, uint32_t src_len)
{
    uint32_t                 i;
    struct virtio_block_dev *vbdev = dev->emu_data;
    uint8_t                 *dst   = (uint8_t *)&vbdev->config;

    DPRINTF("%s: dev=%s offset=%d src=%p src_len=%d\n", __func__, dev->name, offset, src, src_len);

    for (i = 0; (i < src_len) && ((offset + i) < sizeof(vbdev->config)); i++) {
        dst[offset + i] = ((uint8_t *)src)[i];
    }

    return VMM_OK;
}

/**
 * @brief          复位块设备模拟器，撤销在途请求并清除队列
 *
 * @param[in]      dev  VirtIO 设备实例，其 emu_data 指向块设备私有状态
 *
 * @return         VMM_OK 表示复位完成；否则为 vmm_virtio_queue_cleanup() 的错误码
 *
 * @details        遍历请求池：类型不是 UNKNOWN（即已提交给虚拟磁盘）的请求先
 *                 调用 vmm_virtual_disk_abort_request() 撤销，然后整块清零请求
 *                 上下文并把类型重新置为 UNKNOWN；最后清理 I/O 队列的映射与
 *                 运行时状态。
 *
 * @note           清零会丢弃请求里已 malloc 的 read_iov 与 data 指针，复位时
 *                 这两处内存无法释放；撤销是异步的，其完成/失败回调仍可能访问
 *                 已被清零的请求上下文。
 */
static int virtio_block_reset(struct vmm_virtio_device *dev)
{
    int                          i, rc;
    struct virtio_block_dev_req *req;
    struct virtio_block_dev     *vbdev = dev->emu_data;

    DPRINTF("%s: dev=%s\n", __func__, dev->name);

    for (i = 0; i < VIRTIO_BLK_QUEUE_SIZE; i++) {
        req = &vbdev->reqs[i];

        if (vmm_virtual_disk_get_request_type(&req->r) != VMM_VIRTUAL_DISK_REQUEST_UNKNOWN) {
            vmm_virtual_disk_abort_request(vbdev->virtual_disk, &req->r);
        }

        memset(req, 0, sizeof(*req));
        vmm_virtual_disk_set_request_type(&req->r, VMM_VIRTUAL_DISK_REQUEST_UNKNOWN);
    }

    rc = vmm_virtio_queue_cleanup(&vbdev->vqs[VIRTIO_BLK_IO_QUEUE]);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief          设备与块模拟器匹配成功时的连接回调
 *
 * @param[in,out]  dev  VirtIO 设备实例；成功时把块设备私有状态写入其 emu_data
 * @param[in]      emu  匹配到的 VirtIO 模拟器实例，仅用于调试打印其名称
 *
 * @return         VMM_OK 表示绑定成功；VMM_ERR_NOMEM 表示私有状态分配失败；
 *                 VMM_ERR_FAIL 表示虚拟磁盘创建失败
 *
 * @details        分配并清零 vbdev，记录所属设备，把配置空间初始化为容量 0、
 *                 段上限 VIRTIO_BLK_DISK_SEG_MAX、块大小 512 字节；以本文件的
 *                 四个回调（挂接/解绑/完成/失败）创建同名虚拟磁盘后端；若
 *                 guest 设备树节点带有 "blkdev" 字符串属性，则据此挂上对应的
 *                 后端块设备；最后把私有状态挂到 dev->emu_data。
 *
 * @note           虚拟磁盘创建失败时已释放私有状态，但 dev->emu_data 保持原值；
 *                 emu 参数除调试外未参与逻辑。
 */
static int virtio_block_connect(struct vmm_virtio_device *dev, struct vmm_virtio_emulator *emu)
{
    const char              *attr;
    struct virtio_block_dev *vbdev;

    DPRINTF("%s: dev=%s emu=%s\n", __func__, dev->name, emu->name);

    vbdev = vmm_zalloc(sizeof(struct virtio_block_dev));

    if (!vbdev) {
        vmm_printf("Failed to allocate virtio block device....\n");
        return VMM_ERR_NOMEM;
    }

    vbdev->vdev            = dev;

    vbdev->config.capacity = 0;
    vbdev->config.seg_max = VIRTIO_BLK_DISK_SEG_MAX, vbdev->config.block_size = VIRTIO_BLK_SECTOR_SIZE;

    vbdev->virtual_disk = vmm_virtual_disk_create(
        dev->name, VIRTIO_BLK_SECTOR_SIZE, virtio_block_attached, virtio_block_detached, virtio_block_req_completed, virtio_block_req_failed, vbdev);

    if (!vbdev->virtual_disk) {
        vmm_free(vbdev);
        return VMM_ERR_FAIL;
    }

    /* Attach block device */
    if (vmm_device_tree_read_string(dev->edev->node, "blkdev", &attr) == VMM_OK) {
        vmm_virtual_disk_attach_block_device(vbdev->virtual_disk, attr);
    }

    dev->emu_data = vbdev;

    return VMM_OK;
}

/**
 * @brief          设备注销或模拟器注销时的断开回调
 *
 * @param[in]      dev  VirtIO 设备实例，其 emu_data 指向待释放的块设备私有状态
 *
 * @details        销毁 connect() 创建的虚拟磁盘后端，随后释放私有状态本身。
 *
 * @note           未先复位队列，也未清空 dev->emu_data；若虚拟磁盘仍有在途请求，
 *                 其完成/失败回调会访问已释放的私有状态。此外本函数不校验
 *                 dev->emu_data 是否为 NULL（连接失败时即为 NULL），直接解引用
 *                 会崩溃。
 */
static void virtio_block_disconnect(struct vmm_virtio_device *dev)
{
    struct virtio_block_dev *vbdev = dev->emu_data;

    DPRINTF("%s: dev=%s\n", __func__, dev->name);

    vmm_virtual_disk_destroy(vbdev->virtual_disk);
    vmm_free(vbdev);
}

/** 模拟器匹配表：仅支持 VMM_VIRTIO_ID_BLOCK 设备类型，以空元素结束 */
struct vmm_virtio_device_id virtio_block_emu_id[] = {
    {.type = VMM_VIRTIO_ID_BLOCK},
    {},
};

/** VirtIO 块设备模拟器实例，注册后由设备与模拟器按 id_table 配对 */
struct vmm_virtio_emulator virtio_block = {
    .name               = "virtio_block",
    .id_table           = virtio_block_emu_id,

    /* VirtIO operations */
    .get_host_features  = virtio_block_get_host_features,
    .set_guest_features = virtio_block_set_guest_features,
    .init_vq            = virtio_block_init_vq,
    .get_pfn_vq         = virtio_block_get_pfn_vq,
    .get_size_vq        = virtio_block_get_size_vq,
    .set_size_vq        = virtio_block_set_size_vq,
    .notify_vq          = virtio_block_notify_vq,
    .status_changed     = virtio_block_status_changed,

    /* Emulator operations */
    .read_config        = virtio_block_read_config,
    .write_config       = virtio_block_write_config,
    .reset              = virtio_block_reset,
    .connect            = virtio_block_connect,
    .disconnect         = virtio_block_disconnect,
};

/**
 * @brief          模块初始化入口，注册 VirtIO 块设备模拟器
 *
 * @return         透传 vmm_virtio_register_emulator() 的返回值，
 *                 VMM_OK 表示注册成功
 */
static int __init virtio_block_init(void)
{
    return vmm_virtio_register_emulator(&virtio_block);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit virtio_block_exit(void)
{
    vmm_virtio_unregister_emulator(&virtio_block);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
