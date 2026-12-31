/**
 * @file emulators/timer/hpet.c
 * @brief 中文简要说明
 */
/*
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file hpet.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 高精度事件定时器（HPET）模拟器
 * @details 以软件方式模拟 HPET 设备的主计数器、比较器与中断路由行为。
 *
 * This work is derived from Qemu/hw/timer/hpet.c
 *
 *  Copyright (c) 2007 Alexander Graf
 *  Copyright (c) 2008 IBM Corporation
 *
 *  Authors: Beth Kon <bkon@us.ibm.com>
 *
 * This driver attempts to emulate an HPET device in software.
 */

#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#include <libs/mathlib.h>

#include <emu/hpet.h>
#include <emu/i8254.h>
#include <emu/rtc/mc146818rtc.h>

// #define HPET_DEBUG
#ifdef HPET_DEBUG
#define DPRINTF vmm_printf
#else
#define DPRINTF(...)
#endif

#define HPET_MSI_SUPPORT 0

#define MODULE_DESC      "High Precision Event Timer Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      hpet_emulator_init
#define MODULE_EXIT      hpet_emulator_exit

struct hpet_state;

/**
 * @brief HPET 单个定时器通道状态
 */
typedef struct hpet_timer { /* timers */
    uint8_t            tn;      /**< 定时器编号 */
    vmm_timer_event_t  timer;   /**< 关联的宿主定时器事件 */
    struct hpet_state *state;   /**< 所属 HPET 全局状态 */
    /* Memory-mapped, software visible timer registers */
    uint64_t           config;  /**< 配置/能力寄存器 */
    uint64_t           cmp;     /**< 比较器寄存器 */
    uint64_t           fsb;     /**< FSB（消息信号）中断路由寄存器 */
    /* Hidden register state */
    uint64_t           period;    /**< 最近一次写入比较器的值，即周期 */
    uint8_t            wrap_flag; /**< 一次性 32 位模式下计数器回绕标记：
                                   * 下次到期才是真正的定时器溢出。
                                   */
} hpet_timer_t;

/**
 * @brief HPET 设备整体状态
 */
typedef struct hpet_state {
    struct vmm_guest *guest;         /**< 所属客户机 */

    uint64_t          hpet_offset;   /**< 主计数器与宿主时钟的时间偏移 */
    uint32_t          irqs[HPET_NUM_IRQ_ROUTES]; /**< 中断路由号到 IRQ 的映射表 */
    uint32_t          flags;         /**< 设备能力标志（如 MSI 支持） */
    uint8_t           rtc_irq_level; /**< RTC 输出引脚当前电平 */
    uint32_t          pit_enabled;   /**< 遗留模式下用于替换 PIT 的 IRQ 号 */
    uint32_t          num_timers;    /**< 实际启用的定时器数量 */
    uint32_t          intcap;        /**< 可用的 I/O APIC 中断路由能力位图 */
    struct hpet_timer timer[HPET_MAX_TIMERS]; /**< 定时器通道数组 */

    /* Memory-mapped, software visible registers */
    uint64_t capability;   /**< 能力寄存器 */
    uint64_t config;       /**< 全局配置寄存器 */
    uint64_t isr;          /**< 中断状态寄存器 */
    uint64_t hpet_counter; /**< 主计数器（禁用时保存的计数值） */
    uint32_t hpet_id;      /**< 实例编号 */
} hpet_state_t;

/**
 * @brief 判断 HPET 是否处于遗留替换模式
 * @param s HPET 全局状态指针
 * @return 处于遗留模式时返回非 0，否则返回 0
 */
static uint32_t hpet_in_legacy_mode(struct hpet_state *s)
{
    return s->config & HPET_CFG_LEGACY;
}

/**
 * @brief 获取定时器配置的中断路由号
 * @param timer 定时器通道指针
 * @return 从配置寄存器路由域解出的中断路由号
 */
static uint32_t timer_int_route(struct hpet_timer *timer)
{
    return (timer->config & HPET_TN_INT_ROUTE_MASK) >> HPET_TN_INT_ROUTE_SHIFT;
}

