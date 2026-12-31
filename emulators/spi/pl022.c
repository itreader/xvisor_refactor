/**
 * Copyright (c) 2017 Chaitanya Dhere.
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
 * @file pl022.c
 * @author Chaitanya Dhere (chaitanyadhere1@gmail.comw)
 * @brief ARM PrimeCell PL022 SSP（同步串口子系统）模拟器
 * @details 模拟 PL022 的控制寄存器（CR0/CR1）、状态寄存器（SR）、中断
 *          屏蔽/原始状态寄存器以及 8 深度收发 FIFO，并通过虚拟 SPI 主机
 *          （vspihost）后端与实际从机交换数据。
 *
 * The source has been largely adapted from QEMU 2.8.xx hw/pl022.c
 *
 * Arm PrimeCell PL022 SSP
 *
 * Copyright (c) 2006 CodeSourcery.
 * Written by Paul Brook
 * The original code is licensed under the GPL.
 */

#include <vio/vmm_vspi.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "PL022 Serial Emulator"
#define MODULE_AUTHOR    "Chaitanya Dhere"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_VSPI_IPRIORITY + 1)
#define MODULE_INIT      pl022_emulator_init
#define MODULE_EXIT      pl022_emulator_exit

/** @name CR1 控制寄存器位定义
 *  @{
 */
#define PL022_CR1_LBM    0x01 /**< 环回（Loopback）模式使能 */
#define PL022_CR1_SSE    0x02 /**< 同步串口子系统使能 */
#define PL022_CR1_MS     0x04 /**< 主从选择：1 为从机模式（未实现） */
#define PL022_CR1_SDO    0x08 /**< 从机数据输出禁用 */
/** @} */

/** @name SR 状态寄存器位定义
 *  @{
 */
#define PL022_SR_TFE     0x01 /**< 发送 FIFO 为空 */
#define PL022_SR_TNF     0x02 /**< 发送 FIFO 非满 */
#define PL022_SR_RNE     0x04 /**< 接收 FIFO 非空 */
#define PL022_SR_RFF     0x08 /**< 接收 FIFO 为满 */
#define PL022_SR_BSY     0x10 /**< 收发进行中（忙） */
/** @} */

/** @name 中断状态（RIS/MIS）与中断屏蔽（IMSC）位定义
 *  @{
 */
#define PL022_INT_ROR    0x01 /**< 接收覆盖中断 */
#define PL022_INT_RT     0x04 /**< 接收超时中断 */
#define PL022_INT_RX     0x04 /**< 接收中断（注意：与 RT 取值相同） */
#define PL022_INT_TX     0x08 /**< 发送中断 */
/** @} */

/**
 * @brief PL022 模拟器设备状态
 */
struct pl022_state {
    struct vmm_guest *guest;   /**< 所属客户机 */
    vmm_spinlock_t    lock;    /**< 保护寄存器与 FIFO 的自旋锁 */

    uint32_t cr0;              /**< 控制寄存器 0：数据格式与位宽 */
    uint32_t cr1;              /**< 控制寄存器 1：使能与模式 */
    uint32_t bitmask;          /**< 由 CR0 低 4 位换算的数据位宽掩码 */
    uint32_t sr;               /**< 状态寄存器 */
    uint32_t cpsr;             /**< 时钟分频预分频计数器（仅保留低 8 位） */
    uint32_t is;               /**< 原始中断状态（RIS） */
    uint32_t im;               /**< 中断屏蔽/使能（IMSC） */
    /* The FIFO head points to the next empty entry. */
    int      tx_fifo_head;     /**< 发送 FIFO 写指针（下一个空槽） */
    int      rx_fifo_head;     /**< 接收 FIFO 写指针（下一个空槽） */
    int      tx_fifo_len;      /**< 发送 FIFO 当前数据长度 */
    int      rx_fifo_len;      /**< 接收 FIFO 当前数据长度 */
    uint16_t tx_fifo[8];       /**< 发送 FIFO（深度 8） */
    uint16_t rx_fifo[8];       /**< 接收 FIFO（深度 8） */
    uint32_t irq;              /**< 客户机中断号 */
    int      int_level;        /**< 当前中断电平位图 */
    int      int_enabled;      /**< 中断使能位图 */
    uint8_t  id[8];            /**< 外设 ID/版本 ID 字节（0xFE0~0xFFC） */

