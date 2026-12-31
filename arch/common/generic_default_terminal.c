/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file generic_default_terminal.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief generic arch default terminal (default_terminal) functions using drivers
 */

#include <arch_default_terminal.h>
#include <generic_default_terminal.h>
#include <vmm_compiler.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_types.h>

/**
 * @brief 未知默认终端的字符输出占位实现
 *
 * @param ch 待输出的字符（未使用）
 * @return 始终返回 VMM_ERR_FAIL，表示默认终端尚未确定
 */
static int unknown_default_terminal_putc(uint8_t ch)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 未知默认终端的字符输入占位实现
 *
 * @param ch 输出字符缓冲区（未使用）
 * @return 始终返回 VMM_ERR_FAIL，表示默认终端尚未确定
 */
static int unknown_default_terminal_getc(uint8_t *ch)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 未知默认终端的初始化占位实现
 *
 * @param node 设备树 console 节点（未使用）
 * @return 始终返回 VMM_ERR_NODEV，表示缺少可用的默认终端设备
 */
static int __init unknown_default_terminal_init(vmm_device_tree_node_t *node)
{
    return VMM_ERR_NODEV;
}

static struct default_terminal_ops unknown_ops = {
    .putc = unknown_default_terminal_putc, .getc = unknown_default_terminal_getc, .init = unknown_default_terminal_init};

#if defined(CONFIG_SERIAL_PL01X)

#include <drv/serial/pl011.h>

static virtual_addr_t pl011_default_terminal_base;
static bool           pl011_default_terminal_skip_baud_config;
static uint32_t       pl011_default_terminal_inclk;
static uint32_t       pl011_default_terminal_baud;

/**
 * @brief 通过 PL011 串口输出一个字符
 *
 * @details 轮询标志寄存器 FR 的 TXFF 位，发送 FIFO 已满时返回失败；否则把
 *          字符写入数据寄存器 DR（底层写入前还会自旋等待 TXFF 清零）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送 FIFO 满返回 VMM_ERR_FAIL
 */
