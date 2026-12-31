/**
 * Copyright (c) 2016 Bhargav Shah.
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
 * @file zynq-uart.c
 * @author Bhargav Shah (bhargavshah1988@gmail.com)
 * @brief source file for zynq uart driver.
 *
 * Adapted from <u-boot>/drivers/serial/serial_zynq.c
 *
 * Copyright (C) 2012 Michal Simek <monstr@monstr.eu>
 */

#include <drv/serial.h>
#include <drv/serial/zynq-uart.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC            "Zynq uart driver"
#define MODULE_AUTHOR          "Bhargav Shah"
#define MODULE_LICENSE         "GPL"
#define MODULE_IPRIORITY       (SERIAL_IPRIORITY + 1)
#define MODULE_INIT            zynq_uart_driver_init
#define MODULE_EXIT            zynq_uart_driver_exit

#define ZYNQ_UART_FIFO_TRIGGER 56
#define ZYNQ_UART_FIFO_TOUT    10

/**
 * @brief 查询 Zynq UART 接收 FIFO 是否有数据
 *
 * @details 读通道状态寄存器 channel_sts，检查 RXEMPTY 位。
 *
 * @param[in] regs 控制器寄存器块指针
 *
 * @return 有数据返回 TRUE；RXEMPTY 置位返回 FALSE
 */

bool zynq_uart_lowlevel_can_getc(struct uart_zynq *regs)
{
    if ((vmm_readl((void *)&regs->channel_sts) & ZYNQ_UART_SR_RXEMPTY)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地从 Zynq UART 读取一个字节
 *
 * @details 自旋等待接收 FIFO 非空，然后读 TX/RX FIFO 寄存器并取低 8 位。
 *
 * @param[in] regs 控制器寄存器块指针
 *
 * @return 读到的字节
 */

uint8_t zynq_uart_lowlevel_getc(struct uart_zynq *regs)
{
    /* Wait until there is no data in the FIFO */
    while (!zynq_uart_lowlevel_can_getc(regs)) {
    }

    /* Read IO register */
    return (char)vmm_readl((void *)(&regs->tx_rx_fifo));
}

/**
 * @brief 查询 Zynq UART 发送通路是否可写
 *
 * @details 读通道状态寄存器 channel_sts，检查 TXEMPTY 位。
 *
 * @param[in] reg 控制器寄存器块指针
 *
 * @return TXEMPTY 置位返回 TRUE，否则 FALSE
 */

bool zynq_uart_lowlevel_can_putc(struct uart_zynq *reg)
{
    if (!(vmm_readl(&reg->channel_sts) & ZYNQ_UART_SR_TXEMPTY)) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地向 Zynq UART 写入一个字节
 *
 * @details 自旋等待发送通路空（TXEMPTY 置位），然后把 ch 写入
 *          TX/RX FIFO 寄存器。
 *
 * @param[in] reg 控制器寄存器块指针
 * @param[in] ch 待发送字节
 */

void zynq_uart_lowlevel_putc(struct uart_zynq *reg, uint8_t ch)
{
    /* Wait until there is data in the FIFO */
    while (!zynq_uart_lowlevel_can_putc(reg)) {
    }

    /* Send the character */
    vmm_writel(ch, (void *)&reg->tx_rx_fifo);
}

/**
 * @brief Zynq UART 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送通路是否可写，可写则写入；不可写时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct zynq_uart_private）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写出的字节数
 */

static uint32_t zynq_uart_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t                  i;
    struct zynq_uart_private *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!zynq_uart_lowlevel_can_putc(port->regs)) {
            break;
        }

        zynq_uart_lowlevel_putc(port->regs, src[i]);
    }

    return i;
}

