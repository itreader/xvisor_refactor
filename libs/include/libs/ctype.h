/**
 * Copyright (c) 2014 Pranavkumar Sawargaonakar.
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
 * @file ctype.h
 * @author Pranavkumar Sawargaonkar (pranav.sawargaonkar@gmail.com)
 * @brief ASCII 字符分类与大小写转换例程
 *
 * The header has been largely adapted from:
 * linux-xxx/include/linux/ctype.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef _CTYPE_H
#define _CTYPE_H

/*
 * NOTE! This ctype does not handle EOF like the standard C
 * library is required to.
 */

#define _U  0x01 /* upper */
#define _L  0x02 /* lower */
#define _D  0x04 /* digit */
#define _C  0x08 /* cntrl */
#define _P  0x10 /* punct */
#define _S  0x20 /* white space (space/lf/tab) */
#define _X  0x40 /* hex digit */
#define _SP 0x80 /* hard space (0x20) */

extern const unsigned char _ctype[];

#define __ismask(x) (_ctype[(int)(unsigned char)(x)])

#define isalnum(c)  ((__ismask(c) & (_U | _L | _D)) != 0)
#define isalpha(c)  ((__ismask(c) & (_U | _L)) != 0)
#define iscntrl(c)  ((__ismask(c) & (_C)) != 0)
#define isdigit(c)  ((__ismask(c) & (_D)) != 0)
#define isgraph(c)  ((__ismask(c) & (_P | _U | _L | _D)) != 0)
#define islower(c)  ((__ismask(c) & (_L)) != 0)
#define isprint(c)  ((__ismask(c) & (_P | _U | _L | _D | _SP)) != 0)
#define ispunct(c)  ((__ismask(c) & (_P)) != 0)
/* Note: isspace() must return false for %NUL-terminator */
#define isspace(c)  ((__ismask(c) & (_S)) != 0)
#define isupper(c)  ((__ismask(c) & (_U)) != 0)
#define isxdigit(c) ((__ismask(c) & (_D | _X)) != 0)

#define isascii(c)  (((unsigned char)(c)) <= 0x7f)
#define toascii(c)  (((unsigned char)(c)) & 0x7f)

/**
 * @brief 把大写 ASCII 字母转换为小写
 *
 * @param[in] c 待转换的字符
 *
 * @return 小写字符；非大写字母原样返回
 */

static inline unsigned char __tolower(unsigned char c)
{
    if (isupper(c)) {
        c -= 'A' - 'a';
    }

    return c;
}

/**
 * @brief 把小写 ASCII 字母转换为大写
 *
 * @param[in] c 待转换的字符
 *
 * @return 大写字符；非小写字母原样返回
 */

static inline unsigned char __toupper(unsigned char c)
{
    if (islower(c)) {
        c -= 'a' - 'A';
    }

    return c;
}

#define tolower(c) __tolower(c)
#define toupper(c) __toupper(c)

/**
 * @brief 快速求小写形式（仅供内部使用）
 *
 * @param[in] c 待转换的字符
 *
 * @return 与 0x20 按位或后的字符
 *
 * @note 该实现只置位 0x20，不做字符分类判断，非字母输入会得到无意义
 *       结果，因此不要在通用代码中使用。属代码现状，本批仅登记不改。
 */
static inline char _tolower(const char c)
{
    return c | 0x20;
}

/**
 * @brief 判断字符是否为八进制数字
 *
 * @param[in] c 待判断的字符
 *
 * @return 非 0 表示是 '0'~'7'，0 表示不是
 */
static inline int isodigit(const char c)
{
    return c >= '0' && c <= '7';
}

#endif
