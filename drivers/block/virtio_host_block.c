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
 * @file virtio_host_block.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief VirtIO host block device driver.
 */

#include <block/vmm_block_device.h>
#include <block/vmm_block_request_queue.h>
#include <drv/virtio_host.h>
#include <libs/fifo.h>
#include <libs/idr.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vio/vmm_virtio_block.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(vblk, ...) vmm_linfo((vblk)->vdev->dev.name, __VA_ARGS__)
#else
#define DPRINTF(vblk, ...)
#endif

#define MODULE_DESC      "VirtIO Host Block Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VIRTIO_HOST_IPRIORITY + 1)
#define MODULE_INIT      virtio_host_block_init
#define MODULE_EXIT      virtio_host_block_exit

struct virtio_host_block_req {
    vmm_request_t                 *r;
    vmm_completion_t              *cmpl;
    struct virtio_host_block      *vblk;
    struct vmm_virtio_block_outhdr hdr;
    uint8_t                        status;
    struct virtio_host_iovec       iovec[3];
    struct virtio_host_iovec      *ivs[3];
};

struct virtio_host_block {
    int                        index;
    struct virtio_host_device *vdev;

    bool     read_only;
    uint64_t num_blocks;
    uint32_t block_size;
    uint32_t seg_size;

    uint16_t                   num_vqs;
    struct virtio_host_queue **vqs;

    uint32_t                      max_reqs;
    struct virtio_host_block_req *reqs;
    struct fifo                  *reqs_fifo;

    uint8_t raw_serial[VMM_VIRTIO_BLK_ID_BYTES];
    char    serial[VMM_VIRTIO_BLK_ID_BYTES * 2 + 1];

    vmm_block_request_queue_t *brq;
    vmm_block_device_t        *block_device;
};

static DEFINE_IDA(vd_index_ida);

/**
 * @brief 提交一次 VirtIO 块读请求
 *
 * @details 从空闲请求池取出一个请求项，填写 VirtIO 块请求头（类型为 IN、
 *          ioprio 为 0、sector 为请求的 lba），把中间 iovec 指向请求数据缓冲
 *          区、长度按块数乘以块大小计算，然后以 1 个出向描述符（请求头）加
 *          2 个入向描述符（数据与状态）挂到第 0 个 VirtIO 队列并通知后端。
 *          入队失败时把请求项归还空闲池并返回错误。
 *
 * @param[in] brq 块请求队列（实现中未使用）
 * @param[in] r 块请求，使用 lba、bcnt 与 data
 * @param[in] private 指向 struct virtio_host_block
 *
 * @return VMM_OK 表示请求已提交（完成情况由 done 回调异步上报）；
 *         VMM_ERR_IO 表示空闲请求池已空；其他为 VirtIO 队列入队错误
 */

static int virtio_host_block_read(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    int                           rc;
    struct virtio_host_block     *vblk = private;
    struct virtio_host_block_req *req;

    if (!fifo_dequeue(vblk->reqs_fifo, &req)) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to dequeue free request\n");
        return VMM_ERR_IO;
    }

    req->r                = r;
    req->cmpl             = NULL;
    req->hdr.type         = cpu_to_virtio32(vblk->vdev, VMM_VIRTIO_BLK_T_IN);
    req->hdr.ioprio       = 0;
    req->hdr.sector       = cpu_to_virtio64(vblk->vdev, r->lba);
    req->iovec[1].buf     = r->data;
    req->iovec[1].buf_len = r->bcnt * vblk->block_size;

    DPRINTF(vblk, "%s: req=0x%p lba=%" PRIu64 " bcnt=%d data=0x%p\n", __func__, req, req->r->lba, req->r->bcnt, req->r->data);

    rc = virtio_host_queue_add_iovecs(vblk->vqs[0], req->ivs, 1, 2, req);

    if (rc) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to add iovecs to VirtIO host queue\n");
        req->r    = NULL;
        req->cmpl = NULL;
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
        return rc;
    }

    virtio_host_queue_kick(vblk->vqs[0]);

    return VMM_OK;
}

