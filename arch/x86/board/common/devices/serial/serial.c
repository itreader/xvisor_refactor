/**
 * Copyright (c) 2021 Himanshu Chauhan.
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
 * @file serial.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief Serial console
 */

#include <brd_default_terminal.h>
#include <drv/input.h>
#include <drv/serial/8250-uart.h>
#include <libs/fifo.h>
#include <libs/video_terminal_emulate.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_params.h>
#include <vmm_types.h>

#if defined(CONFIG_SERIAL_8250_UART)

static struct uart_8250_port uart8250_port;

/**
 * @brief 解析早期串口的 "地址,波特率,时钟" 选项串
 *
 * @details 以逗号分隔依次取三个字段：地址按 16 进制解析，值为 0 时取
 *          0x3f8、为 1 时取 0x2f8（端口助记），其余为实际 I/O 端口；波特率
 *          按十进制解析，默认 115200；时钟按十进制解析，默认 24000000。
 *          空字段仍按位置推进，对应参数保持默认值。
 *
 * @param[in,out] options 待解析的字符串，strtok_r 会就地写入分隔符
 * @param[out] addr 解析出的串口寄存器基址
 * @param[out] baud 解析出的波特率
 * @param[out] clock 解析出的输入时钟频率
 *
 * @return 恒返回 VMM_OK
 */
static int parse_early_serial_options(char *options, physical_addr_t *addr, uint32_t *baud, uint32_t *clock)
{
    char       *opt_token, *opt_save;
    const char *opt_delim = ",";
    uint32_t    opt_tok_len;
    uint32_t    opt_number = 0;
    char       *token;

    *addr  = 0x3f8;
    *baud  = 115200;
    *clock = 24000000;

    for (opt_token = strtok_r(options, opt_delim, &opt_save); opt_token; opt_token = strtok_r(NULL, opt_delim, &opt_save)) {

        /* @,11520,24000000 -> @, is empty */
        opt_tok_len = strlen(opt_token);

        /* Empty */
        if (!opt_tok_len) {
            opt_number++;
            continue;
        }

        token = skip_spaces(opt_token);

        switch (opt_number) {
            case 0:
                *addr = (physical_addr_t)strtoull(token, NULL, 16);

                /* Port mnenomics */
                if (*addr == 0) {
                    *addr = 0x3f8;
                } else if (*addr == 1) {
                    *addr = 0x2f8;
                }

                opt_number++;
                break;

            case 1:
                *baud = strtoul(token, NULL, 10);
                opt_number++;
                break;

            case 2:
                *clock = strtoul(token, NULL, 10);
                opt_number++;
                break;
            default:
                break;
        }
    }

    return VMM_OK;
}

/**
 * @brief 早期串口输出一个字符（轮询 THRE）
 *
 * @details 检查线路状态寄存器 LSR 的 THRE（发送保持寄存器空）位，未就绪立即
 *          返回失败；就绪则把字符写入 THR。底层 putc 写前会再次检查 THRE，
 *          不满足时丢弃该字符，因此本函数是非阻塞的。
 *
 * @param[in] ch 待发送字节
 *
 * @return 发送成功返回 VMM_OK，发送保持寄存器未就绪返回 VMM_ERR_FAIL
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
 * @brief 配置并启动早期 8250 串口
 *
 * @details 用给定基址、波特率与输入时钟填充全局 uart8250_port，寄存器步进固定
 *          为 2、寄存器宽度为 1，调用 uart_8250_lowlevel_init() 完成分频与
 *          8N1 配置，然后让 early_putc 指向 uart8250_default_terminal_putc，
 *          使设备树就绪前的 vmm_printf 走该串口。
 *
 * @param[in] addr 串口寄存器 I/O 基址
 * @param[in] baud 波特率
 * @param[in] clock 输入时钟频率
 *
 * @return 恒返回 VMM_OK
 */
