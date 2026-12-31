/**
 * @file drivers/mtd/mtdblock.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * @file mtdblock.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief A very simple version of MTD block device part.
 */

#include <block/vmm_block_device.h>
#include <block/vmm_block_request_queue.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <vmm_stdio.h>
#include "mtdcore.h"

/**
 * @brief 块设备擦除完成回调，空实现
 *
 * @details mtd_erase 在当前实现中同步完成擦除并直接返回结果，因此这里无需
 *          做任何唤醒或状态记录。
 *
 * @param[in] info 擦除请求描述，未使用
 */

static void mtd_block_device_erase_callback(struct erase_info *info)
{
    /* Nothing to do here. */
}

/**
 * @brief 对指定偏移先擦除再写入一个请求的数据
 *
 * @details 以 off 为起始、len 为长度构造 erase_info 并调用 mtd_erase；随后从
 *          r->data 调用 mtd_write 写入同样长度。擦除或写入失败、或实际写入
 *          字节数不足 len 时均返回 VMM_ERR_IO。
 *
 * @param[in] r 块设备请求，其 data 为待写入缓冲区，block_device 仅用于打印日志
 * @param[in] off MTD 内的字节偏移，应为擦除块对齐
 * @param[in] len 要擦除并写入的字节数
 * @param[in] mtd 目标 MTD 设备
 *
 * @return VMM_OK 表示擦除并写满 len 字节；VMM_ERR_IO 表示擦除失败、写入失败
 *         或写入长度不足
 */