/**
 * @brief 提交一次 VirtIO 块写请求
 *
 * @details 从空闲请求池取出一个请求项，填写 VirtIO 块请求头（类型为 OUT、
 *          ioprio 为 0、sector 为请求的 lba），把中间 iovec 指向请求数据缓冲
 *          区，然后以 2 个出向描述符（请求头与数据）加 1 个入向描述符（状态）
 *          挂到第 0 个 VirtIO 队列并通知后端。入队失败时归还请求项。
 *
 * @param[in] brq 块请求队列（实现中未使用）
 * @param[in] r 块请求，使用 lba、bcnt 与 data
 * @param[in] private 指向 struct virtio_host_block
 *
 * @return VMM_OK 表示请求已提交；VMM_ERR_IO 表示空闲请求池已空；其他为
 *         VirtIO 队列入队错误
 */

static int virtio_host_block_write(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    int                           rc;
    struct virtio_host_block     *vblk = private;
    struct virtio_host_block_req *req;

    if (!fifo_dequeue(vblk->reqs_fifo, &req)) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to dequeue free request\n");
        return VMM_ERR_IO;
    }

    req->r                = r;
    req->cmpl             = NULL;
    req->hdr.type         = cpu_to_virtio32(vblk->vdev, VMM_VIRTIO_BLK_T_OUT);
    req->hdr.ioprio       = 0;
    req->hdr.sector       = cpu_to_virtio64(vblk->vdev, r->lba);
    req->iovec[1].buf     = r->data;
    req->iovec[1].buf_len = r->bcnt * vblk->block_size;

    DPRINTF(vblk, "%s: req=0x%p lba=%" PRIu64 " bcnt=%d data=0x%p\n", __func__, req, req->r->lba, req->r->bcnt, req->r->data);

    rc = virtio_host_queue_add_iovecs(vblk->vqs[0], req->ivs, 2, 1, req);

    if (rc) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to add iovecs to VirtIO host queue\n");
        req->r    = NULL;
        req->cmpl = NULL;
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
        return rc;
    }

    virtio_host_queue_kick(vblk->vqs[0]);

    return VMM_OK;
}

/**
 * @brief 提交一次 VirtIO 块缓存刷新请求
 *
 * @details 取出空闲请求项，填写类型为 FLUSH 的请求头，把第 1 个 iovec 指向
 *          状态缓冲区（与第 2 个 iovec 相同），以 1 个出向描述符加 1 个入向
 *          描述符提交到第 0 个 VirtIO 队列并通知后端；该请求不关联块请求，
 *          完成后仅归还请求项。
 *
 * @param[in] brq 块请求队列（实现中未使用）
 * @param[in] private 指向 struct virtio_host_block
 */

static void virtio_host_block_flush(vmm_block_request_queue_t *brq, void *private)
{
    int                           rc;
    struct virtio_host_block     *vblk = private;
    struct virtio_host_block_req *req;

    if (!fifo_dequeue(vblk->reqs_fifo, &req)) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to dequeue free request\n");
        return;
    }

    req->r                = NULL;
    req->cmpl             = NULL;
    req->hdr.type         = cpu_to_virtio32(vblk->vdev, VMM_VIRTIO_BLK_T_FLUSH);
    req->hdr.ioprio       = 0;
    req->hdr.sector       = 0;
    req->iovec[1].buf     = req->iovec[2].buf;
    req->iovec[1].buf_len = req->iovec[2].buf_len;

    DPRINTF(vblk, "%s: req=0x%p\n", __func__, req);

    rc = virtio_host_queue_add_iovecs(vblk->vqs[0], req->ivs, 1, 1, req);

    if (rc) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to add iovecs to VirtIO host queue\n");
        req->r    = NULL;
        req->cmpl = NULL;
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
        return;
    }

    virtio_host_queue_kick(vblk->vqs[0]);

    return;
}

#define VIRTIO_HOST_BLK_DONE_BUDGET 8

