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
 * @file bcm283x_mu.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for BCM283x Miniuart serial driver.
 */

#include <drv/serial.h>
#include <drv/serial/bcm283x_mu.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "BCM283x Miniuart Serial Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      bcm283x_mu_driver_init
#define MODULE_EXIT      bcm283x_mu_driver_exit

/**
 * @brief 查询 BCM283x mini UART 接收 FIFO 是否有数据
 *
 * @details 读线路状态寄存器 LSR，检查 RX_READY 位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 有数据返回 TRUE，否则 FALSE
 */

bool bcm283x_mu_lowlevel_can_getc(virtual_addr_t base)
{
    void *lsr = (void *)(base + BCM283X_MU_LSR);

    if (!(vmm_readl(lsr) & BCM283X_MU_LSR_RX_READY)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地从 BCM283x mini UART 读取一个字节
 *
 * @details 自旋等待 RX_READY 置位（即接收 FIFO 非空），然后读 IO 寄存器
 *          并取低 8 位返回。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 读到的字节
 */

uint8_t bcm283x_mu_lowlevel_getc(virtual_addr_t base)
{
    /* Wait until there is no data in the FIFO */
    while (!bcm283x_mu_lowlevel_can_getc(base)) {
    }

    /* Read IO register */
    return (char)(vmm_readl((void *)(base + BCM283X_MU_IO)) & 0xFF);
}

/**
 * @brief 查询 BCM283x mini UART 发送 FIFO 是否可写
 *
 * @details 读线路状态寄存器 LSR，检查 TX_EMPTY 位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 可写返回 TRUE，否则 FALSE
 */

bool bcm283x_mu_lowlevel_can_putc(virtual_addr_t base)
{
    void *lsr = (void *)(base + BCM283X_MU_LSR);

    if (!(vmm_readl(lsr) & BCM283X_MU_LSR_TX_EMPTY)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地向 BCM283x mini UART 写入一个字节
 *
 * @details 自旋等待发送 FIFO 空，然后把 ch 写入 IO 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] ch 待发送字节
 */

void bcm283x_mu_lowlevel_putc(virtual_addr_t base, uint8_t ch)
{
    /* Wait until there is data in the FIFO */
    while (!bcm283x_mu_lowlevel_can_putc(base)) {
    }

    /* Send the character */
    vmm_writel(ch, (void *)(base + BCM283X_MU_IO));
}

/**
 * @brief 初始化 BCM283x mini UART 控制器
 *
 * @details 实现要点：
 *          1. 先等待发送 FIFO 变空，再关闭 CNTL 中的收发使能与 IER 中的
 *             全部中断源；
 *          2. LCR 设置为 8 位数据宽度；
 *          3. skip_baudrate_config 为 FALSE 时按
 *             divider = input_clock / (baudrate * 8) 计算，并向 BAUD 写入
 *             divider - 1；
 *          4. 最后置 CNTL 的 RX_ENABLE 与 TX_ENABLE 使能收发。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] skip_baudrate_config 是否沿用已有的波特率配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock 输入时钟频率
 */

void bcm283x_mu_lowlevel_init(virtual_addr_t base, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t val;
    uint32_t divider;
    void    *ier  = (void *)(base + BCM283X_MU_IER);
    void    *lcr  = (void *)(base + BCM283X_MU_LCR);
    void    *baud = (void *)(base + BCM283X_MU_BAUD);
    void    *cntl = (void *)(base + BCM283X_MU_CNTL);

    /* Wait until there is data in the FIFO */
    while (!bcm283x_mu_lowlevel_can_putc(base)) {
    }

    /* Disable port */
    vmm_writel(0x0, cntl);

    /* Disable interrupts */
    vmm_writel(0x0, ier);

    /* Setup 8bit data width and baudrate */
    vmm_writel(BCM283X_MU_LCR_8BIT, lcr);

    if (!skip_baudrate_config) {
        divider = udiv32(input_clock, (baudrate * 8));
        vmm_writel(divider - 1, baud);
    }

    /* Enable RX & TX port */
    val = BCM283X_MU_CNTL_RX_ENABLE | BCM283X_MU_CNTL_TX_ENABLE;
    vmm_writel(val, cntl);
}

struct bcm283x_mu_port {
    struct serial *p;
    virtual_addr_t base;
    bool           skip_baudrate_config;
    uint32_t       baudrate;
    uint32_t       input_clock;
    uint32_t       irq;
    uint16_t       mask;
};

/**
 * @brief BCM283x mini UART 中断处理程序
 *
 * @details 读取 IIR 判断中断源；若为接收中断，则循环从 RX FIFO 取字节并
 *          通过 serial_rx 投递给串口框架。mini UART 读 IIR 即可清除中断，
 *          因此处理函数不再额外写清除寄存器。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] dev 指向 struct bcm283x_mu_port
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t bcm283x_mu_irq_handler(int irq_no, void *dev)
{
    uint8_t                 ch;
    uint32_t                status;
    struct bcm283x_mu_port *port = (struct bcm283x_mu_port *)dev;

    /* Get interrupt status */
    status                       = vmm_readl((void *)(port->base + BCM283X_MU_IIR));

    /* Handle RX interrupt */
    if (status & BCM283X_MU_IIR_RX_INTERRUPT) {
        /* Pull-out bytes from RX FIFO */
        while (bcm283x_mu_lowlevel_can_getc(port->base)) {
            ch = bcm283x_mu_lowlevel_getc(port->base);
            serial_rx(port->p, &ch, 1);
        }
    }

    return VMM_IRQ_HANDLED;
}

/**
 * @brief BCM283x mini UART 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送 FIFO 是否有空位，有空位则写入；FIFO 满时提前
 *          退出，返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct bcm283x_mu_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写入 FIFO 的字节数
 */

static uint32_t bcm283x_mu_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t                i;
    struct bcm283x_mu_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!bcm283x_mu_lowlevel_can_putc(port->base)) {
            break;
        }

        bcm283x_mu_lowlevel_putc(port->base, src[i]);
    }

    return i;
}

