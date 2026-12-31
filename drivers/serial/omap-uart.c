/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file omap-uart.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief source file for OMAP UART serial port driver.
 */

#include <drv/serial.h>
#include <drv/serial/omap-uart.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>

#define MODULE_DESC      "OMAP UART Driver"
#define MODULE_AUTHOR    "Sukanto Ghosh"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (SERIAL_IPRIORITY + 1)
#define MODULE_INIT      omap_uart_driver_init
#define MODULE_EXIT      omap_uart_driver_exit

struct omap_uart_port {
    struct serial *p;
    virtual_addr_t base;
    bool           skip_baudrate_config;
    uint32_t       baudrate;
    uint32_t       input_clock;
    uint32_t       reg_shift;
    uint32_t       irq;
    uint32_t       lcr;
    uint32_t       mcr;
    uint32_t       ier;
    uint32_t       fcr;
    uint32_t       efr;
};

#define omap_serial_in(reg)       (vmm_in_8((uint8_t *)REG_##reg(base, 1 << reg_shift)))
#define omap_serial_out(reg, val) vmm_out_8((uint8_t *)REG_##reg(base, 1 << reg_shift), (val))

/**
 * @brief 查询 OMAP UART 接收 FIFO 是否有数据
 *
 * @details 读线路状态寄存器 LSR，检查 DR（数据就绪）位。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] reg_shift 寄存器间距的对数（访问步长为 1 << reg_shift）
 *
 * @return 有数据返回 TRUE，否则 FALSE
 */

bool omap_uart_lowlevel_can_getc(virtual_addr_t base, uint32_t reg_shift)
{
    if (omap_serial_in(UART_LSR) & UART_LSR_DR) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 阻塞地从 OMAP UART 读取一个字节
 *
 * @details 自旋等待接收数据就绪，然后读 RBR 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] reg_shift 寄存器间距的对数
 *
 * @return 读到的字节
 */

uint8_t omap_uart_lowlevel_getc(virtual_addr_t base, uint32_t reg_shift)
{
    while (!omap_uart_lowlevel_can_getc(base, reg_shift)) {
    }

    return (omap_serial_in(UART_RBR));
}

#define BOTH_EMPTY (UART_LSR_TEMT | UART_LSR_THRE)

/**
 * @brief 查询 OMAP UART 发送通路是否可写
 *
 * @details 读 LSR，要求 TEMT（发送器空）与 THRE（发送保持寄存器空）
 *          两位同时置位才认为可写。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] reg_shift 寄存器间距的对数
 *
 * @return 两位均置位返回 TRUE，否则 FALSE
 */

bool omap_uart_lowlevel_can_putc(virtual_addr_t base, uint32_t reg_shift)
{
    if ((omap_serial_in(UART_LSR) & BOTH_EMPTY) == BOTH_EMPTY) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 阻塞地向 OMAP UART 写入一个字节
 *
 * @details 自旋等待发送通路可写，然后把 ch 写入 THR 寄存器。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] reg_shift 寄存器间距的对数
 * @param[in] ch 待发送字节
 */

void omap_uart_lowlevel_putc(virtual_addr_t base, uint32_t reg_shift, uint8_t ch)
{
    while (!omap_uart_lowlevel_can_putc(base, reg_shift)) {
    }

    omap_serial_out(UART_THR, ch);
}

/**
 * @brief 初始化 OMAP UART 控制器
 *
 * @details 实现要点：
 *          1. 按 bdiv = input_clock / (16 * baudrate) 预计算分频值；
 *          2. 清 IER，把 MDR1 设为禁用模式后进入配置模式 A，清 DLL/DLM，
 *             再恢复 LCR 为 0；
 *          3. 清 MCR，写 FCR 使能 FIFO 并清空收发 FIFO；
 *          4. 进入配置模式 B，skip_baudrate_config 为 FALSE 时写入
 *             DLL/DLM 分频值；
 *          5. LCR 设为 8 位字长，最后把 MDR1 设为 16x 模式。
 *
 * @param[in] base UART 寄存器基址（虚拟地址）
 * @param[in] reg_shift 寄存器间距的对数
 * @param[in] skip_baudrate_config 是否跳过波特率分频配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock 输入时钟频率
 */

