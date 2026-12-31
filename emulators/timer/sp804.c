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
 * @file sp804.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief SP804 双模式定时器模拟器
 * @details 以软件方式模拟 ARM PrimeCell SP804 双通道定时器：实现自由运行、
 *          周期与单次三种计数模式、时钟分频换算、倒计数值实时计算以及
 *          面向客户机的中断电平模拟。
 *
 * The source has been largely adapted from QEMU 0.14.xx hw/arm_timer.c
 *
 * ARM PrimeCell Timer modules.
 *
 * Copyright (c) 2005-2006 CodeSourcery.
 * Written by Paul Brook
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

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC                 "SP804 Dual-Mode Timer Emulator"
#define MODULE_AUTHOR               "Anup Patel"
#define MODULE_LICENSE              "GPL"
#define MODULE_IPRIORITY            0
#define MODULE_INIT                 sp804_emulator_init
#define MODULE_EXIT                 sp804_emulator_exit

/** @name 定时器控制寄存器（TIMERn_CTRL）位定义
 *  @{
 */
#define TIMER_CTRL_ONESHOT          (1 << 0)  /**< 单次模式：计数到零后自动停止并使能位清零 */
#define TIMER_CTRL_32BIT            (1 << 1)  /**< 计数宽度：置位为 32 位，清零为 16 位 */
#define TIMER_CTRL_DIV16            (1 << 2)  /**< 参考时钟 16 分频 */
#define TIMER_CTRL_DIV256           (1 << 3)  /**< 参考时钟 256 分频 */
#define TIMER_CTRL_IE               (1 << 5)  /**< 中断输出使能 */
#define TIMER_CTRL_PERIODIC         (1 << 6)  /**< 周期模式：计数到零后重装初值继续计数 */
#define TIMER_CTRL_ENABLE           (1 << 7)  /**< 定时器使能 */
/** @} */

/** @name 控制寄存器组合掩码
 *  @{
 */
#define TIMER_CTRL_DIV_MASK         (TIMER_CTRL_DIV16 | TIMER_CTRL_DIV256)      /**< 分频位域掩码，用于检测分频设置是否变化 */
#define TIMER_CTRL_NOT_FREE_RUNNING (TIMER_CTRL_PERIODIC | TIMER_CTRL_ONESHOT)  /**< 周期与单次位组合，非零表示非自由运行模式 */
/** @} */

struct sp804_state;

/**
 * @brief SP804 单个定时器通道状态
 */
struct sp804_timer {
    struct sp804_state *state;              /**< 所属 SP804 双通道设备状态 */
    struct vmm_guest   *guest;              /**< 中断输出所归属的客户机 */
    vmm_timer_event_t   event;              /**< 关联的宿主定时器事件 */
    vmm_spinlock_t      lock;               /**< 保护寄存器与计数状态的自旋锁 */
    /* Configuration */
    uint32_t            ref_freq;           /**< 参考时钟频率，单位 Hz */
    uint32_t            freq;               /**< 分频后的实际计数频率，单位 Hz */
    uint32_t            irq;                /**< 模拟输出到客户机的中断号 */
    bool                maintain_irq_rate;  /**< 周期模式是否维持固定中断频率 */
    /* Registers */
    uint32_t            control;            /**< TIMERn_CTRL 控制寄存器 */
    uint32_t            value;              /**< 本次计数使用的倒计数初值（自由运行取全 1，否则取 limit） */
    uint64_t            value_tstamp;       /**< 本次计数起始的宿主时间戳，单位 ns */
    uint32_t            limit;              /**< TIMERn_LOAD/TIMERn_BGLOAD 重装值 */
    uint32_t            irq_level;          /**< 中断挂起标志（0 或 1） */
};

/**
 * @brief SP804 设备整体状态（两个定时器通道）
 */
struct sp804_state {
    struct sp804_timer t[2];    /**< 定时器通道数组，t[0] 对应 0x00~0x1F，t[1] 对应 0x20~0x3F */
    uint8_t            id[8];   /**< Timer ID 与 PrimeCell ID，供 0xFE0~0xFFF 只读区读取 */
};

/**
 * @brief 判断定时器中断是否应呈现给客户机
 * @param t 定时器通道指针
 * @return true 表示已有中断挂起、定时器已使能且中断输出已使能；否则 false
 */
