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
 * @file bitops.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 通用位操作接口
 *
 * The header has been largely adapted from:
 * linux-xxx/include/linux/bitops.h
 * linux-xxx/include/asm-generic/bitops.h
 * linux-xxx/include/asm-generic/bitops/atomic.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __BITOPS_H__
#define __BITOPS_H__

#include <arch_cpu_irq.h>
#include <vmm_compiler.h>
#include <vmm_types.h>

#define BITS_PER_BYTE        8
#define BITS_PER_LONG        (ARCH_BITS_PER_LONG)
#define BITS_TO_LONGS(nbits) (((nbits) + BITS_PER_LONG - 1) / BITS_PER_LONG)

#define BIT(nr)              (1UL << (nr))
#define BIT_MASK(nr)         (1UL << ((nr) % BITS_PER_LONG))
#define BIT_WORD(bit)        ((bit) / BITS_PER_LONG)
#define BIT_WORD_OFFSET(bit) ((bit) & (BITS_PER_LONG - 1))

#define BITS_PER_LONG_LONG   (ARCH_BITS_PER_LONG_LONG)

#define BIT_ULL(nr)          (1ULL << (nr))
#define BIT_ULL_MASK(nr)     (1ULL << ((nr) % BITS_PER_LONG_LONG))
#define BIT_ULL_WORD(nr)     ((nr) / BITS_PER_LONG_LONG)

/*
 * Create a contiguous bitmask starting at bit position @l and ending at
 * position @h. For example
 * GENMASK_ULL(39, 21) gives us the 64bit vector 0x000000ffffe00000.
 */
#define GENMASK(h, l)        (((~0UL) - (1UL << (l)) + 1) & (~0UL >> (BITS_PER_LONG - 1 - (h))))

#define GENMASK_ULL(h, l)    (((~0ULL) - (1ULL << (l)) + 1) & (~0ULL >> (BITS_PER_LONG_LONG - 1 - (h))))

/**
 * @brief 查找最低位的置位比特
 *
 * @param[in] x 待搜索的字
 *
 * @return 最低置位比特的位置（从 1 开始计数）；x 为 0 时返回 0
 *
 * @details 与 libc/编译器内建 ffs 的语义一致，采用 1 基下标。
 */
static inline int ffs(int x)
{
    int r = 1;

    if (!x) {
        return 0;
    }

    if (!(x & 0xffff)) {
        x >>= 16;
        r += 16;
    }

    if (!(x & 0xff)) {
        x >>= 8;
        r += 8;
    }

    if (!(x & 0xf)) {
        x >>= 4;
        r += 4;
    }

    if (!(x & 3)) {
        x >>= 2;
        r += 2;
    }

    if (!(x & 1)) {
        x >>= 1;
        r += 1;
    }

    return r;
}

/**
 * @brief 查找最低位的置位比特（0 基下标）
 *
 * @param[in] word 待搜索的字
 *
 * @return 最低置位比特的位置（从 0 开始计数）
 *
 * @note word 为 0 时结果未定义，调用前需自行判零。
 *       在 32 位体系结构上只处理低 32 位，高 32 位非零时结果错误。
 *       属代码现状，本批仅登记不改。
 */
static inline __always_inline int __ffs(uint64_t word)
{
    int num = 0;

#if BITS_PER_LONG == 64

    if ((word & 0xffffffff) == 0) {
        num += 32;
        word >>= 32;
    }

#endif

    if ((word & 0xffff) == 0) {
        num += 16;
        word >>= 16;
    }

    if ((word & 0xff) == 0) {
        num += 8;
        word >>= 8;
    }

    if ((word & 0xf) == 0) {
        num += 4;
        word >>= 4;
    }

    if ((word & 0x3) == 0) {
        num += 2;
        word >>= 2;
    }

    if ((word & 0x1) == 0) {
        num += 1;
    }

    return num;
}

/*
 * ffz - find first zero in word.
 * @word: The word to search
 *
 * Undefined if no zero exists, so code should check against ~0UL first.
 */