void omap_uart_lowlevel_init(virtual_addr_t base, uint32_t reg_shift, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock)
{
    uint16_t bdiv;
    bdiv = udiv32(input_clock, (16 * baudrate));

    /* clear interrupt enable reg */
    omap_serial_out(UART_IER, 0);

    /* set mode select to disabled before dll/dlh */
    omap_serial_out(UART_OMAP_MDR1, UART_OMAP_MDR1_DISABLE);
    omap_serial_out(UART_LCR, UART_LCR_CONF_MODE_A);
    omap_serial_out(UART_DLL, 0);
    omap_serial_out(UART_DLM, 0);
    omap_serial_out(UART_LCR, 0);

    /* no modem control DTR RTS */
    omap_serial_out(UART_MCR, 0);

    /* enable FIFO */
    omap_serial_out(UART_FCR, UART_FCR_R_TRIG_00 | UART_FCR_T_TRIG_00 | UART_FCR_CLEAR_XMIT | UART_FCR_CLEAR_RCVR | UART_FCR_ENABLE_FIFO);

    /* set baudrate divisor */
    omap_serial_out(UART_LCR, UART_LCR_CONF_MODE_B);

    if (!skip_baudrate_config) {
        omap_serial_out(UART_DLL, bdiv & 0xFF);
        omap_serial_out(UART_DLM, (bdiv >> 8) & 0xFF);
    }

    omap_serial_out(UART_LCR, UART_LCR_WLEN8);

    /* set mode select to 16x mode  */
    omap_serial_out(UART_OMAP_MDR1, UART_OMAP_MDR1_16X_MODE);
}

#undef omap_serial_in
#undef omap_serial_out
#define omap_serial_in(port, reg)       (vmm_in_8((uint8_t *)REG_##reg(port->base, 1 << port->reg_shift)))
#define omap_serial_out(port, reg, val) vmm_out_8((uint8_t *)REG_##reg(port->base, 1 << port->reg_shift), (val))

/**
 * @brief 配置 OMAP UART 的软件流控字符
 *
 * @details 在配置模式 B 下读 EFR，清除 ECB 位后写入 XON1 = 0x11、
 *          XOFF1 = 0x13；随后把 EFR 的软件流控位按 OMAP_UART_SW_CLR 清零
 *          （启用 IXON/IXOFF 的代码被 \#if 0 注释掉，因此当前仅清除而不
 *          开启），置 SCD 位启用特殊字符功能；期间通过 MCR 的 TCRTLR
 *          位配合 LCR 切换寄存器页，最后恢复原始 LCR。
 *
 * @param[in,out] port 端口私有结构，lcr/efr/mcr 字段被读写
 */

void uart_configure_xonxoff(struct omap_uart_port *port)
{
    uint16_t efr;

    port->lcr = omap_serial_in(port, UART_LCR);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);
    port->efr = omap_serial_in(port, UART_EFR);
    omap_serial_out(port, UART_EFR, port->efr & ~UART_EFR_ECB);

    omap_serial_out(port, UART_XON1, 0x11);
    omap_serial_out(port, UART_XOFF1, 0x13);

    /* clear SW control mode bits */
    efr = port->efr;
    efr &= OMAP_UART_SW_CLR;

#if 0 /* Enable if required */
    /*
     * IXON Flag:
     * Enable XON/XOFF flow control on output.
     * Transmit XON1, XOFF1
     */
    efr |= OMAP_UART_SW_TX;

    /*
     * IXOFF Flag:
     * Enable XON/XOFF flow control on input.
     * Receiver compares XON1, XOFF1.
     */
    efr |= OMAP_UART_SW_RX;
#endif

    omap_serial_out(port, UART_EFR, port->efr | UART_EFR_ECB);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_A);

    port->mcr = omap_serial_in(port, UART_MCR);
    omap_serial_out(port, UART_MCR, port->mcr | UART_MCR_TCRTLR);

    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);
    omap_serial_out(port, UART_TI752_TCR, OMAP_UART_TCR_TRIG);
    /* Enable special char function UARTi.EFR_REG[5] and
     * load the new software flow control mode IXON or IXOFF
     * and restore the UARTi.EFR_REG[4] ENHANCED_EN value.
     */
    omap_serial_out(port, UART_EFR, efr | UART_EFR_SCD);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_A);

    omap_serial_out(port, UART_MCR, port->mcr & ~UART_MCR_TCRTLR);
    omap_serial_out(port, UART_LCR, port->lcr);
}

/**
 * @brief 对 OMAP UART 做完整的启动配置
 *
 * @details 依次完成：清空并关闭 FIFO、读取 LSR/RBR/IIR/MSR 清除残留中断
 *          状态、设置 8 位字长、使能 RLSI/RDI 中断并打开模块级唤醒、
 *          配置 FIFO 触发级别、在配置模式下把 DLL/DLM 置 0 并保存/恢复
 *          EFR 与 MCR，skip_baudrate_config 为 FALSE 时重新写分频值，
 *          最后把 MDR1 切到 16x 模式并调用 uart_configure_xonxoff。
 *
 * @param[in,out] port 端口私有结构，ier/fcr/efr/mcr 被更新
 *
 * @return 恒为 VMM_OK
 */

