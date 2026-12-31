/**
 * Copyright (c) 2016 Chaitanya Dhere.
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
 * @file spi_device.c
 * @author Chaitanya Dhere (chaitanyadhere1@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic SPI_DEV driver source
 *
 * The source has been largely adapted from Linux
 * include/linux/spi/spi_device.h
 *
 * The original code is licensed under the GPL.
 *
 * Copyright (C) 2006 SWAPP
 *  Andrea Paterniani <a.paterniani@swapp-eng.it>
 */

#include <drv/spi/spi_device.h>
#include <libs/list.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_mutex.h>
#include <vmm_stdio.h>

#include <linux/spi/spi.h>

#define MODULE_DESC      "SPI_DEV driver"
#define MODULE_AUTHOR    "Chaitanya Dhere"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SPI_DEVICE_IPRIORITY)
#define MODULE_INIT      spi_device_init
#define MODULE_EXIT      spi_device_exit

static LIST_HEAD(device_list);
static DEFINE_MUTEX(device_list_lock);

#define SPI_MODE_MASK                                                                                                                                \
    (SPI_CPHA | SPI_CPOL | SPI_CS_HIGH | SPI_LSB_FIRST | SPI_3WIRE | SPI_LOOP | SPI_NO_CS | SPI_READY | SPI_TX_DUAL | SPI_TX_QUAD | SPI_RX_DUAL |    \
     SPI_RX_QUAD)

/**
 * @brief 统计已注册的通用 SPI 设备数量
 *
 * @details 遍历全局 device_list 计数。
 *
 * @return 已注册的 spi_device 个数
 *
 * @note 遍历 device_list 时未持有 device_list_lock，与 probe/remove 并发时
 *       可能读到不一致的结果。
 */

int spi_device_count(void)
{
    int                num = 0;
    struct spi_device *spi_device;

    list_for_each_entry(spi_device, &device_list, device_entry) num++;

    return num;
}

VMM_ERR_XPORT_SYMBOL(spi_device_count);

/**
 * @brief 按序号获取已注册的通用 SPI 设备
 *
 * @details 按 device_list 的链表顺序计数，返回第 id 个（从 0 开始）元素。
 *
 * @param[in] id 设备序号，从 0 开始
 *
 * @return 找到返回设备指针；id 越界返回 NULL
 *
 * @note 遍历 device_list 时未持有 device_list_lock，与 probe/remove 并发时
 *       存在竞态。
 */

struct spi_device *spi_device_get(int id)
{
    int                num = 0;
    struct spi_device *spi_device, *ptr = NULL;

    list_for_each_entry(spi_device, &device_list, device_entry)
    {
        if (id == num) {
            ptr = spi_device;
            break;
        }

        num++;
    }

    return ptr;
}

VMM_ERR_XPORT_SYMBOL(spi_device_get);

/**
 * @brief 获取通用 SPI 设备对应的设备名
 *
 * @details 直接返回底层 spi 控制器设备的名字，不做字符串拷贝。
 *
 * @param[in] spi_device 设备指针
 *
 * @return 设备名指针（生命周期由设备模型保证）；spi_device 为空返回 NULL
 */

const char *spi_device_name(struct spi_device *spi_device)
{
    if (!spi_device) {
        return NULL;
    }

    return dev_name(&spi_device->spi->dev);
}

VMM_ERR_XPORT_SYMBOL(spi_device_name);

/**
 * @brief spi_message 完成回调，用于唤醒同步等待者
 *
 * @details 把 arg 视为 vmm_completion_t 指针并完成之，供 spi_device_sync
 *          在阻塞等待传输结束时使用。
 *
 * @param[in] arg 指向等待用的完成量
 */

static void spi_device_complete(void *arg)
{
    vmm_completion_complete(arg);
}