static int setup_early_serial_console(physical_addr_t addr, uint32_t baud, uint32_t clock)
{
    uart8250_port.base        = addr;
    uart8250_port.input_clock = clock;
    uart8250_port.baudrate    = baud;
    uart8250_port.reg_shift   = 2;
    uart8250_port.reg_width   = 1;

    uart_8250_lowlevel_init(&uart8250_port);

    early_putc = &uart8250_default_terminal_putc;

    return VMM_OK;
}

/**
 * @brief 解析 earlyprint= 参数并初始化早期串口控制台
 *
 * @details 以 '@' 分隔参数：第一段与 SERIAL_CONSOLE_NAME 比较判断是否为本串口，
 *          命中后把第二段交给 parse_early_serial_options() 解析并调用
 *          setup_early_serial_console() 完成初始化。
 *
 * @param[in,out] setup_string 形如 "serial@<addr>,<baud>,<clock>" 的参数字符串，
 *                             strtok_r 会就地修改
 *
 * @return 解析并初始化成功返回 VMM_OK，名称不匹配或参数缺失返回 VMM_ERR_FAIL
 */
int init_early_serial_console(char *setup_string)
{
    char           *port_token, *port_save;
    const char     *port_delim = "@";
    uint32_t        centry = 0, found = 0, port_tok_len, check_len;
    physical_addr_t addr;
    uint32_t        baud, clock;

    for (port_token = strtok_r(setup_string, port_delim, &port_save); port_token; port_token = strtok_r(NULL, port_delim, &port_save)) {
        port_tok_len = strlen(port_token);

        if (!centry) {

            check_len = (strlen(SERIAL_CONSOLE_NAME) > port_tok_len ? port_tok_len : strlen(SERIAL_CONSOLE_NAME));

            if (!strncmp(setup_string, SERIAL_CONSOLE_NAME, check_len)) {
                found = 1;
            }
        } else {
            if (found) {
                if (parse_early_serial_options(port_token, &addr, &baud, &clock) != VMM_OK) {
                    return VMM_ERR_FAIL;
                }

                setup_early_serial_console(addr, baud, clock);
                found = 0;
                return VMM_OK;
            }
        }

        centry++;
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 从早期 8250 串口轮询读取一个字符
 *
 * @details 检查 LSR 的 DR（数据就绪）位，无数据立即返回失败；有数据则读取 RBR
 *          写入 *ch。底层 getc 会再次检查 DR，未就绪时返回 0。
 *
 * @param[out] ch 读到的字符
 *
 * @return 读到字符返回 VMM_OK，无数据可读返回 VMM_ERR_FAIL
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
 * @brief 正式初始化 8250 默认终端
 *
 * @details get_serial_default_terminal_ops() 已按设备树填好 uart8250_port 的
 *          基址、时钟、波特率与寄存器属性，这里调用
 *          uart_8250_lowlevel_init() 重新编程分频与线路控制。
 *
 * @return 恒返回 VMM_OK
 */
static int __init uart8250_default_terminal_init(void)
{
    uart_8250_lowlevel_init(&uart8250_port);

    return VMM_OK;
}

static struct default_terminal_ops uart8250_ops = {
    .putc = uart8250_default_terminal_putc, .getc = uart8250_default_terminal_getc, .init = uart8250_default_terminal_init};

/*-------------- UART DEFTERM --------------- */
static struct vmm_device_tree_nodeid default_terminal_devid_table[] = {
    {.compatible = "ns8250", .data = &uart8250_ops},
    {.compatible = "ns16450", .data = &uart8250_ops},
    {.compatible = "ns16550a", .data = &uart8250_ops},
    {.compatible = "ns16550", .data = &uart8250_ops},
    {.compatible = "ns16750", .data = &uart8250_ops},
    {.compatible = "ns16850", .data = &uart8250_ops},
    {/* end of list */},
};

/**
 * @brief 依据设备树选择 8250 串口默认终端的操作集
 *
 * @details 取 /chosen 节点并按 data 中的 "serial@0"/"serial@1" 把 console 属性
 *          设为对应的 DTS 路径（无法识别时退化为 serial0），重新读取 console
 *          属性得到目标节点；再用 compatible 匹配 ns8250/ns16xxx 设备表取得
 *          操作集，并把节点的 reg 基址、clock-frequency、baudrate（缺省
 *          115200）、reg-shift（缺省 2）、reg-io-width（缺省 1）填入全局端口。
 *
 * @param[in] data 命令行 console 字符串，取值为 "serial@0" 或 "serial@1"
 *
 * @return 匹配成功返回 8250 默认终端操作集，chosen 节点缺失、属性读取或时钟
 *         频率获取失败、compatible 不匹配时返回 NULL
 *
 * @note 写入 /chosen 的 console 属性时未检查 vmm_device_tree_setattr() 的返回
 *       值，失败后仍继续读取属性，属代码现状，本批仅登记不改。
 */
struct default_terminal_ops *get_serial_default_terminal_ops(void *data)
{
    int                                  rc;
    const char                          *attr = NULL;
    vmm_device_tree_node_t              *node;
    const struct vmm_device_tree_nodeid *nodeid;
    struct default_terminal_ops         *ops = NULL;
    physical_addr_t                      addr;
    char                                *cmdline_console_string = (char *)data;

    /* Find choosen console node */
    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node) {
        return NULL;
    }

    if (!strcmp(cmdline_console_string, "serial@0")) {
        attr = SERIAL0_CONFIG_DTS_PATH;
    } else if (!strcmp(cmdline_console_string, "serial@1")) {
        attr = SERIAL1_CONFIG_DTS_PATH;
    } else { /* if incorrectly specified, default to serial port 0 */
        attr = SERIAL0_CONFIG_DTS_PATH;
    }

    rc = vmm_device_tree_setattr(node, VMM_DEVICE_TREE_CONSOLE_ATTR_NAME, (void *)attr, VMM_DEVICE_TREE_ATTRTYPE_STRING, strlen(attr) + 1, FALSE);

    rc = vmm_device_tree_read_string(node, VMM_DEVICE_TREE_CONSOLE_ATTR_NAME, &attr);
    vmm_device_tree_dref_node(node);

    if (rc) {
        return NULL;
    }

    node = vmm_device_tree_getnode(attr);

    if (!node) {
        return NULL;
    }

    /* Find appropriate default_terminal ops */
    nodeid = vmm_device_tree_match_node(default_terminal_devid_table, node);

    if (!nodeid) {
        return NULL;
    }

    ops = (struct default_terminal_ops *)nodeid->data;

    if (vmm_device_tree_read_physaddr(node, VMM_DEVICE_TREE_REG_ATTR_NAME, &addr) == VMM_OK) {
        uart8250_port.base = (virtual_addr_t)addr;
    }

    rc = vmm_device_tree_clock_frequency(node, &uart8250_port.input_clock);

    if (rc) {
        return NULL;
    }

    if (vmm_device_tree_read_u32(node, "baudrate", &uart8250_port.baudrate)) {
        uart8250_port.baudrate = 115200;
    }

    if (vmm_device_tree_read_u32(node, "reg-shift", &uart8250_port.reg_shift)) {
        uart8250_port.reg_shift = 2;
    }

    if (vmm_device_tree_read_u32(node, "reg-io-width", &uart8250_port.reg_width)) {
        uart8250_port.reg_width = 1;
    }

    return ops;
}
#else
/**
 * @brief 获取 UART 8250 默认终端操作函数集（未启用 8250 驱动时的桩）
 *
 * @return 恒返回 NULL，表示当前配置不提供串口默认终端
 */
struct default_terminal_ops *get_uart8250_default_terminal_ops(void)
{
    return NULL;
}
#endif
