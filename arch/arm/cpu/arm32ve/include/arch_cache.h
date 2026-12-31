/**
 * @file arch/arm/cpu/arm32ve/include/arch_cache.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_CACHE_H__
#define _ARCH_CACHE_H__

#include <cpu_cache.h>

#define ARCH_CACHE_LINE_SIZE  32
#define ARCH_CACHE_LINE_SHIFT 5

/* Prototype:
 * void arch_flush_cache_all(void)
 */
#define ARCH_HAS_FLUSH_CACHE_ALL
#define arch_flush_cache_all()                                                                                                                       \
    do {                                                                                                                                             \
        clean_invalidate_dcache();                                                                                                                   \
    } while (0)

/* Prototype:
 * void arch_flush_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
#define ARCH_HAS_FLUSH_CACHE_RANGE
#define arch_flush_cache_range(start, end)                                                                                                           \
    do {                                                                                                                                             \
        clean_invalidate_dcache_mva_range((start), (end));                                                                                           \
    } while (0)

/* Prototype:
 * void arch_flush_dcache_range(virtual_addr_t start, virtual_addr_t end)
 */
#define ARCH_HAS_FLUSH_DCACHE_RANGE
#define arch_flush_dcache_range(start, end)                                                                                                          \
    do {                                                                                                                                             \
        clean_invalidate_dcache_mva_range((start), (end));                                                                                           \
    } while (0)

/* Prototype:
 * void arch_inv_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
#define ARCH_HAS_INV_DCACHE_RANGE
#define arch_inv_dcache_range(start, end)                                                                                                            \
    do {                                                                                                                                             \
        invalidate_dcache_mva_range((start), (end));                                                                                                 \
    } while (0)

/* Prototype:
 * void arch_clean_cache_range(virtual_addr_t start, virtual_addr_t end)
 */
#define ARCH_HAS_CLEAN_DCACHE_RANGE
#define arch_clean_dcache_range(start, end)                                                                                                          \
    do {                                                                                                                                             \
        clean_dcache_mva_range((start), (end));                                                                                                      \
    } while (0)

/* Prefetching support.
 * Prototype:
 * void arch_prefetch(const void *ptr)
 */
#if defined(CONFIG_ARMV7A_VE)

#define ARCH_HAS_PREFETCH

static inline void arch_prefetch(const void *ptr)
{
    __asm__ __volatile__("pld\t%a0" ::"p"(ptr));
}

#endif /* CONFIG_ARMV7A_VE */

#endif /* _ARCH_CACHE_H__ */
