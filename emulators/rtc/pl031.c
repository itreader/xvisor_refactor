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
 * @file pl031.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM AMBA PrimeCell PL031 实时时钟（RTC）模拟器
 *
 * @details 本文件实现 PL031 RTC：以秒计的自由运行计数器、匹配（闹钟）
 *          寄存器、中断屏蔽/状态/清除寄存器以及 PL031 永不开启控制的
 *          使能位语义，闹钟到期通过定时器事件拉起 guest 中断线。
 *
 * The source has been largely adapted from QEMU 0.15.xx hw/pl031.c
 *
 * ARM AMBA PrimeCell PL031 RTC
 *
 * Copyright (c) 2007 CodeSourcery
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_timer.h>
#include <vmm_wall_clock.h>

#define MODULE_DESC      "PL031 RTC Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      pl031_emulator_init
#define MODULE_EXIT      pl031_emulator_exit

/** @name PL031 寄存器偏移
 *  @{
 */
#define RTC_DR           0x00 /* 数据寄存器：读出当前秒计数（本设计中只读） */
#define RTC_MR           0x04 /* 匹配寄存器：闹钟目标秒值（读写） */
#define RTC_LR           0x08 /* 加载寄存器：写入以设置计数器当前秒值（读写） */
#define RTC_CR           0x0c /* 控制寄存器：读出恒为 1，写入忽略（只读） */
#define RTC_IMSC         0x10 /* 中断屏蔽置位寄存器：bit0 屏蔽闹钟中断（读写） */
#define RTC_RIS          0x14 /* 原始中断状态寄存器：闹钟中断是否触发（只读） */
#define RTC_MIS          0x18 /* 屏蔽后中断状态寄存器：RIS 与 IMSC 按位与（只读） */
#define RTC_ICR          0x1c /* 中断清除寄存器：写入任意值清除 RIS（只写） */
/** @} */

/**
 * @brief PL031 RTC 设备状态
 *
 * @details 计数器读数由 tick_offset（基准秒值）与自 tick_tstamp 起
 *          流逝的纳秒数换算得到，不单独维护秒计数变量。
 */
struct pl031_state {
    struct vmm_guest *guest;      /**< 所属 guest */
    vmm_timer_event_t event;      /**< 闹钟到期的定时器事件 */
    vmm_spinlock_t    lock;       /**< 保护寄存器与计数器状态的自旋锁 */
    uint32_t          irq;        /**< 投递到 guest 的 RTC 中断号 */
    uint32_t          tick_offset;/**< 计数器基准秒值（UTC 秒） */
    uint64_t          tick_tstamp;/**< 基准时刻的定时器时间戳（纳秒） */
    uint32_t          mr;         /**< 匹配寄存器 MR：闹钟目标秒值 */
    uint32_t          lr;         /**< 加载寄存器 LR 的读出值（本实现写入时不落存，恒为 0） */
    uint32_t          cr;         /**< 控制寄存器 CR 的影子（读出恒 1、写入忽略，本实现未实际使用） */
    uint32_t          im;         /**< 中断屏蔽 IMSC 的 bit0：1 表示允许闹钟中断 */
    uint32_t          is;         /**< 原始中断状态 RIS：1 表示闹钟中断已触发 */
};

/** @brief AMBA 外设 ID 与单元 ID（PL031 固定值），经 0xFE0~0xFFC 读出 */
static const unsigned char pl031_id[] = {
    0x31, 0x10, 0x14, 0x00, /* Device ID        */
    0x0d, 0xf0, 0x05, 0xb1  /* Cell ID      */
};

/**
 * @brief          按屏蔽后的中断状态刷新 guest 的 RTC 中断线
 *
 * @param[in]      s  PL031 状态，提供 guest、中断号及 is/im 位
 *
 * @details        以 (is & im) 作为电平调用 vmm_device_emulate_emulate_irq，
 *                 非 0 拉起中断线，为 0 释放中断线。
 */
static void pl031_update(struct pl031_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, s->is & s->im);
}

