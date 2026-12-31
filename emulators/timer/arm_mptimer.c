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
 * @file arm_mptimer.c
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief ARM MP 私有定时器与看门狗模拟器
 *
 * @details 为 ARM 11MPCore 与 A9MP 实现每个 CPU 一对的私有外设定时器块
 *          与看门狗块：按参考时钟换算倒计数值、到期置挂起位并按控制寄存器
 *          使能位模拟输出每 CPU 中断，另导出寄存器读写与状态分配/复位接口。
 *
 * The source has been largely adapted from QEMU hw/arm_mptimer.c
 * and Xvisor emulators/timer/sp804.c
 *
 * Copyright (c) 2006-2007 CodeSourcery.
 * Copyright (c) 2011 Linaro Limited
 * Written by Paul Brook, Peter Maydell
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#define MODULE_DESC        "MPCore Private Timer and Watchdog Emulator"
#define MODULE_AUTHOR      "Sukanto Ghosh"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   0
#define MODULE_INIT        NULL
#define MODULE_EXIT        NULL

#define MAX_CPUS           4

#define NUM_TIMERS_PER_CPU 2

struct mptimer_state;

/**
 * @brief 单个定时器/看门狗块状态
 */
struct timer_block {
    /* Parent MPTimer block */
    struct mptimer_state *mptimer;      /**< 所属 MPTimer 设备状态 */

    /* Timer event for emulation */
    vmm_timer_event_t event;            /**< 到期时触发 timer_block_event 的宿主定时器事件 */

    /* Configuration */
    uint32_t cpu;                        /**< 本块绑定的虚拟 CPU 编号 */
    uint32_t irq;                        /**< 到期时向客户机模拟输出的中断号 */
    bool     is_wdt;                     /**< TRUE 表示看门狗块，FALSE 表示私有定时器块 */
    uint32_t freq;                       /**< 当前计数频率，单位 Hz（取自参考时钟） */

    /* Lock to protect registers */
    vmm_rwlock_t lock;                   /**< 保护寄存器与计数状态的读写锁 */

    /* Common Registers */
    uint32_t load;                       /**< 重装值（对应 LOAD 寄存器） */
    uint32_t count;                      /**< 当前倒计数值（对应 Counter 寄存器） */
    uint32_t control;                    /**< 控制寄存器值（见 TIMER_CTRL_* 位定义） */
    uint32_t status;                     /**< 中断挂起标志（0 或 1，对应 Interrupt status 寄存器） */

    /* Watchdog-only register */
    uint32_t wrst_status;                /**< 看门狗复位状态（到期置 1，写 1 清零） */
    uint32_t wdisable;                   /**< 看门狗禁用序列暂存值 */

    uint64_t tstamp;                     /**< 本次计数起始的宿主时间戳，单位 ns */
};

/**
 * @brief MPTimer 设备整体状态
 */
struct mptimer_state {
    struct vmm_guest *guest;             /**< 所属客户机实例 */
    uint32_t          num_cpu;           /**< 虚拟 CPU 数量 */
    uint32_t          ref_freq;          /**< 参考时钟（外设时钟）频率，单位 Hz */

    /* Array of (2 * num_cpu) timers */
    struct timer_block *timers;          /**< 定时器块数组：每 CPU 两项，偶数索引为定时器、奇数索引为看门狗 */
};

/** @name TIMERn_CONTROL 控制寄存器位定义
 *  @{
 */
#define TIMER_CTRL_ENABLE             (1 << 0)  /**< 定时器使能位 */
#define TIMER_CTRL_ARELOAD            (1 << 1)  /**< 自动重装（周期）模式位 */
#define TIMER_CTRL_IE                 (1 << 2)  /**< 中断输出使能位 */
#define TIMER_CTRL_WDM                (1 << 3)  /**< 看门狗模式位（仅看门狗块有效） */
#define TIMER_CTRL_SCALER(c)          ((c >> 8) & 0xff)   /**< 提取控制寄存器 [15:8] 位的 8 位分频系数（当前未实现分频） */
#define TIMER_CTRL_RESVD              (0xFFFF00F8)        /**< 控制寄存器保留位掩码，写入时按位清除 */
/** @} */

/**
 * @brief 获取定时器块的计数频率
 * @param timer 定时器块指针
 * @return 设备参考时钟频率，单位 Hz
 * @details TODO: 支持 Prescaling（按 TIMER_CTRL_SCALER 分频）尚未实现，
 *          目前始终返回未分频的参考频率。
 * @note 调用者需持有 timer->lock。
 */
#define __timer_block_get_freq(timer) (timer->mptimer->ref_freq)

