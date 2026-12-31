/**
 * Copyright (c) 2024 Xu, Zefan.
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
 * @file xlnx-uartlite.c
 * @author Xu, Zefan (ceba_robot@outlook.com)
 * @brief source file for xlinx uartlite driver.
 */

#include <drv/serial.h>
#include <drv/serial/xlnx-uartlite.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "Xlinx uartlite driver"
#define MODULE_AUTHOR    "Xu, Zefan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      xlnx_uartlite_driver_init
#define MODULE_EXIT      xlnx_uartlite_driver_exit

/**
 * @brief 查询 Xilinx UART Lite 接收 FIFO 是否有数据
 *
 * @details 读状态寄存器 STAT，检查 RX_FIFO_VALID_DATA 位。
 *
 * @param[in] regs 控制器寄存器块指针
 *
 * @return 有数据返回 TRUE，否则 FALSE
 */

bool xlnx_uartlite_lowlevel_can_getc(struct xlnx_uartlite *regs)
{
    if (vmm_readl((void *)&regs->stat_reg) & UARTLITE_STAT_RX_FIFO_VALID_DATA) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 阻塞地从 UART Lite 读取一个字节
 *
 * @details 自旋等待接收 FIFO 非空，然后读 RX FIFO 寄存器并截断为 8 位。
 *
 * @param[in] regs 控制器寄存器块指针
 *
 * @return 读到的字节
 */

uint8_t xlnx_uartlite_lowlevel_getc(struct xlnx_uartlite *regs)
{
    /* Wait until there is data in the FIFO */
    while (!xlnx_uartlite_lowlevel_can_getc(regs)) {
    }

    /* Read IO register */
    return (uint8_t)vmm_readl((void *)(&regs->rx_fifo));
}

/**
 * @brief 查询 UART Lite 发送 FIFO 是否可写
 *
 * @details 读状态寄存器 STAT，检查 TX_FIFO_FULL 位。
 *
 * @param[in] reg 控制器寄存器块指针
 *
 * @return 未满返回 TRUE，已满返回 FALSE
 */

bool xlnx_uartlite_lowlevel_can_putc(struct xlnx_uartlite *reg)
{
    if (vmm_readl(&reg->stat_reg) & UARTLITE_STAT_TX_FIFO_FULL) {
        return FALSE;
    }

    return TRUE;
}

/**
 * @brief 阻塞地向 UART Lite 写入一个字节
 *
 * @details 自旋等待发送 FIFO 未满，然后把 ch 写入 TX FIFO 寄存器。
 *
 * @param[in] reg 控制器寄存器块指针
 * @param[in] ch 待发送字节
 */

void xlnx_uartlite_lowlevel_putc(struct xlnx_uartlite *reg, uint8_t ch)
{
    /* Wait until tx FIFO is not full */
    while (!xlnx_uartlite_lowlevel_can_putc(reg)) {
    }

    /* Send the character */
    vmm_writel(ch, (void *)&reg->tx_fifo);
}

/**
 * @brief UART Lite 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送 FIFO 是否已满，未满则写入；已满时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct xlnx_uartlite_priv）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写入 FIFO 的字节数
 */

static uint32_t xlnx_uartlite_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t                   i;
    struct xlnx_uartlite_priv *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!xlnx_uartlite_lowlevel_can_putc(port->regs)) {
            break;
        }

        xlnx_uartlite_lowlevel_putc(port->regs, src[i]);
    }

    return i;
}

/**
 * @brief 初始化 Xilinx UART Lite 控制器
 *
 * @details 向控制寄存器写入 RST_RX_FIFO 与 RST_TX_FIFO，复位收发 FIFO；
 *          默认配置下中断使能位未置位。
 *
 * @param[in] port 端口私有结构，提供寄存器基址
 */

