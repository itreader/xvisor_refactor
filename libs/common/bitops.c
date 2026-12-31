/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file bitops.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用位操作实现
 *
 * The source has been largely adapted from:
 * linux-xxx/lib/find_next_bit.c
 * linux-xxx/lib/find_last_bit.c
 *
 * The original code is licensed under the GPL.
 */

#include <libs/bitops.h>

#ifdef CONFIG_SMP
arch_spinlock_t __atomic_hash[ATOMIC_HASH_SIZE] = {
    ARCH_SPIN_LOCK_INITIALIZER,
    ARCH_SPIN_LOCK_INITIALIZER,
    ARCH_SPIN_LOCK_INITIALIZER,
    ARCH_SPIN_LOCK_INITIALIZER,
};
#endif

#define BITOP_WORD(nr) ((nr) / BITS_PER_LONG)

/**
 * @brief 在内存位图中查找从 offset 起第一个置位的位
 *
 * @details 先把 offset 向下对齐到 BITS_PER_LONG 边界并跳过对齐部分,
 *          再逐字扫描, 找到非零字后用 __ffs() 定位字内位序;
 *          末尾不足一整字的位通过掩码屏蔽。
 *
 * @param[in] addr 位图起始地址, 按 uint64_t 字访问
 * @param[in] size 位图的总位数
 * @param[in] offset 搜索起始位下标
 *
 * @return 找到时返回置位位的下标; 没有置位位或 offset >= size 时返回 size
 *
 * @note 位图需按 uint64_t 对齐且末尾整字可读。此外字内位宽取自
 *       BITS_PER_LONG 而指针按 uint64_t 递增, 在 BITS_PER_LONG 为 32 的
 *       架构上字偏移会多算一倍。属代码现状，本批仅登记不改。
 */
uint64_t find_next_bit(const uint64_t *addr, uint64_t size, uint64_t offset)
{
    const uint64_t *p      = addr + BITOP_WORD(offset);
    uint64_t        result = offset & ~(BITS_PER_LONG - 1);
    uint64_t        tmp;

    if (offset >= size) {
        return size;
    }

    size -= result;
    offset %= BITS_PER_LONG;

    if (offset) {
        tmp = *(p++);
        tmp &= (~0UL << offset);

        if (size < BITS_PER_LONG) {
            goto found_first;
        }

        if (tmp) {
            goto found_middle;
        }

        size -= BITS_PER_LONG;
        result += BITS_PER_LONG;
    }

    while (size & ~(BITS_PER_LONG - 1)) {
        if ((tmp = *(p++))) {
            goto found_middle;
        }

        result += BITS_PER_LONG;
        size -= BITS_PER_LONG;
    }

    if (!size) {
        return result;
    }

    tmp = *p;

found_first:
    tmp &= (~0UL >> (BITS_PER_LONG - size));

    if (tmp == 0UL) {         /* Are any bits set? */
        return result + size; /* Nope. */
    }

found_middle:
    return result + __ffs(tmp);
}

/**
 * @brief 在内存位图中查找从 offset 起第一个清零的位
 *
 * @details 与 find_next_bit() 结构相同, 但把对齐部分之前的位按已清零
 *          处理 (置 1), 逐字扫描时以字取反后是否非零判断有无零位,
 *          最后用 ffz() 定位字内第一个零位。
 *
 * @param[in] addr 位图起始地址, 按 uint64_t 字访问
 * @param[in] size 位图的总位数
 * @param[in] offset 搜索起始位下标
 *
 * @return 找到时返回清零位的下标; 没有清零位或 offset >= size 时返回 size
 *
 * @note 位图需按 uint64_t 对齐且末尾整字可读, 并同样受 BITS_PER_LONG
 *       与 uint64_t 字宽不一致的影响。
 */
