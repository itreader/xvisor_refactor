/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file samsung-uart.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief source file for Samsung serial port driver.
 */

#include <drv/serial.h>
#include <drv/serial/samsung-uart.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "Samsung Serial Driver"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      samsung_driver_init
#define MODULE_EXIT      samsung_driver_exit

/**
 * @brief 查询 Samsung UART 接收 FIFO 是否有数据
 *
 * @details 读取 UFSTAT，只要 RXFULL 置位或接收计数字段 RXMASK 非零，
 *          就认为 FIFO 中有可读数据。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 有数据返回 TRUE，否则 FALSE
 */

bool samsung_lowlevel_can_getc(virtual_addr_t base)
{
    uint32_t ufstat = vmm_in_le32((void *)(base + S3C2410_UFSTAT));

    if (ufstat & (S5PV210_UFSTAT_RXFULL | S5PV210_UFSTAT_RXMASK)) {
        return TRUE;
    } else {
        return FALSE;
    }
}

/**
 * @brief 阻塞地从 Samsung UART 读取一个字节
 *
 * @details 自旋等待接收 FIFO 非空，然后读取 URXH 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 读到的字节
 */

uint8_t samsung_lowlevel_getc(virtual_addr_t base)
{
    uint8_t data;

    /* Wait until there is data in the FIFO */
    while (!samsung_lowlevel_can_getc(base)) {
    }

    data = vmm_in_8((void *)(base + S3C2410_URXH));

    return data;
}

/**
 * @brief 查询 Samsung UART 发送通路是否可写
 *
 * @details 若 UFCON 使能了 FIFO 模式，则检查 UFSTAT 的 TXFULL 位；
 *          否则检查 UTRSTAT 的 TXE（发送缓冲空）位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 可写返回 TRUE，否则 FALSE
 */

bool samsung_lowlevel_can_putc(virtual_addr_t base)
{
    uint32_t ufcon = vmm_in_le32((void *)(base + S3C2410_UFCON));

    if (ufcon & S3C2410_UFCON_FIFOMODE) {
        uint32_t ufstat = vmm_in_le32((void *)(base + S3C2410_UFSTAT));

        return (ufstat & S5PV210_UFSTAT_TXFULL) ? FALSE : TRUE;
    } else {
        uint32_t utrstat = vmm_in_le32((void *)(base + S3C2410_UTRSTAT));

        return (utrstat & S3C2410_UTRSTAT_TXE) ? TRUE : FALSE;
    }
}

/**
 * @brief 阻塞地向 Samsung UART 写入一个字节
 *
 * @details 自旋等待发送通路可写，然后把 ch 写入 UTXH 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] ch 待发送字节
 */

void samsung_lowlevel_putc(virtual_addr_t base, uint8_t ch)
{
    /* Wait until there is space in the FIFO */
    while (!samsung_lowlevel_can_putc(base)) {
    }

    /* Send the character */
    vmm_out_8((void *)(base + S3C2410_UTXH), ch);
}

/**
 * @brief 初始化 Samsung UART 控制器
 *
 * @details 实现要点：
 *          1. 先清零 UCON 关闭 UART；
 *          2. skip_baudrate_config 为 FALSE 时按
 *             UBRDIV = (clk / baud) / 16 - 1、DIVSLOT = (clk / baud) mod 16
 *             计算并写入 UBRDIV 与 DIVSLOT 寄存器；
 *          3. ULCON 配置为 8 数据位、无校验；
 *          4. UFCON 写入默认值以打开 FIFO 并设置收发触发级别；
 *          5. UCON 写入默认值使能 UART。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] skip_baudrate_config 是否跳过波特率寄存器配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock 输入时钟频率
 */

void samsung_lowlevel_init(virtual_addr_t base, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t divider;
    uint32_t temp;
    uint32_t remainder;

    /* First, disable everything */
    vmm_out_le16((void *)(base + S3C2410_UCON), 0);

    if (!skip_baudrate_config) {
        /*
         * Set baud rate
         *
         * UBRDIV  = (UART_CLK / (16 * BAUD_RATE)) - 1
         * DIVSLOT = MOD(UART_CLK / BAUD_RATE, 16)
         */
        temp      = udiv32(input_clock, baudrate);
        divider   = udiv32(temp, 16) - 1;
        remainder = umod32(temp, 16);

        vmm_out_le16((void *)(base + S3C2410_UBRDIV), (uint16_t)divider);
        vmm_out_8((void *)(base + S3C2443_DIVSLOT), (uint8_t)remainder);
    }

    /* Set the UART to be 8 bits, 1 stop bit, no parity */
    vmm_out_le32((void *)(base + S3C2410_ULCON), S3C2410_LCON_CS8 | S3C2410_LCON_PNONE);

    /* enable FIFO, set RX and TX trigger */
    vmm_out_le32((void *)(base + S3C2410_UFCON), S3C2410_UFCON_DEFAULT);

    /* enable the UART */
    vmm_out_le32((void *)(base + S3C2410_UCON), S3C2410_UCON_DEFAULT);
}

