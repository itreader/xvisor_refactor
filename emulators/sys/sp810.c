/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file sp810.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief PrimeCell SP810 系统控制器模拟器
 *
 * @details 本模拟器实现 ARM PrimeCell SP810 系统控制器的 SYSCTRL
 *          寄存器（偏移 0x00），按字节/半字/整字读写并以自旋锁保护。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "SP810 Serial Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      sp810_emulator_init
#define MODULE_EXIT      sp810_emulator_exit

/**
 * @brief SP810 模拟器运行状态
 *
 * @details 仅维护 SYSCTRL 一个寄存器，由自旋锁保护多 vcpu 并发访问。
 */
struct sp810_state {
    struct vmm_guest *guest;   /**< 所属客户机（Guest）实例（当前仅记录，未使用） */
    vmm_spinlock_t    lock;    /**< 保护本结构的自旋锁 */
    uint32_t          sysctrl; /**< SYSCTRL 系统控制寄存器 */
};

/**
 * @brief          读取 SP810 寄存器
 *
 * @details        以 s->lock 保护访问。offset 在 0xfe0~0xfff 区间视为
 *                 PrimeCell ID 寄存器：SP810 应返回何种 ID 尚不明确，
 *                 当前返回 0（对 Linux 可用）。其余 offset 按 offset>>2
 *                 选择寄存器：0 号即 SYSCTRL；其他偏移读失败且不写
 *                 *dst。
 *
 * @param[in]      s      SP810 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    成功时存放读到的 32 位寄存器值
 *
 * @return         成功返回 VMM_OK；offset 不是已实现寄存器返回
 *                 VMM_ERR_FAIL
 */
static int sp810_reg_read(struct sp810_state *s, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    if (offset >= 0xfe0 && offset < 0x1000) {
        /* it is not clear what ID shall be returned by the sp810 */
        /* for now we return 0. It seems to work for linux */
        *dst = 0;
    } else {
        switch (offset >> 2) {
            case 0x00: /* SYSCTRL */
                *dst = s->sysctrl;
                break;

            default:
                rc = VMM_ERR_FAIL;
                break;
        }
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写入 SP810 寄存器
 *
 * @details        以 s->lock 保护访问，按 offset>>2 选择寄存器：仅
 *                 0 号 SYSCTRL 可写，更新方式为
 *                 sysctrl = (sysctrl & regmask) | regval，即 regmask
 *                 标记本次写入需保留的旧值位（由不同宽度的写接口
 *                 生成）。其余偏移写失败。
 *
 * @param[in]      s       SP810 状态
 * @param[in]      offset  寄存器字节偏移
 * @param[in]      regmask 旧值保留掩码（置 1 的位保留旧值）
 * @param[in]      regval  写入值（仅置位对应新值位）
 *
 * @return         成功返回 VMM_OK；offset 不是已实现寄存器返回
 *                 VMM_ERR_FAIL
 */
static int sp810_reg_write(struct sp810_state *s, uint32_t offset, uint32_t regmask, uint32_t regval)
{
    int rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    switch (offset >> 2) {
        case 0x00: /* SYSCTRL */
            s->sysctrl &= regmask;
            s->sysctrl |= regval;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          MMIO 字节读入口
 *
 * @details        经 sp810_reg_read() 读取 32 位寄存器值后截取低 8 位
 *                 存入 *dst；读失败时不修改 *dst。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    存放读取到的 8 位值
 *
 * @return         成功返回 VMM_OK；寄存器读失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = sp810_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          MMIO 半字读入口
 *
 * @details        经 sp810_reg_read() 读取 32 位寄存器值后截取低 16 位
 *                 存入 *dst；读失败时不修改 *dst。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    存放读取到的 16 位值
 *
 * @return         成功返回 VMM_OK；寄存器读失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = sp810_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          MMIO 整字读入口
 *
 * @details        直接转发到 sp810_reg_read()。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    存放读取到的 32 位值
 *
 * @return         成功返回 VMM_OK；寄存器读失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return sp810_reg_read(edev->private, offset, dst);
}

/**
 * @brief          MMIO 字节写入口
 *
 * @details        调用 sp810_reg_write()，保留掩码 0xFFFFFF00：仅更新
 *                 SYSCTRL 的低 8 位。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 8 位值
 *
 * @return         成功返回 VMM_OK；寄存器写失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return sp810_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          MMIO 半字写入口
 *
 * @details        调用 sp810_reg_write()，保留掩码 0xFFFF0000：仅更新
 *                 SYSCTRL 的低 16 位。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 16 位值
 *
 * @return         成功返回 VMM_OK；寄存器写失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return sp810_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          MMIO 整字写入口
 *
 * @details        调用 sp810_reg_write()，保留掩码 0x00000000：整体
 *                 重写 SYSCTRL 寄存器。
 *
 * @param[in]      edev   模拟器设备实例（private 字段为 SP810 状态）
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 32 位值
 *
 * @return         成功返回 VMM_OK；寄存器写失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return sp810_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位 SP810 设备
 *
 * @details        加锁后将 SYSCTRL 清零。
 *
 * @param[in,out]  edev 模拟器设备实例（private 字段为 SP810 状态）
 *
 * @return         固定返回 VMM_OK
 */
static int sp810_emulator_reset(vmm_emulate_device_t *edev)
{
    struct sp810_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->sysctrl = 0;

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief          探测并初始化 SP810 设备
 *
 * @details        分配并清零 SP810 状态，记录 guest、初始化自旋锁，
 *                 并将状态挂到 edev->private。
 *
 * @param[in]      guest 客户机实例
 * @param[in,out]  edev  模拟器设备实例；成功时 private 字段被设置
 * @param[in]      eid   匹配到的设备树节点标识（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；内存分配失败返回 VMM_ERR_FAIL
 */
static int sp810_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    struct sp810_state *s;

    s = vmm_zalloc(sizeof(struct sp810_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto sp810_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    edev->private = s;

sp810_emulator_probe_done:
    return rc;
}

/**
 * @brief          移除 SP810 设备并释放状态
 *
 * @param[in,out]  edev 模拟器设备实例；private 非空时释放并置空
 *
 * @return         固定返回 VMM_OK（即使状态为空）
 */
static int sp810_emulator_remove(vmm_emulate_device_t *edev)
{
    struct sp810_state *s = edev->private;

    if (s) {
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

static struct vmm_device_tree_nodeid sp810_emuid_table[] = {
    {
     .type       = "sys",
     .compatible = "primecell,sp810",
     },
    {/* end of list */                  },
};

static vmm_emulator_t sp810_emulator = {
    .name        = "sp810",
    .match_table = sp810_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = sp810_emulator_probe,
    .read8       = sp810_emulator_read8,
    .write8      = sp810_emulator_write8,
    .read16      = sp810_emulator_read16,
    .write16     = sp810_emulator_write16,
    .read32      = sp810_emulator_read32,
    .write32     = sp810_emulator_write32,
    .reset       = sp810_emulator_reset,
    .remove      = sp810_emulator_remove,
};

/**
 * @brief          模块初始化：注册 SP810 模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator() 的结果，
 *                 成功为 VMM_OK
 */
static int __init sp810_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&sp810_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sp810_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&sp810_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