/**
 * @brief 计算并写入 Zynq UART 的波特率分频参数
 *
 * @details 依据 baud = 输入时钟 / (bgen * (bdiv + 1))：
 *          1. 若输入时钟低于 1 MHz 且目标波特率高于 4800，则把
 *             port->baudrate 下调为 4800；
 *          2. 从 bdiv = 4 起递增搜索，计算 bgen，跳过 bgen 不在
 *             [2, 65535] 的取值；
 *          3. 计算实际波特率与目标值的相对误差，首次满足小于 3% 即停止；
 *          4. 把最终的 bdiv 与 bgen 写入分频寄存器与发生器寄存器。
 *
 * @param[in,out] port 端口私有结构，baudrate 可能被下调
 *
 * @note 若搜索到 bdiv = 255 仍未满足误差要求，会直接使用循环结束时的
 *       bdiv / bgen 值，且 bgen 可能为 0。
 */
static void zynq_uart_setbrg(struct zynq_uart_private *port)
{
    /* Calculation results. */
    uint32_t          calc_bauderror, bdiv, bgen;
    uint64_t          calc_baud = 0;
    struct uart_zynq *regs      = port->regs;

    /* Covering case where input clock is so slow */
    if (port->input_clock < 1000000 && port->baudrate > 4800) {
        port->baudrate = 4800;
    }

    /*        master clock
     * Baud rate = ------------------
     *      bgen * (bdiv + 1)
     *
     * Find acceptable values for baud generation.
     */
    for (bdiv = 4; bdiv < 255; bdiv++) {
        bgen = udiv32(port->input_clock, (port->baudrate * (bdiv + 1)));

        if (bgen < 2 || bgen > 65535) {
            continue;
        }

        calc_baud = udiv32(port->input_clock, (bgen * (bdiv + 1)));

        /*
         * Use first calculated baudrate with
         * an acceptable (<3%) error
         */
        if (port->baudrate > calc_baud) {
            calc_bauderror = port->baudrate - calc_baud;
        } else {
            calc_bauderror = calc_baud - port->baudrate;
        }

        if (udiv32((calc_bauderror * 100), port->baudrate) < 3) {
            break;
        }
    }

    vmm_writel(bdiv, &regs->baud_rate_divider);
    vmm_writel(bgen, &regs->baud_rate_gen);
}

/**
 * @brief 初始化 Zynq UART 控制器
 *
 * @details 向控制寄存器写入 TX/RX 使能及 TX/RX 复位位；模式寄存器设为
 *          无校验；skip_baudrate_config 为 FALSE 时调用 zynq_uart_setbrg
 *          配置波特率。
 *
 * @param[in] port 端口私有结构，提供寄存器基址与波特率参数
 */

void zynq_uart_lowlevel_init(struct zynq_uart_private *port)
{
    struct uart_zynq *regs = port->regs;

    /* RX/TX enabled & reset */
    vmm_writel(ZYNQ_UART_CR_TX_EN | ZYNQ_UART_CR_RX_EN | ZYNQ_UART_CR_TXRST | ZYNQ_UART_CR_RXRST, &regs->control);
    /* 8 bit, no parity */
    vmm_writel(ZYNQ_UART_MR_PARITY_NONE, &regs->mode);

    if (!port->skip_baudrate_config) {
        /* Set baud rate here */
        zynq_uart_setbrg(port);
    }
}

