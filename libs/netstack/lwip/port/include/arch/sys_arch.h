/**
 * @file libs/netstack/lwip/port/include/arch/sys_arch.h
 * @brief 中文简要说明
 */

#ifndef __LWIP_SYS_ARCH_H_
#define __LWIP_SYS_ARCH_H_

#define SYS_MBOX_NULL NULL
#define SYS_SEM_NULL  NULL

struct sys_sem;
typedef struct sys_sem *sys_sem_t;

/* let sys.h use binary semaphores for mutexes */
#define LWIP_COMPAT_MUTEX 1

struct sys_mbox;
typedef struct sys_mbox *sys_mbox_t;

struct sys_thread;
typedef struct sys_thread *sys_thread_t;

#endif /* __LWIP_SYS_ARCH_H_ */
