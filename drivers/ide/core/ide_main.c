/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file ide_main.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief IDE device driver main source.
 */

#include <drv/ide/ide_core.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_timer.h>

#define MODULE_NAME      ide_core
#define MODULE_DESC      "IDE Framework"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY IDE_CORE_IPRIORITY
#define MODULE_INIT      ide_core_init
#define MODULE_EXIT      ide_core_exit

/*
 * Protected list of ide hosts.
 */
static DEFINE_MUTEX(ide_drive_list_mutex);
static LIST_HEAD(ide_drive_list);
static uint32_t ide_drive_count;

static char *drive_names[MAX_IDE_CHANNELS][MAX_IDE_DRIVES_PER_CHAN] = {
    {
     "hda0", "hda1",
     },
    {
     "hda2",      "hda3",
     }
};

static int ide_make_request(vmm_request_queue_t *rq, vmm_request_t *r);
static int ide_abort_request(vmm_request_queue_t *rq, vmm_request_t *r);

/**
 * @brief 为一个 IDE 驱动器建立块设备实例
 *
 * @details 若驱动器已有块设备则直接成功；否则分配块设备，用通道号与主从号
 *          从 drive_names 取设备名，以驱动器型号作为描述，填写父设备、读写
 *          标志、起始逻辑块号、块大小与块数；再分配请求队列并以 U32_MAX 深度、
 *          ide_make_request/ide_abort_request 回调初始化，最后注册块设备。
 *          失败路径按已完成的步骤释放请求队列与块设备。
 *
 * @param[in] drive 待注册的 IDE 驱动器
 *
 * @return VMM_OK 表示成功（含已初始化的情况）；VMM_ERR_FAIL 表示参数为空；
 *         VMM_ERR_NOMEM 表示块设备分配失败；其他为请求队列分配或块设备注册
 *         的错误码
 */

static int __init_ide_drive(struct ide_drive *drive)
{
    int                 rc = VMM_OK;
    vmm_block_device_t *block_device;
    uint8_t             chan, did;

    if (!drive) {
        return VMM_ERR_FAIL;
    }

    if (drive->block_device) {
        return VMM_OK;
    }

    /* Allocate new block device instance */
    drive->block_device = vmm_block_device_alloc();

    if (!drive->block_device) {
        rc = VMM_ERR_NOMEM;
        goto detect_freecard_fail;
    }

    block_device = drive->block_device;

    chan         = drive->channel->id;
    did          = drive->drive;

    /* Setup block device instance */
    vmm_snprintf(block_device->name, sizeof(block_device->name), "%s", drive_names[chan][did]);
    vmm_snprintf(block_device->desc, sizeof(block_device->desc), "%s", drive->model);

    block_device->dev.parent = drive->dev;
    block_device->flags      = VMM_BLOCK_DEVICE_RW;
    block_device->start_lba  = 0;
    block_device->block_size = drive->block_size;
    block_device->num_blocks = drive->size;

    /* Setup request queue for block device instance */
    block_device->rq         = vmm_zalloc(sizeof(vmm_request_queue_t));

    if (!block_device->rq) {
        goto detect_freebdev_fail;
    }

    INIT_REQUEST_QUEUE(block_device->rq, U32_MAX, NULL, ide_make_request, ide_abort_request, NULL, drive);

    rc = vmm_block_device_register(drive->block_device);

    if (rc) {
        goto detect_freerq_fail;
    }

    rc = VMM_OK;
    goto detect_done;

detect_freerq_fail:
    vmm_free(drive->block_device->rq);
detect_freebdev_fail:
    vmm_block_device_free(drive->block_device);
detect_freecard_fail:
detect_done:
    return rc;
}

/**
 * @brief 通过驱动器的 IO 操作写块数据
 *
 * @details 直接转调 drive->io_ops.block_write()，本身不做缓存或重试。
 *
 * @param[in] drive IDE 驱动器
 * @param[in] start 起始逻辑块号
 * @param[in] blkcnt 要写入的块数
 * @param[in] src 源数据缓冲区
 *
 * @return 实际写入的块数
 */

static uint32_t __ide_bwrite(struct ide_drive *drive, uint64_t start, uint32_t blkcnt, const void *src)
{
    return drive->io_ops.block_write(drive, start, blkcnt, src);
}

/**
 * @brief 通过驱动器的 IO 操作读块数据
 *
 * @details 直接转调 drive->io_ops.block_read()，本身不做缓存或重试。
 *
 * @param[in] drive IDE 驱动器
 * @param[in] start 起始逻辑块号
 * @param[in] blkcnt 要读取的块数
 * @param[in] dst 目标数据缓冲区
 *
 * @return 实际读取的块数
 */

static uint32_t __ide_bread(struct ide_drive *drive, uint64_t start, uint32_t blkcnt, void *dst)
{
    return drive->io_ops.block_read(drive, start, blkcnt, dst);
}

