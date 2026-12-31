/**
 * @file drivers/include/linux/init.h
 * @brief 中文简要说明
 */
#ifndef _LINUX_INIT_H_
#define _LINUX_INIT_H_

#include <arch_barrier.h>
#include <vmm_compiler.h>
#include <vmm_params.h>
#include <vmm_smp.h>

#include <linux/bug.h>
#include <linux/errno.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/types.h>

#define snprintf(p1, p2, p3...) vmm_snprintf(p1, p2, p3)

#define mb()                    arch_mb()
#define rmb()                   arch_rmb()
#define wmb()                   arch_wmb()
#define smp_mb()                arch_smp_mb()
#define smp_rmb()               arch_smp_rmb()
#define smp_wmb()               arch_smp_wmb()

#endif /* _LINUX_INIT_H_ */
