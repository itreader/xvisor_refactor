/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file bcm2835-mailbox.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief BCM2835 Mailbox controller driver.
 *
 * The source has been largely adapted from Linux
 * drivers/mailbox/bcm2835-mailbox.c
 *
 *  Copyright (C) 2010,2015 Broadcom
 *  Copyright (C) 2013-2014 Lubomir Rintel
 *  Copyright (C) 2013 Craig McGeachie
 *
 * This device provides a mechanism for writing to the mailboxes,
 * that are shared between the ARM and the VideoCore processor
 *
 * Parts of the driver are based on:
 *  - arch/arm/mach-bcm2708/vcio.c file written by Gray Girling that was
 *    obtained from branch "rpi-3.6.y" of git://github.com/raspberrypi/
 *    linux.git
 *  - drivers/mailbox/bcm2835-ipc.c by Lubomir Rintel at
 *    https://github.com/hackerspace/rpi-linux/blob/lr-raspberry-pi/drivers/
 *    mailbox/bcm2835-ipc.c
 *  - documentation available on the following web site:
 *    https://github.com/raspberrypi/firmware/wiki/Mailbox-property-interface
 *
 * The original code is licensed under the GPL.
 */

#include <drv/mailbox_controller.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(dev, msg...) vmm_linfo(dev->name, msg)
#else
#define DPRINTF(dev, msg...)
#endif

#define MODULE_DESC           "BCM2835 Mailbox Driver"
#define MODULE_AUTHOR         "Anup Patel"
#define MODULE_LICENSE        "GPL"
#define MODULE_IPRIORITY      (0)
#define MODULE_INIT           bcm2835_mbox_init
#define MODULE_EXIT           bcm2835_mbox_exit

/* Mailboxes */
#define ARM_0_MAIL0           0x00
#define ARM_0_MAIL1           0x20

/*
 * Mailbox registers. We basically only support mailbox 0 & 1. We
 * deliver to the VC in mailbox 1, it delivers to us in mailbox 0. See
 * BCM2835-ARM-Peripherals.pdf section 1.3 for an explanation about
 * the placement of memory barriers.
 */
#define MAIL0_RD              (ARM_0_MAIL0 + 0x00)
#define MAIL0_POL             (ARM_0_MAIL0 + 0x10)
#define MAIL0_STA             (ARM_0_MAIL0 + 0x18)
#define MAIL0_CNF             (ARM_0_MAIL0 + 0x1C)
#define MAIL1_WRT             (ARM_0_MAIL1 + 0x00)
#define MAIL1_STA             (ARM_0_MAIL1 + 0x18)

/* Status register: FIFO state. */
#define ARM_MS_FULL           BIT(31)
#define ARM_MS_EMPTY          BIT(30)

/* Configuration register: Enable interrupts. */
#define ARM_MC_IHAVEDATAIRQEN BIT(0)

struct bcm2835_mbox {
    uint32_t               irq;
    void                  *regs;
    vmm_spinlock_t         lock;
    struct mbox_controller controller;
};

/**
 * @brief 由通道指针取回 BCM2835 邮箱控制器实例
 *
 * @details 利用 controller 字段在 struct bcm2835_mbox 中的偏移做
 *          container_of 转换。
 *
 * @param[in] link 邮箱通道，其 mbox 字段指向所属控制器
 *
 * @return 通道所属的 bcm2835_mbox 实例
 */

static struct bcm2835_mbox *bcm2835_link_mbox(struct mbox_chan *link)
{
    return container_of(link->mbox, struct bcm2835_mbox, controller);
}

/**
 * @brief BCM2835 邮箱接收中断处理
 *
 * @details 只要 MAIL0 状态寄存器的 EMPTY 位未置位，就不断从 MAIL0 读数寄存器
 *          取出消息，并把消息副本交给 mbox_chan_received_data() 转给客户端；
 *          FIFO 取空后返回已处理。
 *
 * @param[in] irq 中断号（实现中未使用）
 * @param[in] dev_id 注册中断时传入的 bcm2835_mbox 实例
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t bcm2835_mbox_irq(int irq, void *dev_id)
{
    struct bcm2835_mbox *mbox = dev_id;
    struct mbox_chan    *link = &mbox->controller.chans[0];

    while (!(vmm_readl(mbox->regs + MAIL0_STA) & ARM_MS_EMPTY)) {
        uint32_t msg = vmm_readl(mbox->regs + MAIL0_RD);
        DPRINTF(mbox->controller.dev, "reply 0x%08X\n", msg);
        mbox_chan_received_data(link, &msg);
    }

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 向 VideoCore 发送一条 32 位消息
 *
 * @details 在自旋锁保护下把消息写入 MAIL1 写寄存器；本函数只负责投递，是否
 *          发送完成由 last_tx_done 回调轮询判断。
 *
 * @param[in] link 发送通道
 * @param[in] data 指向 32 位消息的指针
 *
 * @return 恒为 0
 */