/**
 * @brief 处理一个 IDE 块请求
 *
 * @details 按请求类型调用读或写：实际完成的块数等于请求块数时标记请求完成，
 *          否则标记失败并返回 VMM_ERR_IO；其他类型一律标记失败。请求指针为
 *          空直接返回失败，驱动器或队列为空时先让请求失败再返回。
 *
 * @param[in] drive 目标 IDE 驱动器
 * @param[in] rq 请求所属队列（仅用于空指针检查）
 * @param[in] r 待处理的块请求
 *
 * @return VMM_OK 表示请求已完成；VMM_ERR_IO 表示读写的块数不足；
 *         VMM_ERR_FAIL 表示参数非法或请求类型不支持
 */

static int __ide_block_device_request(struct ide_drive *drive, vmm_request_queue_t *rq, vmm_request_t *r)
{
    int      rc;
    uint32_t cnt;

    if (!r) {
        return VMM_ERR_FAIL;
    }

    if (!drive || !rq) {
        vmm_block_device_fail_request(r);
        return VMM_ERR_FAIL;
    }

    switch (r->type) {
        case VMM_REQUEST_READ:
            cnt = __ide_bread(drive, r->lba, r->bcnt, r->data);

            if (cnt == r->bcnt) {
                vmm_block_device_complete_request(r);
                rc = VMM_OK;
            } else {
                vmm_block_device_fail_request(r);
                rc = VMM_ERR_IO;
            }

            break;

        case VMM_REQUEST_WRITE:
            cnt = __ide_bwrite(drive, r->lba, r->bcnt, r->data);

            if (cnt == r->bcnt) {
                vmm_block_device_complete_request(r);
                rc = VMM_OK;
            } else {
                vmm_block_device_fail_request(r);
                rc = VMM_ERR_IO;
            }

            break;

        default:
            vmm_block_device_fail_request(r);
            rc = VMM_ERR_FAIL;
            break;
    };

    return rc;
}

/**
 * @brief IDE 驱动器的请求处理线程
 *
 * @details 无限循环：等待 io_avail 完成量被触发，在自旋锁保护下从 io_list
 *          弹出一个请求项（链表为空则继续等待），取锁释放后持有驱动器互斥锁
 *          调用 __ide_block_device_request() 执行，最后释放请求项。线程没有
 *          退出条件，只有等待完成量失败时才返回错误。
 *
 * @param[in] tdata 线程创建时传入的 struct ide_drive 指针
 *
 * @return 正常情况不会返回；等待完成量失败时返回 VMM_ERR_FAIL
 */

static int ide_io_thread(void *tdata)
{
    irq_flags_t          f;
    double_list_t       *l;
    struct ide_drive_io *io;
    struct ide_drive    *drive = (struct ide_drive *)tdata;

    for (;;) {
        if (vmm_completion_wait(&drive->io_avail) != VMM_OK) {
            vmm_printf("Failed to wait on completion.\n");
            return VMM_ERR_FAIL;
        }

        vmm_spin_lock_irq_save(&drive->io_list_lock, f);

        if (list_empty(&drive->io_list)) {
            vmm_spin_unlock_irq_restore(&drive->io_list_lock, f);
            continue;
        }

        l = list_pop(&drive->io_list);
        vmm_spin_unlock_irq_restore(&drive->io_list_lock, f);

        io = list_entry(l, struct ide_drive_io, head);

        vmm_mutex_lock(&drive->lock);
        __ide_block_device_request(drive, io->rq, io->r);
        vmm_mutex_unlock(&drive->lock);

        vmm_free(io);
    }

    return VMM_OK;
}

/**
 * @brief 块层提交请求的回调
 *
 * @details 校验请求与队列，从队列的 private 字段取出 IDE 驱动器；为请求分配
 *          一个 ide_drive_io 包装项，记录队列与请求指针后挂到驱动器的 io_list
 *          尾部，并触发 io_avail 完成量唤醒处理线程。
 *
 * @param[in] rq 请求队列，private 必须指向 struct ide_drive
 * @param[in] r 待处理的块请求
 *
 * @return VMM_OK 表示请求已入队；VMM_ERR_FAIL 表示参数非法；
 *         VMM_ERR_NOMEM 表示包装项分配失败
 */

static int ide_make_request(vmm_request_queue_t *rq, vmm_request_t *r)
{
    irq_flags_t          f;
    struct ide_drive_io *io;
    struct ide_drive    *drive;

    if (!r || !rq || !rq->private) {
        return VMM_ERR_FAIL;
    }

    drive = rq->private;

    io    = vmm_zalloc(sizeof(struct ide_drive_io));

    if (!io) {
        return VMM_ERR_NOMEM;
    }

    INIT_LIST_HEAD(&io->head);
    io->rq = rq;
    io->r  = r;

    vmm_spin_lock_irq_save(&drive->io_list_lock, f);
    list_add_tail(&io->head, &drive->io_list);
    vmm_spin_unlock_irq_restore(&drive->io_list_lock, f);

    vmm_completion_complete(&drive->io_avail);

    return VMM_OK;
}

