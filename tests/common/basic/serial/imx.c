/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * All rights reserved.
 * Inspired from pl01x.c, written by Anup Patel.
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
 * @file imx.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief freescale i.MX 串口，basic 测试固件的独立驱动
 *
 * @details 在裸机运行的 basic 测试镜像里替代 hypervisor 自身的
 *          `drivers/serial/imx.c`：无中断、无 tty 队列，只做寄存器级
 *          轮询收发，思路与 `serial/pl01x.c` 相同（文件头自述
 *          "Inspired from pl01x.c"）。
 *          i.MX1/i.MX21 系列的 UART 寄存器宽度为 16 位，寄存器间距为
 *          4 字节（偏移见 `serial/imx.h`）：发送用 `USR1.TRDY`
 *          （bit13）判空、写 `URTX0`（0x40）；接收用 `USR2.RDR`
 *          （bit0）判有数据、读 `URXD0`（0x00）；初始化先清
 *          `UCR1`/`UCR2`，再按 `(UBMR + 1) / (UBIR + 1) = 时钟 / (16 * 波特率)`
 *          固定 `UBIR = 0xF` 反推 `UBMR`，最后写 `UCR2` 与 `UCR1` 使能。
 *          与 PL01x 不同，本文件的访问宽度并不统一：状态寄存器与
 *          `UBIR`/`UBMR`/`UCR1` 走 16 位，`URTX0`/`URXD0` 走 8 位，
 *          写 `UCR2` 走 32 位（见各函数 `@note`）。
 */

#include <arch_io.h>
#include <arch_math.h>
#include <serial/imx.h>

/**
 * @brief 轮询发送一个字符
 *
 * @details 忙等 `USR1`（偏移 0x94，16 位读）的 `TRDY` 位（bit13，
 *          发送保持寄存器/FIFO 空）直到为 1，再把 `ch` 以 8 位宽度写入
 *          `URTX0`（偏移 0x40）。`TRDY` 只表示可以递交下一个字节，
 *          函数返回时字符未必已经离开移位寄存器。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] ch   待发送的字符
 * @note 忙等没有超时，`UCR1.UARTEN`/`UCR2.TXEN` 未使能或对端流控拉住时
 *       会永久挂死。属代码现状，本批仅登记不改。
 * @note `TRDY` 在 i.MX 手册里同时是"中断/DMA 标志"位，纯轮询发送更常
 *       用 `USR2.TXFE`（发送 FIFO 空）；本实现沿用上游早期驱动的做法。
 *       属代码现状，本批仅登记不改。
 */
void imx_putc(virtual_addr_t base, char ch)
{
    /* Wait until there is space in the FIFO */
    while (!(arch_readw((void *)(base + USR1)) & USR1_TRDY)) {
        ;
    }

    /* Send the character */
    arch_writeb(ch, (void *)(base + URTX0));
}

/**
 * @brief 查询接收侧是否已有数据可读
 *
 * @details 读一次 `USR2`（偏移 0x98，16 位读）并测试 `RDR` 位（bit0，
 *          Receive Data Ready）：置 1 表示接收缓冲区已有数据，直接返回
 *          `TRUE`；否则返回 `FALSE`。这是 `basic_can_getc()` 轮询链上的
 *          判据，与 PL01x 版"测空位再取反"的写法相反，这里测的是就绪位。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @return `TRUE`（1）表示可读，`FALSE`（0）表示无数据
 * @note 读 `USR2` 不清任何状态，可安全重复调用；溢出错误
 *       （`USR2.ORE`，bit1）与 break（`USR2.BRCD`，bit2）不在判断范围内。
 *       属代码现状，本批仅登记不改。
 */
bool imx_can_getc(virtual_addr_t base)
{
    return (arch_readw((void *)(base + USR2)) & USR2_RDR) ? TRUE : FALSE;
}

/**
 * @brief 阻塞接收一个字节并尝试清除接收错误
 *
 * @details 先忙等 `USR2`（偏移 0x98，16 位读）的 `RDR` 位（bit0）直到
 *          接收缓冲区有数据，再以 8 位宽度读 `URXD0`（偏移 0x00）取走
 *          一个字节，随后用 `data & 0xFF00` 判断是否带有错误标志；
 *          判为有错时向 `USR1`（偏移 0x94）写 0x8400
 *          （`USR1_PARITYERR` | `USR1_FRAMERR`，均为写 1 清除），
 *          并返回 -1。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @return 正常时返回低 8 位数据；检测到错误标志时返回 -1
 * @note `URXD0` 的错误位实际位于 16 位寄存器的高位
 *       （`URXD_PRERR` bit10、`URXD_BRK` bit11、`URXD_FRMERR` bit12、
 *       `URXD_OVRRUN` bit13、`URXD_ERR` bit14，见 `serial/imx.h`），
 *       而这里用 `arch_readb()` 只取低 8 位，`data & 0xFF00` 因此恒为 0：
 *       错误检测分支不可达，0x8400 的清除写也永远不会发生。
 *       按寄存器宽度应使用 `arch_readw()`。属代码现状，本批仅登记不改。
 * @note 返回类型是 `char`（本架构为有符号），收到 0x80~0xFE 的原始字节
 *       会被扩展成负值，调用方无法把它与错误哨兵 -1 区分开。
 *       属代码现状，本批仅登记不改。
 * @note 忙等没有超时；`USR2.ORE`（溢出）也不在这里清除，
 *       溢出后仍需读 `URXD0` 才能恢复，本函数已满足这一点但错误位
 *       判定失效。属代码现状，本批仅登记不改。
 */
