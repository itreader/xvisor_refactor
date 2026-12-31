/**
 * Copyright (c) 2016 Pramod Kanni.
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
 * @file sdio_bus.c
 * @author Pramod Kanni (kanni.pramod@gmail.com)
 * @brief SDIO Functions Driver Model
 *
 * The source has been largely adapted from linux:
 * drivers/mmc/core/sdio_bus.c
 *
 * Copyright 2007 Pierre Ossman
 *
 * This linux code was extracted from:
 * git://github.com/raspberrypi/linux.git master
 *
 * The original code is licensed under the GPL.
 */
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_modules.h>
#include <vmm_timer.h>

#include <drv/mmc/mmc_core.h>
#include <drv/mmc/sdio.h>
#include <drv/mmc/sdio_func.h>
#include <drv/mmc/sdio_ids.h>

#include "core.h"
#include "sdio_bus.h"
#include "sdio_io.h"

#define to_sdio_driver(d) container_of(d, struct sdio_driver, drv)

/**
 * @brief 判断单个 SDIO 设备 ID 是否匹配某功能
 *
 * @details class、vendor、device 三个字段分别比较：若 ID 中该字段为
 *          SDIO_ANY_ID 则视为通配，否则必须与功能描述中的同名值相等。
 *          任一字段不匹配即返回 NULL。
 *
 * @param[in] func SDIO 功能
 * @param[in] id 待比较的设备 ID
 *
 * @return 匹配时返回 id 本身，否则返回 NULL
 */
static const struct sdio_device_id *sdio_match_one(struct sdio_func *func, const struct sdio_device_id *id)
{
    if (id->class != (uint8_t)SDIO_ANY_ID && id->class != func->class) {
        return NULL;
    }

    if (id->vendor != (uint16_t)SDIO_ANY_ID && id->vendor != func->vendor) {
        return NULL;
    }

    if (id->device != (uint16_t)SDIO_ANY_ID && id->device != func->device) {
        return NULL;
    }

    return id;
}

/**
 * @brief 在驱动的 ID 表中查找匹配项
 *
 * @details 任一参数为 NULL 直接返回 NULL。ID 表以全 0 项（class、
 *          vendor、device 均为 0）作为结束标志，逐项调用
 *          sdio_match_one，命中即返回该项指针。
 *
 * @param[in] func SDIO 功能
 * @param[in] drv SDIO 功能驱动
 *
 * @return 命中的 ID 表项；无匹配或无 ID 表时返回 NULL
 */
static const struct sdio_device_id *sdio_match_device(struct sdio_func *func, struct sdio_driver *drv)
{
    const struct sdio_device_id *ids;

    if (drv == NULL || func == NULL) {
        return NULL;
    }

    ids = drv->id_table;

    if (ids) {
        while (ids->class || ids->vendor || ids->device) {
            if (sdio_match_one(func, ids)) {
                return ids;
            }

            ids++;
        }
    }

    return NULL;
}

/**
 * @brief SDIO 总线匹配回调
 *
 * @details 只处理类型为 sdio_func_type 的设备，其余返回 0。通过
 *          container_of 取回 sdio_func 与 sdio_driver 后，以 ID 表匹配
 *          结果作为是否匹配的依据。
 *
 * @param[in] dev 待匹配设备
 * @param[in] drv 待匹配驱动
 *
 * @return 1 表示匹配，0 表示不匹配
 */
static int sdio_bus_match(vmm_device_t *dev, vmm_driver_t *drv)
{
    struct sdio_func   *func;
    struct sdio_driver *sdrv;

    if (dev->type != &sdio_func_type) {
        return 0;
    }

    func = dev_to_sdio_func(dev);
    sdrv = to_sdio_driver(drv);

    if (sdio_match_device(func, sdrv)) {
        return 1;
    }

    return 0;
}

/**
 * @brief SDIO 总线探测回调
 *
 * @details 校验设备类型并再次匹配 ID 后，先把功能块大小设为 0，即由
 *          sdio_set_block_size 选取设备支持的最大块长，保证驱动拿到
 *          合理的默认值；随后调用驱动自身的 probe。驱动未提供 probe
 *          时按无设备处理。
 *
 * @param[in] dev 已匹配的设备
 *
 * @return VMM_OK 表示成功；类型或 ID 不符返回 VMM_ERR_NODEV，设置块
 *         大小或驱动 probe 失败时返回其错误码
 */
static int sdio_bus_probe(vmm_device_t *dev)
{
    struct sdio_driver          *drv;
    struct sdio_func            *func;
    const struct sdio_device_id *id;
    int                          ret;

    if (dev->type != &sdio_func_type) {
        return VMM_ERR_NODEV;
    }

    func = dev_to_sdio_func(dev);
    drv  = to_sdio_driver(dev->driver);

    id   = sdio_match_device(func, drv);

    if (!id) {
        return VMM_ERR_NODEV;
    }

    /* Set the default block size so the driver is sure it's something
     * sensible. */
    ret = sdio_set_block_size(func, 0);

    if (ret) {
        return ret;
    }

    if (drv->probe) {
        ret = drv->probe(func, id);
    } else {
        ret = VMM_ERR_NODEV;
    }

    return ret;
}

