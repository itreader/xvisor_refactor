/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file cmd_vserial.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief vserial 命令实现
 *
 * @details 向管理终端提供 `vserial` 命令，把某个虚拟串口（`struct vmm_vserial`）
 *          与本地字符设备桥接起来：`list` 遍历所有虚拟串口，`bind` 进入交互式
 *          转发循环（本地键入送往串口，串口数据回显到终端，并用一个小型 ANSI
 *          转义序列解析器处理光标定位等控制序列，`Esc x q` 退出），
 *          `dump` 只读取有限字节后返回。
 *          收发分别依赖 `vmm_vserial_register_receiver()`/`vmm_vserial_send()`。
 */

#include <libs/stringlib.h>
#include <vio/vmm_vserial.h>
#include <vmm_command_manager.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** @name 模块元数据
 *  @{ */
#define MODULE_DESC      "Command vserial"    /**< 模块描述 */
#define MODULE_AUTHOR    "Anup Patel"         /**< 模块作者 */
#define MODULE_LICENSE   "GPL"                /**< 模块许可证 */
#define MODULE_IPRIORITY (VMM_VSERIAL_IPRIORITY + 1) /**< 在虚拟串口核心之后初始化 */
#define MODULE_INIT      cmd_vserial_init     /**< 模块初始化函数名 */
#define MODULE_EXIT      cmd_vserial_exit     /**< 模块退出函数名 */
/**@}*/

/**
 * @brief 输出 `vserial` 命令的用法说明
 *
 * @details 打印 `bind`、`dump`、`help`、`list` 四个子命令的语法。
 *
 * @param[in] cdev 输出目标字符设备
 */
static void cmd_vserial_usage(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "Usage:\n");
    vmm_cdev_printf(cdev, "   vserial bind <name>\n");
    vmm_cdev_printf(cdev, "   vserial dump <name> [<byte_count>]\n");
    vmm_cdev_printf(cdev, "   vserial help\n");
    vmm_cdev_printf(cdev, "   vserial list\n");
}

/** @name ANSI 转义序列缓冲容量
 *  @{ */
#define VSERIAL_ESCMD_SIZE (17 * 3) /**< 单条转义序列的字节缓冲长度 */
#define VSERIAL_ESC_NPAR   (16)    /**< 一条转义序列最多解析的参数个数 */
/**@}*/

/**
 * @brief 串口接收上下文：把收到的字节流回显到终端并过滤 ANSI 转义序列
 *
 * @details 作为 `vmm_vserial_register_receiver()` 的 `private` 传入，
 *          在 `cmd_vserial_recv()` 及其辅助函数中逐字节推进状态机。
 */
struct cmd_vserial_recvcntx {
    const char        *name;             /**< 显示前缀用的虚拟串口名 */
    int                chcount;          /**< 剩余回显字节数，-1 表示不限制 */
    uint8_t            esc_cmd[VSERIAL_ESCMD_SIZE]; /**< 正在累积的转义序列原始字节 */
    uint16_t           esc_attrib[VSERIAL_ESC_NPAR]; /**< 从数字与 ';' 解析出的参数 */
    uint8_t            esc_cmd_count;    /**< `esc_cmd` 中已累积的字节数 */
    uint8_t            esc_attrib_count; /**< 当前参数下标（每见一个 ';' 自增） */
    bool               esc_cmd_active;   /**< 是否处于转义序列接收状态 */
    vmm_char_device_t *cdev;             /**< 回显目标字符设备 */
};

/**
 * @brief 回显一个普通（非转义）字符
 *
 * @details 对 回车符 与 换行符 不输出原字符，而是先输出回车或换行再补上
 *          `[<串口名>] ` 前缀，使每一行都带来源标注；其它字符原样写入终端。
 *
 * @param[in] v   接收上下文，使用其 `cdev` 与 `name`
 * @param[in] ch  待回显的字节
 * @return 固定返回 VMM_OK
 */
static int cmd_vserial_recv_putchar(struct cmd_vserial_recvcntx *v, uint8_t ch)
{
    switch (ch) {
        case '\r':
            vmm_cdev_printf(v->cdev, "\r[%s] ", v->name);
            break;

        case '\n':
            vmm_cdev_printf(v->cdev, "\n[%s] ", v->name);
            break;

        default:
            vmm_cdev_putc(v->cdev, ch);
            break;
    };

    return VMM_OK;
}