/**
 * @brief 判断定时器是否启用了 FSB（消息信号）中断路由
 * @param t 定时器通道指针
 * @return 启用 FSB 路由时返回非 0，否则返回 0
 */
static uint32_t timer_fsb_route(struct hpet_timer *t)
{
    return t->config & HPET_TN_FSB_ENABLE;
}

/**
 * @brief 判断 HPET 主计数器与中断生成是否已使能
 * @param s HPET 全局状态指针
 * @return 已使能时返回非 0，否则返回 0
 */
static uint32_t hpet_enabled(struct hpet_state *s)
{
    return s->config & HPET_CFG_ENABLE;
}

/**
 * @brief 判断定时器是否工作在周期模式
 * @param t 定时器通道指针
 * @return 周期模式返回非 0，否则返回 0
 */
static uint32_t timer_is_periodic(struct hpet_timer *t)
{
    return t->config & HPET_TN_PERIODIC;
}

/**
 * @brief 判断单个定时器是否已使能
 * @param t 定时器通道指针
 * @return 已使能时返回非 0，否则返回 0
 */
static uint32_t timer_enabled(struct hpet_timer *t)
{
    return t->config & HPET_TN_ENABLE;
}

/**
 * @brief 以 32 位回绕语义判断时刻 a 是否晚于时刻 b
 * @param a 待比较的时间戳（ticks）
 * @param b 参考时间戳（ticks）
 * @return a 晚于 b 时返回非 0，否则返回 0
 */
static uint32_t hpet_time_after(uint64_t a, uint64_t b)
{
    return ((int32_t)(b) - (int32_t)(a) < 0);
}

/**
 * @brief 以 64 位回绕语义判断时刻 a 是否晚于时刻 b
 * @param a 待比较的时间戳（ticks）
 * @param b 参考时间戳（ticks）
 * @return a 晚于 b 时返回非 0，否则返回 0
 */
static uint32_t hpet_time_after64(uint64_t a, uint64_t b)
{
    return ((int64_t)(b) - (int64_t)(a) < 0);
}

/**
 * @brief 将 HPET ticks 数换算为纳秒
 * @param value 以 ticks 计的时间值
 * @return 对应的纳秒数
 */
static uint64_t ticks_to_ns(uint64_t value)
{
    return (muldiv64(value, HPET_CLK_PERIOD, FS_PER_NS));
}

/**
 * @brief 将纳秒换算为 HPET ticks 数
 * @param value 以纳秒计的时间值
 * @return 对应的 ticks 数
 */
static uint64_t ns_to_ticks(uint64_t value)
{
    return (muldiv64(value, FS_PER_NS, HPET_CLK_PERIOD));
}

/**
 * @brief 按可写掩码合并寄存器新值，保留不可写位段的旧值
 * @param new 待写入的新值
 * @param old 寄存器的旧值
 * @param mask 可写位掩码
 * @return 合并后的寄存器值
 */
static uint64_t hpet_fixup_reg(uint64_t new, uint64_t old, uint64_t mask)
{
    new &= mask;
    new |= old & ~mask;
    return new;
}

/**
 * @brief 判断掩码位段是否由 0 翻转为 1（被激活）
 * @param old 旧寄存器值
 * @param new 新寄存器值
 * @param mask 关注的位掩码
 * @return 该位段被激活时返回非 0，否则返回 0
 */
static int activating_bit(uint64_t old, uint64_t new, uint64_t mask)
{
    return (!(old & mask) && (new &mask));
}

/**
 * @brief 判断掩码位段是否由 1 翻转为 0（被关闭）
 * @param old 旧寄存器值
 * @param new 新寄存器值
 * @param mask 关注的位掩码
 * @return 该位段被关闭时返回非 0，否则返回 0
 */
static int deactivating_bit(uint64_t old, uint64_t new, uint64_t mask)
{
    return ((old & mask) && !(new &mask));
}

/**
 * @brief 读取 HPET 主计数器的当前 ticks 值
 * @param s HPET 全局状态指针
 * @return 当前主计数值（ticks），由宿主时间戳加偏移换算得到
 */
static uint64_t hpet_get_ticks(struct hpet_state *s)
{
    return ns_to_ticks(vmm_timer_timestamp() + s->hpet_offset);
}