void xlnx_uartlite_lowlevel_init(struct xlnx_uartlite_priv *port)
{
    struct xlnx_uartlite *regs = port->regs;

    /* RX/TX reset, disable interrupt */
    vmm_writel(UARTLITE_CTRL_RST_RX_FIFO | UARTLITE_CTRL_RST_TX_FIFO, (void *)&regs->ctrl_reg);
}

/**
 * @brief UART Lite 中断处理程序
 *
 * @details 只要接收 FIFO 中仍有有效数据，就循环取出字节并通过 serial_rx
 *          投递给串口框架。UART Lite 的中断在 FIFO 读空后自动撤销，
 *          无需写清除寄存器。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] pdev 指向 struct xlnx_uartlite_priv
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t xlnx_uartlite_irq_handler(int irq_no, void *pdev)
{
    uint8_t                    ch;
    struct xlnx_uartlite_priv *port = (struct xlnx_uartlite_priv *)pdev;
    struct xlnx_uartlite      *regs = port->regs;

    /* Handle RX interrupt */
    while (xlnx_uartlite_lowlevel_can_getc(regs)) {
        ch = xlnx_uartlite_lowlevel_getc(regs);
        serial_rx(port->p, &ch, 1);
    }

    return VMM_IRQ_HANDLED;
}

/**
 * @brief UART Lite 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射；
 *          2. 解析并注册中断；
 *          3. 调用底层初始化复位收发 FIFO；
 *          4. 以 256 字节接收 FIFO 创建串口实例并保存到 dev->private。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 UART Lite 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 *
 * @note 使能中断的 vmm_writel 调用被注释掉，控制寄存器的中断使能位始终
 *       未置位，接收中断实际不会触发。
 */

static int xlnx_uartlite_driver_probe(vmm_device_t *dev)
{
    int                        rc;
    struct xlnx_uartlite_priv *port;

    port = vmm_zalloc(sizeof(struct xlnx_uartlite_priv));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, (virtual_addr_t *)&port->regs, 0, "Xilinx uartlite");

    if (rc) {
        goto free_port;
    }

    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, xlnx_uartlite_irq_handler, port))) {
        goto free_reg;
    }

    /* Call low-level init function */
    xlnx_uartlite_lowlevel_init(port);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, xlnx_uartlite_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Enable Interrupt */
    /* vmm_writel(UARTLITE_CTRL_ENABLE_INTR, (void *)&port->regs->ctrl_reg); */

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
 * @brief UART Lite 驱动 remove
 *
 * @details 依次销毁串口实例、注销中断、释放寄存器映射与端口结构，
 *          并把 dev->private 置空。关闭中断的写操作同样被注释掉。
 *
 * @param[in] dev 设备模型中的 UART Lite 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int xlnx_uartlite_driver_remove(vmm_device_t *dev)
{
    struct xlnx_uartlite_priv *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Disable interrupts */
    /* vmm_writel(0, (void *)&port->regs->ctrl_reg); */

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)port->regs, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid xlnx_uartlite_devid_table[] = {
    {.compatible = "xilinx,uartlite"},
    {.compatible = "xlnx,opb-uartlite-1.00.b"},
    {.compatible = "xlnx,xps-uartlite-1.00.a"},
    {/* end of list */},
};

static vmm_driver_t xlnx_uartlite_driver = {
    .name        = "xlnx_uartlite",
    .match_table = xlnx_uartlite_devid_table,
    .probe       = xlnx_uartlite_driver_probe,
    .remove      = xlnx_uartlite_driver_remove,
};

/**
 * @brief 模块初始化：注册 UART Lite 设备驱动
 *
 * @details 匹配表包含 "xilinx,uartlite"、"xlnx,opb-uartlite-1.00.b" 与
 *          "xlnx,xps-uartlite-1.00.a" 三种 compatible。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init xlnx_uartlite_driver_init(void)
{
    return vmm_device_driver_register_driver(&xlnx_uartlite_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit xlnx_uartlite_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&xlnx_uartlite_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