static int bcm2835_send_data(struct mbox_chan *link, void *data)
{
    struct bcm2835_mbox *mbox = bcm2835_link_mbox(link);
    uint32_t             msg  = *(uint32_t *)data;

    vmm_spin_lock(&mbox->lock);
    vmm_writel(msg, mbox->regs + MAIL1_WRT);
    DPRINTF(mbox->controller.dev, "request 0x%08X\n", msg);
    vmm_spin_unlock(&mbox->lock);

    return 0;
}

/**
 * @brief 启动邮箱通道
 *
 * @details 向 MAIL0 配置寄存器写入 IHAVEDATAIRQEN，使能“收到数据”中断。
 *
 * @param[in] link 待启动的通道
 *
 * @return 恒为 0
 */

static int bcm2835_startup(struct mbox_chan *link)
{
    struct bcm2835_mbox *mbox = bcm2835_link_mbox(link);

    /* Enable the interrupt on data reception */
    vmm_writel(ARM_MC_IHAVEDATAIRQEN, mbox->regs + MAIL0_CNF);

    return 0;
}

/**
 * @brief 关闭邮箱通道
 *
 * @details 向 MAIL0 配置寄存器写 0，关闭该通道的全部中断使能。
 *
 * @param[in] link 待关闭的通道
 */

static void bcm2835_shutdown(struct mbox_chan *link)
{
    struct bcm2835_mbox *mbox = bcm2835_link_mbox(link);

    vmm_writel(0, mbox->regs + MAIL0_CNF);
}

/**
 * @brief 查询上一次发送是否完成
 *
 * @details 在自旋锁保护下读取 MAIL1 状态寄存器，FULL 位为 0 表示待发 FIFO
 *          已空、上次发送完成。
 *
 * @param[in] link 发送通道
 *
 * @return true 表示发送完成；false 表示 FIFO 仍满
 */

static bool bcm2835_last_tx_done(struct mbox_chan *link)
{
    struct bcm2835_mbox *mbox = bcm2835_link_mbox(link);
    bool                 ret;

    vmm_spin_lock(&mbox->lock);
    ret = !(vmm_readl(mbox->regs + MAIL1_STA) & ARM_MS_FULL);
    vmm_spin_unlock(&mbox->lock);

    return ret;
}

static const struct mbox_chan_ops bcm2835_mbox_chan_ops = {
    .send_data = bcm2835_send_data, .startup = bcm2835_startup, .shutdown = bcm2835_shutdown, .last_tx_done = bcm2835_last_tx_done};

/**
 * @brief BCM2835 邮箱的设备树通道译码
 *
 * @details 该控制器只有 1 个通道，因此只接受不带参数的 phandle 引用，任何
 *          带参数的引用都视为无效。
 *
 * @param[in] mbox 邮箱控制器
 * @param[in] sp 设备树中解析出的 phandle 参数
 *
 * @return 成功返回第 0 个通道；参数个数不为 0 时返回 NULL
 */

static struct mbox_chan *bcm2835_mbox_index_xlate(struct mbox_controller *mbox, const struct vmm_device_tree_phandle_args *sp)
{
    if (sp->args_count != 0) {
        return NULL;
    }

    return &mbox->chans[0];
}

/**
 * @brief BCM2835 邮箱控制器驱动探测
 *
 * @details 分配并清零控制器实例、初始化自旋锁；解析并映射第 0 个中断后注册
 *          中断处理函数；映射第 0 个寄存器区间；随后填写 mbox_controller 的
 *          发送完成轮询（周期 5）、通道操作、译码函数、设备与单通道数组，最后
 *          注册邮箱控制器并把实例保存为驱动私有数据。中断注册之后的失败路径
 *          会反注册中断并解除寄存器映射。
 *
 * @param[in] dev 匹配到的设备实例
 *
 * @return 0 表示注册成功；VMM_ERR_NOMEM 表示内存分配失败；VMM_ERR_NODEV
 *         表示中断解析失败；其他为中断注册、寄存器映射或控制器注册的错误码
 */

