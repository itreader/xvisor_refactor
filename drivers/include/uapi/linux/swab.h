/**
 * @file swab.h
 * @brief 字节序交换助手（用户可见部分）
 *
 * 提供 16、32、64 位整数的整字反转、32 位内高低半字交换以及奇偶字节成对交换三族运算，
 * 每族都有常量折叠宏、按指针读取和就地改写三种形态。
 * 实际运算优先用编译器内建函数，其次用 asm/swab.h 提供的体系结构专用实现，
 * 两者都没有时退回本头里的纯移位表达式。
 */

#ifndef _UAPI_LINUX_SWAB_H
#define _UAPI_LINUX_SWAB_H

#include <asm/swab.h>
#include <linux/compiler.h>
#include <linux/types.h>

/*
 * casts are necessary for constants, because we never know how for sure
 * how U/UL/ULL map to uint16_t, uint32_t, uint64_t. At least not in a portable way.
 */
#define ___constant_swab16(x) ((uint16_t)((((uint16_t)(x) & (uint16_t)0x00ffU) << 8) | (((uint16_t)(x) & (uint16_t)0xff00U) >> 8)))

#define ___constant_swab32(x)                                                                                                                        \
    ((uint32_t)((((uint32_t)(x) & (uint32_t)0x000000ffUL) << 24) | (((uint32_t)(x) & (uint32_t)0x0000ff00UL) << 8) |                                 \
                (((uint32_t)(x) & (uint32_t)0x00ff0000UL) >> 8) | (((uint32_t)(x) & (uint32_t)0xff000000UL) >> 24)))

#define ___constant_swab64(x)                                                                                                                        \
    ((uint64_t)((((uint64_t)(x) & (uint64_t)0x00000000000000ffULL) << 56) | (((uint64_t)(x) & (uint64_t)0x000000000000ff00ULL) << 40) |              \
                (((uint64_t)(x) & (uint64_t)0x0000000000ff0000ULL) << 24) | (((uint64_t)(x) & (uint64_t)0x00000000ff000000ULL) << 8) |               \
                (((uint64_t)(x) & (uint64_t)0x000000ff00000000ULL) >> 8) | (((uint64_t)(x) & (uint64_t)0x0000ff0000000000ULL) >> 24) |               \
                (((uint64_t)(x) & (uint64_t)0x00ff000000000000ULL) >> 40) | (((uint64_t)(x) & (uint64_t)0xff00000000000000ULL) >> 56)))

#define ___constant_swahw32(x) ((uint32_t)((((uint32_t)(x) & (uint32_t)0x0000ffffUL) << 16) | (((uint32_t)(x) & (uint32_t)0xffff0000UL) >> 16)))

#define ___constant_swahb32(x) ((uint32_t)((((uint32_t)(x) & (uint32_t)0x00ff00ffUL) << 8) | (((uint32_t)(x) & (uint32_t)0xff00ff00UL) >> 8)))

/*
 * Implement the following as inlines, but define the interface using
 * macros to allow constant folding when possible:
 * ___swab16, ___swab32, ___swab64, ___swahw32, ___swahb32
 */

/**
 * @brief 交换 16 位值的高低字节
 *
 * 编译期常量由 __swab16() 宏负责常量折叠，本函数处理运行期取值。
 *
 * @param[in] val 待交换的值
 *
 * @return 字节序反转后的值
 */
static inline __attribute_const__ uint16_t __fswab16(uint16_t val)
{
#ifdef __HAVE_BUILTIN_BSWAP16__
    return __builtin_bswap16(val);
#elif defined(__arch_swab16)
    return __arch_swab16(val);
#else
    return ___constant_swab16(val);
#endif
}

/**
 * @brief 反转 32 位值的四个字节
 *
 * @param[in] val 待交换的值
 *
 * @return 字节序反转后的值
 */
static inline __attribute_const__ uint32_t __fswab32(uint32_t val)
{
#ifdef __HAVE_BUILTIN_BSWAP32__
    return __builtin_bswap32(val);
#elif defined(__arch_swab32)
    return __arch_swab32(val);
#else
    return ___constant_swab32(val);
#endif
}