#define ffz(x) __ffs(~(x))

/**
 * @brief 查找最高位的置位比特
 *
 * @param[in] x 待搜索的 32 位字
 *
 * @return 最高置位比特的位置（从 1 开始计数）；x 为 0 时返回 0
 *
 * @details 例如 fls(1) = 1，fls(0x80000000) = 32。
 */

static inline __always_inline int fls(int x)
{
    int r = 32;

    if (!x) {
        return 0;
    }

    if (!(x & 0xffff0000u)) {
        x <<= 16;
        r -= 16;
    }

    if (!(x & 0xff000000u)) {
        x <<= 8;
        r -= 8;
    }

    if (!(x & 0xf0000000u)) {
        x <<= 4;
        r -= 4;
    }

    if (!(x & 0xc0000000u)) {
        x <<= 2;
        r -= 2;
    }

    if (!(x & 0x80000000u)) {
        x <<= 1;
        r -= 1;
    }

    return r;
}

/**
 * @brief 查找最高位的置位比特（0 基下标）
 *
 * @param[in] word 待搜索的字
 *
 * @return 最高置位比特的位置（从 0 开始计数）
 *
 * @note word 为 0 时结果未定义，调用前需自行判零。
 *       在 32 位体系结构上只处理低 32 位。属代码现状，本批仅登记不改。
 */
static inline __always_inline uint64_t __fls(uint64_t word)
{
    int num = BITS_PER_LONG - 1;

#if BITS_PER_LONG == 64

    if (!(word & (~0ul << 32))) {
        num -= 32;
        word <<= 32;
    }

#endif

    if (!(word & (~0ul << (BITS_PER_LONG - 16)))) {
        num -= 16;
        word <<= 16;
    }

    if (!(word & (~0ul << (BITS_PER_LONG - 8)))) {
        num -= 8;
        word <<= 8;
    }

    if (!(word & (~0ul << (BITS_PER_LONG - 4)))) {
        num -= 4;
        word <<= 4;
    }

    if (!(word & (~0ul << (BITS_PER_LONG - 2)))) {
        num -= 2;
        word <<= 2;
    }

    if (!(word & (~0ul << (BITS_PER_LONG - 1)))) {
        num -= 1;
    }

    return num;
}

/**
 * fls64 - find last set bit in a 64-bit word
 * @x: the word to search
 *
 * This is defined in a similar way as the libc and compiler builtin
 * ffsll, but returns the position of the most significant set bit.
 *
 * fls64(value) returns 0 if value is 0 or the position of the last
 * set bit if value is nonzero. The last (most significant) bit is
 * at position 64.
 */
#if BITS_PER_LONG == 32
/**
 * @brief 查找 64 位字最高位的置位比特
 *
 * @param[in] x 待搜索的 64 位字
 *
 * @return 最高置位比特的位置（从 1 开始计数）；x 为 0 时返回 0
 *
 * @details 32 位体系结构的实现：高 32 位非零时对高半部取 fls 再加 32，
 *          否则直接对低半部取 fls。最高位的位置最大为 64。
 */
static inline __always_inline int fls64(uint64_t x)
{
    uint32_t h = x >> 32;

    if (h) {
        return fls(h) + 32;
    }

    return fls(x);
}
#elif BITS_PER_LONG == 64
/**
 * @brief 查找 64 位字最高位的置位比特
 *
 * @param[in] x 待搜索的 64 位字
 *
 * @return 最高置位比特的位置（从 1 开始计数）；x 为 0 时返回 0
 *
 * @details 64 位体系结构的实现：先单独判零，再返回 __fls(x) + 1，最高位
 *          的位置最大为 64。
 */
static inline __always_inline int fls64(uint64_t x)
{
    if (x == 0) {
        return 0;
    }

    return __fls(x) + 1;
}
#else
#error BITS_PER_LONG not 32 or 64
#endif

