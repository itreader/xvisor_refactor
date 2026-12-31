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
 * @file stringlib.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Jean-Christophe DUBOIS (jcd@tribudubois.net)
 * @brief 字符串与内存操作库实现
 *
 * @details 提供 string.h 风格的 strlen、strcpy、strcmp、strto 系列与 mem
 *          系列函数，供不能依赖宿主 C 库的内核代码使用。多数函数语义与
 *          C 标准一致，但有若干差异：strncpy 不补齐尾部 '\0'，
 *          strchr/strnchr 对 '\0' 返回 NULL，str2lower/str2upper 接受
 *          NULL，strlcpy/strlcat 采用 BSD 返回值约定；另有 str2ipaddr、
 *          u64_to_size_str、vsscanf 等内核专用辅助函数。除少数显式说明者
 *          外，函数均不做 NULL 或缓冲区长度检查。
 */

#include <libs/ctype.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#include <stdarg.h>

/**
 * @brief 计算以 '\0' 结尾的字符串长度
 *
 * @param[in] s 字符串，不能为 NULL
 *
 * @return 不含结尾 '\0' 的字符个数
 */
size_t strlen(const char *s)
{
    size_t ret = 0;

    /* search end of string */
    for (; *s != '\0'; s++, ret++) {
    }

    return ret;
}

/**
 * @brief 在长度上限内计算字符串长度
 *
 * @details 最多扫描 n 个字符，遇到 '\0' 提前结束；n 为 0 时不访问 s。
 *
 * @param[in] s 字符串
 * @param[in] n 最多扫描的字符数
 *
 * @return 字符串长度与 n 中的较小值
 */
size_t strnlen(const char *s, size_t n)
{
    size_t ret = 0;

    if (n > 0) {
        /* search end of string with limit*/
        for (; (*s != '\0') && (ret != n); s++, ret++) {
        }
    }

    return ret;
}

/**
 * @brief 把字符串（含结尾 '\0'）拷贝到目标缓冲区
 *
 * @param[out] dest 目标缓冲区，容量必须足够
 * @param[in]  src  源字符串
 *
 * @return 返回 dest
 */
char *strcpy(char *dest, const char *src)
{
    char *save = dest;

    /* copy string */
    for (; (*dest = *src) != '\0'; dest++, src++) {
    }

    return save;
}

/**
 * @brief 最多拷贝 n 个字符到目标缓冲区
 *
 * @details 遇到 src 的 '\0' 即停止；与 C 标准不同，当 src 短于 n 时
 *          不会用 '\0' 把剩余 n 个字节全部填满，目标缓冲区尾部内容
 *          保持原样。
 *
 * @param[out] dest 目标缓冲区
 * @param[in]  src  源字符串
 * @param[in]  n    最多拷贝的字符数，为 0 时不写入
 *
 * @return 返回 dest
 */
char *strncpy(char *dest, const char *src, size_t n)
{
    char *save = dest;

    if (n > 0) {
        /* copy string with limit */
        for (; n && ((*dest = *src) != '\0'); dest++, src++, n--) {
        }
    }

    return save;
}

/**
 * @brief 有长度限制的安全字符串拷贝（BSD 语义）
 *
 * @details 最多拷贝 n - 1 个字符到 dest，并在 n 大于 0 时保证以 '\0' 结尾；
 *          返回值始终按完整源串长度计算，便于调用者判断是否被截断。
 *
 * @param[out] dest 目标缓冲区
 * @param[in]  src  源字符串
 * @param[in]  n    目标缓冲区字节数，为 0 时不写入
 *
 * @return 源字符串的长度（即本应写入的字符数），可能大于等于 n
 */
size_t strlcpy(char *dest, const char *src, size_t n)
{
    size_t ret = 0;

    if (n > 0) {
        /* copy string with limit */
        for (n--; n && ((*dest = *src) != '\0'); dest++, src++, ret++, n--) {
        }

        /* add a trailing 0 */
        if (n == 0) {
            *dest = '\0';
        }
    }

    /* increase ret until end of src */
    for (; *src != '\0'; src++, ret++) {
    }

    return ret;
}

/**
 * @brief 把 src 追加到 dest 末尾
 *
 * @param[in,out] dest 目标字符串，缓冲区必须足够容纳两者
 * @param[in]     src  源字符串
 *
 * @return 返回 dest
 */
char *strcat(char *dest, const char *src)
{
    char *save = dest;

    /* move to end of dest */
    for (; *dest != '\0'; dest++) {
    }

    /* copy src to end of dest */
    for (; (*dest = *src) != '\0'; dest++, src++) {
    }

    return save;
}

/**
 * @brief 最多把 src 的 n 个字符追加到 dest 末尾
 *
 * @details 先定位 dest 末尾（最多前进 n 个字符），再追加 src 的字符，
 *          整个操作受同一个计数 n 限制。与 C 标准不同：当恰好追加了 n
 *          个字符时不会自动补写结尾 '\0'，调用者需自行保证缓冲区布局。
 *
 * @param[in,out] dest 目标字符串
 * @param[in]     src  源字符串
 * @param[in]     n    最多追加（含定位 dest 末尾）的字符数
 *
 * @return 返回 dest
 */