/**
 * @brief 反转 64 位值的八个字节
 *
 * 有体系结构专用实现时直接调用；若声明了借助 32 位实现，则拆成高低两个半字分别反转再拼回。
 *
 * @param[in] val 待交换的值
 *
 * @return 字节序反转后的值
 */
static inline __attribute_const__ uint64_t __fswab64(uint64_t val)
{
#ifdef __HAVE_BUILTIN_BSWAP64__
    return __builtin_bswap64(val);
#elif defined(__arch_swab64)
    return __arch_swab64(val);
#elif defined(__SWAB_64_THRU_32__)
    uint32_t h = val >> 32;
    uint32_t l = val & ((1ULL << 32) - 1);
    return (((uint64_t)__fswab32(l)) << 32) | ((uint64_t)(__fswab32(h)));
#else
    return ___constant_swab64(val);
#endif
}

/**
 * @brief 交换 32 位值内部的高半字与低半字
 *
 * 例如把 0x12340000 变成 0x00001234，半字内部的字节顺序不变。
 *
 * @param[in] val 待交换的值
 *
 * @return 半字交换后的值
 */
static inline __attribute_const__ uint32_t __fswahw32(uint32_t val)
{
#ifdef __arch_swahw32
    return __arch_swahw32(val);
#else
    return ___constant_swahw32(val);
#endif
}

/**
 * @brief 成对交换 32 位值的奇偶字节
 *
 * 例如 0x12345678 变成 0x34127856，两个半字之间不做交换。
 *
 * @param[in] val 待交换的值
 *
 * @return 成对字节交换后的值
 */
static inline __attribute_const__ uint32_t __fswahb32(uint32_t val)
{
#ifdef __arch_swahb32
    return __arch_swahb32(val);
#else
    return ___constant_swahb32(val);
#endif
}

/**
 * @brief 16 位值字节序反转的常量折叠入口
 *
 * 入参是编译期常量时直接展开成移位表达式，让编译器算出结果；
 * 否则退回同名的内联函数在运行期完成字节序反转。
 *
 * @param[in] x 待交换的值
 *
 * @return 交换后的值
 */
#define __swab16(x)  (__builtin_constant_p((uint16_t)(x)) ? ___constant_swab16(x) : __fswab16(x))

/**
 * @brief 32 位值字节序反转的常量折叠入口
 *
 * 入参是编译期常量时直接展开成移位表达式，让编译器算出结果；
 * 否则退回同名的内联函数在运行期完成字节序反转。
 *
 * @param[in] x 待交换的值
 *
 * @return 交换后的值
 */
#define __swab32(x)  (__builtin_constant_p((uint32_t)(x)) ? ___constant_swab32(x) : __fswab32(x))

/**
 * @brief 64 位值字节序反转的常量折叠入口
 *
 * 入参是编译期常量时直接展开成移位表达式，让编译器算出结果；
 * 否则退回同名的内联函数在运行期完成字节序反转。
 *
 * @param[in] x 待交换的值
 *
 * @return 交换后的值
 */
#define __swab64(x)  (__builtin_constant_p((uint64_t)(x)) ? ___constant_swab64(x) : __fswab64(x))

/**
 * @brief 32 位值高低半字交换的常量折叠入口
 *
 * 入参是编译期常量时直接展开成移位表达式，让编译器算出结果；
 * 否则退回同名的内联函数在运行期完成高低半字交换。
 *
 * @param[in] x 待交换的值
 *
 * @return 交换后的值
 */
#define __swahw32(x) (__builtin_constant_p((uint32_t)(x)) ? ___constant_swahw32(x) : __fswahw32(x))

/**
 * @brief 32 位值奇偶字节成对交换的常量折叠入口
 *
 * 入参是编译期常量时直接展开成移位表达式，让编译器算出结果；
 * 否则退回同名的内联函数在运行期完成奇偶字节成对交换。
 *
 * @param[in] x 待交换的值
 *
 * @return 交换后的值
 */