/**
 * @brief 按指定符号位把 32 位值做符号扩展
 *
 * @param[in] value 待扩展的值
 * @param[in] index 符号位下标，取值 0 <= index < 32
 *
 * @return 符号扩展后的 32 位有符号值
 *
 * @details 先左移 31 - index 位把符号位顶到最高位，再算术右移回来。
 *
 * @note index >= 32 时移位量为负，属未定义行为。属代码现状，本批仅登记不改。
 */
static inline int32_t sign_extend32(uint32_t value, int index)
{
    uint8_t shift = 31 - index;
    return (int32_t)(value << shift) >> shift;
}

/**
 * @brief 对 long 宽度取最高置位比特位置
 *
 * @param[in] l 待搜索的值
 *
 * @return 与 fls64 相同，为 1 基下标；l 为 0 时返回 0
 *
 * @note 形参类型是 uint64_t，sizeof(l) 恒为 8，32 位分支永远不会执行，
 *       实际总是调用 fls64。属代码现状，本批仅登记不改。
 */

static inline unsigned fls_long(uint64_t l)
{
    if (sizeof(l) == 4) {
        return fls(l);
    }

    return fls64(l);
}

/**
 * @brief 求能把 count 向上取整到 2 的幂的阶数
 *
 * @param[in] count 元素个数
 *
 * @return 所需阶数；count 为 0 时返回 -1
 *
 * @details 先减一再取 fls，使 count 本身为 2 的幂时返回对应指数。
 */

static inline int get_count_order(uint32_t count)
{
    if (count == 0) {
        return -1;
    }

    return fls(--count);
}

/**
 * @brief 求能把 l 向上取整到 2 的幂的阶数（64 位版本）
 *
 * @param[in] l 元素个数
 *
 * @return 所需阶数；l 为 0 时返回 -1
 */
static inline int get_count_order_long(uint64_t l)
{
    if (l == 0UL) {
        return -1;
    }

    return (int)fls_long(--l);
}

/**
 * @brief 查找 64 位字中最低位的置位比特
 *
 * @param[in] word 待搜索的 64 位字
 *
 * @return 最低置位比特的位置（从 0 开始计数）
 *
 * @details 在 32 位体系结构上，低 32 位为 0 时先对高 32 位求 __ffs 再加
 *          32；64 位体系结构上直接等价于 __ffs。
 *
 * @note word 为 0 时结果未定义。属代码现状，本批仅登记不改。
 */
static inline uint64_t __ffs64(uint64_t word)
{
#if BITS_PER_LONG == 32

    if (((uint32_t)word) == 0UL) {
        return __ffs((uint32_t)(word >> 32)) + 32;
    }

#elif BITS_PER_LONG != 64
#error BITS_PER_LONG not 32 or 64
#endif
    return __ffs((uint64_t)word);
}

#define for_each_set_bit(bit, addr, size)                                                                                                            \
    for ((bit) = find_first_bit((addr), (size)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))

/* same as for_each_set_bit() but use bit as value to start with */
#define for_each_set_bit_from(bit, addr, size)                                                                                                       \
    for ((bit) = find_next_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))

#define for_each_clear_bit(bit, addr, size)                                                                                                          \
    for ((bit) = find_first_zero_bit((addr), (size)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))

/* same as for_each_clear_bit() but use bit as value to start with */
#define for_each_clear_bit_from(bit, addr, size)                                                                                                     \
    for ((bit) = find_next_zero_bit((addr), (size), (bit)); (bit) < (size); (bit) = find_next_zero_bit((addr), (size), (bit) + 1))

/**
 * @brief 求掩码阶数
 *
 * @param[in] count 用于计算掩码的值
 *
 * @return fls(count)，即覆盖 count 所需的最少比特数
 *
 * @note count 为 0 时返回 0。属代码现状，本批仅登记不改。
 */

static __inline__ int get_bitmask_order(uint32_t count)
{
    int order;

    order = fls(count);
    return order; /* We could be slightly more clever with -1 here... */
}

