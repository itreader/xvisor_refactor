/**
 * Copyright (c) 2015 Anup Patel.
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
 * @file serial.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Serial port framework impelementation.
 */

#include <drv/serial.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "Serial Port Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY)
#define MODULE_INIT      serial_init
#define MODULE_EXIT      serial_exit

static LIST_HEAD(serial_list);
static DEFINE_SPINLOCK(serial_list_lock);

/**
 * @brief 字符设备读回调：从串口接收 FIFO 取出数据
 *
 * @details 当 sleep 为 TRUE 时按字节阻塞读取，FIFO 为空则等待 rx_avail
 *          完成量，直到读满 len 字节；sleep 为 FALSE 时非阻塞读取，遇到
 *          FIFO 为空立即停止。参数 off 未使用。
 *
 * @param[in] cdev 字符设备，其 private 字段指向 struct serial
 * @param[out] dest 接收缓冲区
 * @param[in] len 期望读取的字节数
 * @param[in] off 偏移量（未使用）
 * @param[in] sleep 是否允许阻塞等待数据
 *
 * @return 实际读出的字节数；参数非法时返回 0
 */

static uint32_t serial_read(vmm_char_device_t *cdev, uint8_t *dest, size_t len, off_t __unused *off, bool sleep)
{
    uint32_t       i;
    struct serial *p;

    if (!(cdev && dest && cdev->private)) {
        return 0;
    }

    p = cdev->private;

    if (sleep) {
        for (i = 0; i < len; i++) {
            while (!fifo_dequeue(p->rx_fifo, &dest[i])) {
                vmm_completion_wait(&p->rx_avail);
            }
        }
    } else {
        for (i = 0; i < len; i++) {
            if (!fifo_dequeue(p->rx_fifo, &dest[i])) {
                break;
            }
        }
    }

    return i;
}

/**
 * @brief 字符设备写回调：通过底层发送函数输出数据
 *
 * @details 持 port 的 tx_lock（关中断的自旋锁）调用 p->tx_func，
 *          以保证多核/中断并发下的发送串行化。参数 off 与 sleep 未使用。
 *
 * @param[in] cdev 字符设备，其 private 字段指向 struct serial
 * @param[in] src 待发送数据缓冲区
 * @param[in] len 待发送字节数
 * @param[in] off 偏移量（未使用）
 * @param[in] sleep 是否允许阻塞（本实现未使用）
 *
 * @return 底层 tx_func 返回的实际发送字节数；参数非法时返回 0
 */

static uint32_t serial_write(vmm_char_device_t *cdev, uint8_t *src, size_t len, off_t __unused *off, bool sleep)
{
    uint32_t       ret;
    irq_flags_t    flags;
    struct serial *p;

    if (!(cdev && src && cdev->private)) {
        return 0;
    }

    p = cdev->private;

    vmm_spin_lock_irq_save_lite(&p->tx_lock, flags);
    ret = p->tx_func(p, src, len);
    vmm_spin_unlock_irq_restore_lite(&p->tx_lock, flags);

    return ret;
}

/**
 * @brief 向串口接收 FIFO 投递收到的数据并唤醒等待者
 *
 * @details 供底层驱动的中断处理程序调用：逐字节把 data 入队到 p->rx_fifo，
 *          随后完成 rx_avail 完成量，唤醒阻塞中的 serial_read。
 *          p、data 为空或 len 为 0 时直接返回。
 *
 * @param[in] p 串口实例
 * @param[in] data 接收到的数据
 * @param[in] len 数据字节数
 */

void serial_rx(struct serial *p, uint8_t *data, uint32_t len)
{
    uint32_t i;

    if (!p || !data || !len) {
        return;
    }

    for (i = 0; i < len; i++) {
        fifo_enqueue(p->rx_fifo, &data[i], FALSE);
    }

    vmm_completion_complete(&p->rx_avail);
}

/**
 * @brief 创建并注册一个串口字符设备
 *
 * @details 实现要点：
 *          1. 校验 dev 与 tx_func 非空，分配 struct serial；
 *          2. 用设备名填充字符设备名，名称过长返回 VMM_ERR_OVERFLOW；
 *          3. 设置 read/write 回调与 private 指针，按 rx_fifo_size 分配
 *             接收 FIFO，初始化 rx_avail 完成量与 tx_lock；
 *          4. 注册字符设备，并把串口挂入全局 serial_list（受
 *             serial_list_lock 保护）。
 *          任一失败步骤都会沿 free_fifo / free_port 标签逆序释放资源。
 *
 * @param[in] dev 串口所属设备，其名字用作字符设备名
 * @param[in] rx_fifo_size 接收 FIFO 深度（字节数）
 * @param[in] tx_func 底层发送函数
 * @param[in] tx_private 传给 tx_func 的私有数据
 *
 * @return 成功返回串口实例指针；失败返回经 VMM_ERR_RR_PTR 包装的错误码指针
 */