char *strncat(char *dest, const char *src, size_t n)
{
    char *save = dest;

    if (n > 0) {
        /* move to end of dest */
        for (; n && (*dest != '\0'); dest++, n--) {
        }

        /* copy src to end of dest */
        for (; n && ((*dest = *src) != '\0'); dest++, src++, n--) {
        }
    }

    return save;
}

/**
 * @brief 有长度限制的安全字符串拼接（BSD 语义）
 *
 * @details 最多在 dest 末尾追加到总长 n - 1，并保证 '\0' 结尾；返回值
 *          为“本应得到的字符串长度”，大于等于 n 表示发生了截断。
 *
 * @param[in,out] dest 目标字符串
 * @param[in]     src  源字符串
 * @param[in]     n    dest 缓冲区字节数
 *
 * @return 期望得到的字符串总长度（strlen(dest) + strlen(src)）
 *
 * @note 当 dest 自身长度已达到或超过 n 时，扫描在计数用尽处停止，没有
 *       继续统计 dest 剩余字符，返回值会小于真实的期望长度。
 *       属代码现状，本批仅登记不改。
 */
size_t strlcat(char *dest, const char *src, size_t n)
{
    size_t ret = 0;

    if (n > 0) {
        /* move to end of dest */
        for (n--; n && (*dest != '\0'); dest++, ret++, n--) {
        }

        /* copy src to end of dest */
        for (; n && ((*dest = *src) != '\0'); dest++, src++, ret++, n--) {
        }

        /* add a trailing 0 */
        if (n == 0) {
            *dest = '\0';
        }
    }

    /* increase ret until end of src */
    for (; *src != '\0'; src++, ret++) {
    }

    return ret;
}

/**
 * @brief 比较两个字符串
 *
 * @details 逐字符比较，遇到差异或 '\0' 结束。
 *
 * @param[in] a 第一个字符串
 * @param[in] b 第二个字符串
 *
 * @return 小于、等于、大于 0 分别表示 a 字典序小于、等于、大于 b
 */
int strcmp(const char *a, const char *b)
{
    /* search first diff or end of string */
    for (; *a == *b && *a != '\0'; a++, b++) {
    }

    return *a - *b;
}

/**
 * @brief 比较两个字符串的前 n 个字符
 *
 * @param[in] a 第一个字符串
 * @param[in] b 第二个字符串
 * @param[in] n 最多比较的字符数，为 0 时直接返回 0
 *
 * @return 小于、等于、大于 0 分别表示 a 前 n 个字符小于、等于、大于 b
 */
int strncmp(const char *a, const char *b, size_t n)
{
    if (n > 0) {
        /* search first diff or end of string */
        for (n--; n != 0 && *a == *b && *a != '\0'; a++, b++, n--) {
        }

        return *a - *b;
    } else {
        return 0;
    }
}

/**
 * @brief 忽略大小写比较两个字符串
 *
 * @details 逐字符转小写后比较，直到出现差异或同时到达 '\0'。
 *
 * @param[in] s1 第一个字符串
 * @param[in] s2 第二个字符串
 *
 * @return 最后一个不同字符转小写后的差值；完全相同返回 0
 */
int strcasecmp(const char *s1, const char *s2)
{
    int c1, c2;

    do {
        c1 = tolower(*s1++);
        c2 = tolower(*s2++);
    } while (c1 == c2 && c1 != 0);

    return c1 - c2;
}

/**
 * @brief 忽略大小写比较两个字符串的前 n 个字符
 *
 * @param[in] a 第一个字符串
 * @param[in] b 第二个字符串
 * @param[in] n 最多比较的字符数，为 0 时直接返回 0
 *
 * @return 最后一个比较字符转小写后的差值；前 n 个字符相同返回 0
 */
int strncasecmp(const char *a, const char *b, size_t n)
{
    if (n > 0) {
        /* search first diff or end of string */
        for (n--; n != 0 && tolower(*a) == tolower(*b) && *a != '\0'; a++, b++, n--) {
        }

        return tolower(*a) - tolower(*b);
    }

    return 0;
}

/**
 * @brief 查找字符首次出现的位置
 *
 * @details 逐字符比较直到命中或到达 '\0'。
 *
 * @param[in] s 待搜索的字符串
 * @param[in] c 待查找的字符（按 char 截断）
 *
 * @return 指向首次出现位置的指针；未找到返回 NULL
 *
 * @note 与标准库不同，c 为 '\0' 时也返回 NULL，而不是指向字符串结尾。
 *       属代码现状，本批仅登记不改。
 */
char *strchr(const char *s, int c)
{
    /* search for the c char starting left */
    for (; *s != (char)c && *s != '\0'; s++) {
    }

    return *s == '\0' ? NULL : (char *)s;
}