static int mtd_block_device_erase_write(vmm_request_t *r, physical_addr_t off, physical_size_t len, struct mtd_info *mtd)
{
    struct erase_info info;
    uint32_t          retlen = 0;

    info.mtd                 = mtd;
    info.addr                = off;
    info.len                 = len;
    info.callback            = mtd_block_device_erase_callback;

    if (mtd_erase(mtd, &info)) {
        dev_err(&r->block_device->dev, "Erasing at 0x%08X failed\n", off);
        return VMM_ERR_IO;
    }

    if (mtd_write(mtd, off, len, &retlen, r->data)) {
        dev_err(&r->block_device->dev, "Writing at 0x%08X failed\n", off);
        return VMM_ERR_IO;
    }

    if (retlen < len) {
        dev_warn(
            &r->block_device->dev,
            "Only 0x%X/0x%X bytes have been "
            "written at 0x%08X\n",
            retlen, len, off);
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 处理块设备读请求，从 MTD 读取数据到请求缓冲区
 *
 * @details 以 erase_size_shift 把请求的起始 LBA 与块数换算成字节偏移和长度，
 *          调用 mtd_read 读入 r->data；仅根据实际读取长度 retlen 是否达到
 *          请求长度判断成败。
 *
 * @param[in] brq 请求所属队列，未使用
 * @param[in,out] r 读请求，data 为接收缓冲区
 * @param[in] private 指向对应 struct mtd_info
 *
 * @return VMM_OK 表示读满请求长度；VMM_ERR_IO 表示实际读取长度不足
 */

int mtd_block_device_read(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    struct mtd_info *mtd    = private;
    uint32_t         retlen = 0;

    physical_addr_t off     = r->lba << mtd->erase_size_shift;
    physical_size_t len     = r->bcnt << mtd->erase_size_shift;

    mtd_read(mtd, off, len, &retlen, r->data);

    if (retlen < len) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 处理块设备写请求，跳过坏块后擦除并写入
 *
 * @details 把请求的 LBA 与块数换算为字节偏移和长度，若起始块为坏块则不断后移
 *          一个 erase_size 并打印提示，直到遇到好块，再交给
 *          mtd_block_device_erase_write 完成擦写。
 *
 * @param[in] brq 请求所属队列，未使用
 * @param[in] r 写请求，data 为待写入数据
 * @param[in] private 指向对应 struct mtd_info
 *
 * @return VMM_OK 表示成功；VMM_ERR_IO 表示擦除或写入失败
 *
 * @note 属代码现状，本批仅登记不改：坏块跳过循环没有设备末尾边界检查，
 *       末尾连续坏块时 off 会越过设备范围。
 */

int mtd_block_device_write(vmm_block_request_queue_t *brq, vmm_request_t *r, void *private)
{
    struct mtd_info *mtd = private;
    physical_addr_t  off = r->lba << mtd->erase_size_shift;
    physical_size_t  len = r->bcnt << mtd->erase_size_shift;

    while (mtd_block_isbad(mtd, off)) {
        vmm_printf("%s: block at 0x%X is bad, skipping...\n", __func__, off);
        off += mtd->erase_size;
    }

    return mtd_block_device_erase_write(r, off, len, mtd);
}

/**
 * @brief 刷新块设备写缓存，空实现
 *
 * @details MTD 写入是直接下发到下层驱动的，没有可延迟回写的缓存，因此无需
 *          任何操作。
 *
 * @param[in] brq 请求所属队列，未使用
 * @param[in] private 指向对应 struct mtd_info，未使用
 */

void mtd_block_device_flush(vmm_block_request_queue_t *brq, void *private)
{
    /* Nothing to do here. */
}

static vmm_block_request_queue_ops_t mtd_block_device_rq_ops = {
    .read = mtd_block_device_read, .write = mtd_block_device_write, .flush = mtd_block_device_flush};

/**
 * @brief 为新增的 MTD 设备创建并注册对应的块设备
 *
 * @details 分配 vmm_block_device_t，用 mtd->name 作设备名，块大小取
 *          mtd->erase_size、块数取 size 除以 erase_size，并标记为可读写；
 *          随后创建深度 128 的非阻塞请求队列并挂到块设备上，最后注册。
 *          任一步失败都会释放已申请的资源（注册失败时还会打印错误）。
 *
 * @param[in] mtd 新加入的 MTD 设备
 *
 * @note 设备描述固定为 "MTD m25p80 NOR flash block device"，不随实际芯片变化。
 */

void mtdblock_add(struct mtd_info *mtd)
{
    int                        err          = 0;
    vmm_block_device_t        *block_device = NULL;
    vmm_block_request_queue_t *brq          = NULL;

    if (NULL == (block_device = vmm_block_device_alloc())) {
        dev_err(&mtd->dev, "Failed to allocate MTD block device\n");
        return;
    }

    /* Setup block device instance */
    strncpy(block_device->name, mtd->name, sizeof(block_device->name));
    strncpy(block_device->desc, "MTD m25p80 NOR flash block device", VMM_FIELD_DESC_SIZE);
    block_device->dev.private = mtd;
    block_device->flags       = VMM_BLOCK_DEVICE_RW;
    block_device->start_lba   = 0;
    block_device->num_blocks  = mtd->size >> mtd->erase_size_shift;
    block_device->block_size  = mtd->erase_size;

    /* Setup request queue for block device instance */
    brq                       = vmm_block_request_queue_create(mtd->name, 128, FALSE, &mtd_block_device_rq_ops, mtd);

    if (!brq) {
        vmm_block_device_free(block_device);
        return;
    }

    block_device->rq = vmm_block_request_queue_to_rq(brq);

    /* Register block device instance */
    if (VMM_OK != (err = vmm_block_device_register(block_device))) {
        vmm_block_request_queue_destroy(brq);
        vmm_block_device_free(block_device);
        dev_err(&mtd->dev, "Failed to register MTD block device\n");
    }
}

/**
 * @brief 注销并释放 MTD 设备对应的块设备
 *
 * @details 按 mtd->name 查找块设备，找不到直接返回；找到后反查其请求队列，
 *          依次执行注销块设备、销毁请求队列、释放块设备内存。
 *
 * @param[in] mtd 即将移除的 MTD 设备
 */

void mtdblock_remove(struct mtd_info *mtd)
{
    vmm_block_device_t        *block_device = NULL;
    vmm_block_request_queue_t *brq          = NULL;

    if (NULL == (block_device = vmm_block_device_find(mtd->name))) {
        return;
    }

    brq = vmm_block_request_queue_from_rq(block_device->rq);

    vmm_block_device_unregister(block_device);

    if (brq) {
        vmm_block_request_queue_destroy(brq);
    }

    vmm_block_device_free(block_device);
}

static struct mtd_notifier mtdblock_notify = {
    .add    = mtdblock_add,
    .remove = mtdblock_remove,
};

/**
 * @brief MTD 块设备模块初始化
 *
 * @details 注册 mtdblock_notify 通知器；注册时会对已有 MTD 设备立即回调
 *          mtdblock_add 补建块设备。
 *
 * @return 恒为 VMM_OK
 */

int __init init_mtdblock(void)
{
    register_mtd_user(&mtdblock_notify);

    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











void __exit cleanup_mtdblock(void)
{
    unregister_mtd_user(&mtdblock_notify);
}

VMM_DECLARE_MODULE("MTD Core", "Jimmy Durand Wesolowski", "GPL", MTD_IPRIORITY + 1, init_mtdblock, cleanup_mtdblock);