/**
 * @brief 处理已完成 VirtIO 块请求的工作队列回调
 *
 * @details 循环从第 0 个 VirtIO 队列取回已用缓冲区：若关联了块请求，则按
 *          读、写、刷新三种可能的返回长度校验，再按设备状态码换算成
 *          VMM_OK、VMM_ERR_IO、VMM_ERR_NOTSUPP 或 VMM_ERR_FAIL（长度不符时为
 *          VMM_ERR_INVALID），通过异步完成接口回填结果；若关联了完成量则触发
 *          它；最后归还请求项。本轮处理完后若队列仍有已用缓冲区，则重新排队
 *          本工作项。
 *
 * @param[in] brq 块请求队列，用于异步完成请求与重新排队
 * @param[in] private 指向 struct virtio_host_block
 *
 * @note 循环变量 i 在循环体内从未递增，while 条件恒为真，
 *       VIRTIO_HOST_BLK_DONE_BUDGET 设定的预算实际不起作用，一次回调会清空
 *       整个已完成队列；属代码现状，本批仅登记不改。
 */

static void virtio_host_block_done_work(vmm_block_request_queue_t *brq, void *private)
{
    int                           err;
    uint32_t                      i, len, exp0, exp1, exp2;
    struct virtio_host_block     *vblk = private;
    struct virtio_host_block_req *req;

    i = 0;

    do {
        req = virtio_host_queue_get_buf(vblk->vqs[0], &len);

        if (!req) {
            break;
        }

        if (req->r) {
            DPRINTF(
                vblk,
                "%s: req=0x%p lba=%" PRIu64 " "
                "bcnt=%d data=0x%p\n",
                __func__, req, req->r->lba, req->r->bcnt, req->r->data);

            exp0 = sizeof(req->status);

            exp1 = sizeof(req->hdr);
            exp1 += req->r->bcnt * vblk->block_size;
            exp1 += sizeof(req->status);

            exp2 = req->r->bcnt * vblk->block_size;
            exp2 += sizeof(req->status);

            DPRINTF(
                vblk,
                "%s: req=0x%p exp0=%d exp1=%d exp2=%d "
                "len=%d status=%d\n",
                __func__, req, exp0, exp1, exp2, len, req->status);

            if ((len == exp0) || (len == exp1) || (len == exp2)) {
                switch (req->status) {
                    case VMM_VIRTIO_BLK_S_OK:
                        err = VMM_OK;
                        break;

                    case VMM_VIRTIO_BLK_S_IOERR:
                        err = VMM_ERR_IO;
                        break;

                    case VMM_VIRTIO_BLK_S_UNSUPP:
                        err = VMM_ERR_NOTSUPP;
                        break;

                    default:
                        err = VMM_ERR_FAIL;
                        break;
                };
            } else {
                err = VMM_ERR_INVALID;
            }

            vmm_block_request_queue_async_done(vblk->brq, req->r, err);
        } else if (req->cmpl) {
            DPRINTF(vblk, "%s: req=0x%p cmpl=0x%p len=%d\n", __func__, req, req->cmpl, len);

            vmm_completion_complete(req->cmpl);
        } else {
            DPRINTF(vblk, "%s: req=0x%p len=%d\n", __func__, req, len);
        }

        req->r    = NULL;
        req->cmpl = NULL;
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
    } while (i < VIRTIO_HOST_BLK_DONE_BUDGET);

    if (virtio_host_queue_have_buf(vblk->vqs[0])) {
        vmm_block_request_queue_queue_work(vblk->brq, virtio_host_block_done_work, vblk);
    }
}

/**
 * @brief VirtIO 队列的完成通知回调
 *
 * @details 从队列取得所属 VirtIO 块设备，把 virtio_host_block_done_work 排入
 *          块请求队列的工作队列，真正的处理在工作者上下文中完成。
 *
 * @param[in] vq 产生完成事件的 VirtIO 队列，其 vdev 的 private 指向块设备
 */

static void virtio_host_block_done(struct virtio_host_queue *vq)
{
    struct virtio_host_block *vblk = vq->vdev->private;

    vmm_block_request_queue_queue_work(vblk->brq, virtio_host_block_done_work, vblk);
}