/**
 * @brief 进入转义序列接收状态：复位累积器
 *
 * @param[in,out] v 接收上下文；置 `esc_cmd_active` 为 TRUE，清零
 *                  `esc_cmd_count`、`esc_attrib_count` 与 `esc_attrib[0]`
 * @return 固定返回 VMM_OK
 */
static int cmd_vserial_recv_startesc(struct cmd_vserial_recvcntx *v)
{
    v->esc_cmd_active   = TRUE;
    v->esc_cmd_count    = 0;
    v->esc_attrib_count = 0;
    v->esc_attrib[0]    = 0;
    return VMM_OK;
}

/**
 * @brief 结束一条转义序列：原样透传到终端并退出转义状态
 *
 * @details 在累积字节末尾补终止符（下标取 `esc_cmd_count`，越界时退化为
 *          `sizeof(esc_cmd) - 1`），随后向 `cdev` 写入 ESC 转义字符与整个
 *          `esc_cmd` 字符串，最后把 `esc_cmd_active` 置回 FALSE。
 *          即本函数不解释序列含义，只负责"看不见地转发"。
 *
 * @param[in,out] v 接收上下文；写 `esc_cmd` 终止符、清 `esc_cmd_active`
 * @return 固定返回 VMM_OK
 *
 * @note 缓冲被填满时终止符覆盖了最后一个有效字节，且此时并没有换行或截断
 *       提示；转义序列的语义完全交给真实终端处理。属代码现状，本批仅登记不改。
 */
static int cmd_vserial_recv_flushesc(struct cmd_vserial_recvcntx *v)
{
    uint32_t index    = v->esc_cmd_count < sizeof(v->esc_cmd) ? v->esc_cmd_count : sizeof(v->esc_cmd) - 1;
    v->esc_cmd[index] = '\0';
    vmm_cdev_putc(v->cdev, '\e');
    vmm_cdev_puts(v->cdev, (char *)v->esc_cmd);
    v->esc_cmd_active = FALSE;
    return VMM_OK;
}

/**
 * @brief 转义序列状态机：累积一个字节并按序列类型处理
 *
 * @details 先把 `ch` 追加到 `esc_cmd`（缓冲已满则立即 flush 并返回），
 *          再按 `esc_cmd[0]` 分派：
 *          - 单字符 ESC 序列（`c` 复位、`r` 允许滚动、`D` 下滚、`M` 上滚、
 *            `E` 换行、`7` 保存光标、`8` 恢复光标）直接 flush 透传；
 *          - `[`（CSI）在只有前缀时继续等待，随后按最后一个字节处理：
 *            数字累加进 `esc_attrib[esc_attrib_count]`；`;` 推进到下一个参数；
 *            `A`/`B`/`C`/`D`/`m`/`c`/`s`/`u`/`J` flush 透传；
 *            `n` 在参数为 5（请求终端状态）或 6（请求光标位置）时 flush，
 *            然后退出转义状态；
 *            `H`/`f`（光标定位）用 `vmm_sprintf()` 生成 `[<串口名>] ` 前缀：
 *            只有一个参数时 flush 后打印前缀，否则先把光标定位到
 *            (第 0 参数, 0)，打印前缀，再把光标定位到
 *            (第 0 参数, 第 1 参数 + 前缀长度) 以补偿前缀占用的列；
 *          - 其它序列跳到 `unhandled` 标签，同样 flush 透传。
 *
 * @param[in,out] v  接收上下文；读写 `esc_cmd`、`esc_attrib` 及其计数、
 *                   `esc_cmd_active`，并通过 `cdev` 输出
 * @param[in]     ch 转义序列中的一个字节（不含起始的 ESC 转义字符）
 * @return 固定返回 VMM_OK
 *
 * @note `esc_attrib_count` 在遇到每个 `;` 时自增且不校验
 *       `VSERIAL_ESC_NPAR`（16），串口侧发来超过 16 个参数的 CSI 序列会越界
 *       写 `esc_attrib`。属代码现状，本批仅登记不改。
 * @note 前缀写入固定长度 `char str[32]`，串口名超过 30 字符时 `vmm_sprintf()`
 *       会溢出栈缓冲。属代码现状，本批仅登记不改。
 */
