/**
 * @file slab.h
 * @brief Linux slab 分配接口兼容层
 *
 * 把 kmalloc 家族全部映射到 Xvisor 自己的堆分配原语：kmalloc 走 vmm_malloc()、
 * kzalloc 走 vmm_zalloc()、kfree 走 vmm_free()、ksize 走 vmm_alloc_size()；
 * kmalloc_array 与 kcalloc 只是乘个数再分配，krealloc() 则用 ksize() 判断能否原地复用。
 * gfp_t 退化为一个 32 位类型别名，所有调用点的分配标志在本层一律被忽略。
 *
 * @note kmalloc_array() 与 kcalloc() 对 n 乘 size 不做溢出检查；krealloc() 扩容成功后
 *       不释放原对象，且 new_size 为 0 时返回 NULL（原对象已释放）。
 *       属代码现状，本批仅登记不改。
 */

#ifndef _LINUX_SLAB_H_
#define _LINUX_SLAB_H_

#include <libs/stringlib.h>
#include <vmm_heap.h>
#include <vmm_types.h>

#include <linux/bug.h>
#include <linux/gfp.h>

#define kmalloc_track_caller kmalloc

typedef uint32_t gfp_t;

/**
 * @brief 分配一块未初始化内存
 *
 * @param[in] size  字节数
 * @param[in] flags 分配标志，本层忽略不用
 *
 * @return 成功返回内存首地址，失败返回 NULL
 */
static inline void *kmalloc(size_t size, gfp_t flags)
{
    return vmm_malloc(size);
}

/**
 * @brief 分配一块已清零内存
 *
 * @param[in] size  字节数
 * @param[in] flags 分配标志，本层忽略不用
 *
 * @return 成功返回内存首地址，失败返回 NULL
 */
static inline void *kzalloc(size_t size, gfp_t flags)
{
    return vmm_zalloc(size);
}

/**
 * @brief 分配 n 个元素、每个 size 字节的数组
 *
 * @param[in] n     元素个数
 * @param[in] size  单个元素字节数
 * @param[in] flags 分配标志，本层忽略不用
 *
 * @return 成功返回数组首地址，失败返回 NULL
 */
static inline void *kmalloc_array(size_t n, size_t size, gfp_t flags)
{
    return vmm_malloc(n * size);
}

/**
 * @brief 分配并清零一个 n 元素数组
 *
 * 先按 kmalloc_array() 的方式分配，成功后整段 memset 清零。
 *
 * @param[in] n     元素个数
 * @param[in] size  单个元素字节数
 * @param[in] flags 分配标志，本层忽略不用
 *
 * @return 成功返回数组首地址，失败返回 NULL
 */
static inline void *kcalloc(size_t n, size_t size, gfp_t flags)
{
    void *ret = kmalloc_array(n, size, flags);

    if (ret) {
        memset(ret, 0, n * size);
    }

    return ret;
}

/**
 * @brief 释放先前由本层分配得到的内存
 *
 * @param[in] ptr 待释放地址，允许为 NULL
 */
static inline void kfree(const void *ptr)
{
    vmm_free((void *)ptr);
}

/**
 * @brief 查询一个已分配对象实际可用的字节数
 *
 *  krealloc() 用它判断能否原地复用。
 *
 * @param[in] ptr 已分配对象地址
 *
 * @return 该对象的分配尺寸
 */
static inline size_t ksize(const void *ptr)
{
    return vmm_alloc_size(ptr);
}

/**
 * @brief 按需重新分配一块内存
 *
 * new_size 为 0 时等价于释放并返回 NULL；原对象实际尺寸已够大时原样返回；
 * 否则新分配一段，把原对象按原尺寸复制过去。
 *
 * @param[in] p        原对象地址，可以为 NULL
 * @param[in] new_size 期望的字节数
 * @param[in] flags    分配标志，本层忽略不用
 *
 * @return 成功返回可用地址（可能与入参相同），失败返回 NULL
 *
 * @note 扩容成功时不释放原对象，需要调用方自行 kfree()；p 为 NULL 时返回的内存未初始化。
 *       属代码现状，本批仅登记不改。
 */
static inline void *krealloc(const void *p, size_t new_size, uint32_t flags)
{
    size_t ks;
    void  *ret;

    if (!new_size) {
        kfree((void *)p);
        return NULL;
    }

    ks = ksize(p);

    if (ks >= new_size) {
        return (void *)p;
    }

    ret = vmm_malloc(new_size);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret && p) {
        memcpy(ret, p, ks);
    }

    return ret;
}

#endif /* _LINUX_SLAB_H_ */