/**
 * @brief 依据流逝的宿主时间实时计算定时器的当前倒计数值
 * @param timer 定时器块指针
 * @return 计数器寄存器应呈现的当前值；定时器未使能时返回 0
 * @details 先求取自 tstamp 以来经过的纳秒数并换算为计数频率下的 tick 数
 *          （1MHz 用移位近似除法）。自动重装模式下 tick 对 load 取模后
 *          返回 load - 余数；否则返回 count - tick，且消耗量超过初值时返回 0。
 * @note 调用者需持有 timer->lock。
 */
static uint32_t __timer_block_counter_value(struct timer_block *timer)
{
    uint32_t ret = 0;

    if (timer->control & TIMER_CTRL_ENABLE) {
        /* How much nsecs since the timer was started */
        uint64_t cval = vmm_timer_timestamp() - timer->tstamp;

        /* convert the computed time to freqency ticks */
        if (timer->freq == 1000000) {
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
        } else if (timer->freq != 1000000000) {
            cval = udiv64(cval * timer->freq, (uint64_t)1000000000);
        }

        if (timer->control & TIMER_CTRL_ARELOAD) {
            /*
             * We need to convert this number of ticks (on
             * 64 bits) to a number on 32 bits.
             */
            cval = umod64(cval, (uint64_t)timer->load);
            ret  = timer->load - (uint32_t)cval;
        } else {
            if (cval >= timer->count) {
                ret = 0;
            } else {
                ret = timer->count - (uint32_t)cval;
            }
        }
    }

    return ret;
}

/**
 * @brief 以当前计数值重启宿主定时器事件（重新计时）
 * @param timer 定时器块指针
 * @details 重置 tstamp 为当前宿主时间戳，把 count 个 tick 换算为纳秒延时
 *          （1MHz 直接乘 1000，其余频率用 64 位除法）后启动 timer->event；
 *          count 为 0 时不做任何操作。
 * @note 调用者需持有 timer->lock。
 */
static void __timer_block_reload(struct timer_block *timer)
{
    uint64_t nsecs;

    if (timer->count == 0) {
        return;
    }

    timer->tstamp = vmm_timer_timestamp();

    nsecs         = timer->count;

    if (timer->freq == 1000000) {
        nsecs *= 1000;
    } else {
        nsecs = udiv64((nsecs * 1000000000), (uint64_t)timer->freq);
    }

    vmm_timer_event_start(&timer->event, nsecs);
}

/**
 * @brief 按控制寄存器状态升高或降低客户机侧的每 CPU 中断电平
 * @param timer   定时器块指针，提供 guest、irq、cpu 与挂起状态
 * @param control 用作判据的控制寄存器值（使能位与中断使能位）
 * @details 当 control 同时置位 TIMER_CTRL_ENABLE 与 TIMER_CTRL_IE 时，
 *          以当前 timer->status 作为电平模拟输出每 CPU 中断；否则电平置 0。
 */
static inline void timer_block_update_irq(struct timer_block *timer, uint32_t control)
{
    if ((control & TIMER_CTRL_ENABLE) && (control & TIMER_CTRL_IE)) {
        vmm_device_emulate_emulate_per_cpu_irq(timer->mptimer->guest, timer->irq, timer->cpu, timer->status);
    } else {
        vmm_device_emulate_emulate_per_cpu_irq(timer->mptimer->guest, timer->irq, timer->cpu, 0);
    }
}

/**
 * @brief 宿主定时器事件到期回调：模拟计数到零
 * @param event 到期的宿主定时器事件，其 private 指向对应的定时器块
 * @details 在写锁保护下置中断挂起位 status=1；若为看门狗模式（WDM）同时置
 *          wrst_status=1（复位动作尚未实现，TODO）并清零计数值，随后按当前
 *          控制寄存器更新客户机中断电平。
 */
static void timer_block_event(vmm_timer_event_t *event)
{
    uint32_t            control;
    struct timer_block *timer = event->private;

    vmm_write_lock(&(timer->lock));

    timer->status = 1;
    control       = timer->control;

    if (control & TIMER_CTRL_WDM) {
        timer->wrst_status = 1;
        /* TODO: Watchdog reset logic */
    }

    timer->count = 0;

    vmm_write_unlock(&timer->lock);

    timer_block_update_irq(timer, control);
}

/**
 * @brief 读取 MPTimer 私有外设寄存器（供模拟器前端 xport 导出）
 * @param s      MPTimer 设备状态指针
 * @param offset 寄存器偏移：0x00~0x1F 为当前 vCPU 的私有定时器，
 *               0x20~0x37 为看门狗（内部按 offset-0x20 访问看门狗块）
 * @param dst    读出值存放地址，依次可取回 load、实时倒计数值、control、
 *               中断挂起状态或看门狗复位状态
 * @return VMM_OK 表示读取成功；VMM_ERR_FAIL 表示当前 vCPU 无效、vCPU 所属
 *         guest 与设备不符、vCPU 编号越界或 offset >= 0x38
 * @note 读偏移 0x14（只写的看门狗禁用寄存器）及未定义偏移时直接返回 0，
 *       该路径在释放读锁之前 return，存在读写锁泄漏的代码隐患。
 */
