/**
 * @file tests/common/basic/arch_cache.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_CACHE_H__
#define __ARCH_CACHE_H__

#include <arch_types.h>

/** Invalidate all instruction caches */
void arch_invalidate_icache(void);

/** Clean data cache */
void arch_clean_dcache(void);

/** Clean data cache line by MVA range */
void arch_clean_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

/** Clean and invalidate data cache */
void arch_clean_invalidate_dcache(void);

/** Clean and invalidate data cache line by MVA */
void arch_clean_invalidate_dcache_mva(virtual_addr_t mva);

/** Clean and invalidate data cache lines by MVA range */
void arch_clean_invalidate_dcache_mva_range(virtual_addr_t start, virtual_addr_t end);

#endif