/**
 * @brief 计算比较器值与当前 ticks 之间的差值
 * @param t 定时器通道指针
 * @param current 当前主计数值（ticks）
 * @return 距离到期的 ticks 差值（至少为 1）
 */
static inline uint64_t hpet_calculate_diff(struct hpet_timer *t, uint64_t current)
{
    if (t->config & HPET_TN_32BIT) {
        uint32_t diff, cmp;

        cmp  = (uint32_t)t->cmp;
        diff = cmp - (uint32_t)current;
        diff = (int32_t)diff > 0 ? diff : (uint32_t)1;
        return (uint64_t)diff;
    } else {
        uint64_t diff, cmp;

        cmp  = t->cmp;
        diff = cmp - current;
        diff = (int64_t)diff > 0 ? diff : (uint64_t)1;
        return diff;
    }
}

/**
 * @brief 更新指定定时器路由的输出中断电平
 * @param timer 定时器通道指针
 * @param set 非 0 表示置位/触发中断，0 表示清除中断
 * @details 根据遗留模式、FSB 路由、电平/边沿触发等配置，决定改写 ISR
 *          位或通过 vmm_device_emulate_emulate_irq 注入 IRQ。
 */
static void update_irq(struct hpet_timer *timer, int set)
{
    uint64_t           mask;
    struct hpet_state *s;
    int                route;

    if (timer->tn <= 1 && hpet_in_legacy_mode(timer->state)) {
        /* if LegacyReplacementRoute bit is set, HPET specification requires
         * timer0 be routed to IRQ0 in NON-APIC or IRQ2 in the I/O APIC,
         * timer1 be routed to IRQ8 in NON-APIC or IRQ8 in the I/O APIC.
         */
        route = (timer->tn == 0) ? 0 : RTC_ISA_IRQ;
    } else {
        route = timer_int_route(timer);
    }

    s    = timer->state;
    mask = 1 << timer->tn;

    if (!set || !timer_enabled(timer) || !hpet_enabled(timer->state)) {
        s->isr &= ~mask;

        if (!timer_fsb_route(timer)) {
#define ISA_NUM_IRQS 16

            /* fold the ICH PIRQ# pin's internal inversion logic into hpet */
            if (route >= ISA_NUM_IRQS) {
                vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 1);
            } else {
                vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 0);
            }
        }
    } else if (timer_fsb_route(timer)) {
#if 0
        stl_le_phys(&address_space_memory,
                    timer->fsb >> 32, timer->fsb & 0xffffffff);
#endif
        vmm_panic("Write to fsb route\n");
    } else if (timer->config & HPET_TN_TYPE_LEVEL) {
        s->isr |= mask;

        /* fold the ICH PIRQ# pin's internal inversion logic into hpet */
        if (route >= ISA_NUM_IRQS) {
            vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 0);
        } else {
            vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 1);
        }
    } else {
        s->isr &= ~mask;
        vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 1);
        vmm_device_emulate_emulate_irq(s->guest, s->irqs[route], 0);
    }
}

/**
 * @brief 定时器到期回调
 * @param event 触发的宿主定时器事件，其 private 指向对应的 hpet_timer
 * @details 周期模式下调价比较器并重新挂载下一次到期；一次性 32 位模式下
 *          处理计数器回绕；最后通过 update_irq 触发中断。
 */
static void hpet_timer(vmm_timer_event_t *event)
{
    struct hpet_timer *t = event->private;
    uint64_t           diff;

    uint64_t period   = t->period;
    uint64_t cur_tick = hpet_get_ticks(t->state);

    if (timer_is_periodic(t) && period != 0) {
        if (t->config & HPET_TN_32BIT) {
            while (hpet_time_after(cur_tick, t->cmp)) {
                t->cmp = (uint32_t)(t->cmp + t->period);
            }
        } else {
            while (hpet_time_after64(cur_tick, t->cmp)) {
                t->cmp += period;
            }
        }

        diff = hpet_calculate_diff(t, cur_tick);
        vmm_timer_event_stop(&t->timer);
        vmm_timer_event_start(&t->timer, vmm_timer_timestamp() + (int64_t)ticks_to_ns(diff));
    } else if (t->config & HPET_TN_32BIT && !timer_is_periodic(t)) {
        if (t->wrap_flag) {
            diff = hpet_calculate_diff(t, cur_tick);
            vmm_timer_event_stop(&t->timer);
            vmm_timer_event_start(&t->timer, vmm_timer_timestamp() + (int64_t)ticks_to_ns(diff));
            t->wrap_flag = 0;
        }
    }

    update_irq(t, 1);
}