static int bcm2835_mbox_probe(vmm_device_t *dev)
{
    int                  ret = 0;
    virtual_addr_t       base;
    struct bcm2835_mbox *mbox;

    mbox = vmm_devm_zalloc(dev, sizeof(*mbox));

    if (mbox == NULL) {
        return VMM_ERR_NOMEM;
    }

    INIT_SPIN_LOCK(&mbox->lock);

    mbox->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!mbox->irq) {
        vmm_lerror(dev->name, "Failed to parse and map IRQ\n");
        return VMM_ERR_NODEV;
    }

    if ((ret = vmm_host_irq_register(mbox->irq, dev->name, bcm2835_mbox_irq, mbox))) {
        vmm_lerror(dev->name, "Failed to register mailbox IRQ handler: %d\n", ret);
        return ret;
    }

    ret = vmm_device_tree_request_regmap(dev->of_node, &base, 0, "BCM2835_MBOX");

    if (ret) {
        vmm_lerror(dev->name, "Failed to map mailbox regs: %d\n", ret);
        vmm_host_irq_unregister(mbox->irq, mbox);
        return ret;
    }

    mbox->regs                     = (void *)base;

    mbox->controller.txdone_poll   = TRUE;
    mbox->controller.txpoll_period = 5;
    mbox->controller.ops           = &bcm2835_mbox_chan_ops;
    mbox->controller.of_xlate      = &bcm2835_mbox_index_xlate;
    mbox->controller.dev           = dev;
    mbox->controller.num_chans     = 1;
    mbox->controller.chans         = vmm_devm_zalloc(dev, sizeof(*mbox->controller.chans));

    if (!mbox->controller.chans) {
        vmm_lerror(dev->name, "Failed to allocate mailbox channels\n");
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)mbox->regs, 0);
        vmm_host_irq_unregister(mbox->irq, mbox);
        return VMM_ERR_NOMEM;
    }

    ret = mbox_controller_register(&mbox->controller);

    if (ret) {
        vmm_lerror(dev->name, "Failed to register mailbox controller: %d\n", ret);
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)mbox->regs, 0);
        vmm_host_irq_unregister(mbox->irq, mbox);
        return ret;
    }

    vmm_device_driver_set_data(dev, mbox);
    vmm_linfo(dev->name, "mailbox enabled\n");

    return ret;
}

/**
 * @brief BCM2835 邮箱控制器驱动移除
 *
 * @details 依次注销邮箱控制器、解除寄存器映射、反注册中断处理函数；实例内存
 *          由设备资源框架随设备释放。
 *
 * @param[in] dev 待移除的设备实例
 *
 * @return 恒为 0
 */

static int bcm2835_mbox_remove(vmm_device_t *dev)
{
    struct bcm2835_mbox *mbox = vmm_device_driver_get_data(dev);

    mbox_controller_unregister(&mbox->controller);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)mbox->regs, 0);
    vmm_host_irq_unregister(mbox->irq, mbox);

    return 0;
}

static struct vmm_device_tree_nodeid bcm2835_mbox_devid_table[] = {
    {.compatible = "brcm,bcm2835-mbox"},
    {/* end of list */},
};

static vmm_driver_t bcm2835_mbox_driver = {
    .name        = "bcm2835-mbox",
    .match_table = bcm2835_mbox_devid_table,
    .probe       = bcm2835_mbox_probe,
    .remove      = bcm2835_mbox_remove,
};

/**
 * @brief BCM2835 邮箱驱动模块初始化
 *
 * @details 向设备驱动框架注册 bcm2835_mbox_driver，匹配
 *          "brcm,bcm2835-mbox" 节点。
 *
 * @return VMM_OK 表示注册成功；否则为驱动框架返回的错误码
 */

static int __init bcm2835_mbox_init(void)
{
    return vmm_device_driver_register_driver(&bcm2835_mbox_driver);
}

/**
 * @brief BCM2835 邮箱驱动模块卸载
 *
 * @details 从设备驱动框架注销 bcm2835_mbox_driver。
 */

static void __exit bcm2835_mbox_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm2835_mbox_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
