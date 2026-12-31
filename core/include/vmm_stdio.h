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
 * @file vmm_stdio.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 标准输入输出（stdio）子系统接口
 *
 * @details 提供字符设备与默认终端的字符/字符串/格式化输出、带历史记录的
 *          行输入、日志级别控制、十六进制转储，以及 BUG/WARN 断言宏。
 */
#ifndef _VMM_STDIO_H__
#define _VMM_STDIO_H__

#include <libs/stack_trace.h>
#include <vmm_compiler.h>
#include <vmm_types.h>

#include <stdarg.h>

/**
 * @brief 条件成立时报告 BUG、转储调用栈并终止系统
 *
 * @param x 待检查的表达式；非 0 时触发 BUG 处理
 *
 * @note 触发后先打印位置信息并转储调用栈，随后调用 __vmm_panic()
 *       打印提示并停机，不会返回。
 */
#define BUG_ON(x)                                                                                                                                    \
    do {                                                                                                                                             \
        if (unlikely(x)) {                                                                                                                           \
            vmm_lemergency(NULL, "Bug in %s() at %s:%d\n", __func__, __FILE__, __LINE__);                                                            \
            dump_stack_trace();                                                                                                                      \
            __vmm_panic("Please reset the system ...\n");                                                                                            \
        }                                                                                                                                            \
    } while (0)

/** @brief 无条件触发 BUG（等价于 BUG_ON(1)） */
#define BUG() BUG_ON(1)

/**
 * @brief 条件成立时输出告警与调用栈，并返回表达式的值
 *
 * @param x 待检查的表达式；非 0 时输出告警
 * @return 表达式 x 的值
 *
 * @note 表达式 x 会被求值两次；告警通过 vmm_lwarning() 输出，
 *       因此仍受当前日志级别过滤。
 */
#define WARN_ON(x)                                                                                                                                   \
    ({                                                                                                                                               \
        if (unlikely(x)) {                                                                                                                           \
            vmm_lwarning(NULL, "%s() at %s:%d\n", __func__, __FILE__, __LINE__);                                                                     \
            dump_stack_trace();                                                                                                                      \
        }                                                                                                                                            \
        (x);                                                                                                                                         \
    })

/**
 * @brief 条件成立时输出自定义告警与调用栈，并返回表达式的值
 *
 * @param x 待检查的表达式；非 0 时输出告警
 * @param msg 传给 vmm_lwarning() 的格式化字符串及可变参数
 * @return 表达式 x 的值
 *
 * @note 表达式 x 会被求值两次。
 */
#define WARN(x, msg...)                                                                                                                              \
    ({                                                                                                                                               \
        if (unlikely(x)) {                                                                                                                           \
            vmm_lwarning(NULL, msg);                                                                                                                 \
            vmm_lwarning(NULL, "%s() at %s:%d\n", __func__, __FILE__, __LINE__);                                                                     \
            dump_stack_trace();                                                                                                                      \
        }                                                                                                                                            \
        (x);                                                                                                                                         \
    })

/**
 * @brief 行输入历史记录，供 vmm_cgets() 的上/下方向键回显使用
 */
struct vmm_history {
    int    length; /**< 历史表槽位数量 */
    int    width;  /**< 每个槽位缓冲区的大小（字节） */
    char **table;  /**< 指向 length 个字符串缓冲区的循环历史表 */
    int    tail;   /**< 下一次写入位置，即最旧记录所在的槽位 */
};

/**
 * @brief 初始化历史记录表并为其分配存储空间
 *
 * @param h 历史记录结构指针
 * @param l 历史表槽位数量
 * @param w 每个槽位缓冲区的大小（字节）
 *
 * @note 未检查 vmm_malloc() 的返回值；初始化后每个槽位都是空字符串。
 */
#define INIT_HISTORY(h, l, w)                                                                                                                        \
    {                                                                                                                                                \
        int iter    = 0;                                                                                                                             \
        (h)->length = (l);                                                                                                                           \
        (h)->width  = (w);                                                                                                                           \
        (h)->table  = vmm_malloc((l) * sizeof(char *));                                                                                              \
        for (iter = 0; iter < (l); iter++) {                                                                                                         \
            (h)->table[iter]    = vmm_malloc((w) * sizeof(char));                                                                                    \
            (h)->table[iter][0] = '\0';                                                                                                              \
        }                                                                                                                                            \
        (h)->tail = 0;                                                                                                                               \
    }

