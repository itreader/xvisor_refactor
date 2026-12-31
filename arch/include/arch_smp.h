/**
 * @file arch/include/arch_smp.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_SMP_H__
#define _ARCH_SMP_H__

#include <vmm_types.h>

struct vmm_cpumask;
typedef struct vmm_cpumask vmm_cpumask_t;

/** Retrive current processor ID
 *  Note: This function is called from any CPU at runtime
 */
uint32_t arch_smp_id(void);

/** Retrive hardware ID for given processor ID
 *  Note: This function is called from any CPU at runtime
 *  Note: This function is supposed to work on possible CPUs only
 *  hence should be called after arch_smp_init_cpus() is done.
 */
int arch_smp_map_hwid(uint32_t cpu, uint64_t *hwid);

/** Initalize secondary CPUs
 *  Note: This function is called from primary CPU only at boot time
 *  Note: This function is supposed to inform about possible CPUs using
 *  vmm_set_cpu_possible() API
 */
int arch_smp_init_cpus(void);

/** Prepare possible secondary CPUs
 *  Note: This function is called from primary CPU only at boot time
 *  Note: This function is supposed to inform about present CPUs using
 *  vmm_set_cpu_present() API
 */
int arch_smp_prepare_cpus(uint32_t max_cpus);

/** Start a present secondary CPU
 *  Note: This function is called from primary CPU only at boot time
 */
int arch_smp_start_cpu(uint32_t cpu);

/** Completed booting on a secondary CPU
 *  Note: This function is called from secondary CPU after its done booting
 */
void arch_smp_postboot(void);

/** Trigger inter-processor interrupt
 *  Note: This function is called on any CPU at runtime
 */
void arch_smp_ipi_trigger(const vmm_cpumask_t *dest);

/** Initialize inter-processor interrupts
 *  Note: This function is called on all CPUs at boot time
 */
int arch_smp_ipi_init(void);

#endif