/**
 * @brief 同步提交一条 SPI 消息并等待其完成
 *
 * @details 实现要点：
 *          1. 初始化局部完成量 done，并挂到 msg->complete / msg->context；
 *          2. 在 spi_lock 保护下检查 spi 是否为空（VMM_ERR_NOTAVAIL）以及
 *             设备是否正忙（VMM_ERR_BUSY），否则置 busy 后调用 spi_async；
 *          3. 提交成功则阻塞等待完成量，之后清 busy，返回 msg->status；
 *             若状态为 0 则改为返回实际传输长度 actual_length。
 *
 * @param[in,out] spi_device 要传输的设备，busy 标志在传输期间被置位
 * @param[in,out] msg 待提交的消息，其 complete/context 会被覆盖
 *
 * @return 成功时返回实际传输字节数；失败返回负错误码或 msg->status
 */

static ssize_t spi_device_sync(struct spi_device *spi_device, struct spi_message *msg)
{
    int              status;
    uint64_t         flags;
    vmm_completion_t done;

    INIT_COMPLETION(&done);
    msg->complete = spi_device_complete;
    msg->context  = &done;

    vmm_spin_lock_irq_save(&spi_device->spi_lock, flags);

    if (spi_device->spi == NULL) {
        status = VMM_ERR_NOTAVAIL;
    } else if (spi_device->busy) {
        status = VMM_ERR_BUSY;
    } else {
        spi_device->busy = 1;
        status           = spi_async(spi_device->spi, msg);
    }

    vmm_spin_unlock_irq_restore(&spi_device->spi_lock, flags);

    if (status == 0) {
        vmm_completion_wait(&done);
        vmm_spin_lock_irq_save(&spi_device->spi_lock, flags);
        spi_device->busy = 0;
        vmm_spin_unlock_irq_restore(&spi_device->spi_lock, flags);
        status = msg->status;

        if (status == 0) {
            status = msg->actual_length;
        }
    }

    return status;
}

/**
 * @brief 以单条 spi_transfer 完成一次收发
 *
 * @details 根据 xdata->mode 配置底层 spi 设备的模式、位宽与时钟：
 *          mode 为 -1 时使用默认配置（模式 0、8 位、500000 Hz），
 *          否则按 0..3 选择 SPI_MODE_0..3，位宽与频率取自 xdata，
 *          随后清除 SPI_MODE_MASK 之外的保留位。配置完成后调用 spi_setup，
 *          再构造单 transfer 的 spi_message 交给 spi_device_sync 同步执行。
 *
 * @param[in,out] spi_device 目标设备
 * @param[in] xdata 传输描述（发送/接收缓冲区、长度、模式、位宽、频率）
 *
 * @return 成功返回实际传输字节数；参数非法或 spi_setup 失败返回
 *         VMM_ERR_INVALID；底层忙返回 VMM_ERR_BUSY；其他传输错误返回
 *         VMM_ERR_IO
 *
 * @note mode 为 -1 的分支里先写入 mode 再用 SPI_MODE_MASK 取反相与，
 *       实际效果是把模式位全部清零，前一次赋值被覆盖。
 */