/**
 * @brief 读取并格式化 VirtIO 块设备的序列号
 *
 * @details 取出空闲请求项，填写类型为 GET_ID 的请求头，把第 1 个 iovec 指向
 *          raw_serial 缓冲区，以 1 个出向加 2 个入向描述符提交并通知后端，
 *          然后阻塞等待本请求的本地完成量；返回后把序列号按字节倒序展开成
 *          十六进制字符串存入 serial。
 *
 * @param[in,out] vblk VirtIO 块设备，输出写入 serial 字段
 *
 * @note 高半字节取的是 sc 右移 16 位（uint8_t 下恒为 0），应右移 4 位，导致
 *       序列号每个字节的第二位十六进制字符恒为 0；另外描述符入队失败后没有
 *       返回，仍会等待一个永远不会被触发的完成量；均属代码现状，本批仅登记
 *       不改。
 */

static void virtio_host_block_read_serial(struct virtio_host_block *vblk)
{
    uint8_t                       sc;
    int                           i, rc;
    vmm_completion_t              cmpl;
    struct virtio_host_block_req *req;
    const char                    hexchar[] = "0123456789abcdef";

    if (!fifo_dequeue(vblk->reqs_fifo, &req)) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to dequeue free request\n");
        return;
    }

    INIT_COMPLETION(&cmpl);

    DPRINTF(vblk, "%s: req=0x%p cmpl=0x%p\n", __func__, req, &cmpl);

    req->r                = NULL;
    req->cmpl             = &cmpl;
    req->hdr.type         = cpu_to_virtio32(vblk->vdev, VMM_VIRTIO_BLK_T_GET_ID);
    req->hdr.ioprio       = 0;
    req->hdr.sector       = 0;
    req->iovec[1].buf     = vblk->raw_serial;
    req->iovec[1].buf_len = VMM_VIRTIO_BLK_ID_BYTES;

    rc                    = virtio_host_queue_add_iovecs(vblk->vqs[0], req->ivs, 1, 2, req);

    if (rc) {
        vmm_lerror(vblk->vdev->dev.name, "Failed to add iovecs to VirtIO host queue\n");
        req->r    = NULL;
        req->cmpl = NULL;
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
    }

    virtio_host_queue_kick(vblk->vqs[0]);

    vmm_completion_wait(&cmpl);

    for (i = 0; i < VMM_VIRTIO_BLK_ID_BYTES; i++) {
        sc                      = vblk->raw_serial[VMM_VIRTIO_BLK_ID_BYTES - i - 1];
        vblk->serial[2 * i]     = hexchar[sc & 0xf];
        vblk->serial[2 * i + 1] = hexchar[(sc >> 16) & 0xf];
    }
}

/**
 * @brief 初始化 VirtIO 块请求池
 *
 * @details 以第 0 个队列空闲描述符数的一半作为最大请求数（未使用间接描述符，
 *          每个请求消耗两个描述符），分配请求数组并按该数量分配指针 FIFO；
 *          随后初始化每个请求项的三个 iovec（请求头、数据、状态）与 iovec
 *          指针数组，并把请求项全部压入空闲 FIFO。
 *
 * @param[in,out] vblk VirtIO 块设备，其 vqs[0] 必须已就绪
 *
 * @return VMM_OK 表示成功；VMM_ERR_NOMEM 表示请求数组或 FIFO 分配失败
 */