/**
 * @brief Zynq UART 中断处理程序
 *
 * @details 读取中断状态寄存器 isr；若接收超时（RX_TOUT）或接收到数据
 *          （RX）置位，则循环从 RX FIFO 取字节并通过 serial_rx 投递给
 *          串口框架；最后把读到的状态位写回 isr 清除中断。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] pdev 指向 struct zynq_uart_private
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t zynq_uart_irq_handler(int irq_no, void *pdev)
{
    uint8_t                   ch;
    uint32_t                  status;
    struct zynq_uart_private *port = (struct zynq_uart_private *)pdev;
    struct uart_zynq         *regs = port->regs;

    /* Get interrupt status */
    status                         = vmm_readl((void *)&regs->isr);

    /* Handle RX interrupt */
    if (status & (ZYNQ_UART_ISR_RX_TOUT | ZYNQ_UART_ISR_RX)) {
        /* Pull-out bytes from RX FIFO */
        while (zynq_uart_lowlevel_can_getc(port->regs)) {
            ch = zynq_uart_lowlevel_getc(port->regs);
            serial_rx(port->p, &ch, 1);
        }
    }

    /* Clear Interupt status */
    vmm_writel(status, &regs->isr);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief Zynq UART 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射；
 *          2. 读取 "baudrate" 属性，缺失时默认 115200；读取输入时钟，
 *             失败时置 skip_baudrate_config；
 *          3. 解析并注册中断，调用底层初始化；
 *          4. 以 256 字节接收 FIFO 创建串口实例并保存到 dev->private；
 *          5. 设置 RX FIFO 触发阈值与接收超时，清中断状态，使能接收与
 *             接收超时中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 Zynq UART 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 */

static int zynq_uart_driver_probe(vmm_device_t *dev)
{
    int                       rc;
    struct zynq_uart_private *port;

    port = vmm_zalloc(sizeof(struct zynq_uart_private));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, (virtual_addr_t *)&port->regs, 0, "Zynq UART");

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

    if ((rc = vmm_host_irq_register(port->irq, dev->name, zynq_uart_irq_handler, port))) {
        goto free_reg;
    }

    /* Call low-level init function */
    zynq_uart_lowlevel_init(port);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, zynq_uart_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* set rx fifo trigger */
    vmm_writel(ZYNQ_UART_FIFO_TRIGGER, &port->regs->rxtrig);

    /* configure rx fifo timeout */
    vmm_writel(ZYNQ_UART_FIFO_TOUT, &port->regs->rx_tout);

    /* Save port pointer */
    dev->private = port;

    /* clear all interrupts */
    vmm_writel(vmm_readl((void *)&port->regs->isr), &port->regs->isr);

    /* Unmask Rx and timeout Interrupt */
    port->mask |= ZYNQ_UART_RX_ISR_EN | ZYNQ_UART_RX_ISR_TO_EN;
    vmm_writel(port->mask, (void *)&port->regs->ie);

    return VMM_OK;

free_irq:
    vmm_host_irq_unregister(port->irq, port);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)port->regs, 0);
free_port:
    vmm_free(port);
free_nothing:
    return rc;
}

/**
 * @brief Zynq UART 驱动 remove
 *
 * @details 先把中断掩码清零并写入 ie 寄存器以屏蔽全部中断，再依次销毁
 *          串口实例、注销中断、释放寄存器映射与端口结构，最后把
 *          dev->private 置空。
 *
 * @param[in] dev 设备模型中的 Zynq UART 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int zynq_serial_driver_remove(vmm_device_t *dev)
{
    struct zynq_uart_private *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Mask RX interrupts */
    port->mask &= 0x00000000;
    vmm_writel(port->mask, (void *)&port->regs->ie);

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)port->regs, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid zynq_serial_devid_table[] = {
    {.compatible = "cdns,uart-r1p12"},
    {.compatible = "cdns,uart-r1p8"},
    {.compatible = "xlnx,xuartps"},
    {/* end of list */},
};

static vmm_driver_t zynq_serial_driver = {
    .name        = "zynq_serial",
    .match_table = zynq_serial_devid_table,
    .probe       = zynq_uart_driver_probe,
    .remove      = zynq_serial_driver_remove,
};

/**
 * @brief 模块初始化：注册 Zynq UART 设备驱动
 *
 * @details 匹配表包含 "cdns,uart-r1p12"、"cdns,uart-r1p8" 与
 *          "xlnx,xuartps" 三种 compatible。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init zynq_uart_driver_init(void)
{
    return vmm_device_driver_register_driver(&zynq_serial_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit zynq_uart_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&zynq_serial_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
