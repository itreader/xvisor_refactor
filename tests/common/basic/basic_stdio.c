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
 * @file basic_stdio.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件的输入输出与格式化打印
 * @details 在裸机测试镜像里实现一套不依赖 C 运行库的 stdio：字符与字符串
 *          收发直接走板级串口例程；`basic_sprintf()`、`basic_snprintf()`、
 *          `basic_printf()` 共用内部 `print()` 状态机，支持 `d`、`i`、`u`、
 *          `x`、`X`、`p`、`P`、`c`、`s` 等转换，以及 `-`、`#`、`0` 标志、
 *          字段宽度和 `l`、`ll` 长度前缀（个别组合仍有缺陷，见各函数说明）。
 */

#include <arch_board.h>
#include <arch_math.h>
#include <basic_stdio.h>

/**
 * @brief 初始化测试固件的串口控制台
 *
 * @details 只调用一次 `arch_board_serial_init()`，成功即返回；失败说明
 *          后续所有打印都无从输出。
 * @note 返回值非 0 时只进入 `for (;;)` 死循环，不打印任何提示（此时串口
 *       本来就没起来），失败表现为无声挂死。属代码现状，本批仅登记不改。
 */
void basic_stdio_init(void)
{
    int rc;

    rc = arch_board_serial_init();

    if (rc) {
        for (;;) {
        }
    }
}

/**
 * @brief 判断一个字符是否属于可打印集合
 *
 * @details 可打印定义为取值在 32..126 之间（即 ASCII 空格到波浪号），外加
 *          换页、回车、换行、制表四个控制字符；
 *          其余（含 0..31 的其它控制字符与 DEL）都返回假。
 * @param[in] c 待判定的字符
 * @return 属于可打印集合返回 `TRUE`，否则 `FALSE`
 * @note 形参是 `char`，在 `char` 有符号的平台上取值 128..255 的字节会变成
 *       负数，因此一律判为不可打印；`basic_cmd_autoexec()` 依赖这一特性
 *       来界定命令串的长度。属代码现状，本批仅登记不改。
 */
