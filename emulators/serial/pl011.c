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
 * @file pl011.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief PrimeCell PL011 串口模拟器。
 * @details 本源文件实现 PrimeCell PL011 串口模拟器。
 *
 * The source has been largely adapted from QEMU 0.14.xx hw/pl011.c
 *
 * Arm PrimeCell PL011 UART
 *
 * Copyright (c) 2006 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <libs/fifo.h>
#include <libs/stringlib.h>
#include <vio/vmm_vserial.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

#define MODULE_DESC      "PL011 Serial Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_VSERIAL_IPRIORITY + 1)
#define MODULE_INIT      pl011_emulator_init
#define MODULE_EXIT      pl011_emulator_exit

/** @name PL011 中断位定义
 * @{
 */
#define PL011_INT_TX     0x20 /**< 发送中断位 */
#define PL011_INT_RX     0x10 /**< 接收中断位 */
/** @} */

/** @name PL011 UARTFR 标志位定义
 * @{
 */
#define PL011_FLAG_TXFE  0x80 /**< 发送 FIFO 空 */
#define PL011_FLAG_RXFF  0x40 /**< 接收 FIFO 满 */
#define PL011_FLAG_TXFF  0x20 /**< 发送 FIFO 满 */
#define PL011_FLAG_RXFE  0x10 /**< 接收 FIFO 空 */
/** @} */

/**
 * @brief PL011 模拟器设备状态
 */
struct pl011_state {
    struct vmm_guest   *guest;       /**< 所属客户机 */
    struct vmm_vserial *vser;        /**< 关联的虚拟串口 */
    vmm_spinlock_t      lock;        /**< 状态自旋锁 */
    uint8_t             id[8];       /**< UARTPID 外设标识寄存器内容 */
    uint32_t            irq;         /**< 连接虚拟机的中断号 */
    uint32_t            fifo_sz;     /**< 接收 FIFO 深度 */
    uint32_t            flags;       /**< UARTFR 标志寄存器值 */
    uint32_t            lcr;         /**< UARTLCR_H 线路控制寄存器值 */
    uint32_t            cr;          /**< UARTCR 控制寄存器值 */
    uint32_t            dmacr;       /**< UARTDMACR DMA 控制寄存器值 */
    uint32_t            int_enabled; /**< UARTIMSC 中断屏蔽寄存器值 */
    uint32_t            int_level;   /**< UARTRIS 中断原始状态寄存器值 */
    uint32_t            ilpr;        /**< UARTILPR 测试波特率分频寄存器值 */
    uint32_t            ibrd;        /**< UARTIBRD 整数波特率分频寄存器值 */
    uint32_t            fbrd;        /**< UARTFBRD 小数波特率分频寄存器值 */
    uint32_t            ifl;         /**< UARTIFLS 中断 FIFO 电平寄存器值 */
    int                 rd_trig;     /**< 接收中断触发阈值（FIFO 数据量） */
    struct fifo        *rd_fifo;     /**< 接收数据 FIFO */
};

/**
 * @brief 根据中断状态向虚拟机投递或撤销 PL011 中断
 * @param s PL011 状态指针
 * @param level 中断原始状态（int_level），与 enabled 按位与后决定电平
 * @param enabled 中断屏蔽使能状态（int_enabled）
 * @note level 与 enabled 同时非零（按位与非空）时才置高中断，否则置低。
 */
static void pl011_set_irq(struct pl011_state *s, uint32_t level, uint32_t enabled)
{
    if (level & enabled) {
        vmm_device_emulate_emulate_irq(s->guest, s->irq, 1);
    } else {
        vmm_device_emulate_emulate_irq(s->guest, s->irq, 0);
    }
}

/**
 * @brief 重算接收中断触发阈值
 * @param s PL011 状态指针
 * @details 规范要求 FIFO 超过阈值才触发接收中断，但 Linux 仅在收到中断后
 *          才读取 FIFO，因此这里始终将阈值固定为 1（FIFO 非空即触发）。
 */
static void pl011_set_read_trigger(struct pl011_state *s)
{
#if 0

    /* The docs say the RX interrupt is triggered when the FIFO exceeds
       the threshold.  However linux only reads the FIFO in response to an
       interrupt.  Triggering the interrupt when the FIFO is non-empty seems
       to make things work.  */
    if (s->lcr & 0x10)
        s->read_trigger = (s->ifl >> 1) & 0x1c;
    else
#endif
    s->rd_trig = 1;
}