uint64_t find_next_zero_bit(const uint64_t *addr, uint64_t size, uint64_t offset)
{
    const uint64_t *p      = addr + BITOP_WORD(offset);
    uint64_t        result = offset & ~(BITS_PER_LONG - 1);
    uint64_t        tmp;

    if (offset >= size) {
        return size;
    }

    size -= result;
    offset %= BITS_PER_LONG;

    if (offset) {
        tmp = *(p++);
        tmp |= ~0UL >> (BITS_PER_LONG - offset);

        if (size < BITS_PER_LONG) {
            goto found_first;
        }

        if (~tmp) {
            goto found_middle;
        }

        size -= BITS_PER_LONG;
        result += BITS_PER_LONG;
    }

    while (size & ~(BITS_PER_LONG - 1)) {
        if (~(tmp = *(p++))) {
            goto found_middle;
        }

        result += BITS_PER_LONG;
        size -= BITS_PER_LONG;
    }

    if (!size) {
        return result;
    }

    tmp = *p;

found_first:
    tmp |= ~0UL << size;

    if (tmp == ~0UL) {        /* Are any bits zero? */
        return result + size; /* Nope. */
    }

found_middle:
    return result + ffz(tmp);
}

/**
 * @brief 在内存位图中查找第一个置位的位
 *
 * @details 从起始地址逐字扫描, 命中非零字后用 __ffs() 定位;
 *          末尾不完整的字先屏蔽无效高位再判断。
 *
 * @param[in] addr 位图起始地址, 按 uint64_t 字访问
 * @param[in] size 位图的总位数
 *
 * @return 第一个置位位的下标; 全部为 0 时返回 size
 *
 * @note 位图需按 uint64_t 对齐且末尾整字可读。
 */
uint64_t find_first_bit(const uint64_t *addr, uint64_t size)
{
    const uint64_t *p      = addr;
    uint64_t        result = 0;
    uint64_t        tmp;

    while (size & ~(BITS_PER_LONG - 1)) {
        if ((tmp = *(p++))) {
            goto found;
        }

        result += BITS_PER_LONG;
        size -= BITS_PER_LONG;
    }

    if (!size) {
        return result;
    }

    tmp = (*p) & (~0UL >> (BITS_PER_LONG - size));

    if (tmp == 0UL) {         /* Are any bits set? */
        return result + size; /* Nope. */
    }

found:
    return result + __ffs(tmp);
}

/**
 * @brief 在内存位图中查找第一个清零的位
 *
 * @details 从起始地址逐字取反扫描, 命中后用 ffz() 定位字内零位;
 *          末尾不完整的字先把无效高位按已置位处理再判断。
 *
 * @param[in] addr 位图起始地址, 按 uint64_t 字访问
 * @param[in] size 位图的总位数
 *
 * @return 第一个清零位的下标; 全部为 1 时返回 size
 *
 * @note 位图需按 uint64_t 对齐且末尾整字可读。
 */
uint64_t find_first_zero_bit(const uint64_t *addr, uint64_t size)
{
    const uint64_t *p      = addr;
    uint64_t        result = 0;
    uint64_t        tmp;

    while (size & ~(BITS_PER_LONG - 1)) {
        if (~(tmp = *(p++))) {
            goto found;
        }

        result += BITS_PER_LONG;
        size -= BITS_PER_LONG;
    }

    if (!size) {
        return result;
    }

    tmp = (*p) | (~0UL << size);

    if (tmp == ~0UL) {        /* Are any bits zero? */
        return result + size; /* Nope. */
    }

found:
    return result + ffz(tmp);
}

/**
 * @brief 在内存位图中查找最后一个置位的位
 *
 * @details 若 size 不是字宽整数倍, 先检查末字中有效位部分;
 *          随后从后向前逐字扫描, 命中后用 __fls() 定位字内最高置位位。
 *
 * @param[in] addr 位图起始地址, 按 uint64_t 字访问
 * @param[in] size 位图的总位数
 *
 * @return 最后一个置位位的下标; 全部为 0 时返回 size
 *
 * @note 位图需按 uint64_t 对齐且末尾整字可读。
 */

uint64_t find_last_bit(const uint64_t *addr, uint64_t size)
{
    uint64_t words;
    uint64_t tmp;

    /* Start at final word. */
    words = size / BITS_PER_LONG;

    /* Partial final word? */
    if (size & (BITS_PER_LONG - 1)) {
        tmp = (addr[words] & (~0UL >> (BITS_PER_LONG - (size & (BITS_PER_LONG - 1)))));

        if (tmp) {
            goto found;
        }
    }

    while (words) {
        tmp = addr[--words];

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (tmp) {
        found:
            return words * BITS_PER_LONG + __fls(tmp);
        }
    }

    /* Not found */
    return size;
}