static int virtio_host_block_init_pool(struct virtio_host_block *vblk)
{
    int                           i;
    struct virtio_host_block_req *req;

    /* Setup max requests count
     * Note: We don't use indirect descriptors so
     * max requests count is half available descriptors
     */
    vblk->max_reqs = vblk->vqs[0]->num_free / 2;

    vblk->reqs     = vmm_zalloc(vblk->max_reqs * sizeof(*vblk->reqs));

    if (!vblk->reqs) {
        return VMM_ERR_NOMEM;
    }

    vblk->reqs_fifo = fifo_alloc(sizeof(void *), vblk->max_reqs);

    if (!vblk->reqs_fifo) {
        vmm_free(vblk->reqs);
        return VMM_ERR_NOMEM;
    }

    for (i = 0; i < vblk->max_reqs; i++) {
        req                   = &vblk->reqs[i];
        req->r                = NULL;
        req->cmpl             = NULL;
        req->vblk             = vblk;
        req->iovec[0].buf     = &req->hdr;
        req->iovec[0].buf_len = sizeof(req->hdr);
        req->iovec[1].buf     = NULL;
        req->iovec[1].buf_len = 0;
        req->iovec[2].buf     = &req->status;
        req->iovec[2].buf_len = sizeof(req->status);
        req->ivs[0]           = &req->iovec[0];
        req->ivs[1]           = &req->iovec[1];
        req->ivs[2]           = &req->iovec[2];
        fifo_enqueue(vblk->reqs_fifo, &req, TRUE);
    }

    return VMM_OK;
}

/**
 * @brief 释放 VirtIO 块请求池
 *
 * @details 释放空闲 FIFO 与请求数组；调用前必须保证没有请求仍在队列中。
 *
 * @param[in] vblk VirtIO 块设备
 */

static void virtio_host_block_cleanup_pool(struct virtio_host_block *vblk)
{
    fifo_free(vblk->reqs_fifo);
    vmm_free(vblk->reqs);
}

/**
 * @brief 创建 VirtIO 块设备使用的虚拟队列
 *
 * @details 若后端声明了多队列特性则读取队列数，否则使用 1 个队列；分配队列
 *          指针数组、回调数组与名称数组，为每个队列命名 vblk.N 并统一使用
 *          virtio_host_block_done 作为完成回调，最后调用 virtio_host_find_vqs()
 *          创建队列。成功路径释放名称与回调数组，失败路径按已分配的层级逐级
 *          回滚。
 *
 * @param[in,out] vblk VirtIO 块设备，输出写入 num_vqs 与 vqs
 *
 * @return VMM_OK 表示成功；VMM_ERR_NOMEM 表示内存分配失败；其他为创建队列
 *         返回的错误码
 *
 * @note 虽然可能创建多个队列，但收发与完成处理始终只使用 vqs[0]。
 */

static int virtio_host_block_init_vqs(struct virtio_host_block *vblk)
{
    int                           i, rc = VMM_OK;
    virtio_host_queue_callback_t *callbacks = NULL;
    char                        **names;

    rc = virtio_cread_feature(vblk->vdev, VMM_VIRTIO_BLK_F_MQ, struct vmm_virtio_block_config, num_queues, &vblk->num_vqs);

    if (rc) {
        vblk->num_vqs = 1;
    }

    vblk->vqs = vmm_zalloc(vblk->num_vqs * sizeof(*vblk->vqs));

    if (!vblk->vqs) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    callbacks = vmm_zalloc(vblk->num_vqs * sizeof(*callbacks));

    if (!callbacks) {
        rc = VMM_ERR_NOMEM;
        goto fail_free_vqs;
    }

    names = vmm_zalloc(vblk->num_vqs * sizeof(*names));

    if (!names) {
        rc = VMM_ERR_NOMEM;
        goto fail_free_callbacks;
    }

    for (i = 0; i < vblk->num_vqs; i++) {
        vblk->vqs[i] = NULL;
        callbacks[i] = virtio_host_block_done;
        names[i]     = vmm_zalloc(VMM_FIELD_NAME_SIZE);

        if (!names[i]) {
            rc = VMM_ERR_NOMEM;
            goto fail_free_names;
        }

        vmm_snprintf(names[i], VMM_FIELD_NAME_SIZE, "vblk.%d", i);
    }

    rc = virtio_host_find_vqs(vblk->vdev, vblk->num_vqs, vblk->vqs, callbacks, names);

    if (rc) {
        goto fail_free_names;
    }

    for (i = 0; i < vblk->num_vqs; i++) {
        if (!names[i]) {
            continue;
        }

        vmm_free(names[i]);
        names[i] = NULL;
    }

    vmm_free(names);
    vmm_free(callbacks);

    return VMM_OK;

fail_free_names:

    for (i = 0; i < vblk->num_vqs; i++) {
        if (!names[i]) {
            continue;
        }

        vmm_free(names[i]);
        names[i] = NULL;
    }

    vmm_free(names);
fail_free_callbacks:
    vmm_free(callbacks);
fail_free_vqs:
    vmm_free(vblk->vqs);
fail:
    return rc;
}

