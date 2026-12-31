/**
 * @file drivers/include/linux/export.h
 * @brief 中文简要说明
 */
#ifndef _LINUX_EXPORT_H
#define _LINUX_EXPORT_H

#include <vmm_modules.h>

#define EXPORT_SYMBOL(sym)     VMM_ERR_XPORT_SYMBOL(sym)
#define EXPORT_SYMBOL_GPL(sym) VMM_ERR_XPORT_SYMBOL_GPL(sym)

#endif