    vmm_virtual_spi_host_t *vsh; /**< 挂接的虚拟 SPI 主机后端 */
};

/** @brief PL022 默认外设/版本 ID（PPMID0~3、PPPID0~3 小端序） */
static uint32_t pl022_id[8] = {0x22, 0x10, 0x04, 0x00, 0x0d, 0xf0, 0x05, 0xb1};

/**
 * @brief          按中断电平与使能位驱动 PL022 的 IRQ 线
 *
 * @param[in]      s        PL022 状态指针
 * @param[in]      level    当前中断电平位图
 * @param[in]      enabled  中断使能位图
 *
 * @details        level 与 enabled 按位与非零时拉高中断，否则拉低。
 *
 * @note           调用前必须持有 s->lock
 */
static void __pl022_set_irq(struct pl022_state *s, uint32_t level, uint32_t enabled)
{
    if (level & enabled) {
        vmm_device_emulate_emulate_irq(s->guest, s->irq, 1);
    } else {
        vmm_device_emulate_emulate_irq(s->guest, s->irq, 0);
    }
}

/**
 * @brief          根据收发 FIFO 长度重算 SR/IS 并刷新中断
 *
 * @param[in]      s  PL022 状态指针
 *
 * @details        先重建 SR：TX 空置 TFE、TX 非满置 TNF、RX 非空置 RNE、
 *                 RX 满置 RFF、TX 非空置 BSY；再重建 IS：RX FIFO 深度
 *                 达到 4 置接收中断、TX FIFO 深度不大于 4 置发送中断，
 *                 命中任一条件即调用 __pl022_set_irq 更新中断线。
 *
 * @note           调用前必须持有 s->lock
 *
 * @note           两个条件同时命中时后判的 TX 会覆盖 int_level 与
 *                 level/enabled；未命中任何条件时 level/enabled 保持 0，
 *                 即 set_irq 不会误触发
 */
static void __pl022_update(struct pl022_state *s)
{
    bool     set_irq = FALSE;
    uint32_t level = 0, enabled = 0;

    s->sr = 0;

    if (s->tx_fifo_len == 0) {
        s->sr |= PL022_SR_TFE;
    }

    if (s->tx_fifo_len != 8) {
        s->sr |= PL022_SR_TNF;
        set_irq = TRUE;
    }

    if (s->rx_fifo_len != 0) {
        s->sr |= PL022_SR_RNE;
        set_irq = TRUE;
    }

    if (s->rx_fifo_len == 8) {
        s->sr |= PL022_SR_RFF;
    }

    if (s->tx_fifo_len) {
        s->sr |= PL022_SR_BSY;
    }

    s->is = 0;

    if (s->rx_fifo_len >= 4) {
        s->is |= PL022_INT_RX;
        set_irq      = TRUE;
        s->int_level = PL022_INT_RX;
        level        = s->int_level;
        enabled      = s->int_enabled;
    }

    if (s->tx_fifo_len <= 4) {
        s->is |= PL022_INT_TX;
        set_irq      = TRUE;
        s->int_level = PL022_INT_TX;
        level        = s->int_level;
        enabled      = s->int_enabled;
    }

    if (set_irq) {
        __pl022_set_irq(s, level, enabled);
    }
}

/**
 * @brief          虚拟 SPI 主机的数据搬移回调
 *
 * @param[in]      vsh      虚拟 SPI 主机指针（当前未直接使用）
 * @param[in,out]  private  指向 pl022_state 的私有数据
 *
 * @details        仅当 CR1 的 SSE 使能时执行搬移：逐个取出 TX FIFO
 *                 中的数据，环回模式（LBM）下原样回送，否则调用
 *                 vmm_vspihost_xfer_data 与从机交换；回读值按 bitmask
 *                 截断后压入 RX FIFO。RX FIFO 满时停止搬移以免覆盖
 *                 （不模拟线路速率）。结束时刷新状态与中断。
 *
 * @note           调用从机传输接口期间会临时释放自旋锁
 */
