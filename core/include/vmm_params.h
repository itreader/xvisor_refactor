/**
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @file vmm_params.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 启动参数（boot params）接口
 *
 * @details 提供启动参数表项的声明宏、参数串解析函数，以及早期参数
 *          命令行解析入口。
 */
#ifndef _VMM_PARAMS_H__
#define _VMM_PARAMS_H__

/**
 * @brief 启动参数表项
 *
 * 描述一个可在启动命令行中识别的参数及其处理回调。
 */
typedef struct vmm_setup_param {
    const char *str;           /**< 参数名称字符串（可带尾随 '='） */
    int (*setup_func)(char *); /**< 参数处理回调，入参为参数值（无值时为 NULL） */
    int early;                 /**< 非 0 表示早期参数，仅由 vmm_parse_early_options() 处理 */
} vmm_setup_param_t;

/**
 * @brief 构造 .setup.init 段中的参数表项（内部使用）
 *
 * str 为参数名，unique_id 为表项唯一标识，fn 为处理回调，
 * early 非 0 表示早期参数。
 */
/* 仅用于核心代码，不支持运行时可加载模块注册启动参数 */
#define __setup_param(str, unique_id, fn, early)                                                                                                     \
    static const char __setup_str_##unique_id[] __initconst __aligned(1) = str;                                                                      \
    static vmm_setup_param_t __setup_##unique_id __used __section(.setup.init)                                                                       \
        __attribute__((aligned((sizeof(long))))) = {__setup_str_##unique_id, fn, early}

/**
 * @brief 注册非早期启动参数
 *
 * str 为参数名，fn 为参数处理回调（类型同 vmm_setup_param_t.setup_func）。
 */
#define __setup(str, fn)         __setup_param(str, fn, fn, 0)

/**
 * @brief 注册早期启动参数
 *
 * str 为参数名，fn 为参数处理回调；解析时匹配到该参数名即调用 fn，
 * 其返回值不会被检查。
 */
#define vmm_early_param(str, fn) __setup_param(str, fn, fn, 1)

/**
 * @brief 从字符串中解析一个整数选项
 *
 * @param str 指向待解析字符串指针的指针；解析成功后更新为剩余字符串
 * @param pint 输出解析出的整数
 * @return 0 表示没有可解析的整数；1 表示解析出一个整数；
 *         2 表示整数后紧跟逗号（逗号已被跳过）；
 *         3 表示整数后紧跟 '-'（该字符未被跳过）
 *
 * @note 使用 strtol() 且基数为 0，因此支持十进制、八进制和十六进制写法。
 */
int vmm_get_option(char **str, int *pint);

/**
 * @brief 解析早期启动命令行参数
 *
 * @param cmdline 命令行字符串
 *
 * @note 解析过程会就地修改 cmdline 内容（把分隔符替换为 '\0'）；
 *       只处理标记为 early 的参数表项，此外命令行中的 "console" 参数
 *       会匹配注册名为 "earlycon" 的表项。
 */
void vmm_parse_early_options(const char *cmdline);

#endif /* _VMM_PARAMS_H__ */
