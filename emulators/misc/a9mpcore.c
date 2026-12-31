/**
 * Copyright (c) 2012 Sukanto Ghosh.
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
 * @file a9mpcore.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief Cortex-A9 MPCore Private Memory Emulator.
 * @details This source file implements the private memory region present
 * in ARM Cortex-A9 MPCore
 *
 * The source has been adapted from QEMU hw/a9mpcore.c
 *
 * Cortex-A9MPCore internal peripheral emulation.
 *
 * Copyright (c) 2009 CodeSourcery.
 * Copyright (c) 2011 Linaro Limited.
 * Written by Paul Brook, Peter Maydell.
 *
 * The original code is licensed under the GPL.
 */

#include <emu/arm_mptimer_emulator.h>
#include <emu/gic_emulator.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "A9MPCore Private Region Emulator"
#define MODULE_AUTHOR    "Sukanto Ghosh"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      a9mpcore_emulator_init
#define MODULE_EXIT      a9mpcore_emulator_exit

/* Memory map (addresses are offsets from PERIPHBASE):
 *  0x0000-0x00ff -- Snoop Control Unit
 *  0x0100-0x01ff -- GIC CPU interface
 *  0x0200-0x02ff -- Global Timer
 *  0x0300-0x05ff -- nothing
 *  0x0600-0x06ff -- private timers and watchdogs
 *  0x0700-0x0fff -- nothing
 *  0x1000-0x1fff -- GIC Distributor
 *
 * We currently implement only the SCU and GIC portions.
 */

/**
 * @brief Cortex-A9 MPCore 私有内存区域状态
 *
 * @details 保存单个私有外设基址（PERIPHBASE）下 SCU、GIC、私有定时器
 *          等被模拟设备的运行态，并由全局自旋锁 `lock` 保护多 vcpu 并发
 *          访问。
 */
struct a9mp_priv_state {
    struct vmm_guest *guest;   /**< 所属客户机（Guest）实例 */
    vmm_spinlock_t    lock;    /**< 保护本结构的自旋锁 */

    /* Configuration */
    uint32_t num_cpu;          /**< 模拟的 CPU 核数 */

    /* Snoop Control Unit */
    uint32_t scu_control;      /**< SCU 控制寄存器（仅最低位有效） */
    uint32_t scu_status;       /**< SCU CPU 电源状态寄存器 */

    /* Private & Watchdog Timer Block */
    struct mptimer_state *mpt; /**< 私有定时器与看门狗状态 */

    /* GIC-state */
    struct gic_state *gic;     /**< 通用中断控制器状态 */
};

/**
 * @brief          读取 SCU（窥探控制单元）寄存器
 *
 * @details        按 32 位寄存器偏移返回 SCU 各寄存器值：0x00 控制、
 *                 0x04 配置（由核数动态生成）、0x08~0x0b CPU 电源状态
 *                 各字节。未实现/RAZ 的寄存器返回 0；其余偏移视为非法。
 *
 * @param[in]      s      SCU 所在私有内存状态
 * @param[in]      offset SCU 寄存器偏移（调用方已按 4 字节对齐）
 * @param[out]     dst    存放读取到的 32 位寄存器值
 *
 * @return         成功返回 VMM_OK；参数为空或偏移非法返回 VMM_ERR_FAIL
 */
