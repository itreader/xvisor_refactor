/**
 * @file arch/x86/cpu/x86_64/include/arch_cache.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_CACHE_H__
#define _ARCH_CACHE_H__

#define ARCH_L1_CACHE_SHIFT   (CONFIG_X86_L1_SHIFT)
#define ARCH_L1_CACHE_BYTES   (1 << ARCH_L1_CACHE_SHIFT)

/* FIXME: */
#define ARCH_CACHE_LINE_SIZE  ARCH_L1_CACHE_BYTES
#define ARCH_CACHE_LINE_SHIFT ARCH_L1_CACHE_SHIFT

#endif /* _ARCH_CACHE_H__ */