/**
 * @brief 销毁 VirtIO 块设备的虚拟队列
 *
 * @details 调用 virtio_host_del_vqs() 让后端释放队列，再释放队列指针数组。
 *
 * @param[in] vblk VirtIO 块设备
 */

static void virtio_host_block_cleanup_vqs(struct virtio_host_block *vblk)
{
    virtio_host_del_vqs(vblk->vdev);
    vmm_free(vblk->vqs);
}

/**
 * @brief 按磁盘编号生成块设备名
 *
 * @details 沿用 Linux 的命名规则：前缀后接以 26 为基、从 a 开始的字母序列
 *          （0 对应 a，25 对应 z，26 对应 aa 等）。函数从缓冲区尾部向前写入
 *          字母，写满到前缀末尾仍不够用时返回错误；随后把字母序列前移到前缀
 *          之后并复制前缀。
 *
 * @param[in] prefix 设备名前缀，例如 vd
 * @param[in] index 磁盘编号
 * @param[out] buf 输出缓冲区
 * @param[in] buflen 输出缓冲区长度，需容纳前缀、编号与结尾 0
 *
 * @return 0 表示成功；VMM_ERR_INVALID 表示缓冲区放不下该编号
 */

static int virtio_host_block_name_format(char *prefix, int index, char *buf, int buflen)
{
    const int base  = 'z' - 'a' + 1;
    char     *begin = buf + strlen(prefix);
    char     *end   = buf + buflen;
    char     *p;
    int       unit;

    p    = end - 1;
    *p   = '\0';
    unit = base;

    do {
        if (p == begin) {
            return VMM_ERR_INVALID;
        }

        *--p  = 'a' + umod32(index, unit);
        index = udiv32(index, unit) - 1;
    } while (index >= 0);

    memmove(begin, p, end - p);
    memcpy(buf, prefix, strlen(prefix));

    return 0;
}

static vmm_block_request_queue_ops_t virtio_host_block_rq_ops = {
    .read = virtio_host_block_read, .write = virtio_host_block_write, .flush = virtio_host_block_flush};

/**
 * @brief VirtIO 块设备驱动探测
 *
 * @details 分配块设备实例并申请唯一编号；读取只读特性、必备的容量字段（为 0
 *          视为无设备）以及可选的段大小与块大小（缺省分别为 U32_MAX 与 512），
 *          块大小不为 512 时按 512 字节单位换算容量；接着创建虚拟队列与请求
 *          池、分配并填写块设备（名称由编号生成、只读标志、父设备、块数与块
 *          大小），创建深度为最大请求数的块请求队列；把实例挂到 VirtIO 设备的
 *          private、标记设备就绪，注册块设备后读取序列号并打印信息。任一步
 *          失败都按已完成的步骤逐级回滚。
 *
 * @param[in] vdev VirtIO 设备
 *
 * @return VMM_OK 表示成功；VMM_ERR_NOMEM 表示内存分配失败；VMM_ERR_NODEV
 *         表示容量为 0；其他为编号申请、队列创建、名称生成或块设备注册的
 *         错误码
 */

