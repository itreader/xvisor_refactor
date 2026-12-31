/**
 * Copyright (c) 2013 Jean-Christophe Dubois.
 * All rights reserved.
 *
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * to allow a full UART initialization without the need of a bootloader.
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
 * @file imx-uart.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief source file for imx serial port driver.
 *
 * based on linux/drivers/tty/serial/imx.c
 *
 *  Driver for Motorola IMX serial ports
 *
 *  Based on drivers/char/serial.c, by Linus Torvalds, Theodore Ts'o.
 *
 *  Author: Sascha Hauer <sascha@saschahauer.de>
 *  Copyright (C) 2004 Pengutronix
 *
 *  Copyright (C) 2009 emlix GmbH
 *  Author: Fabian Godehardt (added IrDA support for iMX)
 *
 * The original source is licensed under GPL.
 */

#include <drv/clk.h>
#include <drv/serial.h>
#include <drv/serial/imx-uart.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "IMX Serial Driver"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      imx_driver_init
#define MODULE_EXIT      imx_driver_exit

/*
 * This determines how often we check the modem status signals
 * for any change.  They generally aren't connected to an IRQ
 * so we have to poll them.  We also check immediately before
 * filling the TX fifo incase CTS has been dropped.
 */
#define MCTRL_TIMEOUT    (250 * HZ / 1000)

struct imx_port {
    struct serial *p;
    virtual_addr_t base;
    bool           skip_baudrate_config;
    uint32_t       baudrate;
    uint32_t       input_clock;
    uint32_t       irq;
    uint16_t       mask;
};

/**
 * @brief 查询 i.MX UART 接收 FIFO 是否有数据
 *
 * @details 读 UTS 寄存器，检查 RXEMPTY 位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 有数据返回 TRUE；RXEMPTY 置位返回 FALSE
 */

bool imx_lowlevel_can_getc(virtual_addr_t base)
{
    uint32_t status = vmm_readl((void *)(base + IMX21_UTS));

    if (status & UTS_RXEMPTY) {
        return FALSE;
    } else {
        return TRUE;
    }
}

/**
 * @brief 阻塞地从 i.MX UART 读取一个字节
 *
 * @details 自旋等待接收 FIFO 非空，然后读 URXD0 寄存器并截断为 8 位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 读到的字节
 */

uint8_t imx_lowlevel_getc(virtual_addr_t base)
{
    uint8_t data;

    /* Wait until there is data in the FIFO */
    while (!imx_lowlevel_can_getc(base)) {
    }

    data = vmm_readl((void *)(base + URXD0));

    return data;
}

/**
 * @brief 查询 i.MX UART 发送 FIFO 是否可写
 *
 * @details 读 UTS 寄存器，检查 TXFULL 位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 *
 * @return 未满返回 TRUE；TXFULL 置位返回 FALSE
 */

bool imx_lowlevel_can_putc(virtual_addr_t base)
{
    uint32_t status = vmm_readl((void *)(base + IMX21_UTS));

    if (status & UTS_TXFULL) {
        return FALSE;
    } else {
        return TRUE;
    }
}

/**
 * @brief 阻塞地向 i.MX UART 写入一个字节
 *
 * @details 自旋等待发送 FIFO 未满，然后把 ch 写入 URTX0 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] ch 待发送字节
 */

void imx_lowlevel_putc(virtual_addr_t base, uint8_t ch)
{
    /* Wait until there is space in the FIFO */
    while (!imx_lowlevel_can_putc(base)) {
    }

    /* Send the character */
    vmm_writel(ch, (void *)(base + URTX0));
}

