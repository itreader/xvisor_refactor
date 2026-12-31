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
 * @file pl01x.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM PrimeCell PL011/PL010 串口，basic 测试固件的独立驱动
 *
 * @details 在裸机运行的 basic 测试镜像里替代 hypervisor 自身的
 *          `drivers/serial/pl011.c`：无中断、无 tty 队列，只做寄存器级
 *          轮询收发，因此只需 `DR`（数据）、`FR`（标志）、`ECR`（清错误）
 *          三个 PL010/PL011 公共偏移，加上 `pl01x_init()` 里按 `type`
 *          分支使用的各自配置寄存器。
 *          `type` 等于 `PL01X_TYPE_1` 时按 PL011 处理：波特率写
 *          `IBRD`（整数分频）+ `FBRD`（6 位小数分频），线形写 `LCRH`，
 *          使能位写 `CR`；否则按 PL010 处理：波特率只能从固定分频表里
 *          挑一个，拆成 `LCRM` 高 4 位 + `LCRL` 低 8 位下发。
 *          收发路径不区分型号——PL010 与 PL011 的 `DR`/`FR` 偏移相同，
 *          所以 `pl01x_putc()`、`pl01x_can_getc()`、`pl01x_getc()`
 *          都不看 `type`。发送忙等 `FR.TXFF`（发送 FIFO 满时该位为 1），
 *          接收忙等 `FR.RXFE`（接收 FIFO 空时该位为 1），两者都没有超时。
 */

#include <arch_io.h>
#include <arch_math.h>
#include <serial/pl01x.h>

/**
 * @brief 轮询发送一个字符
 *
 * @details 先忙等 `FR`（`UART_PL01x_FR`，偏移 0x18）的 `TXFF` 位
 *          （0x20）——该位为 1 表示发送 FIFO 已满——直到出现空位，
 *          再把 `ch` 写入 `DR`（偏移 0x00）。写 `DR` 只是把字节交给
 *          发送 FIFO/移位器，函数返回时字符未必已经出现在串口线上。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] type 控制器型号（`PL01X_TYPE_1` 为 PL011，其它为 PL010）；
 *                 `DR`/`FR` 偏移两代相同，本函数实际未使用它
 * @param[in] ch   待发送的字符
 * @note 忙等没有超时：发送 FIFO 长期为满（对端流控、时钟未配置、
 *       `CR` 未使能 UART）时本函数会永久挂死；`type` 是未使用的形参。
 *       属代码现状，本批仅登记不改。
 */
void pl01x_putc(virtual_addr_t base, uint32_t type, char ch)
{
    /* Wait until there is space in the FIFO */
    while (arch_readl((void *)(base + UART_PL01x_FR)) & UART_PL01x_FR_TXFF) {
    }

    /* Send the character */
    arch_writel(ch, (void *)(base + UART_PL01x_DR));
}

/**
 * @brief 查询接收 FIFO 中是否已有数据可读
 *
 * @details 读一次 `FR` 并测试 `RXFE` 位（0x10）：该位为 1 表示接收 FIFO
 *          为空，因此结果取反后返回——有数据返回 `TRUE`，无数据返回
 *          `FALSE`。这是 `basic_can_getc()` 轮询链上的唯一判据，
 *          调用方据它以决定是否继续等待（见 `basic_getc()`）。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] type 控制器型号（`PL01X_TYPE_1` 为 PL011，其它为 PL010）；
 *                 `FR` 偏移两代相同，本函数实际未使用它
 * @return `TRUE`（1）表示可读，`FALSE`（0）表示 FIFO 为空
 * @note 读 `FR` 不消耗任何状态，可安全重复调用；但若接收侧存在
 *       溢出/帧错误，本函数不区分"有数据"与"有错误字节"，
 *       错误要到 `pl01x_getc()` 里才被发现。属代码现状，本批仅登记不改。
 */
bool pl01x_can_getc(virtual_addr_t base, uint32_t type)
{
    return (arch_readl((void *)(base + UART_PL01x_FR)) & UART_PL01x_FR_RXFE) ? FALSE : TRUE;
}