bool basic_isprintable(char c)
{
    if (((31 < c) && (c < 127)) || (c == '\f') || (c == '\r') || (c == '\n') || (c == '\t')) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 输出单个字符
 *
 * @details 薄封装，转发到 `arch_board_serial_putc()`，不做换行或退格处理。
 * @param[in] ch 待发送的字符
 */
void basic_putc(char ch)
{
    arch_board_serial_putc(ch);
}

/**
 * @brief 查询串口是否已有可读字符
 *
 * @details 薄封装，转发到 `arch_board_serial_can_getc()`，用于在不阻塞的
 *          前提下轮询输入（autoboot 倒计时即用它探测按键）。
 * @return 有字符可读时为 `TRUE`，否则 `FALSE`（取值由板级实现决定）
 */
bool basic_can_getc(void)
{
    return arch_board_serial_can_getc();
}

/**
 * @brief 读取一个字符
 *
 * @details 薄封装，转发到 `arch_board_serial_getc()`，本层不做任何加工；
 *          是否阻塞等待、是否回显、是否把回车转成换行都由具体板级实现决定。
 * @return 读到的字符（例如 riscv virt64 板会回显并把回车符变成换行符）
 */
char basic_getc(void)
{
    return arch_board_serial_getc();
}

/**
 * @brief 输出一个 NUL 结尾字符串
 *
 * @details 逐字符调用 `arch_board_serial_putc()` 直到遇到 NUL；不追加换行，
 *          因此换行需要由调用方写在串里。
 * @param[in] str 待输出的字符串，须以 NUL 结尾
 *
 * @note 对 `str` 直接解引用取首字符，没有判空，传 `NULL` 会立即解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
void basic_puts(const char *str)
{
    while (*str) {
        arch_board_serial_putc(*str);
        str++;
    }
}

/**
 * @brief 从串口读入一行命令
 *
 * @details 循环调用 `arch_board_serial_getc()`，把字符写入 `s` 并递减剩余
 *          宽度，直到读到 `endchar`、剩余宽度减到 0（此时先 break，不再读取
 *          下一个字符）为止；`endchar` 本身不会被存进缓冲区，退出后总会在
 *          游标处补一个 NUL。
 * @param[out] s        接收缓冲区
 * @param[in]  maxwidth 允许写入的最大字符数（不含随后补写的 NUL）
 * @param[in]  endchar  行结束符，例如 换行符
 *
 * @note 边界比缓冲区小一：`maxwidth` 个字符全部写完之后再补的 NUL 落在
 *       `s[maxwidth]`，即最多写 `maxwidth + 1` 个字节。`basic_main()` 用
 *       `basic_gets(line, BASIC_MAX_CMD_STR_SIZE, '\n')` 配合 `char line[256]`
 *       调用，输入满 256 个非换行字符时就会越界写 1 字节。本层不回显、
 *       也不处理退格（是否回显取决于板级 getc）。属代码现状，本批仅登记不改。
 */
void basic_gets(char *s, int maxwidth, char endchar)
{
    char *retval;
    char  ch;
    retval = s;
    ch     = arch_board_serial_getc();

    while (ch != endchar && maxwidth > 0) {
        *retval = ch;
        retval++;
        maxwidth--;

        if (maxwidth == 0) {
            break;
        }

        ch = arch_board_serial_getc();
    }

    *retval = '\0';
    return;
}

/** @name prints()/printi() 的字段标志位（flags 取值）
 * @{
 */
#define PAD_RIGHT      1    /**< 左对齐：填充字符写在内容之后 */
#define PAD_ZERO       2    /**< 用字符 0 而不是空格做填充 */
#define PAD_ALTERNATE  4    /**< 备选形式：十六进制输出加 0x 或 0X 前缀 */
#define PRINT_BUF_LEN  64   /**< printi() 内部数字缓冲区的字节数 */
/**@}*/

/** @name 不依赖 stdarg.h 的可变参数访问原语
 * @{
 */
#define va_start(v, l) __builtin_va_start((v), l) /**< 展开为 GCC 内建 va_start */
#define va_end         __builtin_va_end           /**< 展开为 GCC 内建 va_end */
#define va_arg         __builtin_va_arg           /**< 展开为 GCC 内建 va_arg */
typedef __builtin_va_list va_list;                /**< 可变参数游标类型 */
/**@}*/

/**
 * @brief 写出一个字符（落到缓冲区或串口）
 *
 * @details 三种走向：`out` 为 `NULL` 表示格式化输出直接送 `arch_board_serial_putc()`
 *          （`basic_printf()` 路径）；`out` 非空但 `*out` 为 `NULL` 时什么都不写；
 *          否则把字符写入 `*out` 指向的位置并前移游标，若同时给了 `out_len`
 *          且其剩余字节数大于 0，则一并递减该计数。
 * @param[in,out] out     写游标，即"下一个待写位置"的地址；为 `NULL` 时改为输出到串口
 * @param[in,out] out_len 剩余字节数的地址；为 `NULL` 表示不限长（`basic_sprintf()` 路径）
 * @param[in]     ch      待写出的字符
 *
 * @note 余量一旦减到 0，后面每个字符都会落入"不限长"的 else 分支继续写并
 *       继续前移游标，也就是说 `out_len` 只能推迟而不能真正阻止越界写。
 *       属代码现状，本批仅登记不改。
 */
static void printc(char **out, uint32_t *out_len, char ch)
{
    if (out) {
        if (*out) {
            if (out_len && (0 < *out_len)) {
                **out = ch;
                ++(*out);
                (*out_len)--;
            } else {
                **out = ch;
                ++(*out);
            }
        }
    } else {
        arch_board_serial_putc(ch);
    }
}

/**
 * @brief 按字段宽度输出一个字符串（含填充）
 *
 * @details 先在 `width` 大于 0 时统计 `string` 的实际长度：长度已达到宽度就
 *          把宽度清零（不再填充），否则把宽度减去长度作为待填充个数，并在
 *          `PAD_ZERO` 置位时把填充字符由空格换成 `0`；随后按标志决定填充
 *          位置：未置 `PAD_RIGHT` 时先填后写（右对齐），写完内容再把剩余
 *          填充补在尾部（左对齐）。
 * @param[in,out] out     写游标，语义同 `printc()`，为 `NULL` 时输出到串口
 * @param[in,out] out_len 剩余字节数的地址，可为 `NULL`
 * @param[in]     string  待输出的字符串，须以 NUL 结尾
 * @param[in]     width   期望字段宽度，小于等于 0 表示不填充
 * @param[in]     flags   `PAD_RIGHT`、`PAD_ZERO`、`PAD_ALTERNATE` 的组合
 * @return 实际写出的字符个数（填充字符同样计数）
 *
 * @note 对 `string` 没有判空，长度统计循环会直接解引用；当前只有 `print()`
 *       的 `%s` 分支做了 `(null)` 兜底。属代码现状，本批仅登记不改。
 */
static int prints(char **out, uint32_t *out_len, const char *string, int width, int flags)
{
    int  pc      = 0;
    char padchar = ' ';

    if (width > 0) {
        int         len = 0;
        const char *ptr;

        for (ptr = string; *ptr; ++ptr) {
            ++len;
        }

        if (len >= width) {
            width = 0;
        } else {
            width -= len;
        }

        if (flags & PAD_ZERO) {
            padchar = '0';
        }
    }

    if (!(flags & PAD_RIGHT)) {
        for (; width > 0; --width) {
            printc(out, out_len, padchar);
            ++pc;
        }
    }

    for (; *string; ++string) {
        printc(out, out_len, *string);
        ++pc;
    }

    for (; width > 0; --width) {
        printc(out, out_len, padchar);
        ++pc;
    }

    return pc;
}

/**
 * @brief 按指定进制输出一个整数
 *
 * @details 先把 `i` 按位扩展成 `uint64_t` 的 `u`，只有"有符号标志置位、
 *          进制为 10 且 `i` 为负"时才置负号并把 `u` 取反；随后在栈上的
 *          `print_buf[]` 尾部自后向前生成数字（`do_udiv64()` 求商和余数，
 *          余数不小于 10 时用 `letbase` 换算成字母），`PAD_ALTERNATE` 置位时
 *          再压入进制前缀，负号则在 `PAD_ZERO` 且要求宽度时直接先打出去、
 *          否则压回数字串头部；最后交给 `prints()` 做宽度填充。
 * @param[in,out] out     写游标，语义同 `printc()`，为 `NULL` 时输出到串口
 * @param[in,out] out_len 剩余字节数的地址，可为 `NULL`
 * @param[in]     i       待输出的整数值
 * @param[in]     b       输出进制（现有调用只用 10 和 16）
 * @param[in]     sg      非 0 表示按有符号十进制处理负数
 * @param[in]     width   期望字段宽度，小于等于 0 表示不填充
 * @param[in]     flags   `PAD_RIGHT`、`PAD_ZERO`、`PAD_ALTERNATE` 的组合
 * @param[in]     letbase 数字 10 对应的字母基准，`'a'` 出小写、`'A'` 出大写
 * @return 实际写出的字符个数（符号、前缀与填充都计入）
 *
 * @note `PAD_ALTERNATE` 的前缀逻辑只在十六进制时挑 `x`/`X`，随后无条件再压入
 *       一个 `0`，所以 `%#d`、`%#u` 会输出成 `0` 加数字；另外当 `sg` 为 0 而
 *       `i` 为负值时，负数会被当成巨大的无符号数输出（十六进制可达 16 位）。
 *       属代码现状，本批仅登记不改。
 */
static int printi(char **out, uint32_t *out_len, long long i, int b, int sg, int width, int flags, int letbase)
{
    char     print_buf[PRINT_BUF_LEN];
    char    *s;
    int      neg = 0, pc = 0;
    uint64_t t;
    uint64_t u = i;

    if (sg && b == 10 && i < 0) {
        neg = 1;
        u   = -i;
    }

    s  = print_buf + PRINT_BUF_LEN - 1;
    *s = '\0';

    if (!u) {
        *--s = '0';
    } else {
        while (u) {
            u = do_udiv64(u, b, &t);

            if (t >= 10) {
                t += letbase - '0' - 10;
            }

            *--s = t + '0';
        }
    }

    if (flags & PAD_ALTERNATE) {
        if ((b == 16) && (letbase == 'A')) {
            *--s = 'X';
        } else if ((b == 16) && (letbase == 'a')) {
            *--s = 'x';
        }

        *--s = '0';
    }

    if (neg) {
        if (width && (flags & PAD_ZERO)) {
            printc(out, out_len, '-');
            ++pc;
            --width;
        } else {
            *--s = '-';
        }
    }

    return pc + prints(out, out_len, s, width, flags);
}

/**
 * @brief 格式化输出的核心状态机
 *
 * @details 逐字符扫描 `format`：普通字符直接交给 `printc()`；遇到 `%` 后
 *          依次解析 `-`（左对齐）、`#`（备选前缀）、连续的 `0`（零填充）与
 *          十进制宽度，再按转换字符分派：`s` 取字符串指针（为 `NULL` 时打印
 *          `(null)`）、`d`/`i` 取 `int` 按十进制有符号、`x`/`X`/`u` 取
 *          `uint32_t`、`p`/`P` 取 `uint64_t` 按十六进制、`ll` 前缀先做参数
 *          对齐再取 `uint64_t`、`l` 前缀取 `long`，`c` 取 `int` 塞进两字节
 *          临时数组后按字符串打印。`out` 为 `NULL` 时全程输出到串口。
 * @param[in,out] out     写游标地址；为 `NULL` 表示输出到串口
 * @param[in,out] out_len 剩余字节数的地址；为 `NULL` 表示不限长
 * @param[in]     format  格式串，须以 NUL 结尾
 * @param[in]     args    由调用方 `va_start()` 得到的可变参数游标
 * @return 写出的字符个数（不含结尾补写的 NUL）
 *
 * @note 三处实证缺陷：单 `l` 前缀分支之后没有 `continue`，于是 `%ld`/`%lu`
 *       会先输出数值、再把后缀字母当普通字符打出来（结果形如 `42d`）；
 *       `ll` 分支里的 `if (sizeof(uint64_t) == sizeof(uint64_t))` 恒真，
 *       其 else 分支永不可达；结尾的 `**out = '\0'` 不受 `out_len` 约束，
 *       缓冲区被写满时终止符正好越界一个字节。此外 `acnt` 只是自制的
 *       参数字节计数，为对齐 64 位参数而额外丢弃 `int` 实参的做法依赖
 *       ABI 假设，无法表达"非法格式"的识别（未识别的转换字符被静默跳过）。
 *       属代码现状，本批仅登记不改。
 */
static int print(char **out, uint32_t *out_len, const char *format, va_list args)
{
    int      width, flags, acnt = 0;
    int      pc = 0;
    char     scr[2];
    uint64_t tmp;

    for (; *format != 0; ++format) {
        if (*format == '%') {
            ++format;
            width = flags = 0;

            if (*format == '\0') {
                break;
            }

            if (*format == '%') {
                goto out;
            }

            /* Get flags */
            if (*format == '-') {
                ++format;
                flags = PAD_RIGHT;
            }

            if (*format == '#') {
                ++format;
                flags |= PAD_ALTERNATE;
            }

            while (*format == '0') {
                ++format;
                flags |= PAD_ZERO;
            }

            /* Get width */
            for (; *format >= '0' && *format <= '9'; ++format) {
                width *= 10;
                width += *format - '0';
            }

            if (*format == 's') {
                char *s = va_arg(args, char *);
                acnt += sizeof(char *);
                pc += prints(out, out_len, s ? s : "(null)", width, flags);
                continue;
            }

            if ((*format == 'd') || (*format == 'i')) {
                pc += printi(out, out_len, va_arg(args, int), 10, 1, width, flags, '0');
                acnt += sizeof(int);
                continue;
            }

            if (*format == 'x') {
                pc += printi(out, out_len, va_arg(args, uint32_t), 16, 0, width, flags, 'a');
                acnt += sizeof(uint32_t);
                continue;
            }

            if (*format == 'X') {
                pc += printi(out, out_len, va_arg(args, uint32_t), 16, 0, width, flags, 'A');
                acnt += sizeof(uint32_t);
                continue;
            }

            if (*format == 'u') {
                pc += printi(out, out_len, va_arg(args, uint32_t), 10, 0, width, flags, 'a');
                acnt += sizeof(uint32_t);
                continue;
            }

            if (*format == 'p') {
                pc += printi(out, out_len, va_arg(args, uint64_t), 16, 0, width, flags, 'a');
                acnt += sizeof(uint64_t);
                continue;
            }

            if (*format == 'P') {
                pc += printi(out, out_len, va_arg(args, uint64_t), 16, 0, width, flags, 'A');
                acnt += sizeof(uint64_t);
                continue;
            }

            if (*format == 'l' && *(format + 1) == 'l') {
                while (acnt & (sizeof(uint64_t) - 1)) {
                    va_arg(args, int);
                    acnt += sizeof(int);
                }

                if (sizeof(uint64_t) == sizeof(uint64_t)) {
                    tmp = va_arg(args, uint64_t);
                    acnt += sizeof(uint64_t);
                } else {
                    ((uint64_t *)&tmp)[0] = va_arg(args, uint64_t);
                    ((uint64_t *)&tmp)[1] = va_arg(args, uint64_t);
                    acnt += 2 * sizeof(uint64_t);
                }

                if (*(format + 2) == 'u') {
                    format += 2;
                    pc += printi(out, out_len, tmp, 10, 0, width, flags, 'a');
                } else if (*(format + 2) == 'x') {
                    format += 2;
                    pc += printi(out, out_len, tmp, 16, 0, width, flags, 'a');
                } else if (*(format + 2) == 'X') {
                    format += 2;
                    pc += printi(out, out_len, tmp, 16, 0, width, flags, 'A');
                } else {
                    format += 1;
                    pc += printi(out, out_len, tmp, 10, 1, width, flags, '0');
                }

                continue;
            } else if (*format == 'l') {
                if (*(format + 1) == 'x') {
                    format += 1;
                    pc += printi(out, out_len, va_arg(args, uint64_t), 16, 0, width, flags, 'a');
                    acnt += sizeof(uint64_t);
                } else if (*(format + 1) == 'X') {
                    format += 1;
                    pc += printi(out, out_len, va_arg(args, uint64_t), 16, 0, width, flags, 'A');
                    acnt += sizeof(uint64_t);
                } else {
                    pc += printi(out, out_len, va_arg(args, long), 10, 1, width, flags, '0');
                    acnt += sizeof(long);
                }
            }

            if (*format == 'c') {
                /* char are converted to int then pushed on the stack */
                scr[0] = va_arg(args, int);
                scr[1] = '\0';
                pc += prints(out, out_len, scr, width, flags);
                acnt += sizeof(int);
                continue;
            }
        } else {
        out:
            printc(out, out_len, *format);
            ++pc;
        }
    }

    if (out) {
        **out = '\0';
    }

    return pc;
}

/**
 * @brief 把格式化结果写入内存缓冲区（不限长）
 *
 * @details 用 `va_start()` 取可变参数后调用 `print(&out, NULL, ...)`：
 *          `out` 以指针地址的形式传入，故 `print()` 会随写随前移它，
 *          并在结束时补写 NUL；`out_len` 传 `NULL` 表示完全不做长度限制。
 * @param[out] out    输出缓冲区，容量必须由调用方保证足够
 * @param[in]  format 格式串
 * @param[in]  ...    与 `format` 对应的可变实参列表
 * @return 写出的字符个数（不含结尾 NUL）
 *
 * @note 传 `out` 为 `NULL` 并不能当作"丢弃输出"使用：`print()` 里的
 *       `printc()` 因 `*out` 为空而跳过写入（计数却照常累加），但函数结尾
 *       仍会执行 `**out = '\0'`，即解引用空指针；本函数也不检查缓冲区容量。
 *       属代码现状，本批仅登记不改。
 */
int basic_sprintf(char *out, const char *format, ...)
{
    va_list args;
    int     retval;
    va_start(args, format);
    retval = print(&out, NULL, format, args);
    va_end(args);
    return retval;
}

/**
 * @brief 带长度上限的 `basic_sprintf()`
 *
 * @details 与 `basic_sprintf()` 的唯一区别是把 `out_sz` 的地址作为
 *          `out_len` 交给 `print()`，希望在写满 `out_sz` 字节后停止。
 * @param[out] out     输出缓冲区
 * @param[in]  out_sz  缓冲区可用字节数
 * @param[in]  format  格式串
 * @param[in]  ...     与 `format` 对应的可变实参列表
 * @return `print()` 统计的写出字符数（不含结尾 NUL）
 *
 * @note 上限并不成立：`printc()` 只在余量大于 0 时递减计数，余量一旦减到 0
 *       就落入"不限长"分支继续写并前移游标；再叠加结尾无条件的
 *       `**out = '\0'`，本函数并不能保证只写 `out_sz` 字节，返回值也不表示
 *       被截断前的应有长度。属代码现状，本批仅登记不改。
 */
int basic_snprintf(char *out, uint32_t out_sz, const char *format, ...)
{
    va_list args;
    int     retval;
    va_start(args, format);
    retval = print(&out, &out_sz, format, args);
    va_end(args);
    return retval;
}

/**
 * @brief 把格式化结果直接打印到串口
 *
 * @details 调用 `print(NULL, NULL, format, args)`，两个输出游标都为 `NULL`，
 *          于是每个字符（含填充字符）都走 `arch_board_serial_putc()`，
 *          既不写缓冲区也不补结尾 NUL。
 * @param[in]  format 格式串，须以 NUL 结尾
 * @param[in]  ...    与 `format` 对应的可变实参列表
 * @return 输出到串口的字符个数
 *
 * @note `libfdt_env.h` 把 `printf` 宏定义成本函数，因此 `basic_main.c` 与
 *       libfdt 代码里出现的 `printf()` 实际都走串口输出。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









int basic_printf(const char *format, ...)
{
    va_list args;
    int     retval;
    va_start(args, format);
    retval = print(NULL, NULL, format, args);
    va_end(args);
    return retval;
}