/**
 * @brief 读取 PL011 寄存器
 * @param s PL011 状态指针
 * @param offset 相对设备基址的字节偏移（按 4 字节寄存器译码）
 * @param dst 输出参数，写入读出的寄存器值
 * @return 成功返回 VMM_OK；地址落在 0xFE0~0xFFF 之外或为保留区时返回 VMM_ERR_FAIL
 * @details 读 UARTDR 会出队一个接收字节并更新 FIFO 标志、接收中断状态；
 *          读 0xFE0~0xFFF 区间返回 UARTPID 外设标识字节；case 1（偏移 0x04，
 *          与 UARTCR 重叠的只读别名）恒返回 0。读取 UARTDR 后可能触发中断
 *          电平更新。
 */
static int pl011_reg_read(struct pl011_state *s, uint32_t offset, uint32_t *dst)
{
    int      rc         = VMM_OK;
    uint8_t  val        = 0x0;
    bool     set_irq    = FALSE;
    uint32_t read_count = 0x0, level, enabled;

    vmm_spin_lock(&s->lock);

    switch (offset >> 2) {
        case 0: /* UARTDR */
            s->flags &= ~PL011_FLAG_RXFF;
            fifo_dequeue(s->rd_fifo, &val);
            *dst       = val;
            read_count = fifo_avail(s->rd_fifo);

            if (read_count == 0) {
                s->flags |= PL011_FLAG_RXFE;
            }

            if (read_count == (s->rd_trig - 1)) {
                s->int_level &= ~PL011_INT_RX;
            }

            set_irq = TRUE;
            level   = s->int_level;
            enabled = s->int_enabled;
            break;

        case 1: /* UARTCR */
            *dst = 0;
            break;

        case 6: /* UARTFR */
            *dst = s->flags;
            break;

        case 8: /* UARTILPR */
            *dst = s->ilpr;
            break;

        case 9: /* UARTIBRD */
            *dst = s->ibrd;
            break;

        case 10: /* UARTFBRD */
            *dst = s->fbrd;
            break;

        case 11: /* UARTLCR_H */
            *dst = s->lcr;
            break;

        case 12: /* UARTCR */
            *dst = s->cr;
            break;

        case 13: /* UARTIFLS */
            *dst = s->ifl;
            break;

        case 14: /* UARTIMSC */
            *dst = s->int_enabled;
            break;

        case 15: /* UARTRIS */
            *dst = s->int_level;
            break;

        case 16: /* UARTMIS */
            *dst = s->int_level & s->int_enabled;
            break;

        case 18: /* UARTDMACR */
            *dst = s->dmacr;
            break;

        default:
            if (offset >= 0xfe0 && offset < 0x1000) {
                *dst = s->id[(offset - 0xfe0) >> 2];
            } else {
                rc = VMM_ERR_FAIL;
            }

            break;
    };

    vmm_spin_unlock(&s->lock);

    if (set_irq) {
        pl011_set_irq(s, level, enabled);
    }

    return rc;
}

/**
 * @brief 写入 PL011 寄存器
 * @param s PL011 状态指针
 * @param offset 相对设备基址的字节偏移（按 4 字节寄存器译码）
 * @param src_mask 需保留的旧值位掩码；新值 = (旧值 & src_mask) | (src & ~src_mask)
 * @param src 写入值（仅 ~src_mask 覆盖的位生效）；写 UARTDR 时为待发送字节
 * @return 成功返回 VMM_OK；写入未知偏移返回 VMM_ERR_FAIL
 * @details 写 UARTDR 将字节经 vmm_vserial 送入接收侧并置发送中断；
 *          写 UARTFR 被忽略；写 UARTLCR_H/UARTIFLS 后重算接收触发阈值；
 *          写 UARTIMSC、UARTICR 后更新中断电平；UARTDMACR 强制清除低 2 位
 *          （DMA 未实现）。
 */
