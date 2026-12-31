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
 * @file rtc-lib.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Real-Time Clock Library source
 *
 * This source has been adapted from Linux 3.xx.xx drivers/rtc/rtc-lib.c
 *
 * rtc and date/time utility functions
 *
 * Copyright (C) 2005-06 Tower Technologies
 * Author: Alessandro Zummo <a.zummo@towertech.it>
 *
 * The original code is licensed under the GPL.
 */

#include <drv/rtc.h>
#include <libs/mathlib.h>
#include <vmm_error.h>
#include <vmm_modules.h>
#include <vmm_wall_clock.h>

static const unsigned char rtc_days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

static const unsigned short rtc_ydays[2][13]   = {
    /* Normal years */
    {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365},
    /* Leap years */
    {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366}
};

#define LEAPS_THRU_END_OF(y) ((y) / 4 - (y) / 100 + (y) / 400)

/**
 * @brief 判断给定年份是否为闰年
 *
 * @details 规则：能被 4 整除且不能被 100 整除，或能被 400 整除。
 *
 * @param[in] year 公历年份（如 2016）
 *
 * @return TRUE 表示闰年，FALSE 表示平年
 */

bool rtc_is_leap_year(uint32_t year)
{
    return (!(year % 4) && (year % 100)) || !(year % 400);
}

VMM_ERR_XPORT_SYMBOL(rtc_is_leap_year);

/**
 * @brief 返回指定月份的天数
 *
 * @details 查表得到平年天数；若为闰年且月份为 2 月（month == 1），额外加 1 天。
 *
 * @param[in] month 月份，0 表示一月，最大 11
 * @param[in] year 公历年份，仅用于闰年判断
 *
 * @return 该月天数
 *
 * @note 调用者需保证 month 在 0..11 范围内，本函数不做边界检查。
 */

uint32_t rtc_month_days(uint32_t month, uint32_t year)
{
    return rtc_days_in_month[month] + (rtc_is_leap_year(year) && month == 1);
}

VMM_ERR_XPORT_SYMBOL(rtc_month_days);

/**
 * @brief 计算某日期在当年中的序号（从 0 开始）
 *
 * @details 按闰年与否选择月首累计表，累加 month 月之前的整月天数与当月第 day 天。
 *
 * @param[in] day 当月第几天（1 表示 1 号）
 * @param[in] month 月份，0 表示一月
 * @param[in] year 公历年份
 *
 * @return 一年中的第几天，1 月 1 日返回 0
 */

uint32_t rtc_year_days(uint32_t day, uint32_t month, uint32_t year)
{
    return rtc_ydays[rtc_is_leap_year(year)][month] + day - 1;
}

VMM_ERR_XPORT_SYMBOL(rtc_year_days);

/**
 * @brief 校验拆解后的时间是否合法
 *
 * @details 检查项：年份不小于 1970（tm_year >= 70）、月份 0..11、
 *          当月日期 1..该月天数（按闰年计算）、时 0..23、分 0..59、秒 0..59。
 *
 * @param[in] tm 待校验的时间结构
 *
 * @return TRUE 表示合法，FALSE 表示存在越界字段
 *
 * @note 不校验 tm_week_of_day 与 tm_year_of_day。
 */

bool rtc_valid_tm(struct rtc_time *tm)
{
    if (tm->tm_year < 70 || ((unsigned)tm->tm_month) >= 12 || tm->tm_month_of_day < 1 ||
        tm->tm_month_of_day > rtc_month_days(tm->tm_month, tm->tm_year + 1900) || ((unsigned)tm->tm_hour) >= 24 || ((unsigned)tm->tm_minute) >= 60 ||
        ((unsigned)tm->tm_second) >= 60) {
        return FALSE;
    }

    return TRUE;
}

VMM_ERR_XPORT_SYMBOL(rtc_valid_tm);

/**
 * @brief 把拆解时间转换为 UTC 秒数
 *
 * @details 以 tm_year + 1900 等字段调用 vmm_wall_clock_mktime()，结果写入 time。
 *
 * @param[in] tm 待转换的时间结构
 * @param[out] time 转换得到的自 1970-01-01 00:00:00 UTC 起的秒数
 *
 * @return VMM_OK 表示成功，VMM_ERR_FAIL 表示 tm 或 time 为空
 */