/**
 * @brief 阻塞接收一个字节并在出错时清错误
 *
 * @details 先忙等 `FR.RXFE`（0x10，接收 FIFO 空时为 1）直到有数据，
 *          再读 `DR`（偏移 0x00）取走一个字节。PL010/PL011 的 `DR`
 *          高 24 位复用为接收状态位（溢出 `OE`=0x08、break `BE`=0x04、
 *          校验 `PE`=0x02、帧错误 `FE`=0x01，见 `serial/pl01x.h` 的
 *          `UART_PL01x_RSR_*`，与只写寄存器 `ECR`（偏移同为 0x04）
 *          共用地址），所以这里用 `data & 0xFFFFFF00` 判定是否带有
 *          错误标志；一旦有错，向 `ECR` 写 `0xFFFFFFFF` 清除错误状态，
 *          并返回 -1。
 * @param[in] base 串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] type 控制器型号（`PL01X_TYPE_1` 为 PL011，其它为 PL010）；
 *                 本函数实际未使用它
 * @return 正常时返回低 8 位数据（隐式截断为 `char`）；检测到错误标志时
 *         返回 -1
 * @note 返回类型是 `char`：`char` 在本架构为有符号，收到 0x80~0xFF 的
 *       原始字节会被扩展成负值，与错误哨兵 -1（数据恰为 0xFF 时）无法
 *       区分；调用方（`basic_getc()`）也就无法分辨"字节 0xFF"与"出错"。
 *       属代码现状，本批仅登记不改。
 * @note 忙等没有超时，`ECR` 写全 1 会一次清掉所有错误位而不读 `RSR`
 *       做区分。属代码现状，本批仅登记不改。
 */
char pl01x_getc(virtual_addr_t base, uint32_t type)
{
    char data;

    /* Wait until there is data in the FIFO */
    while (arch_readl((void *)(base + UART_PL01x_FR)) & UART_PL01x_FR_RXFE) {
    }

    data = arch_readl((void *)(base + UART_PL01x_DR));

    /* Check for an error flag */
    if (data & 0xFFFFFF00) {
        /* Clear the error */
        arch_writel(0xFFFFFFFF, (void *)(base + UART_PL01x_ECR));
        return -1;
    }

    return data;
}

/**
 * @brief 初始化 PL011 或 PL010 串口为 8N1、FIFO 使能、轮询收发
 *
 * @details 按 `type` 分成两条互不相干的配置路径，公共的收发寄存器
 *          （`DR`/`FR`/`ECR`）无需区分型号：
 *          - `type == PL01X_TYPE_1`（PL011）：先向 `CR`（0x30）写 0
 *            关闭 UART；再按 `IBRD = UART_CLK / (16 * baud)`、
 *            `FBRD = round((64 * (UART_CLK % (16 * baud))) / (16 * baud))`
 *            算出整数与 6 位小数分频——这里用
 *            `arch_udiv32()`/`arch_umod32()` 做无符号除/模，
 *            `(temp >> 1) + (temp & 1)` 即四舍五入到最近整数——写入
 *            `IBRD`（0x24）与 `FBRD`（0x28）；`LCRH`（0x2C）写
 *            `WLEN_8 | FEN`（8 数据位、1 停止位、无校验、FIFO 使能）；
 *            最后 `CR` 写 `UARTEN | TXE | RXE` 使能 UART 与收发器。
 *          - 其它（PL010）：先向 `CR`（0x14）写 0 关闭；波特率不能任意
 *            设置，只能从 `serial/pl01x.h` 的固定分频表
 *            （`UART_PL010_BAUD_*`）里取一项，再把分频值的高位段写
 *            `LCRM`（0x0C，`(divider & 0xf00) >> 8`）、低 8 位写
 *            `LCRL`（0x10，`divider & 0xff`）；`LCRH`（0x08）写
 *            `WLEN_8 | FEN`；最后 `CR` 只写 `UARTEN`——PL010 没有
 *            PL011 的 `TXE`/`RXE` 独立开关位。
 * @param[in] base         串口寄存器基址（客户机侧已恒等映射的 MMIO 地址）
 * @param[in] type         控制器型号：`PL01X_TYPE_1` 走 PL011 路径，
 *                         其它值（含 `PL01X_TYPE_0`）一律按 PL010 处理
 * @param[in] baudrate     目标波特率；PL011 参与分频计算，
 *                         PL010 只用作固定表的匹配键
 * @param[in] input_clock  UART 输入时钟频率（Hz），仅 PL011 路径使用
 * @note PL010 分支里 `case 19200:` 赋的是 `UART_PL010_BAUD_9600`（95），
 *       而表里另有 `UART_PL010_BAUD_19200`（47），因此请求 19200 实际
 *       跑在 9600。属代码现状，本批仅登记不改。
 * @note PL010 分支的 `divider` 在波特率不在表内时由 `default` 落到
 *       `UART_PL010_BAUD_38400`；PL011 分支不做任何参数合法性检查，
 *       `baudrate` 为 0 时 `16 * baudrate` 为 0，
 *       `arch_udiv32(input_clock, 0)` 与后面的除法是非法的。
 *       属代码现状，本批仅登记不改。
 * @note PL011 路径把 `FBRD` 的分子写成 `8 * remainder / baudrate`
 *       再四舍五入，与注释给出的 `64 * remainder / (16 * baudrate)`
 *       在数学上等价（同为 `remainder * 4 / baudrate`），但注释里的
 *       公式形式与代码不完全对应。属代码现状，本批仅登记不改。
 * @note 两条路径都不设置流控（`CR` 的 `RTSEN`/`CTSEN`）、不使能中断
 *       （`IMSC`），也不等待 UART 从关闭状态稳定；这正是 basic 固件
 *       纯轮询收发的设计取向。属代码现状，本批仅登记不改。
 */
