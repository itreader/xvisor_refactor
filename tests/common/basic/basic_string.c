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
 * @file basic_string.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件的内存/字符串与数值转换例程
 * @details 在没有 C 运行库的裸机测试镜像里自带一套最小实现：字节级的
 *          `basic_memcpy()`/`basic_memmove()`/`basic_memset()` 等内存操作，
 *          `basic_strlen()`/`basic_strcpy()` 等字符串操作，以及十进制/十六进制
 *          的双向转换（`basic_int2str()`、`basic_hexstr2uint()` 之类），供
 *          `basic_stdio.c`、`basic_main.c` 与 Dhrystone 移植层使用。所有例程
 *          都不做参数校验，调用方必须自己保证缓冲区容量与字符串可终止。
 */

#include <arch_math.h>
#include <basic_string.h>

/**
 * @brief 拷贝固定长度的字节序列
 *
 * @details 若 `count` 为奇数，先单独搬第 1 个字节并把两个游标各自前移，
 *          其余部分按每轮 2 字节向前拷贝 `count / 2` 轮；因此实际拷贝的字节数
 *          就是 `count`，与 `count` 的奇偶无关。
 * @param[out] dest  目标缓冲区起始地址
 * @param[in]  src   源缓冲区起始地址
 * @param[in]  count 拷贝的字节数
 * @return 原样返回 `dest`
 * @note 只按正向地址拷贝，因此不处理 `src` 与 `dest` 重叠的情形（需要重叠
 *       语义时应使用 `basic_memmove()`）；两者都不做容量或空指针校验。
 *       属代码现状，本批仅登记不改。
 */
void *basic_memcpy(void *dest, const void *src, uint32_t count)
{
    uint8_t *dst8 = (uint8_t *)dest;
    uint8_t *src8 = (uint8_t *)src;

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

    return dest;
}

/**
 * @brief 拷贝固定长度字节序列，允许源与目标重叠
 *
 * @details `dest == src` 时直接返回；`src` 地址高于 `dest` 时采用与
 *          `basic_memcpy()` 相同的正向逐对拷贝（源在目标之后，每个字节总是在
 *          被覆写之前读出）；否则把两个游标都推到 `count` 处，从后往前按
 *          每轮 2 字节回填，奇数长度时先单独搬最后 1 个字节。
 * @param[out] dest  目标缓冲区起始地址
 * @param[in]  src   源缓冲区起始地址，可与 `dest` 重叠
 * @param[in]  count 拷贝的字节数
 * @return 原样返回 `dest`
 * @note 反向分支里的 `dst8 += count` / `src8 += count` 在 `count` 为 0 时同样
 *       安全（不进入拷贝），但整个函数既不校验空指针也不比较两区段的实际容量。
 *       属代码现状，本批仅登记不改。
 */