/**
 * @brief 初始化 i.MX UART 控制器
 *
 * @details 实现要点：
 *          1. 若 UCR1 的 UARTEN 已置位（通常是 bootloader 用于早期打印的
 *             串口），先等待 TX 发送完成（UTS_TXEMPTY 与 USR2_TXDC）；
 *          2. 清除 UARTEN 关闭 UART，清 UCR2 中的 ATEN/ESCI/RTSEN，配置为
 *             8N1 并置 IRTS 忽略 RTS 流控；
 *          3. 清除 UCR3/UCR4 中的各类中断使能位，UFCR 设置 RX FIFO 触发
 *             级别为 1；
 *          4. skip_baudrate_config 为 FALSE 时，把参考时钟 2 分频后用
 *             UBIR = baudrate / 100 - 1、UBMR = clk / 1600 - 1 配置波特率；
 *          5. 最后置 UARTEN，并在 UCR2 中置 SRST/RXEN/TXEN 使能收发与
 *             FIFO 复位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] skip_baudrate_config 是否跳过波特率寄存器配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock 输入时钟频率
 */

void imx_lowlevel_init(virtual_addr_t base, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t temp = vmm_readl((void *)(base + UCR1));
    uint32_t divider;

    /* The already enabled uart should be the one used for early prints */
    if (temp & UCR1_UARTEN) {
        while (!(vmm_readl((void *)(base + IMX21_UTS)) & UTS_TXEMPTY)) {
        }

        /* Wait for the TX to be totally complete */
        while (!(vmm_readl((void *)(base + USR2)) & USR2_TXDC)) {
        }
    }

    temp = vmm_readl((void *)(base + UCR1));

    /* First, disable everything */
    temp &= ~UCR1_UARTEN;
    vmm_writel(temp, (void *)base + UCR1);

    /* disable all UCR2 related interrupts */
    temp = vmm_readl((void *)(base + UCR2));
    temp &= ~(UCR2_ATEN | UCR2_ESCI | UCR2_RTSEN);
    /* Set to 8N1 */
    temp = (temp & ~(UCR2_PREN | UCR2_STPB)) | UCR2_WS;
    /* Ignore RTS */
    temp |= UCR2_IRTS;
    vmm_writel(temp, (void *)(base + UCR2));

    /* disable all UCR3 related interrupts */
    temp = vmm_readl((void *)(base + UCR3));
    vmm_writel(
        temp & ~(UCR3_RXDSEN | UCR3_DTREN | UCR3_FRAERREN | UCR3_TIMEOUTEN | UCR3_AIRINTEN | UCR3_AWAKEN | UCR3_DTRDEN), (void *)(base + UCR3));

    /* disable all UCR4 related interrupts */
    temp = vmm_readl((void *)(base + UCR4));
    vmm_writel(temp & ~(UCR4_DREN | UCR4_TCEN | UCR4_ENIRI | UCR4_WKEN | UCR4_BKEN | UCR4_OREN), (void *)(base + UCR4));

    /* trigger interrupt when there is 1 by in the RXFIFO */
    temp = vmm_readl((void *)(base + UFCR));
    vmm_writel((temp & 0xFFC0) | 1, (void *)(base + UFCR));

    if (!skip_baudrate_config) {
        /* Divide input clock by 2 */
        temp = vmm_readl((void *)(base + UFCR)) & ~UFCR_RFDIV;
        vmm_writel(temp | UFCR_RFDIV_REG(2), (void *)(base + UFCR));
        input_clock /= 2;

        divider = udiv32(baudrate, 100) - 1;
        vmm_writel(divider, (void *)(base + UBIR));
        /* UBMR = Ref Freq / (16 * baudrate) * (UBIR + 1) - 1 */
        /* As UBIR = baudrate / 100 - 1, UBMR = Ref Freq / (16 * 100) - 1 */
        temp = udiv32(input_clock, 16 * 100) - 1;
        vmm_writel(temp, (void *)(base + UBMR));
    }

    /* enable the UART */
    temp = UCR1_UARTEN;
    vmm_writel(temp, (void *)(base + UCR1));

    /* Enable FIFOs */
    temp = vmm_readl((void *)(base + UCR2));
    vmm_writel(temp | UCR2_SRST | UCR2_RXEN | UCR2_TXEN, (void *)(base + UCR2));
}