static bool sp804_timer_interrupt_is_raised(struct sp804_timer *t)
{
    return (t->irq_level && (t->control & TIMER_CTRL_ENABLE) && (t->control & TIMER_CTRL_IE));
}

/**
 * @brief 依据当前中断状态升高或降低客户机侧的中断电平
 * @param t 定时器通道指针
 * @details 中断挂起且定时器与中断均使能时把 t->irq 电平置 1，其余情况一律置 0。
 */
static void sp804_timer_setirq(struct sp804_timer *t)
{
    if (sp804_timer_interrupt_is_raised(t)) {
        /*
         * The timer is enabled, the interrupt mode is enabled and
         * and an interrupt is pending ... So we can raise the
         * interrupt level to the guest OS
         */
        vmm_device_emulate_emulate_irq(t->guest, t->irq, 1);
    } else {
        /*
         * in all other cases, we need to lower the interrupt level.
         */
        vmm_device_emulate_emulate_irq(t->guest, t->irq, 0);
    }
}

/**
 * @brief 按控制寄存器的分频位换算实际计数频率
 * @param t 定时器通道指针
 * @return 参考频率 t->ref_freq 右移 0/4/8 位后的结果，即 1、16 或 256 分频后的频率，单位 Hz
 * @note 分频编码 (t->control >> 2) & 3 的 0 与 3 两种取值均按不分频处理。
 */
static uint32_t sp804_get_freq(struct sp804_timer *t)
{
    /* An array of dividers for our freq */
    static char freq_mul[4] = {0, 4, 8, 0};

    return (t->ref_freq >> freq_mul[(t->control >> 2) & 3]);
}

/**
 * @brief 按控制寄存器重装计数初值并（重新）启动宿主定时器事件
 * @param t 定时器通道指针
 * @details 定时器未使能时停止宿主事件；使能时先确定初值（自由运行取全 1，
 *          其余模式取 limit，16 位模式仅保留低 16 位），再把初值换算成纳秒延时。
 *          周期或自由运行模式下，若 maintain_irq_rate 为真，则依据上次时间戳
 *          跳过已消耗的周期以维持中断频率，并保证下次事件至少间隔 1 毫秒。
 * @note 调用者需持有 t->lock。
 */
static void sp804_timer_init_timer(struct sp804_timer *t)
{
    if (t->control & TIMER_CTRL_ENABLE) {
        uint64_t nsecs;
        /* Get a time stamp */
        uint64_t tstamp = vmm_timer_timestamp();

        if (!(t->control & TIMER_CTRL_NOT_FREE_RUNNING)) {
            /* Free running timer */
            t->value = 0xffffffff;
        } else {
            /* init the value with the limit value. */
            t->value = t->limit;
        }

        /* If only 16 bits, we keep the lower bytes */
        if (!(t->control & TIMER_CTRL_32BIT)) {
            t->value &= 0xffff;
        }

        /* If interrupt is not enabled then we are done */
        if (!(t->control & TIMER_CTRL_IE)) {
            if (t->value_tstamp == 0) {
                /* If value_tstamp was not set yet, we set it
                 * before leaving
                 */
                t->value_tstamp = tstamp;
            }

            return;
        }

        /* Now we need to compute our delay in nsecs. */
        nsecs = (uint64_t)t->value;

        /*
         * convert t->value in ns based on freq
         * We optimize the 1MHz case as this is the one that is
         * mostly used here (and this is easy).
         */
        if (nsecs) {
            if (t->freq == 1000000) {
                nsecs *= 1000;
            } else {
                nsecs = udiv64((nsecs * 1000000000), (uint64_t)t->freq);
            }

            /* compute the tstamp */
            if (t->maintain_irq_rate && t->value_tstamp && (!(t->control & TIMER_CTRL_ONESHOT))) {
                /* This is a restart of a periodic or free
                 * running timer
                 * We need to adjust our duration and start
                 * time to account for timer processing
                 * overhead and expired periods
                 */
                uint64_t adjust_duration = tstamp - t->value_tstamp;

                while (adjust_duration > nsecs) {
                    t->value_tstamp += nsecs;
                    adjust_duration -= nsecs;
                }

                /* Calculate nsecs after which next periodic event
                 * will be triggered.
                 * Ensure that next periodic event occurs atleast
                 * after 1 msec. (Our Limitation)
                 */
                if ((nsecs - adjust_duration) < 1000000) {
                    t->value_tstamp -= (nsecs - 1000000);
                    nsecs = 1000000;
                } else {
                    nsecs -= adjust_duration;
                }
            } else {
                /* This is a simple one shot timer
                 * OR
                 * The first run of a periodic timer
                 * OR
                 * Maintain irq rate is off for periodic timer
                 */
                t->value_tstamp = tstamp;
            }
        } else {
            t->value_tstamp = tstamp;
        }

        /*
         * We start our timer
         */
        if (vmm_timer_event_start(&t->event, nsecs) == VMM_ERR_FAIL) {
            /* FIXME: What should we do??? */
        }
    } else {
        /*
         * This timer is not enabled ...
         * To be safe, we stop the timer
         */
        if (vmm_timer_event_stop(&t->event) == VMM_ERR_FAIL) {
            /* FIXME: What should we do??? */
        }

        /*
         * At this point the timer should be frozen but could restart
         * at any time if the timer is enabled again through the ctrl
         * reg
         */
    }
}