/**
 * @brief SDIO 总线移除回调
 *
 * @details 校验设备类型后调用驱动的 remove 回调；驱动未实现 remove
 *          时返回 VMM_ERR_NODEV，调用成功则返回 VMM_OK。
 *
 * @param[in] dev 待移除的设备
 *
 * @return VMM_OK 表示成功，VMM_ERR_NODEV 表示类型不符或无 remove 回调
 */
static int sdio_bus_remove(vmm_device_t *dev)
{
    struct sdio_driver *drv;
    struct sdio_func   *func;
    int                 ret = 0;

    if (dev->type != &sdio_func_type) {
        return VMM_ERR_NODEV;
    }

    func = dev_to_sdio_func(dev);
    drv  = to_sdio_driver(dev->driver);

    if (drv->remove) {
        drv->remove(func);
        ret = VMM_OK;
    } else {
        ret = VMM_ERR_NODEV;
    }

    return ret;
}

/**
 * @brief SDIO 设备释放回调
 *
 * @details 当前实现为空操作，设备结构由上层统一管理。
 *
 * @param[in] ddev 待释放设备（未使用）
 */
static void sdio_release_device(vmm_device_t *ddev)
{
    /* TODO : Nothing to do here as of now */
    return;
}

/**
 * @brief SDIO 功能释放回调
 *
 * @details 由设备反查所属 sdio_func 并释放其内存。
 *
 * @param[in] dev 类型为 sdio_func_type 的设备
 */
static void sdio_release_func(vmm_device_t *dev)
{
    struct sdio_func *func = dev_to_sdio_func(dev);

    vmm_free(func);
}

struct vmm_device_type sdio_device_type = {
    .name    = "sdio_device",
    .release = sdio_release_device,
};
VMM_ERR_XPORT_SYMBOL(sdio_device_type);

struct vmm_device_type sdio_func_type = {
    .name    = "sdio_func",
    .release = sdio_release_func,
};
VMM_ERR_XPORT_SYMBOL(sdio_func_type);

vmm_bus_t sdio_bus_type = {
    .name   = "sdio",
    .match  = sdio_bus_match,
    .probe  = sdio_bus_probe,
    .remove = sdio_bus_remove,
};
VMM_ERR_XPORT_SYMBOL(sdio_bus_type);

/**
 * @brief 注册一个 SDIO 功能驱动
 *
 * @details 先把 drv->name 复制到内嵌设备驱动的 name 字段，绑定
 *          sdio_bus_type，再交给设备驱动模型注册。注册后由总线 match
 *          与 probe 回调完成绑定。
 *
 * @param[in] drv SDIO 功能驱动
 *
 * @return 注册结果，VMM_OK 表示成功
 */
int sdio_register_driver(struct sdio_driver *drv)
{
    strncpy(drv->drv.name, drv->name, sizeof(drv->drv.name));
    drv->drv.bus = &sdio_bus_type;
    return vmm_device_driver_register_driver(&drv->drv);
}

VMM_ERR_XPORT_SYMBOL(sdio_register_driver);

/**
 * @brief 注销一个 SDIO 功能驱动
 *
 * @details 绑定 sdio_bus_type 后调用设备驱动模型注销接口。
 *
 * @param[in] drv SDIO 功能驱动
 */
void sdio_unregister_driver(struct sdio_driver *drv)
{
    drv->drv.bus = &sdio_bus_type;
    vmm_device_driver_unregister_driver(&drv->drv);
}

VMM_ERR_XPORT_SYMBOL(sdio_unregister_driver);

/**
 * @brief 分配并初始化一个 SDIO 功能结构
 *
 * @details 零初始化 sdio_func，记录所属卡，初始化内嵌设备对象，
 *          把设备父节点指向卡设备、总线指向 sdio 总线，并把释放回调
 *          设为 sdio_release_func。此时功能尚未注册到设备模型。
 *
 * @param[in] card 该功能所属的 MMC/SDIO 卡
 *
 * @return 成功返回功能指针；内存不足时返回错误指针
 */
struct sdio_func *sdio_alloc_func(struct mmc_card *card)
{
    struct sdio_func *func;

    func = vmm_zalloc(sizeof(struct sdio_func));

    if (!func) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    func->card = card;

    vmm_device_driver_initialize_device(&func->dev);

    func->dev.parent  = &card->dev;
    func->dev.bus     = &sdio_bus_type;
    func->dev.release = sdio_release_func;

    return func;
}

/**
 * @brief 将 SDIO 功能注册到设备模型
 *
 * @details 注册成功后置位“已存在”标志，使驱动可以匹配并探测该功能；
 *          注册失败时保持原状，不修改标志。
 *
 * @param[in] func SDIO 功能
 *
 * @return 设备注册的返回值，0 表示成功
 */
int sdio_add_func(struct sdio_func *func)
{
    int ret;

    ret = vmm_device_driver_register_device(&func->dev);

    if (ret == 0) {
        sdio_func_set_present(func);
    }

    return ret;
}

/**
 * @brief 从设备模型注销 SDIO 功能
 *
 * @details 仅当功能处于“已存在”状态时才注销，因此可在 sdio_add_func
 *          从未成功的错误路径上安全调用；未置位时直接返回。
 *
 * @param[in] func SDIO 功能
 */
void sdio_remove_func(struct sdio_func *func)
{
    if (!sdio_func_present(func)) {
        return;
    }

    vmm_device_driver_unregister_device(&func->dev);
}