struct serial *serial_create(vmm_device_t *dev, uint32_t rx_fifo_size, uint32_t (*tx_func)(struct serial *, uint8_t *, size_t), void *tx_private)
{
    int            rc = VMM_OK;
    struct serial *p;
    irq_flags_t    flags;

    /* Sanity check */
    if (!dev || !tx_func) {
        rc = VMM_ERR_INVALID;
        goto free_nothing;
    }

    /* Alloc Serial Port */
    p = vmm_zalloc(sizeof(struct serial));

    if (!p) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    INIT_LIST_HEAD(&p->head);

    /* Setup character device */
    if (strlcpy(p->cdev.name, dev->name, sizeof(p->cdev.name)) >= sizeof(p->cdev.name)) {
        rc = VMM_ERR_OVERFLOW;
        goto free_port;
    }

    p->cdev.dev.parent = dev;
    p->cdev.ioctl      = NULL;
    p->cdev.read       = serial_read;
    p->cdev.write      = serial_write;
    p->cdev.private    = p;

    /* Alloc Rx FIFO & Rx Availabilty */
    p->rx_fifo         = fifo_alloc(1, rx_fifo_size);

    if (!p->rx_fifo) {
        rc = VMM_ERR_NOMEM;
        goto free_port;
    }

    INIT_COMPLETION(&p->rx_avail);

    /* Initialize Tx */
    INIT_SPIN_LOCK(&p->tx_lock);
    p->tx_func    = tx_func;
    p->tx_private = tx_private;

    /* Register character device */
    if ((rc = vmm_char_device_register(&p->cdev)) != VMM_OK) {
        goto free_fifo;
    }

    /* Add to list of Serial Ports */
    vmm_spin_lock_irq_save(&serial_list_lock, flags);
    list_add_tail(&p->head, &serial_list);
    vmm_spin_unlock_irq_restore(&serial_list_lock, flags);

    return p;

free_fifo:
    fifo_free(p->rx_fifo);
free_port:
    vmm_free(p);
free_nothing:
    return VMM_ERR_RR_PTR(rc);
}

VMM_ERR_XPORT_SYMBOL(serial_create);

/**
 * @brief 销毁串口：注销字符设备并释放全部资源
 *
 * @details 依次从 serial_list 摘除、注销字符设备、释放接收 FIFO 与
 *          struct serial 本身。p 为空时直接返回。
 *
 * @param[in] p 待销毁的串口实例
 */

void serial_destroy(struct serial *p)
{
    irq_flags_t flags;

    /* Sanity check */
    if (!p) {
        return;
    }

    /* Remove from list of RBD instances */
    vmm_spin_lock_irq_save(&serial_list_lock, flags);
    list_del(&p->head);
    vmm_spin_unlock_irq_restore(&serial_list_lock, flags);

    /* Unregister character device */
    vmm_char_device_unregister(&p->cdev);

    /* Free Rx FIFO */
    fifo_free(p->rx_fifo);

    /* Free Serial Port */
    vmm_free(p);
}

VMM_ERR_XPORT_SYMBOL(serial_destroy);

/**
 * @brief 按名称查找已注册的串口
 *
 * @details 在 serial_list_lock 保护下遍历 serial_list，比较字符设备名
 *          与 name 是否完全相等。
 *
 * @param[in] name 串口名称（即字符设备名）
 *
 * @return 找到返回串口实例指针；未找到或 name 为空返回 NULL
 */

struct serial *serial_find(const char *name)
{
    bool           found;
    struct serial *p;
    irq_flags_t    flags;

    if (!name) {
        return NULL;
    }

    found = FALSE;
    p     = NULL;

    vmm_spin_lock_irq_save(&serial_list_lock, flags);

    list_for_each_entry(p, &serial_list, head)
    {
        if (strcmp(p->cdev.name, name) == 0) {
            found = TRUE;
            break;
        }
    }

    vmm_spin_unlock_irq_restore(&serial_list_lock, flags);

    if (!found) {
        return NULL;
    }

    return p;
}

VMM_ERR_XPORT_SYMBOL(serial_find);

/**
 * @brief 统计当前已注册的串口数量
 *
 * @details 在 serial_list_lock 保护下遍历 serial_list 计数。
 *
 * @return 串口实例个数
 */

uint32_t serial_count(void)
{
    uint32_t       retval = 0;
    struct serial *p;
    irq_flags_t    flags;

    vmm_spin_lock_irq_save(&serial_list_lock, flags);

    list_for_each_entry(p, &serial_list, head)
    {
        retval++;
    }

    vmm_spin_unlock_irq_restore(&serial_list_lock, flags);

    return retval;
}

VMM_ERR_XPORT_SYMBOL(serial_count);

/**
 * @brief 串口框架模块初始化
 *
 * @details 目前无需初始化任何全局资源，直接返回成功。
 *
 * @return 恒为 VMM_OK
 */

static int __init serial_init(void)
{
    /* For now nothing to do here. */
    return VMM_OK;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit serial_exit(void)
{
    /* For now nothing to do here. */
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
