/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file generic_default_terminal_early.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief arch generic default terminal early functions
 */

#include <arch_default_terminal.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_types.h>

/* 早期终端寄存器所在的页对齐缓冲区（非函数，Doxygen 会误解析，故用普通注释） */
uint8_t      __aligned(VMM_PAGE_SIZE) default_terminal_early_base[VMM_PAGE_SIZE];
/* 早期终端寄存器基址在缓冲区内的起始指针 */
static void *early_base = &default_terminal_early_base[CONFIG_ARCH_GENERIC_DEFTERM_EARLY_BASE_PA & VMM_PAGE_MASK];

#if defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_SBI)

#include <cpu_sbi.h>

/**
 * @brief 早期终端字符输出（通过 SBI 控制台）
 *
 * @param ch 待输出的字符
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    sbi_console_putchar((int)ch);
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_PL011)

#include <drv/serial/pl011.h>

/**
 * @brief 早期终端字符输出（PL011 串口）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送 FIFO 非满后写入数据寄存器，并等待发送器空闲。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    while (vmm_readl(early_base + UART_PL011_FR) & UART_PL011_FR_TXFF) {
    }

    vmm_writeb(ch, early_base + UART_PL011_DR);

    while (vmm_readl(early_base + UART_PL011_FR) & UART_PL011_FR_BUSY) {
    }
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_UART8250_8BIT)

#include <drv/serial/8250-uart.h>

/**
 * @brief 早期终端字符输出（8250/16550，8 位寄存器、1 字节对齐）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送保持寄存器空闲（THRE）后按字节写入发送数据寄存器。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    while (!(vmm_readb(early_base + UART_LSR_OFFSET) & UART_LSR_THRE)) {
    }

    vmm_writeb(ch, early_base + UART_THR_OFFSET);
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_UART8250_8BIT_4ALIGN)

#include <drv/serial/8250-uart.h>

/**
 * @brief 早期终端字符输出（8250/16550，8 位寄存器、4 字节对齐）
 *
 * @param ch 待输出的字符
 *
 * @details 寄存器偏移按 4 字节对齐左移 2 位访问。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    while (!(vmm_readb(early_base + (UART_LSR_OFFSET << 2)) & UART_LSR_THRE)) {
    }

    vmm_writeb(ch, early_base + (UART_THR_OFFSET << 2));
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_UART8250_32BIT)

#include <drv/serial/8250-uart.h>

/**
 * @brief 早期终端字符输出（8250/16550，32 位寄存器、4 字节对齐）
 *
 * @param ch 待输出的字符
 *
 * @details 寄存器偏移按 4 字节对齐左移 2 位访问，数据按 32 位写入。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    while (!(vmm_readl(early_base + (UART_LSR_OFFSET << 2)) & UART_LSR_THRE)) {
    }

    vmm_writel(ch, early_base + (UART_THR_OFFSET << 2));
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_IMX)

#include <drv/serial/imx-uart.h>

/**
 * @brief 早期终端字符输出（i.MX 串口）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送 FIFO 非满后写入发送数据寄存器，再等待发送 FIFO 空。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    /* Wait until FIFO is full */
    while (vmm_readl(early_base + IMX21_UTS) & UTS_TXFULL) {
    }

    /* Send the character */
    vmm_writel(ch, early_base + URTX0);

    /* Wait until FIFO is empty */
    while (!(vmm_readl(early_base + IMX21_UTS) & UTS_TXEMPTY)) {
    }
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_SCIF) || defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_SCIFA)

#if defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_SCIF)
#define SCIF_SCFTDR (0x0C) /* Transmit FIFO data register    */
#define SCIF_SCFSR  (0x10) /* Serial status register         */
#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_SCIFA)
#define SCIF_SCFTDR (0x20) /* Transmit FIFO data register    */
#define SCIF_SCFSR  (0x14) /* Serial status register         */
#endif

#include <drv/serial/scif.h>

/**
 * @brief 早期终端字符输出（Renesas SCIF/SCIFA 串口）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送结束（TEND）后写入发送 FIFO 数据寄存器，并清除
 *          TEND、TDFE 状态标志。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    uint16_t scfsr;

    /* Wait until FIFO is not empty */
    while (!(vmm_readw(early_base + SCIF_SCFSR) & SCFSR_TEND)) {
    }

    /* Send the character */
    vmm_writeb(ch, early_base + SCIF_SCFTDR);

    /* Clear required TX flags */
    scfsr = vmm_readw(early_base + SCIF_SCFSR);
    scfsr &= ~(SCFSR_TEND | SCFSR_TDFE);
    vmm_writew(scfsr, early_base + SCIF_SCFSR);
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_BCM283X_MU)

#include <drv/serial/bcm283x_mu.h>

/**
 * @brief 早期终端字符输出（BCM283x 迷你串口）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送 FIFO 空后按字节写入 IO 寄存器。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    void *io  = early_base + BCM283X_MU_IO;
    void *lsr = early_base + BCM283X_MU_LSR;

    /* Wait until FIFO is not empty */
    while (!(vmm_readw(lsr) & BCM283X_MU_LSR_TX_EMPTY)) {
    }

    /* Send the character */
    vmm_writeb(ch, io);
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_ZYNQ_UART)

#include <drv/serial/zynq-uart.h>

/**
 * @brief 早期终端字符输出（Zynq 串口）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送 FIFO 空后向发送/接收 FIFO 寄存器写入一个字节。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    struct uart_zynq *reg = (struct uart_zynq *)early_base;

    /* Wait until FIFO is not empty */
    while (!(vmm_readw(&reg->channel_sts) & ZYNQ_UART_SR_TXEMPTY)) {
    }

    /* Send the character */
    vmm_writeb(ch, (void *)&reg->tx_rx_fifo);
}

#elif defined(CONFIG_ARCH_GENERIC_DEFTERM_EARLY_XLNX_UARTLITE)

#include <drv/serial/xlnx-uartlite.h>

/**
 * @brief 早期终端字符输出（Xilinx UARTLite）
 *
 * @param ch 待输出的字符
 *
 * @details 等待发送 FIFO 非满后向发送 FIFO 寄存器写入一个字符。
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    struct xlnx_uartlite *reg = (struct xlnx_uartlite *)early_base;

    /* Wait until FIFO is not full */
    while (vmm_readl(&reg->stat_reg) & UARTLITE_STAT_TX_FIFO_FULL) {
    }

    /* Send the character */
    vmm_writel(ch, (void *)&reg->tx_fifo);
}

#else

/**
 * @brief 早期终端字符输出（未配置具体串口时的空实现）
 *
 * @details 未选择任何早期终端串口驱动时直接丢弃输出字符，仅引用 early_base
 *          以避免未使用变量告警。
 *
 * @param[in] ch 待输出的字符（未使用）
 */
void __init arch_default_terminal_early_putc(uint8_t ch)
{
    (void)early_base;
}

#endif
