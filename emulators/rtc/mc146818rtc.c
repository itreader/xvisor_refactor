/**
 * MC146818 RTC emulation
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
 * @file mc146818rtc.c
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief MC146818 RTC 模拟器
 *
 * @details 本源文件实现 MC146818 RTC（含周期中断、更新结束中断、闹钟
 *          中断）以及 BIOS 非易失 CMOS 内存的模拟。
 *
 * The source has been largely adapted from QEMU  hw/timer/mc146818rtc.c
 *
 * Copyright (c) 2003-2004 Fabrice Bellard
 * The original code is licensed under the GPL.
 */

#include <emu/rtc/mc146818rtc.h>
#include <libs/mathlib.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_wall_clock.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "MC146818 RTC Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      mc146818_emulator_init
#define MODULE_EXIT      mc146818_emulator_exit

/** @brief CMOS/RTC 日志级别，数值越大输出越详细 */
enum {
    CMOS_LOG_LVL_ERR,     /**< 错误级别 */
    CMOS_LOG_LVL_INFO,    /**< 信息级别 */
    CMOS_LOG_LVL_DEBUG,   /**< 调试级别 */
    CMOS_LOG_LVL_VERBOSE  /**< 最详细的跟踪级别 */
};

static int cmos_default_log_lvl = CMOS_LOG_LVL_INFO;

/**
 * @brief 按当前日志级别输出 CMOS/RTC 调试信息
 *
 * lvl 取 ERR/INFO/DEBUG/VERBOSE 之一，与 CMOS_LOG_LVL_* 比较后决定是否打印；
 * 输出会自动附带函数名与行号。
 */
