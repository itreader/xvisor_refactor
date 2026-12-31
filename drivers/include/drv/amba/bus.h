/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file bus.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief AMBA bus interface
 *
 * Adapted from linux/include/amba/bus.h
 *
 *  This device type deals with ARM PrimeCells and anything else that
 *  presents a proper CID (0xB105F00D) at the end of the I/O register
 *  region or that is derived from a PrimeCell.
 *
 *  Copyright (C) 2003 Deep Blue Solutions Ltd, All Rights Reserved.
 *
 * The original source is licensed under GPL.
 */
#ifndef __AMBA_BUS_H__
#define __AMBA_BUS_H__

#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_host_io.h>

#define AMBA_PERIPHID_ATTR_NAME "amba_periphid"

/* Retrive AMBA peripheral ID from device node */
/**
 * @brief 取得 AMBA 外设的 Peripheral ID
 *
 * 先读设备树的 `amba_periphid` 属性；属性缺失时映射第一组寄存器并按
 * CID/PID 寄存器现场读取拼装。任何一步失败都返回 0，调用方无法区分
 * "ID 为 0" 与 "读取失败"。
 *
 * @param[in] dev AMBA 设备实例
 * @return 32 位 Peripheral ID，取不到时返回 0
 */
static inline uint32_t amba_periphid(vmm_device_t *dev)
{
    uint32_t       pid = 0x0, val;
    virtual_addr_t dev_base;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!dev || !dev->of_node) {
        return 0;
    }

    if (vmm_device_tree_read_u32(dev->of_node, AMBA_PERIPHID_ATTR_NAME, &pid)) {
        if (vmm_device_tree_regmap(dev->of_node, &dev_base, 0)) {
            return 0;
        }

        val = vmm_readl((void *)(dev_base + 0xFE0));
        pid |= (val & 0xFF);
        val = vmm_readl((void *)(dev_base + 0xFE4));
        pid |= (val & 0xFF) << 8;
        val = vmm_readl((void *)(dev_base + 0xFE8));
        pid |= (val & 0xFF) << 16;
        val = vmm_readl((void *)(dev_base + 0xFEC));
        pid |= (val & 0xFF) << 24;
        vmm_device_tree_regunmap(dev->of_node, dev_base, 0);
        vmm_device_tree_setattr(dev->of_node, AMBA_PERIPHID_ATTR_NAME, &pid, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(pid), FALSE);
    }

    return pid;
}

enum amba_vendor {
    AMBA_VENDOR_ARM = 0x41,
    AMBA_VENDOR_ST  = 0x80,
};

/* Some drivers don't use the struct amba_device */
#define AMBA_CONFIG_BITS(a) (((a) >> 24) & 0xff)
#define AMBA_REV_BITS(a)    (((a) >> 20) & 0x0f)
#define AMBA_MANF_BITS(a)   (((a) >> 12) & 0xff)
#define AMBA_PART_BITS(a)   ((a) & 0xfff)

#define amba_config(d)      AMBA_CONFIG_BITS(amba_periphid(d))
#define amba_rev(d)         AMBA_REV_BITS(amba_periphid(d))
#define amba_manf(d)        AMBA_MANF_BITS(amba_periphid(d))
#define amba_part(d)        AMBA_PART_BITS(amba_periphid(d))

#endif