static int cmd_vserial_recv_putesc(struct cmd_vserial_recvcntx *v, uint8_t ch)
{
    char str[32];

    if (v->esc_cmd_count < VSERIAL_ESCMD_SIZE) {
        v->esc_cmd[v->esc_cmd_count] = ch;
        v->esc_cmd_count++;
    } else {
        cmd_vserial_recv_flushesc(v);
        return VMM_OK;
    }

    switch (v->esc_cmd[0]) {
        case 'c': /* Reset */
        case 'r': /* Enable Scrolling */
        case 'D': /* Scroll Down one line or linefeed */
        case 'M': /* Scroll Up one line or reverse-linefeed */
        case 'E': /* Newline */
        case '7': /* Save Cursor Position and Attrs */
        case '8': /* Restore Cursor Position and Attrs */
            cmd_vserial_recv_flushesc(v);
            break;

        case '[': /* CSI codes */
            if (v->esc_cmd_count == 1) {
                break;
            }

            switch (v->esc_cmd[v->esc_cmd_count - 1]) {
                case '0':
                case '1':
                case '2':
                case '3':
                case '4':
                case '5':
                case '6':
                case '7':
                case '8':
                case '9':
                    v->esc_attrib[v->esc_attrib_count] *= 10;
                    v->esc_attrib[v->esc_attrib_count] += (v->esc_cmd[v->esc_cmd_count - 1] - '0');
                    break;

                case ';':
                    v->esc_attrib_count++;
                    v->esc_attrib[v->esc_attrib_count] = 0;
                    break;

                case 'D': /* Move Left */
                case 'C': /* Move Right */
                case 'B': /* Move Down */
                case 'A': /* Move Up */
                case 'm': /* Set Display Attributes */
                case 'c': /* Request Terminal Type */
                    cmd_vserial_recv_flushesc(v);
                    break;

                case 'n':
                    switch (v->esc_attrib[0]) {
                        case 5: /* Request Terminal Status */
                        case 6: /* Request Cursor Position */
                            cmd_vserial_recv_flushesc(v);
                            break;
                        default:
                            break;
                    };

                    v->esc_cmd_active = FALSE;

                    break;

                case 's': /* Save Cursor Position */
                case 'u': /* Restore Cursor Position */
                    cmd_vserial_recv_flushesc(v);
                    break;

                case 'H': /* Cursor Home */
                case 'f': /* Force Cursor Position */
                    vmm_sprintf(str, "[%s] ", v->name);

                    if (v->esc_attrib_count == 0) {
                        cmd_vserial_recv_flushesc(v);
                        vmm_cdev_puts(v->cdev, str);
                    } else {
                        vmm_cdev_printf(v->cdev, "\e[%d;%df", v->esc_attrib[0], 0);
                        vmm_cdev_puts(v->cdev, str);
                        vmm_cdev_printf(v->cdev, "\e[%d;%zuf", v->esc_attrib[0], v->esc_attrib[1] + strlen(str));
                    }

                    v->esc_cmd_active = FALSE;
                    break;

                case 'J': /* Clear screen */
                    cmd_vserial_recv_flushesc(v);
                    break;

                default:
                    goto unhandled;
            }

            break;

        default:
            goto unhandled;
    };

    return VMM_OK;

unhandled:
    cmd_vserial_recv_flushesc(v);

    return VMM_OK;
}

/**
 * @brief 虚拟串口接收回调：把一个收到的字节交给回显状态机
 *
 * @details `private` 为 `struct cmd_vserial_recvcntx *`。上下文为空或
 *          `chcount` 已耗尽时直接丢弃；处于转义状态则继续累积；收到 ESC 转义字符
 *          则进入转义状态；否则回显字符并在 `chcount > 0` 时递减。
 *
 * @param[in] vser    产生该字节的虚拟串口（本回调未使用）
 * @param[in] private 接收上下文，即 `struct cmd_vserial_recvcntx *`
 * @param[in] ch      收到的字节
 *
 * @note 转义序列分支不递减 `chcount`，因此 `dump` 的字节计数只统计普通字符。
 *       属代码现状，本批仅登记不改。
 */
static void cmd_vserial_recv(struct vmm_vserial *vser, void *private, uint8_t ch)
{
    struct cmd_vserial_recvcntx *v;
    v = (struct cmd_vserial_recvcntx *)private;

    if (!v) {
        return;
    }

    if (!v->chcount) {
        return;
    }

    if (v->esc_cmd_active) {
        cmd_vserial_recv_putesc(v, ch);
    } else if (ch == '\e') {
        cmd_vserial_recv_startesc(v);
    } else {
        cmd_vserial_recv_putchar(v, ch);

        if (-1 < v->chcount) {
            if (v->chcount) {
                v->chcount--;
            }
        }
    }
}

