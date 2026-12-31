/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file imx_ccm.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief i.MX6 CCM（时钟控制模块）模拟器
 * @details 用影子寄存器数组模拟 CCM：读返回影子值，写按掩码更新
 *          （掩码置位的位保持旧值），复位时恢复预置的复位值表。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC           "i.MX CCM Emulator"
#define MODULE_AUTHOR         "Jimmy Durand Wesolowski"
#define MODULE_LICENSE        "GPL"
#define MODULE_IPRIORITY      0
#define MODULE_INIT           imx_ccm_emulator_init
#define MODULE_EXIT           imx_ccm_emulator_exit

/** @name ANADIG DIGPROG 寄存器偏移
 * @{ */
#define ANADIG_DIGPROG        0x260
#define ANADIG_DIGPROG_IMX6SL 0x280
/** @} */

/**
 * @brief CCM 寄存器复位值表（按 4 字节寄存器号索引）
 */
static const uint32_t reg_reset[] = {
    /* 0x00 */
    0x040116FF, 0x00000000, 0x00000010, 0x00000100,
    /* 0x10 */
    0x00000000, 0x00018D00, 0x00020324, 0x00F00000,
    /* 0x20 */
    0x2B92F060, 0x00490B00, 0x0EC102C1, 0x000736C1,
    /* 0x30 */
    0x33F71F92, 0x0002A150, 0x0002A150, 0x00010841,
    /* 0x40 */
    0x00000000,                         /* RESERVED */
    0x00000000, 0x00000000, 0x00000000, /* RESERVED */
    /* 0x50 */
    0x00000000, /* RESERVED */
    0x00000079, 0x00000000, 0xFFFFFFFF,
    /* 0x60 */
    0x000A0001, 0x0000FE62, 0xFFFFFFFF, 0xFFFFFFFF,
    /* 0x70 */
    0xFC3FFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF,
    /* 0x80 */
    0xFFFFFFFF, 0x00000000, /* RESERVED */
    0xFFFFFFFF};

/**
 * @brief CCM 模拟器状态（typedef 别名 ccm_t）
 */
typedef struct ccm_t {
    uint32_t       regs[sizeof(reg_reset) / sizeof(reg_reset[0])]; /**< 影子寄存器数组 */
    /* Add reg masks? */
    vmm_spinlock_t lock;                                           /**< 寄存器访问自旋锁 */
} ccm_t;

/**
 * @brief CCM 寄存器读回调
 * @details 将字节偏移右移 2 位换算为寄存器号，在持锁下读取影子值。
 * @note 未校验 reg 是否越出 regs 数组范围。
 * @param edev 模拟设备实例指针（in：取其 private 状态）
 * @param offset 寄存器字节偏移（in）
 * @param dst 读取结果输出指针（out）
 * @param size 访问宽度（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_ccm_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    ccm_t   *ccm = edev->private;
    uint16_t reg = offset >> 2;

    vmm_spin_lock(&ccm->lock);
    *dst = ccm->regs[reg];
    vmm_spin_unlock(&ccm->lock);
    /* vmm_printf("i.MX CCM read at 0x%08x: 0x%08x\n", offset, *(uint32_t *)dst); */
    return VMM_OK;
}

/**
 * @brief CCM 寄存器写回调
 * @details 掩码语义为"保持位"：regmask 置 1 的位保留旧值，置 0 的位写入 regval。
 * @note 未校验 reg 是否越界，也未处理字节级写（整字更新）。
 * @param edev 模拟设备实例指针（in：取其 private 状态）
 * @param offset 寄存器字节偏移（in）
 * @param regmask 保持掩码（in：置 1 的位不变）
 * @param regval 待写入值（in）
 * @param size 访问宽度（未使用）
 * @return 恒为 VMM_OK
 */
static int imx_ccm_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regmask, uint32_t regval, uint32_t size)
{
    ccm_t   *ccm = edev->private;
    uint16_t reg = offset >> 2;

    /* vmm_printf("i.MX CCM write 0x%08x at 0x%08x, mask 0x%08x\n", */
    /*     regval, offset, regmask); */

    vmm_spin_lock(&ccm->lock);
    ccm->regs[reg] = (ccm->regs[reg] & regmask) | (regval & ~regmask);
    vmm_spin_unlock(&ccm->lock);

    return VMM_OK;
}

/**
 * @brief CCM 复位回调
 * @details 打印复位信息并在持锁下把影子寄存器恢复为 reg_reset 表内容。
 * @param edev 模拟设备实例指针（in：取其 private 状态）
 * @return 恒为 VMM_OK
 */
static int imx_ccm_emulator_reset(vmm_emulate_device_t *edev)
{
    ccm_t *ccm = edev->private;

    vmm_printf("i.MX CCM reset\n");
    vmm_spin_lock(&ccm->lock);
    memcpy(ccm->regs, reg_reset, sizeof(ccm->regs));
    vmm_spin_unlock(&ccm->lock);
    return VMM_OK;
}

/**
 * @brief CCM 设备探测回调
 * @details 分配 ccm_t，初始化影子寄存器为复位值表并初始化自旋锁。
 * @param guest 关联的客户机实例（未使用）
 * @param edev 模拟设备实例指针（out：绑定 private）
 * @param eid 匹配的设备树节点 ID（未使用）
 * @return 成功返回 VMM_OK；内存分配失败返回 VMM_ERR_NOMEM
 */
static int imx_ccm_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    ccm_t *ccm = NULL;

    ccm        = vmm_malloc(sizeof(ccm_t));

    if (NULL == ccm) {
        vmm_lerror(NULL, "CCM: Failed to allocate memory\n");
        return VMM_ERR_NOMEM;
    }

    edev->private = ccm;
    memcpy(ccm->regs, reg_reset, sizeof(ccm->regs));
    INIT_SPIN_LOCK(&ccm->lock);

    return VMM_OK;
}

/**
 * @brief CCM 设备移除回调
 * @note 释放 private 但未将其置空（edev->private 成为悬空指针）。
 * @param edev 模拟设备实例指针（in：释放其 private）
 * @return 恒为 VMM_OK
 */
static int imx_ccm_emulator_remove(vmm_emulate_device_t *edev)
{
    vmm_free(edev->private);
    return VMM_OK;
}

static struct vmm_device_tree_nodeid imx_ccm_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "fsl,imx6q-ccm",
     },
    {/* end of list */                   },
};

VMM_DECLARE_EMULATOR_SIMPLE(
    imx_ccm_emulator, "imx_ccm", imx_ccm_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, imx_ccm_emulator_probe, imx_ccm_emulator_remove,
    imx_ccm_emulator_reset, NULL, imx_ccm_emulator_read, imx_ccm_emulator_write);

/**
 * @brief 模块初始化：注册 CCM 模拟器
 * @return 返回 vmm_device_emulate_register_emulator() 的结果
 */
static int __init imx_ccm_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&imx_ccm_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit imx_ccm_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&imx_ccm_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