/**
 * @brief 依据当前比较器值设置（重新挂载）定时器到期
 * @param t 定时器通道指针
 * @details 一次性 32 位模式下，若计数器先于比较器回绕，则先把到期提前到
 *          回绕点并置位 wrap_flag，以满足规范要求的双中断行为。
 */
static void hpet_set_timer(struct hpet_timer *t)
{
    uint64_t diff;
    uint32_t wrap_diff; /* 距计数器回绕还有多少 ticks */
    uint64_t cur_tick = hpet_get_ticks(t->state);

    /* whenever new timer is being set up, make sure wrap_flag is 0 */
    t->wrap_flag      = 0;
    diff              = hpet_calculate_diff(t, cur_tick);

    /* hpet spec says in one-shot 32-bit mode, generate an interrupt when
     * counter wraps in addition to an interrupt with comparator match.
     */
    if (t->config & HPET_TN_32BIT && !timer_is_periodic(t)) {
        wrap_diff = 0xffffffff - (uint32_t)cur_tick;

        if (wrap_diff < (uint32_t)diff) {
            diff         = wrap_diff;
            t->wrap_flag = 1;
        }
    }

    vmm_timer_event_stop(&t->timer);
    vmm_timer_event_start(&t->timer, vmm_timer_timestamp() + (int64_t)ticks_to_ns(diff));
}

/**
 * @brief 撤销定时器到期并清除其中断
 * @param t 定时器通道指针
 */
static void hpet_del_timer(struct hpet_timer *t)
{
    vmm_timer_event_stop(&t->timer);
    update_irq(t, 0);
}

/**
 * @brief 模拟 HPET 寄存器空间的读操作
 * @param s HPET 全局状态指针
 * @param addr 相对于设备基地址的偏移
 * @param dst 读出值的输出指针，可为 NULL（为 NULL 时仅做合法性检查）
 * @return 成功返回 VMM_OK；定时器编号越界返回 VMM_ERR_RANGE；
 *         访问只读/保留偏移返回 VMM_ERR_INVALID
 */
static int hpet_ram_read(struct hpet_state *s, physical_addr_t addr, uint64_t *dst)
{
    uint64_t cur_tick, index, retval;

    DPRINTF("qemu: Enter hpet_ram_readl at 0x%lx\n", addr);
    index = addr;

    /*address range of all TN regs*/
    if (index >= 0x100 && index <= 0x3ff) {
        uint8_t            timer_id = (addr - 0x100) / 0x20;
        struct hpet_timer *timer    = &s->timer[timer_id];

        if (timer_id > s->num_timers) {
            DPRINTF("qemu: timer id out of range\n");
            return VMM_ERR_RANGE;
        }

        switch ((addr - 0x100) % 0x20) {
            case HPET_TN_CFG:
                retval = timer->config;
                break;

            case HPET_TN_CFG + 4:  // Interrupt capabilities
                retval = timer->config >> 32;
                break;

            case HPET_TN_CMP:  // comparator register
                retval = timer->cmp;
                break;

            case HPET_TN_CMP + 4:
                retval = timer->cmp >> 32;
                break;

            case HPET_TN_ROUTE:
                retval = timer->fsb;
                break;

            case HPET_TN_ROUTE + 4:
                retval = timer->fsb >> 32;
                break;

            default:
                DPRINTF("qemu: invalid hpet_ram_readl\n");
                return VMM_ERR_INVALID;
        }
    } else {
        switch (index) {
            case HPET_ID:
                retval = s->capability;
                break;

            case HPET_PERIOD:
                retval = s->capability >> 32;
                break;

            case HPET_CFG:
                retval = s->config;
                break;

            case HPET_CFG + 4:
                DPRINTF("qemu: invalid HPET_CFG + 4 hpet_ram_readl\n");
                return VMM_ERR_INVALID;

            case HPET_COUNTER:
                if (hpet_enabled(s)) {
                    cur_tick = hpet_get_ticks(s);
                } else {
                    cur_tick = s->hpet_counter;
                }

                DPRINTF("qemu: reading counter  = 0x%llx", cur_tick);
                retval = cur_tick;
                break;

            case HPET_COUNTER + 4:
                if (hpet_enabled(s)) {
                    cur_tick = hpet_get_ticks(s);
                } else {
                    cur_tick = s->hpet_counter;
                }

                DPRINTF("qemu: reading counter + 4  = 0x%llx\n", cur_tick);
                retval = (cur_tick >> 32);
                break;

            case HPET_STATUS:
                retval = s->isr;
                break;

            default:
                DPRINTF("qemu: invalid hpet_ram_readl\n");
                return VMM_ERR_INVALID;
        }
    }

    if (dst) {
        *dst = retval;
    }

    return VMM_OK;
}

