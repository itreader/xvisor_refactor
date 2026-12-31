/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file zero.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 只读零值内存（zero）设备模拟器。
 * @details 以设备模拟方式向客户机呈现一段"读出恒为 0、写入被忽略"的
 *          地址空间：任意偏移的 8/16/32 位读都返回 0 并成功，写与复位
 *          不做任何动作，探测时也不分配私有状态。常用于占位或屏蔽
 *          客户机尚未支持的寄存器区域。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "Zero Device Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      zero_emulator_init
#define MODULE_EXIT      zero_emulator_exit

/**
 * @brief          读取 8 位数据（恒为 0）
 *
 * @details        不访问任何状态，直接向 dst 写入 0。
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[out]     dst    存放读取结果的 8 位缓冲区
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    /* Always read zero */
    *dst = 0x0;
    return VMM_OK;
}

/**
 * @brief          读取 16 位数据（恒为 0）
 *
 * @details        不访问任何状态，直接向 dst 写入 0。
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[out]     dst    存放读取结果的 16 位缓冲区
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    /* Always read zero */
    *dst = 0x0;
    return VMM_OK;
}

/**
 * @brief          读取 32 位数据（恒为 0）
 *
 * @details        不访问任何状态，直接向 dst 写入 0。
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[out]     dst    存放读取结果的 32 位缓冲区
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    /* Always read zero */
    *dst = 0x0;
    return VMM_OK;
}

/**
 * @brief          写入 8 位数据（直接丢弃）
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[in]      src    待写入的 8 位数据（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    /* Ignore it. */
    return VMM_OK;
}

/**
 * @brief          写入 16 位数据（直接丢弃）
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[in]      src    待写入的 16 位数据（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    /* Ignore it. */
    return VMM_OK;
}

/**
 * @brief          写入 32 位数据（直接丢弃）
 *
 * @param[in]      edev   模拟设备实例（本实现未使用）
 * @param[in]      offset 设备窗口内的字节偏移（本实现未使用）
 * @param[in]      src    待写入的 32 位数据（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    /* Ignore it. */
    return VMM_OK;
}

/**
 * @brief          复位 zero 设备（无状态需要清理）
 *
 * @param[in]      edev  模拟设备实例（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_reset(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/**
 * @brief          探测 zero 设备
 *
 * @details        该模拟器无需私有状态，仅把 edev->private 置为 NULL，
 *                 后续的读写回调一律返回 0 或忽略写入。
 *
 * @param[in]      guest  拥有该设备的客户机（本实现未使用）
 * @param[in,out]  edev   模拟设备实例，其 private 字段被清空
 * @param[in]      eid    命中的设备树匹配项（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    edev->private = NULL;

    return VMM_OK;
}

/**
 * @brief          移除 zero 设备
 *
 * @param[in]      edev  模拟设备实例（本实现未使用，无资源需要释放）
 *
 * @return         恒为 VMM_OK
 */
static int zero_emulator_remove(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/** @brief 设备树匹配表：以 type="misc" 且 compatible="zero" 命中本模拟器 */
static struct vmm_device_tree_nodeid zero_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "zero",
     },
    {/* 列表结束 */                   },
};

/** @brief zero 模拟器对象：声明名称、匹配表、字节序及各读写/复位回调 */
static vmm_emulator_t zero_emulator = {
    .name        = "zero",
    .match_table = zero_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = zero_emulator_probe,
    .read8       = zero_emulator_read8,
    .write8      = zero_emulator_write8,
    .read16      = zero_emulator_read16,
    .write16     = zero_emulator_write16,
    .read32      = zero_emulator_read32,
    .write32     = zero_emulator_write32,
    .reset       = zero_emulator_reset,
    .remove      = zero_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 zero 模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码
 */
static int __init zero_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&zero_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit zero_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&zero_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
