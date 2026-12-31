/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file xpsm.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief Xvisor PCI 共享内存（XPSM）设备模拟器
 *
 * @details 本文件注册两个模拟器：PCI 设备侧的 xpsm（提供厂商/设备 ID，供
 *          pci_emu 探测挂载）与设备树侧的 xpsm-bar（原本用于映射共享内存 BAR）。
 *          目前 BAR 的读写回调均为空实现，不做任何数据搬运，仅用于占位。
 */

#include <emu/pci/pci_emu_core.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

/** 本模块初始化优先级：必须晚于 pci_emu_core 注册完成 */
#define XPSM_EMU_IPRIORITY (PCI_EMU_CORE_IPRIORITY + 1)

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC        "PCI Shared Memory Device"
#define MODULE_AUTHOR      "Himanshu Chauhan"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   XPSM_EMU_IPRIORITY
#define MODULE_INIT        xpsm_emulator_init
#define MODULE_EXIT        xpsm_emulator_exit

/**
 * @brief          以 8 位宽度读取 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[out]     dst    读取缓冲；本函数未写入，其内容保持调用方原值
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    return VMM_OK;
}

/**
 * @brief          以 16 位宽度读取 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[out]     dst    读取缓冲；本函数未写入，其内容保持调用方原值
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    return VMM_OK;
}

/**
 * @brief          以 32 位宽度读取 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[out]     dst    读取缓冲；本函数未写入，其内容保持调用方原值
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return VMM_OK;
}

/**
 * @brief          以 8 位宽度写 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[in]      src    写入的数据，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return VMM_OK;
}

/**
 * @brief          以 16 位宽度写 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[in]      src    写入的数据，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return VMM_OK;
}

/**
 * @brief          以 32 位宽度写 xpsm BAR（空实现）
 *
 * @param[in]      edev   模拟设备，本函数未使用
 * @param[in]      offset BAR 内偏移，本函数未使用
 * @param[in]      src    写入的数据，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return VMM_OK;
}

/**
 * @brief          复位 xpsm BAR 模拟设备：仅打印提示信息
 *
 * @param[in]      edev 被复位的模拟设备，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_reset(vmm_emulate_device_t *edev)
{
    vmm_printf("xpsm bar emulator reset!\n");
    return VMM_OK;
}

/**
 * @brief          移除 xpsm BAR 模拟设备（空实现，无需释放资源）
 *
 * @param[in]      edev 待移除的模拟设备，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_remove(vmm_emulate_device_t *edev)
{
    return VMM_OK;
}

/**
 * @brief          探测 xpsm BAR 节点：仅打印提示信息，不设置 edev->private
 *
 * @param[in]      guest 拥有该模拟设备的客户机，本函数未使用
 * @param[in]      edev  模拟设备，本函数未使用（未分配私有状态）
 * @param[in]      eid   命中的设备树匹配表项，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_bar_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    vmm_printf("xpsm bar emulator probe!\n");
    return VMM_OK;
}

/**
 * @brief          复位 xpsm PCI 设备（空实现）
 *
 * @param[in]      pdev 被复位的 PCI 设备，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_emulator_reset(struct pci_device *pdev)
{
    return VMM_OK;
}

/**
 * @brief          探测 xpsm PCI 设备并填写其配置空间标识
 *
 * @param[in,out]  pdev  被探测的 PCI 设备；pci_class 是其首个成员，故可直接
 *                       当作配置空间基类使用。此处写入厂商 ID 0x1857、设备 ID
 *                       0x1947，并把 private 置空
 * @param[in]      guest 拥有该设备的客户机，本函数未使用
 * @param[in]      eid   命中的设备树匹配表项，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_emulator_probe(struct pci_device *pdev, struct vmm_guest *guest, const struct vmm_device_tree_nodeid *eid)
{
    struct pci_class *class      = (struct pci_class *)pdev;
    class->conf_header.vendor_id = 0x1857;
    class->conf_header.device_id = 0x1947;

    pdev->private                = NULL;

    return VMM_OK;
}

/**
 * @brief          移除 xpsm PCI 设备（空实现，不释放任何资源）
 *
 * @param[in]      pdev 待移除的 PCI 设备，本函数未使用
 *
 * @return         固定返回 VMM_OK
 */
static int xpsm_emulator_remove(struct pci_device *pdev)
{
    return VMM_OK;
}

/** xpsm PCI 设备侧匹配的设备树节点 */
static struct vmm_device_tree_nodeid xpsm_emuid_table[] = {
    {
     .type       = "psm",
     .compatible = "xpsm",
     },
    {/* end of list */                  },
};

/** xpsm BAR（MMIO 侧）匹配的设备树节点 */
static struct vmm_device_tree_nodeid xpsm_bar_emulator_emuid_table[] = {
    {
     .type       = "psm",
     .compatible = "xpsm,bar",
     },
    {/* end of list */                  },
};

/** xpsm BAR 向设备模拟框架注册的模拟器描述符（各访问回调均为空实现） */
static vmm_emulator_t xpsm_bar_emulator = {
    .name        = "xpsm-bar",
    .match_table = xpsm_bar_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = xpsm_bar_emulator_probe,
    .read8       = xpsm_bar_emulator_read8,
    .write8      = xpsm_bar_emulator_write8,
    .read16      = xpsm_bar_emulator_read16,
    .write16     = xpsm_bar_emulator_write16,
    .read32      = xpsm_bar_emulator_read32,
    .write32     = xpsm_bar_emulator_write32,
    .reset       = xpsm_bar_emulator_reset,
    .remove      = xpsm_bar_emulator_remove,
};

/** xpsm 向 pci_emu_core 注册的 PCI 设备模拟器描述符 */
static struct pci_dev_emulator xpsm_emulator = {
    .name        = "xpsm",
    .match_table = xpsm_emuid_table,
    .probe       = xpsm_emulator_probe,
    .reset       = xpsm_emulator_reset,
    .remove      = xpsm_emulator_remove,
};

/**
 * @brief          模块初始化：注册 xpsm PCI 设备与 xpsm-bar MMIO 模拟器
 *
 * @return         VMM_OK 表示两者均注册成功；否则为 pci_emu_register_device()
 *                 或 vmm_device_emulate_register_emulator() 返回的错误码
 *
 * @note           PCI 设备注册失败时直接返回，BAR 模拟器不会被注册；但 BAR
 *                 注册失败时 PCI 设备已注册且不会回退。
 */
static int __init xpsm_emulator_init(void)
{
    int rc;

    if ((rc = pci_emu_register_device(&xpsm_emulator)) != VMM_OK) {
        return rc;
    }

    return vmm_device_emulate_register_emulator(&xpsm_bar_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit xpsm_emulator_exit(void)
{
    pci_emu_unregister_device(&xpsm_emulator);
    vmm_device_emulate_unregister_emulator(&xpsm_bar_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