/**
 * @brief BCM283x mini UART 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射；
 *          2. 读取 "baudrate" 属性，缺失时默认 115200；
 *          3. 读取输入时钟频率，失败时置 skip_baudrate_config 跳过波特率
 *             配置；
 *          4. 解析并注册中断，调用底层初始化；
 *          5. 以 256 字节接收 FIFO 创建串口实例并保存到 dev->private；
 *          6. 通过 IER 使能接收中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 mini UART 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 */

static int bcm283x_mu_driver_probe(vmm_device_t *dev)
{
    int                     rc;
    struct bcm283x_mu_port *port;

    port = vmm_zalloc(sizeof(struct bcm283x_mu_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "BCM283x MINIUART");

    if (rc) {
        goto free_port;
    }

    if (vmm_device_tree_read_u32(dev->of_node, "baudrate", &port->baudrate)) {
        port->baudrate = 115200;
    }

    rc = vmm_device_tree_clock_frequency(dev->of_node, &port->input_clock);

    if (rc) {
        port->skip_baudrate_config = TRUE;
    } else {
        port->skip_baudrate_config = FALSE;
    }

    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, bcm283x_mu_irq_handler, port))) {
        goto free_reg;
    }

    /* Call low-level init function */
    bcm283x_mu_lowlevel_init(port->base, port->skip_baudrate_config, port->baudrate, port->input_clock);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, bcm283x_mu_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Unmask Rx Interrupt */
    port->mask |= BCM283X_MU_IER_RX_INTERRUPT;
    vmm_writel(port->mask, (void *)(port->base + BCM283X_MU_IER));

    return VMM_OK;

free_irq:
    vmm_host_irq_unregister(port->irq, port);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
free_port:
    vmm_free(port);
free_nothing:
    return rc;
}

/**
 * @brief BCM283x mini UART 驱动 remove
 *
 * @details 屏蔽接收中断后，依次销毁串口实例、注销中断、释放寄存器映射
 *          与端口结构，并把 dev->private 置空。
 *
 * @param[in] dev 设备模型中的 mini UART 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int bcm283x_mu_driver_remove(vmm_device_t *dev)
{
    struct bcm283x_mu_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Mask RX interrupts */
    port->mask &= ~BCM283X_MU_IER_RX_INTERRUPT;
    vmm_writel(port->mask, (void *)(port->base + BCM283X_MU_IER));

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid bcm283x_mu_devid_table[] = {
    {.compatible = "brcm,bcm283x-mu"},
    {/* end of list */},
};

static vmm_driver_t bcm283x_mu_driver = {
    .name        = "bcm283x_mu_serial",
    .match_table = bcm283x_mu_devid_table,
    .probe       = bcm283x_mu_driver_probe,
    .remove      = bcm283x_mu_driver_remove,
};

/**
 * @brief 模块初始化：注册 mini UART 设备驱动
 *
 * @details 以 compatible = "brcm,bcm283x-mu" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init bcm283x_mu_driver_init(void)
{
    return vmm_device_driver_register_driver(&bcm283x_mu_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit bcm283x_mu_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&bcm283x_mu_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
