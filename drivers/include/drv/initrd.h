/**
 * Copyright (c) 2015 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file initrd.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Interface for INITRD device driver.
 */

#ifndef __INITRD_H_
#define __INITRD_H_

#include <drv/ram_backed_device.h>
#include <vmm_error.h>
#include <vmm_types.h>

#define INITRD_IPRIORITY        (RBD_IPRIORITY + 1)

#define INITRD_START_ATTR_NAME  "linux,initrd-start"
#define INITRD_END_ATTR_NAME    "linux,initrd-end"

#define INITRD_START_ATTR2_NAME "initrd-start"
#define INITRD_END_ATTR2_NAME   "initrd-end"

#if IS_ENABLED(CONFIG_BLOCK_INITRD)

/** Destroy RBD instance for INITRD */
void initrd_ram_backed_device_destroy(void);

/** Get RBD instance for INITRD */
struct ram_backed_device *initrd_ram_backed_device_get(void);

/** Update the location of INITRD in device tree
 *  NOTE: This API will only work before INITRD driver
 *  is initialized.
 */
int initrd_device_tree_update(uint64_t start, uint64_t end);

#else

static inline void initrd_ram_backed_device_destroy(void) {}

/**
 * @brief 未启用块设备 INITRD 时取得 RAM 后备设备的桩
 *
 * @return 恒为 NULL
 */
static inline struct ram_backed_device *initrd_ram_backed_device_get(void)
{
    return NULL;
}

/**
 * @brief 未启用块设备 INITRD 时更新设备树里 INITRD 位置的桩
 *
 * @param[in] start INITRD 起始地址，本实现未使用
 * @param[in] end   INITRD 结束地址，本实现未使用
 * @return 恒为 `VMM_ERR_NOSYS`
 */
static inline int initrd_device_tree_update(uint64_t start, uint64_t end)
{
    return VMM_ERR_NOSYS;
}

#endif

#endif /* __INITRD_H_ */