/**
 * @brief 释放历史记录表占用的内存
 *
 * @param h 历史记录结构指针
 *
 * @note 只释放 table 及其中的槽位缓冲区，不修改 length/width/tail 字段。
 */
#define CLEANUP_HISTORY(h)                                                                                                                           \
    {                                                                                                                                                \
        int iter = 0;                                                                                                                                \
        for (iter = 0; iter < (h)->length; iter++) {                                                                                                 \
            vmm_free((h)->table[iter]);                                                                                                              \
        }                                                                                                                                            \
        vmm_free((h)->table);                                                                                                                        \
    }

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 判断字符是否为控制字符
 *
 * @param c 待检查的字符
 * @return 字符值在 0 到 31（含）之间时返回 TRUE，否则返回 FALSE
 */
bool vmm_is_control(char c);

/**
 * @brief 判断字符是否为可打印字符
 *
 * @param c 待检查的字符
 * @return 字符值在 32 到 126（含）之间，或为 '\\f'、'\\r'、'\\n'、'\\t'
 *         时返回 TRUE，否则返回 FALSE
 */
bool vmm_is_printable(char c);

/**
 * @brief 向字符设备或默认终端连续输出字符
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param ch 待输出的字符缓冲区
 * @param num_ch 待输出的字符数
 * @param block 输出失败时是否阻塞等待（透传给字符设备写入或默认终端重试）
 * @return 成功返回 VMM_OK；参数无效或字符设备写入失败返回 VMM_ERR_FAIL；
 *         使用架构默认终端时返回其最后一次写入的错误码
 *
 * @note 标准IO初始化完成前，字符会直接写入架构早期终端并返回 VMM_OK。
 */
int vmm_printchars(vmm_char_device_t *cdev, char *ch, uint32_t num_ch, bool block);

/**
 * @brief 向字符设备输出单个字符
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param ch 待输出的字符
 *
 * @note 输出 '\\n' 时会先额外输出一个 '\\r'。
 */
void vmm_cdev_putc(vmm_char_device_t *cdev, char ch);

/**
 * @brief 向当前标准输出设备输出单个字符
 *
 * @param ch 待输出的字符
 *
 * @note 输出 '\\n' 时会先额外输出一个 '\\r'。
 */
void vmm_putc(char ch);

/**
 * @brief 向字符设备输出以 '\0' 结尾的字符串
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param str 待输出的字符串；为 NULL 时直接返回
 */
void vmm_cdev_puts(vmm_char_device_t *cdev, char *str);

/**
 * @brief 向当前标准输出设备输出以 '\0' 结尾的字符串
 *
 * @param str 待输出的字符串；为 NULL 时直接返回
 */
void vmm_puts(char *str);

/**
 * @brief 将格式化字符串写入指定缓冲区
 *
 * @param out 输出缓冲区
 * @param out_sz 输出缓冲区容量，用作剩余可写空间
 * @param format 格式化字符串
 * @param args 可变参数列表
 * @return 格式化输出的字符数（不含结尾的 '\0'）
 *
 * @note 当前实现即使在 out_sz 用尽后仍会继续写入，调用者必须保证 out
 *       足以容纳格式化结果和结尾的 '\0'。
 * @note 支持的转换符包括 %s、%d/%i、%u、%x/%X、%p、%c、%z 系列和
 *       %ll/%l 系列；遇到不支持的转换符时会打印错误信息。
 */
int __vmm_snprintf(char *out, uint32_t out_sz, const char *format, va_list args);

/**
 * @brief 将格式化字符串写入指定缓冲区（不限定输出长度）
 *
 * @param out 输出缓冲区
 * @param format 格式化字符串
 * @return 格式化输出的字符数（不含结尾的 '\0'）
 */
int __printf(2, 3) vmm_sprintf(char *out, const char *format, ...);