/**
 * @brief 块层撤销请求的回调
 *
 * @details 在自旋锁保护下遍历驱动器的 io_list，找到同时匹配请求与队列的包装
 *          项后摘链并释放；未找到时只解锁返回，调用方无法从返回值区分。
 *
 * @param[in] rq 请求队列，private 指向 struct ide_drive
 * @param[in] r 待撤销的块请求
 *
 * @return 恒为 VMM_OK；仅参数为空时返回 VMM_ERR_FAIL
 */

static int ide_abort_request(vmm_request_queue_t *rq, vmm_request_t *r)
{
    bool                 found;
    irq_flags_t          f;
    double_list_t       *l;
    struct ide_drive_io *io;
    struct ide_drive    *drive;

    if (!r || !rq || !rq->private) {
        return VMM_ERR_FAIL;
    }

    drive = rq->private;

    vmm_spin_lock_irq_save(&drive->io_list_lock, f);

    found = FALSE;
    list_for_each(l, &drive->io_list)
    {
        io = list_entry(l, struct ide_drive_io, head);

        if (io->r == r && io->rq == rq) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        list_del(&io->head);
        vmm_free(io);
    }

    vmm_spin_unlock_irq_restore(&drive->io_list_lock, f);

    return VMM_OK;
}

/**
 * @brief ATA 通道中断处理
 *
 * @details 触发驱动器的 dev_intr 完成量，唤醒正在等待命令完成的轮询逻辑。
 *
 * @param[in] irq_no 中断号（实现中未使用）
 * @param[in] dev 注册中断时传入的 struct ide_drive 指针
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t handle_ata_interrupt(int irq_no, void *dev)
{
    struct ide_drive *drive = (struct ide_drive *)dev;

    vmm_completion_complete(&drive->dev_intr);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 把探测到的 IDE 驱动器接入块层
 *
 * @details 在全局互斥锁保护下初始化驱动器的链表、自旋锁、完成量与互斥锁，
 *          建立块设备（__init_ide_drive），创建名为 hdaN 的 IO 线程，按通道
 *          选择主/从 ATA 中断号注册中断处理函数，递增驱动器计数并挂入全局
 *          链表，解锁后启动 IO 线程。
 *
 * @param[in] drive 已由控制器探测填充的驱动器
 *
 * @return VMM_OK 表示接入成功；VMM_ERR_FAIL 表示参数非法、驱动器已接入、
 *         块设备建立失败或线程创建失败
 *
 * @note 中断注册的返回值未检查，且同一通道上的主、从两个驱动器都会对同一条
 *       IRQ 调用 vmm_host_irq_register()，后注册者可能失败而被忽略；属代码
 *       现状，本批仅登记不改。
 */

int ide_add_drive(struct ide_drive *drive)
{
    char name[32];

    if (!drive || drive->io_thread) {
        return VMM_ERR_FAIL;
    }

    vmm_mutex_lock(&ide_drive_list_mutex);

    drive->io_thread = NULL;
    INIT_LIST_HEAD(&drive->link);
    INIT_LIST_HEAD(&drive->io_list);
    INIT_SPIN_LOCK(&drive->io_list_lock);
    INIT_COMPLETION(&drive->io_avail);
    INIT_COMPLETION(&drive->dev_intr);
    INIT_MUTEX(&drive->lock);

    if (__init_ide_drive(drive) != VMM_OK) {
        vmm_mutex_unlock(&ide_drive_list_mutex);
        vmm_printf("%s: IDE Block layer int failed\n", __func__);
        return VMM_ERR_FAIL;
    }

    vmm_snprintf(name, 32, "%s", drive_names[drive->channel->id][drive->drive]);
    drive->io_thread = vmm_threads_create(name, ide_io_thread, drive, VMM_THREAD_DEF_PRIORITY, VMM_THREAD_DEF_TIME_SLICE);

    if (!drive->io_thread) {
        vmm_mutex_unlock(&ide_drive_list_mutex);
        return VMM_ERR_FAIL;
    }

    if (drive->channel->id) {
        vmm_host_irq_register(SECONDARY_ATA_CHANNEL_IRQ, "ATA-15", handle_ata_interrupt, drive);
    } else {
        vmm_host_irq_register(PRIMARY_ATA_CHANNEL_IRQ, "ATA-14", handle_ata_interrupt, drive);
    }

    ide_drive_count++;
    list_add_tail(&drive->link, &ide_drive_list);

    vmm_mutex_unlock(&ide_drive_list_mutex);

    vmm_threads_start(drive->io_thread);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(ide_add_drive);

/**
 * @brief IDE 框架模块初始化
 *
 * @details 空实现：框架在 IDE 控制器注册驱动器时才开始工作，初始化阶段不做
 *          任何事。
 *
 * @return 恒为 VMM_OK
 */

static int __init ide_core_init(void)
{
    /* Nothing to be done until ATA core registers a drive */
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit ide_core_exit(void)
{
    /* Nothing to be done. */
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