/**
 * @brief 64 位值循环左移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 左移位数
 *
 * @return 循环左移后的值
 *
 * @note shift 必须位于 [1, 63]；shift 为 0 时表达式会右移 64 位，属未定义
 *       行为。rol32/rol16/rol8 及对应的 ror 系列有同样约束。属代码现状，本批仅登记不改。
 */
static inline uint64_t rol64(uint64_t word, uint32_t shift)
{
    return (word << shift) | (word >> (64 - shift));
}

/**
 * @brief 64 位值循环右移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 右移位数
 *
 * @return 循环右移后的值
 */
static inline uint64_t ror64(uint64_t word, uint32_t shift)
{
    return (word >> shift) | (word << (64 - shift));
}

/**
 * @brief 32 位值循环左移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 左移位数，需位于 [1, 31]
 *
 * @return 循环左移后的值
 */
static inline uint32_t rol32(uint32_t word, uint32_t shift)
{
    return (word << shift) | (word >> (32 - shift));
}

/**
 * @brief 32 位值循环右移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 右移位数，需位于 [1, 31]
 *
 * @return 循环右移后的值
 */
static inline uint32_t ror32(uint32_t word, uint32_t shift)
{
    return (word >> shift) | (word << (32 - shift));
}

/**
 * @brief 16 位值循环左移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 左移位数，需位于 [1, 15]
 *
 * @return 循环左移后的值
 */
static inline uint16_t rol16(uint16_t word, uint32_t shift)
{
    return (word << shift) | (word >> (16 - shift));
}

/**
 * @brief 16 位值循环右移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 右移位数，需位于 [1, 15]
 *
 * @return 循环右移后的值
 */
static inline uint16_t ror16(uint16_t word, uint32_t shift)
{
    return (word >> shift) | (word << (16 - shift));
}

/**
 * @brief 8 位值循环左移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 左移位数，需位于 [1, 7]
 *
 * @return 循环左移后的值
 */
static inline uint8_t rol8(uint8_t word, uint32_t shift)
{
    return (word << shift) | (word >> (8 - shift));
}

/**
 * @brief 8 位值循环右移
 *
 * @param[in] word  待旋转的值
 * @param[in] shift 右移位数，需位于 [1, 7]
 *
 * @return 循环右移后的值
 */
static inline uint8_t ror8(uint8_t word, uint32_t shift)
{
    return (word >> shift) | (word << (8 - shift));
}

/**
 * find_first_bit - find the first set bit in a memory region
 * @addr: The address to start the search at
 * @size: The maximum size to search
 *
 * Returns the bit number of the first set bit.
 */
uint64_t find_first_bit(const uint64_t *addr, uint64_t size);

/**
 * find_first_zero_bit - find the first cleared bit in a memory region
 * @addr: The address to start the search at
 * @size: The maximum size to search
 *
 * Returns the bit number of the first cleared bit.
 */
uint64_t find_first_zero_bit(const uint64_t *addr, uint64_t size);

/**
 * find_last_bit - find the last set bit in a memory region
 * @addr: The address to start the search at
 * @size: The maximum size to search
 *
 * Returns the bit number of the first set bit, or size.
 */
uint64_t find_last_bit(const uint64_t *addr, uint64_t size);

/**
 * find_next_bit - find the next set bit in a memory region
 * @addr: The address to base the search on
 * @offset: The bitnumber to start searching at
 * @size: The bitmap size in bits
 */
uint64_t find_next_bit(const uint64_t *addr, uint64_t size, uint64_t offset);

/**
 * find_next_zero_bit - find the next cleared bit in a memory region
 * @addr: The address to base the search on
 * @offset: The bitnumber to start searching at
 * @size: The bitmap size in bits
 */

uint64_t find_next_zero_bit(const uint64_t *addr, uint64_t size, uint64_t offset);

#ifdef CONFIG_SMP

#include <arch_cache.h>
#include <arch_locks.h>

