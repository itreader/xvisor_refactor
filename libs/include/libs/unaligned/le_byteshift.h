/**
 * @file le_byteshift.h
 * @brief 小端序非对齐内存读写辅助函数
 */

#ifndef __UNALIGNED_LE_BYTESHIFT_H
#define __UNALIGNED_LE_BYTESHIFT_H

#include <vmm_types.h>

/**
 * @brief 按小端序从字节流读取 16 位整数
 *
 * @param[in] p 源字节流，至少 2 字节
 *
 * @return 组合得到的 16 位值
 */

static inline uint16_t __get_unaligned_le16(const uint8_t *p)
{
    return p[0] | p[1] << 8;
}

/**
 * @brief 按小端序从字节流读取 32 位整数
 *
 * @param[in] p 源字节流，至少 4 字节
 *
 * @return 组合得到的 32 位值
 *
 * @note p[3] << 24 会先按有符号 int 参与移位，最高字节 >= 0x80 时发生
 *       有符号溢出（未定义行为）。属代码现状，本批仅登记不改。
 */

static inline uint32_t __get_unaligned_le32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24;
}

/**
 * @brief 按小端序从字节流读取 64 位整数
 *
 * @param[in] p 源字节流，至少 8 字节
 *
 * @return 组合得到的 64 位值
 *
 * @details 高 32 位来自 p + 4，低 32 位来自 p。
 */

static inline uint64_t __get_unaligned_le64(const uint8_t *p)
{
    return (uint64_t)__get_unaligned_le32(p + 4) << 32 | __get_unaligned_le32(p);
}

/**
 * @brief 按小端序把 16 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 2 字节
 *
 * @details 先写低字节再写高字节。
 */

static inline void __put_unaligned_le16(uint16_t val, uint8_t *p)
{
    *p++ = val;
    *p++ = val >> 8;
}

/**
 * @brief 按小端序把 32 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 4 字节
 */

static inline void __put_unaligned_le32(uint32_t val, uint8_t *p)
{
    __put_unaligned_le16(val >> 16, p + 2);
    __put_unaligned_le16(val, p);
}

/**
 * @brief 按小端序把 64 位整数写入字节流
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标字节流，至少 8 字节
 */

static inline void __put_unaligned_le64(uint64_t val, uint8_t *p)
{
    __put_unaligned_le32(val >> 32, p + 4);
    __put_unaligned_le32(val, p);
}

/**
 * @brief 以任意指针对齐方式读取一个小端 16 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 16 位值
 */

static inline uint16_t get_unaligned_le16(const void *p)
{
    return __get_unaligned_le16((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式读取一个小端 32 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 32 位值
 */

static inline uint32_t get_unaligned_le32(const void *p)
{
    return __get_unaligned_le32((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式读取一个小端 64 位整数
 *
 * @param[in] p 源地址，可不对齐
 *
 * @return 读到的 64 位值
 */

static inline uint64_t get_unaligned_le64(const void *p)
{
    return __get_unaligned_le64((const uint8_t *)p);
}

/**
 * @brief 以任意指针对齐方式写入一个小端 16 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_le16(uint16_t val, void *p)
{
    __put_unaligned_le16(val, p);
}

/**
 * @brief 以任意指针对齐方式写入一个小端 32 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_le32(uint32_t val, void *p)
{
    __put_unaligned_le32(val, p);
}

/**
 * @brief 以任意指针对齐方式写入一个小端 64 位整数
 *
 * @param[in]  val 待写入的值
 * @param[out] p   目标地址，可不对齐
 */

static inline void put_unaligned_le64(uint64_t val, void *p)
{
    __put_unaligned_le64(val, p);
}

#endif /* __UNALIGNED_LE_BYTESHIFT_H */
