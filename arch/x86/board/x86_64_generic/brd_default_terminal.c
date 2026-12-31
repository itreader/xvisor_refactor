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
 * @file brd_default_terminal.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief text-mode VGA console as default terminal.
 */

#include <brd_default_terminal.h>
#include <drv/input.h>
#include <libs/fifo.h>
#include <libs/video_terminal_emulate.h>
#include <serial.h>
#include <video/fb_console.h>
#include <video/vga.h>
#include <vmm_compiler.h>
#include <vmm_completion.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_params.h>
#include <vmm_types.h>

static char                         cmdline_console_string[CONSOLE_SETUP_STR_LEN];
static struct default_terminal_ops *ops        = NULL;
EARLY_PUTC                          early_putc = NULL;
/**
 * @brief 初始化早期 Framebuffer 控制台的前置声明
 *
 * @details 实现在 fb_early_console.c 中，按启动信息中的帧缓冲参数建立
 *          2MB 大页映射并挂接 early_putc 回调。
 *
 * @return 成功返回 VMM_OK，页表映射失败返回 VMM_ERR_FAIL
 */
int                                 init_early_fb_console(void);

/**
 * @brief 通过当前挂接的早期打印回调输出一个字符
 *
 * @param ch 待输出的字符；early_putc 尚未挂接时不做任何输出
 */
void arch_default_terminal_early_putc(uint8_t ch)
{
    if (early_putc) {
        early_putc(ch);
    }
}

/**
 * @brief 解析 earlyprint 启动参数并初始化对应的早期终端
 *
 * @param buf earlyprint 参数串；以 "serial"/"vga"/"fb" 开头分别选择
 *            串口、VGA 文本、Framebuffer 早期控制台
 * @return 返回所选早期控制台 init 的结果；前缀均不匹配时返回 VMM_ERR_FAIL
 *
 * @details 仅设置早期输出所需内容，完整操作集推迟到
 *          arch_default_terminal_init 被调用时再初始化。
 */
static int __init setup_early_print(char *buf)
{
    if (!strncmp(buf, SERIAL_CONSOLE_NAME, strlen(SERIAL_CONSOLE_NAME))) {
        return init_early_serial_console(buf);
    }

    if (!strncmp(buf, VGA_CONSOLE_NAME, strlen(VGA_CONSOLE_NAME))) {
        return init_early_vga_console();
    }

    if (!strncmp(buf, FB_CONSOLE_NAME, strlen(FB_CONSOLE_NAME))) {
        return init_early_fb_console();
    }

    return VMM_ERR_FAIL;
}

vmm_early_param("earlyprint", setup_early_print);

/**
 * @brief 解析 console 启动参数并记录默认控制台名称
 *
 * @param buf console 参数串；以 "serial" 或 "fb" 开头时原样保存到
 *            cmdline_console_string，否则写入默认的 "console=vga"
 * @return 始终返回 VMM_OK（buf 为 NULL 时也直接返回 VMM_OK）
 */
static int __init set_default_console(char *buf)
{
    if (buf == NULL) {
        return VMM_OK;
    }

    if (!strncmp(buf, SERIAL_CONSOLE_NAME, strlen(SERIAL_CONSOLE_NAME))) {
        memcpy(cmdline_console_string, buf, CONSOLE_SETUP_STR_LEN);
        return VMM_OK;
    }

    if (!strncmp(buf, FB_CONSOLE_NAME, strlen(FB_CONSOLE_NAME))) {
        memcpy(cmdline_console_string, buf, CONSOLE_SETUP_STR_LEN);
        return VMM_OK;
    }

    vmm_snprintf(cmdline_console_string, strlen(DEFAULT_CONSOLE_STR), DEFAULT_CONSOLE_STR);

    return VMM_OK;
}

vmm_early_param("console", set_default_console);

/**
 * @brief 通过当前默认终端输出一个字符
 *
 * @param ch 待输出的字符
 * @return 由操作集 putc 决定：成功返回 VMM_OK；ops 尚未设置时返回 VMM_ERR_FAIL
 */
int arch_default_terminal_putc(uint8_t ch)
{
    if (ops) {
        return ops->putc(ch);
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 从当前默认终端读取一个字符
 *
 * @param ch 输出：读取到的字符
 * @return 由操作集 getc 决定；ops 尚未设置时返回 VMM_ERR_FAIL
 *
 * @note VGA 操作集在未启用视频终端仿真时 getc 为 NULL，调用前需确认
 *       当前终端支持输入
 */
int arch_default_terminal_getc(uint8_t *ch)
{
    if (ops) {
        return ops->getc(ch);
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 按启动参数选择并初始化默认终端操作集
 *
 * @details 依据 cmdline_console_string 选择终端："fb" 使用 Framebuffer，
 *          字典序不小于 "serial" 的（如 serial 本身）使用串口，其余
 *          （含默认值 "console=vga"）回退到 VGA；随后调用所选操作集的
 *          init 完成初始化。
 *
 * @return 返回所选操作集 init 的返回值
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int __init arch_default_terminal_init(void)
{
    int rc;

    vmm_printf("%s: init (%s)\n", __func__, cmdline_console_string);

    if (!strcmp(cmdline_console_string, "fb")) {
        vmm_printf("%s: Framebuffer as console\n", __func__);
        ops = get_fb_default_terminal_ops(NULL);
        goto out;
    }

    if (strcmp(cmdline_console_string, "serial") >= 0) {
        vmm_printf("%s: Serial as console\n", __func__);
        ops = get_serial_default_terminal_ops((char *)&cmdline_console_string[0]);
        goto out;
    }

    vmm_printf("%s: Defaulting to vga as console\n", __func__);
    ops = get_vga_default_terminal_ops(NULL);
out:
    rc = ops->init();

    return rc;
}