/**
 * @brief 模拟 HPET 寄存器空间的写操作
 * @param s HPET 全局状态指针
 * @param addr 相对于设备基地址的偏移
 * @param mask 写位掩码；本实现未使用该参数，仅按 value 更新寄存器
 * @param value 待写入的值
 * @return 成功返回 VMM_OK；定时器编号越界返回 VMM_ERR_RANGE；
 *         访问非法偏移返回 VMM_ERR_INVALID
 * @note 会先调用 hpet_ram_read 取回旧值，以便比较位翻转并按需重挂定时器。
 */
static int hpet_ram_write(struct hpet_state *s, physical_addr_t addr, uint64_t mask, uint64_t value)
{
    int      i;
    uint64_t old_val, new_val, val, index;

    DPRINTF("qemu: Enter hpet_ram_writel at 0x%llx = 0x%llx\n", addr, value);
    index = addr;
    hpet_ram_read(s, addr, &old_val);
    new_val = value;

    /*address range of all TN regs*/
    if (index >= 0x100 && index <= 0x3ff) {
        uint8_t            timer_id = (addr - 0x100) / 0x20;
        struct hpet_timer *timer    = &s->timer[timer_id];

        DPRINTF("qemu: hpet_ram_writel timer_id = %lx\n", timer_id);

        if (timer_id > s->num_timers) {
            DPRINTF("qemu: timer id out of range\n");
            return VMM_ERR_RANGE;
        }

        switch ((addr - 0x100) % 0x20) {
            case HPET_TN_CFG:
                DPRINTF("qemu: hpet_ram_writel HPET_TN_CFG\n");

                if (activating_bit(old_val, new_val, HPET_TN_FSB_ENABLE)) {
                    update_irq(timer, 0);
                }

                val           = hpet_fixup_reg(new_val, old_val, HPET_TN_CFG_WRITE_MASK);
                timer->config = (timer->config & 0xffffffff00000000ULL) | val;

                if (new_val & HPET_TN_32BIT) {
                    timer->cmp    = (uint32_t)timer->cmp;
                    timer->period = (uint32_t)timer->period;
                }

                if (activating_bit(old_val, new_val, HPET_TN_ENABLE) && hpet_enabled(s)) {
                    hpet_set_timer(timer);
                } else if (deactivating_bit(old_val, new_val, HPET_TN_ENABLE)) {
                    hpet_del_timer(timer);
                }

                break;

            case HPET_TN_CFG + 4:  // Interrupt capabilities
                DPRINTF("qemu: invalid HPET_TN_CFG+4 write\n");
                break;

            case HPET_TN_CMP:  // comparator register
                DPRINTF("qemu: hpet_ram_writel HPET_TN_CMP\n");

                if (timer->config & HPET_TN_32BIT) {
                    new_val = (uint32_t)new_val;
                }

                if (!timer_is_periodic(timer) || (timer->config & HPET_TN_SETVAL)) {
                    timer->cmp = (timer->cmp & 0xffffffff00000000ULL) | new_val;
                }

                if (timer_is_periodic(timer)) {
                    /*
                     * FIXME: Clamp period to reasonable min value?
                     * Clamp period to reasonable max value
                     */
                    new_val &= (timer->config & HPET_TN_32BIT ? ~0u : ~0ull) >> 1;
                    timer->period = (timer->period & 0xffffffff00000000ULL) | new_val;
                }

                timer->config &= ~HPET_TN_SETVAL;

                if (hpet_enabled(s)) {
                    hpet_set_timer(timer);
                }

                break;

            case HPET_TN_CMP + 4:  // comparator register high order
                DPRINTF("qemu: hpet_ram_writel HPET_TN_CMP + 4\n");

                if (!timer_is_periodic(timer) || (timer->config & HPET_TN_SETVAL)) {
                    timer->cmp = (timer->cmp & 0xffffffffULL) | new_val << 32;
                } else {
                    /*
                     * FIXME: Clamp period to reasonable min value?
                     * Clamp period to reasonable max value
                     */
                    new_val &= (timer->config & HPET_TN_32BIT ? ~0u : ~0ull) >> 1;
                    timer->period = (timer->period & 0xffffffffULL) | new_val << 32;
                }

                timer->config &= ~HPET_TN_SETVAL;

                if (hpet_enabled(s)) {
                    hpet_set_timer(timer);
                }

                break;

            case HPET_TN_ROUTE:
                timer->fsb = (timer->fsb & 0xffffffff00000000ULL) | new_val;
                break;

            case HPET_TN_ROUTE + 4:
                timer->fsb = (new_val << 32) | (timer->fsb & 0xffffffff);
                break;

            default:
                DPRINTF("qemu: invalid hpet_ram_writel\n");
                return VMM_ERR_INVALID;
        }

        return VMM_OK;
        ;
    } else {
        switch (index) {
            case HPET_ID:
                return VMM_OK;

            case HPET_CFG:
                val       = hpet_fixup_reg(new_val, old_val, HPET_CFG_WRITE_MASK);
                s->config = (s->config & 0xffffffff00000000ULL) | val;

                if (activating_bit(old_val, new_val, HPET_CFG_ENABLE)) {
                    /* Enable main counter and interrupt generation. */
                    s->hpet_offset = ticks_to_ns(s->hpet_counter) - vmm_timer_timestamp();

                    for (i = 0; i < s->num_timers; i++) {
                        if ((&s->timer[i])->cmp != ~0ULL) {
                            hpet_set_timer(&s->timer[i]);
                        }
                    }
                } else if (deactivating_bit(old_val, new_val, HPET_CFG_ENABLE)) {
                    /* Halt main counter and disable interrupt generation. */
                    s->hpet_counter = hpet_get_ticks(s);

                    for (i = 0; i < s->num_timers; i++) {
                        hpet_del_timer(&s->timer[i]);
                    }
                }

                /* i8254 and RTC output pins are disabled
                 * when HPET is in legacy mode */
                if (activating_bit(old_val, new_val, HPET_CFG_LEGACY)) {
                    vmm_device_emulate_emulate_irq(s->guest, s->pit_enabled, 1);
                    vmm_device_emulate_emulate_irq(s->guest, s->irqs[0], 0);
                    vmm_device_emulate_emulate_irq(s->guest, s->irqs[RTC_ISA_IRQ], 0);
                } else if (deactivating_bit(old_val, new_val, HPET_CFG_LEGACY)) {
                    vmm_device_emulate_emulate_irq(s->guest, s->irqs[0], 0);
                    vmm_device_emulate_emulate_irq(s->guest, s->pit_enabled, 1);
                    vmm_device_emulate_emulate_irq(s->guest, s->irqs[RTC_ISA_IRQ], s->rtc_irq_level);
                }

                break;

            case HPET_CFG + 4:
                DPRINTF("qemu: invalid HPET_CFG+4 write\n");
                break;

            case HPET_STATUS:
                val = new_val & s->isr;

                for (i = 0; i < s->num_timers; i++) {
                    if (val & (1 << i)) {
                        update_irq(&s->timer[i], 0);
                    }
                }

                break;

            case HPET_COUNTER:
                if (hpet_enabled(s)) {
                    DPRINTF("qemu: Writing counter while HPET enabled!\n");
                }

                s->hpet_counter = (s->hpet_counter & 0xffffffff00000000ULL) | value;
                DPRINTF("qemu: HPET counter written. ctr = %#x -> %" PRIx64 "\n", value, s->hpet_counter);
                break;

            case HPET_COUNTER + 4:
                if (hpet_enabled(s)) {
                    DPRINTF("qemu: Writing counter while HPET enabled!\n");
                }

                s->hpet_counter = (s->hpet_counter & 0xffffffffULL) | (((uint64_t)value) << 32);
                DPRINTF("qemu: HPET counter + 4 written. ctr = %#x -> %" PRIx64 "\n", value, s->hpet_counter);
                break;

            default:
                DPRINTF("qemu: invalid hpet_ram_writel\n");
                return VMM_ERR_INVALID;
        }
    }

    return VMM_OK;
}

