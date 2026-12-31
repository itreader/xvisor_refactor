/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file pl011.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for PrimeCell PL011 serial port driver.
 */

#include <drv/serial.h>
#include <drv/serial/pl011.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "PL011 Serial Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      pl011_driver_init
#define MODULE_EXIT      pl011_driver_exit

/**
 * @brief 查询 PL011 接收 FIFO 是否有可读数据
 *
 * @details 读取标志寄存器 FR，检查 RXFE（接收 FIFO 空）位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 有数据返回 TRUE；FIFO 为空返回 FALSE
 */

bool pl011_lowlevel_can_getc(virtual_addr_t base)
{
    if (vmm_in_8((void *)(base + UART_PL011_FR)) & UART_PL011_FR_RXFE) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地从 PL011 读取一个字节
 *
 * @details 先自旋等待接收 FIFO 非空，再从数据寄存器 DR 读取 16 位数据；
 *          若高位携带错误标志（帧错误、奇偶错误、溢出等），写 ECR 清错误
 *          并返回 -1。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 读到的字节（低 8 位）
 *
 * @note 返回值类型为 uint8_t，错误分支的 -1 会被截断成 0xFF，调用者无法
 *       区分错误与真实数据 0xFF。
 */

uint8_t pl011_lowlevel_getc(virtual_addr_t base)
{
    uint16_t data;

    /* Wait until there is data in the FIFO */
    while (!pl011_lowlevel_can_getc(base)) {
    }

    data = vmm_in_le16((void *)(base + UART_PL011_DR));

    /* Check for an error flag */
    if (data & 0x0F00) {
        /* Clear the error */
        vmm_out_8((void *)(base + UART_PL011_ECR), 0);
        return -1;
    }

    return (char)(data & 0xFF);
}

/**
 * @brief 查询 PL011 发送 FIFO 是否可写
 *
 * @details 读取标志寄存器 FR，检查 TXFF（发送 FIFO 满）位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 可写返回 TRUE；FIFO 已满返回 FALSE
 */

bool pl011_lowlevel_can_putc(virtual_addr_t base)
{
    if (vmm_in_8((void *)(base + UART_PL011_FR)) & UART_PL011_FR_TXFF) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地向 PL011 写入一个字节
 *
 * @details 自旋等待发送 FIFO 有空位，然后把 ch 写入数据寄存器 DR。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] ch 待发送字节
 */

void pl011_lowlevel_putc(virtual_addr_t base, uint8_t ch)
{
    /* Wait until there is space in the FIFO */
    while (!pl011_lowlevel_can_putc(base)) {
    }

    /* Send the character */
    vmm_out_8((void *)(base + UART_PL011_DR), ch);
}

/**
 * @brief 初始化 PL011 控制器
 *
 * @details 实现要点：
 *          1. 先清零控制寄存器 CR 关闭 UART；
 *          2. skip_baudrate_config 为 FALSE 时按
 *             IBRD = clk / (16 * baud)、FBRD = round(64 * clk mod (16 * baud)
 *             / (16 * baud)) 计算并写入分频寄存器，为 TRUE 时沿用引导
 *             程序已配置的波特率；
 *          3. LCRH 配置为 8 数据位、1 停止位、无校验、使能 FIFO；
 *          4. 清 IFLS 中的 RXIFL 字段，使 RX FIFO 达到 1/8 满即触发中断；
 *          5. 最后写入 CR，使能 UART、发送与接收。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] skip_baudrate_config 是否跳过波特率寄存器配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock UART 输入时钟频率
 */

void pl011_lowlevel_init(virtual_addr_t base, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t divider;
    uint32_t temp;
    uint32_t remainder;
    uint32_t fraction;

    /* First, disable everything */
    vmm_out_le16((void *)(base + UART_PL011_CR), 0);

    /* If skip_baudrate_config is set then
     * assume bootloader has configured
     * IBRD & FBRD correctly else configure
     * IBRD & FBRD based on UART_CLK.
     */
    if (!skip_baudrate_config) {
        /*
         * Set baud rate
         *
         * IBRD = UART_CLK / (16 * BAUD_RATE)
         * FBRD = RND((64 * MOD(UART_CLK,(16 * BAUD_RATE)))
         *        / (16 * BAUD_RATE))
         */
        temp      = 16 * baudrate;
        divider   = udiv32(input_clock, temp);
        remainder = umod32(input_clock, temp);
        temp      = udiv32((8 * remainder), baudrate);
        fraction  = (temp >> 1) + (temp & 1);

        vmm_out_le16((void *)(base + UART_PL011_IBRD), (uint16_t)divider);
        vmm_out_8((void *)(base + UART_PL011_FBRD), (uint8_t)fraction);
    }

    /* Set the UART to be 8 bits, 1 stop bit,
     * no parity, fifo enabled
     */
    vmm_out_8((void *)(base + UART_PL011_LCRH), UART_PL011_LCRH_WLEN_8 | UART_PL011_LCRH_FEN);

    /* Ensure RX FIFO not empty triggered when
     * RX FIFO becomes 1/8 full
     */
    temp = vmm_in_8((void *)(base + UART_PL011_IFLS));
    temp &= ~UART_PL011_IFLS_RXIFL_MASK;
    vmm_out_8((void *)(base + UART_PL011_IFLS), (uint8_t)temp);

    /* Finally, enable the UART */
    vmm_out_le16((void *)(base + UART_PL011_CR), UART_PL011_CR_UARTEN | UART_PL011_CR_TXE | UART_PL011_CR_RXE);
}

struct pl011_port {
    struct serial *p;
    virtual_addr_t base;
    uint32_t       baudrate;
    uint32_t       input_clock;
    uint32_t       irq;
    uint16_t       mask;
};

/**
 * @brief PL011 中断处理程序
 *
 * @details 读取屏蔽后的中断状态 MIS：
 *          1. 若 RXMIS 或 RTMIS 置位，则循环从 RX FIFO 取字节并通过
 *             serial_rx 投递给串口框架；
 *          2. 最后把读到的状态位写回 ICR 清除中断。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] dev 指向 struct pl011_port
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t pl011_irq_handler(int irq_no, void *dev)
{
    uint8_t            ch;
    uint16_t           data;
    struct pl011_port *port = (struct pl011_port *)dev;

    /* Get masked interrupt status */
    data                    = vmm_in_le16((void *)(port->base + UART_PL011_MIS));

    /* Handle RX FIFO not empty */
    if (data & (UART_PL011_MIS_RXMIS | UART_PL011_MIS_RTMIS)) {
        /* Pull-out bytes from RX FIFO */
        while (pl011_lowlevel_can_getc(port->base)) {
            ch = pl011_lowlevel_getc(port->base);
            serial_rx(port->p, &ch, 1);
        }
    }

    /* Clear all interrupts */
    vmm_out_le16((void *)(port->base + UART_PL011_ICR), data);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief PL011 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送 FIFO 是否可写，可写则写入；FIFO 满时提前退出，
 *          因此返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct pl011_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写入 FIFO 的字节数
 */

static uint32_t pl011_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t           i;
    struct pl011_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!pl011_lowlevel_can_putc(port->base)) {
            break;
        }

        pl011_lowlevel_putc(port->base, src[i]);
    }

    return i;
}

