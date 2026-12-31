/**
 * @file drivers/include/linux/err.h
 * @brief 中文简要说明
 */
#ifndef _LINUX_ERR_H
#define _LINUX_ERR_H

#include <asm/errno.h>
#include <linux/printk.h>
#include <vmm_compiler.h>

/* Indirect macros required for expanded argument pasting, eg. __LINE__. */
#define ___PASTE(a, b) a##b
#define __PASTE(a, b)  ___PASTE(a, b)

#define __must_check   __mustcheck
#define __force

#define MAX_ERRNO            VMM_MAX_ERRNO

#define IS_ERR_VALUE(x)      VMM_IS_ERR_VALUE(x)

#define ERR_PTR(error)       VMM_ERR_RR_PTR(error)

#define PTR_ERR(ptr)         VMM_PTR_ERR(ptr)

#define IS_ERR(ptr)          VMM_IS_ERR(ptr)

#define IS_ERR_OR_NULL(ptr)  VMM_IS_ERR_OR_NULL(ptr)

#define ERR_CAST(ptr)        VMM_ERR_RR_CAST(ptr)

#define PTR_RET(ptr)         VMM_PTR_ERR(ptr)

#define PTR_ERR_OR_ZERO(ptr) VMM_PTR_RET(ptr)

#endif /* _LINUX_ERR_H */