/**
 * @brief 复位 HPET 内部状态到上电默认值
 * @param s HPET 全局状态指针
 * @details 逐通道撤销定时器、复位比较器与配置能力位，并清零主计数器、
 *          偏移、全局配置；同时将 RTC 输出电平记为 0。
 */
static void hpet_reset(struct hpet_state *s)
{
    int i;

    for (i = 0; i < s->num_timers; i++) {
        struct hpet_timer *timer = &s->timer[i];

        hpet_del_timer(timer);
        timer->cmp    = ~0ULL;
        timer->config = HPET_TN_PERIODIC_CAP | HPET_TN_SIZE_CAP;

        if (s->flags & (1 << HPET_MSI_SUPPORT)) {
            timer->config |= HPET_TN_FSB_CAP;
        }

        /* 在高 32 位通告可用的 I/O APIC 中断路由能力 */
        timer->config |= (uint64_t)s->intcap << 32;
        timer->period    = 0ULL;
        timer->wrap_flag = 0;
    }

    vmm_device_emulate_emulate_irq(s->guest, s->pit_enabled, 1);
    s->hpet_counter  = 0ULL;
    s->hpet_offset   = 0ULL;
    s->config        = 0ULL;

    /* 记录复位时 RTC 同样会拉低其输出 */
    s->rtc_irq_level = 0;
}