static int pl011_reg_write(struct pl011_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    uint8_t  val;
    int      rc        = VMM_OK;
    bool     set_irq   = FALSE;
    bool     recv_char = FALSE;
    uint32_t level = 0, enabled = 0;

    vmm_spin_lock(&s->lock);

    switch (offset >> 2) {
        case 0: /* UARTDR */
            /* ??? Check if transmitter is enabled.  */
            val       = src;
            recv_char = TRUE;
            s->int_level |= PL011_INT_TX;
            set_irq = TRUE;
            level   = s->int_level;
            enabled = s->int_enabled;
            break;

        case 1: /* UARTCR */
            s->cr = (s->cr & src_mask) | (src & ~src_mask);
            break;

        case 6: /* UARTFR */
            /* Writes to Flag register are ignored.  */
            break;

        case 8: /* UARTUARTILPR */
            s->ilpr = (s->ilpr & src_mask) | (src & ~src_mask);
            break;

        case 9: /* UARTIBRD */
            s->ibrd = (s->ibrd & src_mask) | (src & ~src_mask);
            break;

        case 10: /* UARTFBRD */
            s->fbrd = (s->fbrd & src_mask) | (src & ~src_mask);
            break;

        case 11: /* UARTLCR_H */
            s->lcr = src;
            pl011_set_read_trigger(s);
            break;

        case 12: /* UARTCR */
            /* ??? Need to implement the enable and loopback bits.  */
            s->cr = (s->cr & src_mask) | (src & ~src_mask);
            break;

        case 13: /* UARTIFS */
            s->ifl = (s->ifl & src_mask) | (src & ~src_mask);
            pl011_set_read_trigger(s);
            break;

        case 14: /* UARTIMSC */
            s->int_enabled = (s->int_enabled & src_mask) | (src & ~src_mask);
            set_irq        = TRUE;
            level          = s->int_level;
            enabled        = s->int_enabled;
            break;

        case 17: /* UARTICR */
            s->int_level &= ~(src & ~src_mask);
            set_irq = TRUE;
            level   = s->int_level;
            enabled = s->int_enabled;
            break;

        case 18: /* UARTDMACR */
            /* ??? DMA not implemented */
            s->dmacr = (s->dmacr & src_mask) | (src & ~src_mask);
            s->dmacr &= ~0x3;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    if (recv_char) {
        vmm_vserial_receive(s->vser, &val, 1);
    }

    if (set_irq) {
        pl011_set_irq(s, level, enabled);
    }

    return rc;
}

/**
 * @brief 虚拟串口发送回调：判断接收 FIFO 是否还能接收数据
 * @param vser 虚拟串口指针（其私有数据为 PL011 状态）
 * @return 接收 FIFO 未满返回 TRUE，已满返回 FALSE
 */
static bool pl011_vserial_can_send(struct vmm_vserial *vser)
{
    struct pl011_state *s = vmm_vserial_private(vser);
#if 0
    uint32_t rd_count;

    rd_count = fifo_avail(s->rd_fifo);

    if (s->lcr & 0x10) {
        return (rd_count < s->fifo_sz);
    } else {
        return (rd_count < 1);
    }

#endif
    return !fifo_isfull(s->rd_fifo);
}

/**
 * @brief 虚拟串口发送回调：向虚拟机接收 FIFO 注入一个字节
 * @param vser 虚拟串口指针（其私有数据为 PL011 状态）
 * @param data 待注入的接收字节
 * @return 恒返回 VMM_OK
 * @details 数据入队后清除 RXFE 标志；若 UARTCR 接收使能位（bit4）置位或
 *          FIFO 已满则置 RXFF；接收数据量达到阈值时置 RX 中断并更新中断电平。
 */
static int pl011_vserial_send(struct vmm_vserial *vser, uint8_t data)
{
    bool                set_irq = FALSE;
    uint32_t            rd_count, level, enabled;
    struct pl011_state *s = vmm_vserial_private(vser);

    fifo_enqueue(s->rd_fifo, &data, TRUE);
    rd_count = fifo_avail(s->rd_fifo);

    vmm_spin_lock(&s->lock);
    s->flags &= ~PL011_FLAG_RXFE;

    if (s->cr & 0x10 || rd_count == s->fifo_sz) {
        s->flags |= PL011_FLAG_RXFF;
    }

    if (rd_count >= s->rd_trig) {
        s->int_level |= PL011_INT_RX;
        set_irq = TRUE;
        level   = s->int_level;
        enabled = s->int_enabled;
    }

    vmm_spin_unlock(&s->lock);

    if (set_irq) {
        pl011_set_irq(s, level, enabled);
    }

    return VMM_OK;
}

/**
 * @brief 设备模拟器 8 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的低 8 位
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_FAIL
 */
static int pl011_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl011_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 16 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的低 16 位
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_FAIL
 */
static int pl011_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl011_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 32 位读回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param dst 输出参数，写入读出的 32 位寄存器值
 * @return 同 pl011_reg_read 的返回值（VMM_OK 或 VMM_ERR_FAIL）
 */
static int pl011_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl011_reg_read(edev->private, offset, dst);
}

/**
 * @brief 设备模拟器 8 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的低 8 位数据（src_mask 为 0xFFFFFF00，仅低字节生效）
 * @return 同 pl011_reg_write 的返回值（VMM_OK 或 VMM_ERR_FAIL）
 */
static int pl011_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl011_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 设备模拟器 16 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的低 16 位数据（src_mask 为 0xFFFF0000，仅低半字生效）
 * @return 同 pl011_reg_write 的返回值（VMM_OK 或 VMM_ERR_FAIL）
 */