/**
 * @brief 清除挂起的定时器中断并重新评估中断电平
 * @param t 定时器通道指针
 * @details 仅在 irq_level 为 1 时生效：清零后调用 sp804_timer_setirq 拉低电平，
 *          若为自由运行或周期模式则随即重启定时器。
 * @note 调用者需持有 t->lock。
 */
static void sp804_timer_clear_irq(struct sp804_timer *t)
{
    if (t->irq_level == 1) {
        t->irq_level = 0;
        sp804_timer_setirq(t);

        if (!(t->control & TIMER_CTRL_ONESHOT)) {
            /* this is either free running or periodic timer.
             * We restart the timer.
             */
            sp804_timer_init_timer(t);
        }
    }
}

/**
 * @brief 宿主定时器事件到期回调
 * @param event 到期的宿主定时器事件，其 private 字段指向对应的 sp804 定时器通道
 * @details 定时器仍处于使能状态时，在锁保护下把中断挂起标志置 1 并向客户机升高
 *          中断电平，单次模式同时清除 TIMER_CTRL_ENABLE 并复位时间戳；
 *          定时器已不使能时则改为清除中断，把中断电平降下来。
 */
static void sp804_timer_event(vmm_timer_event_t *event)
{
    struct sp804_timer *t = event->private;

    /* A timer event expired, if the timer is still activated,
     * and the level is low, we need to process it
     */
    if (t->control & TIMER_CTRL_ENABLE) {
        vmm_spin_lock(&t->lock);

        if (t->irq_level == 0) {
            /* We raise the interrupt */
            t->irq_level = 1;
            /* Raise an interrupt to the guest if required */
            sp804_timer_setirq(t);
        }

        if (t->control & TIMER_CTRL_ONESHOT) {
            /* If One shot timer, we disable it */
            t->control &= ~TIMER_CTRL_ENABLE;
            t->value_tstamp = 0;
        }

        vmm_spin_unlock(&t->lock);
    } else {
        /* The timer was not activated
         * So we need to lower the interrupt level (if raised)
         */
        sp804_timer_clear_irq(t);
    }
}

/**
 * @brief 计算定时器当前的倒计数剩余值
 * @param t 定时器通道指针
 * @return 距离计数到零的剩余 tick 数；定时器未使能时返回 0
 * @details 取宿主时间戳与 t->value_tstamp 的差值（ns），按 t->freq 换算成计数 tick
 *          （1MHz 时用移位近似除以 1000，1GHz 时无需换算），再按模式回绕：
 *          单次模式下直接相减且结果不小于 0；自由运行或周期模式下，初值为
 *          0xFFFFFFFF 或 0xFFFF 时按对应位宽掩码回绕，其余初值对 t->value 取模。
 * @note 调用者需持有 t->lock。
 */