/**
 * @brief 将格式化字符串写入指定缓冲区并记录剩余空间
 *
 * @param out 输出缓冲区
 * @param out_sz 输出缓冲区容量，用作剩余可写空间
 * @param format 格式化字符串
 * @return 格式化输出的字符数（不含结尾的 '\0'）
 *
 * @note 当前实现即使在 out_sz 用尽后仍会继续写入，并不真正截断输出；
 *       调用者必须保证 out 足够大。
 */
int __printf(3, 4) vmm_snprintf(char *out, uint32_t out_sz, const char *format, ...);

/**
 * @brief 向字符设备输出格式化字符串
 *
 * @param cdev 目标字符设备；为 NULL 时使用当前标准输出设备
 * @param format 格式化字符串
 * @return 输出的字符数
 */
int __printf(2, 3) vmm_cdev_printf(vmm_char_device_t *cdev, const char *format, ...);

/**
 * @brief 向当前标准输出设备输出格式化字符串
 *
 * @param format 格式化字符串
 * @return 输出的字符数
 */
int __printf(1, 2) vmm_printf(const char *format, ...);

/**
 * @brief 在初始化阶段输出格式化字符串
 *
 * @param format 格式化字符串
 * @return 格式化正文输出的字符数（不含固定的 "INIT: " 前缀）
 *
 * @note 先输出 "INIT: "，再输出格式化正文。
 */
int __printf(1, 2) vmm_init_printf(const char *format, ...);

/**
 * @brief 以十六进制格式转储内存数据
 *
 * @param cdev 目标字符设备；为 NULL 时使用当前标准输出设备
 * @param print_base_addr 行首地址基数，每行打印的地址为
 *                        print_base_addr 加上当前字节偏移
 * @param data 待转储的数据缓冲区；为 NULL 时直接返回
 * @param len 待转储的数据长度；为 0 时直接返回
 *
 * @note 每行 16 字节，行首打印 64 位地址的 16 个十六进制数字，第 8 字节
 *       后额外插入两个空格；长度不是 16 的整数倍时末尾不会补换行。
 */
void vmm_cdev_hexdump(vmm_char_device_t *cdev, uint64_t print_base_addr, void *data, uint64_t len);

/**
 * @brief 将系统名称与版本信息输出到字符设备
 *
 * @param cdev 目标字符设备；为 NULL 时使用当前标准输出设备
 *
 * @note 若定义了 VMM_VERSION_GITDESC，则输出版本描述字符串，否则输出
 *       主/次/修订版本号；两者都会附带编译日期和时间。
 */
void vmm_cdev_print_version(vmm_char_device_t *cdev);

/**
 * @brief 向当前标准输出设备打印系统版本信息
 */
#define vmm_printver() vmm_cdev_print_version(NULL)

/**
 * @brief 日志打印级别
 *
 * 数值越大表示信息越详细。vmm_lprintf() 仅在当前标准IO日志级别大于
 * 等于所请求的级别时才输出。
 */
enum vmm_print_level {
    VMM_LOGLEVEL_EMERGENCY = 0, /**< 紧急：系统已不可用 */
    VMM_LOGLEVEL_ALERT     = 1, /**< 告警：必须立即处理 */
    VMM_LOGLEVEL_CRITICAL  = 2, /**< 严重：关键功能失效 */
    VMM_LOGLEVEL_ERROR     = 3, /**< 错误 */
    VMM_LOGLEVEL_WARNING   = 4, /**< 警告 */
    VMM_LOGLEVEL_NOTICE    = 5, /**< 通知：正常但重要的事件 */
    VMM_LOGLEVEL_INFO      = 6, /**< 信息：常规运行信息 */
};

/**
 * @brief 按指定日志级别向当前标准输出设备输出格式化字符串
 *
 * @param level 消息的日志级别；当前日志级别不小于该值时才输出
 * @param prefix 可选前缀；非 NULL 时按 "prefix: " 的形式输出
 * @param format 格式化字符串
 * @return 实际输出的字符数（含级别前缀和可选前缀）；
 *         当前日志级别低于 level 时不输出并返回 0
 */
int __printf(3, 4) vmm_lprintf(enum vmm_print_level level, const char *prefix, const char *format, ...);