/* Use an array of spinlocks for our atomic_ts.
 * Hash function to index into a different SPINLOCK.
 * Since "a" is usually an address, use one spinlock per cacheline.
 */
#define ATOMIC_HASH_SIZE 4
#define ATOMIC_HASH(a)   (&(__atomic_hash[(((uint64_t)a) / ARCH_CACHE_LINE_SIZE) & (ATOMIC_HASH_SIZE - 1)]))

extern arch_spinlock_t __atomic_hash[ATOMIC_HASH_SIZE];

/* Can't use raw_spin_lock_irq because of #include problems, so
 * this is the substitute */
#define _atomic_spin_lock_irq_save(l, f)                                                                                                             \
    do {                                                                                                                                             \
        arch_spinlock_t *s = ATOMIC_HASH(l);                                                                                                         \
        arch_cpu_irq_save(f);                                                                                                                        \
        arch_spin_lock(s);                                                                                                                           \
    } while (0)

#define _atomic_spin_unlock_irq_restore(l, f)                                                                                                        \
    do {                                                                                                                                             \
        arch_spinlock_t *s = ATOMIC_HASH(l);                                                                                                         \
        arch_spin_unlock(s);                                                                                                                         \
        arch_cpu_irq_restore(f);                                                                                                                     \
    } while (0)

#else

#define _atomic_spin_lock_irq_save(l, f)                                                                                                             \
    do {                                                                                                                                             \
        arch_cpu_irq_save(f);                                                                                                                        \
    } while (0)
#define _atomic_spin_unlock_irq_restore(l, f)                                                                                                        \
    do {                                                                                                                                             \
        arch_cpu_irq_restore(f);                                                                                                                     \
    } while (0)

#endif

/**
 * @brief 原子地置位内存中的某一位
 *
 * @param[in] nr   位号，可跨越任意多个字
 * @param[in] addr 位图起始地址
 *
 * @details 以目标字地址散列到自旋锁数组，关中断后加锁完成读改写再解锁。
 *          操作不会被打断，但不保证对其他体系结构上的访存有序。
 */
static inline void set_bit(int nr, volatile uint64_t *addr)
{
    uint64_t    mask = BIT_MASK(nr);
    uint64_t   *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    irq_flags_t flags;

    _atomic_spin_lock_irq_save(p, flags);
    *p |= mask;
    _atomic_spin_unlock_irq_restore(p, flags);
}

/**
 * @brief 原子地清除内存中的某一位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @details 与 set_bit 相同的散列自旋锁加锁流程；操作原子但不含内存屏障。
 *
 * @note 局部变量 flags 声明为 uint64_t 而非 irq_flags_t，与其余位操作函数
 *       不一致。属代码现状，本批仅登记不改。
 */
static inline void clear_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t  flags;

    _atomic_spin_lock_irq_save(p, flags);
    *p &= ~mask;
    _atomic_spin_unlock_irq_restore(p, flags);
}

/**
 * @brief 原子地清除一段连续的比特
 *
 * @param[in] sbit 起始位号（含）
 * @param[in] len  要清除的位数
 * @param[in] addr 位图起始地址
 *
 * @details 构造 (2^len - 1) << sbit 的掩码，对起始位所在的那个字加锁
 *          取反清除。
 *
 * @note 只处理起始位所在的一个字：sbit + len 跨越字边界时后半段不会被
 *       清除，且 len 等于 BITS_PER_LONG 时掩码为 0、什么也不做。
 *       属代码现状，本批仅登记不改。
 */
static inline void clear_bits(int sbit, int len, volatile uint64_t *addr)
{
    uint64_t  ebit = (sbit + len);
    uint64_t  mask = (BIT_MASK(ebit - sbit) - 1) << sbit;
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(sbit);
    uint64_t  flags;

    _atomic_spin_lock_irq_save(p, flags);
    *p &= ~mask;
    _atomic_spin_unlock_irq_restore(p, flags);
}

