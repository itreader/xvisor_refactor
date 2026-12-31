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
 * @file pl050.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief PrimeCell PL050 键盘/鼠标接口模拟器
 *
 * @details 本文件模拟 ARM PrimeCell PL050 KMI（Keyboard/Mouse Interface）：
 *          寄存器按 32 位、4 字节步长映射，KMICR 为控制寄存器、KMISTAT 为状态
 *          寄存器、KMIDATA 为数据寄存器、KMICLKDIV 为时钟分频寄存器、KMIIR 为
 *          中断状态寄存器，0xFE0~0xFFF 为 PrimeCell 标识（ID）寄存器。设备本身
 *          不生成 PS/2 协议字节，收发数据均由 ps2_emu 键盘/鼠标模型完成，
 *          本模块只负责寄存器视图与中断电平。
 *
 * The source has been largely adapted from QEMU hw/input/pl050.c
 *
 * Arm PrimeCell PL050 Keyboard / Mouse Interface
 *
 * Copyright (c) 2006-2007 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <emu/input/ps2_emu.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "PL050 Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (PS2_EMU_IPRIORITY + 1)
#define MODULE_INIT      pl050_emulator_init
#define MODULE_EXIT      pl050_emulator_exit

/**
 * @brief PL050 KMI 模拟器的实例状态
 */
struct pl050_state {
    struct vmm_guest        *guest;    /**<  所属客户机，中断注入时使用 */
    bool                     is_mouse; /**<  TRUE 表示本实例为鼠标，FALSE 为键盘 */
    struct ps2_emu_keyboard *kbd;      /**<  键盘 PS/2 设备模型（is_mouse 为假时使用） */
    struct ps2_emu_mouse    *mou;      /**<  鼠标 PS/2 设备模型（is_mouse 为真时使用） */
    uint8_t                  id[8];    /**<  PrimeCell 标识字节，映射到 0xFE0~0xFFF */
    uint32_t                 irq;      /**<  设备树中声明的中断号 */

    vmm_spinlock_t lock;    /**<  保护下列寄存器状态的自旋锁 */
    uint32_t       cr;      /**<  KMICR 控制寄存器 */
    uint32_t       clk;     /**<  KMICLKDIV 时钟分频寄存器 */
    uint32_t       last;    /**<  最近一次接收到的数据字节（KMIDATA） */
    int            pending; /**<  PS/2 设备上报的非 0 电平，表示有数据待取 */
};

/** @name KMISTAT 状态寄存器位定义
 *  @{
 */
#define PL050_TXEMPTY  (1 << 6) /**<  发送缓冲空（本实现读状态时恒置 1） */
#define PL050_TXBUSY   (1 << 5) /**<  发送忙（本实现未使用） */
#define PL050_RXFULL   (1 << 4) /**<  接收缓冲满，pending 非 0 时置位 */
#define PL050_RXBUSY   (1 << 3) /**<  接收忙（本实现未使用） */
#define PL050_RXPARITY (1 << 2) /**<  最近接收字节的奇偶校验位 */
#define PL050_KMIC     (1 << 1) /**<  KMI 命令标志位（本实现未使用） */
#define PL050_KMID     (1 << 0) /**<  KMI 数据标志位（本实现未使用） */
/** @} */

/**
 * @brief          PS/2 设备电平变化回调：更新 pending 并重新计算中断电平
 *
 * @param[in]      private  指向 pl050_state 的上下文（由 ps2_emu 回传）
 * @param[in]      level    PS/2 设备中断电平，非 0 表示有数据待取；直接存入 s->pending
 *
 * @details        拉高的条件为「有数据且 KMICR bit4(0x10) 已使能」或
 *                 「KMICR bit3(0x08) 已置位」，后者会无条件保持中断有效。
 *
 * @note           KMICR 上述两位的确切含义沿用 QEMU 实现，硬件文档未在本文件
 *                 中说明；锁内只更新 pending，注入中断在解锁后进行。
 */
static void pl050_update(void *private, int level)
{
    int                 raise;
    struct pl050_state *s = private;

    vmm_spin_lock(&s->lock);

    s->pending = level;
    raise      = (s->pending && (s->cr & 0x10) != 0) || (s->cr & 0x08) != 0;

    vmm_spin_unlock(&s->lock);

    vmm_device_emulate_emulate_irq(s->guest, s->irq, raise);
}