#define CMOS_LOG(lvl, fmt, args...)                                                                                                                  \
    do {                                                                                                                                             \
        if (CMOS_LOG_##lvl <= cmos_default_log_lvl) {                                                                                                \
            vmm_printf("(%s:%d) " fmt, __func__, __LINE__, ##args);                                                                                  \
        }                                                                                                                                            \
    } while (0);

/** @name 日历时间换算常量
 *  @{
 */
#define SEC_PER_MIN               60      /**< 一分钟的秒数 */
#define MIN_PER_HOUR              60      /**< 一小时的分钟数 */
#define SEC_PER_HOUR              3600    /**< 一小时的秒数 */
#define HOUR_PER_DAY              24      /**< 一天的小时数 */
#define SEC_PER_DAY               86400   /**< 一天的秒数 */
/** @} */

/** @name RTC 频率与中断常量
 *  @{
 */
#define RTC_REINJECT_ON_ACK_COUNT 20                      /**< 读 REG C 后重发中断的计数阈值（当前实现未使用） */
#define RTC_CLOCK_RATE            32768                   /**< RTC 晶体振荡频率，单位 Hz */
#define UIP_HOLD_LENGTH           (8 * NSEC_PER_SEC / RTC_CLOCK_RATE) /**< UIP 位保持时长，单位纳秒（约 244us） */
/** @} */

/** @brief 本文件内部使用的纪元年秒类型（自 1970-01-01 起的秒数） */
typedef uint64_t time_t;

/**
 * @brief          将日历时间转换为自 1970-01-01 00:00:00 UTC 起的秒数
 *
 * @param[in]      tm   日历时间信息；tm_year 以 1900 为基准、tm_month 从 0
 *                      起算、tm_month_of_day 从 1 起算
 *
 * @return         对应的纪元年秒数（UTC，不做时区偏移）
 *
 * @details        使用不依赖查表的公历公式：先把 1、2 月视作上一年
 *                 的 13、14 月，再由日期/月份/年份直接算出整天数。
 */
time_t mktimegm(vmm_time_info_t *tm)
{
    time_t t;
    int    y = tm->tm_year + 1900, m = tm->tm_month + 1, d = tm->tm_month_of_day;

    if (m < 3) {
        m += 12;
        y--;
    }

    t = 86400ULL * (d + (153 * m - 457) / 5 + 365 * y + y / 4 - y / 100 + y / 400 - 719469);
    t += 3600 * tm->tm_hour + 60 * tm->tm_minute + tm->tm_second;
    return t;
}

/*
 * 以下为内部函数的提前声明，完整注释见各自定义处：
 * rtc_set_time/rtc_update_time/rtc_set_cmos 负责 CMOS 寄存器与日历时间互转，
 * rtc_from_bcd 按 DM 模式解码 BCD 值，get_next_alarm 推算下次闹钟的间隔秒数。
 */
static void       rtc_set_time(cmos_rtc_state_t *s);
static void       rtc_update_time(cmos_rtc_state_t *s);
static void       rtc_set_cmos(cmos_rtc_state_t *s, const vmm_time_info_t *tm);
static inline int rtc_from_bcd(cmos_rtc_state_t *s, int a);
static uint64_t   get_next_alarm(cmos_rtc_state_t *s);

/**
 * @brief          读取 CMOS 非易失内存中的一个字节
 *
 * @param[in]      state  CMOS/RTC 状态结构指针
 * @param[in]      offset 内存偏移（即 CMOS 寄存器编号，0 起算）
 *
 * @return         偏移合法时返回 cmos_data[offset]，否则返回 0
 *
 * @note           offset 为无符号数，判断中的 offset >= 0 恒成立；
 *                 上界 128 已越过 cmos_data[] 的合法下标（0~127）。
 */
static uint8_t rtc_cmos_read_memory(struct cmos_rtc_state *state, uint32_t offset)
{
    if (offset >= 0 && offset <= 128) {
        return state->cmos_data[offset];
    }

    return 0;
}

/**
 * @brief          写入 CMOS 非易失内存中的一个字节
 *
 * @param[in]      state  CMOS/RTC 状态结构指针
 * @param[in]      offset 内存偏移（即 CMOS 寄存器编号，0 起算）
 * @param[in]      value  待写入的字节值
 *
 * @return         偏移合法写入成功返回 VMM_OK，越界未写入返回 VMM_ERR_FAIL
 *
 * @note           offset 为无符号数，offset >= 0 恒成立；offset == 128 会
 *                 越界访问仅 128 字节（下标 0~127）的 cmos_data[]。
 */
static int rtc_cmos_write_memory(struct cmos_rtc_state *state, uint32_t offset, uint8_t value)
{
    if (offset >= 0 && offset <= 128) {
        state->cmos_data[offset] = value;
        return VMM_OK;
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief          向 guest 拉起 RTC 中断线
 *
 * @param[in]      s  CMOS/RTC 状态结构指针，提供目标 guest 与中断号
 */
static void cmos_irq_raise(struct cmos_rtc_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, 1);
}

/**
 * @brief          向 guest 释放（拉低）RTC 中断线
 *
 * @param[in]      s  CMOS/RTC 状态结构指针，提供目标 guest 与中断号
 */
static void cmos_irq_lower(struct cmos_rtc_state *s)
{
    vmm_device_emulate_emulate_irq(s->guest, s->irq, 0);
}

/**
 * @brief          判断 RTC 是否处于走时状态
 *
 * @param[in]      s  CMOS/RTC 状态结构指针
 *
 * @return         未在设置模式且分频器处于允许区间时返回 true，否则 false
 *
 * @details        REG B 的 SET 位为 0 表示日历寄存器正在由硬件更新；
 *                 REG A 的 DIV 位段（bit6:4，此处按掩码 0x70 比较）取值
 *                 不超过 0x20 时视为分频器未被置于停止区间。
 */
static inline bool rtc_running(cmos_rtc_state_t *s)
{
    return (!(s->cmos_data[RTC_REG_B] & REG_B_SET) && (s->cmos_data[RTC_REG_A] & 0x70) <= 0x20);
}

/**
 * @brief          计算 guest 视角的 RTC 当前纳秒时间
 *
 * @param[in]      s  CMOS/RTC 状态结构指针
 *
 * @return         自 guest 纪元起算的纳秒数，等于基准秒数换算的纳秒加上
 *                 自 last_update 起流逝的时间并叠加 offset 修正
 */
static uint64_t get_guest_rtc_ns(cmos_rtc_state_t *s)
{
    uint64_t guest_rtc;
    uint64_t guest_clock = vmm_timer_timestamp();

    guest_rtc            = s->base_rtc * NSEC_PER_SEC + guest_clock - s->last_update + s->offset;
    return guest_rtc;
}

/**
 * @brief          处理周期中断定时器，重排下一次周期中断
 *
 * @param[in,out]  s             CMOS/RTC 状态结构指针，读取 REG A/REG B 并
 *                               更新 next_periodic_time 与 periodic_timer
 * @param[in]      current_time  当前定时器时间戳，单位纳秒
 *
 * @details        REG A 低 4 位为周期代码，0~2 为非法值会被加 7 折算；
 *                 周期时长取 2^(周期代码-1) 个 32.768KHz 时钟周期，
 *                 再按当前时间对齐到下一个周期边界并启动定时器。
 *
 * @note           周期代码为 0 或 REG B 的 PIE 位未使能时直接停止定时器。
 */
static void periodic_timer_update(cmos_rtc_state_t *s, int64_t current_time)
{
    int     period_code, period;
    int64_t cur_clock, next_irq_clock;

    period_code = s->cmos_data[RTC_REG_A] & 0x0f;

    if (period_code != 0 && (s->cmos_data[RTC_REG_B] & REG_B_PIE)) {
        if (period_code <= 2) {
            period_code += 7;
        }

        /* period in 32 Khz cycles */
        period                = 1 << (period_code - 1);
        /* compute 32 khz clock */
        cur_clock             = muldiv64(current_time, RTC_CLOCK_RATE, 1000000000LL);
        next_irq_clock        = (cur_clock & ~(period - 1)) + period;
        s->next_periodic_time = muldiv64(next_irq_clock, 1000000000LL, RTC_CLOCK_RATE) + 1;
        vmm_timer_event_stop(&s->periodic_timer);
        vmm_timer_event_start(&s->periodic_timer, s->next_periodic_time);
    } else {
        vmm_timer_event_stop(&s->periodic_timer);
    }
}

/**
 * @brief          周期中断定时器的到期回调
 *
 * @param[in]      event  定时器事件指针，其 private 字段为本模块的
 *                        cmos_rtc_state_t 状态结构
 *
 * @details        先在 32.768KHz 时钟域滚动到下一周期并重启定时器，再置
 *                 REG C 的 PF（周期中断标志）位；若 REG B 的 PIE 使能，
 *                 则同时置 IRQF 并向 guest 拉起中断。
 */
static void rtc_periodic_timer(vmm_timer_event_t *event)
{
    cmos_rtc_state_t *s = (cmos_rtc_state_t *)event->private;

    periodic_timer_update(s, s->next_periodic_time);
    s->cmos_data[RTC_REG_C] |= REG_C_PF;

    if (s->cmos_data[RTC_REG_B] & REG_B_PIE) {
        s->cmos_data[RTC_REG_C] |= REG_C_IRQF;
        cmos_irq_raise(s);
    }
}

/**
 * @brief          处理更新结束（update-ended）定时器，重排下次到期时间
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针，读取 REG A/REG B/REG C 并更新
 *                   next_alarm_time 与 update_timer
 *
 * @details        按以下顺序决定定时器行为：
 *                 - REG A 的 DIV 位段为 0x60 掩码全置（分频器复位）时，
 *                   中断无法工作，停止定时器；
 *                 - REG C 的 UF 已置位且处于 SET 模式，或 UF 与 AF 同时
 *                   置位时，无需再次更新，停止定时器；
 *                 - 其余情况下以 guest RTC 的纳秒余量对齐到下一秒，并结合
 *                   get_next_alarm() 推算 next_alarm_time；若 UF 已置而
 *                   AF 未置，则把定时器直接指向闹钟时刻。
 */
static void check_update_timer(cmos_rtc_state_t *s)
{
    uint64_t next_update_time;
    uint64_t guest_nsec;
    int      next_alarm_sec;

    /* From the data sheet: "Holding the dividers in reset prevents
     * interrupts from operating, while setting the SET bit allows"
     * them to occur.  However, it will prevent an alarm interrupt
     * from occurring, because the time of day is not updated.
     */
    if ((s->cmos_data[RTC_REG_A] & 0x60) == 0x60) {
        vmm_timer_event_stop(&s->update_timer);
        return;
    }

    if ((s->cmos_data[RTC_REG_C] & REG_C_UF) && (s->cmos_data[RTC_REG_B] & REG_B_SET)) {
        vmm_timer_event_stop(&s->update_timer);
        return;
    }

    if ((s->cmos_data[RTC_REG_C] & REG_C_UF) && (s->cmos_data[RTC_REG_C] & REG_C_AF)) {
        vmm_timer_event_stop(&s->update_timer);
        return;
    }

    guest_nsec         = get_guest_rtc_ns(s) % NSEC_PER_SEC;
    /* if UF is clear, reprogram to next second */
    next_update_time   = vmm_timer_timestamp() + NSEC_PER_SEC - guest_nsec;

    /* Compute time of next alarm.  One second is already accounted
     * for in next_update_time.
     */
    next_alarm_sec     = get_next_alarm(s);
    s->next_alarm_time = next_update_time + (next_alarm_sec - 1) * NSEC_PER_SEC;

    if (s->cmos_data[RTC_REG_C] & REG_C_UF) {
        /* UF is set, but AF is clear.  Program the timer to target
         * the alarm time.  */
        next_update_time = s->next_alarm_time;
    }

    vmm_timer_event_stop(&s->update_timer);
    vmm_timer_event_start(&s->update_timer, next_update_time);
}

/**
 * @brief          按 REG B 的小时模式归一化小时计数
 *
 * @param[in]      s     CMOS/RTC 状态结构指针，提供 REG B 的 24H 位与
 *                       RTC_HOURS 寄存器的 PM 标志（bit7）
 * @param[in]      hour  待转换的小时值（已由 BCD 解码）
 *
 * @return         24 小时制下的小时值
 *
 * @note           12 小时模式时 PM 依据取自当前 RTC_HOURS 寄存器的高位，
 *                 而不是入参 hour 自身的高位。
 */
static inline uint8_t convert_hour(cmos_rtc_state_t *s, uint8_t hour)
{
    if (!(s->cmos_data[RTC_REG_B] & REG_B_24H)) {
        hour %= 12;

        if (s->cmos_data[RTC_HOURS] & 0x80) {
            hour += 12;
        }
    }

    return hour;
}

/**
 * @brief          推算距离下一次闹钟触发还有多少秒
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针；调用前会先刷新日历寄存器，
 *                    并读取闹钟与日历寄存器
 *
 * @return         下次闹钟相对当前时刻的间隔秒数，范围 1 ~ 86400
 *                 （间隔算得非正时补一天）
 *
 * @details        闹钟寄存器中高 2 位同为 1（0xC0）表示“不关心”，
 *                 rtc_from_bcd() 将其解码为 -1；函数逐级把不关心的时、分、
 *                 秒用当前值代入，并在已越过闹钟时刻时向前进位，最后把
 *                 仍为“不关心”的分、秒按下一个整分/整秒对齐，结果对
 *                 小时/天取模以保持在一日范围内。
 */
static uint64_t get_next_alarm(cmos_rtc_state_t *s)
{
    int32_t alarm_sec, alarm_min, alarm_hour, cur_hour, cur_min, cur_sec;
    int32_t hour, min, sec;

    rtc_update_time(s);

    alarm_sec  = rtc_from_bcd(s, s->cmos_data[RTC_SECONDS_ALARM]);
    alarm_min  = rtc_from_bcd(s, s->cmos_data[RTC_MINUTES_ALARM]);
    alarm_hour = rtc_from_bcd(s, s->cmos_data[RTC_HOURS_ALARM]);
    alarm_hour = alarm_hour == -1 ? -1 : convert_hour(s, alarm_hour);

    cur_sec    = rtc_from_bcd(s, s->cmos_data[RTC_SECONDS]);
    cur_min    = rtc_from_bcd(s, s->cmos_data[RTC_MINUTES]);
    cur_hour   = rtc_from_bcd(s, s->cmos_data[RTC_HOURS]);
    cur_hour   = convert_hour(s, cur_hour);

    if (alarm_hour == -1) {
        alarm_hour = cur_hour;

        if (alarm_min == -1) {
            alarm_min = cur_min;

            if (alarm_sec == -1) {
                alarm_sec = cur_sec + 1;
            } else if (cur_sec > alarm_sec) {
                alarm_min++;
            }
        } else if (cur_min == alarm_min) {
            if (alarm_sec == -1) {
                alarm_sec = cur_sec + 1;
            } else {
                if (cur_sec > alarm_sec) {
                    alarm_hour++;
                }
            }

            if (alarm_sec == SEC_PER_MIN) {
                /* wrap to next hour, minutes is not in don't care mode */
                alarm_sec = 0;
                alarm_hour++;
            }
        } else if (cur_min > alarm_min) {
            alarm_hour++;
        }
    } else if (cur_hour == alarm_hour) {
        if (alarm_min == -1) {
            alarm_min = cur_min;

            if (alarm_sec == -1) {
                alarm_sec = cur_sec + 1;
            } else if (cur_sec > alarm_sec) {
                alarm_min++;
            }

            if (alarm_sec == SEC_PER_MIN) {
                alarm_sec = 0;
                alarm_min++;
            }

            /* wrap to next day, hour is not in don't care mode */
            alarm_min %= MIN_PER_HOUR;
        } else if (cur_min == alarm_min) {
            if (alarm_sec == -1) {
                alarm_sec = cur_sec + 1;
            }

            /* wrap to next day, hours+minutes not in don't care mode */
            alarm_sec %= SEC_PER_MIN;
        }
    }

    /* values that are still don't care fire at the next min/sec */
    if (alarm_min == -1) {
        alarm_min = 0;
    }

    if (alarm_sec == -1) {
        alarm_sec = 0;
    }

    /* keep values in range */
    if (alarm_sec == SEC_PER_MIN) {
        alarm_sec = 0;
        alarm_min++;
    }

    if (alarm_min == MIN_PER_HOUR) {
        alarm_min = 0;
        alarm_hour++;
    }

    alarm_hour %= HOUR_PER_DAY;

    hour = alarm_hour - cur_hour;
    min  = hour * MIN_PER_HOUR + alarm_min - cur_min;
    sec  = min * SEC_PER_MIN + alarm_sec - cur_sec;
    return sec <= 0 ? sec + SEC_PER_DAY : sec;
}

/**
 * @brief          更新结束定时器的到期回调
 *
 * @param[in]      ev  定时器事件指针，其 private 字段为本模块的
 *                     cmos_rtc_state_t 状态结构
 *
 * @details        先刷新日历寄存器并清除可能被锁存的 UIP 位；若已到
 *                 next_alarm_time 则叠加 AF（闹钟标志），并在 REG B 的 AIE
 *                 使能时预留系统唤醒处理（当前为 FIXME 未实现）；只有本次
 *                 新置位且被 REG B 使能的中断标志才会置 IRQF 并拉起中断，
 *                 最后重新排定下一次到期时间。
 *
 * @note           REG A 的 DIV 位段处于复位组合（bit6:5 均为 1）时视为
 *                 非法状态，直接调用 vmm_panic() 终止。
 */
static void rtc_update_timer(vmm_timer_event_t *ev)
{
    cmos_rtc_state_t *s    = (cmos_rtc_state_t *)ev->private;
    int32_t           irqs = REG_C_UF;
    int32_t           new_irqs;

    CMOS_LOG(LVL_VERBOSE, "%s: enter\n", __func__);

    if ((s->cmos_data[RTC_REG_A] & 0x60) == 0x60) {
        vmm_panic("%s: Invalid DIV state in register A\n", __func__);
    }

    /* UIP might have been latched, update time and clear it.  */
    rtc_update_time(s);
    s->cmos_data[RTC_REG_A] &= ~REG_A_UIP;

    if (vmm_timer_timestamp() >= s->next_alarm_time) {
        irqs |= REG_C_AF;

        if (s->cmos_data[RTC_REG_B] & REG_B_AIE) {
            /* FIXME: Do system wakeup */
        }
    }

    new_irqs = irqs & ~s->cmos_data[RTC_REG_C];
    s->cmos_data[RTC_REG_C] |= irqs;

    if ((new_irqs & s->cmos_data[RTC_REG_B]) != 0) {
        s->cmos_data[RTC_REG_C] |= REG_C_IRQF;
        cmos_irq_raise(s);
    }

    check_update_timer(s);
}

/**
 * @brief          处理 guest 对 CMOS 地址/数据端口的写操作
 *
 * @param[in,out]  s        CMOS/RTC 状态结构指针，写入 cmos_index 与
 *                          cmos_data[]，并可能刷新基准时间与重排定时器
 * @param[in]      addr     端口地址；最低位为 0 表示地址端口，为 1 表示
 *                          数据端口
 * @param[in]      src_mask 写掩码，本函数仅将其打印到调试日志，未参与实际
 *                          写入的数据合并
 * @param[in]      data     写入值；地址端口时取低 7 位作为 CMOS 索引
 *
 * @return         恒为 VMM_OK，不反映写入是否被忽略
 *
 * @details        数据端口按当前索引分派：闹钟寄存器与时历寄存器写入后
 *                 重排更新定时器（走时状态下还要刷新基准时间）；REG A 需
 *                 处理分频器复位进入/退出时对 UIP 与 offset 的影响，并保持
 *                 UIP 只读；REG B 进入 SET 模式时保存停止时刻并清 UIE，退出
 *                 SET 模式时用纳秒余量恢复 offset，若中断使能与已有标志相交
 *                 则立即拉起中断；REG C、REG D 为只读，写入被忽略。
 */
static int cmos_ioport_write(cmos_rtc_state_t *s, uint32_t addr, uint32_t src_mask, uint32_t data)
{
    CMOS_LOG(LVL_DEBUG, "CMOS: write: Addr: 0x%x mask: 0x%x data: 0x%x\n", addr, src_mask, data);

    if ((addr & 1) == 0) {
        s->cmos_index = data & 0x7f;
        CMOS_LOG(LVL_DEBUG, "CMOS: Index: %d\n", s->cmos_index);
    } else {
        CMOS_LOG(LVL_DEBUG, "cmos: write index=0x%02x val=0x%02x\n", s->cmos_index, data);

        switch (s->cmos_index) {
            case RTC_SECONDS_ALARM:
            case RTC_MINUTES_ALARM:
            case RTC_HOURS_ALARM:
                s->cmos_data[s->cmos_index] = data;
                check_update_timer(s);
                break;

            case RTC_IBM_PS2_CENTURY_BYTE:
                s->cmos_index = RTC_CENTURY;

            /* fall through */
            case RTC_CENTURY:
            case RTC_SECONDS:
            case RTC_MINUTES:
            case RTC_HOURS:
            case RTC_DAY_OF_WEEK:
            case RTC_DAY_OF_MONTH:
            case RTC_MONTH:
            case RTC_YEAR:
                s->cmos_data[s->cmos_index] = data;

                /* if in set mode, do not update the time */
                if (rtc_running(s)) {
                    rtc_set_time(s);
                    check_update_timer(s);
                }

                break;

            case RTC_REG_A:
                if ((data & 0x60) == 0x60) {
                    if (rtc_running(s)) {
                        rtc_update_time(s);
                    }

                    /* What happens to UIP when divider reset is enabled is
                     * unclear from the datasheet.  Shouldn't matter much
                     * though.
                     */
                    s->cmos_data[RTC_REG_A] &= ~REG_A_UIP;
                } else if (((s->cmos_data[RTC_REG_A] & 0x60) == 0x60) && (data & 0x70) <= 0x20) {
                    /* when the divider reset is removed, the first update cycle
                     * begins one-half second later*/
                    if (!(s->cmos_data[RTC_REG_B] & REG_B_SET)) {
                        s->offset = 500000000;
                        rtc_set_time(s);
                    }

                    s->cmos_data[RTC_REG_A] &= ~REG_A_UIP;
                }

                /* UIP bit is read only */
                s->cmos_data[RTC_REG_A] = (data & ~REG_A_UIP) | (s->cmos_data[RTC_REG_A] & REG_A_UIP);
                periodic_timer_update(s, vmm_timer_timestamp());
                check_update_timer(s);
                break;

            case RTC_REG_B:
                if (data & REG_B_SET) {
                    /* update cmos to when the rtc was stopping */
                    if (rtc_running(s)) {
                        rtc_update_time(s);
                    }

                    /* set mode: reset UIP mode */
                    s->cmos_data[RTC_REG_A] &= ~REG_A_UIP;
                    data &= ~REG_B_UIE;
                } else {
                    /* if disabling set mode, update the time */
                    if ((s->cmos_data[RTC_REG_B] & REG_B_SET) && (s->cmos_data[RTC_REG_A] & 0x70) <= 0x20) {
                        s->offset = get_guest_rtc_ns(s) % NSEC_PER_SEC;
                        rtc_set_time(s);
                    }
                }

                /* if an interrupt flag is already set when the interrupt
                 * becomes enabled, raise an interrupt immediately.  */
                if (data & s->cmos_data[RTC_REG_C] & REG_C_MASK) {
                    s->cmos_data[RTC_REG_C] |= REG_C_IRQF;
                    cmos_irq_raise(s);
                } else {
                    s->cmos_data[RTC_REG_C] &= ~REG_C_IRQF;
                    cmos_irq_lower(s);
                }

                s->cmos_data[RTC_REG_B] = data;
                periodic_timer_update(s, vmm_timer_timestamp());
                check_update_timer(s);
                break;

            case RTC_REG_C:
            case RTC_REG_D:
                /* cannot write to them */
                break;

            default:
                s->cmos_data[s->cmos_index] = data;
                break;
        }
    }

    return VMM_OK;
}

/**
 * @brief          按 REG B 的数据模式把二进制值编码为 CMOS 寄存器值
 *
 * @param[in]      s  CMOS/RTC 状态结构指针，提供 REG B 的 DM（数据模式）位
 * @param[in]      a  二进制形式的计数值
 *
 * @return         DM 置位（二进制模式）时原样返回 a，否则返回其 BCD 编码
 */
static inline int rtc_to_bcd(cmos_rtc_state_t *s, int a)
{
    if (s->cmos_data[RTC_REG_B] & REG_B_DM) {
        return a;
    } else {
        return ((a / 10) << 4) | (a % 10);
    }
}

/**
 * @brief          按 REG B 的数据模式把 CMOS 寄存器值解码为二进制
 *
 * @param[in]      s  CMOS/RTC 状态结构指针，提供 REG B 的 DM（数据模式）位
 * @param[in]      a  寄存器中的原始值
 *
 * @return         a 的高 2 位均为 1（0xC0，闹钟“不关心”）时返回 -1；
 *                 DM 置位时原样返回 a；否则返回 a 的 BCD 转十进制结果
 */
static inline int rtc_from_bcd(cmos_rtc_state_t *s, int a)
{
    if ((a & 0xc0) == 0xc0) {
        return -1;
    }

    if (s->cmos_data[RTC_REG_B] & REG_B_DM) {
        return a;
    } else {
        return ((a >> 4) * 10) + (a & 0x0f);
    }
}

/**
 * @brief          从 CMOS 日历寄存器解出日历时间
 *
 * @param[in]      s   CMOS/RTC 状态结构指针，提供时、分、秒、星期、日期、
 *                     月、年、世纪寄存器与 REG B 模式位、base_year
 * @param[out]     tm  解码后的日历时间信息
 *
 * @details        寄存器值先经 rtc_from_bcd() 解码；12 小时制时按 RTC_HOURS
 *                 的 bit7（PM 标志）补回 12 小时；星期与月份各减 1 变为 0
 *                 基计数；年份由两位年、世纪寄存器与 base_year 合成，并以
 *                 1900 为基准（即 tm_year = 实际年份 - 1900）。
 */
static void rtc_get_time(cmos_rtc_state_t *s, vmm_time_info_t *tm)
{
    tm->tm_second = rtc_from_bcd(s, s->cmos_data[RTC_SECONDS]);
    tm->tm_minute = rtc_from_bcd(s, s->cmos_data[RTC_MINUTES]);
    tm->tm_hour   = rtc_from_bcd(s, s->cmos_data[RTC_HOURS] & 0x7f);

    if (!(s->cmos_data[RTC_REG_B] & REG_B_24H)) {
        tm->tm_hour %= 12;

        if (s->cmos_data[RTC_HOURS] & 0x80) {
            tm->tm_hour += 12;
        }
    }

    tm->tm_week_of_day  = rtc_from_bcd(s, s->cmos_data[RTC_DAY_OF_WEEK]) - 1;
    tm->tm_month_of_day = rtc_from_bcd(s, s->cmos_data[RTC_DAY_OF_MONTH]);
    tm->tm_month        = rtc_from_bcd(s, s->cmos_data[RTC_MONTH]) - 1;
    tm->tm_year         = rtc_from_bcd(s, s->cmos_data[RTC_YEAR]) + s->base_year + rtc_from_bcd(s, s->cmos_data[RTC_CENTURY]) * 100 - 1900;
}

/**
 * @brief          以当前 CMOS 日历值刷新 RTC 的时间基准
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针，更新 base_rtc 与 last_update
 *
 * @details        base_rtc 取日历时间换算出的纪元年秒，last_update 取当前
 *                 定时器时间戳，此后 get_guest_rtc_ns() 据此推算流逝时间。
 */
static void rtc_set_time(cmos_rtc_state_t *s)
{
    vmm_time_info_t tm;

    rtc_get_time(s, &tm);
    s->base_rtc    = mktimegm(&tm);
    s->last_update = vmm_timer_timestamp();
}

/**
 * @brief          把日历时间写入 CMOS 日历寄存器
 *
 * @param[in,out]  s   CMOS/RTC 状态结构指针，写入秒/分/时/星期/日期/月/年/
 *                     世纪寄存器
 * @param[in]      tm  待写入的日历时间信息，字段为 0 基约定（月从 0 起算、
 *                     年份以 1900 为基准）
 *
 * @details        数值经 rtc_to_bcd() 按 REG B 的 DM 位编码；24 小时制直接
 *                 写入小时，12 小时制取 hour % 12（0 点写作 12）并在下午时
 *                 置起 bit7 的 PM 标志；星期与月份写入时加回 1，年份拆分为
 *                 两位年与世纪两个寄存器。
 */
static void rtc_set_cmos(cmos_rtc_state_t *s, const vmm_time_info_t *tm)
{
    int year;

    s->cmos_data[RTC_SECONDS] = rtc_to_bcd(s, tm->tm_second);
    s->cmos_data[RTC_MINUTES] = rtc_to_bcd(s, tm->tm_minute);

    if (s->cmos_data[RTC_REG_B] & REG_B_24H) {
        /* 24 hour format */
        s->cmos_data[RTC_HOURS] = rtc_to_bcd(s, tm->tm_hour);
    } else {
        /* 12 hour format */
        int h                   = (tm->tm_hour % 12) ? tm->tm_hour % 12 : 12;
        s->cmos_data[RTC_HOURS] = rtc_to_bcd(s, h);

        if (tm->tm_hour >= 12) {
            s->cmos_data[RTC_HOURS] |= 0x80;
        }
    }

    s->cmos_data[RTC_DAY_OF_WEEK]  = rtc_to_bcd(s, tm->tm_week_of_day + 1);
    s->cmos_data[RTC_DAY_OF_MONTH] = rtc_to_bcd(s, tm->tm_month_of_day);
    s->cmos_data[RTC_MONTH]        = rtc_to_bcd(s, tm->tm_month + 1);
    year                           = tm->tm_year + 1900 - s->base_year;
    s->cmos_data[RTC_YEAR]         = rtc_to_bcd(s, year % 100);
    s->cmos_data[RTC_CENTURY]      = rtc_to_bcd(s, year / 100);
}

/**
 * @brief          按 guest RTC 已流逝的时间刷新 CMOS 日历寄存器
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针，读出基准时间并写入日历寄存器
 *
 * @details        取 get_guest_rtc_ns() 的纳秒数换算为纪元秒，按 UTC
 *                 （时区偏移 0）展开成日历信息；仅当 REG B 的 SET 位为 0
 *                 时才回写 CMOS，处于设置模式时保持 guest 写入的值不变。
 */
static void rtc_update_time(cmos_rtc_state_t *s)
{
    vmm_time_info_t tm;
    time_t          guest_sec;
    int64_t         guest_nsec;

    guest_nsec = get_guest_rtc_ns(s);
    guest_sec  = guest_nsec / NSEC_PER_SEC;

    vmm_wall_clock_mkinfo(guest_sec, 0, &tm);

    /* Is SET flag of Register B disabled? */
    if ((s->cmos_data[RTC_REG_B] & REG_B_SET) == 0) {
        rtc_set_cmos(s, &tm);
    }
}

/**
 * @brief          判断更新周期是否正在进行（REG A 的 UIP 位是否应为 1）
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针；定时器临近到期时会锁存置起
 *                    REG A 的 UIP 位
 *
 * @return         更新周期进行中返回 1，否则返回 0
 *
 * @details        RTC 未走时直接返回 0；若 update 定时器仍挂起且当前时间
 *                 已进入到期前的 UIP_HOLD_LENGTH 区间，则锁存 UIP 并返回 1；
 *                 否则按 guest RTC 纳秒判断，落在每秒最后 UIP_HOLD_LENGTH
 *                 （约 244us）区间内时同样返回 1。
 */
static int update_in_progress(cmos_rtc_state_t *s)
{
    int64_t guest_nsec;

    if (!rtc_running(s)) {
        return 0;
    }

    if (vmm_timer_event_pending(&s->update_timer)) {
        int64_t next_update_time = vmm_timer_event_expiry_time(&s->update_timer);

        /* Latch UIP until the timer expires.  */
        if (vmm_timer_timestamp() >= (next_update_time - UIP_HOLD_LENGTH)) {
            s->cmos_data[RTC_REG_A] |= REG_A_UIP;
            return 1;
        }
    }

    guest_nsec = get_guest_rtc_ns(s);

    /* UIP bit will be set at last 244us of every second. */
    if ((guest_nsec % NSEC_PER_SEC) >= (NSEC_PER_SEC - UIP_HOLD_LENGTH)) {
        return 1;
    }

    return 0;
}

/**
 * @brief          处理 guest 对 CMOS 地址/数据端口的读操作
 *
 * @param[in,out]  s    CMOS/RTC 状态结构指针；读日历寄存器前可能刷新时间，
 *                      读 REG A 时更新 UIP 位，读 REG C 后清零 REG_C 与中断
 * @param[in]      addr 端口地址；最低位为 0 表示地址端口，为 1 表示数据端口
 * @param[out]     dst  读出值存放处，始终写入一个字节宽度的有效值
 *
 * @return         恒为 VMM_OK（ret 初值 0，任何分支都不会改变），与声明的
 *                 uint64_t 返回类型并不匹配
 *
 * @details        地址端口返回 0xFF（IBM PC 约定）；数据端口按 cmos_index 分派，
 *                 0x37 会重定向到世纪寄存器 0x32，日历类寄存器在读前若 RTC
 *                 正在走时则先刷新，REG A 依 update_in_progress() 置/清只读的
 *                 UIP 位，读 REG C 会拉低中断线并清空 REG C，若读到的值含
 *                 UF/AF 还要重排更新定时器。
 */
static uint64_t cmos_ioport_read(cmos_rtc_state_t *s, uint32_t addr, uint32_t *dst)
{
    int ret = VMM_OK;
    CMOS_LOG(LVL_DEBUG, "CMOS Read: addr: 0x%x\n", addr);

    if ((addr & 1) == 0) {
        *dst = 0xff;
        CMOS_LOG(LVL_DEBUG, "Returning FF\n");
    } else {
        CMOS_LOG(LVL_DEBUG, "CMOS INDEX: %d\n", s->cmos_index);

        switch (s->cmos_index) {
            case RTC_IBM_PS2_CENTURY_BYTE:
                s->cmos_index = RTC_CENTURY;

            /* fall through */
            case RTC_CENTURY:
            case RTC_SECONDS:
            case RTC_MINUTES:
            case RTC_HOURS:
            case RTC_DAY_OF_WEEK:
            case RTC_DAY_OF_MONTH:
            case RTC_MONTH:
            case RTC_YEAR:

                /* if not in set mode, calibrate cmos before
                 * reading*/
                if (rtc_running(s)) {
                    rtc_update_time(s);
                }

                *dst = s->cmos_data[s->cmos_index];
                break;

            case RTC_REG_A:
                if (update_in_progress(s)) {
                    s->cmos_data[s->cmos_index] |= REG_A_UIP;
                } else {
                    s->cmos_data[s->cmos_index] &= ~REG_A_UIP;
                }

                *dst = s->cmos_data[s->cmos_index];
                break;

            case RTC_REG_C:
                *dst = s->cmos_data[s->cmos_index];
                cmos_irq_lower(s);
                s->cmos_data[RTC_REG_C] = 0x00;

                if (*dst & (REG_C_UF | REG_C_AF)) {
                    check_update_timer(s);
                }

                break;

            default:
                *dst = s->cmos_data[s->cmos_index];
                break;
        }

        CMOS_LOG(LVL_DEBUG, "cmos: read index=0x%02x val=0x%02x\n", s->cmos_index, *dst);
    }

    return ret;
}

/**
 * @brief          写入 BIOS 非易失 CMOS 内存单元
 *
 * @param[in,out]  s    CMOS/RTC 状态结构指针
 * @param[in]      addr 内存偏移（有符号，合法范围 0 ~ 127）
 * @param[in]      val  待写入的字节值（高 8 位被 cmos_data[] 截断）
 *
 * @note           偏移越界时静默忽略，不返回错误。
 */
void rtc_set_memory(cmos_rtc_state_t *s, int addr, int val)
{
    if (addr >= 0 && addr <= 127) {
        s->cmos_data[addr] = val;
    }
}

/**
 * @brief          读取 BIOS 非易失 CMOS 内存单元
 *
 * @param[in]      s    CMOS/RTC 状态结构指针
 * @param[in]      addr 内存偏移（合法范围应为 0 ~ 127）
 *
 * @return         cmos_data[addr] 的值
 *
 * @warning        未做边界检查，addr 越界会访问数组之外的内存。
 */
int rtc_get_memory(cmos_rtc_state_t *s, int addr)
{
    return s->cmos_data[addr];
}

/**
 * @brief          用宿主机壁钟时间初始化 guest 的 RTC
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针，更新 base_rtc、last_update、
 *                   offset 与 CMOS 日历寄存器
 *
 * @return         VMM_OK 表示成功；否则透传 vmm_wall_clock_get_timeofday()
 *                 返回的错误码
 *
 * @details        读到的秒数先减去时区相对格林威治的分钟偏移换算为 UTC，
 *                 直接作为 base_rtc（不再经 mktimegm 换算）并把 offset 清零，
 *                 再展开成日历信息写入 CMOS。
 */
static int rtc_set_date_from_host(cmos_rtc_state_t *s)
{
    int              rc;
    vmm_timezone_t   tz;
    vmm_time_value_t tv;
    vmm_time_info_t  tm;

    if ((rc = vmm_wall_clock_get_timeofday(&tv, &tz))) {
        return rc;
    }

    tv.tv_sec -= tz.tz_minutes_greenwich * 60;

    s->base_rtc    = tv.tv_sec;  // mktimegm(&tm);
    s->last_update = vmm_timer_timestamp();
    s->offset      = 0;

    vmm_wall_clock_mkinfo(tv.tv_sec, 0, &tm);

    rtc_set_cmos(s, &tm);

    return VMM_OK;
}

/**
 * @brief          模拟器复位回调
 *
 * @param[in]      edev  被复位的模拟设备，其 private 指向 CMOS/RTC 状态
 *
 * @return         恒为 VMM_OK
 *
 * @details        清除 REG B 的 PIE/AIE/SQWE 使能位与 REG C 的 UF/IRQF/PF/AF
 *                 标志位，随后重排更新定时器并拉低中断线。日历寄存器与
 *                 时间基准保持不变。
 */
static int mc146818_emulator_reset(vmm_emulate_device_t *edev)
{
    cmos_rtc_state_t *s = (cmos_rtc_state_t *)edev->private;

    s->cmos_data[RTC_REG_B] &= ~(REG_B_PIE | REG_B_AIE | REG_B_SQWE);
    s->cmos_data[RTC_REG_C] &= ~(REG_C_UF | REG_C_IRQF | REG_C_PF | REG_C_AF);
    check_update_timer(s);

    cmos_irq_lower(s);

    return VMM_OK;
}

/**
 * @brief          初始化 CMOS/RTC 的上电默认状态
 *
 * @param[in,out]  s  CMOS/RTC 状态结构指针
 *
 * @return         恒为 VMM_OK（rtc_set_date_from_host() 的返回值未被检查）
 *
 * @details        REG A~D 取 0x26/0x02/0x00/0x80（32.768KHz 正常分频、
 *                 24 小时制二进制模式、无标志、寄存器就绪），随后以宿主机
 *                 时间设置日期并重排更新定时器。
 *
 * @note           base_year 为 2000 时改为 0，这是世纪字节实现前的历史
 *                 兼容行为，可保证世纪字节在 2079 年前始终为 0。
 */
static int mc146818_state_init(cmos_rtc_state_t *s)
{
    s->cmos_data[RTC_REG_A] = 0x26;
    s->cmos_data[RTC_REG_B] = 0x02;
    s->cmos_data[RTC_REG_C] = 0x00;
    s->cmos_data[RTC_REG_D] = 0x80;

    /* This is for historical reasons.  The default base year qdev property
     * was set to 2000 for most machine types before the century byte was
     * implemented.
     *
     * This if statement means that the century byte will be always 0
     * (at least until 2079...) for base_year = 1980, but will be set
     * correctly for base_year = 2000.
     */
    if (s->base_year == 2000) {
        s->base_year = 0;
    }

    rtc_set_date_from_host(s);

    check_update_timer(s);

    return VMM_OK;
}

/**
 * @brief          8 位 MMIO 读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[out]     dst    读出结果；仅当底层读成功时写入低 8 位
 *
 * @return         透传 cmos_ioport_read() 的返回值（当前实现恒为 VMM_OK）
 */
static int mc146818_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = cmos_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          16 位 MMIO 读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[out]     dst    读出结果；仅当底层读成功时写入低 16 位
 *
 * @return         透传 cmos_ioport_read() 的返回值（当前实现恒为 VMM_OK）
 */
static int mc146818_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = cmos_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          32 位 MMIO 读回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[out]     dst    读出结果，由 cmos_ioport_read() 直接写入
 *
 * @return         透传 cmos_ioport_read() 的返回值，但该函数返回的是
 *                 VMM_OK 而非寄存器值
 */
static int mc146818_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return cmos_ioport_read(edev->private, offset, dst);
}

/**
 * @brief          8 位 MMIO 写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[in]      src    待写入的字节值
 *
 * @return         透传 cmos_ioport_write() 的返回值（恒为 VMM_OK）
 *
 * @note           固定以 0xFFFFFF00 作为写掩码传入，但该掩码在底层只被
 *                 用于日志，不影响写入数据。
 */
static int mc146818_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    CMOS_LOG(LVL_DEBUG, "offset: 0x%lx src: 0x%x\n", offset, src);
    return cmos_ioport_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          16 位 MMIO 写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[in]      src    待写入的半字值
 *
 * @return         透传 cmos_ioport_write() 的返回值（恒为 VMM_OK）
 *
 * @note           固定以 0xFFFF0000 作为写掩码传入，底层未据其合并数据。
 */
static int mc146818_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    CMOS_LOG(LVL_DEBUG, "offset: 0x%lx src: 0x%x\n", offset, src);
    return cmos_ioport_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          32 位 MMIO 写回调
 *
 * @param[in]      edev   模拟设备，其 private 指向 CMOS/RTC 状态
 * @param[in]      offset 端口偏移（最低位区分地址/数据端口）
 * @param[in]      src    待写入的全字值
 *
 * @return         透传 cmos_ioport_write() 的返回值（恒为 VMM_OK）
 *
 * @note           写掩码固定传 0x00000000，与 8/16 位回调的取值不一致，
 *                 但底层并不使用该掩码。
 */
static int mc146818_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    CMOS_LOG(LVL_DEBUG, "offset: 0x%lx src: 0x%x\n", offset, src);
    return cmos_ioport_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          设备树匹配成功时的探测回调
 *
 * @param[in]      guest  该模拟设备所属的虚拟机，记入状态供后续注入中断
 * @param[in,out]  edev   模拟设备实例；成功时把 CMOS/RTC 状态写入其 private
 * @param[in]      eid    匹配到的设备树节点 id，本函数未使用
 *
 * @return         VMM_OK 表示探测并初始化成功；VMM_ERR_FAIL 表示状态内存
 *                 分配、设备树中断号读取或 CMOS 默认状态初始化失败
 *
 * @details        依次分配并清零状态结构、绑定 guest、初始化自旋锁与周期/
 *                 更新两个定时器事件、从 guest 设备树读取 interrupts 属性的
 *                 第 0 个元素作为中断号、初始化 CMOS 状态、挂接 CMOS 内存
 *                 读写回调，最后调用 arch_guest_set_cmos() 把状态交给架构层。
 *
 * @note           失败路径只释放已分配的状态结构，已注册到定时器或架构层的
 *                 资源不会被回收。
 */
static int mc146818_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int               rc;
    cmos_rtc_state_t *s = vmm_zalloc(sizeof(cmos_rtc_state_t));

    CMOS_LOG(LVL_DEBUG, "Probing MC146818 RTC Emulator.\n");

    if (!s) {
        goto _error;
    }

    s->guest = guest;

    INIT_SPIN_LOCK(&s->lock);

    rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->irq, 0);

    if (rc) {
        CMOS_LOG(LVL_ERR, "Failed to get IRQ entry in guest DTS.\n");
        goto _error;
    }

    INIT_TIMER_EVENT(&s->periodic_timer, &rtc_periodic_timer, s);
    INIT_TIMER_EVENT(&s->update_timer, &rtc_update_timer, s);

    if (mc146818_state_init(s) != VMM_OK) {
        CMOS_LOG(LVL_ERR, "Failed to initialize default state of CMOS/RTC\n");
        goto _error;
    }

    edev->private     = (void *)s;

    s->rtc_cmos_read  = &rtc_cmos_read_memory;
    s->rtc_cmos_write = &rtc_cmos_write_memory;

    arch_guest_set_cmos(guest, s);

    return VMM_OK;

