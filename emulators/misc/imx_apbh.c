/**
 * Copyright (c) 2016 Open Wide
 *               2016 Institut de Recherche Technologique SystemX
 *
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
 * @file imx_apbh.c
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief AHB-to-APBH 桥（含 DMA）模拟器
 * @details 以设备模拟方式向客户机呈现 Freescale i.MX28/i.MX6 系列的
 *          APBH 桥：仅维护 CTRL0~CTRL3 四个 DMA 通道控制寄存器，其余
 *          寄存器（硬件版本、通道状态等）返回硬编码常量，未识别的偏移
 *          读回 0 并打印告警、写操作直接忽略。所有寄存器访问由一把自旋
 *          锁保护，用于适配多 vcpu 并发访问。
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "APBH-Bridge-DMA Emulator"
#define MODULE_AUTHOR    "Jean Guyomarc'h"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      apbh_emulator_init
#define MODULE_EXIT      apbh_emulator_exit

/** @brief 本模拟器建模的 APBH 通道控制寄存器个数（CTRL0~CTRL3） */
#define CTRL0_NB         4

/**
 * @brief APBH 桥模拟器状态
 *
 * @details 只保存 DMA 通道控制寄存器数组与保护它的自旋锁；其余寄存器
 *          （版本、通道状态等）均为硬编码常量，不落状态。
 * @note    源码原注释称"仅使用 ctrl0"，实际偏移 0x000~0x00C 会读写
 *          ctrl[] 的全部 4 个元素，且复位值相同。
 */
struct apbh_state {
    uint32_t       ctrl[CTRL0_NB]; /**< CTRL0~CTRL3 通道控制寄存器，对应偏移 0x000~0x00C */

    vmm_spinlock_t lock;           /**< 保护 ctrl[] 的自旋锁 */
};

/**
 * @brief          获取 APBH 状态锁
 *
 * @param[in,out]  s  APBH 桥状态，其 lock 字段被加锁
 */
static inline void _lock(struct apbh_state *s)
{
    vmm_spin_lock(&s->lock);
}

/**
 * @brief          释放 APBH 状态锁
 *
 * @param[in,out]  s  APBH 桥状态，其 lock 字段被解锁
 */
static inline void _unlock(struct apbh_state *s)
{
    vmm_spin_unlock(&s->lock);
}

/**
 * @brief          按偏移读取 APBH 桥寄存器
 *
 * @details        依据 offset 返回：
 *                 - 0x000~0x00C：ctrl[offset>>2]，即 CTRL0~CTRL3 通道控制寄存器；
 *                 - 0x050：只读状态寄存器，恒为 0x00555555；
 *                 - 0x800：硬件版本寄存器，恒为 0x03010000；
 *                 - 0x150 及其后每隔 0x70 的地址（各 DMA 通道寄存器块首）：
 *                   恒为 0x00A00000；
 *                 - 其他偏移：打印告警后 dst 置 0。
 *                 以上常量均不支持写回，读出值与 guest 实际写入无关。
 *
 * @param[in]      edev   模拟设备实例，edev->private 指向 APBH 状态
 * @param[in]      offset 设备窗口内的字节偏移
 * @param[out]     dst    存放读取到的 32 位寄存器值
 * @param[in]      size   本次访问宽度（本实现未使用）
 *
 * @return         恒为 VMM_OK（包括访问未建模寄存器的情形）
 */
static int apbh_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    struct apbh_state *s   = edev->private;
    const uint32_t     idx = offset >> 2;

    _lock(s);

    if (offset <= 0x00C) {
        *dst = s->ctrl[idx];
    } else if (offset == 0x800) {
        *dst = 0x03010000;
    } else if (offset == 0x050) {
        *dst = 0x00555555;
    } else if ((offset >= 0x150) && (umod64((offset - 0x150), 0x70) == 0)) {
        *dst = 0x00A00000;
    } else {
        vmm_lwarning("APBH", "reading from an unhanded register: %" PRIPADDR "\n", offset);
        *dst = 0x00000000;
    }

    _unlock(s);

    return VMM_OK;
}