int mptimer_reg_read(struct mptimer_state *s, uint32_t offset, uint32_t *dst)
{
    struct timer_block *timer;
    vmm_vcpu_t         *vcpu;
    uint32_t            cpu = 0;

    vcpu                    = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    cpu = vcpu->subid;

    if (cpu >= s->num_cpu) {
        return VMM_ERR_FAIL;
    }

    if (offset >= 0x38) {
        return VMM_ERR_FAIL;
    } else if (offset < 0x20) {
        /* Private Timer */
        timer = &(s->timers[(2 * cpu)]);
    } else {
        /* Watchdog timer */
        timer = &(s->timers[(2 * cpu) + 1]);
        offset -= 0x20;
    }

    vmm_read_lock(&(timer->lock));

    switch (offset) {
        case 0x0: /* Load */
            *dst = timer->load;
            break;

        case 0x4: /* Counter.  */
            *dst = __timer_block_counter_value(timer);
            break;

        case 0x8: /* Control.  */
            *dst = timer->control;
            break;

        case 0xC: /* Interrupt status.  */
            *dst = timer->status;
            break;

        case 0x10:
            /* Watchdog status */
            *dst = timer->wrst_status;
            break;

        case 0x14:

        /* Watchdog disable */
        /* Write-only register */
        default:
            return 0;
    }

    vmm_read_unlock(&timer->lock);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(mptimer_reg_read);

/**
 * @brief 写入 MPTimer 私有外设寄存器（供模拟器前端 xport 导出）
 * @param s        MPTimer 设备状态指针
 * @param offset   寄存器偏移：0x00~0x1F 为私有定时器，0x20~0x37 为看门狗；
 *                 写 0x0（Load）因 case 贯穿会同时把 count 置为同一写入值
 * @param src_mask 位写掩码（本实现未使用，直接忽略）
 * @param src      写入值：重装后按保留位掩码过滤写 control、写 1 清除中断
 *                 挂起位与看门狗复位状态、看门狗禁用需依次写入
 *                 0x12345678/0x87654321 魔数序列
 * @return VMM_OK 表示写入成功；VMM_ERR_FAIL 表示当前 vCPU 无效、vCPU 所属
 *         guest 与设备不符、vCPU 编号越界或 offset >= 0x38
 * @details 清除中断挂起位后会在自动重装模式下重装计数值并重启宿主事件，
 *          且使能/中断使能均置位时按新状态更新客户机中断电平。
 */
int mptimer_reg_write(struct mptimer_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    bool                update_irq = FALSE;
    bool                try_reload = FALSE;
    struct timer_block *timer;
    vmm_vcpu_t         *vcpu;
    uint32_t            cpu = 0, old, control;

    vcpu                    = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    cpu = vcpu->subid;

    if (cpu >= s->num_cpu) {
        return VMM_ERR_FAIL;
    }

    if (offset >= 0x38) {
        return VMM_ERR_FAIL;
    } else if (offset < 0x20) {
        /* Private Timer */
        timer = &(s->timers[(cpu << 1)]);
    } else {
        /* Watchdog timer */
        timer = &(s->timers[(cpu << 1) + 1]);
        offset -= 0x20;
    }

    vmm_write_lock(&timer->lock);

    switch (offset) {
        case 0x0: /* Load */
            timer->load = src;

        /* Fall through.  */
        case 0x4: /* Counter.  */
            if ((timer->control & TIMER_CTRL_ENABLE) && timer->count) {
                /* Cancel the previous timer.  */
                vmm_timer_event_stop(&timer->event);
            }

            timer->count = src;

            if (timer->control & TIMER_CTRL_ENABLE) {
                __timer_block_reload(timer);
            }

            break;

        case 0x8: /* Control.  */
            old            = timer->control;
            timer->control = (src & ~TIMER_CTRL_RESVD);

            if (old & TIMER_CTRL_WDM) {
                timer->control |= TIMER_CTRL_WDM;
            }

            timer->freq = __timer_block_get_freq(timer);

            if (((old & TIMER_CTRL_ENABLE) == 0) && (src & TIMER_CTRL_ENABLE)) {
                if (timer->count == 0 && (timer->control & TIMER_CTRL_ARELOAD)) {
                    timer->count = timer->load;
                }

                __timer_block_reload(timer);
            }

            break;

        case 0xc: /* Interrupt status.  */
            timer->status &= ~(src & 1);
            update_irq = TRUE;
            try_reload = TRUE;
            control    = timer->control;
            break;

        case 0x10:
            /* Watchdog Reset status */
            timer->wrst_status &= ~(src & 1);
            break;

        case 0x14:

            /* Watchdog Disable */
            if (src == 0x12345678) {
                timer->wdisable = 0x12345678;
            } else if ((src == 0x87654321) && (timer->wdisable == 0x12345678)) {
                timer->control &= ~TIMER_CTRL_WDM;
            } else {
                timer->wdisable = 0;
            }

            break;
        default:
            break;
    }

    vmm_write_unlock(&timer->lock);

    if (update_irq) {
        timer_block_update_irq(timer, control);
    }

    if (try_reload) {
        if (control & TIMER_CTRL_ARELOAD) {
            vmm_write_lock(&timer->lock);
            timer->count = timer->load;
            __timer_block_reload(timer);
            vmm_write_unlock(&timer->lock);
        }
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(mptimer_reg_write);

/**
 * @brief 复位 MPTimer 设备的全部定时器块
 * @param mpt MPTimer 设备状态指针
 * @return 恒为 VMM_OK
 * @details 逐个定时器块在写锁下停止宿主事件、清零 load/control/status/
 *          tstamp/wdisable 并重取参考频率，锁外把中断电平降为 0。
 */
int mptimer_state_reset(struct mptimer_state *mpt)
{
    int i;

    for (i = 0; i < (2 * mpt->num_cpu); i++) {
        struct timer_block *timer = &(mpt->timers[i]);

        vmm_write_lock(&timer->lock);

        vmm_timer_event_stop(&timer->event);
        timer->load     = 0;
        timer->control  = 0;
        timer->status   = 0;
        timer->tstamp   = 0;
        timer->wdisable = 0;
        timer->freq     = __timer_block_get_freq(timer);

        vmm_write_unlock(&timer->lock);

        timer_block_update_irq(timer, 0x0);
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(mptimer_state_reset);

/**
 * @brief 释放 MPTimer 设备状态及其定时器块数组
 * @param s MPTimer 设备状态指针，允许为 NULL（此时不做任何操作）
 * @return 恒为 VMM_OK
 */
int mptimer_state_free(struct mptimer_state *s)
{
    int rc = VMM_OK;

    if (s) {
        if (s->timers) {
            vmm_free(s->timers);
        }

        vmm_free(s);
    }

    return rc;
}

VMM_ERR_XPORT_SYMBOL(mptimer_state_free);

/**
 * @brief 分配并初始化 MPTimer 设备状态
 * @param guest     所属客户机实例
 * @param edev      关联的模拟设备（本实现未使用）
 * @param num_cpu   虚拟 CPU 数量，决定定时器块总数（2 * num_cpu）
 * @param periphclk 外设参考时钟频率，单位 Hz，存入 ref_freq
 * @param timer_irq 偶数索引私有定时器块共享的模拟中断号
 * @param wdt_irq   奇数索引看门狗块共享的模拟中断号
 * @return 新建的 MPTimer 状态指针；状态或定时器块数组分配失败时返回 NULL
 * @details 每个定时器块按索引 i 绑定：irq 取 wdt_irq（i 为奇数）或
 *          timer_irq（i 为偶数），cpu 为 i >> 1，is_wdt 为 i & 1，
 *          并初始化读写锁与到期回调为 timer_block_event 的定时器事件。
 * @note 定时器块数组分配失败时仅释放状态结构本身。
 */
struct mptimer_state *mptimer_state_alloc(
    struct vmm_guest *guest, vmm_emulate_device_t *edev, uint32_t num_cpu, uint32_t periphclk, uint32_t timer_irq, uint32_t wdt_irq)
{
    struct mptimer_state *s = NULL;
    int                   i;

    s = vmm_zalloc(sizeof(struct mptimer_state));

    if (!s) {
        goto mptimer_state_alloc_done;
    }

    s->guest    = guest;
    s->num_cpu  = num_cpu;
    s->ref_freq = periphclk;

    s->timers   = vmm_zalloc(NUM_TIMERS_PER_CPU * s->num_cpu * sizeof(struct timer_block));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!s->timers) {
        goto mptimer_timerblock_alloc_failed;
    }

    /* Init the timer blocks */
    for (i = 0; i < (NUM_TIMERS_PER_CPU * num_cpu); i++) {
        s->timers[i].mptimer = s;
        s->timers[i].irq     = (i & 0x1) ? wdt_irq : timer_irq;
        s->timers[i].cpu     = (i >> 1);
        s->timers[i].is_wdt  = (i & 0x1);
        INIT_RW_LOCK(&(s->timers[i].lock));
        INIT_TIMER_EVENT(&s->timers[i].event, &timer_block_event, &(s->timers[i]));
    }

    goto mptimer_state_alloc_done;

mptimer_timerblock_alloc_failed:
    vmm_free(s);
    s = NULL;

mptimer_state_alloc_done:
    return s;
}

VMM_ERR_XPORT_SYMBOL(mptimer_state_alloc);

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