static int a9_scu_read(struct a9mp_priv_state *s, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* Control */
            *dst = s->scu_control;
            break;

        case 0x04: /* Configuration */
            *dst = (((1 << s->num_cpu) - 1) << 4) | (s->num_cpu - 1);
            break;

        case 0x08: /* CPU Power Status */
            *dst = s->scu_status;
            break;

        case 0x09: /* CPU status.  */
            *dst = s->scu_status >> 8;
            break;

        case 0x0a: /* CPU status.  */
            *dst = s->scu_status >> 16;
            break;

        case 0x0b: /* CPU status.  */
            *dst = s->scu_status >> 24;
            break;

        case 0x0c: /* Invalidate All Registers In Secure State */
        case 0x40: /* Filtering Start Address Register */
        case 0x44: /* Filtering End Address Register */

        /* RAZ/WI, like an implementation with only one AXI master */
        case 0x50: /* SCU Access Control Register */
        case 0x54: /* SCU Non-secure Access Control Register */
            /* unimplemented, fall through */
            *dst = 0;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写入 SCU（窥探控制单元）寄存器
 *
 * @details        先将 src 中 src_mask 置位的部分清零（即 src_mask 标记
 *                 本次写不应影响的位），再按偏移更新对应寄存器：
 *                 0x00 控制仅保留最低位；0x08~0x0b 按字节位移更新 CPU
 *                 电源状态 scu_status；0x0c 失效操作及 0x40/0x44/0x50/0x54
 *                 等只读或未实现寄存器忽略写入；其余偏移视为非法。
 *
 * @param[in]      s        SCU 所在私有内存状态
 * @param[in]      offset   SCU 寄存器偏移（调用方已按 4 字节对齐）
 * @param[in]      src_mask 需保留（不修改）的位掩码
 * @param[in]      src      待写入的寄存器值
 *
 * @return         成功返回 VMM_OK；参数为空或偏移非法返回 VMM_ERR_FAIL
 */
static int a9_scu_write(struct a9mp_priv_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int      rc = VMM_OK;
    uint32_t shift;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    src = src & ~src_mask;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* Control */
            s->scu_control = src & 1;
            break;

        case 0x4: /* Configuration: RO */
            break;

        case 0x08:
        case 0x09:
        case 0x0A:
        case 0x0B: /* Power Control */
            shift = (offset - 0x8) * 8;
            s->scu_status &= ~(src_mask << shift);
            s->scu_status |= ((src & src_mask) << shift);
            break;

        case 0x0c: /* Invalidate All Registers In Secure State */
            /* no-op as we do not implement caches */
            break;

        case 0x40: /* Filtering Start Address Register */
        case 0x44: /* Filtering End Address Register */
            /* RAZ/WI, like an implementation with only one AXI master */
            break;

        case 0x50: /* SCU Access Control Register */
        case 0x54: /* SCU Non-secure Access Control Register */
            /* unimplemented, fall through */
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          按地址偏移路由私有内存区域的寄存器读取
 *
 * @details        依据 offset 落在 PERIPHBASE 下的哪段区间，将读请求
 *                 转发到对应设备：0x000~0x0ff 为 SCU，0x600~0x6ff 为
 *                 私有定时器与看门狗，其余转发到 GIC。
 *
 * @param[in]      s      私有内存状态
 * @param[in]      offset 相对于 PERIPHBASE 的字节偏移
 * @param[out]     dst    存放读取到的 32 位寄存器值
 *
 * @return         返回被转发设备读操作的执行结果（VMM_OK 或错误码）
 */
static int a9mpcore_reg_read(struct a9mp_priv_state *s, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    if (offset < 0x100) {
        /* Read SCU block */
        rc = a9_scu_read(s, offset & 0xFC, dst);
    } else if (offset >= 0x600 && offset < 0x700) {
        /* Read Private & Watchdog Timer blocks */
        rc = mptimer_reg_read(s->mpt, offset & 0xFC, dst);
    } else {
        /* Read GIC */
        rc = gic_reg_read(s->gic, offset, dst);
    }

    return rc;
}

/**
 * @brief          按地址偏移路由私有内存区域的寄存器写入
 *
 * @details        依据 offset 落在 PERIPHBASE 下的哪段区间，将写请求
 *                 转发到对应设备：0x000~0x0ff 为 SCU，0x600~0x6ff 为
 *                 私有定时器与看门狗，其余转发到 GIC。
 *
 * @param[in]      s       私有内存状态
 * @param[in]      offset  相对于 PERIPHBASE 的字节偏移
 * @param[in]      regmask 需保留（不修改）的位掩码
 * @param[in]      regval  待写入的寄存器值
 *
 * @return         返回被转发设备写操作的执行结果（VMM_OK 或错误码）
 */
static int a9mpcore_reg_write(struct a9mp_priv_state *s, uint32_t offset, uint32_t regmask, uint32_t regval)
{
    int rc = VMM_OK;

    if (offset < 0x100) {
        /* Write SCU */
        rc = a9_scu_write(s, offset & 0xFC, regmask, regval);
    } else if (offset >= 0x600 && offset < 0x700) {
        /* Write Private & Watchdog Timer blocks */
        rc = mptimer_reg_write(s->mpt, offset & 0xFC, regmask, regval);
    } else {
        /* Write GIC */
        rc = gic_reg_write(s->gic, offset, regmask, regval);
    }

    return rc;
}

/**
 * @brief          读取私有内存区域的 8 位设备内存
 *
 * @details        经 a9mpcore_reg_read 取得 32 位寄存器值后截取低 8 位；
 *                 仅在读成功时写回 dst。
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[out]     dst    存放读取到的 8 位值
 *
 * @return         成功返回 VMM_OK；底层读失败返回其错误码
 */
static int a9mpcore_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = a9mpcore_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          读取私有内存区域的 16 位设备内存
 *
 * @details        经 a9mpcore_reg_read 取得 32 位寄存器值后截取低 16 位；
 *                 仅在读成功时写回 dst。
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[out]     dst    存放读取到的 16 位值
 *
 * @return         成功返回 VMM_OK；底层读失败返回其错误码
 */
static int a9mpcore_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = a9mpcore_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          读取私有内存区域的 32 位设备内存
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[out]     dst    存放读取到的 32 位值
 *
 * @return         直接返回 a9mpcore_reg_read 的执行结果
 */
static int a9mpcore_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return a9mpcore_reg_read(edev->private, offset, dst);
}

/**
 * @brief          写入私有内存区域的 8 位设备内存
 *
 * @details        以掩码 0xFFFFFF00 调用 a9mpcore_reg_write，仅更新目标
 *                 寄存器的最低字节，保留高 3 字节不变。
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[in]      src    待写入的 8 位值
 *
 * @return         直接返回 a9mpcore_reg_write 的执行结果
 */
static int a9mpcore_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return a9mpcore_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          写入私有内存区域的 16 位设备内存
 *
 * @details        以掩码 0xFFFF0000 调用 a9mpcore_reg_write，仅更新目标
 *                 寄存器的低 16 位，保留高 16 位不变。
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[in]      src    待写入的 16 位值
 *
 * @return         直接返回 a9mpcore_reg_write 的执行结果
 */
static int a9mpcore_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return a9mpcore_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          写入私有内存区域的 32 位设备内存
 *
 * @details        以掩码 0x00000000 调用 a9mpcore_reg_write，整字写入，
 *                 不保留任何位。
 *
 * @param[in]      edev   被模拟设备实例
 * @param[in]      offset 相对于设备基址的字节偏移
 * @param[in]      src    待写入的 32 位值
 *
 * @return         直接返回 a9mpcore_reg_write 的执行结果
 */
static int a9mpcore_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return a9mpcore_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位私有内存模拟设备
 *
 * @details        将 SCU 控制与电源状态清零，并复位 GIC 与私有定时器/
 *                 看门狗状态。
 *
 * @param[in]      edev  被模拟设备实例（其 private 指向 a9mp_priv_state）
 *
 * @return         恒返回 VMM_OK
 */
static int a9mpcore_emulator_reset(vmm_emulate_device_t *edev)
{
    struct a9mp_priv_state *s = edev->private;

    /* Reset SCU state */
    s->scu_control            = 0;
    s->scu_status             = 0;

    /* Reset GIC state */
    gic_state_reset(s->gic);

    /* Reset Private & Watchdog Timer state */
    mptimer_state_reset(s->mpt);

    return VMM_OK;
}

/**
 * @brief          探测并初始化私有内存模拟设备
 *
 * @details        分配 a9mp_priv_state，按客户机 vcpu 数设置核数，从
 *                 设备树读取 parent_irq、timer_irq 及可选的 num_irq
 *                 （缺省为 96），据此分配私有定时器与 GIC（VEXPRESS 型）
 *                 状态，并把状态挂到 edev->private。任一子步骤失败时按
 *                 标签逐级回滚。
 *
 * @param[in]      guest  承载该设备的客户机实例
 * @param[in,out]  edev   被探测的模拟设备实例（成功后写入 private）
 * @param[in]      eid    匹配到的设备树节点 id（本函数未使用，节点经
 *                        edev->node 获取）
 *
 * @return         成功返回 VMM_OK；内存不足或设备树读取失败返回相应错误码
 */
static int a9mpcore_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                     rc = VMM_OK;
    struct a9mp_priv_state *s;
    uint32_t                parent_irq, num_irq, timer_irq[2];

    s = vmm_zalloc(sizeof(struct a9mp_priv_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto a9mp_probe_done;
    }

    s->num_cpu = guest->vcpu_count;

    rc         = vmm_device_tree_read_u32(edev->node, "parent_irq", &parent_irq);

    if (rc) {
        goto a9mp_probe_failed;
    }

    rc = vmm_device_tree_read_u32_array(edev->node, "timer_irq", timer_irq, array_size(timer_irq));

    if (rc) {
        goto a9mp_probe_failed;
    }

    /* Allocate and init MPT state */
    if (!(s->mpt = mptimer_state_alloc(guest, edev, s->num_cpu, 1000000, timer_irq[0], timer_irq[1]))) {
        rc = VMM_ERR_NOMEM;
        goto a9mp_probe_failed;
    }

    rc = vmm_device_tree_read_u32(edev->node, "num_irq", &num_irq);

    if (rc) {
        num_irq = 96;
        rc      = VMM_OK;
    }

    /* Allocate and init GIC state */
    if (!(s->gic = gic_state_alloc(edev->node->name, guest, GIC_TYPE_VEXPRESS, s->num_cpu, FALSE, 0, num_irq, parent_irq))) {
        rc = VMM_ERR_NOMEM;
        goto a9mp_gic_alloc_failed;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    edev->private = s;

    goto a9mp_probe_done;

a9mp_gic_alloc_failed:
    mptimer_state_free(s->mpt);

a9mp_probe_failed:
    vmm_free(s);

a9mp_probe_done:
    return rc;
}

/**
 * @brief          移除私有内存模拟设备并释放其状态
 *
 * @details        当 edev->private 非空时，释放 GIC 与私有定时器状态，
 *                 再释放 a9mp_priv_state 本身。
 *
 * @param[in]      edev  被移除的模拟设备实例
 *
 * @return         恒返回 VMM_OK
 */
static int a9mpcore_emulator_remove(vmm_emulate_device_t *edev)
{
    struct a9mp_priv_state *s = edev->private;

    if (s) {
        /* Remove GIC state */
        gic_state_free(s->gic);

        /* Remove MPtimer state */
        mptimer_state_free(s->mpt);

        vmm_free(s);
    }

    return VMM_OK;
}

static struct vmm_device_tree_nodeid a9mpcore_emuid_table[] = {
    {
     .type       = "misc",
     .compatible = "arm,a9mpcore",
     .data       = NULL,
     },
    {/* end of list */},
};

static vmm_emulator_t a9mpcore_emulator = {
    .name        = "a9mpcore",
    .match_table = a9mpcore_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = a9mpcore_emulator_probe,
    .read8       = a9mpcore_emulator_read8,
    .write8      = a9mpcore_emulator_write8,
    .read16      = a9mpcore_emulator_read16,
    .write16     = a9mpcore_emulator_write16,
    .read32      = a9mpcore_emulator_read32,
    .write32     = a9mpcore_emulator_write32,
    .reset       = a9mpcore_emulator_reset,
    .remove      = a9mpcore_emulator_remove,
};

/**
 * @brief          模块初始化：向模拟框架注册 a9mpcore 模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator 的执行结果
 */
static int __init a9mpcore_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&a9mpcore_emulator);
}

/**
 * @brief          模块退出：注销 A9 MPCore 私有外设模拟器
 *
 * @details        将 a9mpcore_emulator 从模拟设备_emulator 链表摘除，
 *                 注销结果未向上传递；由 VMM_DECLARE_MODULE 的 MODULE_EXIT 引用。
 */
static void __exit a9mpcore_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&a9mpcore_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