/**
 * @brief 仅在首次执行到该调用点时按指定级别输出信息
 *
 * @param level 消息的日志级别；当前日志级别不小于该值时才输出
 * @param prefix 可选前缀；非 NULL 时按 "prefix: " 的形式输出
 * @param msg 格式化字符串及可变参数
 *
 * @note 首次标志是宏内部的静态变量，每个调用点各自独立；检查与置位
 *       没有加锁保护。
 */
#define vmm_lprintf_once(level, prefix, msg...)                                                                                                      \
    ({                                                                                                                                               \
        static bool __print_once __read_mostly;                                                                                                      \
                                                                                                                                                     \
        if (!__print_once) {                                                                                                                         \
            __print_once = TRUE;                                                                                                                     \
            vmm_lprintf(level, prefix, msg);                                                                                                         \
        }                                                                                                                                            \
    })

/** @name 常用日志级别输出宏
 *
 * 仅当当前标准IO日志级别大于等于宏对应的级别时才输出；
 * 输出内容为级别前缀、可选 prefix 和格式化正文。
 * @{ */
#define vmm_lemergency(prefix, msg...)  vmm_lprintf(VMM_LOGLEVEL_EMERGENCY, prefix, msg) /**< 以紧急级别输出 */
#define vmm_lalert(prefix, msg...)      vmm_lprintf(VMM_LOGLEVEL_ALERT, prefix, msg)     /**< 以告警级别输出 */
#define vmm_lcritical(prefix, msg...)   vmm_lprintf(VMM_LOGLEVEL_CRITICAL, prefix, msg)  /**< 以严重级别输出 */
#define vmm_lerror(prefix, msg...)      vmm_lprintf(VMM_LOGLEVEL_ERROR, prefix, msg)     /**< 以错误级别输出 */
#define vmm_lwarning(prefix, msg...)    vmm_lprintf(VMM_LOGLEVEL_WARNING, prefix, msg)   /**< 以警告级别输出 */
#define vmm_lnotice(prefix, msg...)     vmm_lprintf(VMM_LOGLEVEL_NOTICE, prefix, msg)    /**< 以通知级别输出 */
#define vmm_linfo(prefix, msg...)       vmm_lprintf(VMM_LOGLEVEL_INFO, prefix, msg)      /**< 以信息级别输出 */
#define vmm_lerror_once(prefix, msg...) vmm_lprintf_once(VMM_LOGLEVEL_ERROR, prefix, msg) /**< 仅在首次执行到该调用点时输出错误 */
/** @} */

/**
 * @brief 以紧急级别输出格式化信息并永久停机
 *
 * @param format 格式化字符串
 *
 * @note 输出仍受当前日志级别过滤；随后调用 vmm_hang() 进入死循环，
 *       本函数不会返回。
 */
void __noreturn __vmm_panic(const char *format, ...);

/**
 * @brief 输出紧急信息、转储调用栈并永久停机
 *
 * @param msg 传给 vmm_lemergency() 的格式化字符串及可变参数
 *
 * @note 先以紧急级别输出 msg，再转储调用栈，最后调用 __vmm_panic()
 *       输出固定的复位提示并停机，不会返回。
 */
#define vmm_panic(msg...)                                                                                                                            \
    do {                                                                                                                                             \
        vmm_lemergency(NULL, msg);                                                                                                                   \
        dump_stack_trace();                                                                                                                          \
        __vmm_panic("Please reset the system ...\n");                                                                                                \
    } while (0)

/**
 * @brief 从字符设备读取指定数量的字符
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param ch 接收缓冲区
 * @param num_ch 请求读取的字符数；为 0 时直接返回 VMM_ERR_FAIL
 * @param block 是否阻塞读取；字符设备路径下透传给读回调，
 *              默认终端路径下为 FALSE 时只尝试一次，为 TRUE 时
 *              循环让出调度器直到读到数据
 * @return 标准IO初始化完成前缓冲区被清零并返回 VMM_OK；字符设备
 *         读取成功返回 VMM_OK，失败返回 VMM_ERR_FAIL；参数无效
 *         返回 VMM_ERR_FAIL；使用架构默认终端时返回其读取错误码
 *
 * @note 字符设备路径只根据读回调的返回值判断成功与否，不校验实际
 *       读到的字符数。
 * @note 使用架构默认终端且 block 为 TRUE 时，实现未给返回值赋值，
 *       返回值不可靠。
 */