_error:

    if (s) {
        vmm_free(s);
    }

    s = NULL;
    return VMM_ERR_FAIL;
}

/**
 * @brief          模拟设备移除回调
 *
 * @param[in]      edev  待移除的模拟设备，其 private 指向 CMOS/RTC 状态
 *
 * @return         恒为 VMM_OK
 *
 * @note           仅释放状态结构，未停止周期/更新定时器事件，也未清除
 *                 架构层保存的 CMOS 指针，定时器再次触发将访问已释放内存。
 */
static int mc146818_emulator_remove(vmm_emulate_device_t *edev)
{
    struct cmos_rtc_state *s = edev->private;

    vmm_free(s);

    return VMM_OK;
}

/** 设备树匹配表：兼容 "motorola,mc146818" 的 rtc 类型节点 */
static struct vmm_device_tree_nodeid mc146818_emuid_table[] = {
    {
     .type       = "rtc",
     .compatible = "motorola,mc146818",
     .data       = NULL,
     },
    {/* end of list */},
};

/** MC146818 RTC 模拟器实例，注册后由设备树匹配触发探测 */
static vmm_emulator_t mc146818rtc_emulator = {
    .name        = "mc146818",
    .match_table = mc146818_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = mc146818_emulator_probe,
    .read8       = mc146818_emulator_read8,
    .write8      = mc146818_emulator_write8,
    .read16      = mc146818_emulator_read16,
    .write16     = mc146818_emulator_write16,
    .read32      = mc146818_emulator_read32,
    .write32     = mc146818_emulator_write32,
    .reset       = mc146818_emulator_reset,
    .remove      = mc146818_emulator_remove};

/**
 * @brief          模块初始化入口
 *
 * @return         透传 vmm_device_emulate_register_emulator() 的返回值，
 *                 VMM_OK 表示模拟器注册成功
 */
static int __init mc146818_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&mc146818rtc_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit mc146818_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&mc146818rtc_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