/**
 * @brief 原子地翻转内存中的某一位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @details 加散列自旋锁后按位异或，操作原子但不保证跨体系结构的有序性。
 */
static inline void change_bit(int nr, volatile uint64_t *addr)
{
    uint64_t    mask = BIT_MASK(nr);
    uint64_t   *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    irq_flags_t flags;

    _atomic_spin_lock_irq_save(p, flags);
    *p ^= mask;
    _atomic_spin_unlock_irq_restore(p, flags);
}

/**
 * @brief 原子地置位并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 */
static inline int test_and_set_bit(int nr, volatile uint64_t *addr)
{
    uint64_t    mask = BIT_MASK(nr);
    uint64_t   *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t    old;
    irq_flags_t flags;

    _atomic_spin_lock_irq_save(p, flags);
    old = *p;
    *p  = old | mask;
    _atomic_spin_unlock_irq_restore(p, flags);

    return (old & mask) != 0;
}

/**
 * @brief 原子地清位并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 */
static inline int test_and_clear_bit(int nr, volatile uint64_t *addr)
{
    uint64_t    mask = BIT_MASK(nr);
    uint64_t   *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t    old;
    irq_flags_t flags;

    _atomic_spin_lock_irq_save(p, flags);
    old = *p;
    *p  = old & ~mask;
    _atomic_spin_unlock_irq_restore(p, flags);

    return (old & mask) != 0;
}

/**
 * @brief 原子地翻转并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 */
static inline int test_and_change_bit(int nr, volatile uint64_t *addr)
{
    uint64_t    mask = BIT_MASK(nr);
    uint64_t   *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t    old;
    irq_flags_t flags;

    _atomic_spin_lock_irq_save(p, flags);
    old = *p;
    *p  = old ^ mask;
    _atomic_spin_unlock_irq_restore(p, flags);

    return (old & mask) != 0;
}

/**
 * @brief 非原子地置位内存中的某一位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @details 直接读改写，不加锁也不保证顺序；并发访问同一区域时可能只有
 *          一次操作生效，需要调用者自行同步。
 */
static inline void __set_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);

    *p |= mask;
}

/**
 * @brief 非原子地清除内存中的某一位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @details 直接读改写，不加锁也不保证顺序。
 */

static inline void __clear_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);

    *p &= ~mask;
}

/**
 * @brief 非原子地翻转内存中的某一位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @details 直接读改写，不加锁也不保证顺序。
 */
static inline void __change_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);

    *p ^= mask;
}

/**
 * @brief 非原子地置位并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 *
 * @note 并发调用可能互相覆盖，必须由调用者加锁保护。
 */
static inline int __test_and_set_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t  old  = *p;

    *p             = old | mask;
    return (old & mask) != 0;
}

/**
 * @brief 非原子地清位并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 *
 * @note 并发调用可能互相覆盖，必须由调用者加锁保护。
 */
static inline int __test_and_clear_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t  old  = *p;

    *p             = old & ~mask;
    return (old & mask) != 0;
}

/**
 * @brief 非原子地翻转并返回原值
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位原来为 1 返回非 0，原来为 0 返回 0
 *
 * @note 不加锁且可能被重排，并发场景必须由调用者保护。属代码现状，本批仅登记不改。
 */
static inline int __test_and_change_bit(int nr, volatile uint64_t *addr)
{
    uint64_t  mask = BIT_MASK(nr);
    uint64_t *p    = ((uint64_t *)addr) + BIT_WORD(nr);
    uint64_t  old  = *p;

    *p             = old ^ mask;
    return (old & mask) != 0;
}

/**
 * @brief 测试指定比特位是否置位
 *
 * @param[in] nr   位号
 * @param[in] addr 位图起始地址
 *
 * @return 该位为 1 返回 1，为 0 返回 0
 */
static inline int test_bit(int nr, const volatile uint64_t *addr)
{
    return 1UL & (addr[BIT_WORD(nr)] >> (nr & (BITS_PER_LONG - 1)));
}

#endif /* __BITOPS_H__ */