#define __swahb32(x) (__builtin_constant_p((uint32_t)(x)) ? ___constant_swahb32(x) : __fswahb32(x))

/**
 * @brief 读取一个自然对齐的 16 位值并返回其字节序反转结果
 *
 * @param[in] p 指向 16 位值的指针
 *
 * @return 字节序反转后的值
 */
static inline uint16_t __swab16p(const uint16_t *p)
{
#ifdef __arch_swab16p
    return __arch_swab16p(p);
#else
    return __swab16(*p);
#endif
}

/**
 * @brief 读取一个自然对齐的 32 位值并返回其字节序反转结果
 *
 * @param[in] p 指向 32 位值的指针
 *
 * @return 字节序反转后的值
 */
static inline uint32_t __swab32p(const uint32_t *p)
{
#ifdef __arch_swab32p
    return __arch_swab32p(p);
#else
    return __swab32(*p);
#endif
}

/**
 * @brief 读取一个自然对齐的 64 位值并返回其字节序反转结果
 *
 * @param[in] p 指向 64 位值的指针
 *
 * @return 字节序反转后的值
 */
static inline uint64_t __swab64p(const uint64_t *p)
{
#ifdef __arch_swab64p
    return __arch_swab64p(p);
#else
    return __swab64(*p);
#endif
}

/**
 * @brief 读取一个自然对齐的 32 位值并返回其半字交换结果
 *
 * 半字交换的含义见 __fswahw32()。
 *
 * @param[in] p 指向 32 位值的指针
 *
 * @return 半字交换后的值
 */
static inline uint32_t __swahw32p(const uint32_t *p)
{
#ifdef __arch_swahw32p
    return __arch_swahw32p(p);
#else
    return __swahw32(*p);
#endif
}

/**
 * @brief 读取一个自然对齐的 32 位值并返回其成对字节交换结果
 *
 * 成对字节交换的含义见 __fswahb32()。
 *
 * @param[in] p 指向 32 位值的指针
 *
 * @return 成对字节交换后的值
 */
static inline uint32_t __swahb32p(const uint32_t *p)
{
#ifdef __arch_swahb32p
    return __arch_swahb32p(p);
#else
    return __swahb32(*p);
#endif
}

/**
 * @brief 就地反转一个 16 位值的字节序
 *
 * @param[in,out] p 指向待改写值的指针
 */
static inline void __swab16s(uint16_t *p)
{
#ifdef __arch_swab16s
    __arch_swab16s(p);
#else
    *p = __swab16p(p);
#endif
}

/**
 * @brief 就地反转一个 32 位值的字节序
 *
 * @param[in,out] p 指向待改写值的指针
 */
static inline void __swab32s(uint32_t *p)
{
#ifdef __arch_swab32s
    __arch_swab32s(p);
#else
    *p = __swab32p(p);
#endif
}

/**
 * @brief 就地反转一个 64 位值的字节序
 *
 * @param[in,out] p 指向待改写值的指针
 */
static inline void __swab64s(uint64_t *p)
{
#ifdef __arch_swab64s
    __arch_swab64s(p);
#else
    *p = __swab64p(p);
#endif
}

/**
 * @brief 就地交换一个 32 位值的高低半字
 *
 * @param[in,out] p 指向待改写值的指针
 */
static inline void __swahw32s(uint32_t *p)
{
#ifdef __arch_swahw32s
    __arch_swahw32s(p);
#else
    *p = __swahw32p(p);
#endif
}

/**
 * @brief 就地成对交换一个 32 位值的奇偶字节
 *
 * @param[in,out] p 指向待改写值的指针
 */
static inline void __swahb32s(uint32_t *p)
{
#ifdef __arch_swahb32s
    __arch_swahb32s(p);
#else
    *p = __swahb32p(p);
#endif
}

#endif /* _UAPI_LINUX_SWAB_H */
