/**
 * @file arch/include/arch_cpu.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_CPU_H__
#define _ARCH_CPU_H__

#include <vmm_types.h>

struct vmm_char_device;
typedef struct vmm_char_device vmm_char_device_t;

/** Print details of given CPU */
void arch_cpu_print(vmm_char_device_t *cdev, uint32_t cpu);

/** Print summary of all CPUs */
void arch_cpu_print_summary(vmm_char_device_t *cdev);

/**
 * CPU nascent init
 *
 * Only Host addr_space, Heap, and Device tree available.
 */
int arch_cpu_nascent_init(void);

/**
 * CPU early init
 *
 * Only Host addr_space, Heap, Device tree, Per-CPU areas, CPU hotplug,
 * and Host IRQ available.
 */
int arch_cpu_early_init(void);

/**
 * CPU final init
 *
 * Almost all initialization (including builtin module) done. Only
 * driver probing remains.
 */
int arch_cpu_final_init(void);

#endif
