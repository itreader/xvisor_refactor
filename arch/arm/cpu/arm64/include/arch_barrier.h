/**
 * @file arch/arm/cpu/arm64/include/arch_barrier.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_BARRIER_H__
#define __ARCH_BARRIER_H__

#define isb(opt)         asm volatile("isb " #opt : : : "memory")
#define dmb(opt)         asm volatile("dmb " #opt : : : "memory")
#define dsb(opt)         asm volatile("dsb " #opt : : : "memory")

/* Read & Write Memory barrier */
#define arch_mb()        dsb(sy)

/* Read Memory barrier */
#define arch_rmb()       dsb(ld)

/* Write Memory barrier */
#define arch_wmb()       dsb(st)

/* SMP Read & Write Memory barrier */
#define arch_smp_mb()    dmb(ish)

/* SMP Read Memory barrier */
#define arch_smp_rmb()   dmb(ishld)

/* SMP Write Memory barrier */
#define arch_smp_wmb()   dmb(ishst)

/* CPU relax for busy loop */
#define arch_cpu_relax() asm volatile("" : : : "memory")

#endif /* __ARCH_BARRIER_H__ */