static void pl022_xfer(vmm_virtual_spi_host_t *vsh, void *private)
{
    uint32_t            val;
    int                 i, o;
    irq_flags_t         flags;
    struct pl022_state *s = private;

    vmm_spin_lock_irq_save(&s->lock, flags);

    if ((s->cr1 & PL022_CR1_SSE) == 0) {
        __pl022_update(s);
        vmm_spin_unlock_irq_restore(&s->lock, flags);
        return;
    }

    i = (s->tx_fifo_head - s->tx_fifo_len) & 7;
    o = s->rx_fifo_head;

    /* ??? We do not emulate the line speed.
    This may break some applications. The are two problematic cases:
    (a) A driver feeds data into the TX FIFO until it is full,
    and only then drains the RX FIFO. On real hardware the CPU can
    feed data fast enough that the RX fifo never gets chance to overflow.
    (b) A driver transmits data, deliberately allowing the RX FIFO to
    overflow because it ignores the RX data anyway.

    We choose to support (a) by stalling the transmit engine if it would
    cause the RX FIFO to overflow. In practice much transmit-only code
    falls into (a) because it flushes the RX FIFO to determine when
    the transfer has completed. */
    while (s->tx_fifo_len && s->rx_fifo_len < 8) {
        val = s->tx_fifo[i];

        if (s->cr1 & PL022_CR1_LBM) {
            /* Loopback mode. */
        } else {
            vmm_spin_unlock_irq_restore(&s->lock, flags);
            val = vmm_vspihost_xfer_data(s->vsh, 0, val);
            vmm_spin_lock_irq_save(&s->lock, flags);
        }

        s->rx_fifo[o] = val & s->bitmask;
        i             = (i + 1) & 7;
        o             = (o + 1) & 7;
        s->tx_fifo_len--;
        s->rx_fifo_len++;
    }

    s->rx_fifo_head = o;

    __pl022_update(s);

    vmm_spin_unlock_irq_restore(&s->lock, flags);
}

/**
 * @brief          读取 PL022 寄存器
 *
 * @param[in]      s       PL022 状态指针
 * @param[in]      offset  寄存器偏移：0x00 CR0、0x04 CR1、0x08 DR、
 *                         0x0c SR、0x10 CPSR、0x14 IMSC、0x18 RIS、
 *                         0x1c MIS、0x20 DMACR，0xfe0~0xfff 为外设 ID 区
 * @param[out]     dst     读出的寄存器值
 *
 * @return         成功返回 VMM_OK，非法偏移返回 VMM_ERR_FAIL；
 *                 返回类型虽为 uint64_t，但取值为 int 错误码
 *
 * @details        读 DR 会从接收 FIFO 弹出一项数据并调度一次传输，
 *                 FIFO 空时读出 0；MIS 为 im 与 is 的按位与；ID 区按
 *                 (offset - 0xfe0) >> 2 索引取 id 数组。
 *
 * @note           DMACR 未实现，读 0x20 时不写 *dst（保持调用者旧值）
 */