/**
 * @brief          闹钟定时器事件回调
 *
 * @param[in]      event  到期的定时器事件，其 private 指向 PL031 状态
 *
 * @details        到期时置 im 为 1 并刷新中断线，等效于强制允许
 *                 闹钟中断输出。
 *
 * @note           对照 QEMU 与 PL031 手册，到期时应置原始状态位 is
 *                 （本实现从未写入 is，仅能清零），此处改写 im 疑似
 *                 移植笔误，导致闹钟中断实际上难以拉起；且回调未持
 *                 s->lock，与寄存器路径存在并发风险。见代码问题报告。
 */
static void pl031_timer_event(vmm_timer_event_t *event)
{
    struct pl031_state *s = (struct pl031_state *)event->private;

    s->im                 = 1;
    pl031_update(s);
}

/**
 * @brief          读取 RTC 自由运行计数器的当前秒值
 *
 * @param[in]      s  PL031 状态，提供基准秒值与基准时间戳
 *
 * @return         当前秒计数：tick_offset 加上自基准时间戳起流逝的
 *                 纳秒数换算的整秒（udiv64 截断），结果为 uint32_t，
 *                 约 136 年回绕一次
 */
static uint32_t pl031_get_count(struct pl031_state *s)
{
    return s->tick_offset + (uint32_t)udiv64(vmm_timer_timestamp() - s->tick_tstamp, 1000000000);
}

/**
 * @brief          依据匹配值 MR 重新装载闹钟定时器
 *
 * @param[in]      s  PL031 状态，提供 MR、当前计数与定时器事件
 *
 * @details        以 32 位无符号回绕差值 ticks = mr - now 计算距闹钟
 *                 的秒数（mr 已过期时同样得到正差值直至下一轮回绕）。
 *                 ticks 恰为 0 时：停止定时器、置 im 并立即刷新中断线；
 *                 否则以 ticks 秒（纳秒计）启动一次性定时器事件。
 *
 * @note           ticks 为 0 分支沿用定时器回调处相同的 im 置位写法，
 *                 同样未触及原始状态位 is。
 */
static void pl031_set_alarm(struct pl031_state *s)
{
    uint32_t ticks = pl031_get_count(s);

    /* If timer wraps around then subtraction also
     * wraps in the same way, and gives correct results
     * when alarm < now_ticks.
     */
    ticks          = s->mr - ticks;

    if (ticks == 0) {
        vmm_timer_event_stop(&s->event);
        s->im = 1;
        pl031_update(s);
    } else {
        vmm_timer_event_start(&s->event, ((uint64_t)ticks) * ((uint64_t)1000000000));
    }
}

/**
 * @brief          读取 PL031 寄存器（含 AMBA ID 空间）
 *
 * @param[in]      s       PL031 状态
 * @param[in]      offset  寄存器字节偏移
 * @param[out]     dst     接收读出值
 *
 * @return         成功返回 VMM_OK；读 RTC_ICR 或其它非法偏移时返回
 *                 VMM_ERR_FAIL 且不写出 dst
 *
 * @details        偏移 [0xFE0, 0x1000) 落在 AMBA 外设/单元 ID 空间，
 *                 按每 4 字节一个 ID 字节返回 pl031_id[]；其余按寄存器
 *                 分派：RTC_DR 返回当前秒计数，RTC_MR/RTC_IMSC/RTC_RIS/
 *                 RTC_LR 返回各自影子值，RTC_CR 恒返回 1（RTC 永不开启，
 *                 控制位无效），RTC_MIS 返回 is 与 im 的按位与。
 */