static int omap_uart_startup_configure(struct omap_uart_port *port)
{
    uint16_t bdiv, cval;

    /*
     * Clear the FIFO buffers and disable them.
     */
    omap_serial_out(port, UART_FCR, UART_FCR_ENABLE_FIFO);
    omap_serial_out(port, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR | UART_FCR_CLEAR_XMIT);
    omap_serial_out(port, UART_FCR, 0);

    /*
     * Clear the interrupt registers.
     */
    (void)omap_serial_in(port, UART_LSR);

    if (omap_serial_in(port, UART_LSR) & UART_LSR_DR) {
        (void)omap_serial_in(port, UART_RBR);
    }

    (void)omap_serial_in(port, UART_IIR);
    (void)omap_serial_in(port, UART_MSR);

    cval = UART_LCR_WLEN8;

    /*
     * Now, initialize the UART
     */
    omap_serial_out(port, UART_LCR, cval);

    /*
     * Finally, enable interrupts
     */
    port->ier = UART_IER_RLSI | UART_IER_RDI;
    omap_serial_out(port, UART_IER, port->ier);

    /* Enable module level wake port */
    omap_serial_out(port, UART_OMAP_WER, OMAP_UART_WER_MOD_WKUP);

    port->fcr = UART_FCR_R_TRIG_01 | UART_FCR_T_TRIG_01 | UART_FCR_ENABLE_FIFO;

    port->ier &= ~UART_IER_MSI;

    omap_serial_out(port, UART_IER, port->ier);
    omap_serial_out(port, UART_LCR, cval); /* reset DLAB */

    /* FCR can be changed only when the
     * baud clock is not running
     * DLL_REG and DLH_REG set to 0.
     */
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_A);
    omap_serial_out(port, UART_DLL, 0);
    omap_serial_out(port, UART_DLM, 0);
    omap_serial_out(port, UART_LCR, 0);

    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);

    port->efr = omap_serial_in(port, UART_EFR);
    omap_serial_out(port, UART_EFR, port->efr | UART_EFR_ECB);

    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_A);
    port->mcr = omap_serial_in(port, UART_MCR);
    omap_serial_out(port, UART_MCR, port->mcr | UART_MCR_TCRTLR);

    /* FIFO ENABLE, DMA MODE */
    omap_serial_out(port, UART_FCR, port->fcr);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);

    omap_serial_out(port, UART_EFR, port->efr);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_A);
    omap_serial_out(port, UART_MCR, port->mcr);

    /* Protocol, Baud Rate, and Interrupt Settings */

    omap_serial_out(port, UART_OMAP_MDR1, UART_OMAP_MDR1_DISABLE);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);

    port->efr = omap_serial_in(port, UART_EFR);
    omap_serial_out(port, UART_EFR, port->efr | UART_EFR_ECB);

    omap_serial_out(port, UART_LCR, 0);
    omap_serial_out(port, UART_IER, 0);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);

    if (!port->skip_baudrate_config) {
        bdiv = udiv32(port->input_clock, (16 * port->baudrate));
        omap_serial_out(port, UART_DLL, bdiv & 0xff); /* LS of divisor */
        omap_serial_out(port, UART_DLM, bdiv >> 8);   /* MS of divisor */
    }

    omap_serial_out(port, UART_LCR, 0);
    omap_serial_out(port, UART_IER, port->ier);
    omap_serial_out(port, UART_LCR, UART_LCR_CONF_MODE_B);

    omap_serial_out(port, UART_EFR, port->efr);
    omap_serial_out(port, UART_LCR, cval);

    omap_serial_out(port, UART_OMAP_MDR1, UART_OMAP_MDR1_16X_MODE);

    omap_serial_out(port, UART_MCR, port->mcr);

    uart_configure_xonxoff(port);

    return VMM_OK;
}

