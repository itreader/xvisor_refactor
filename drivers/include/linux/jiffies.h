/**
 * @file jiffies.h
 * @brief Linux jiffies 时基兼容层
 *
 * 用 vmm_timer_timestamp() 得到的纳秒时间戳乘一个定点系数换算成节拍，
 * 本头固定 HZ 为 1000，因此一个节拍就是一毫秒：
 * - jiffies_64 与 jiffies：当前节拍数；
 * - time_after 系列宏：靠有符号差值判断先后，从而正确处理回绕；
 * - time_is_before_jiffies 系列宏：与当前节拍比较的便捷写法；
 * - 毫秒、微秒与节拍之间的四个换算内联函数。
 *
 * @note 时间比较宏同时依赖 typecheck() 做类型检查；64 位变体改用 __s64 强制转换。
 *       属代码现状，本批仅登记不改。
 */

#ifndef _LINUX_JIFFIES_H
#define _LINUX_JIFFIES_H

#include <linux/typecheck.h>
#include <linux/types.h>
#include <vmm_timer.h>

/* Assume some value of HZ */
#define HZ               1000
#define NSEC_TO_HZ_SHIFT 32
#define NSEC_TO_HZ_MULT  4295

/*
 * The following defines establish the engineering parameters of the PLL
 * model. The HZ variable establishes the timer interrupt frequency, 100 Hz
 * for the SunOS kernel, 256 Hz for the Ultrix kernel and 1024 Hz for the
 * OSF/1 kernel. The SHIFT_HZ define expresses the same value as the
 * nearest power of two in order to avoid hardware multiply operations.
 */
#if HZ >= 12 && HZ < 24
#define SHIFT_HZ 4
#elif HZ >= 24 && HZ < 48
#define SHIFT_HZ 5
#elif HZ >= 48 && HZ < 96
#define SHIFT_HZ 6
#elif HZ >= 96 && HZ < 192
#define SHIFT_HZ 7
#elif HZ >= 192 && HZ < 384
#define SHIFT_HZ 8
#elif HZ >= 384 && HZ < 768
#define SHIFT_HZ 9
#elif HZ >= 768 && HZ < 1536
#define SHIFT_HZ 10
#elif HZ >= 1536 && HZ < 3072
#define SHIFT_HZ 11
#elif HZ >= 3072 && HZ < 6144
#define SHIFT_HZ 12
#elif HZ >= 6144 && HZ < 12288
#define SHIFT_HZ 13
#else
#error Invalid value of HZ.
#endif

#define jiffies_64                   ((vmm_timer_timestamp() * NSEC_TO_HZ_MULT) >> NSEC_TO_HZ_SHIFT)
#define jiffies                      ((uint64_t)jiffies_64)

/*
 *  These inlines deal with timer wrapping correctly. You are
 *  strongly encouraged to use them
 *  1. Because people otherwise forget
 *  2. Because if the timer wrap changes in future you won't have to
 *     alter your driver code.
 *
 * time_after(a,b) returns true if the time a is after time b.
 *
 * Do this with "<0" and ">=0" to only test the sign of the result. A
 * good compiler would generate better code (and a really good compiler
 * wouldn't care). Gcc is currently neither.
 */
#define time_after(a, b)             (typecheck(uint64_t, a) && typecheck(uint64_t, b) && ((long)(b) - (long)(a) < 0))
#define time_before(a, b)            time_after(b, a)

#define time_after_eq(a, b)          (typecheck(uint64_t, a) && typecheck(uint64_t, b) && ((long)(a) - (long)(b) >= 0))
#define time_before_eq(a, b)         time_after_eq(b, a)

/*
 * Calculate whether a is in the range of [b, c].
 */
#define time_in_range(a, b, c)       (time_after_eq(a, b) && time_before_eq(a, c))

/*
 * Calculate whether a is in the range of [b, c).
 */
#define time_in_range_open(a, b, c)  (time_after_eq(a, b) && time_before(a, c))

/* Same as above, but does so with platform independent 64bit types.
 * These must be used when utilizing jiffies_64 (i.e. return value of
 * get_jiffies_64() */
#define time_after64(a, b)           (typecheck(uint64_t, a) && typecheck(uint64_t, b) && ((__s64)(b) - (__s64)(a) < 0))
#define time_before64(a, b)          time_after64(b, a)

#define time_after_eq64(a, b)        (typecheck(uint64_t, a) && typecheck(uint64_t, b) && ((__s64)(a) - (__s64)(b) >= 0))
#define time_before_eq64(a, b)       time_after_eq64(b, a)

/*
 * These four macros compare jiffies and 'a' for convenience.
 */

/* time_is_before_jiffies(a) return true if a is before jiffies */
#define time_is_before_jiffies(a)    time_after(jiffies, a)

/* time_is_after_jiffies(a) return true if a is after jiffies */
#define time_is_after_jiffies(a)     time_before(jiffies, a)

/* time_is_before_eq_jiffies(a) return true if a is before or equal to jiffies*/
#define time_is_before_eq_jiffies(a) time_after_eq(jiffies, a)

/* time_is_after_eq_jiffies(a) return true if a is after or equal to jiffies*/
#define time_is_after_eq_jiffies(a)  time_before_eq(jiffies, a)

/*
 * Convert various time units to each other:
 */
/**
 * @brief 把节拍数换算成毫秒
 *
 * 乘数为整型常数 1000 除以 HZ；本头 HZ 取 1000，所以结果在数值上等于原节拍数。
 * 结果收窄为 32 位，超出 32 位表示范围的输入会静默截断。
 *
 * @param[in] j 节拍数
 *
 * @return 对应的毫秒数
 */
static inline uint32_t jiffies_to_msecs(const uint64_t j)
{
    uint64_t __r = j;
    return (uint32_t)(__r * (1000 / HZ));
}

/**
 * @brief 把节拍数换算成微秒
 *
 * 乘数为整型常数 1000000 除以 HZ，本头下等于 1000。结果收窄为 32 位，
 * 超出 32 位表示范围的输入会静默截断。
 *
 * @param[in] j 节拍数
 *
 * @return 对应的微秒数
 */
static inline uint32_t jiffies_to_usecs(const uint64_t j)
{
    uint64_t __r = j;
    return (uint32_t)(__r * (1000000 / HZ));
}

/**
 * @brief 把毫秒换算成节拍数
 *
 * HZ 为 1000 时结果在数值上等于入参，换算实际是乘一千后再除一千。
 *
 * @param[in] m 毫秒数
 *
 * @return 对应的节拍数
 *
 * @note 乘法在赋值给 64 位变量之前仍按 32 位进行，超过约 4294967 毫秒的入参会先溢出。
 *       属代码现状，本批仅登记不改。
 */
static inline uint64_t msecs_to_jiffies(const uint32_t m)
{
    uint64_t __r = (m * HZ);
    return (__r / 1000);
}

/**
 * @brief 把微秒换算成节拍数
 *
 * HZ 为 1000 时每 1000 微秒凑成一个节拍，小于 1000 的微秒数向下取整为零。
 *
 * @param[in] u 微秒数
 *
 * @return 对应的节拍数
 *
 * @note 乘法同样在 32 位下进行，超过约 4294967 微秒的入参会先溢出。
 *       属代码现状，本批仅登记不改。
 */
static inline uint64_t usecs_to_jiffies(const uint32_t u)
{
    uint64_t __r = (u * HZ);
    return (__r / 1000000);
}

#endif /* defined(_LINUX_JIFFIES_H) */
