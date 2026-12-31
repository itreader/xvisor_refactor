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
 * @file vmm_params.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 启动参数（boot params）解析实现
 */

#include <libs/stringlib.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_params.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

extern const vmm_setup_param_t __setup_start[], __setup_end[];

/**
 * @brief          将参数名中的短横线转换为下划线
 *
 * @param[in]      c 待转换的字符
 *
 * @return         若 c 为 '-' 则返回 '_'；否则原样返回
 */
static char dash2underscore(char c)
{
    if (c == '-') {
        return '_';
    }

    return c;
}

/**
 * @brief          比较两个参数名前 n 个字符是否等价
 *
 * @param[in]      a 第一个参数名
 * @param[in]      b 第二个参数名
 * @param[in]      n 要比较的字符数
 *
 * @return         等价返回 true，否则返回 false
 *
 * @note           比较时忽略 '-' 与 '_' 的差异
 */
static bool parameqn(const char *a, const char *b, size_t n)
{
    size_t i;

    for (i = 0; i < n; i++) {
        if (dash2underscore(a[i]) != dash2underscore(b[i])) {
            return false;
        }
    }

    return true;
}

/* Check for early params. */
/**
 * @brief          早期参数处理回调：调用注册为 early 的 setup 函数
 *
 * @param[in]      param  参数名
 * @param[in]      val    参数值（可为 NULL）
 * @param[in]      unused 未使用的字符串参数
 *
 * @return         始终返回 0（此阶段接受所有参数）
 *
 * @note           除匹配 early 标记的 setup 项外，"console" 参数会映射到 "earlycon"
 */
static int __init do_early_param(char *param, char *val, const char *unused)
{
    const vmm_setup_param_t *p;

    for (p = __setup_start; p < __setup_end; p++) {
        if ((p->early && parameqn(param, p->str, strlen(param))) || (strcmp(param, "console") == 0 && strcmp(p->str, "earlycon") == 0)) {
            p->setup_func(val);
        }
    }

    /* We accept everything at this stage. */
    return 0;
}

/* You can use " around spaces, but can't escape ". */
/* Hyphens and underscores equivalent in parameter names. */
/**
 * @brief          从参数串中切分出下一个参数
 *
 * @param[in]      args  参数串当前位置（会被就地修改，写入 '\0' 分隔符）
 * @param[out]     param 解析出的参数名
 * @param[out]     val   解析出的参数值；无 '=' 时为 NULL
 *
 * @return         剩余参数字符串（已跳过尾部空白）；无剩余时指向 '\0'
 *
 * @note           支持双引号包裹含空格的参数值；参数名中的 '-' 与 '_' 等价
 */
static char *next_arg(char *args, char **param, char **val)
{
    uint32_t i;
    uint32_t equals   = 0;
    int      in_quote = 0;
    int      quoted   = 0;
    char    *next;

    if (*args == '"') {
        args++;
        in_quote = 1;
        quoted   = 1;
    }

    for (i = 0; args[i]; i++) {
        if (isspace(args[i]) && !in_quote) {
            break;
        }

        if (equals == 0) {
            if (args[i] == '=') {
                equals = i;
            }
        }

        if (args[i] == '"') {
            in_quote = !in_quote;
        }
    }

    *param = args;

    if (!equals) {
        *val = NULL;
    } else {
        args[equals] = '\0';
        *val         = args + equals + 1;

        /* Don't include quotes in value. */
        if (**val == '"') {
            (*val)++;

            if (args[i - 1] == '"') {
                args[i - 1] = '\0';
            }
        }

        if (quoted && args[i - 1] == '"') {
            args[i - 1] = '\0';
        }
    }

    if (args[i] != 0U) {
        args[i] = '\0';
        next    = args + i + 1;
    } else {
        next = args + i;
    }

    /* Chew up trailing spaces. */
    return skip_spaces(next);
}

/* Args looks like "foo=bar,bar2 baz=fuz wiz". */
/**
 * @brief          解析参数字符串并逐项调用回调
 *
 * @param[in]      doing     解析阶段名称（用于回调标识来源）
 * @param[in]      args      待解析的参数串（会被就地修改）
 * @param[in]      num       未使用（保留参数）
 * @param[in]      min_level 未使用（保留参数）
 * @param[in]      max_level 未使用（保留参数）
 * @param[in]      unknown   处理每个参数的回调；返回非 0 时终止解析
 *
 * @return         全部解析完成返回 0；回调返回非 0 时直接返回该值
 */
static int parse_args(
    const char *doing, char *args, unsigned num, int16_t min_level, int16_t max_level, int (*unknown)(char *param, char *val, const char *doing))
{
    char *param = NULL;
    char *val   = NULL;

    /* Chew leading spaces */
    args        = skip_spaces(args);

    while ((*args) != 0) {
        int ret;

        args = next_arg(args, &param, &val);

        if (unknown != NULL) {
            ret = unknown(param, val, doing);

            if (ret != 0) {
                return ret;
            }
        }
    }

    /* All parsed OK. */
    return 0;
}

/**
 * @brief          解析一个十进制整数选项
 *
 * @param[in,out]  str  指向待解析字符串的指针；解析后指向剩余部分
 * @param[out]     pint 解析出的整数值
 *
 * @return         0 表示无可解析的整数；
 *                 1 表示解析出一个整数；
 *                 2 表示整数后紧跟逗号（已跳过该逗号）；
 *                 3 表示整数后紧跟 '-'（可继续解析范围形式的第二个值）
 */
int vmm_get_option(char **str, int *pint)
{
    char *cur = *str;

    if (!cur || !(*cur)) {
        return 0;
    }

    *pint = strtol(cur, str, 0);

    if (cur == *str) {
        return 0;
    }

    if (**str == ',') {
        (*str)++;
        return 2;
    }

    if (**str == '-') {
        return 3;
    }

    return 1;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










void __init vmm_parse_early_options(const char *cmdline)
{
    vmm_init_printf("early_params: %s\n", cmdline);
    parse_args("early options", (char *)cmdline, 0, 0, 0, do_early_param);
}