/**
 * @brief          按偏移写入 APBH 桥寄存器
 *
 * @details        仅 0x000~0x00C 区间有效，在持锁保护下把 ctrl[offset>>2]
 *                 整字改写为 regval；其余偏移打印告警并忽略写入。
 *
 * @param[in]      edev   模拟设备实例，edev->private 指向 APBH 状态
 * @param[in]      offset 设备窗口内的字节偏移
 * @param[in]      regval 待写入的 32 位寄存器值
 * @param[in]      mask   位掩码（本实现未使用，写入不受掩码约束）
 * @param[in]      size   本次访问宽度（本实现未使用）
 *
 * @return         恒为 VMM_OK
 */
static int apbh_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t regval, uint32_t mask, uint32_t size)
{
    struct apbh_state *s   = edev->private;
    const uint32_t     idx = offset >> 2;

    _lock(s);

    if (offset <= 0x00C) {
        s->ctrl[idx] = regval;
    } else {
        vmm_lwarning("APBH", "writing in unhandled register: %" PRIPADDR "\n", offset);
    }

    _unlock(s);

    return VMM_OK;
}

/**
 * @brief          将通道控制寄存器恢复为复位值
 *
 * @details        CTRL0~CTRL3 全部写成 0xE0000000（即所有通道保持复位
 *                 状态），不改动自旋锁。
 *
 * @param[in,out]  s  待复位的 APBH 桥状态
 *
 * @note           本函数不加锁，需由调用方持有 s->lock。
 */
static void _reset(struct apbh_state *s)
{
    uint32_t i;

    for (i = 0; i < CTRL0_NB; ++i) {
        s->ctrl[i] = 0xE0000000;
    }
}

/**
 * @brief          复位 APBH 桥模拟设备
 *
 * @details        持锁调用 _reset() 将 CTRL0~CTRL3 恢复复位值。
 *
 * @param[in]      edev  模拟设备实例，edev->private 指向 APBH 状态
 *
 * @return         恒为 VMM_OK
 *
 * @note           未校验 edev->private 是否为 NULL，须在 probe 成功后调用。
 */
static int apbh_emulator_reset(vmm_emulate_device_t *edev)
{
    struct apbh_state *s = edev->private;

    _lock(s);
    _reset(s);
    _unlock(s);

    return VMM_OK;
}

/**
 * @brief          探测 APBH 桥模拟设备
 *
 * @details        分配状态结构，先把通道控制寄存器置为复位值，再初始化
 *                 自旋锁，最后把状态挂到 edev->private。
 *
 * @param[in]      guest  拥有该设备的客户机（本实现未使用）
 * @param[in,out]  edev   模拟设备实例，成功后 private 指向新建状态
 * @param[in]      eid    命中的设备树匹配项（本实现未使用）
 *
 * @return         成功返回 VMM_OK；内存分配失败返回 VMM_ERR_NOMEM
 */
static int apbh_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    struct apbh_state *s;
    int                rc = VMM_OK;

    s                     = vmm_zalloc(sizeof(*s));

    if (NULL == s) {
        vmm_lerror("APBH", "failed to allocate memory");
        rc = VMM_ERR_NOMEM;
        goto end;
    }

    _reset(s);
    INIT_SPIN_LOCK(&(s->lock));
    edev->private = s;
end:
    return rc;
}

/**
 * @brief          移除 APBH 桥模拟设备
 *
 * @details        释放 probe 分配的状态结构，并把 edev->private 清空。
 *
 * @param[in,out]  edev  模拟设备实例
 *
 * @return         恒为 VMM_OK
 */
static int apbh_emulator_remove(vmm_emulate_device_t *edev)
{
    struct apbh_state *s = edev->private;
    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief 设备树匹配表：以 type="misc" 且 compatible="fsl,imx6q-dma-apbh" 命中本模拟器 */
static struct vmm_device_tree_nodeid apbh_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "fsl,imx6q-dma-apbh",
     },
    {/* 列表结束 */                   },
};

/**
 * @brief APBH 桥模拟器对象：由 VMM_DECLARE_EMULATOR_SIMPLE 生成，
 *        声明名称、匹配表、小端字节序及读写/探测/复位/移除回调
 */
VMM_DECLARE_EMULATOR_SIMPLE(
    apbh_emulator, "apbh-bridge-dma", apbh_emuid_table, VMM_DEVICE_EMULATE_NATIVE_ENDIAN, apbh_emulator_probe, apbh_emulator_remove,
    apbh_emulator_reset, NULL, apbh_emulator_read, apbh_emulator_write);

/**
 * @brief          模块初始化：向设备模拟框架注册 APBH 桥模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码
 */
static int __init apbh_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&apbh_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit apbh_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&apbh_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