/**
 * @brief 设备模拟器复位回调
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK
 */
static int hpet_emulator_reset(vmm_emulate_device_t *edev)
{
    struct hpet_state *s = edev->private;

    hpet_reset(s);

    return VMM_OK;
}

/**
 * @brief 设备模拟器 8 位读回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param dst 输出指针，写入读值的低 8 位
 * @return 底层 hpet_ram_read 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint64_t regval = 0x0;

    rc              = hpet_ram_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 16 位读回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param dst 输出指针，写入读值的低 16 位
 * @return 底层 hpet_ram_read 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint64_t regval = 0x0;

    rc              = hpet_ram_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 32 位读回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param dst 输出指针，写入读值的低 32 位
 * @return 底层 hpet_ram_read 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    int      rc;
    uint64_t regval = 0x0;

    rc              = hpet_ram_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFFFFFF;
    }

    return rc;
}

/**
 * @brief 设备模拟器 64 位读回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param dst 输出指针，写入完整 64 位读值
 * @return 底层 hpet_ram_read 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_read64(vmm_emulate_device_t *edev, physical_addr_t offset, uint64_t *dst)
{
    return hpet_ram_read(edev->private, offset, dst);
}

/**
 * @brief 设备模拟器 8 位写回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param src 待写入的 8 位值
 * @return 底层 hpet_ram_write 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return hpet_ram_write(edev->private, offset, 0xFFFFFFFFFFFFFF00ULL, src);
}

/**
 * @brief 设备模拟器 16 位写回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param src 待写入的 16 位值
 * @return 底层 hpet_ram_write 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return hpet_ram_write(edev->private, offset, 0xFFFFFFFFFFFF0000ULL, src);
}

/**
 * @brief 设备模拟器 32 位写回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param src 待写入的 32 位值
 * @return 底层 hpet_ram_write 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return hpet_ram_write(edev->private, offset, 0xFFFFFFFF00000000ULL, src);
}

/**
 * @brief 设备模拟器 64 位写回调
 * @param edev 模拟设备实例指针
 * @param offset 寄存器偏移
 * @param src 待写入的 64 位值
 * @return 底层 hpet_ram_write 的状态码（成功 VMM_OK）
 */