int spi_device_xfer(struct spi_device *spi_device, struct spi_device_xfer_data *xdata)
{
    int                 mask, ret = 0;
    struct spi_transfer t = {
        .tx_buf = xdata->tx_buf,
        .rx_buf = xdata->rx_buf,
        .len    = xdata->len,
    };
    struct spi_message m;

    if (!spi_device || !xdata) {
        return VMM_ERR_INVALID;
    }

    if (xdata->mode == -1) {
        spi_device->spi->mode          = SPI_MODE_0;
        spi_device->spi->bits_per_word = 8;
        spi_device->spi->max_speed_hz  = 500000;
        mask                           = spi_device->spi->mode & ~SPI_MODE_MASK;
        spi_device->spi->mode          = (uint16_t)mask;
    } else {
        switch (xdata->mode) {
            case 0:
                spi_device->spi->mode = SPI_MODE_0;
                break;

            case 1:
                spi_device->spi->mode = SPI_MODE_1;
                break;

            case 2:
                spi_device->spi->mode = SPI_MODE_2;
                break;

            case 3:
                spi_device->spi->mode = SPI_MODE_3;
                break;
            default:
                break;
        };

        spi_device->spi->bits_per_word = xdata->bits_per_word;

        spi_device->spi->max_speed_hz  = xdata->out_frequency;

        mask                           = spi_device->spi->mode & ~SPI_MODE_MASK;

        spi_device->spi->mode          = (uint16_t)mask;
    }

    ret = spi_setup(spi_device->spi);

    if (ret < 0) {
        vmm_lerror("SPI_DEV", "Setting up SPI failed\n");
        return VMM_ERR_INVALID;
    }

    spi_message_init(&m);
    spi_message_add_tail(&t, &m);

    ret = spi_device_sync(spi_device, &m);

    if (ret < 0) {
        vmm_lerror("SPI_DEV", "Submitting data to SPI failed\n");

        if (ret == VMM_ERR_BUSY) {
            return ret;
        }

        spi_device->busy = 0; /* This is required since in case of a failure other then VMM_ERR_BUSY, the busy bit is not set to 0 causing erronous
                             conditions in subsequent operations */
        return VMM_ERR_IO;
    }

    return ret;
}

EXPORT_SYMBOL(spi_device_xfer);

/**
 * @brief SPI 驱动 probe 回调：创建通用 SPI 设备节点
 *
 * @details 分配 struct spi_device，记录底层 spi、初始化自旋锁与链表节点，
 *          在 device_list_lock 保护下挂入 device_list，并通过
 *          spi_set_drvdata 与底层 spi 设备互相绑定。
 *
 * @param[in] spi 底层 SPI 设备
 *
 * @return 成功返回 0；内存不足返回 VMM_ERR_NOMEM
 */

static int spi_device_probe(struct spi_device *spi)
{
    struct spi_device *spi_device;

    spi_device = vmm_zalloc(sizeof(*spi_device));

    if (!spi_device) {
        return VMM_ERR_NOMEM;
    }

    spi_device->spi = spi;
    spin_lock_init(&spi_device->spi_lock);
    spi_device->busy = 0;
    INIT_LIST_HEAD(&spi_device->device_entry);

    vmm_mutex_lock(&device_list_lock);
    list_add_tail(&spi_device->device_entry, &device_list);
    vmm_mutex_unlock(&device_list_lock);

    spi_set_drvdata(spi, spi_device);

    return 0;
}

/**
 * @brief SPI 驱动 remove 回调：销毁通用 SPI 设备节点
 *
 * @details 先把 spi 指针置空，再在 device_list_lock 保护下从 device_list
 *          摘除并释放设备结构。
 *
 * @param[in] spi 底层 SPI 设备
 *
 * @return 恒为 0
 */

static int spi_device_remove(struct spi_device *spi)
{
    struct spi_device *spi_device = spi_get_drvdata(spi);

    spi_device->spi               = NULL;

    vmm_mutex_lock(&device_list_lock);
    list_del(&spi_device->device_entry);
    vmm_mutex_unlock(&device_list_lock);

    vmm_free(spi_device);

    return 0;
}

static const struct of_device_id spi_device_match[] = {
    {
     .compatible = "spi_device",
     },
    {}
};

static struct spi_driver spi_device_spi_driver = {
    .driver =
        {
                 .match_table = spi_device_match,
                 },
    .probe  = spi_device_probe,
    .remove = spi_device_remove,
};

/**
 * @brief 模块初始化：注册通用 SPI 设备驱动
 *
 * @details 以 of_device_id 匹配表 "spi_device" 注册 spi_driver。
 *
 * @return 注册结果，0 表示成功，负值表示失败
 */

static int __init spi_device_init(void)
{
    return spi_register_driver(&spi_device_spi_driver);
}

/**
 * @brief 模块退出：注销通用 SPI 设备驱动
 *
 * @details 注销 spi_device_init 中注册的 spi_driver。
 */

static void __exit spi_device_exit(void)
{
    spi_unregister_driver(&spi_device_spi_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