/**
 * @brief OMAP UART 中断处理程序
 *
 * @details 读 IIR：若为 NO_INT 直接返回 VMM_IRQ_NONE。随后读 LSR，
 *          当 IIR 指示接收相关中断（RLSI/RTO/RDI）且 DR 置位时，循环读
 *          RBR 并通过 serial_rx 投递，直到无数据且无溢出；最后重写 IER
 *          并返回 VMM_IRQ_HANDLED。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] dev 指向 struct omap_uart_port
 *
 * @return VMM_IRQ_HANDLED 或 VMM_IRQ_NONE
 *
 * @note 当 LSR 报告 OE/PE/BI/FE 等错误位但 DR 未置位时，错误分支是一个
 *       空的 for(;;) 死循环，会令 CPU 卡死在该中断中。
 */

static vmm_irq_return_t omap_uart_irq_handler(int irq_no, void *dev)
{
    uint16_t               iir, lsr;
    struct omap_uart_port *port = (struct omap_uart_port *)dev;

    iir                         = omap_serial_in(port, UART_IIR);

    if (iir & UART_IIR_NO_INT) {
        return VMM_IRQ_NONE;
    }

    lsr = omap_serial_in(port, UART_LSR);

    /* Handle RX FIFO not empty */
    if (iir & (UART_IIR_RLSI | UART_IIR_RTO | UART_IIR_RDI)) {
        if (lsr & UART_LSR_DR) {
            do {
                uint8_t ch = omap_serial_in(port, UART_RBR);
                serial_rx(port->p, &ch, 1);
            } while (omap_serial_in(port, UART_LSR) & (UART_LSR_DR | UART_LSR_OE));
        } else if (lsr & (UART_LSR_OE | UART_LSR_PE | UART_LSR_BI | UART_LSR_FE)) {
            for (;;) {
            }
        }
    }

    omap_serial_out(port, UART_IER, port->ier);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief OMAP UART 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送通路是否可写，可写则写入；不可写时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct omap_uart_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写出的字节数
 */

static uint32_t omap_uart_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t               i;
    struct omap_uart_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!omap_uart_lowlevel_can_putc(port->base, port->reg_shift)) {
            break;
        }

        omap_uart_lowlevel_putc(port->base, port->reg_shift, src[i]);
    }

    return i;
}

/**
 * @brief OMAP UART 驱动 probe
 *
 * @details 实现要点：
 *          1. 分配端口结构并申请寄存器映射；
 *          2. 读取 "reg-shift"（默认 0）与 "baudrate"（默认 115200）；
 *             读取输入时钟失败时置 skip_baudrate_config；
 *          3. 调用 omap_uart_startup_configure 完成寄存器级启动配置；
 *          4. 解析并注册中断，以 256 字节接收 FIFO 创建串口实例；
 *          5. 保存 dev->private 并使能 RDI/RLSI 接收中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 OMAP UART 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 */

static int omap_uart_driver_probe(vmm_device_t *dev)
{
    int                    rc;
    struct omap_uart_port *port;

    port = vmm_zalloc(sizeof(struct omap_uart_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "omap-uart");

    if (rc) {
        goto free_port;
    }

    if (vmm_device_tree_read_u32(dev->of_node, "reg-shift", &port->reg_shift)) {
        port->reg_shift = 0;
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

    omap_uart_startup_configure(port);

    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, omap_uart_irq_handler, port))) {
        goto free_reg;
    }

    /* Create Serial Port */
    port->p = serial_create(dev, 256, omap_uart_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Unmask Rx interrupt */
    port->ier |= (UART_IER_RDI | UART_IER_RLSI);
    omap_serial_out(port, UART_IER, port->ier);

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
 * @brief OMAP UART 驱动 remove
 *
 * @details 先清除 IER 中的 RDI/RLSI 位屏蔽接收中断，再依次销毁串口实例、
 *          注销中断、释放寄存器映射与端口结构，并把 dev->private 置空。
 *
 * @param[in] dev 设备模型中的 OMAP UART 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int omap_uart_driver_remove(vmm_device_t *dev)
{
    struct omap_uart_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Mask Rx interrupt */
    port->ier &= ~(UART_IER_RDI | UART_IER_RLSI);
    omap_serial_out(port, UART_IER, port->ier);

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid omap_uart_devid_table[] = {
    {.compatible = "st16654"},
    {/* end of list */},
};

static vmm_driver_t omap_uart_driver = {
    .name        = "omap_uart_serial",
    .match_table = omap_uart_devid_table,
    .probe       = omap_uart_driver_probe,
    .remove      = omap_uart_driver_remove,
};

/**
 * @brief 模块初始化：注册 OMAP UART 设备驱动
 *
 * @details 以 compatible = "st16654" 匹配表注册 vmm_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init omap_uart_driver_init(void)
{
    return vmm_device_driver_register_driver(&omap_uart_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit omap_uart_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&omap_uart_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