static int virtio_host_block_probe(struct virtio_host_device *vdev)
{
    int                       rc = VMM_OK;
    struct virtio_host_block *vblk;

    /* Allocate virtio host block device */
    vblk = vmm_zalloc(sizeof(*vblk));

    if (!vblk) {
        vmm_lerror(vdev->dev.name, "failed to alloc virtio_host_block\n");
        return VMM_ERR_NOMEM;
    }

    /* Assign an unique index and hence name. */
    rc = ida_simple_get(&vd_index_ida, 0, 0, 0);

    if (rc < 0) {
        vmm_lerror(vdev->dev.name, "failed to alloc virtio_host_block index\n");
        goto fail_free_vblk;
    }

    vblk->index = rc;
    vblk->vdev  = vdev;

    /* If disk is read-only in the host, then we should obey */
    if (virtio_host_has_feature(vdev, VMM_VIRTIO_BLK_F_RO)) {
        vblk->read_only = true;
    } else {
        vblk->read_only = false;
    }

    /* Host must always specify the capacity. */
    virtio_cread(vdev, struct vmm_virtio_block_config, capacity, &vblk->num_blocks);

    if (!vblk->num_blocks) {
        vmm_linfo(vdev->dev.name, "zero capacity hence no block device\n");
        rc = VMM_ERR_NODEV;
        goto fail_free_index;
    }

    /* Host can optionally specify maximum segment size and number of
     * segments. */
    rc = virtio_cread_feature(vdev, VMM_VIRTIO_BLK_F_SIZE_MAX, struct vmm_virtio_block_config, size_max, &vblk->seg_size);

    if (rc) {
        vblk->seg_size = U32_MAX;
    }

    /* Host can optionally specify the block size of the device */
    rc = virtio_cread_feature(vdev, VMM_VIRTIO_BLK_F_BLK_SIZE, struct vmm_virtio_block_config, block_size, &vblk->block_size);

    if (rc) {
        vblk->block_size = 512;
    }

    if (vblk->block_size != 512) {
        vblk->num_blocks = udiv64((vblk->num_blocks * 512), vblk->block_size);
    }

    /* Setup VirtIO host queues */
    rc = virtio_host_block_init_vqs(vblk);

    if (rc) {
        vmm_lerror(vdev->dev.name, "failed to setup virtio_host queues\n");
        goto fail_free_index;
    }

    /* Setup requests pool */
    rc = virtio_host_block_init_pool(vblk);

    if (rc) {
        vmm_lerror(vdev->dev.name, "failed to setup requests pool\n");
        goto fail_free_vqs;
    }

    /* Allocate block device instance */
    vblk->block_device = vmm_block_device_alloc();

    if (!vblk->block_device) {
        vmm_lerror(vdev->dev.name, "failed to alloc block device\n");
        rc = VMM_ERR_NOMEM;
        goto fail_free_pool;
    }

    /* Setup block device instance */
    rc = virtio_host_block_name_format("vd", vblk->index, vblk->block_device->name, sizeof(vblk->block_device->name));

    if (rc) {
        vmm_lerror(vdev->dev.name, "failed to generate block device name\n");
        goto fail_free_bdev;
    }

    vmm_snprintf(vblk->block_device->desc, sizeof(vblk->block_device->desc), "VirtIO host block device");
    vblk->block_device->dev.parent = &vblk->vdev->dev;
    vblk->block_device->flags      = (vblk->read_only) ? VMM_BLOCK_DEVICE_RDONLY : VMM_BLOCK_DEVICE_RW;
    vblk->block_device->start_lba  = 0;
    vblk->block_device->num_blocks = vblk->num_blocks;
    vblk->block_device->block_size = vblk->block_size;

    /* Setup request queue for block device instance */
    vblk->brq                      = vmm_block_request_queue_create(vblk->block_device->name, vblk->max_reqs, TRUE, &virtio_host_block_rq_ops, vblk);

    if (!vblk->brq) {
        vmm_lerror(vdev->dev.name, "failed to create block device request queue\n");
        goto fail_free_bdev;
    }

    vblk->block_device->rq = vmm_block_request_queue_to_rq(vblk->brq);

    /* Save VirtIO host block pointer in VirtIO device */
    vblk->vdev->private    = vblk;

    /* Make VirtIO device ready */
    virtio_host_device_ready(vblk->vdev);

    /* Register block device instance */
    rc = vmm_block_device_register(vblk->block_device);

    if (rc) {
        vmm_lerror(vdev->dev.name, "failed to register block device\n");
        goto fail_free_brq;
    }

    /* Read serial number */
    virtio_host_block_read_serial(vblk);
    DPRINTF(vblk, "max_reqs=%d serial=%s\n", vblk->max_reqs, vblk->serial);

    /* Announce presence of VirtIO host block device */
    vmm_linfo(vdev->dev.name, "block_device=%s num_blocks=%" PRIu64 " block_size=%d\n", vblk->block_device->name, vblk->num_blocks, vblk->block_size);

    return VMM_OK;

fail_free_brq:
    vmm_block_request_queue_destroy(vblk->brq);
fail_free_bdev:
    vmm_block_device_free(vblk->block_device);
fail_free_pool:
    virtio_host_block_cleanup_pool(vblk);
fail_free_vqs:
    virtio_host_block_cleanup_vqs(vblk);
fail_free_index:
    ida_simple_remove(&vd_index_ida, vblk->index);
fail_free_vblk:
    vmm_free(vblk);
    return rc;
}