int vmm_scanchars(vmm_char_device_t *cdev, char *ch, uint32_t num_ch, bool block);

/**
 * @brief 从字符设备读入单个字符
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param lecho 是否回显读到的可打印字符
 * @return 读到的字符；'\\r' 会被转换为 '\\n'；读取失败时返回 0
 *
 * @note 忽略 vmm_scanchars() 的返回值，仅当字符可打印时才通过
 *       vmm_cdev_putc() 回显。
 */
char vmm_cgetc(vmm_char_device_t *cdev, bool lecho);

/**
 * @brief 从当前标准输入输出设备读入单个字符
 *
 * @param lecho 是否回显读到的可打印字符
 * @return 读到的字符；读取失败时返回 0
 *
 * @note 当前标准输入输出设备为 NULL 时使用架构默认终端。
 */
char vmm_getc(bool lecho);

/**
 * @brief 从字符设备读入一行字符串，支持光标编辑与历史记录
 *
 * @param cdev 目标字符设备；为 NULL 时使用架构默认终端
 * @param s 接收缓冲区，至少需要 maxwidth + 1 字节
 * @param maxwidth 最多接受的字符数；history 非 NULL 时还会被限制为
 *                 history->width
 * @param endchar 行结束字符，仅作为结束标志，不会写入 s
 * @param history 历史记录表；为 NULL 时不记录历史且不处理上下方向键
 * @param lecho 是否回显读到的可打印字符
 * @return 始终返回 s；仅当 s 为 NULL 时返回 NULL
 *
 * @note 支持 ANSI 转义序列：上/下方向键浏览历史，左/右方向键、
 *       Home/End 移动光标，Delete 键与退格键删除字符。
 * @note 结束时会写入 '\0'；history 非 NULL 时，非空且与上一条历史
 *       不同的行会被保存，history->tail 循环前进。
 */
char *vmm_cgets(vmm_char_device_t *cdev, char *s, int maxwidth, char endchar, struct vmm_history *history, bool lecho);

/**
 * @brief 从当前标准输入输出设备读入一行字符串
 *
 * @param s 接收缓冲区，至少需要 maxwidth + 1 字节
 * @param maxwidth 最多接受的字符数
 * @param endchar 行结束字符，仅作为结束标志，不会写入 s
 * @param history 历史记录表；为 NULL 时不记录历史
 * @param lecho 是否回显读到的可打印字符
 * @return 始终返回 s；仅当 s 为 NULL 时返回 NULL
 */
char *vmm_gets(char *s, int maxwidth, char endchar, struct vmm_history *history, bool lecho);

/**
 * @brief 获取当前标准输入输出字符设备
 *
 * @return 当前标准输入输出字符设备；尚未设置时为 NULL
 */
vmm_char_device_t *vmm_stdio_device(void);

/**
 * @brief 切换标准输入输出设备
 *
 * @param cdev 新的字符设备
 * @return 成功返回 VMM_OK；cdev 为 NULL 时返回 VMM_ERR_FAIL
 *
 * @note 在自旋锁保护下更新设备指针；不检查设备是否已注册，
 *       也不持有设备引用，设备生命周期由调用者保证。
 */
int vmm_stdio_change_device(vmm_char_device_t *cdev);

/**
 * @brief 获取当前标准IO日志级别
 *
 * @return 当前日志级别，初值来自 CONFIG_LOG_LEVEL
 */
long vmm_stdio_loglevel(void);

/**
 * @brief 修改标准IO日志级别
 *
 * @param loglevel 新的日志级别，不做范围校验
 */
void vmm_stdio_change_loglevel(long loglevel);

/**
 * @brief 初始化标准IO子系统
 *
 * @return arch_default_terminal_init() 的错误码（非 0 时）；
 *         否则返回 VMM_OK
 *
 * @note 初始化控制结构、日志级别（CONFIG_LOG_LEVEL）和自旋锁，
 *       将当前设备置为 NULL，并在默认终端就绪后回放早期缓冲区中
 *       的字符。
 */
int vmm_stdio_init(void);

#endif
