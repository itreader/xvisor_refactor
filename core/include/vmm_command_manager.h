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
 * @file vmm_command_manager.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 命令管理器（Command Manager）接口
 *
 * @details 维护命令链表，提供命令注册、注销、查找、执行以及命令字符串
 *          解析执行接口。
 */
#ifndef _VMM_command_manager_H__
#define _VMM_command_manager_H__

#include <libs/list.h>
#include <vmm_char_device.h>
#include <vmm_limits.h>
#include <vmm_types.h>

/**
 * @brief 命令描述结构
 *
 * 描述一个可注册命令的名称、帮助信息和处理回调。
 */
typedef struct vmm_command {
    double_list_t head;                             /**< 命令链表节点（由命令管理器维护） */
    char          name[VMM_FIELD_NAME_SIZE];        /**< 命令名称 */
    char          desc[VMM_FIELD_DESC_SIZE];        /**< 命令描述 */
    void (*usage)(vmm_char_device_t *);             /**< 用法输出回调，参数为输出目标字符设备 */
    int (*exec)(vmm_char_device_t *, int, char **); /**< 执行回调，参数为字符设备、参数个数和参数数组；返回 0 表示成功 */
} vmm_command_t;

/**
 * @brief 注册命令
 *
 * @param cmd 待注册的命令结构体指针
 * @return 成功返回 VMM_OK；cmd 为空返回 VMM_ERR_FAIL；已存在同名命令
 *         返回 VMM_ERR_INVALID
 */
int vmm_command_manager_register_cmd(vmm_command_t *cmd);

/**
 * @brief 注销命令
 *
 * @param cmd 待注销的命令结构体指针
 * @return 成功返回 VMM_OK；cmd 为空或命令链表为空返回 VMM_ERR_FAIL；
 *         未找到同名命令返回 VMM_ERR_NOTAVAIL
 *
 * @note 按命令名匹配，链表中被移除的不一定是 cmd 本身。
 */
int vmm_command_manager_unregister_cmd(vmm_command_t *cmd);

/**
 * @brief 按名称查找命令
 *
 * @param cmd_name 命令名称字符串
 * @return 找到时返回命令结构体指针；未找到或 cmd_name 为空返回 NULL
 */
vmm_command_t *vmm_command_manager_find_cmd(const char *cmd_name);

/**
 * @brief 按索引获取命令
 *
 * @param index 命令链表中的索引（从 0 开始）
 * @return 命令结构体指针；索引为负或越界时返回 NULL
 */
vmm_command_t *vmm_command_manager_get_cmd(int index);

/**
 * @brief 获取已注册命令的数量
 *
 * @return 命令管理器中的命令数量
 */
uint32_t vmm_command_manager_cmd_count(void);

/**
 * @brief 查找并执行一条命令
 *
 * @param cdev 用于输出错误信息的字符设备
 * @param argc 参数个数（包含命令名）
 * @param argv 参数数组，argv[0] 为命令名
 * @return 命令 exec 回调的返回值；命令不存在时返回 VMM_ERR_NOTAVAIL
 */
int vmm_command_manager_execute_cmd(vmm_char_device_t *cdev, int argc, char **argv);

/**
 * @brief 解析命令字符串并逐条执行
 *
 * @param cdev 用于输出信息的字符设备
 * @param cmds 待解析的命令字符串；解析过程会就地写入 '\0' 分隔命令和参数
 * @param filter 可选的命令过滤回调，入参为字符设备、参数个数和参数数组，
 *               返回 TRUE 时跳过该命令并打印提示；可为 NULL
 * @return 全部命令执行成功返回 VMM_OK；否则返回首个失败命令的错误码
 *
 * @details 命令之间以 ';' 分隔，参数之间以空格或制表符分隔，单条命令最多
 *          支持 VMM_CMD_ARG_MAXCOUNT 个参数。
 */
int vmm_command_manager_execute_cmdstr(vmm_char_device_t *cdev, char *cmds, bool (*filter)(vmm_char_device_t *cdev, int argc, char **argv));

/**
 * @brief 初始化命令管理器
 *
 * @return 成功返回 VMM_OK；否则返回注册内置 help 命令的错误码
 */
int vmm_command_manager_init(void);

#endif