/**
 * @brief 关闭发送中断
 *
 * @details 清除 UCR1 中的 TRDYEN 位并写回，使发送就绪不再产生中断。
 *
 * @param[in,out] port 端口私有结构，mask 字段被更新
 */

static void imx_txint(struct imx_port *port)
{
    port->mask &= ~UCR1_TRDYEN;
    vmm_writel(port->mask, (void *)port->base + UCR1);
}

/**
 * @brief 排空接收 FIFO 并把数据交给串口框架
 *
 * @details 只要接收 FIFO 非空就取出一字节并通过 serial_rx 投递。
 *
 * @param[in] port 端口私有结构
 */

static void imx_rxint(struct imx_port *port)
{
    while (imx_lowlevel_can_getc(port->base)) {
        uint8_t ch = imx_lowlevel_getc(port->base);
        serial_rx(port->p, &ch, 1);
    }
}

/**
 * @brief 处理 RTS 状态变化中断（空实现）
 *
 * @details 驱动不跟踪硬件流控 RTS 线的状态，没有动作可做。
 *
 * @param[in] port UART 端口，未使用
 */
static void imx_rtsint(struct imx_port *port) {}

/**
 * @brief i.MX UART 中断处理程序
 *
 * @details 读 USR1：
 *          1. RRDY 置位时调用 imx_rxint 收取数据；
 *          2. TRDY 置位且已使能 TXMPTYEN 时调用 imx_txint 关闭发送中断；
 *          3. RTSD 置位时调用 imx_rtsint（空实现）；
 *          4. 最后把校验错误、帧错误、超时、唤醒等状态位写回 USR1 清除。
 *
 * @param[in] irq 中断号（本实现未使用）
 * @param[in] dev_id 指向 struct imx_port
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t imx_irq_handler(int irq, void *dev_id)
{
    struct imx_port *port = dev_id;
    uint32_t         sts;

    sts = vmm_readl((void *)port->base + USR1);

    if (sts & USR1_RRDY) {
        imx_rxint(port);
    }

    if ((sts & USR1_TRDY) && (port->mask & UCR1_TXMPTYEN)) {
        imx_txint(port);
    }

    if (sts & USR1_RTSD) {
        imx_rtsint(port);
    }

    sts &= USR1_PARITYERR | USR1_RTSD | USR1_ESCF | USR1_FRAMERR | USR1_TIMEOUT | USR1_AIRINT | USR1_AWAKE;

    if (sts) {
        vmm_writel(sts, (void *)port->base + USR1);
    }

    return VMM_IRQ_HANDLED;
}

/**
 * @brief i.MX UART 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送 FIFO 是否已满，未满则写入；已满时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct imx_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写入 FIFO 的字节数
 */

static uint32_t imx_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t         i;
    struct imx_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!imx_lowlevel_can_putc(port->base)) {
            break;
        }

        imx_lowlevel_putc(port->base, src[i]);
    }

    return i;
}

/**
 * @brief i.MX UART 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射，读取 "baudrate"（默认
 *             115200）与输入时钟，时钟缺失时置 skip_baudrate_config；
 *          2. 分别获取并使我能 ipg 与 uart 两个时钟；对 uart 时钟记录
 *             原频率后按设备树频率重新设置，设置失败报错并回退；
 *          3. 解析并注册中断，调用 imx_lowlevel_init 完成底层初始化；
 *          4. 以 256 字节接收 FIFO 创建串口实例，保存 dev->private；
 *          5. 置 RRDYEN 与 UARTEN、清 TRDYEN，打开接收中断。
 *          失败路径按逆序恢复时钟频率、关闭时钟、解映射并释放内存。
 *
 * @param[in] dev 设备模型中的 i.MX UART 设备
 *
 * @return 成功返回 0，否则为负错误码
 */