static uint32_t sp804_timer_current_value(struct sp804_timer *t)
{
    uint32_t ret = 0;

    if (t->control & TIMER_CTRL_ENABLE) {
        /* How much nsecs since the timer was started */
        uint64_t cval = vmm_timer_timestamp() - t->value_tstamp;

        /* convert the computed time to freqency ticks */
        if (t->freq == 1000000) {
            /* Note: Timestamps are in nanosecs so we convert
             * nanosecs timestamp difference to microsecs timestamp
             * difference for 1MHz clock. To achive this we simply
             * have to divide timestamp difference by 1000, but in
             * integer arithmetic any integer divided by 1000
             * can be approximated as follows.
             * (a / 1000)
             * = (a / 1024) * (1024 / 1000)
             * = (a / 1024) + (a / 1024) * (24 / 1000)
             * = (a >> 10) + (a >> 10) * (3 / 125)
             * = (a >> 10) + (a >> 10) * (3 / 128) * (128 / 125)
             * = (a >> 10) + (a >> 10) * (3 / 128) +
             *          (a >> 10) * (3 / 128) * (3 / 125)
             * ~ (a >> 10) + (a >> 10) * (3 / 128) +
             *          (a >> 10) * (3 / 128) * (3 / 128)
             * ~ (a >> 10) + (((a >> 10) * 3) >> 7) +
             *                (((a >> 10) * 9) >> 14)
             */
            cval = cval >> 10;
            cval = cval + ((cval * 3) >> 7) + ((cval * 9) >> 14);
        } else if (t->freq != 1000000000) {
            cval = udiv64(cval * t->freq, (uint64_t)1000000000);
        }

        if (t->control & (TIMER_CTRL_ONESHOT)) {
            if (cval >= t->value) {
                ret = 0;
            } else {
                ret = t->value - (uint32_t)cval;
            }
        } else {
            /*
             * We need to convert this number of ticks (on 64 bits)
             * to a number on 32 bits.
             */
            switch (t->value) {
                case 0xFFFFFFFF:
                case 0xFFFF:
                    ret = t->value - ((uint32_t)cval & t->value);
                    break;

                default:
                    cval = umod64(cval, (uint64_t)t->value);
                    ret  = t->value - (uint32_t)cval;
                    break;
            }
        }
    }

    return ret;
}

/**
 * @brief 读取单个定时器的寄存器值
 * @param t 定时器通道指针
 * @param offset 通道内寄存器偏移：0x00 TIMERn_LOAD、0x04 TIMERn_VALUE、0x08 TIMERn_CTRL、
 *               0x10 TIMERn_RIS、0x14 TIMERn_MIS、0x18 TIMERn_BGLOAD
 * @param dst 输出指针，成功时写入 32 位寄存器值；未识别偏移时不被修改
 * @return 成功返回 VMM_OK；offset 未对应已实现寄存器时返回 VMM_ERR_FAIL
 * @note 0x10 返回原始中断挂起标志，0x14 返回经 TIMER_CTRL_IE 屏蔽后的状态。
 */
static int sp804_timer_read(struct sp804_timer *t, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    vmm_spin_lock(&t->lock);

    switch (offset >> 2) {
        case 0: /* TimerLoad */
        case 6: /* TimerBGLoad */
            *dst = t->limit;
            break;

        case 1: /* TimerValue */
            *dst = sp804_timer_current_value(t);
            break;

        case 2: /* TimerControl */
            *dst = t->control;
            break;

        case 4: /* TimerRIS */
            *dst = t->irq_level;
            break;

        case 5: /* TimerMIS */
            *dst = t->irq_level & ((t->control & TIMER_CTRL_IE) >> 5);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&t->lock);

    return rc;
}

/**
 * @brief 写入单个定时器的寄存器
 * @param t 定时器通道指针
 * @param offset 通道内寄存器偏移：0x00 TIMERn_LOAD、0x04 TIMERn_VALUE、0x08 TIMERn_CTRL、
 *               0x0C TIMERn_INTCLR、0x18 TIMERn_BGLOAD
 * @param src_mask 旧值保留掩码，置 1 的位保留寄存器原值（用于小于 32 位的写入）
 * @param src 待写入的值，仅取 src_mask 为 0 的那些位
 * @return 成功返回 VMM_OK；offset 未对应已实现寄存器时返回 VMM_ERR_FAIL
 * @details TIMERn_LOAD 改写重装值并立即重启定时器；TIMERn_VALUE 为只读，写入被忽略；
 *          TIMERn_CTRL 改写控制位，若分频位发生变化则重算计数频率，随后重启定时器；
 *          TIMERn_INTCLR 任意写入均清除中断；TIMERn_BGLOAD 只更新重装值供下次装载使用。
 */