/**
 * @brief 查找字符最后一次出现的位置
 *
 * @details 从字符串结尾的 '\0' 开始向回扫描，因此也可以用来定位结尾。
 *
 * @param[in] s 待搜索的字符串
 * @param[in] c 待查找的字符（按 char 截断）
 *
 * @return 指向最后一次出现位置的指针；未找到返回 NULL
 */
char *strrchr(const char *s, int c)
{
    const char *p = s + strlen(s);

    /* search for the c char starting right */
    for (; *p != (char)c && p != s; p--) {
    }

    return (*p != c) ? NULL : (char *)p;
}

/**
 * @brief 在前 n 个字符内查找指定字符
 *
 * @param[in] s 待搜索的字符串
 * @param[in] n 最多扫描的字符数
 * @param[in] c 待查找的字符（按 char 截断）
 *
 * @return 指向命中位置的指针；未命中、n 为 0 或 c 为 '\0' 时返回 NULL
 *
 * @note 与标准库语义不同：参数顺序是 (s, n, c)，且 c 为 '\0' 时返回
 *       NULL。属代码现状，本批仅登记不改。
 */
char *strnchr(const char *s, size_t n, int c)
{
    for (; n && *s != (char)c && *s != '\0'; s++, n--) {
    }

    return *s == '\0' || n == 0 ? NULL : (char *)s;
}

/**
 * @brief 查找子串首次出现的位置
 *
 * @details 先按首字符快速筛选，命中后再逐字符比较剩余部分；空子串直接
 *          返回 string。
 *
 * @param[in] string    被搜索的字符串
 * @param[in] substring 待查找的子串
 *
 * @return 指向子串首次出现位置的指针；未找到返回 NULL
 */
const char *strstr(const char *string, const char *substring)
{
    const char *a, *b;

    /* First scan quickly through the two strings looking for a
     * single-character match.  When it's found, then compare the
     * rest of the substring.
     */

    b = substring;

    if (*b == 0) {
        return string;
    }

    for (; *string != 0; string += 1) {
        if (*string != *b) {
            continue;
        }

        a = string;

        for (;;) {
            if (*b == 0) {
                return string;
            }

            if (*a++ != *b++) {
                break;
            }
        }

        b = substring;
    }

    return NULL;
}

/**
 * @brief 就地把字符串中的大写字母转为小写
 *
 * @details 只转换 'A' 到 'Z'，其它字符保持不变；s 为 NULL 时直接返回，
 *          因此比多数标准库函数更宽容。
 *
 * @param[in,out] s 待转换的字符串，可为 NULL
 */
void str2lower(char *s)
{
    if (s) {
        for (; *s != '\0'; s++) {
            if ('A' <= *s && *s <= 'Z') {
                *s = (*s - 'A') + 'a';
            }
        }
    }
}

/**
 * @brief 就地把字符串中的小写字母转为大写
 *
 * @details 只转换 'a' 到 'z'，其它字符保持不变；s 为 NULL 时直接返回。
 *
 * @param[in,out] s 待转换的字符串，可为 NULL
 */
void str2upper(char *s)
{
    if (s) {
        for (; *s != '\0'; s++) {
            if ('a' <= *s && *s <= 'z') {
                *s = (*s - 'a') + 'A';
            }
        }
    }
}

/**
 * @brief 把字符串按指定进制转换为有符号长整型
 *
 * @details 先跳过前导空白，处理可选的正负号，再复用 strtoull 解析数值，
 *          最后按符号取反。base 为 0 时由 strtoull 自动识别 0x/0 前缀。
 *          base 非法（负数、1 或大于 16）时返回 0 且 endptr 回指 s。
 *
 * @param[in]  s      待解析字符串
 * @param[out] endptr 可选，返回第一个未解析字符的位置，可为 NULL
 * @param[in]  base   进制，0 表示自动识别，或 2 到 16
 *
 * @return 解析出的数值；无法解析时返回 0
 *
 * @note 没有溢出检测：负数字面量先按无符号解析再乘 -1，超出范围时结果
 *       按二进制补码回绕。属代码现状，本批仅登记不改。
 */
