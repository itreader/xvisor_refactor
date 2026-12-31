/**
 * @file arch/x86/cpu/x86_64/include/arch_barrier.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_BARRIER_H__
#define __ARCH_BARRIER_H__

/* FIXME: Read & Write Memory barrier */
#define arch_mb()        asm volatile("mfence\n");

/* FIXME: Read Memory barrier */
#define arch_rmb()       asm volatile("lfence\n");

/* FIXME: Write Memory barrier */
#define arch_wmb()       asm volatile("sfence\n");

/* FIXME: SMP Read & Write Memory barrier */
#define arch_smp_mb()    asm volatile("mfence" ::: "memory");

/* FIXME: SMP Read Memory barrier */
#define arch_smp_rmb()   asm volatile("lfence" ::: "memory");

/* FIXME: SMP Write Memory barrier */
#define arch_smp_wmb()   asm volatile("sfence" ::: "memory");

/* FIXME: CPU relax for busy loop */
#define arch_cpu_relax() asm volatile("" : : : "memory")

#endif /* __ARCH_BARRIER_H__ */