/**
 * @brief 执行 `vserial bind <name>`：本地终端与虚拟串口双向转发
 *
 * @details 先用 `vmm_vserial_find()` 按名字查找虚拟串口，找不到则打印提示并失败；
 *          否则初始化接收上下文（`chcount = -1` 表示回显不限量）并调用
 *          `vmm_vserial_register_receiver()` 注册 `cmd_vserial_recv`，
 *          之后进入无限循环：
 *          - 用 `vmm_scanchars(cdev, &ch, 1, TRUE)` 取本地输入，取不到时
 *            `vmm_scheduler_yield()` 让出 CPU；
 *          - 普通字符走 `send_ch_continue`，用
 *            `while (!vmm_vserial_send(vser, &ch, 1))` 重试直到对端接收；
 *          - 本地 ESC 开启转义解析：`x` 后跟 `q` 跳到 `send_break` 结束会话，
 *            其它 `x` 组合与未识别序列走 `send_eflush_continue` 原样转发；
 *            `[` 序列把数字累积进 `eattrib`、以 `';'` 分隔参数，收到 `R`
 *            （光标位置上报）时把应答改写为"左方括号、行号、分号、列号、R"，
 *            其中列要减去 `strlen(name) + 3` 以抵消回显前缀（左方括号、串口名、
 *            右方括号、空格）占用的宽度；
 *          - 退出前打印换行并调用 `vmm_vserial_unregister_receiver()` 注销。
 *
 * @param[in] cdev 本地管理终端字符设备
 * @param[in] name 虚拟串口名称，需与 `vmm_vserial_find()` 精确匹配
 * @return 找到串口并正常退出返回 VMM_OK；串口不存在返回 VMM_ERR_FAIL；
 *         接收器注册或注销失败返回其错误码
 *
 * @note `struct cmd_vserial_recvcntx` 与 `ecmd`/`eattrib` 均为栈对象，
 *       接收器只在本函数存活期间注册，返回前注销，因此生命周期是安全的。
 * @note 参数数组声明为 `eattrib[2]`，但 `';'` 的越界判断写成
 *       `if (eacount == 2)` 之后仍执行 `eacount++` 并写
 *       `eattrib[eacount] = 0`，第三个参数会越界写栈上第 3 个元素。
 *       属代码现状，本批仅登记不改。
 * @note `send_eflush_continue` 转发的字节数固定为累积到的 `ecount`，而光标位置
 *       应答用 `vmm_sprintf()` 改写了 `ecmd` 内容却没有更新 `ecount`，
 *       长度与原始上报序列不一致时应答会被截断或带上残留字节。
 *       属代码现状，本批仅登记不改。
 * @note 两处 `while (!vmm_vserial_send(...))` 在对端持续不可写时会一直忙等让出，
 *       没有超时或取消检查；`bind` 期间本地终端只能靠 `Esc x q` 退出。
 *       属代码现状，本批仅登记不改。
 */