/**
 * @brief PL011 驱动 probe：解析设备树并初始化串口
 *
 * @details 实现要点：
 *          1. 分配 struct pl011_port，申请寄存器映射；
 *          2. 读取 "baudrate" 属性，缺失时默认 115200；
 *          3. 读取输入时钟频率，失败则置 skip_baudrate_config 跳过分频配置；
 *          4. 解析并注册中断，调用 pl011_lowlevel_init 完成底层初始化；
 *          5. 以 256 字节接收 FIFO 创建串口框架实例，保存到 dev->private；
 *          6. 使能 RXIM/RTIM 接收中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 PL011 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 */

static int pl011_driver_probe(vmm_device_t *dev)
{
    int                rc;
    bool               skip_baudrate_config = FALSE;
    struct pl011_port *port;

    port = vmm_zalloc(sizeof(struct pl011_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "PL011 UART");

    if (rc) {
        goto free_port;
    }

    if (vmm_device_tree_read_u32(dev->of_node, "baudrate", &port->baudrate)) {
        port->baudrate = 115200;
    }

    rc = vmm_device_tree_clock_frequency(dev->of_node, &port->input_clock);

    if (rc) {
        skip_baudrate_config = TRUE;
    }

    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, pl011_irq_handler, port))) {
        goto free_reg;
    }

    /* Call low-level init function */
    pl011_lowlevel_init(port->base, skip_baudrate_config, port->baudrate, port->input_clock);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, pl011_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Unmask Rx Interrupt */
    port->mask |= (UART_PL011_IMSC_RXIM | UART_PL011_IMSC_RTIM);
    vmm_out_le16((void *)(port->base + UART_PL011_IMSC), port->mask);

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
 * @brief PL011 驱动 remove：关闭中断并释放资源
 *
 * @details 屏蔽 RX 接收中断后，依次销毁串口框架实例、注销中断、
 *          释放寄存器映射与端口结构，并把 dev->private 置空。
 *
 * @param[in] dev 设备模型中的 PL011 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int pl011_driver_remove(vmm_device_t *dev)
{
    struct pl011_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Mask RX interrupts */
    port->mask &= ~(UART_PL011_IMSC_RXIM | UART_PL011_IMSC_RTIM);
    vmm_out_le16((void *)(port->base + UART_PL011_IMSC), port->mask);

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid pl011_devid_table[] = {
    {.compatible = "arm,pl011"},
    {/* end of list */},
};

static vmm_driver_t pl011_driver = {
    .name        = "pl011_serial",
    .match_table = pl011_devid_table,
    .probe       = pl011_driver_probe,
    .remove      = pl011_driver_remove,
};

/**
 * @brief 模块初始化：注册 PL011 设备驱动
 *
 * @details 以 compatible = "arm,pl011" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init pl011_driver_init(void)
{
    return vmm_device_driver_register_driver(&pl011_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit pl011_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&pl011_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