static int hpet_emulator_write64(vmm_emulate_device_t *edev, physical_addr_t offset, uint64_t src)
{
    return hpet_ram_write(edev->private, offset, 0x0000000000000000ULL, src);
}

/**
 * @brief 设备模拟器移除回调，释放 HPET 状态
 * @param edev 模拟设备实例指针
 * @return 恒返回 VMM_OK
 */
static int hpet_emulator_remove(vmm_emulate_device_t *edev)
{
    struct hpet_state *s = edev->private;

    vmm_free(s);

    return VMM_OK;
}

/**
 * @brief 设备模拟器探测回调，分配并初始化 HPET 状态
 * @param guest 客户机指针
 * @param edev 模拟设备实例指针，成功后写入其 private
 * @param eid 匹配到的设备树节点 ID（本实现未使用）
 * @return 成功返回 VMM_OK；内存不足返回 VMM_ERR_NOMEM；
 *         设备树缺少 id 或 num_timers 属性时返回读取错误码
 * @note 定时器数量会被钳制到 HPET_MIN_TIMERS 与 HPET_MAX_TIMERS 之间。
 */
static int hpet_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                rc    = VMM_OK, i;
    struct hpet_state *s     = NULL;
    struct hpet_timer *timer = NULL;

    s                        = vmm_zalloc(sizeof(struct hpet_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto hpet_emulator_probe_done;
    }

    s->guest = guest;

    rc       = vmm_device_tree_read_u32(edev->node, "id", &s->hpet_id);

    if (rc != VMM_OK) {
        vmm_printf("HPET ID not specified in guest device tree.\n");
        goto hpet_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32(edev->node, "num_timers", &s->num_timers);

    if (rc != VMM_OK) {
        vmm_printf("Number of timers not specified in guest device tree.\n");
        goto hpet_emulator_probe_freestate_fail;
    }

    if (s->num_timers < HPET_MIN_TIMERS) {
        s->num_timers = HPET_MIN_TIMERS;
    } else if (s->num_timers > HPET_MAX_TIMERS) {
        s->num_timers = HPET_MAX_TIMERS;
    }

    for (i = 0; i < HPET_MAX_TIMERS; i++) {
        timer = &s->timer[i];
        INIT_TIMER_EVENT(&timer->timer, hpet_timer, timer);
        timer->tn    = i;
        timer->state = s;
    }

    edev->private = s;

    goto hpet_emulator_probe_done;

hpet_emulator_probe_freestate_fail:
    vmm_free(s);

hpet_emulator_probe_done:
    return rc;
}

/** @brief HPET 模拟器匹配的设备树节点 ID 表 */
static struct vmm_device_tree_nodeid hpet_emulator_emuid_table[] = {
    {
     .type       = "hpet",
     .compatible = "hpet",
     },
    {/* end of list */                   },
};

/** @brief HPET 设备模拟器操作表，注册到设备模拟框架 */
static vmm_emulator_t hpet_emulator = {
    .name        = "hpet",
    .match_table = hpet_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = hpet_emulator_probe,
    .read8       = hpet_emulator_read8,
    .write8      = hpet_emulator_write8,
    .read16      = hpet_emulator_read16,
    .write16     = hpet_emulator_write16,
    .read32      = hpet_emulator_read32,
    .write32     = hpet_emulator_write32,
    .read64      = hpet_emulator_read64,
    .write64     = hpet_emulator_write64,
    .reset       = hpet_emulator_reset,
    .remove      = hpet_emulator_remove,
};

/**
 * @brief 模块初始化，向设备模拟框架注册 HPET 模拟器
 * @return 注册操作的状态码（成功 VMM_OK）
 */
static int __init hpet_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&hpet_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit hpet_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&hpet_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