static uint64_t pl022_read(struct pl022_state *s, uint32_t offset, uint32_t *dst)
{
    int val, rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* CR0 */
            *dst = s->cr0;
            break;

        case 0x04: /* CR1 */
            *dst = s->cr1;
            break;

        case 0x08: /* DR */
            if (s->rx_fifo_len) {
                val = s->rx_fifo[(s->rx_fifo_head - s->rx_fifo_len) & 7];
                s->rx_fifo_len--;
                vmm_vspihost_schedule_xfer(s->vsh);
            } else {
                val = 0;
            }

            *dst = val;
            break;

        case 0x0c: /* SR */
            *dst = s->sr;
            break;

        case 0x10: /* CPSR */
            *dst = s->cpsr;
            break;

        case 0x14: /* IMSC */
            *dst = s->im;
            break;

        case 0x18: /* RIS */
            *dst = s->is;
            break;

        case 0x1c: /* MIS */
            *dst = s->im & s->is;
            break;

        case 0x20: /* DMACR */
            /* Not implemented. */
            break;

        default:
            if (offset >= 0xfe0 && offset < 0x1000) {
                *dst = s->id[(offset - 0xfe0) >> 2];
            } else {
                rc = VMM_ERR_FAIL;
            }

            break;
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写入 PL022 寄存器
 *
 * @param[in]      s       PL022 状态指针
 * @param[in]      offset  寄存器偏移（0x00 CR0、0x04 CR1、0x08 DR、
 *                         0x10 CPSR、0x14 IMSC、0x20 DMACR）
 * @param[in]      value   上层按字节宽度传入的掩码/旧值参数，仅 IMSC
 *                         分支参与 int_enabled 的合并计算
 * @param[in]      src     本次实际写入的寄存器值
 *
 * @return         始终返回 VMM_OK（default 分支也返回 VMM_OK）
 *
 * @details        CR0 用低 4 位换算数据位宽掩码 bitmask；CR1 更新使能
 *                 与模式，LBM 置位时补写 bit0，随后调度一次传输；DR 在
 *                 TX FIFO 非满时按 bitmask 截断入队（满则丢弃）；CPSR
 *                 仅保留低 8 位且忽略分频作用；IMSC 写 im 并按 src 掩码
 *                 合并新旧中断使能位后刷新中断；DMACR 未实现。
 */
static int pl022_write(struct pl022_state *s, uint32_t offset, uint32_t value, uint32_t src)
{
    int rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case 0x00: /* CR0 */
            s->cr0     = src;
            /* Clock rate and format are ignored. */
            s->bitmask = (1 << ((src & 15) + 1)) - 1;
            break;

        case 0x04: /* CR1 */
            s->cr1 = src;

            if (s->cr1 & PL022_CR1_LBM) {
                s->cr1 |= 0x01;
            }

            if ((s->cr1 & (PL022_CR1_MS | PL022_CR1_SSE)) == (PL022_CR1_MS | PL022_CR1_SSE)) {
                /* SPI Slave not implemented */
            }

            s->int_level |= PL022_INT_TX;
            vmm_vspihost_schedule_xfer(s->vsh);
            break;

        case 0x08: /* DR */
            if (s->tx_fifo_len < 8) {
                s->tx_fifo[s->tx_fifo_head] = src & s->bitmask;
                s->tx_fifo_head             = (s->tx_fifo_head + 1) & 7;
                s->tx_fifo_len++;
                vmm_vspihost_schedule_xfer(s->vsh);
            }

            break;

        case 0x10: /* CPSR */
            /* Prescaler. Ignored. */
            s->cpsr = src & 0xff;
            break;

        case 0x14: /* IMSC */
            s->im          = src;
            s->int_enabled = (s->int_enabled & src) | (value & ~src);
            __pl022_update(s);
            break;

        case 0x20: /* DMACR */
            if (src) {
                /*Not implemented */
            }

            break;

        default:
            rc = VMM_OK;
            break;
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          PL022 设备复位：清空收发 FIFO 并恢复初始状态
 *
 * @param[in]      edev  模拟设备指针，其 private 为 pl022_state
 *
 * @return         始终返回 VMM_OK
 *
 * @details        复位后 rx/tx FIFO 长度清零、im=0、is=INT_TX、
 *                 sr=TFE|TNF。
 */
static int pl022_emulator_reset(vmm_emulate_device_t *edev)
{
    struct pl022_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->rx_fifo_len = 0;
    s->tx_fifo_len = 0;
    s->im          = 0;
    s->is          = PL022_INT_TX;
    s->sr          = PL022_SR_TFE | PL022_SR_TNF;

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief          以 8 位宽度读取 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[out]     dst     读出的寄存器值低 8 位
 *
 * @return         pl022_read 的返回码；成功时 *dst 被更新，失败时不变
 */
static int pl022_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl022_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          以 8 位宽度写入 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[in]      src     写入的 8 位数据
 *
 * @return         pl022_write 的返回码（恒为 VMM_OK）
 */
static int pl022_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl022_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          以 16 位宽度读取 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[out]     dst     读出的寄存器值低 16 位
 *
 * @return         pl022_read 的返回码；成功时 *dst 被更新，失败时不变
 */
static int pl022_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl022_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          以 32 位宽度读取 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[out]     dst     读出的 32 位寄存器值（直接透传）
 *
 * @return         pl022_read 的返回码
 */
static int pl022_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl022_read(edev->private, offset, dst);
}

/**
 * @brief          以 16 位宽度写入 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[in]      src     写入的 16 位数据
 *
 * @return         pl022_write 的返回码（恒为 VMM_OK）
 */
static int pl022_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl022_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          以 32 位宽度写入 PL022 寄存器
 *
 * @param[in]      edev    模拟设备指针，其 private 为 pl022_state
 * @param[in]      offset  寄存器偏移
 * @param[in]      src     写入的 32 位数据
 *
 * @return         pl022_write 的返回码（恒为 VMM_OK）
 */
static int pl022_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl022_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          PL022 模拟器设备探测与初始化
 *
 * @param[in]      guest  客户机指针
 * @param[in,out]  edev   模拟设备；成功后其 private 指向新建状态
 * @param[in]      eid    设备树匹配项；其 data 非空时覆盖 8 字节外设 ID
 *
 * @return         成功返回 VMM_OK；状态分配失败、设备树中断号读取失败
 *                 或虚拟 SPI 主机创建失败时返回错误码并释放已分配状态
 *
 * @details        初始化自旋锁，从设备树 interrupts 属性读取中断号，
 *                 并以 pl022_xfer 为搬移回调创建虚拟 SPI 主机。
 */
static int pl022_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    struct pl022_state *s;

    s = vmm_zalloc(sizeof(struct pl022_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto pl022_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    if (eid->data) {
        s->id[0] = ((uint32_t *)eid->data)[0];
        s->id[1] = ((uint32_t *)eid->data)[1];
        s->id[2] = ((uint32_t *)eid->data)[2];
        s->id[3] = ((uint32_t *)eid->data)[3];
        s->id[4] = ((uint32_t *)eid->data)[4];
        s->id[5] = ((uint32_t *)eid->data)[5];
        s->id[6] = ((uint32_t *)eid->data)[6];
        s->id[7] = ((uint32_t *)eid->data)[7];
    }

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        goto pl022_emulator_probe_freestate_fail;
    }

    s->vsh = vmm_vspihost_create(guest->name, edev, pl022_xfer, 1, s);

    if (!s->vsh) {
        rc = VMM_ERR_FAIL;
        goto pl022_emulator_probe_freestate_fail;
    }

    edev->private = s;

    goto pl022_emulator_probe_done;

pl022_emulator_probe_freestate_fail:
    vmm_free(s);
pl022_emulator_probe_done:
    return rc;
}

/**
 * @brief          PL022 模拟器设备移除：销毁虚拟 SPI 主机并释放状态
 *
 * @param[in,out]  edev  模拟设备指针，移除后其 private 置 NULL
 *
 * @return         始终返回 VMM_OK
 */
static int pl022_emulator_remove(vmm_emulate_device_t *edev)
{
    struct pl022_state *s = edev->private;

    if (s) {
        vmm_vspihost_destroy(s->vsh);
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：type 为 spi-host，data 携带默认外设 ID 表 */
static struct vmm_device_tree_nodeid pl022_emuid_table[] = {
    {
     /*
     * ARM PL022 variant, this has a 16bit wide
     * and 8 locations deep TX/RX FIFO
     */
        .type       = "spi-host",
     .compatible = "primecell,arm,pl022",
     .data       = &pl022_id[0],
     },
    {},
};

/** @brief PL022 模拟器操作表，端口读写按 8/16/32 位宽度分发到 pl022_read/pl022_write */
static vmm_emulator_t pl022_emulator = {
    .name        = "pl022",
    .match_table = pl022_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl022_emulator_probe,
    .read8       = pl022_emulator_read8,
    .write8      = pl022_emulator_write8,
    .read16      = pl022_emulator_read16,
    .write16     = pl022_emulator_write16,
    .read32      = pl022_emulator_read32,
    .write32     = pl022_emulator_write32,
    .reset       = pl022_emulator_reset,
    .remove      = pl022_emulator_remove,
};

/**
 * @brief          模块初始化：注册 PL022 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的返回码
 */
static int __init pl022_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl022_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit pl022_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl022_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