static int imx_driver_probe(vmm_device_t *dev)
{
    int              rc         = VMM_ERR_FAIL;
    struct clk      *clock_ipg  = NULL;
    struct clk      *clock_uart = NULL;
    struct imx_port *port       = NULL;
    uint64_t         old_rate   = 0;

    port                        = vmm_zalloc(sizeof(struct imx_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "i.MX UART");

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

    /* Setup clocks */
    clock_ipg  = of_clock_get(dev->of_node, 0);
    clock_uart = of_clock_get(dev->of_node, 1);

    if (!VMM_IS_ERR_OR_NULL(clock_ipg)) {
        rc = clock_prepare_enable(clock_ipg);

        if (rc) {
            goto free_reg;
        }
    }

    if (!VMM_IS_ERR_OR_NULL(clock_uart)) {
        rc = clock_prepare_enable(clock_uart);

        if (rc) {
            goto clock_disable_unprepare_ipg;
        }

        old_rate = clock_get_rate(clock_uart);

        if (clock_set_rate(clock_uart, port->input_clock)) {
            vmm_printf(
                "Could not set clock rate to %" PRId32 " Hz, "
                "actual rate: %lu Hz\n",
                port->input_clock, clock_get_rate(clock_uart));
            rc = VMM_ERR_RANGE;
            goto clock_disable_unprepare_uart;
        }
    }

    /* Register interrupt handler */
    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto clock_old_rate;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, imx_irq_handler, port))) {
        goto clock_old_rate;
    }

    /* Call low-level init function */
    imx_lowlevel_init(port->base, port->skip_baudrate_config, port->baudrate, port->input_clock);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, imx_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Unmask Rx, Mask Tx, and Enable UART */
    port->mask   = vmm_readl((void *)port->base + UCR1);
    port->mask |= (UCR1_RRDYEN | UCR1_UARTEN);
    port->mask &= ~(UCR1_TRDYEN);
    vmm_writel(port->mask, (void *)port->base + UCR1);

    return rc;

free_irq:
    vmm_host_irq_unregister(port->irq, port);
clock_old_rate:

    if (!VMM_IS_ERR_OR_NULL(clock_uart)) {
        if (old_rate) {
            clock_set_rate(clock_uart, old_rate);
        }
    }

clock_disable_unprepare_uart:

    if (!VMM_IS_ERR_OR_NULL(clock_uart)) {
        clock_disable_unprepare(clock_uart);
    }

clock_disable_unprepare_ipg:

    if (!VMM_IS_ERR_OR_NULL(clock_ipg)) {
        clock_disable_unprepare(clock_ipg);
    }

free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
free_port:
    vmm_free(port);
free_nothing:
    return rc;
}

/**
 * @brief i.MX UART 驱动 remove
 *
 * @details 依次销毁串口实例、注销中断、释放寄存器映射与端口结构，并把
 *          dev->private 置空。
 *
 * @param[in] dev 设备模型中的 i.MX UART 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 *
 * @note probe 中使能的 ipg/uart 时钟在 remove 中未关闭，会被泄漏。
 */

static int imx_driver_remove(vmm_device_t *dev)
{
    int              rc   = VMM_OK;
    struct imx_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return rc;
}

static struct vmm_device_tree_nodeid imx_devid_table[] = {
    {.compatible = "freescale,imx-uart"},
    {/* end of list */},
};

static vmm_driver_t imx_driver = {
    .name        = "imx_serial",
    .match_table = imx_devid_table,
    .probe       = imx_driver_probe,
    .remove      = imx_driver_remove,
};

/**
 * @brief 模块初始化：注册 i.MX UART 设备驱动
 *
 * @details 以 compatible = "freescale,imx-uart" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init imx_driver_init(void)
{
    return vmm_device_driver_register_driver(&imx_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit imx_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&imx_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