static int sp804_timer_write(struct sp804_timer *t, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int rc = VMM_OK;
    int timer_divider_select;

    vmm_spin_lock(&t->lock);

    switch (offset >> 2) {
        case 0: /* TimerLoad */
            /* This update the limit and the timer value immediately */
            t->limit = (t->limit & src_mask) | (src & ~src_mask);
            sp804_timer_init_timer(t);
            break;

        case 1: /* TimerValue */
            /* ??? Guest seems to want to write to readonly register.
             * Ignore it.
             */
            break;

        case 2: /* TimerControl */
            timer_divider_select = t->control;
            t->control           = (t->control & src_mask) | (src & ~src_mask);

            if ((timer_divider_select & TIMER_CTRL_DIV_MASK) != (t->control & TIMER_CTRL_DIV_MASK)) {
                t->freq = sp804_get_freq(t);
            }

            sp804_timer_init_timer(t);
            break;

        case 3: /* TimerIntClr */
            /* Any write to this register clear the interrupt status */
            sp804_timer_clear_irq(t);
            break;

        case 6: /* TimerBGLoad */
            /* This will update the limit value for next interrupt
             * setting
             */
            t->limit = (t->limit & src_mask) | (src & ~src_mask);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    vmm_spin_unlock(&t->lock);

    return rc;
}

/**
 * @brief 复位单个定时器到上电默认状态
 * @param t 定时器通道指针
 * @return 恒返回 VMM_OK
 * @details 停止宿主事件后把重装值置 0xFFFFFFFF、控制寄存器仅保留 TIMER_CTRL_IE
 *          （即不使能计数），清空中断挂起标志与时间戳，重算分频后的计数频率，
 *          再拉低客户机中断电平，并调用 sp804_timer_init_timer 走一次装载流程
 *          （此时 ENABLE 未置位，仅确保宿主事件处于停止状态）。
 */
static int sp804_timer_reset(struct sp804_timer *t)
{
    vmm_spin_lock(&t->lock);

    vmm_timer_event_stop(&t->event);
    t->limit        = 0xFFFFFFFF;
    t->control      = TIMER_CTRL_IE;
    t->irq_level    = 0;
    t->freq         = sp804_get_freq(t);
    t->value_tstamp = 0;
    sp804_timer_setirq(t);
    sp804_timer_init_timer(t);

    vmm_spin_unlock(&t->lock);

    return VMM_OK;
}

/**
 * @brief 初始化单个定时器通道
 * @param t 定时器通道指针
 * @param guest 中断输出所归属的客户机
 * @param freq 参考时钟频率，单位 Hz（记录为 ref_freq，并按当前控制位换算 freq）
 * @param irq 模拟输出到客户机的中断号
 * @param maintain_irq_rate 为真时周期模式维持固定中断频率（补偿处理开销与已过期的周期）
 * @return 恒返回 VMM_OK
 * @note 调用前 t 应已由 vmm_zalloc 清零，故控制位为 0，freq 初值等于 freq 参数。
 */
static int sp804_timer_init(struct sp804_timer *t, struct vmm_guest *guest, uint32_t freq, uint32_t irq, bool maintain_irq_rate)
{
    INIT_TIMER_EVENT(&t->event, &sp804_timer_event, t);

    t->guest             = guest;
    t->ref_freq          = freq;
    t->freq              = sp804_get_freq(t);
    t->irq               = irq;
    t->maintain_irq_rate = maintain_irq_rate;
    INIT_SPIN_LOCK(&t->lock);

    return VMM_OK;
}

/**
 * @brief 释放单个定时器通道占用的资源
 * @param t 定时器通道指针（本实现未使用，宿主事件随状态内存一起释放）
 * @return 恒返回 VMM_OK
 */
static int sp804_timer_exit(struct sp804_timer *t)
{
    return VMM_OK;
}

/**
 * @brief 设备模拟器 8 位读回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移（0x00~0x1F 为通道 0，0x20~0x3F 为通道 1，
 *               0xFE0~0xFFF 为 Timer/PrimeCell ID 只读区）
 * @param dst 输出指针，成功时写入读值的低 8 位
 * @return 成功返回 VMM_OK；通道内未实现的寄存器偏移返回 VMM_ERR_FAIL
 */
static int sp804_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int                 rc     = VMM_OK;
    uint32_t            regval = 0x0;
    struct sp804_state *s      = edev->private;

    if (offset >= 0xfe0 && offset < 0x1000) {
        regval = s->id[(offset - 0xfe0) >> 2];
    } else {
        rc = sp804_timer_read(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, &regval);
    }

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 16 位读回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移（通道划分与 ID 只读区同 8 位读）
 * @param dst 输出指针，成功时写入读值的低 16 位
 * @return 成功返回 VMM_OK；通道内未实现的寄存器偏移返回 VMM_ERR_FAIL
 */
static int sp804_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int                 rc     = VMM_OK;
    uint32_t            regval = 0x0;
    struct sp804_state *s      = edev->private;

    if (offset >= 0xfe0 && offset < 0x1000) {
        regval = s->id[(offset - 0xfe0) >> 2];
    } else {
        rc = sp804_timer_read(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, &regval);
    }

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 32 位读回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移（通道划分与 ID 只读区同 8 位读）
 * @param dst 输出指针，成功时写入完整的 32 位读值
 * @return 成功返回 VMM_OK；通道内未实现的寄存器偏移返回 VMM_ERR_FAIL
 */
static int sp804_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    int                 rc     = VMM_OK;
    uint32_t            regval = 0x0;
    struct sp804_state *s      = edev->private;

    if (offset >= 0xfe0 && offset < 0x1000) {
        regval = s->id[(offset - 0xfe0) >> 2];
    } else {
        rc = sp804_timer_read(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, &regval);
    }

    if (!rc) {
        *dst = regval;
    }

    return rc;
}