int rtc_tm_to_time(struct rtc_time *tm, uint64_t *time)
{
    if (!tm || !time) {
        return VMM_ERR_FAIL;
    }

    *time = (uint64_t)vmm_wall_clock_mktime(tm->tm_year + 1900, tm->tm_month + 1, tm->tm_month_of_day, tm->tm_hour, tm->tm_minute, tm->tm_second);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(rtc_tm_to_time);

/**
 * @brief 把拆解时间转换为 64 位 UTC 秒数
 *
 * @details 与 rtc_tm_to_time 计算方式相同，但直接返回结果。
 *
 * @param[in] tm 待转换的时间结构
 *
 * @return 自 1970-01-01 00:00:00 UTC 起的秒数；tm 为空时返回 VMM_ERR_INVALID
 */

time64_t rtc_tm_to_time64(struct rtc_time *tm)
{
    if (!tm) {
        return VMM_ERR_INVALID;
    }

    return (time64_t)vmm_wall_clock_mktime(tm->tm_year + 1900, tm->tm_month + 1, tm->tm_month_of_day, tm->tm_hour, tm->tm_minute, tm->tm_second);
}

VMM_ERR_XPORT_SYMBOL(rtc_tm_to_time64);

/**
 * @brief 把 UTC 秒数拆解为日历时间的内部实现
 *
 * @details 实现要点：
 *          - 按 86400 秒拆出天数与当日剩余秒数；
 *          - 星期以 1970-01-01 为星期四（4）推算；
 *          - 以 1970 + days/365 估计年份并扣除闰日差，若修正后为负则回退一年；
 *          - 填 tm_year（相对 1900）、tm_year_of_day（从 1 开始）；
 *          - 逐月扣减天数得到 tm_month 与 tm_month_of_day（从 1 开始）；
 *          - 由剩余秒数算出时、分、秒。
 *
 * @param[in] time 自 1970-01-01 00:00:00 UTC 起的秒数
 * @param[out] tm 输出的拆解时间结构
 */

static void __rtc_time_to_tm(uint64_t time, struct rtc_time *tm)
{
    uint32_t month, year;
    int      days;

    days = udiv64(time, 86400);
    time -= (uint32_t)days * 86400;

    /* day of the week, 1970-01-01 was a Thursday */
    tm->tm_week_of_day = (days + 4) % 7;

    year               = 1970 + days / 365;
    days -= (year - 1970) * 365 + LEAPS_THRU_END_OF(year - 1) - LEAPS_THRU_END_OF(1970 - 1);

    if (days < 0) {
        year -= 1;
        days += 365 + rtc_is_leap_year(year);
    }

    tm->tm_year        = year - 1900;
    tm->tm_year_of_day = days + 1;

    for (month = 0; month < 11; month++) {
        int newdays;

        newdays = days - rtc_month_days(month, year);

        if (newdays < 0) {
            break;
        }

        days = newdays;
    }

    tm->tm_month        = month;
    tm->tm_month_of_day = days + 1;

    tm->tm_hour         = udiv64(time, 3600);
    time -= tm->tm_hour * 3600;
    tm->tm_minute = udiv64(time, 60);
    tm->tm_second = time - tm->tm_minute * 60;
}

/**
 * @brief 把 UTC 秒数拆解为日历时间
 *
 * @details 直接调用 __rtc_time_to_tm() 完成换算。
 *
 * @param[in] time 自 1970-01-01 00:00:00 UTC 起的秒数
 * @param[out] tm 输出的拆解时间结构
 */

void rtc_time_to_tm(uint64_t time, struct rtc_time *tm)
{
    __rtc_time_to_tm(time, tm);
}

VMM_ERR_XPORT_SYMBOL(rtc_time_to_tm);

/**
 * @brief 把 64 位 UTC 秒数拆解为日历时间
 *
 * @details 直接调用 __rtc_time_to_tm() 完成换算。
 *
 * @param[in] time 自 1970-01-01 00:00:00 UTC 起的秒数
 * @param[out] tm 输出的拆解时间结构
 */

void rtc_time64_to_tm(time64_t time, struct rtc_time *tm)
{
    __rtc_time_to_tm(time, tm);
}

VMM_ERR_XPORT_SYMBOL(rtc_time64_to_tm);