static int pl031_reg_read(struct pl031_state *s, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    if (offset >= 0xFE0 && offset < 0x1000) {
        *dst = (uint32_t)pl031_id[(offset - 0xFE0) >> 2];
    } else {
        switch (offset) {
            case RTC_DR:
                *dst = pl031_get_count(s);
                break;

            case RTC_MR:
                *dst = s->mr;
                break;

            case RTC_IMSC:
                *dst = s->im;
                break;

            case RTC_RIS:
                *dst = s->is;
                break;

            case RTC_LR:
                *dst = s->lr;
                break;

            case RTC_CR:
                /* RTC is permanently enabled.  */
                *dst = 1;
                break;

            case RTC_MIS:
                *dst = s->is & s->im;
                break;

            case RTC_ICR:
            default:
                rc = VMM_ERR_FAIL;
                break;
        };
    }

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          写入 PL031 寄存器
 *
 * @param[in]      s         PL031 状态
 * @param[in]      offset    寄存器字节偏移
 * @param[in]      src_mask  需保留旧值的位掩码（置 1 位保留，置 0 位被更新）
 * @param[in]      src       写入值
 *
 * @return         成功返回 VMM_OK；写 RTC_DR/RTC_MIS/RTC_RIS 或其它
 *                 非法偏移时返回 VMM_ERR_FAIL
 *
 * @details        RTC_LR：按掩码合成新秒值后将其折算进 tick_offset
 *                 并以当前时刻为基准重置基准时间戳，随后重设闹钟；
 *                 RTC_MR：掩码更新匹配值并重设闹钟；RTC_IMSC：仅取
 *                 合成结果的 bit0 更新中断屏蔽并刷新中断线；RTC_ICR：
 *                 无论写入值如何均清除原始状态位 is 并刷新中断线；
 *                 RTC_CR：写入值被忽略。
 *
 * @note           LR 写入不保存影子值 lr；ICR 的“任意写入即清除”行为
 *                 源于 PL031 手册（DDI0224B）与 ARM926 手册（DDI0287B）
 *                 的描述冲突，此处采取后者。
 */
static int pl031_reg_write(struct pl031_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    switch (offset) {
        case RTC_LR:
            s->tick_offset += (src & ~src_mask) - pl031_get_count(s);
            s->tick_tstamp = vmm_timer_timestamp();
            pl031_set_alarm(s);
            break;

        case RTC_MR:
            s->mr &= src_mask;
            s->mr |= (src & ~src_mask);
            pl031_set_alarm(s);
            break;

        case RTC_IMSC:
            s->im &= src_mask;
            s->im |= (src & ~src_mask) & 1;
            pl031_update(s);
            break;

        case RTC_ICR:
            /* The PL031 documentation (DDI0224B) states that the interrupt
             * is cleared when bit 0 of the written value is set. However
             * the arm926e documentation (DDI0287B) states that the
             * interrupt is cleared when any value is written.
             */
            s->is = 0;
            pl031_update(s);
            break;

        case RTC_CR:
            /* Written value is ignored.  */
            break;

        case RTC_DR:
        case RTC_MIS:
        case RTC_RIS:
        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          模拟器 8 位读入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[out]     dst     接收寄存器读出值的低 8 位
 *
 * @return         pl031_reg_read() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl031_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          模拟器 16 位读入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[out]     dst     接收寄存器读出值的低 16 位
 *
 * @return         pl031_reg_read() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl031_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          模拟器 32 位读入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[out]     dst     接收寄存器完整 32 位读出值
 *
 * @return         pl031_reg_read() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl031_reg_read(edev->private, offset, dst);
}

/**
 * @brief          模拟器 8 位写入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[in]      src     待写入的低 8 位值（高 24 位以掩码
 *                         0xFFFFFF00 保留旧值）
 *
 * @return         pl031_reg_write() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl031_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          模拟器 16 位写入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[in]      src     待写入的低 16 位值（高 16 位以掩码
 *                         0xFFFF0000 保留旧值）
 *
 * @return         pl031_reg_write() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl031_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          模拟器 32 位写入口
 *
 * @param[in]      edev    模拟设备，其 private 指向 PL031 状态
 * @param[in]      offset  设备内字节偏移
 * @param[in]      src     待写入的完整 32 位值（保留掩码为 0，全部位
 *                         均由 src 覆盖）
 *
 * @return         pl031_reg_write() 的返回值，成功为 VMM_OK
 */
static int pl031_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl031_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位 PL031：以宿主墙钟时间重置计数器并关闭中断
 *
 * @param[in]      edev  模拟设备，其 private 指向 PL031 状态
 *
 * @return         成功返回 VMM_OK；vmm_wall_clock_get_timeofday()
 *                 失败时返回其错误码且状态保持不变
 *
 * @details        读取本地时间的秒数并减去时区相对格林威治的分钟偏移
 *                 （乘 60 换算为秒）得到 UTC 秒作为计数器基准值，同时
 *                 记录基准时间戳；随后停止闹钟定时器、清除中断屏蔽位
 *                 im 并刷新中断线。mr/lr 等寄存器影子值不被复位。
 */
static int pl031_emulator_reset(vmm_emulate_device_t *edev)
{
    struct pl031_state *s = edev->private;
    vmm_time_value_t    tv;
    vmm_timezone_t      tz;
    int                 rc = VMM_OK;

    vmm_spin_lock(&s->lock);

    if ((rc = vmm_wall_clock_get_timeofday(&tv, &tz))) {
        goto pl031_emulator_reset_done;
    }

    s->tick_offset = (uint32_t)(tv.tv_sec - (tz.tz_minutes_greenwich * 60));
    s->tick_tstamp = vmm_timer_timestamp();

    vmm_timer_event_stop(&s->event);
    s->im = 0;
    pl031_update(s);

pl031_emulator_reset_done:

    vmm_spin_unlock(&s->lock);

    return rc;
}

/**
 * @brief          探测并实例化一个 PL031 RTC 模拟设备
 *
 * @param[in]      guest  所属 guest，存入状态供中断投递使用
 * @param[in]      edev   模拟设备，其 node 提供中断属性，成功后
 *                        private 指向新建的 PL031 状态
 * @param[in]      eid    匹配到的设备树节点 id；本实现未使用该参数
 *
 * @return         成功返回 VMM_OK；状态内存分配失败返回 VMM_ERR_FAIL；
 *                 设备树缺少 interrupts 属性时返回 vmm_device_tree
 *                 读取接口的错误码
 *
 * @details        分配并零初始化状态，初始化自旋锁，从设备树读取第 0
 *                 个中断号，初始化到期回调为 pl031_timer_event 的定时器
 *                 事件，最后将状态挂到 edev->private。计数器基准值由
 *                 随后的 reset 流程建立。
 */
static int pl031_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    struct pl031_state *s;

    s = vmm_zalloc(sizeof(struct pl031_state));

    if (!s) {
        rc = VMM_ERR_FAIL;
        goto pl031_emulator_probe_done;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        goto pl031_emulator_probe_freestate_fail;
    }

    INIT_TIMER_EVENT(&s->event, &pl031_timer_event, s);

    edev->private = s;

    goto pl031_emulator_probe_done;

pl031_emulator_probe_freestate_fail:
    vmm_free(s);
pl031_emulator_probe_done:
    return rc;
}

/**
 * @brief          销毁 PL031 模拟设备并释放其状态
 *
 * @param[in]      edev  模拟设备，其 private 指向 PL031 状态
 *
 * @return         恒返回 VMM_OK（private 为空时直接成功返回）
 */
static int pl031_emulator_remove(vmm_emulate_device_t *edev)
{
    struct pl031_state *s = edev->private;

    if (s) {
        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

static struct vmm_device_tree_nodeid pl031_emuid_table[] = {
    {
     .type       = "rtc",
     .compatible = "primecell,pl031",
     .data       = NULL,
     },
    {/* end of list */},
};

/** @brief PL031 向设备仿真核心注册的模拟器描述符（小端，8/16/32 位读写全覆盖） */
static vmm_emulator_t pl031_emulator = {
    .name        = "pl031",
    .match_table = pl031_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl031_emulator_probe,
    .read8       = pl031_emulator_read8,
    .write8      = pl031_emulator_write8,
    .read16      = pl031_emulator_read16,
    .write16     = pl031_emulator_write16,
    .read32      = pl031_emulator_read32,
    .write32     = pl031_emulator_write32,
    .reset       = pl031_emulator_reset,
    .remove      = pl031_emulator_remove,
};

/**
 * @brief          模块初始化：向设备仿真核心注册 PL031 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的返回值，
 *                 成功为 VMM_OK
 */
static int __init pl031_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl031_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit pl031_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl031_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