/**
 * @brief          读取 PL050 寄存器（含 PrimeCell ID 区）
 *
 * @param[in]      s       PL050 状态指针
 * @param[in]      offset  字节偏移；0xFE0~0xFFF 视为 ID 区，其余按 offset>>2
 *                         索引寄存器（0 KMICR、1 KMISTAT、2 KMIDATA、
 *                         3 KMICLKDIV、4 KMIIR）
 * @param[out]     dst     读出结果；偏移非法时不被修改
 *
 * @return         VMM_OK 表示读取成功；VMM_ERR_FAIL 表示寄存器偏移未实现
 *
 * @details        KMISTAT 恒置 TXEMPTY，并按 s->last 的逐位异或结果决定
 *                 RXPARITY（即该字节的奇偶校验位），pending 非 0 时置 RXFULL；
 *                 KMIDATA 在有数据时先释放锁、从 PS/2 模型取字节再回存到 last，
 *                 无数据时返回上一次的 last；KMIIR 返回 pending 并按位 1 恒置 1。
 *
 * @note           ID 区读取分支在加锁之前返回，因此不受 lock 保护。
 */
static int pl050_reg_read(struct pl050_state *s, uint32_t offset, uint32_t *dst)
{
    uint8_t  val;
    uint32_t stat;
    int      rc = VMM_OK;

    if (offset >= 0xfe0 && offset < 0x1000) {
        *dst = s->id[(offset - 0xfe0) >> 2];
        return rc;
    }

    vmm_spin_lock(&s->lock);

    switch (offset >> 2) {
        case 0: /* KMICR */
            *dst = s->cr;
            break;

        case 1: /* KMISTAT */
            val  = s->last;
            val  = val ^ (val >> 4);
            val  = val ^ (val >> 2);
            val  = (val ^ (val >> 1)) & 1;
            stat = PL050_TXEMPTY;

            if (val) {
                stat |= PL050_RXPARITY;
            }

            if (s->pending) {
                stat |= PL050_RXFULL;
            }

            *dst = stat;
            break;

        case 2: /* KMIDATA */
            if (s->pending) {
                vmm_spin_unlock(&s->lock);

                if (s->is_mouse) {
                    stat = ps2_emu_read_data(&s->mou->state);
                } else {
                    stat = ps2_emu_read_data(&s->kbd->state);
                }

                vmm_spin_lock(&s->lock);
                s->last = stat;
            }

            *dst = s->last;
            break;

        case 3: /* KMICLKDIV */
            *dst = s->clk;
            break;

        case 4: /* KMIIR */
            *dst = s->pending | 2;
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写入 PL050 寄存器
 *
 * @param[in]      s         PL050 状态指针
 * @param[in]      offset    字节偏移，按 offset>>2 索引寄存器
 *                           （0 KMICR、2 KMIDATA、3 KMICLKDIV 可写）
 * @param[in]      src_mask  需保持不变的位掩码：该位为 1 时保留寄存器原值，
 *                           为 0 时被 src 覆盖
 * @param[in]      src       写入数据；对 KMIDATA 而言取 src & ~src_mask 作为
 *                           发给 PS/2 设备的协议字节
 *
 * @return         VMM_OK 表示写入成功；VMM_ERR_FAIL 表示寄存器偏移未实现
 *
 * @details        写 KMICR 后会在解锁时用当前 pending 电平重新注入中断；
 *                 写 KMIDATA 在解锁后调用 ps2_emu_write_mouse()/
 *                 ps2_emu_write_keyboard()，因此键盘与鼠标可能互相阻塞。
 *
 * @note           KMICR 的使能/禁止位以及 KMIDATA 引起的 TX 中断翻转尚未实现
 *                 （源码中标记为 ???）。
 */
static int pl050_reg_write(struct pl050_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int  rc = VMM_OK, pending = 0;
    bool update = FALSE, write = FALSE;

    vmm_spin_lock(&s->lock);

    switch (offset >> 2) {
        case 0: /* KMICR */
            s->cr   = (s->cr & src_mask) | (src & ~src_mask);
            pending = s->pending;
            update  = TRUE;
            /* ??? Need to implement the enable/disable bit.  */
            break;

        case 2: /* KMIDATA */
            /* ??? This should toggle the TX interrupt line.  */
            /* ??? This means kbd/mouse can block each other.  */
            write = TRUE;
            break;

        case 3: /* KMICLKDIV */
            s->clk = (s->clk & src_mask) | (src & ~src_mask);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    if (update) {
        pl050_update(s, pending);
    }

    if (write) {
        if (s->is_mouse) {
            ps2_emu_write_mouse(s->mou, src & ~src_mask);
        } else {
            ps2_emu_write_keyboard(s->kbd, src & ~src_mask);
        }
    }

    return rc;
}

/**
 * @brief          以 8 位宽度读取 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出结果，仅低 8 位有效；读取失败时不被修改
 *
 * @return         VMM_OK 表示成功，否则为 pl050_reg_read() 返回的错误码
 */
static int pl050_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl050_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          以 16 位宽度读取 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出结果，仅低 16 位有效；读取失败时不被修改
 *
 * @return         VMM_OK 表示成功，否则为 pl050_reg_read() 返回的错误码
 */
static int pl050_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl050_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          以 32 位宽度读取 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出结果，直接由 pl050_reg_read() 填充
 *
 * @return         VMM_OK 表示成功，VMM_ERR_FAIL 表示寄存器偏移未实现
 */
static int pl050_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl050_reg_read(edev->private, offset, dst);
}

/**
 * @brief          以 8 位宽度写 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    写入的字节；高 24 位掩码表示仅更新寄存器低 8 位
 *
 * @return         VMM_OK 表示成功，否则为 pl050_reg_write() 返回的错误码
 */
static int pl050_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl050_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          以 16 位宽度写 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    写入的半字；高 16 位掩码表示仅更新寄存器低 16 位
 *
 * @return         VMM_OK 表示成功，否则为 pl050_reg_write() 返回的错误码
 */
static int pl050_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl050_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          以 32 位宽度写 PL050 寄存器
 *
 * @param[in]      edev   模拟设备，其 private 指向 PL050 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    写入的完整 32 位数据（掩码为 0，整寄存器覆盖）
 *
 * @return         VMM_OK 表示成功，VMM_ERR_FAIL 表示寄存器偏移未实现
 */
static int pl050_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl050_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位 PL050 模拟器及其 PS/2 设备
 *
 * @param[in]      edev 模拟设备，其 private 指向 PL050 状态
 *
 * @return         VMM_OK 表示复位成功，否则为 ps2_emu_reset_mouse()/
 *                 ps2_emu_reset_keyboard() 返回的错误码
 *
 * @details        控制、分频、数据与 pending 四个寄存器级状态清零后，
 *                 按 is_mouse 选择复位鼠标或键盘模型。
 *
 * @note           未按 edev->private 为空做保护，probe 失败的设备不可调用。
 */
static int pl050_emulator_reset(vmm_emulate_device_t *edev)
{
    int                 rc = VMM_OK;
    struct pl050_state *s  = edev->private;

    vmm_spin_lock(&s->lock);

    s->cr      = 0;
    s->clk     = 0;
    s->last    = 0;
    s->pending = 0;

    vmm_spin_unlock(&s->lock);

    if (s->is_mouse) {
        rc = ps2_emu_reset_mouse(s->mou);
    } else {
        rc = ps2_emu_reset_keyboard(s->kbd);
    }

    return rc;
}

/**
 * @brief          探测设备树节点并实例化一个 PL050 键盘或鼠标接口
 *
 * @param[in]      guest 拥有该模拟设备的客户机，用于记录所属关系与注入中断
 * @param[in,out]  edev  模拟设备；从中读取设备树节点，成功时其 private 指向
 *                       新建的 PL050 状态
 * @param[in]      eid   命中的设备树匹配表项；其 data 非空表示模拟鼠标，
 *                       为空表示模拟键盘
 *
 * @return         VMM_OK 表示实例化成功；VMM_ERR_NOMEM 表示状态或 PS/2 设备
 *                 分配失败；VMM_ERR_* 表示中断号读取失败或设备名超过 64 字节
 *
 * @details        依次完成：清零分配状态、填入 PL050 的 PrimeCell ID 字节
 *                 （0x50 0x10 0x04 0x00 0x0d 0xf0 0x05 0xb1，供 0xFE0~0xFFF
 *                 读回）、从设备树 interrupts 属性取第 0 个中断号、以
 *                 「客户机名/节点名」为标识分配 PS/2 鼠标或键盘模型，并把
 *                 pl050_update() 注册为其 IRQ 更新回调。
 *
 * @note           失败路径先释放 s 再返回；一旦 s 已挂到 edev->private，
 *                 后续由 remove 负责释放。
 */
static int pl050_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    char                name[64];
    struct pl050_state *s;

    s = vmm_zalloc(sizeof(struct pl050_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto pl050_emulator_probe_fail;
    }

    s->guest    = guest;
    s->is_mouse = (eid->data) ? TRUE : FALSE;
    s->id[0]    = 0x50;
    s->id[1]    = 0x10;
    s->id[2]    = 0x04;
    s->id[3]    = 0x00;
    s->id[4]    = 0x0d;
    s->id[5]    = 0xf0;
    s->id[6]    = 0x05;
    s->id[7]    = 0xb1;

    rc          = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        goto pl050_emulator_probe_freestate_fail;
    }

    INIT_SPIN_LOCK(&s->lock);

    strlcpy(name, guest->name, sizeof(name));
    strlcat(name, "/", sizeof(name));

    if (strlcat(name, edev->node->name, sizeof(name)) >= sizeof(name)) {
        rc = VMM_ERR_OVERFLOW;
        goto pl050_emulator_probe_freestate_fail;
    }

    if (s->is_mouse) {
        s->mou = ps2_emu_alloc_mouse(name, pl050_update, s);

        if (!s->mou) {
            rc = VMM_ERR_NOMEM;
            goto pl050_emulator_probe_freestate_fail;
        }
    } else {
        s->kbd = ps2_emu_alloc_keyboard(name, pl050_update, s);

        if (!s->kbd) {
            rc = VMM_ERR_NOMEM;
            goto pl050_emulator_probe_freestate_fail;
        }
    }

    edev->private = s;

    return VMM_OK;

pl050_emulator_probe_freestate_fail:
    vmm_free(s);
pl050_emulator_probe_fail:
    return rc;
}

/**
 * @brief          移除 PL050 模拟设备并释放其状态
 *
 * @param[in]      edev 待移除的模拟设备，其 private 指向 PL050 状态
 *
 * @return         VMM_OK 表示 private 为空（无需释放），否则为
 *                 ps2_emu_free_mouse()/ps2_emu_free_keyboard() 的返回值
 *
 * @details        按 is_mouse 释放对应的 PS/2 设备模型并把指针置空，
 *                 随后释放 pl050_state 本身。
 */
static int pl050_emulator_remove(vmm_emulate_device_t *edev)
{
    int                 rc = VMM_OK;
    struct pl050_state *s  = edev->private;

    if (s) {
        if (s->is_mouse) {
            rc     = ps2_emu_free_mouse(s->mou);
            s->mou = NULL;
        } else {
            rc     = ps2_emu_free_keyboard(s->kbd);
            s->kbd = NULL;
        }

        vmm_free(s);
    }

    return rc;
}

/** PL050 匹配的设备树节点：data 非空者被识别为鼠标，否则为键盘 */
static struct vmm_device_tree_nodeid pl050_emuid_table[] = {
    {
     .type       = "input",
     .compatible = "primecell,arm,pl050,keyboard",
     .data       = (const void *)NULL,
     },
    {
     .type       = "input",
     .compatible = "primecell,arm,pl050,mouse",
     .data       = (const void *)1,
     },
    {/* end of list */},
};

/** PL050 向设备模拟框架注册的模拟器描述符（小端访问） */
static vmm_emulator_t pl050_emulator = {
    .name        = "pl050",
    .match_table = pl050_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl050_emulator_probe,
    .read8       = pl050_emulator_read8,
    .write8      = pl050_emulator_write8,
    .read16      = pl050_emulator_read16,
    .write16     = pl050_emulator_write16,
    .read32      = pl050_emulator_read32,
    .write32     = pl050_emulator_write32,
    .reset       = pl050_emulator_reset,
    .remove      = pl050_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 PL050 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的结果，VMM_OK 表示注册成功
 */
static int __init pl050_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl050_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit pl050_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl050_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