static int cmd_vserial_bind(vmm_char_device_t *cdev, const char *name)
{
    int                         rc = VMM_OK;
    uint32_t                    tmp, ecount = 0, eattrib[2], eacount;
    bool                        eactive = FALSE;
    char                        ecmd[VSERIAL_ESCMD_SIZE], ch;
    struct vmm_vserial         *vser = vmm_vserial_find(name);
    struct cmd_vserial_recvcntx recvcntx;

    if (!vser) {
        vmm_cdev_printf(cdev, "Failed to find virtual serial port\n");
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "[%s] ", name);

    recvcntx.name             = name;
    recvcntx.chcount          = -1;
    recvcntx.esc_cmd_active   = FALSE;
    recvcntx.esc_cmd_count    = 0;
    recvcntx.esc_attrib_count = 0;
    recvcntx.esc_attrib[0]    = 0;
    recvcntx.cdev             = cdev;

    rc                        = vmm_vserial_register_receiver(vser, &cmd_vserial_recv, &recvcntx);

    if (rc) {
        return rc;
    }

    eactive    = FALSE;
    eattrib[0] = 0;
    eacount    = 0;

    for (;;) {
        if (!vmm_scanchars(cdev, &ch, 1, TRUE)) {
            if (eactive) {
                if (ecount < VSERIAL_ESCMD_SIZE) {
                    ecmd[ecount] = ch;
                    ecount++;
                } else {
                    goto send_eflush_continue;
                }

                switch (ecmd[0]) {
                    case 'x':
                        if (ecount == 1) {
                            break;
                        }

                        switch (ecmd[1]) {
                            case 'q':
                                goto send_break;

                            default:
                                goto send_eflush_continue;
                        }

                        break;

                    case '[':
                        if (ecount == 1) {
                            break;
                        }

                        switch (ecmd[ecount - 1]) {
                            case '0':
                            case '1':
                            case '2':
                            case '3':
                            case '4':
                            case '5':
                            case '6':
                            case '7':
                            case '8':
                            case '9':
                                eattrib[eacount] *= 10;
                                eattrib[eacount] += (ecmd[ecount - 1] - '0');
                                break;

                            case ';':
                                if (eacount == 2) {
                                    goto send_eflush_continue;
                                }

                                eacount++;
                                eattrib[eacount] = 0;
                                break;

                            case 'R': /* Response */
                                tmp = strlen(name) + 3;

                                if (eattrib[1] < tmp) {
                                    tmp = 0;
                                } else {
                                    tmp = eattrib[1] - tmp;
                                }

                                vmm_sprintf(ecmd, "[%d;%dR", eattrib[0], tmp);
                                goto send_eflush_continue;

                            default:
                                goto send_eflush_continue;
                        }

                        break;

                    default:
                        goto send_eflush_continue;
                };
            } else {
                if (ch == '\e') {
                    eactive = TRUE;
                    ecount  = 0;
                } else {
                    goto send_ch_continue;
                }
            }
        } else {
            vmm_scheduler_yield();
        }

        continue;
    send_ch_continue:

        while (!vmm_vserial_send(vser, (uint8_t *)&ch, 1)) {
            vmm_scheduler_yield();
        }

        continue;
    send_eflush_continue:
        ch = '\e';

        while (!vmm_vserial_send(vser, (uint8_t *)&ch, 1)) {
            vmm_scheduler_yield();
        }

        while (!vmm_vserial_send(vser, (uint8_t *)&ecmd, ecount)) {
            vmm_scheduler_yield();
        }

        eactive    = FALSE;
        eattrib[0] = 0;
        eacount    = 0;
        continue;
    send_break:
        break;
    }

    vmm_cdev_printf(cdev, "\n");

    rc = vmm_vserial_unregister_receiver(vser, &cmd_vserial_recv, &recvcntx);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 执行 `vserial dump <name> [<byte_count>]`：抓取串口上已到达的数据
 *
 * @details 与 `cmd_vserial_bind()` 相同的查找与上下文初始化流程，但把
 *          `chcount` 设为 `bcount`（`bcount <= 0` 时为 -1，即不限制），
 *          注册接收器（此时串口核心同步回放接收 FIFO 中已缓冲的字节）后
 *          立即打印换行并注销接收器。
 *          也就是说本命令不等待新数据，只回显注册瞬间 FIFO 里已有的内容。
 *
 * @param[in] cdev   输出目标字符设备
 * @param[in] name   虚拟串口名称
 * @param[in] bcount 期望回显的字节数；非正数表示不限制
 * @return 成功返回 VMM_OK；串口不存在返回 VMM_ERR_FAIL；
 *         接收器注册或注销失败返回其错误码
 *
 * @note 抓取依赖 `vmm_vserial_register_receiver()` 的同步行为：它在返回前会把
 *       `vser->receive_fifo` 中的已有数据逐字节回调给新注册的接收器
 *       （见 `core/vio/vmm_vserial.c` 的 `vmm_vserial_register_receiver()`），
 *       因此注册与注销之间无需等待也能回显。
 */
static int cmd_vserial_dump(vmm_char_device_t *cdev, const char *name, int bcount)
{
    int                         rc   = VMM_OK;
    struct vmm_vserial         *vser = vmm_vserial_find(name);
    struct cmd_vserial_recvcntx recvcntx;

    if (!vser) {
        vmm_cdev_printf(cdev, "Failed to find virtual serial port\n");
        return VMM_ERR_FAIL;
    }

    vmm_cdev_printf(cdev, "[%s] ", name);

    recvcntx.name             = name;
    recvcntx.chcount          = (0 < bcount) ? bcount : -1;
    recvcntx.esc_cmd_active   = FALSE;
    recvcntx.esc_cmd_count    = 0;
    recvcntx.esc_attrib_count = 0;
    recvcntx.esc_attrib[0]    = 0;
    recvcntx.cdev             = cdev;

    rc                        = vmm_vserial_register_receiver(vser, &cmd_vserial_recv, &recvcntx);

    if (rc) {
        return rc;
    }

    vmm_cdev_printf(cdev, "\n");

    rc = vmm_vserial_unregister_receiver(vser, &cmd_vserial_recv, &recvcntx);

    if (rc) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief `vmm_vserial_iterate()` 的回调：打印一个虚拟串口的名字
 *
 * @param[in] vser 当前遍历到的虚拟串口
 * @param[in] data 调用时传入的 `vmm_char_device_t *`
 * @return 固定返回 VMM_OK（遍历不会因本回调中断）
 */
static int cmd_vserial_list_iter(struct vmm_vserial *vser, void *data)
{
    vmm_char_device_t *cdev = data;

    vmm_cdev_printf(cdev, " %-39s\n", vser->name);

    return VMM_OK;
}

/**
 * @brief 执行 `vserial list`：以表格列出所有虚拟串口
 *
 * @details 打印分隔线与 "Name" 表头，用 `vmm_vserial_iterate(NULL, cdev, ...)`
 *          从头遍历全部设备，最后补一条下边框。
 *
 * @param[in] cdev 输出目标字符设备
 *
 * @note `vmm_vserial_iterate()` 的返回值被忽略，表头与表尾总会成对打印。
 *       属代码现状，本批仅登记不改。
 */
static void cmd_vserial_list(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_cdev_printf(cdev, " %-39s\n", "Name");
    vmm_cdev_printf(cdev, "----------------------------------------\n");
    vmm_vserial_iterate(NULL, cdev, cmd_vserial_list_iter);
    vmm_cdev_printf(cdev, "----------------------------------------\n");
}

/**
 * @brief `vserial` 命令入口：解析子命令并分发
 *
 * @details 处理顺序为：
 *          - `argc == 2` 且 `argv[1]` 为 `help` 时打印用法，为 `list` 时列出设备；
 *          - `argc < 3` 时打印用法并失败（因此单独输入 `vserial` 也走此分支）；
 *          - `bind <name>` 转交 `cmd_vserial_bind()`；
 *          - `dump <name> [bcount]` 用 `atoi(argv[3])` 取字节数（缺省 -1，
 *            即不限制）后转交 `cmd_vserial_dump()`；
 *          - 其它子命令打印用法并失败。
 *
 * @param[in] cdev 输出目标字符设备
 * @param[in] argc 参数个数，`argv[0]` 为命令名
 * @param[in] argv 参数数组
 * @return 各子命令的返回值；参数不足或子命令未知返回 VMM_ERR_FAIL
 *
 * @note 函数末尾的 `return VMM_OK;` 位于 if/else 全分支之后，实际不可达。
 *       属代码现状，本批仅登记不改。
 * @note `dump` 用 `atoi()` 解析字节数，非数字参数会得到 0，进而被
 *       `cmd_vserial_dump()` 当作"不限制"处理。属代码现状，本批仅登记不改。
 */
static int cmd_vserial_exec(vmm_char_device_t *cdev, int argc, char **argv)
{
    int bcount = -1;

    if (argc == 2) {
        if (strcmp(argv[1], "help") == 0) {
            cmd_vserial_usage(cdev);
            return VMM_OK;
        } else if (strcmp(argv[1], "list") == 0) {
            cmd_vserial_list(cdev);
            return VMM_OK;
        }
    }

    if (argc < 3) {
        cmd_vserial_usage(cdev);
        return VMM_ERR_FAIL;
    }

    if (strcmp(argv[1], "bind") == 0) {
        return cmd_vserial_bind(cdev, argv[2]);
    } else if (strcmp(argv[1], "dump") == 0) {
        if (4 <= argc) {
            bcount = atoi(argv[3]);
        }

        return cmd_vserial_dump(cdev, argv[2], bcount);
    } else {
        cmd_vserial_usage(cdev);
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/** @brief 注册到命令管理器的 `vserial` 命令描述符 */
static vmm_command_t cmd_vserial = {
    .name  = "vserial",
    .desc  = "virtual serial port commands",
    .usage = cmd_vserial_usage,
    .exec  = cmd_vserial_exec,
};

/**
 * @brief 模块初始化：把 `vserial` 命令注册进命令管理器
 *
 * @return 返回 `vmm_command_manager_register_cmd()` 的结果
 */
static int __init cmd_vserial_init(void)
{
    return vmm_command_manager_register_cmd(&cmd_vserial);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit cmd_vserial_exit(void)
{
    vmm_command_manager_unregister_cmd(&cmd_vserial);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