long long strtoll(const char *s, char **endptr, int base)
{
    long long val;
    int       mult = 1;

    if (base < 0 || base == 1 || base > 16) {
        if (endptr) {
            *endptr = (char *)s;
        }

        return 0;
    }

    /* skip spaces and tabs */
    s = skip_spaces(s);

    /* handle sign */
    if (*s == '-') {
        mult = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    val = (long long)strtoull(s, endptr, base);

    val *= mult;

    return val;
}

/**
 * @brief 把字符串转换为有符号长整型
 *
 * @details 直接返回 strtoll 的结果，在 long 为 32 位的架构上高位会被截断。
 *
 * @param[in]  s      待解析字符串
 * @param[out] endptr 可选，返回第一个未解析字符的位置
 * @param[in]  base   进制，0 表示自动识别
 *
 * @return 解析出的数值
 */
long strtol(const char *s, char **endptr, int base)
{
    return strtoll(s, endptr, base);
}

/**
 * @brief 把字符串按十进制转换为 int
 *
 * @details 内部调用 strtoll(s, NULL, 10)，不做错误检查，超出 int 范围时
 *          结果被截断。
 *
 * @param[in] s 待解析字符串
 *
 * @return 解析出的整数；无法解析时返回 0
 */
int atoi(const char *s)
{
    return strtoll(s, NULL, 10);
}

/**
 * @brief 把字符串按指定进制转换为无符号 64 位整数
 *
 * @details 跳过前导空白后处理 0x/0 前缀：base 为 0 时 "0x" 表示十六进制、
 *          前导 "0" 表示八进制，否则按十进制；随后逐个字符累积数值，
 *          遇到非法字符或大于等于 base 的数字即停止。
 *
 * @param[in]  s      待解析字符串
 * @param[out] endptr 可选，返回第一个未解析字符的位置，可为 NULL
 * @param[in]  base   进制，0 表示自动识别，或 2 到 16
 *
 * @return 解析出的数值；base 非法或无有效数字时返回 0
 *
 * @note 没有溢出检测，超长数字会静默回绕；"0x" 后无数字时会跳过前缀并
 *       返回 0。属代码现状，本批仅登记不改。
 */
uint64_t strtoull(const char *s, char **endptr, int base)
{
    uint64_t val = 0;
    uint32_t digit;

    if (base < 0 || base == 1 || base > 16) {
        if (endptr) {
            *endptr = (char *)s;
        }

        return 0;
    }

    /* skip spaces and tabs */
    s = skip_spaces(s);

    /* handle implicit base */
    if (*s == '0') {
        if (*(s + 1) == 'x') {
            if (base == 0 || base == 16) {
                base = 16;
                s += 2;
            } else {
                if (endptr) {
                    *endptr = (char *)s;
                }

                return 0;
            }
        } else if (base == 0) {
            base = 8;
            s++;
        }
    }

    if (base == 0) {
        base = 10;
    }

    for (; *s != '\0'; s++) {
        if ('A' <= *s && *s <= 'F') {
            digit = 10 + (*s - 'A');
        } else if ('a' <= *s && *s <= 'f') {
            digit = 10 + (*s - 'a');
        } else if ('0' <= *s && *s <= '9') {
            digit = *s - '0';
        } else {
            break;
        }

        if (digit >= base) {
            break;
        }

        val = val * base + digit;
    }

    if (endptr) {
        *endptr = (char *)s;
    }

    return val;
}

/**
 * @brief 把字符串转换为无符号长整型
 *
 * @details 直接返回 strtoull 的结果。
 *
 * @param[in]  s      待解析字符串
 * @param[out] endptr 可选，返回第一个未解析字符的位置
 * @param[in]  base   进制，0 表示自动识别
 *
 * @return 解析出的数值
 */
uint64_t strtoul(const char *s, char **endptr, int base)
{
    return strtoull(s, endptr, base);
}

/**
 * @brief 根据 0x 前缀修正并返回真正的数字起始位置
 *
 * @details base 为 0 时推断进制：0x 前缀（且后面是十六进制数字）为 16，
 *          仅 0 开头为 8，否则为 10；若最终进制为 16 且字符串带 0x 前缀，
 *          则跳过这两个字符。
 *
 * @param[in]  s    待解析字符串
 * @param[in,out] base 输入可为 0，输出推断或保留的进制
 *
 * @return 指向数字部分起始字符的指针
 */
const char *_parse_integer_fixup_radix(const char *s, uint32_t *base)
{
    if (*base == 0) {
        if (s[0] == '0') {
            if (_tolower(s[1]) == 'x' && isxdigit(s[2])) {
                *base = 16;
            } else {
                *base = 8;
            }
        } else {
            *base = 10;
        }
    }

    if (*base == 16 && s[0] == '0' && _tolower(s[1]) == 'x') {
        s += 2;
    }

    return s;
}

/**
 * @brief 解析点分十进制 IPv4 地址
 *
 * @details 依次解析 4 个十进制字节，每个必须不大于 255；前 3 段之后必须
 *          紧跟 '.'，最后一段之后不检查剩余字符。
 *
 * @param[out] ipaddr 输出缓冲区，写入 4 个字节的网络序地址
 * @param[in]  str    点分十进制字符串
 *
 * @return 解析成功返回 1；格式错误或某段大于 255 返回 0
 *
 * @note 最后一段之后的多余字符（如 "1.2.3.4.5"）不会被拒绝，会被当作
 *       合法地址。属代码现状，本批仅登记不改。
 */
int str2ipaddr(unsigned char *ipaddr, const char *str)
{
    uint64_t tmp;
    int      i;

    tmp = 0;

    for (i = 0; i < 4; i++, ipaddr++) {
        tmp = strtoull(str, (char **)&str, 10);

        if (tmp > 255) {
            return 0;
        }

        if (*str == '.') {
            str++;
        } else if (i != 3) {
            return 0;
        }

        *ipaddr = (unsigned char)tmp;
    }

    return 1;
}

/**
 * @brief 查找 cs 中第一个出现在 ct 里的字符
 *
 * @param[in] cs 被搜索的字符串
 * @param[in] ct 字符集合
 *
 * @return 指向 cs 中命中字符的指针；cs 中没有 ct 里的字符时返回 NULL
 */
char *strpbrk(const char *cs, const char *ct)
{
    char *ret = NULL;

    for (; *ct != '\0' && (ret = strchr(cs, *ct)) == NULL; ct++) {
    }

    return ret;
}

/**
 * @brief 按分隔符集合切分字符串（可重入）
 *
 * @details 从 *s 开始找到第一个分隔符并把它改写成 '\0'，返回本段起始
 *          地址，同时把 *s 更新为下一段的起始位置；*s 为 NULL 时返回 NULL。
 *          连续分隔符会产生空字段。
 *
 * @param[in,out] s  指向当前解析位置的指针的指针
 * @param[in]     ct 分隔符集合
 *
 * @return 本段字符串起始地址；已无内容时返回 NULL
 */
char *strsep(char **s, const char *ct)
{
    char *sbegin = *s;
    char *end;

    if (sbegin != NULL) {
        end = strpbrk(sbegin, ct);

        if (end) {
            *end = '\0';
            end++;
        }

        *s = end;
    }

    return sbegin;
}

/**
 * @brief 把内存数据拷贝到 I/O 地址空间
 *
 * @details 通过 vmm_writeb 逐字节写出，先处理可能存在的奇数字节，再按
 *          两字节一组推进；适用于不能直接按字访问的设备寄存器/显存。
 *
 * @param[out] dest  I/O 目标地址
 * @param[in]  src   普通内存源地址
 * @param[in]  count 拷贝字节数
 *
 * @return 返回 dest
 */
void *memcpy_toio(void *dest, const void *src, size_t count)
{
    uint8_t *dst8 = (uint8_t *)dest;
    uint8_t *src8 = (uint8_t *)src;

    if (count & 1) {
        vmm_writeb(src8[0], &dst8[0]);
        dst8 += 1;
        src8 += 1;
    }

    count /= 2;

    while (count--) {
        vmm_writeb(src8[0], &dst8[0]);
        vmm_writeb(src8[1], &dst8[1]);

        dst8 += 2;
        src8 += 2;
    }

    return dest;
}

/**
 * @brief 从 I/O 地址空间拷贝数据到内存
 *
 * @details 通过 vmm_readb 逐字节读入，先处理奇数字节，再两字节一组推进。
 *
 * @param[out] dest  普通内存目标地址
 * @param[in]  src   I/O 源地址
 * @param[in]  count 拷贝字节数
 *
 * @return 返回 dest
 */
void *memcpy_fromio(void *dest, const void *src, size_t count)
{
    uint8_t *dst8 = (uint8_t *)dest;
    uint8_t *src8 = (uint8_t *)src;

    if (count & 1) {
        dst8[0] = vmm_readb(&src8[0]);
        dst8 += 1;
        src8 += 1;
    }

    count /= 2;

    while (count--) {
        dst8[0] = vmm_readb(&src8[0]);
        dst8[1] = vmm_readb(&src8[1]);

        dst8 += 2;
        src8 += 2;
    }

    return dest;
}

/**
 * @brief 拷贝内存，允许源与目标区域重叠
 *
 * @details 按地址大小选择方向：目标在源之前（或不相交）时从低地址向高
 *          地址顺序拷贝，否则从末尾向回倒序拷贝，从而避免重叠破坏数据。
 *          奇数字节单独处理，其余两字节一组搬运。
 *
 * @param[out] dest  目标缓冲区
 * @param[in]  src   源缓冲区
 * @param[in]  count 拷贝字节数
 *
 * @return 返回 dest
 */
void *memmove(void *dest, const void *src, size_t count)
{
    uint8_t       *dst8 = (uint8_t *)dest;
    const uint8_t *src8 = (uint8_t *)src;

    if (src8 > dst8) {
        if (count & 1) {
            dst8[0] = src8[0];
            dst8 += 1;
            src8 += 1;
        }

        count /= 2;

        while (count--) {
            dst8[0] = src8[0];
            dst8[1] = src8[1];

            dst8 += 2;
            src8 += 2;
        }
    } else {
        dst8 += count;
        src8 += count;

        if (count & 1) {
            dst8 -= 1;
            src8 -= 1;
            dst8[0] = src8[0];
        }

        count /= 2;

        while (count--) {
            dst8 -= 2;
            src8 -= 2;

            dst8[0] = src8[0];
            dst8[1] = src8[1];
        }
    }

    return dest;
}

#if !defined(ARCH_HAS_MEMSET)

/**
 * @brief 把内存区域填充为指定字节值
 *
 * @details c 被截断为单字节；先处理奇数字节，再两字节一组写入。
 *          未定义 ARCH_HAS_MEMSET 时才会编译本实现。
 *
 * @param[out] dest  目标缓冲区
 * @param[in]  c     填充值，只使用最低 8 位
 * @param[in]  count 填充字节数
 *
 * @return 返回 dest
 */
void *memset(void *dest, int c, size_t count)
{
    uint8_t *dst8 = (uint8_t *)dest;
    uint8_t  ch   = (uint8_t)c;

    if (count & 1) {
        dst8[0] = ch;
        dst8 += 1;
    }

    count /= 2;

    while (count--) {
        dst8[0] = ch;
        dst8[1] = ch;
        dst8 += 2;
    }

    return dest;
}
#endif

/**
 * @brief 把 I/O 地址空间的一段区域填充为指定值
 *
 * @details 通过 vmm_writeb 逐字节写出，先处理奇数字节，再两字节一组推进。
 *
 * @param[out] dest  I/O 目标地址
 * @param[in]  c     填充值，只使用最低 8 位
 * @param[in]  count 填充字节数
 *
 * @return 返回 dest
 */
void *memset_io(void *dest, int c, size_t count)
{
    uint8_t *dst8 = (uint8_t *)dest;
    uint8_t  ch   = (uint8_t)c;

    if (count & 1) {
        vmm_writeb(ch, &dst8[0]);
        dst8 += 1;
    }

    count /= 2;

    while (count--) {
        vmm_writeb(ch, &dst8[0]);
        vmm_writeb(ch, &dst8[1]);
        dst8 += 2;
    }

    return dest;
}

/**
 * @brief 比较两块内存的前 n 个字节
 *
 * @param[in] s1 第一块内存
 * @param[in] s2 第二块内存
 * @param[in] n  比较的字节数，为 0 时应返回 0
 *
 * @return 小于、等于、大于 0 分别表示 s1 的差异字节小于、等于、大于 s2
 *
 * @note 循环条件先比较字节再看 n，n 为 0 时仍会读取 s1、s2 各一个字节，
 *       零长度比较时若指针不可访问会触发异常。属代码现状，本批仅登记不改。
 */
int memcmp(const void *s1, const void *s2, size_t n)
{
    for (; *(char *)s1 == *(char *)s2 && n; s1++, s2++, n--) {
    }

    return n == 0 ? 0 : *(char *)s1 - *(char *)s2;
}

/**
 * @brief 在前 n 个字节中查找指定字节值
 *
 * @param[in] s 待搜索的内存
 * @param[in] c 待查找的字节值（按 char 截断）
 * @param[in] n 最多扫描的字节数
 *
 * @return 指向命中字节的指针；未命中或 n 为 0 时返回 NULL
 *
 * @note 与 memcmp 相同的循环写法：n 为 0 时也会先读取 s 的第一个字节。
 *       属代码现状，本批仅登记不改。
 */
void *memchr(const void *s, int c, size_t n)
{
    for (; *(const char *)s != (char)c && n; s++, n--) {
    }

    return n == 0 ? NULL : (void *)s;
}

/**
 * @brief 解析字符串开头的连续十进制数字并推进指针
 *
 * @details 逐位累积数值，遇到非数字字符停止，并把 *s 更新到第一个非数字
 *          字符处；不做溢出检查。
 *
 * @param[in,out] s 指向字符串指针的指针，解析后前移
 *
 * @return 解析出的整数；没有数字时返回 0
 */
int skip_atoi(const char **s)
{
    int i = 0;

    while (isdigit(**s)) {
        i = i * 10 + *((*s)++) - '0';
    }

    return i;
}

/**
 * @brief 跳过字符串开头的空白字符
 *
 * @param[in] str 待处理的字符串
 *
 * @return 指向第一个非空白字符的指针；全为空白时指向结尾 '\0'
 */
char *skip_spaces(const char *str)
{
    for (; isspace(*str); str++) {
    }

    return (char *)str;
}

/**
 * @brief 计算 s 开头连续由 accept 中字符组成的长度
 *
 * @param[in] s      待扫描字符串
 * @param[in] accept 允许的字符集合
 *
 * @return 连续命中 accept 的字符个数
 */
size_t strspn(const char *s, const char *accept)
{
    size_t      n;
    const char *p;

    for (n = 0; *s; s++, n++) {
        for (p = accept; *p && *p != *s; p++) {
        }

        if (!*p) {
            break;
        }
    }

    return n;
}

/**
 * @brief 计算 s 开头连续不含 reject 中字符的长度
 *
 * @param[in] s      待扫描字符串
 * @param[in] reject 禁止出现的字符集合
 *
 * @return 在遇到 reject 中任一字符之前的字符个数
 */
size_t strcspn(const char *s, const char *reject)
{
    size_t ret = 0;

    while (*s) {
        if (strchr(reject, *s)) {
            return ret;
        } else {
            s++, ret++;
        }
    }

    return ret;
}

/**
 * @brief 按分隔符集合切分字符串（可重入版本）
 *
 * @details 首次调用传入 str，后续调用传入 NULL 以沿用 *context。函数跳过
 *          前导分隔符，把当前段末尾的分隔符改写为 '\0'，更新 *context 并
 *          返回本段；没有更多字段时返回 NULL。会修改原字符串。
 *
 * @param[in]     str     待切分字符串，续切时为 NULL
 * @param[in]     delim   分隔符集合
 * @param[in,out] context 保存下次切分位置的上下文
 *
 * @return 本段字符串起始地址；已无字段时返回 NULL
 */
char *strtok_r(char *str, const char *delim, char **context)
{
    char *ret;

    if (str == NULL) {
        str = *context;
    }

    str += strspn(str, delim);

    if (*str == '\0') {
        return NULL;
    }

    ret = str;

    str += strcspn(str, delim);

    if (*str) {
        *str++ = '\0';
    }

    *context = str;

    return ret;
}

/**
 * @brief 把字节数格式化为带单位的可读字符串
 *
 * @details 从 B 开始按 1024 逐级右移，直到数值小于 1024 或单位到达 ZB，
 *          再用 vmm_snprintf 输出“数值 单位”。例如 2048 输出 "2 KB"。
 *
 * @param[in]  val     字节数
 * @param[out] out     输出缓冲区
 * @param[in]  out_len 输出缓冲区字节数，必须不小于 16
 *
 * @return 成功返回 VMM_OK；out 为空或 out_len 小于 16 返回 VMM_ERR_INVALID
 */
int u64_to_size_str(uint64_t val, char *out, size_t out_len)
{
    const char *suffix = "";

    if (!out || (out_len < 16)) {
        return VMM_ERR_INVALID;
    }

    if (val < SZ_1K) {
        suffix = "B";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "KB";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "MB";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "GB";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "TB";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "PB";
        goto found;
    }

    val = val >> 10;

    if (val < SZ_1K) {
        suffix = "EB";
        goto found;
    }

    suffix = "ZB";

found:
    vmm_snprintf(out, out_len, "%" PRIu64 " %s", val, suffix);

    return VMM_OK;
}

/**
 * @brief 在字符串数组中查找完全相同的字符串
 *
 * @details 逐项 strcmp，遇到 NULL 项或比较完 n 项后停止；n 传 (size_t)-1
 *          时可遍历以 NULL 结尾的数组。
 *
 * @param[in] array  字符串数组
 * @param[in] n      数组元素个数，或 (size_t)-1 表示以 NULL 结尾
 * @param[in] string 待匹配字符串
 *
 * @return 命中的下标；未找到返回 VMM_ERR_INVALID
 */
int match_string(const char *const *array, size_t n, const char *string)
{
    int         index;
    const char *item;

    for (index = 0; index < n; index++) {
        item = array[index];

        if (!item) {
            break;
        }

        if (!strcmp(item, string)) {
            return index;
        }
    }

    return VMM_ERR_INVALID;
}

/**
 * @brief 按格式串从缓冲区解析数据（va_list 版本）
 *
 * @details 支持空白匹配、普通字符精确匹配、%* 跳过字段、%n，以及
 *          d/i/u/o/x/X/c/s/% 转换；长度修饰符支持 hh、h、l、ll、z。
 *          解析时先按 strto* 读出数值，若受字段宽度限制再按进制逐位
 *          回退，最后按修饰符写入对应类型的指针。
 *
 * @param[in]  buf  输入缓冲区
 * @param[in]  fmt  格式串
 * @param[in]  args 可变参数列表，元素为各转换对应的输出指针
 *
 * @return 成功赋值的字段个数；输入不匹配时提前结束
 *
 * @note 处理 'l' 修饰的无符号转换时按 uint64_t * 写入，在 long 为 32 位
 *       的架构上会向调用者的 unsigned long 变量多写 4 个字节，破坏相邻
 *       内存。属代码现状，本批仅登记不改。
 */
int vsscanf(const char *buf, const char *fmt, va_list args)
{
    const char *str = buf;
    char       *next;
    char        digit;
    int         num = 0;
    uint8_t     qualifier;
    uint32_t    base;

    union {
        long long s;
        uint64_t  u;
    } val;

    int16_t field_width;
    bool    is_sign;

    while (*fmt) {
        /* skip any white space in format */
        /* white space in format matchs any amount of
         * white space, including none, in the input.
         */
        if (isspace(*fmt)) {
            fmt = skip_spaces(++fmt);
            str = skip_spaces(str);
        }

        /* anything that is not a conversion must match exactly */
        if (*fmt != '%' && *fmt) {
            if (*fmt++ != *str++) {
                break;
            }

            continue;
        }

        if (!*fmt) {
            break;
        }

        ++fmt;

        /* skip this conversion.
         * advance both strings to next white space
         */
        if (*fmt == '*') {
            if (!*str) {
                break;
            }

            while (!isspace(*fmt) && *fmt != '%' && *fmt) {
                fmt++;
            }

            while (!isspace(*str) && *str) {
                str++;
            }

            continue;
        }

        /* get field width */
        field_width = -1;

        if (isdigit(*fmt)) {
            field_width = skip_atoi(&fmt);

            if (field_width <= 0) {
                break;
            }
        }

        /* get conversion qualifier */
        qualifier = -1;

        if (*fmt == 'h' || _tolower(*fmt) == 'l' || _tolower(*fmt) == 'z') {
            qualifier = *fmt++;

            if (unlikely(qualifier == *fmt)) {
                if (qualifier == 'h') {
                    qualifier = 'H';
                    fmt++;
                } else if (qualifier == 'l') {
                    qualifier = 'L';
                    fmt++;
                }
            }
        }

        if (!*fmt) {
            break;
        }

        if (*fmt == 'n') {
            /* return number of characters read so far */
            *va_arg(args, int *) = str - buf;
            ++fmt;
            continue;
        }

        if (!*str) {
            break;
        }

        base    = 10;
        is_sign = false;

        switch (*fmt++) {
            case 'c':
            {
                char *s = (char *)va_arg(args, char *);

                if (field_width == -1) {
                    field_width = 1;
                }

                do {
                    *s++ = *str++;
                } while (--field_width > 0 && *str);

                num++;
            }

                continue;

            case 's':
            {
                char *s = (char *)va_arg(args, char *);

                if (field_width == -1) {
                    field_width = SHRT_MAX;
                }

                /* first, skip leading white space in buffer */
                str = skip_spaces(str);

                /* now copy until next white space */
                while (*str && !isspace(*str) && field_width--) {
                    *s++ = *str++;
                }

                *s = '\0';
                num++;
            }

                continue;

            case 'o':
                base = 8;
                break;

            case 'x':
            case 'X':
                base = 16;
                break;

            case 'i':
                base = 0;

            case 'd':
                is_sign = true;

            case 'u':
                break;

            case '%':

                /* looking for '%' in str */
                if (*str++ != '%') {
                    return num;
                }

                continue;

            default:
                /* invalid format; stop here */
                return num;
        }

        /* have some sort of integer conversion.
         * first, skip white space in buffer.
         */
        str   = skip_spaces(str);

        digit = *str;

        if (is_sign && digit == '-') {
            digit = *(str + 1);
        }

        if (!digit || (base == 16 && !isxdigit(digit)) || (base == 10 && !isdigit(digit)) || (base == 8 && (!isdigit(digit) || digit > '7')) ||
            (base == 0 && !isdigit(digit))) {
            break;
        }

        if (is_sign) {
            val.s = qualifier != 'L' ? strtol(str, &next, base) : strtoll(str, &next, base);
        } else {
            val.u = qualifier != 'L' ? strtoul(str, &next, base) : strtoull(str, &next, base);
        }

        if (field_width > 0 && next - str > field_width) {
            if (base == 0) {
                _parse_integer_fixup_radix(str, &base);
            }

            while (next - str > field_width) {
                if (is_sign) {
                    val.s = sdiv64(val.s, base);
                } else {
                    val.u = udiv64(val.u, base);
                }

                --next;
            }
        }

        switch (qualifier) {
            case 'H': /* that's 'hh' in format */
                if (is_sign) {
                    *va_arg(args, signed char *) = val.s;
                } else {
                    *va_arg(args, unsigned char *) = val.u;
                }

                break;

            case 'h':
                if (is_sign) {
                    *va_arg(args, short *) = val.s;
                } else {
                    *va_arg(args, unsigned short *) = val.u;
                }

                break;

            case 'l':
                if (is_sign) {
                    *va_arg(args, long *) = val.s;
                } else {
                    *va_arg(args, uint64_t *) = val.u;
                }

                break;

            case 'L':
                if (is_sign) {
                    *va_arg(args, long long *) = val.s;
                } else {
                    *va_arg(args, uint64_t *) = val.u;
                }

                break;

            case 'Z':
            case 'z':
                *va_arg(args, size_t *) = val.u;
                break;

            default:
                if (is_sign) {
                    *va_arg(args, int *) = val.s;
                } else {
                    *va_arg(args, uint32_t *) = val.u;
                }

                break;
        }

        num++;

        if (!next) {
            break;
        }

        str = next;
    }

    return num;
}

VMM_ERR_XPORT_SYMBOL(vsscanf);

/**
 * @brief 按格式串从缓冲区解析数据
 *
 * @details 可变参数入口，取出 va_list 后转调 vsscanf。
 *
 * @param[in] buf 输入缓冲区
 * @param[in] fmt 格式串
 *
 * @return 成功赋值的字段个数
 */
int sscanf(const char *buf, const char *fmt, ...)
{
    va_list args;
    int     i;

    va_start(args, fmt);
    i = vsscanf(buf, fmt, args);
    va_end(args);

    return i;
}

VMM_ERR_XPORT_SYMBOL(sscanf);