char imx_getc(virtual_addr_t base)
{
    uint16_t data;

    /* Wait until there is data in the FIFO */
    while (!(arch_readw((void *)(base + USR2)) & USR2_RDR)) {
        ;
    }

    data = arch_readb((void *)(base + URXD0));

    /* Check for an error flag */
    if (data & 0xFF00) {
        /* Clear the error */
        arch_writew(0x8400, (void *)(base + USR1));
        return -1;
    }

    return data;
}

/**
 * @brief 初始化 i.MX UART：设置波特率并使能收发（8 位字长、无校验、1 停止位）
 *
 * @details 顺序为：
 *          1. `UCR1`（0x80）与 `UCR2`（0x84）各写 0（16 位），
 *             先关闭 UART、收发器与所有中断/DMA 使能位；
 *          2. 波特率由分数分频器给出：手册关系为
 *             `(UBMR + 1) / (UBIR + 1) = input_clock / (16 * baudrate)`，
 *             这里把 `UBIR`（0xa4）固定为 0xF，于是
 *             `UBMR`（0xa8）= `input_clock / baudrate - 1`，
 *             除法用 `arch_udiv32()` 完成（无符号，不含余数修正）；
 *          3. 写 `UCR2` = `UCR2_WS`（bit5，8 位字长）| `UCR2_TXEN`（bit2）
 *             | `UCR2_RXEN`（bit1），打开收发器；
 *          4. 最后写 `UCR1` = `UCR1_UARTEN`（bit0）使能 UART。
 *          调用方应为各板级 `arch_board_serial_init()` 一系的串口初始化
 *          （对比 `pl01x_putc()`、`uart8250_putc()` 被
 *          `tests/arm32/virt-v7/basic/arch_board.c` 等板级文件引用）。
 * @note 当前树里没有任何板级或公共文件引用 `imx_init()`/`imx_putc()`/
 *       `imx_getc()`/`imx_can_getc()`，也没有任何板级 `basic/Makefile`
 *       把 `serial/imx.o` 列入源文件清单（对比 `tests/riscv/virt64/basic/Makefile`
 *       的 `serial/uart8250.o`、`tests/arm64/virt-v8/basic/Makefile` 的
 *       `serial/pl01x.o`）——i.MX 串口在 basic 固件里是不参与构建的
 *       备用驱动。属代码现状，本批仅登记不改。
 * @param[in] base         串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] baudrate     目标波特率，直接参与分频计算
 * @param[in] input_clock  UART 输入时钟频率（Hz）
 * @note 顺序上先配 `UCR2` 再置 `UCR1_UARTEN`，与手册要求的一致；
 *       但 `UCR2` 的复位值含 `UCR2_RETI`/`UCR2_TEN` 等位，这里整字覆盖
 *       而没有先读回，`TEN`（bit3，发送无效）被隐式清 0。
 *       属代码现状，本批仅登记不改。
 * @note 步骤 3 用 `arch_writel()`（32 位）写 `UCR2`，而同寄存器的复位写
 *       用的是 `arch_writew()`（16 位）；i.MX1/21 的 UART 寄存器是 16 位
 *       宽、32 位间距，混用宽度依赖总线宽容，属代码现状，本批仅登记不改。
 * @note 原注释声称 "fifo enabled"，但本函数完全不触碰 `UFCR`（0x90）与
 *       `UCR4` 的 FIFO 触发/使能设置，也没有清 `USR2` 的溢出位；
 *       是否使用 FIFO 取决于复位默认值。属代码现状，本批仅登记不改。
 * @note `baudrate` 为 0 时 `arch_udiv32(input_clock, 0)` 非法，
 *       `temp - 1` 也会下溢；`input_clock / baudrate` 超过 16 位时
 *       `arch_writew()` 会静默截断 `UBMR`，实际波特率偏离目标值。
 *       属代码现状，本批仅登记不改。
 * @note 分频公式在 `UBIR` 固定为 0xF 的前提下只能覆盖有限的波特率范围，
 *       代码不做误差校验，也不像 PL01x 那样有兜底表。
 *       属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void imx_init(virtual_addr_t base, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t temp;

    /* First, disable everything */
    arch_writew(0x0, (void *)(base + UCR1));
    arch_writew(0x0, (void *)(base + UCR2));

    /*
     * Set baud rate
     *
     * (UBMR + 1) / (UBIR + 1) = input_clock / (16 * BAUD_RATE)
     * Set UBIR = 0xF:
     * UBMR + 1 = input_clock / BAUD_RATE
     */
    temp = arch_udiv32(input_clock, baudrate);
    arch_writew(0xF, (void *)(base + UBIR));
    arch_writew(temp - 1, (void *)(base + UBMR));

    /* Set the UART to be 8 bits, 1 stop bit,
     * no parity, fifo enabled */
    arch_writel(UCR2_WS | UCR2_TXEN | UCR2_RXEN, (void *)(base + UCR2));

    /* Finally, enable the UART */
    arch_writew(UCR1_UARTEN, (void *)(base + UCR1));
}