/**
 * @brief VirtIO 块设备驱动移除
 *
 * @details 复位 VirtIO 设备，依次注销块设备、销毁块请求队列、释放块设备、
 *          清理请求池与虚拟队列、归还设备编号并释放实例，最后清空
 *          vdev->private。
 *
 * @param[in] vdev VirtIO 设备
 */

static void virtio_host_block_remove(struct virtio_host_device *vdev)
{
    struct virtio_host_block *vblk = vdev->private;

    virtio_host_device_reset(vblk->vdev);
    vmm_block_device_unregister(vblk->block_device);
    vmm_block_request_queue_destroy(vblk->brq);
    vmm_block_device_free(vblk->block_device);
    virtio_host_block_cleanup_pool(vblk);
    virtio_host_block_cleanup_vqs(vblk);
    ida_simple_remove(&vd_index_ida, vblk->index);
    vmm_free(vblk);
    vdev->private = NULL;
}

static struct virtio_host_device_id virtio_host_block_devid_table[] = {
    {VMM_VIRTIO_ID_BLOCK, VMM_VIRTIO_ID_ANY},
    {0},
};

static uint32_t features_legacy[] = {
    VMM_VIRTIO_BLK_F_SEG_MAX, VMM_VIRTIO_BLK_F_SIZE_MAX, VMM_VIRTIO_BLK_F_GEOMETRY,
    VMM_VIRTIO_BLK_F_RO,      VMM_VIRTIO_BLK_F_BLK_SIZE, VMM_VIRTIO_BLK_F_FLUSH,
};
static uint32_t features[] = {
    VMM_VIRTIO_BLK_F_SEG_MAX, VMM_VIRTIO_BLK_F_SIZE_MAX, VMM_VIRTIO_BLK_F_GEOMETRY,
    VMM_VIRTIO_BLK_F_RO,      VMM_VIRTIO_BLK_F_BLK_SIZE, VMM_VIRTIO_BLK_F_FLUSH,
};

static struct virtio_host_driver virtio_host_block_driver = {
    .name                      = "virtio_host_block",
    .id_table                  = virtio_host_block_devid_table,
    .feature_table             = features,
    .feature_table_size        = array_size(features),
    .feature_table_legacy      = features_legacy,
    .feature_table_size_legacy = array_size(features_legacy),
    .probe                     = virtio_host_block_probe,
    .remove                    = virtio_host_block_remove,
};

/**
 * @brief VirtIO 块设备驱动模块初始化
 *
 * @details 向 VirtIO 宿主框架注册 virtio_host_block_driver，声明支持的设备
 *          ID 与特性集合（段数、最大段大小、几何、只读、块大小、刷新）。
 *
 * @return VMM_OK 表示注册成功；否则为 VirtIO 框架返回的错误码
 */

static int __init virtio_host_block_init(void)
{
    return virtio_host_register_driver(&virtio_host_block_driver);
}

/**
 * @brief VirtIO 块设备驱动模块卸载
 *
 * @details 从 VirtIO 宿主框架注销 virtio_host_block_driver。
 */

static void __exit virtio_host_block_exit(void)
{
    virtio_host_unregister_driver(&virtio_host_block_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