static int pl011_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl011_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 设备模拟器 32 位写回调
 * @param edev 被模拟设备指针
 * @param offset 相对设备基址的字节偏移
 * @param src 写入的 32 位数据（src_mask 为 0，全字覆盖写入）
 * @return 同 pl011_reg_write 的返回值（VMM_OK 或 VMM_ERR_FAIL）
 */
static int pl011_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl011_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 设备模拟器复位回调
 * @param edev 被模拟设备指针
 * @return 恒返回 VMM_OK
 * @details 将接收触发阈值恢复为 1、UARTIFLS 恢复为 0x12、UARTCR 恢复为
 *          0x300、UARTFR 恢复为 0x90（TXFE|RXFE）。
 */
static int pl011_emulator_reset(vmm_emulate_device_t *edev)
{
    struct pl011_state *s = edev->private;

    vmm_spin_lock(&s->lock);

    s->rd_trig = 1;
    s->ifl     = 0x12;
    s->cr      = 0x300;
    s->flags   = 0x90;

    vmm_spin_unlock(&s->lock);

    return VMM_OK;
}

/**
 * @brief 设备模拟器探测回调：匹配设备树节点后创建 PL011 实例
 * @param guest 所属客户机指针
 * @param edev 被模拟设备指针，成功后写回 edev->private
 * @param eid 匹配的设备树节点标识，其 data 指向 8 个外设 ID 字（UARTPID）
 * @return 成功返回 VMM_OK；内存分配、设备树属性（中断号、fifo_size）读取
 *         或虚拟串口创建失败时返回相应错误码
 */
static int pl011_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    char                name[64];
    struct pl011_state *s;

    s = vmm_zalloc(sizeof(struct pl011_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto pl011_emulator_probe_done;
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
        goto pl011_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32(edev->node, "fifo_size", &s->fifo_sz);

    if (rc) {
        goto pl011_emulator_probe_freestate_fail;
    }

    s->rd_fifo = fifo_alloc(1, s->fifo_sz);

    if (!s->rd_fifo) {
        rc = VMM_ERR_FAIL;
        goto pl011_emulator_probe_freestate_fail;
    }

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto pl011_emulator_probe_freerbuf_fail;
    }

    s->vser = vmm_vserial_create(name, &pl011_vserial_can_send, &pl011_vserial_send, s->fifo_sz, s);

    if (!(s->vser)) {
        goto pl011_emulator_probe_freerbuf_fail;
    }

    edev->private = s;

    goto pl011_emulator_probe_done;

pl011_emulator_probe_freerbuf_fail:
    fifo_free(s->rd_fifo);
pl011_emulator_probe_freestate_fail:
    vmm_free(s);
pl011_emulator_probe_done:
    return rc;
}

/**
 * @brief 设备模拟器移除回调：销毁 PL011 实例并释放资源
 * @param edev 被模拟设备指针
 * @return 恒返回 VMM_OK（edev->private 为空时不做任何操作）
 */
static int pl011_emulator_remove(vmm_emulate_device_t *edev)
{
    struct pl011_state *s = edev->private;

    if (s) {
        vmm_vserial_destroy(s->vser);
        fifo_free(s->rd_fifo);
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief 外设 ID（UARTPID）配置表：前 8 项为 arm 平台，后 8 项为 luminary 平台 */
static uint32_t pl011_configs[] = {
    /* === arm === */
    /* id0 */ 0x11,
    /* id1 */ 0x10,
    /* id2 */ 0x14,
    /* id3 */ 0x00,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0xb1,
    /* === luminary === */
    /* id0 */ 0x11,
    /* id1 */ 0x00,
    /* id2 */ 0x18,
    /* id3 */ 0x01,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0xb1,
};

static struct vmm_device_tree_nodeid pl011_emuid_table[] = {
    {
     .type       = "serial",
     .compatible = "primecell,arm,pl011",
     .data       = &pl011_configs[0],
     },
    {
     .type       = "serial",
     .compatible = "primecell,luminary,pl011",
     .data       = &pl011_configs[8],
     },
    {/* end of list */},
};

static vmm_emulator_t pl011_emulator = {
    .name        = "pl011",
    .match_table = pl011_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl011_emulator_probe,
    .read8       = pl011_emulator_read8,
    .write8      = pl011_emulator_write8,
    .read16      = pl011_emulator_read16,
    .write16     = pl011_emulator_write16,
    .read32      = pl011_emulator_read32,
    .write32     = pl011_emulator_write32,
    .reset       = pl011_emulator_reset,
    .remove      = pl011_emulator_remove,
};

/**
 * @brief 模块初始化：注册 PL011 模拟器
 * @return 同 vmm_device_emulate_register_emulator 的返回值
 */
static int __init pl011_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl011_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit pl011_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl011_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
