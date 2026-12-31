/**
 * @file string.h
 * @brief Linux 内核字符串与内存复制助手兼容层
 *
 * 真正的 strlen/strcpy/memcpy 等由 libs/stringlib.h 提供，本头只补三个
 * 「分配加复制」的组合助手，它们都借 kmalloc_track_caller()（本层等于 kmalloc()）
 * 取得内存：整串复制、限定最长字符数复制、以及按给定长度复制任意内存区域。
 */

#ifndef _LINUX_STRING_H
#define _LINUX_STRING_H

#include <libs/stringlib.h>
#include <linux/slab.h>

/**
 * @brief 分配空间并复制一个已有字符串
 *
 * 与 Linux 的实现不追求完全一致：入参为空直接返回 NULL，长度按字符串长度加一计算，
 * 因此结尾一并复制。
 *
 * @param[in] s   待复制的字符串，可以为 NULL
 * @param[in] gfp 分配标志，本层忽略不用
 *
 * @return 成功返回新串地址，入参为空或分配失败返回 NULL
 */
static inline char *kstrdup(const char *s, gfp_t gfp)
{
    size_t len;
    char  *buf;

    if (!s) {
        return NULL;
    }

    len = strlen(s) + 1;
    buf = kmalloc_track_caller(len, gfp);

    if (buf) {
        memcpy(buf, s, len);
    }

    return buf;
}

/**
 * @brief 分配空间并最多复制 max 个字符
 *
 * 先用 strnlen() 在 max 之内求实际长度，分配长度加一，复制后手动补上结尾。
 *
 * @param[in] s   待复制的字符串，可以为 NULL
 * @param[in] max 最多读取的字符数
 * @param[in] gfp 分配标志，本层忽略不用
 *
 * @return 成功返回新串地址，入参为空或分配失败返回 NULL
 */
static inline char *kstrndup(const char *s, size_t max, gfp_t gfp)
{
    size_t len;
    char  *buf;

    if (!s) {
        return NULL;
    }

    len = strnlen(s, max);
    buf = kmalloc_track_caller(len + 1, gfp);

    if (buf) {
        memcpy(buf, s, len);
        buf[len] = '\0';
    }

    return buf;
}

/**
 * @brief 分配空间并复制一段内存区域
 *
 * @param[in] src 源区域首地址
 * @param[in] len 字节数
 * @param[in] gfp 分配标志，本层忽略不用
 *
 * @return 成功返回新区域地址，分配失败返回 NULL
 *
 * @note 未判 src 是否为空，len 非零而 src 为空会解引用空指针。
 *       属代码现状，本批仅登记不改。
 */
static inline void *kmemdup(const void *src, size_t len, gfp_t gfp)
{
    void *p;

    p = kmalloc_track_caller(len, gfp);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (p) {
        memcpy(p, src, len);
    }

    return p;
}

#endif /* _LINUX_STRING_H */
