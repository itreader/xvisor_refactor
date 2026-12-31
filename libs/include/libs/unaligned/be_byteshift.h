/**
 * @file be_byteshift.h
 * @brief 大端序非对齐内存读写辅助函数
 */

#ifndef __UNALIGNED_BE_BYTESHIFT_H
#define __UNALIGNED_BE_BYTESHIFT_H

#include <vmm_types.h>

/**
 * @brief 按大端序从字节流读取 16 位整数
 *
 * @param[in] p 源字节流，至少 2 字节
 *
 * @return 组合得到的 16 位值
 */

static inline uint16_t __get_unaligned_be16(const uint8_t *p)
{
    return p[0] << 8 | p[1];
}

/**
 * @brief 按大端序从字节流读取 32 位整数
 *
 * @param[in] p 源字节流，至少 4 字节
 *
 * @return 组合得到的 32 位值
 */

static inline uint32_t __get_unaligned_be32(const uint8_t *p)
{
    return p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/**
 * @brief 按大端序从字节流读取 64 位整数
 *
 * @param[in] p 源字节流，至少 8 字节
 *
 * @return 组合得到的 64 位值
 *
 * @details 复用了两个 32 位读取：高 32 位来自 p，低 32 位来自 p + 4。
 */

static inline uint64_t __get_unaligned_be64(const uint8_t *p)
{
    return (uint64_t)__get_unaligned_be32(p) << 32 | __get_unaligned_be32(p + 4);
}

/**
 * @brief 按大端序把 16 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 2 字节
 *
 * @details 先写高字节再写低字节。
 */

static inline void __put_unaligned_be16(uint16_t val, uint8_t *p)
{
    *p++ = val >> 8;
    *p++ = val;
}

/**
 * @brief 按大端序把 32 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 4 字节
 */

static inline void __put_unaligned_be32(uint32_t val, uint8_t *p)
{
    __put_unaligned_be16(val >> 16, p);
    __put_unaligned_be16(val, p + 2);
}

/**
 * @brief 按大端序把 64 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 8 字节
 */

static inline void __put_unaligned_be64(uint64_t val, uint8_t *p)
{
    __put_unaligned_be32(val >> 32, p);
    __put_unaligned_be32(val, p + 4);
}

/**
 * @brief 以任意指针对齐方式读取一个大端 16 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 16 位值
 */

static inline uint16_t get_unaligned_be16(const void *p)
{
    return __get_unaligned_be16((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式读取一个大端 32 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 32 位值
 */

static inline uint32_t get_unaligned_be32(const void *p)
{
    return __get_unaligned_be32((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式读取一个大端 64 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 64 位值
 */

static inline uint64_t get_unaligned_be64(const void *p)
{
    return __get_unaligned_be64((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式写入一个大端 16 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_be16(uint16_t val, void *p)
{
    __put_unaligned_be16(val, p);
}

/**
 * @brief 以任意指针对齐方式写入一个大端 32 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_be32(uint32_t val, void *p)
{
    __put_unaligned_be32(val, p);
}

/**
 * @brief 以任意指针对齐方式写入一个大端 64 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_be64(uint64_t val, void *p)
{
    __put_unaligned_be64(val, p);
}

#endif /* __UNALIGNED_BE_BYTESHIFT_H */