static int pl011_default_terminal_putc(uint8_t ch)
{
    if (!pl011_lowlevel_can_putc(pl011_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    pl011_lowlevel_putc(pl011_default_terminal_base, ch);
    return VMM_OK;
}

/**
 * @brief 从 PL011 串口读取一个字符
 *
 * @details 轮询标志寄存器 FR 的 RXFE 位，接收 FIFO 为空时返回失败；否则读
 *          数据寄存器 DR。底层读取前还会自旋等待数据到达，若 DR 高位带有
 *          帧/奇偶/溢出错误标志则清 ECR 并返回被截断的 0xFF。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int pl011_default_terminal_getc(uint8_t *ch)
{
    if (!pl011_lowlevel_can_getc(pl011_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    *ch = pl011_lowlevel_getc(pl011_default_terminal_base);
    return VMM_OK;
}

/**
 * @brief 初始化 PL011 默认终端
 *
 * @details 映射设备树 reg[0] 得到寄存器虚拟基址，读取 clock-frequency：读取
 *          失败则置 skip_baud_config，保留引导程序的波特率设置；再读
 *          baudrate（缺省 115200），最后调用 pl011_lowlevel_init() 关闭 UART、
 *          配置分频与 8N1 并重新使能。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init pl011_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &pl011_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &pl011_default_terminal_inclk);

    if (rc) {
        pl011_default_terminal_skip_baud_config = TRUE;
    } else {
        pl011_default_terminal_skip_baud_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &pl011_default_terminal_baud)) {
        pl011_default_terminal_baud = 115200;
    }

    pl011_lowlevel_init(
        pl011_default_terminal_base, pl011_default_terminal_skip_baud_config, pl011_default_terminal_baud, pl011_default_terminal_inclk);

    return VMM_OK;
}

static struct default_terminal_ops pl011_ops = {
    .putc = pl011_default_terminal_putc, .getc = pl011_default_terminal_getc, .init = pl011_default_terminal_init};

#else

#define pl011_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_8250_UART)

#include <drv/serial/8250-uart.h>

static struct uart_8250_port uart8250_port;

/**
 * @brief 通过 8250 串口输出一个字符
 *
 * @details 轮询线路状态寄存器 LSR 的 THRE 位，未就绪立即返回失败；就绪则写
 *          发送保持寄存器 THR。底层写入前会再次检查 THRE，不满足时丢弃该
 *          字符，因此本函数不阻塞。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，THR 未就绪返回 VMM_ERR_FAIL
 */
static int uart8250_default_terminal_putc(uint8_t ch)
{
    if (!uart_8250_lowlevel_can_putc(&uart8250_port)) {
        return VMM_ERR_FAIL;
    }

    uart_8250_lowlevel_putc(&uart8250_port, ch);
    return VMM_OK;
}

/**
 * @brief 从 8250 串口读取一个字符
 *
 * @details 轮询 LSR 的 DR 位，无数据立即返回失败；有数据则读接收缓冲寄存器
 *          RBR 并写入 *ch。底层读取同样检查 DR，无数据时返回 0。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，无数据返回 VMM_ERR_FAIL
 */
static int uart8250_default_terminal_getc(uint8_t *ch)
{
    if (!uart_8250_lowlevel_can_getc(&uart8250_port)) {
        return VMM_ERR_FAIL;
    }

    *ch = uart_8250_lowlevel_getc(&uart8250_port);
    return VMM_OK;
}

/**
 * @brief 初始化 8250 默认终端
 *
 * @details 映射 reg[0] 到 uart8250_port.base，读取 clock-frequency（失败则
 *          跳过波特率配置）、baudrate（缺省 115200）、reg-shift（缺省 0）与
 *          reg-io-width（缺省 1），最后调用 uart_8250_lowlevel_init() 写
 *          DLL/DLM 分频、配置 8N1、使能 FIFO 并清中断使能。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init uart8250_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &uart8250_port.base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &uart8250_port.input_clock);

    if (rc) {
        uart8250_port.skip_baudrate_config = TRUE;
    } else {
        uart8250_port.skip_baudrate_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &uart8250_port.baudrate)) {
        uart8250_port.baudrate = 115200;
    }

    if (vmm_device_tree_read_u32(node, "reg-shift", &uart8250_port.reg_shift)) {
        uart8250_port.reg_shift = 0;
    }

    if (vmm_device_tree_read_u32(node, "reg-io-width", &uart8250_port.reg_width)) {
        uart8250_port.reg_width = 1;
    }

    uart_8250_lowlevel_init(&uart8250_port);

    return VMM_OK;
}

static struct default_terminal_ops uart8250_ops = {
    .putc = uart8250_default_terminal_putc, .getc = uart8250_default_terminal_getc, .init = uart8250_default_terminal_init};

#else

#define uart8250_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_OMAP_UART)

#include <drv/serial/omap-uart.h>

static virtual_addr_t omap_default_terminal_base;
static bool           omap_default_terminal_skip_baud_config;
static uint32_t       omap_default_terminal_inclk;
static uint32_t       omap_default_terminal_baud;

/**
 * @brief 通过 OMAP UART 输出一个字符
 *
 * @details 以寄存器步进 2 轮询 LSR，要求 TEMT（发送器空）与 THRE（保持寄存器
 *          空）同时置位，未满足返回失败；否则写 THR（底层写入前会自旋等待
 *          这两位同时置位）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送通路未空返回 VMM_ERR_FAIL
 */
static int omap_default_terminal_putc(uint8_t ch)
{
    if (!omap_uart_lowlevel_can_putc(omap_default_terminal_base, 2)) {
        return VMM_ERR_FAIL;
    }

    omap_uart_lowlevel_putc(omap_default_terminal_base, 2, ch);
    return VMM_OK;
}

/**
 * @brief 从 OMAP UART 读取一个字符
 *
 * @details 以寄存器步进 2 轮询 LSR 的 DR 位，无数据返回失败；否则读 RBR
 *          （底层读取前会自旋等待 DR 置位）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，无数据返回 VMM_ERR_FAIL
 */
static int omap_default_terminal_getc(uint8_t *ch)
{
    if (!omap_uart_lowlevel_can_getc(omap_default_terminal_base, 2)) {
        return VMM_ERR_FAIL;
    }

    *ch = omap_uart_lowlevel_getc(omap_default_terminal_base, 2);
    return VMM_OK;
}

/**
 * @brief 初始化 OMAP UART 默认终端
 *
 * @details 映射 reg[0]、读取 clock-frequency（失败则跳过波特率配置）与
 *          baudrate（缺省 115200），以寄存器步进 2 调用
 *          omap_uart_lowlevel_init()：清 IER、经配置模式 A/B 写 DLL/DLM、
 *          使能并清空 FIFO、最后置 MDR1 为 16x 模式。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init omap_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &omap_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &omap_default_terminal_inclk);

    if (rc) {
        omap_default_terminal_skip_baud_config = TRUE;
    } else {
        omap_default_terminal_skip_baud_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &omap_default_terminal_baud)) {
        omap_default_terminal_baud = 115200;
    }

    omap_uart_lowlevel_init(
        omap_default_terminal_base, 2, omap_default_terminal_skip_baud_config, omap_default_terminal_baud, omap_default_terminal_inclk);

    return VMM_OK;
}

static struct default_terminal_ops omapuart_ops = {
    .putc = omap_default_terminal_putc, .getc = omap_default_terminal_getc, .init = omap_default_terminal_init};

#else

#define omapuart_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_IMX)

#include <drv/serial/imx-uart.h>

static virtual_addr_t imx_default_terminal_base;
static bool           imx_default_terminal_skip_baudrate_config;
static uint32_t       imx_default_terminal_inclk;
static uint32_t       imx_default_terminal_baud;

/**
 * @brief 通过 i.MX UART 输出一个字符
 *
 * @details 读 UTS 寄存器检查 TXFULL 位，发送 FIFO 已满返回失败；否则写
 *          URTX0（底层写入前会自旋等待 TXFULL 清零）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送 FIFO 满返回 VMM_ERR_FAIL
 */
static int imx_default_terminal_putc(uint8_t ch)
{
    if (!imx_lowlevel_can_putc(imx_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    imx_lowlevel_putc(imx_default_terminal_base, ch);
    return VMM_OK;
}

/**
 * @brief 从 i.MX UART 读取一个字符
 *
 * @details 读 UTS 寄存器检查 RXEMPTY 位，接收 FIFO 为空返回失败；否则读
 *          URXD0（底层读取前会自旋等待 RXEMPTY 清零）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int imx_default_terminal_getc(uint8_t *ch)
{
    if (!imx_lowlevel_can_getc(imx_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    *ch = imx_lowlevel_getc(imx_default_terminal_base);
    return VMM_OK;
}

/**
 * @brief 初始化 i.MX UART 默认终端
 *
 * @details 映射 reg[0]、读取 clock-frequency（失败则跳过波特率配置）与
 *          baudrate（缺省 115200），调用 imx_lowlevel_init()：先等已使能的
 *          UART 发送完毕，再关闭 UART、配置 8N1、按 UBIR/UBMR 设置波特率并
 *          重新使能收发。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init imx_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &imx_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &imx_default_terminal_inclk);

    if (rc) {
        imx_default_terminal_skip_baudrate_config = TRUE;
    } else {
        imx_default_terminal_skip_baudrate_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &imx_default_terminal_baud)) {
        imx_default_terminal_baud = 115200;
    }

    imx_lowlevel_init(imx_default_terminal_base, imx_default_terminal_skip_baudrate_config, imx_default_terminal_baud, imx_default_terminal_inclk);

    return VMM_OK;
}

static struct default_terminal_ops imx_ops = {
    .putc = imx_default_terminal_putc, .getc = imx_default_terminal_getc, .init = imx_default_terminal_init};

#else

#define imx_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_SAMSUNG)

#include <drv/serial/samsung-uart.h>

static virtual_addr_t samsung_default_terminal_base;
static bool           samsung_default_terminal_skip_baud_config;
static uint32_t       samsung_default_terminal_inclk;
static uint32_t       samsung_default_terminal_baud;

/**
 * @brief 通过 Samsung UART 输出一个字符
 *
 * @details 若 UFCON 使能了 FIFO 模式则检查 UFSTAT 的 TXFULL 位，否则检查
 *          UTRSTAT 的 TXE 位；不可写返回失败，可写则写 UTXH（底层写入前会
 *          自旋等待同样的条件）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送通路忙返回 VMM_ERR_FAIL
 */
static int samsung_default_terminal_putc(uint8_t ch)
{
    if (!samsung_lowlevel_can_putc(samsung_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    samsung_lowlevel_putc(samsung_default_terminal_base, ch);
    return VMM_OK;
}

/**
 * @brief 从 Samsung UART 读取一个字符
 *
 * @details 读 UFSTAT，只要 RXFULL 或接收计数（RXMASK）非零即认为有数据，
 *          否则返回失败；有数据则读 URXH（底层读取前会自旋等待）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int samsung_default_terminal_getc(uint8_t *ch)
{
    if (!samsung_lowlevel_can_getc(samsung_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    *ch = samsung_lowlevel_getc(samsung_default_terminal_base);
    return VMM_OK;
}

/**
 * @brief 初始化 Samsung UART 默认终端
 *
 * @details 映射 reg[0]、读取 clock-frequency（失败则跳过波特率配置）与
 *          baudrate（缺省 115200），调用 samsung_lowlevel_init()：清 UCON
 *          关闭 UART、按 UBRDIV/DIVSLOT 设置波特率、ULCON 配置 8N1、UFCON
 *          打开 FIFO，最后重新使能 UART。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init samsung_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    /* map this console device */
    rc = vmm_device_tree_regmap(node, &samsung_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    /* retrieve clock frequency */
    rc = vmm_device_tree_clock_frequency(node, &samsung_default_terminal_inclk);

    if (rc) {
        samsung_default_terminal_skip_baud_config = TRUE;
    } else {
        samsung_default_terminal_skip_baud_config = FALSE;
    }

    /* retrieve baud rate */
    if (vmm_device_tree_read_u32(node, "baudrate", &samsung_default_terminal_baud)) {
        samsung_default_terminal_baud = 115200;
    }

    /* initialize the console port */
    samsung_lowlevel_init(
        samsung_default_terminal_base, samsung_default_terminal_skip_baud_config, samsung_default_terminal_baud, samsung_default_terminal_inclk);

    return VMM_OK;
}

static struct default_terminal_ops samsung_ops = {
    .putc = samsung_default_terminal_putc, .getc = samsung_default_terminal_getc, .init = samsung_default_terminal_init};

#else

#define samsung_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_SCIF)

#include <drv/serial/scif.h>

static virtual_addr_t scif_default_terminal_base;
static bool           scif_default_terminal_skip_baud_config;
static uint32_t       scif_default_terminal_inclk;
static uint32_t       scif_default_terminal_baud;
static uint64_t       scif_regtype = SCIx_SH4_SCIF_BRG_REGTYPE;
static bool           scif_default_terminal_use_intclk;

/**
 * @brief 通过 SuperH SCIF 输出一个字符
 *
 * @details 以 16 位寄存器映射（SCIx_SH4_SCIF_BRG_REGTYPE）轮询 SCxSR 的 TEND
 *          位，未置位返回失败；否则写 SCxTDR 并清除 TEND/TDFE 标志（底层写入
 *          前会自旋等待 TEND）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，上一次发送未结束返回 VMM_ERR_FAIL
 */
static int scif_default_terminal_putc(uint8_t ch)
{
    if (!scif_lowlevel_can_putc(scif_default_terminal_base, scif_regtype)) {
        return VMM_ERR_FAIL;
    }

    scif_lowlevel_putc(scif_default_terminal_base, scif_regtype, ch);
    return VMM_OK;
}

/**
 * @brief 从 SuperH SCIF 读取一个字符
 *
 * @details 轮询 SCxSR 的 RDF 或 DR 位，均未置位返回失败；否则读 SCxRDR 并
 *          清除 RDF/DR 标志（底层读取前会自旋等待数据就绪）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，无数据返回 VMM_ERR_FAIL
 */
static int scif_default_terminal_getc(uint8_t *ch)
{
    if (!scif_lowlevel_can_getc(scif_default_terminal_base, scif_regtype)) {
        return VMM_ERR_FAIL;
    }

    *ch = scif_lowlevel_getc(scif_default_terminal_base, scif_regtype);
    return VMM_OK;
}

/**
 * @brief 初始化 SuperH SCIF 默认终端
 *
 * @details 映射 reg[0]、读取 clock-frequency（失败则跳过波特率配置）与
 *          baudrate（缺省 115200），并按是否存在 clock-internal 属性决定是否
 *          使用内部时钟；随后以 SCIF 寄存器类型调用 scif_lowlevel_init()：
 *          等 TEND、关收发、复位 FIFO、设置触发级别后重新使能收发。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init scif_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &scif_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &scif_default_terminal_inclk);

    if (rc) {
        scif_default_terminal_skip_baud_config = TRUE;
    } else {
        scif_default_terminal_skip_baud_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &scif_default_terminal_baud)) {
        scif_default_terminal_baud = 115200;
    }

    if (vmm_device_tree_getattr(node, "clock-internal")) {
        scif_default_terminal_use_intclk = TRUE;
    } else {
        scif_default_terminal_use_intclk = FALSE;
    }

    scif_lowlevel_init(
        scif_default_terminal_base, scif_regtype, scif_default_terminal_skip_baud_config, scif_default_terminal_baud, scif_default_terminal_inclk,
        scif_default_terminal_use_intclk);

    return VMM_OK;
}

/**
 * @brief 初始化 SuperH SCIFA 默认终端
 *
 * @details 先把全局寄存器类型切换为 SCIx_SCIFA_REGTYPE，再复用
 *          scif_default_terminal_init() 完成设备树解析与控制器初始化。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 恒返回 VMM_OK
 *
 * @note scif_default_terminal_init() 的返回值被丢弃，即使 reg 映射失败也报告
 *       成功，属代码现状，本批仅登记不改。
 */
static int __init scifa_default_terminal_init(vmm_device_tree_node_t *node)
{
    scif_regtype = SCIx_SCIFA_REGTYPE;
    scif_default_terminal_init(node);

    return VMM_OK;
}

static struct default_terminal_ops scif_ops = {
    .putc = scif_default_terminal_putc, .getc = scif_default_terminal_getc, .init = scif_default_terminal_init};

static struct default_terminal_ops scifa_ops = {
    .putc = scif_default_terminal_putc, .getc = scif_default_terminal_getc, .init = scifa_default_terminal_init};

#else

#define scif_ops  unknown_ops
#define scifa_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_BCM283X_MU)

#include <drv/serial/bcm283x_mu.h>

static virtual_addr_t bcm283x_mu_default_terminal_base;
static uint32_t       bcm283x_mu_default_terminal_inclk;
static uint32_t       bcm283x_mu_default_terminal_baud;
static bool           bcm283x_mu_default_terminal_skip_baud_config;

/**
 * @brief 通过 BCM283x mini UART 输出一个字符
 *
 * @details 读 LSR 检查 TX_EMPTY 位，未置位返回失败；否则写 IO 寄存器（底层
 *          写入前会自旋等待 TX_EMPTY）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送 FIFO 未空返回 VMM_ERR_FAIL
 */
static int bcm283x_mu_default_terminal_putc(uint8_t ch)
{
    if (!bcm283x_mu_lowlevel_can_putc(bcm283x_mu_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    bcm283x_mu_lowlevel_putc(bcm283x_mu_default_terminal_base, ch);
    return VMM_OK;
}

/**
 * @brief 从 BCM283x mini UART 读取一个字符
 *
 * @details 读 LSR 检查 RX_READY 位，未置位返回失败；否则读 IO 寄存器并取低
 *          8 位（底层读取前会自旋等待 RX_READY）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int bcm283x_mu_default_terminal_getc(uint8_t *ch)
{
    if (!bcm283x_mu_lowlevel_can_getc(bcm283x_mu_default_terminal_base)) {
        return VMM_ERR_FAIL;
    }

    *ch = bcm283x_mu_lowlevel_getc(bcm283x_mu_default_terminal_base);
    return VMM_OK;
}

/**
 * @brief 初始化 BCM283x mini UART 默认终端
 *
 * @details 映射 reg[0]、读取 clock-frequency（失败则跳过波特率配置）与
 *          baudrate（缺省 115200），调用 bcm283x_mu_lowlevel_init()：等发送
 *          FIFO 变空、关闭收发与中断、按波特率设置分频后重新使能。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init bcm283x_mu_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, &bcm283x_mu_default_terminal_base, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &bcm283x_mu_default_terminal_inclk);

    if (rc) {
        bcm283x_mu_default_terminal_skip_baud_config = TRUE;
    } else {
        bcm283x_mu_default_terminal_skip_baud_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &bcm283x_mu_default_terminal_baud)) {
        bcm283x_mu_default_terminal_baud = 115200;
    }

    bcm283x_mu_lowlevel_init(
        bcm283x_mu_default_terminal_base, bcm283x_mu_default_terminal_skip_baud_config, bcm283x_mu_default_terminal_baud,
        bcm283x_mu_default_terminal_inclk);

    return VMM_OK;
}

static struct default_terminal_ops bcm283x_mu_ops = {
    .putc = bcm283x_mu_default_terminal_putc, .getc = bcm283x_mu_default_terminal_getc, .init = bcm283x_mu_default_terminal_init};

#else

#define bcm283x_mu_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_ZYNQ_UART)

#include <drv/serial/zynq-uart.h>

struct zynq_uart_private uart_port;

/**
 * @brief 从 Zynq UART 读取一个字符
 *
 * @details 读通道状态寄存器 channel_sts 的 RXEMPTY 位，置位（无数据）返回
 *          失败；否则读 TX/RX FIFO 寄存器并取低 8 位（底层读取前会自旋等待
 *          RXEMPTY 清零）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int zynq_uart_default_terminal_getc(uint8_t *ch)
{
    if (!zynq_uart_lowlevel_can_getc(uart_port.regs)) {
        return VMM_ERR_FAIL;
    }

    *ch = zynq_uart_lowlevel_getc(uart_port.regs);
    return VMM_OK;
}

/**
 * @brief 通过 Zynq UART 输出一个字符
 *
 * @details 读 channel_sts 的 TXEMPTY 位，未置位返回失败；否则写 TX/RX FIFO
 *          寄存器（底层写入前会自旋等待 TXEMPTY）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送通路忙返回 VMM_ERR_FAIL
 */
static int zynq_uart_default_terminal_putc(uint8_t ch)
{
    if (!zynq_uart_lowlevel_can_putc(uart_port.regs)) {
        return VMM_ERR_FAIL;
    }

    zynq_uart_lowlevel_putc(uart_port.regs, ch);
    return VMM_OK;
}

/**
 * @brief 初始化 Zynq UART 默认终端
 *
 * @details 映射 reg[0] 到 uart_port.regs，读取 clock-frequency（失败则跳过
 *          波特率配置）与 baudrate（缺省 115200），调用
 *          zynq_uart_lowlevel_init() 配置波特率与 8N1 并使能收发。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init zynq_uart_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, (virtual_addr_t *)&uart_port.regs, 0);

    if (rc) {
        return rc;
    }

    rc = vmm_device_tree_clock_frequency(node, &uart_port.input_clock);

    if (rc) {
        uart_port.skip_baudrate_config = TRUE;
    } else {
        uart_port.skip_baudrate_config = FALSE;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &uart_port.baudrate)) {
        uart_port.baudrate = 115200;
    }

    zynq_uart_lowlevel_init(&uart_port);

    return VMM_OK;
}

static struct default_terminal_ops zynq_uart_ops = {
    .putc = zynq_uart_default_terminal_putc, .getc = zynq_uart_default_terminal_getc, .init = zynq_uart_default_terminal_init};
#else

#define zynq_uart_ops unknown_ops

#endif

#if defined(CONFIG_SERIAL_XLNX_UARTLITE)

#include <drv/serial/xlnx-uartlite.h>

struct xlnx_uartlite_priv uart_port;

/**
 * @brief 从 Xilinx UARTLite 读取一个字符
 *
 * @details 读状态寄存器 STAT 的 RX_FIFO_VALID_DATA 位，无数据返回失败；否则
 *          读 RX FIFO 寄存器并截断为 8 位（底层读取前会自旋等待数据有效）。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，接收 FIFO 为空返回 VMM_ERR_FAIL
 */
static int xlnx_uartlite_default_terminal_getc(uint8_t *ch)
{
    if (!xlnx_uartlite_lowlevel_can_getc(uart_port.regs)) {
        return VMM_ERR_FAIL;
    }

    *ch = xlnx_uartlite_lowlevel_getc(uart_port.regs);
    return VMM_OK;
}

/**
 * @brief 通过 Xilinx UARTLite 输出一个字符
 *
 * @details 读状态寄存器 STAT 的 TX_FIFO_FULL 位，已满返回失败；否则写 TX FIFO
 *          寄存器（底层写入前会自旋等待 FIFO 非满）。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送 FIFO 已满返回 VMM_ERR_FAIL
 */
static int xlnx_uartlite_default_terminal_putc(uint8_t ch)
{
    if (!xlnx_uartlite_lowlevel_can_putc(uart_port.regs)) {
        return VMM_ERR_FAIL;
    }

    xlnx_uartlite_lowlevel_putc(uart_port.regs, ch);
    return VMM_OK;
}

/**
 * @brief 初始化 Xilinx UARTLite 默认终端
 *
 * @details 映射 reg[0] 到 uart_port.regs，调用
 *          xlnx_uartlite_lowlevel_init() 向控制寄存器写入 RST_RX_FIFO 与
 *          RST_TX_FIFO 复位收发 FIFO（保持中断关闭）；该控制器波特率由硬件
 *          固定，故不读取时钟与 baudrate 属性。
 *
 * @param[in] node console 对应的设备树节点
 *
 * @return 成功返回 VMM_OK，reg 映射失败时返回对应错误码
 */
static int __init xlnx_uartlite_default_terminal_init(vmm_device_tree_node_t *node)
{
    int rc;

    rc = vmm_device_tree_regmap(node, (virtual_addr_t *)&uart_port.regs, 0);

    if (rc) {
        return rc;
    }

    xlnx_uartlite_lowlevel_init(&uart_port);

    return VMM_OK;
}

static struct default_terminal_ops xlnx_uartlite_ops = {
    .putc = xlnx_uartlite_default_terminal_putc, .getc = xlnx_uartlite_default_terminal_getc, .init = xlnx_uartlite_default_terminal_init};
#else

#define xlnx_uartlite_ops unknown_ops

#endif

static struct vmm_device_tree_nodeid default_terminal_devid_table[] = {
    {.compatible = "arm,pl011", .data = &pl011_ops},
    {.compatible = "ns8250", .data = &uart8250_ops},
    {.compatible = "ns16450", .data = &uart8250_ops},
    {.compatible = "ns16550a", .data = &uart8250_ops},
    {.compatible = "ns16550", .data = &uart8250_ops},
    {.compatible = "ns16750", .data = &uart8250_ops},
    {.compatible = "ns16850", .data = &uart8250_ops},
    {.compatible = "snps,dw-apb-uart", .data = &uart8250_ops},
    {.compatible = "st16654", .data = &omapuart_ops},
    {.compatible = "freescale", .data = &imx_ops},
    {.compatible = "imx-uart", .data = &imx_ops},
    {.compatible = "freescale,imx-uart", .data = &imx_ops},
    {.compatible = "samsung", .data = &samsung_ops},
    {.compatible = "exynos4210-uart", .data = &samsung_ops},
    {.compatible = "samsung,exynos4210-uart", .data = &samsung_ops},
    {.compatible = "renesas,scif", .data = &scif_ops},
    {.compatible = "renesas,scifa", .data = &scifa_ops},
    {.compatible = "brcm,bcm283x-mu", .data = &bcm283x_mu_ops},
    {.compatible = "cdns,uart-r1p12", .data = &zynq_uart_ops},
    {.compatible = "xlnx,xuartps", .data = &zynq_uart_ops},
    {.compatible = "xlnx,opb-uartlite-1.00.b", .data = &xlnx_uartlite_ops},
    {.compatible = "xlnx,xps-uartlite-1.00.a", .data = &xlnx_uartlite_ops},
    {/* end of list */},
};

static const struct default_terminal_ops *ops = &unknown_ops;

/**
 * @brief 设置默认终端的初始操作集
 *
 * @param initial_ops 初始默认终端操作集；为 NULL 时保持原有操作集不变
 *
 * @details 供各架构在设备树尚未就绪前提供早期终端实现。
 */
void default_terminal_set_initial_ops(struct default_terminal_ops *initial_ops)
{
    if (initial_ops) {
        ops = initial_ops;
    }
}

/**
 * @brief 通过默认终端输出一个字符
 *
 * @param ch 待输出的字符
 * @return 由当前终端操作集的 putc 决定：成功返回 VMM_OK，
 *         发送缓冲不可用或未配置终端时返回 VMM_ERR_FAIL
 */
int arch_default_terminal_putc(uint8_t ch)
{
    return ops->putc(ch);
}

/**
 * @brief 从默认终端读取一个字符
 *
 * @param ch 输出：读取到的字符
 * @return 由当前终端操作集的 getc 决定：成功返回 VMM_OK，
 *         接收缓冲为空或未配置终端时返回 VMM_ERR_FAIL
 */
int arch_default_terminal_getc(uint8_t *ch)
{
    return ops->getc(ch);
}

/**
 * @brief 根据设备树选择并初始化默认终端
 *
 * @return 返回所选终端操作集 init 的返回值；chosen 节点缺失或不可用时
 *         返回 VMM_ERR_NODEV，未找到 console 属性或节点时返回初始
 *         操作集 init(NULL) 的返回值
 *
 * @details 依次读取 /chosen 节点的 console 与 stdout-path 属性定位终端节点，
 *          用 default_terminal_devid_table 匹配 compatible 以确定操作集；
 *          未找到 console 时回退到初始（早期）终端操作集。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int __init arch_default_terminal_init(void)
{
    int                                  rc;
    const char                          *attr;
    vmm_device_tree_node_t              *node;
    const struct vmm_device_tree_nodeid *nodeid;

    /* Find chosen node */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node || !vmm_device_tree_is_available(node)) {
        vmm_device_tree_dref_node(node);
        return VMM_ERR_NODEV;
    }

    /* Find console from chosen node */
    rc = vmm_device_tree_read_string(node, VMM_DEVICE_TREE_CONSOLE_ATTR_NAME, &attr);

    if (rc) {
        rc = vmm_device_tree_read_string(node, VMM_DEVICE_TREE_STDOUT_ATTR_NAME, &attr);
    }

    /* De-reference chosen node because we don't need it anymore. */
    vmm_device_tree_dref_node(node);

    /* If we did not find console */
    if (rc) {
        /* Use initial default_terminal ops */
        return ops->init(NULL);
    }

    /* Find console node */
    node = vmm_device_tree_getnode(attr);

    if (!node) {
        /* Use initial default_terminal ops */
        return ops->init(NULL);
    }

    /* Find matching default_terminal ops based on console node */
    nodeid = vmm_device_tree_match_node(default_terminal_devid_table, node);

    if (nodeid) {
        ops = nodeid->data;
    }

    /* Use matching console default_terminal ops */
    rc = ops->init(node);
    vmm_device_tree_dref_node(node);

    return rc;
}