void *basic_memmove(void *dest, const void *src, uint32_t count)
{
    uint8_t       *dst8 = (uint8_t *)dest;
    const uint8_t *src8 = (uint8_t *)src;

    if (dest == src) {
        return dest;
    }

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

/**
 * @brief 用单字节值填充一段内存
 *
 * @details 取 `c` 的低 8 位作为填充值；奇数长度时先写第 1 个字节，其余按
 *          每轮写 2 个字节，共写 `count` 个字节。
 * @param[out] dest  待填充的缓冲区起始地址
 * @param[in]  c     填充值，只有低 8 位有效（高 24 位被丢弃）
 * @param[in]  count 填充的字节数
 * @return 原样返回 `dest`
 */
void *basic_memset(void *dest, int c, uint32_t count)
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

/**
 * @brief 比较两段内存的前 `count` 个字节
 *
 * @details `count` 为 0 时直接返回 0；否则自前向后逐字节比较，遇到第一对
 *          不相等的字节就把它们的 `unsigned char` 值之差作为结果返回，
 *          全部相等则返回 0。
 * @param[in] s1    左操作数缓冲区
 * @param[in] s2    右操作数缓冲区
 * @param[in] count 参与比较的字节数
 * @return 0 表示前 `count` 字节完全相同；正数表示 `s1` 首个差异字节大于
 *         `s2` 的对应字节；负数表示相反
 * @note 形参声明为 `const void *`，函数体内却用 `(uint8_t *)` 去掉 const
 *       限定，属于不必要的 const 丢弃；两个缓冲区都必须至少可读 `count`
 *       字节，本函数不做任何校验。属代码现状，本批仅登记不改。
 */
int basic_memcmp(const void *s1, const void *s2, uint32_t count)
{
    uint8_t *p1 = (uint8_t *)s1;
    uint8_t *p2 = (uint8_t *)s2;

    if (count != 0) {
        do {
            if (*p1++ != *p2++) {
                return (*--p1 - *--p2);
            }
        } while (--count != 0);
    }

    return (0);
}

/**
 * @brief 在指定字节数内查找某个字符
 *
 * @details 从 `p` 起最多检查 `count` 个字节（不要求区间以 NUL 结尾），
 *          返回第一个与 `ch` 相等的位置。
 * @param[in] p     待搜索的缓冲区
 * @param[in] ch    待查找的字符值
 * @param[in] count 检查的字节数，类型为 `int`
 * @return 命中时返回指向该字节的指针；未命中（含 `count` 不大于 0）返回 `NULL`
 * @note 比较是把 `char` 直接提升为 `int` 后与 `ch` 相等判断，而 `char`
 *       的符号性由平台决定：在 `char` 为有符号的平台上查找取值大于 127 的
 *       字节（例如 `ch` 传 200）永远无法命中，标准 C 语义要求先把 `ch`
 *       截断为 `unsigned char`。属代码现状，本批仅登记不改。
 */
char *basic_memchr(const char *p, int ch, int count)
{
    int i;

    for (i = 0; i < count; i++) {
        if ((*p) == ch) {
            return ((char *)p);
        }

        p++;
    }

    return ((char *)NULL);
}

/**
 * @brief 在 NUL 结尾字符串中查找字符
 *
 * @details 用 `do { } while ((*p++) != '\0')` 从首字符逐字节比较，因此
 *          终止符本身也会被检查一次：`ch` 传 NUL 终止符 时返回指向结尾 NUL 的指针。
 * @param[in] p  待搜索的字符串，须以 NUL 结尾
 * @param[in] ch 待查找的字符值
 * @return 命中时返回该位置（去掉 const 后的 `char *`）；未命中返回 `NULL`
 */
char *basic_strchr(const char *p, int ch)
{
    do {
        if ((*p) == ch) {
            return ((char *)p);
        }
    } while ((*p++) != '\0');

    return ((char *)NULL);
}

/**
 * @brief 求 NUL 结尾字符串的长度
 *
 * @details 从下标 0 起逐个检查字节，遇到第一个 0 字节停止，返回其下标，
 *          即不含终止符的字节数。
 * @param[in] s 待求长度的字符串，须以 NUL 结尾
 * @return 字符串的字节长度（不含结尾 NUL）
 */
size_t basic_strlen(const char *s)
{
    size_t ret = 0;

    while (s[ret]) {
        ret++;
    }

    return ret;
}

/**
 * @brief 拷贝一个 NUL 结尾字符串
 *
 * @details 自前向后复制字符直到 `src` 的 NUL，再在 `dest` 的相同位置补写
 *          一个 NUL，共写 `strlen(src) + 1` 个字节。
 * @param[out] dest 目标缓冲区，容量必须不小于 `strlen(src) + 1`
 * @param[in]  src  源字符串，只读
 * @return 原样返回 `dest`
 * @note 不检查目标容量，也不处理区间重叠。属代码现状，本批仅登记不改。
 */
char *basic_strcpy(char *dest, const char *src)
{
    uint32_t i;

    for (i = 0; src[i] != '\0'; ++i) {
        dest[i] = src[i];
    }

    dest[i] = '\0';
    return dest;
}

/**
 * @brief 把一个字符串追加到另一个字符串尾部
 *
 * @details 先用 `basic_strlen()` 求出 `dest` 的现有长度，再从该位置调用
 *          `basic_strcpy()` 写入 `src`（含 NUL），因此每次调用都会完整重扫
 *          一遍 `dest`。
 * @param[in,out] dest 以 NUL 结尾的目标缓冲区，容量须至少为
 *                     `strlen(dest) + strlen(src) + 1` 字节
 * @param[in]     src  待追加的源字符串，只读
 * @return 原样返回 `dest`
 * @note 追加过程没有任何长度上限，反复追加（例如 `basic_main.c` 里的
 *       `linux_cmdline[]`）会静默越界写。属代码现状，本批仅登记不改。
 */
char *basic_strcat(char *dest, const char *src)
{
    basic_strcpy(&dest[basic_strlen(dest)], src);

    return dest;
}

/**
 * @brief 按字典序比较两个 NUL 结尾字符串
 *
 * @details 只要当前字节相等就同时右移；一旦不等（或两者同为 NUL 而退出
 *          循环）就把两个字节按 `unsigned char` 相减返回。
 * @param[in] a 参与比较的左操作数，须以 NUL 结尾
 * @param[in] b 参与比较的右操作数，须以 NUL 结尾
 * @return 0 表示两串相等；负数表示 `a` 排在 `b` 之前；正数表示 `a` 排在
 *         `b` 之后（取值为首个差异字节的 `unsigned char` 之差）
 * @note 循环体里的 `if (*a == '\0' || *b == '\0')` 在进入时已保证 `*a == *b`，
 *       故两个子条件等价、该分支恒返回 0，属于冗余判断。
 *       属代码现状，本批仅登记不改。
 */
int basic_strcmp(const char *a, const char *b)
{
    while (*a == *b) {
        if (*a == '\0' || *b == '\0') {
            return (unsigned char)*a - (unsigned char)*b;
        }

        ++a;
        ++b;
    }

    return (unsigned char)*a - (unsigned char)*b;
}

/**
 * @brief 把十进制字符串解析为 `int`
 *
 * @details 可选的前导 `-` 记录符号并把下标推到 1，其后每个字符都执行
 *          `val = 10 * val + (src[pos] - '0')`，直到遇到 NUL；带符号位时
 *          结果取负返回。
 * @param[in] src 待解析的字符串，只读；本函数按非 const 形参接收但不写入
 * @return 解析出的整数值
 * @note 完全不校验字符：任何非数字字符都会被当作数字参与运算（例如
 *       固件命令行里把 `0x10` 交给本函数会得到 7210），也不检测溢出，
 *       无法表达"解析失败"。属代码现状，本批仅登记不改。
 */
int basic_str2int(char *src)
{
    int val = 0, pos = 0, minus = 0;

    if (src[pos] == '-') {
        minus = 1;
        pos++;
    }

    while (src[pos]) {
        val = 10 * val + (src[pos] - '0');
        pos++;
    }

    return (minus) ? -val : val;
}

/**
 * @brief 把 `int` 写成十进制字符串
 *
 * @details 先用除 10 循环统计十进制位数（负数再加 1 位符号位），随后从
 *          `dst + count - 1` 起自后向前填入各位数字，必要时在 `dst[0]` 写
 *          负号，最后在 `dst[count]` 补 NUL；`src` 为 0 时不进入计数循环，
 *          走末尾的特判直接输出单个 `0`。
 * @param[out] dst 输出缓冲区，容量须至少 12 字节（11 位数字加 NUL）
 * @param[in]  src 待转换的十进制整数
 *
 * @note `val = (src < 0) ? -src : src` 对 `INT_MIN` 求负会溢出，取余结果为负，
 *       于是以负下标读静态字符表 `intchars[]`（读到相邻内存），输出乱码数字；
 *       函数也不校验 `dst` 的容量。属代码现状，本批仅登记不改。
 */
void basic_int2str(char *dst, int src)
{
    int               val, count = 0, pos = 0;
    static const char intchars[] = "0123456789";   /**< 十进制字符表，下标即数值 */

    val                          = src;

    while (val) {
        count++;
        val = val / 10;
    }

    if (src < 0) {
        count++;
    }

    val = (src < 0) ? -src : src;

    while (val) {
        dst[count - pos - 1] = intchars[val % 10];
        pos++;
        val = val / 10;
    }

    if (src < 0) {
        dst[0] = '-';
    }

    if (count == 0) {
        dst[count] = '0';
        count++;
    }

    dst[count] = '\0';
}

/**
 * @brief 把 `uint64_t` 写成十进制字符串
 *
 * @details 与 `basic_int2str()` 同构：先用 `do_udiv64()` 反复除 10 统计位数，
 *          再自后向前把每轮余数（0..9）作为字符填入 `dst`，最后补 NUL；
 *          `src` 为 0 时走末尾特判输出单个 `0`。
 * @param[out] dst 输出缓冲区，容量须至少 21 字节（20 位数字加 NUL）
 * @param[in]  src 待转换的 64 位无符号整数
 *
 * @note 形参是无符号类型，因此两处 `if (src < 0)`（以及 `(src < 0) ? -src : src`）
 *       恒为假，是永不到达的死分支，本函数不可能输出负号；第一个计数循环里
 *       对 `remainder` 的赋值也从未被读取。属代码现状，本批仅登记不改。
 */
void basic_ulonglong2str(char *dst, uint64_t src)
{
    uint64_t          r;
    uint64_t          val, remainder;
    int               count = 0, pos = 0;
    static const char intchars[] = "0123456789";   /**< 十进制字符表，下标即数值 */

    val                          = src;

    while (val) {
        count++;
        val       = do_udiv64(val, 10, &r);
        remainder = r;
    }

    if (src < 0) {
        count++;
    }

    val = (src < 0) ? -src : src;

    while (val) {
        val                  = do_udiv64(val, 10, &r);
        remainder            = r;
        dst[count - pos - 1] = intchars[remainder];
        pos++;
    }

    if (src < 0) {
        dst[0] = '-';
    }

    if (count == 0) {
        dst[count] = '0';
        count++;
    }

    dst[count] = '\0';
}

/**
 * @brief 把十六进制字符串解析为 `uint32_t`
 *
 * @details 若前两字符是 `0x` 则从下标 2 开始，否则从 0 开始；逐个字符累乘
 *          16 并加上其数值（接受 `0-9`、`A-F`、`a-f`），其余字符被静默跳过
 *          但仍会前进下标，直到遇到 NUL。
 * @param[in] src 待解析的字符串，只读；本函数按非 const 形参接收但不写入
 * @return 解析出的 32 位无符号值，位数超过 8 个十六进制位时按模 2^32 截断
 * @note 不校验长度也不报告失败：非法字符等价于被忽略（`"1z2"` 得到 0x12），
 *       空串或只有 `0x` 时得到 0，调用方无法区分 0 与解析错误。
 *       属代码现状，本批仅登记不改。
 */
uint32_t basic_hexstr2uint(char *src)
{
    uint32_t val = 0x0;
    int      pos = 0;

    if ((src[0] == '0') && (src[1] == 'x')) {
        pos = 2;
    }

    while (src[pos]) {
        if (('0' <= src[pos]) && (src[pos] <= '9')) {
            val = val * 16 + (src[pos] - '0');
        } else if (('A' <= src[pos]) && (src[pos] <= 'F')) {
            val = val * 16 + (src[pos] - 'A' + 10);
        } else if (('a' <= src[pos]) && (src[pos] <= 'f')) {
            val = val * 16 + (src[pos] - 'a' + 10);
        }

        pos++;
    }

    return val;
}

/**
 * @brief 把十六进制字符串解析为 `uint64_t`
 *
 * @details 规则与 `basic_hexstr2uint()` 完全相同，只是累加在 64 位量上：
 *          可选 `0x` 前缀，逐字符 `val = val * 16 + 数字值`，非十六进制字符
 *          被跳过，直到 NUL。
 * @param[in] src 待解析的字符串，只读；本函数按非 const 形参接收但不写入
 * @return 解析出的 64 位无符号值，超过 16 个十六进制位时按模 2 的 64 次方截断
 * @note 同样没有长度上限与失败返回，因此固件命令行里的地址参数（例如
 *       `copy`/`go`/`hexdump` 传入的串）解析不出错误，只会得到一个被截断的
 *       地址。属代码现状，本批仅登记不改。
 */
uint64_t basic_hexstr2ulonglong(char *src)
{
    uint64_t val = 0x0;
    int      pos = 0;

    if ((src[0] == '0') && (src[1] == 'x')) {
        pos = 2;
    }

    while (src[pos]) {
        if (('0' <= src[pos]) && (src[pos] <= '9')) {
            val = val * 16 + (src[pos] - '0');
        } else if (('A' <= src[pos]) && (src[pos] <= 'F')) {
            val = val * 16 + (src[pos] - 'A' + 10);
        } else if (('a' <= src[pos]) && (src[pos] <= 'f')) {
            val = val * 16 + (src[pos] - 'a' + 10);
        }

        pos++;
    }

    return val;
}

/**
 * @brief 把 `uint32_t` 写成大写十六进制字符串
 *
 * @details 从最高半字节（bit31..28）开始扫描 8 个半字节，在还没有写出任何
 *          字符时跳过值为 0 的半字节（即不输出前导零），之后把每个半字节
 *          按 `hexchars[]` 表映射成大写字符；全程一个字符都没写出（`src` 为 0）
 *          时输出单个 `0`，最后补 NUL。
 * @param[out] dst 输出缓冲区，容量须至少 9 字节（8 个字符加 NUL）
 * @param[in]  src 待转换的 32 位无符号值
 *
 * @note 结果不带 `0x` 前缀也不补齐到固定宽度，打印地址一类需要等宽输出的
 *       场合必须由调用方自行补零（见 `basic_cmd_hexdump()`）。
 *       属代码现状，本批仅登记不改。
 */
void basic_uint2hexstr(char *dst, uint32_t src)
{
    int               ite, pos = 0;
    static const char hexchars[] = "0123456789ABCDEF"; /**< 大写十六进制字符表，下标即数值 */

    for (ite = 0; ite < 8; ite++) {
        if ((pos == 0) && !((src >> (4 * (8 - ite - 1))) & 0xF)) {
            continue;
        }

        dst[pos] = hexchars[(src >> (4 * (8 - ite - 1))) & 0xF];
        pos++;
    }

    if (pos == 0) {
        dst[pos] = '0';
        pos++;
    }

    dst[pos] = '\0';
}

/**
 * @brief 把 `uint64_t` 写成大写十六进制字符串
 *
 * @details 与 `basic_uint2hexstr()` 同构，只是扫描 16 个半字节（从 bit63..60
 *          开始），同样省略前导零、`src` 为 0 时输出单个 `0`，最后补 NUL。
 * @param[out] dst 输出缓冲区，容量须至少 17 字节（16 个字符加 NUL）
 * @param[in]  src 待转换的 64 位无符号值
 */
void basic_ulonglong2hexstr(char *dst, uint64_t src)
{
    int               ite, pos = 0;
    static const char hexchars[] = "0123456789ABCDEF"; /**< 大写十六进制字符表，下标即数值 */

    for (ite = 0; ite < 16; ite++) {
        if ((pos == 0) && !((src >> (4 * (16 - ite - 1))) & 0xF)) {
            continue;
        }

        dst[pos] = hexchars[(src >> (4 * (16 - ite - 1))) & 0xF];
        pos++;
    }

    if (pos == 0) {
        dst[pos] = '0';
        pos++;
    }

    dst[pos] = '\0';
}

/**
 * @brief 在字符串中从后向前查找字符
 *
 * @details 先用 `basic_strlen()` 取长度，再从下标 `len - 1` 起递减比较，
 *          第一次命中就把该地址（去掉 const）返回并结束。
 * @param[in] src 待搜索的字符串，须以 NUL 结尾
 * @param[in] c   待查找的字符值
 * @return 最后一次出现的位置；未找到（或候选只在首字符）时返回 `NULL`
 * @note 循环条件 `while ((--len) != 0)` 使下标 0 永远不被比较，所以只在字符串
 *       开头出现的字符查不出来（例如 `basic_cmd_fdt_override_u32()` 解析
 *       路径时，属性名位于第 0 位的形如 "/" 的串会直接返回 `NULL`）；
 *       空串时 `len` 由 0 减成 `SIZE_MAX`，随即以 `src[-1]` 起始大范围越界读，
 *       直到偶然命中 `c` 或下标绕回 0 才停止。属代码现状，本批仅登记不改。
 */
char *basic_strrchr(const char *src, int c)
{
    size_t len;
    char  *ptr = NULL;

    len        = basic_strlen(src);

    while ((--len) != 0) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (src[len] == c) {
            ptr = (char *)(&(src[len]));
            break;
        }
    }

    return ptr;
}