/**
 * @brief 设备模拟器 8 位写回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移，0x00~0x1F 选通道 0，其余选通道 1
 * @param src 待写入的 8 位值，只替换目标寄存器的最低字节
 * @return 底层 sp804_timer_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int sp804_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    struct sp804_state *s = edev->private;

    return sp804_timer_write(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, 0xFFFFFF00, src);
}

/**
 * @brief 设备模拟器 16 位写回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移，0x00~0x1F 选通道 0，其余选通道 1
 * @param src 待写入的 16 位值，只替换目标寄存器的低半字
 * @return 底层 sp804_timer_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int sp804_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    struct sp804_state *s = edev->private;

    return sp804_timer_write(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, 0xFFFF0000, src);
}

/**
 * @brief 设备模拟器 32 位写回调
 * @param edev 模拟设备实例指针，其 private 为 sp804 设备状态
 * @param offset 设备基址内的寄存器偏移，0x00~0x1F 选通道 0，其余选通道 1
 * @param src 待写入的 32 位值，完整覆盖目标寄存器
 * @return 底层 sp804_timer_write 的状态码（成功 VMM_OK，未实现偏移 VMM_ERR_FAIL）
 */
static int sp804_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    struct sp804_state *s = edev->private;

    return sp804_timer_write(&s->t[(offset < 0x20) ? 0 : 1], offset & 0x1C, 0x00000000, src);
}

/**
 * @brief 设备模拟器复位回调，依次复位两个定时器通道
 * @param edev 模拟设备实例指针
 * @return 通道复位失败时返回其错误码，全部成功返回 VMM_OK
 * @note 底层 sp804_timer_reset 目前恒返回 VMM_OK，故此处结果总是 VMM_OK。
 */
static int sp804_emulator_reset(vmm_emulate_device_t *edev)
{
    int                 rc;
    struct sp804_state *s = edev->private;

    if (!(rc = sp804_timer_reset(&s->t[0])) && !(rc = sp804_timer_reset(&s->t[1]))) {
    }

    return rc;
}

/**
 * @brief 设备模拟器探测回调，分配并初始化 SP804 双通道状态
 * @param guest 客户机指针
 * @param edev 模拟设备实例指针，成功时其 private 指向新分配的状态
 * @param eid 匹配到的设备树节点 ID，其 data 指向 8 字节 Timer/PrimeCell ID
 * @return 成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；设备树缺少 interrupts 属性
 *         或通道初始化失败时返回对应的错误码
 * @details 两个通道的参考频率固定为 1MHz（SP804 硬件支持 32kHz~1MHz 可配置，
 *          此处未实现），并共用设备树 interrupts 属性中的第一个中断号。
 * @note 未提供 maintain_irq_rate 属性时按假处理；eid->data 为空时 ID 区保持全零；
 *       探测过程不执行复位，寄存器初值来自 vmm_zalloc 的清零结果。
 */