void pl01x_init(virtual_addr_t base, uint32_t type, uint32_t baudrate, uint32_t input_clock)
{
    uint32_t divider;
    uint32_t temp;
    uint32_t remainder;
    uint32_t fraction;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (type == PL01X_TYPE_1) {
        /* First, disable everything */
        arch_writel(0x0, (void *)(base + UART_PL011_CR));

        /*
         * Set baud rate
         *
         * IBRD = UART_CLK / (16 * BAUD_RATE)
         * FBRD = RND((64 * MOD(UART_CLK,(16 * BAUD_RATE)))
         *    / (16 * BAUD_RATE))
         */
        temp      = 16 * baudrate;
        divider   = arch_udiv32(input_clock, temp);
        remainder = arch_umod32(input_clock, temp);
        temp      = arch_udiv32((8 * remainder), baudrate);
        fraction  = (temp >> 1) + (temp & 1);

        arch_writel(divider, (void *)(base + UART_PL011_IBRD));
        arch_writel(fraction, (void *)(base + UART_PL011_FBRD));

        /* Set the UART to be 8 bits, 1 stop bit,
         * no parity, fifo enabled
         */
        arch_writel((UART_PL011_LCRH_WLEN_8 | UART_PL011_LCRH_FEN), (void *)(base + UART_PL011_LCRH));

        /* Finally, enable the UART */
        arch_writel((UART_PL011_CR_UARTEN | UART_PL011_CR_TXE | UART_PL011_CR_RXE), (void *)(base + UART_PL011_CR));
    } else {
        /* First, disable everything */
        arch_writel(0x0, (void *)(base + UART_PL010_CR));

        /* Set baud rate */
        switch (baudrate) {
            case 9600:
                divider = UART_PL010_BAUD_9600;
                break;

            case 19200:
                divider = UART_PL010_BAUD_9600;
                break;

            case 38400:
                divider = UART_PL010_BAUD_38400;
                break;

            case 57600:
                divider = UART_PL010_BAUD_57600;
                break;

            case 115200:
                divider = UART_PL010_BAUD_115200;
                break;

            default:
                divider = UART_PL010_BAUD_38400;
        }

        arch_writel(((divider & 0xf00) >> 8), (void *)(base + UART_PL010_LCRM));
        arch_writel((divider & 0xff), (void *)(base + UART_PL010_LCRL));

        /* Set the UART to be 8 bits, 1 stop bit,
         * no parity, fifo enabled */
        arch_writel((UART_PL010_LCRH_WLEN_8 | UART_PL010_LCRH_FEN), (void *)(base + UART_PL010_LCRH));

        /* Finally, enable the UART */
        arch_writel((UART_PL010_CR_UARTEN), (void *)(base + UART_PL010_CR));
    }
}
