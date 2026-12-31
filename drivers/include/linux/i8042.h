/**
 * @file drivers/include/linux/i8042.h
 * @brief 中文简要说明
 */
#ifndef _LINUX_I8042_H
#define _LINUX_I8042_H

/*
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/errno.h>
#include <linux/types.h>

/*
 * Standard commands.
 */

#define I8042_CMD_CTL_RCTR    0x0120
#define I8042_CMD_CTL_WCTR    0x1060
#define I8042_CMD_CTL_TEST    0x01aa

#define I8042_CMD_KBD_DISABLE 0x00ad
#define I8042_CMD_KBD_ENABLE  0x00ae
#define I8042_CMD_KBD_TEST    0x01ab
#define I8042_CMD_KBD_LOOP    0x11d2

#define I8042_CMD_AUX_DISABLE 0x00a7
#define I8042_CMD_AUX_ENABLE  0x00a8
#define I8042_CMD_AUX_TEST    0x01a9
#define I8042_CMD_AUX_SEND    0x10d4
#define I8042_CMD_AUX_LOOP    0x11d3

#define I8042_CMD_MUX_PFX     0x0090
#define I8042_CMD_MUX_SEND    0x1090

struct serio;

#if defined(CONFIG_SERIO_I8042) || defined(CONFIG_SERIO_I8042_MODULE)

void i8042_lock_chip(void);
void i8042_unlock_chip(void);
int  i8042_command(unsigned char *param, int command);
bool i8042_check_port_owner(const struct serio *);
int  i8042_install_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *serio));
int  i8042_remove_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *serio));

#else

static inline void i8042_lock_chip(void) {}

static inline void i8042_unlock_chip(void) {}

/**
 * @brief 未启用 i8042 驱动时执行控制器命令的桩
 *
 * @param[in,out] param   命令参数字节缓冲区，本实现未使用
 * @param[in]     command 命令码（最高位为写标志的 i8042 内部编码），本实现未使用
 * @return 恒为 `-ENODEV`
 */
static inline int i8042_command(unsigned char *param, int command)
{
    return -ENODEV;
}

/**
 * @brief 未启用 i8042 驱动时判断 serio 端口归属的桩
 *
 * @param[in] serio 待判定的 serio 端口，本实现未使用
 * @return 恒为假，即该端口不属于 i8042，平台层可安全触碰对应资源
 */
static inline bool i8042_check_port_owner(const struct serio *serio)
{
    return false;
}

/**
 * @brief 未启用 i8042 驱动时安装输入过滤回调的桩
 *
 * @param[in] filter 过滤回调，本实现未使用
 * @return 恒为 `-ENODEV`，表示无控制器可安装过滤器
 */
static inline int i8042_install_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *serio))
{
    return -ENODEV;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline int i8042_remove_filter(bool (*filter)(unsigned char data, unsigned char str, struct serio *serio))
{
    return -ENODEV;
}

#endif

#endif