static int sp804_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                 rc = VMM_OK;
    uint32_t            irq;
    bool                mrate;
    struct sp804_state *s;

    s = vmm_zalloc(sizeof(struct sp804_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto sp804_emulator_probe_done;
    }

    if (eid->data) {
        s->id[0] = ((uint8_t *)eid->data)[0];
        s->id[1] = ((uint8_t *)eid->data)[1];
        s->id[2] = ((uint8_t *)eid->data)[2];
        s->id[3] = ((uint8_t *)eid->data)[3];
        s->id[4] = ((uint8_t *)eid->data)[4];
        s->id[5] = ((uint8_t *)eid->data)[5];
        s->id[6] = ((uint8_t *)eid->data)[6];
        s->id[7] = ((uint8_t *)eid->data)[7];
    }

    mrate = (vmm_device_tree_getattr(edev->node, "maintain_irq_rate")) ? TRUE : FALSE;

    rc    = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &irq, 0);

    if (rc) {
        goto sp804_emulator_probe_freestate_fail;
    }

    /* ??? The timers are actually configurable between 32kHz and 1MHz,
     * but we don't implement that.  */
    s->t[0].state = s;

    if ((rc = sp804_timer_init(&s->t[0], guest, 1000000, irq, mrate))) {
        goto sp804_emulator_probe_freestate_fail;
    }

    s->t[1].state = s;

    if ((rc = sp804_timer_init(&s->t[1], guest, 1000000, irq, mrate))) {
        goto sp804_emulator_probe_freestate_fail;
    }

    edev->private = s;

    goto sp804_emulator_probe_done;

sp804_emulator_probe_freestate_fail:
    vmm_free(s);
sp804_emulator_probe_done:
    return rc;
}

/**
 * @brief 设备模拟器移除回调，释放 SP804 状态并清空设备私有数据
 * @param edev 模拟设备实例指针
 * @return 状态为空或释放成功时返回 VMM_OK；通道退出失败时返回其错误码
 */
static int sp804_emulator_remove(vmm_emulate_device_t *edev)
{
    int                 rc;
    struct sp804_state *s = edev->private;

    if (s) {
        if ((rc = sp804_timer_exit(&s->t[0]))) {
            return rc;
        }

        if ((rc = sp804_timer_exit(&s->t[1]))) {
            return rc;
        }

        vmm_free(s);
        edev->private = NULL;
    }

    return VMM_OK;
}

/** @brief SP804 默认 ID 字节序列（前 4 字节 Timer ID，后 4 字节 PrimeCell ID） */
static const uint8_t sp804_ids[] = {
    /* Timer ID */
    0x04, 0x18, 0x14, 0,
    /* PrimeCell ID */
    0xd, 0xf0, 0x05, 0xb1};

/** @brief SP804 模拟器匹配的设备树节点 ID 表，data 指向默认 ID 字节序列 */
static struct vmm_device_tree_nodeid sp804_emuid_table[] = {
    {.type = "timer", .compatible = "primecell,sp804", .data = &sp804_ids},
    {/* end of list */},
};

/** @brief SP804 设备模拟器操作表，注册到设备模拟框架 */
static vmm_emulator_t sp804_emulator = {
    .name        = "sp804",
    .match_table = sp804_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = sp804_emulator_probe,
    .read8       = sp804_emulator_read8,
    .write8      = sp804_emulator_write8,
    .read16      = sp804_emulator_read16,
    .write16     = sp804_emulator_write16,
    .read32      = sp804_emulator_read32,
    .write32     = sp804_emulator_write32,
    .reset       = sp804_emulator_reset,
    .remove      = sp804_emulator_remove,
};

/**
 * @brief 模块初始化，向设备模拟框架注册 SP804 模拟器
 * @return 注册操作的状态码（成功 VMM_OK）
 */
static int __init sp804_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&sp804_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit sp804_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&sp804_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