struct samsung_port {
    struct serial *p;
    virtual_addr_t base;
    bool           skip_baudrate_config;
    uint32_t       baudrate;
    uint32_t       input_clock;
    uint32_t       irq;
    uint16_t       mask;
};

/**
 * @brief Samsung UART 中断处理程序
 *
 * @details 读取待处理中断寄存器 UINTP；若接收数据中断置位，则循环从
 *          RX FIFO 取字节并通过 serial_rx 投递给串口框架；最后把读到的
 *          状态位写回 UINTP 清除中断。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] dev 指向 struct samsung_port
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t samsung_irq_handler(int irq_no, void *dev)
{
    uint16_t             data;
    struct samsung_port *port = (struct samsung_port *)dev;

    /* Get masked interrupt status */
    data                      = vmm_in_le16((void *)(port->base + S3C64XX_UINTP));

    /* handle RX FIFO not empty */
    if (data & S3C64XX_UINTM_RXD_MSK) {
        /* Mask RX interrupts till RX FIFO is empty */
        while (samsung_lowlevel_can_getc(port->base)) {
            uint8_t ch = samsung_lowlevel_getc(port->base);
            serial_rx(port->p, &ch, 1);
        }
    }

    /* Clear all interrupts */
    vmm_out_le16((void *)(port->base + S3C64XX_UINTP), data);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief Samsung UART 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送通路是否可写，可写则写入；不可写时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct samsung_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写出的字节数
 */

static uint32_t samsung_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t             i;
    struct samsung_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!samsung_lowlevel_can_putc(port->base)) {
            break;
        }

        samsung_lowlevel_putc(port->base, src[i]);
    }

    return i;
}

/**
 * @brief Samsung UART 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射；
 *          2. 向 UINTM 写入掩码，使 RX 之外的中断保持屏蔽；
 *          3. 读取 "baudrate" 属性，缺失时默认 115200；读取输入时钟，
 *             失败时置 skip_baudrate_config 跳过波特率配置；
 *          4. 解析并注册中断，调用底层初始化；
 *          5. 以 256 字节接收 FIFO 创建串口实例并保存到 dev->private；
 *          6. 在 UCON 中置 RXIRQMODE，打开接收中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 Samsung UART 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 */

static int samsung_driver_probe(vmm_device_t *dev)
{
    uint32_t             ucon;
    int                  rc   = VMM_ERR_FAIL;
    struct samsung_port *port = NULL;

    port                      = vmm_zalloc(sizeof(struct samsung_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "Samsung UART");

    if (rc) {
        goto free_port;
    }

    /* Make sure all interrupts except Rx are masked. */
    port->mask = S3C64XX_UINTM_RXD_MSK;
    port->mask = ~port->mask;
    vmm_out_le16((void *)(port->base + S3C64XX_UINTM), port->mask);

    if (vmm_device_tree_read_u32(dev->of_node, "baudrate", &port->baudrate)) {
        port->baudrate = 115200;
    }

    rc = vmm_device_tree_clock_frequency(dev->of_node, &port->input_clock);

    if (rc) {
        port->skip_baudrate_config = TRUE;
    } else {
        port->skip_baudrate_config = FALSE;
    }

    /* Setup interrupt handler */
    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, samsung_irq_handler, port))) {
        goto free_reg;
    }

    /* Call low-level init function */
    samsung_lowlevel_init(port->base, port->skip_baudrate_config, port->baudrate, port->input_clock);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, samsung_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Unmask RX interrupt */
    ucon         = vmm_in_le32((void *)(port->base + S3C2410_UCON));
    ucon |= S3C2410_UCON_RXIRQMODE;
    vmm_out_le32((void *)(port->base + S3C2410_UCON), ucon);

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
 * @brief Samsung UART 驱动 remove
 *
 * @details 依次销毁串口实例、注销中断、释放寄存器映射与端口结构，
 *          并把 dev->private 置空。注意本函数未显式关闭 UCON 中的接收
 *          中断使能位。
 *
 * @param[in] dev 设备模型中的 Samsung UART 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int samsung_driver_remove(vmm_device_t *dev)
{
    struct samsung_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid samsung_devid_table[] = {
    {.compatible = "samsung,exynos4210-uart"},
    {/* end of list */},
};

static vmm_driver_t samsung_driver = {
    .name        = "samsung_serial",
    .match_table = samsung_devid_table,
    .probe       = samsung_driver_probe,
    .remove      = samsung_driver_remove,
};

/**
 * @brief 模块初始化：注册 Samsung UART 设备驱动
 *
 * @details 以 compatible = "samsung,exynos4210-uart" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init samsung_driver_init(void)
{
    return vmm_device_driver_register_driver(&samsung_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit samsung_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&samsung_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
