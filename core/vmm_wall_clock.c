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
 * @file vmm_wall_clock.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 壁钟（Wall Clock）子系统实现
 *
 *  This source has been adapted from linux/kernel/time.c
 *
 *  Copyright (C) 1991, 1992  Linus Torvalds
 *
 *  This file contains the interface functions for the various
 *  time related system calls: time, stime, gettimeofday, settimeofday,
 *                 adjtime
 *
 *  The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_spinlocks.h>
#include <vmm_timer.h>
#include <vmm_wall_clock.h>

/**
 * @brief 壁钟子系统控制结构
 */
struct vmm_wall_clock_ctrl {
    vmm_spinlock_t   lock;               /**< 保护壁钟状态的自旋锁 */
    vmm_time_value_t tv;                 /**< 最近一次设置的系统时间 */
    vmm_timezone_t   tz;                 /**< 当前时区信息 */
    uint64_t         last_modify_tstamp; /**< 上次设置时间时的定时器时间戳 */
};

static struct vmm_wall_clock_ctrl wclk;

/**
 * @brief          将秒与纳秒归一化后写入时间值结构体
 *
 * @param[out]     tv   目标时间值结构体指针
 * @param[in]      sec  秒数
 * @param[in]      nsec 纳秒值（可超过一秒或为负，会被归一化）
 *
 * @note           归一化后保证 tv_nsec 落在 [0, NSEC_PER_SEC) 区间
 */
void vmm_time_value_set_normalized(vmm_time_value_t *tv, time64_t sec, time64_t nsec)
{
    while (nsec >= NSEC_PER_SEC) {
        /*
         * 下面的 asm() 阻止编译器把该循环优化为取模运算，
         * 参见 include/linux/time.h 中的 __iter_div_u64_rem()
         */
        asm("" : "+rm"(nsec));
        nsec -= NSEC_PER_SEC;
        ++sec;
    }

    while (nsec < 0) {
        asm("" : "+rm"(nsec));
        nsec += NSEC_PER_SEC;
        --sec;
    }

    tv->tv_sec  = sec;
    tv->tv_nsec = nsec;
}

/**
 * @brief          将两个时间值相加
 *
 * @param[in]      lhs 左侧操作数
 * @param[in]      rhs 右侧操作数
 *
 * @return         两个时间值之和；发生溢出时饱和到
 *                 VMM_TIMEVAL_SEC_MAX
 */
vmm_time_value_t vmm_time_value_add(vmm_time_value_t lhs, vmm_time_value_t rhs)
{
    vmm_time_value_t tv_delta;
    vmm_time_value_set_normalized(&tv_delta, lhs.tv_sec + rhs.tv_sec, lhs.tv_nsec + rhs.tv_nsec);

    if (tv_delta.tv_sec < lhs.tv_sec || tv_delta.tv_sec < rhs.tv_sec) {
        tv_delta.tv_sec = VMM_TIMEVAL_SEC_MAX;
    }

    return tv_delta;
}

/**
 * @brief          将两个时间值相减
 *
 * @param[in]      lhs 被减数
 * @param[in]      rhs 减数
 *
 * @return         两个时间值之差；结果异常时饱和到
 *                 VMM_TIMEVAL_SEC_MAX
 */
vmm_time_value_t vmm_time_value_sub(vmm_time_value_t lhs, vmm_time_value_t rhs)
{
    vmm_time_value_t tv_delta;
    vmm_time_value_set_normalized(&tv_delta, lhs.tv_sec - rhs.tv_sec, lhs.tv_nsec - rhs.tv_nsec);

    if (tv_delta.tv_sec < lhs.tv_sec || tv_delta.tv_sec < rhs.tv_sec) {
        tv_delta.tv_sec = VMM_TIMEVAL_SEC_MAX;
    }

    return tv_delta;
}

/**
 * @brief          将纳秒值转换为时间值结构体
 *
 * @param[in]      nsec 纳秒值（可为负）
 *
 * @return         换算得到的时间值结构体
 */
vmm_time_value_t vmm_ns_to_timeval(const time64_t nsec)
{
    vmm_time_value_t tv;

    if (!nsec) {
        tv.tv_sec  = 0;
        tv.tv_nsec = 0;
        return tv;
    }

    tv.tv_sec  = sdiv64(nsec, NSEC_PER_SEC);
    tv.tv_nsec = nsec - tv.tv_sec * NSEC_PER_SEC;

    if (tv.tv_nsec < 0) {
        tv.tv_sec--;
        tv.tv_nsec += NSEC_PER_SEC;
    }

    return tv;
}

/**
 * @brief 判断给定年份是否为闰年
 *
 * @param year 年份
 * @return 闰年返回非 0，否则返回 0
 */
static int __isleap(long year)
{
    return (year) % 4 == 0 && ((year) % 100 != 0 || (year) % 400 == 0);
}

/**
 * @brief          长整型向下取整除法
 *
 * @param[in]      a 被除数
 * @param[in]      b 除数
 *
 * @return         a / b 向下取整的结果
 */
static long math_div(long a, long b)
{
    return sdiv64(a, b) - (smod64(a, b) < 0);
}

/**
 * @brief          统计两个年份区间内的闰年数量
 *
 * @param[in]      y1 起始年份（要求不大于 y2）
 * @param[in]      y2 结束年份
 *
 * @return         从 y1 到 y2 之间的闰年数量
 */
static long leaps_between(long y1, long y2)
{
    long leaps1 = math_div(y1 - 1, 4) - math_div(y1 - 1, 100) + math_div(y1 - 1, 400);
    long leaps2 = math_div(y2 - 1, 4) - math_div(y2 - 1, 100) + math_div(y2 - 1, 400);
    return leaps2 - leaps1;
}

/* 每个月之前累计的天数（[0] 为平年，[1] 为闰年） */
static const unsigned short __mon_yday[2][13] = {
    /* 平年 */
    {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365},
    /* 闰年 */
    {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366}
};

#define SECS_PER_HOUR (60 * 60)
#define SECS_PER_DAY  (SECS_PER_HOUR * 24)

/**
 * @brief          将总秒数转换为日历信息
 *
 * @param[in]      totalsecs 自 1970-01-01 00:00:00 起的总秒数
 * @param[in]      offset    时区偏移（分钟）
 * @param[out]     result    日历信息输出结构体指针
 */
void vmm_wall_clock_mkinfo(time64_t totalsecs, int offset, vmm_time_info_t *result)
{
    long                  days;
    long                  rem;
    long                  y;
    const unsigned short *ip;

    days = sdiv64(totalsecs, SECS_PER_DAY);
    rem  = totalsecs - days * SECS_PER_DAY;
    rem += offset;

    while (rem < 0) {
        rem += SECS_PER_DAY;
        --days;
    }

    while (rem >= SECS_PER_DAY) {
        rem -= SECS_PER_DAY;
        ++days;
    }

    result->tm_hour = rem / SECS_PER_HOUR;
    rem %= SECS_PER_HOUR;
    result->tm_minute      = rem / 60;
    result->tm_second      = rem % 60;

    /* 1970 年 1 月 1 日是星期四 */
    result->tm_week_of_day = (4 + days) % 7;

    if (result->tm_week_of_day < 0) {
        result->tm_week_of_day += 7;
    }

    y = 1970;

    while (days < 0 || days >= (__isleap(y) ? 366 : 365)) {
        /* 先按每年 365 天估算修正后的年份 */
        long yg = y + math_div(days, 365);

        /* 按估算年份调整 DAYS 和 y */
        days -= (yg - y) * 365 + leaps_between(y, yg);
        y = yg;
    }

    result->tm_year        = y - 1900;

    result->tm_year_of_day = days;

    ip                     = __mon_yday[__isleap(y)];

    for (y = 11; days < ip[y]; y--) {
        continue;
    }

    days -= ip[y];

    result->tm_month        = y;
    result->tm_month_of_day = days + 1;
}

/**
 * @brief          将日历时间转换为自 1970 年起的总秒数
 *
 * @param[in]      year0 年份（如 2026）
 * @param[in]      mon0  月份（1-12）
 * @param[in]      day   日
 * @param[in]      hour  小时
 * @param[in]      min   分钟
 * @param[in]      sec   秒
 *
 * @return         自 1970-01-01 00:00:00 起的总秒数
 *
 * @note           算法源自 Gauss（儒略历需去掉 year/100、year/400
 *                 项并加 10）；Linux 的 mktime() 在 32 位 long 平台
 *                 上会于 2106-02-07 06:28:16 溢出，因此本实现返回
 *                 time64_t 以避免溢出
 */
time64_t vmm_wall_clock_mktime(
    const uint32_t year0, const uint32_t mon0, const uint32_t day, const uint32_t hour, const uint32_t min, const uint32_t sec)
{
    uint32_t year = year0;
    uint32_t mon  = mon0;
    uint64_t ret;

    /* 月份 1..12 重排为 11,12,1..10 */
    if (0 >= (int)(mon -= 2)) {
        mon += 12; /* 把 2 月放到最后，因为它有闰日 */
        year -= 1;
    }

    /* 转换为天数 */
    ret = (uint64_t)(year / 4 - year / 100 + year / 400 + 367 * mon / 12 + day);
    ret += (uint64_t)(year) * 365 - 719499;

    /* 转换为小时数 */
    ret *= (uint64_t)24;
    ret += hour;

    /* 转换为分钟数 */
    ret *= (uint64_t)60;
    ret += min;

    /* 转换为秒数 */
    ret *= (uint64_t)60;
    ret += sec;

    return (time64_t)ret;
}

/**
 * @brief          设置壁钟的本地时间
 *
 * @param[in]      tv 新的时间值结构体指针
 *
 * @return         VMM_OK 表示设置成功；VMM_ERR_FAIL 表示 tv 为空
 *
 * @note           同时记录设置时刻的定时器时间戳，供后续读取
 *                 时补算已流逝的时间
 */
int vmm_wall_clock_set_local_time(vmm_time_value_t *tv)
{
    irq_flags_t flags;

    if (!tv) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&wclk.lock, flags);

    wclk.tv.tv_sec          = tv->tv_sec;
    wclk.tv.tv_nsec         = tv->tv_nsec;
    wclk.last_modify_tstamp = vmm_timer_timestamp();

    vmm_spin_unlock_irq_restore(&wclk.lock, flags);

    return VMM_OK;
}

/**
 * @brief          获取壁钟的当前本地时间
 *
 * @param[out]     tv 读取结果时间值结构体指针
 *
 * @return         VMM_OK 表示读取成功；VMM_ERR_FAIL 表示 tv 为空
 *
 * @note           返回值在最近一次设置时间的基础上叠加自
 *                 last_modify_tstamp 起流逝的时间
 */
int vmm_wall_clock_get_local_time(vmm_time_value_t *tv)
{
    irq_flags_t flags;
    uint64_t    tdiff;
    uint64_t    tdiv;
    uint64_t    tmod;

    if (!tv) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&wclk.lock, flags);

    tv->tv_sec  = wclk.tv.tv_sec;
    tv->tv_nsec = wclk.tv.tv_nsec;
    tdiff       = vmm_timer_timestamp() - wclk.last_modify_tstamp;

    vmm_spin_unlock_irq_restore(&wclk.lock, flags);

    tdiv = udiv64(tdiff, NSEC_PER_SEC);
    tmod = tdiff - tdiv * NSEC_PER_SEC;
    tv->tv_nsec += tmod;

    while (NSEC_PER_SEC <= tv->tv_nsec) {
        tv->tv_sec++;
        tv->tv_nsec -= NSEC_PER_SEC;
    }

    tv->tv_sec += tdiv;

    return VMM_OK;
}

/**
 * @brief          设置壁钟的时区
 *
 * @param[in]      tz 新时区信息指针
 *
 * @return         VMM_OK 表示设置成功；VMM_ERR_FAIL 表示 tz 为空
 *
 * @note           会根据新旧时区向西偏移的差值同步调整当前
 *                 系统时间的秒数
 */
int vmm_wall_clock_set_timezone(vmm_timezone_t *tz)
{
    int         minuteswest;
    irq_flags_t flags;

    if (!tz) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&wclk.lock, flags);

    minuteswest = tz->tz_minutes_greenwich - wclk.tz.tz_minutes_greenwich;
    wclk.tv.tv_sec += minuteswest * 60;
    wclk.tz.tz_minutes_greenwich = tz->tz_minutes_greenwich;
    wclk.tz.tz_dsttime           = tz->tz_dsttime;

    vmm_spin_unlock_irq_restore(&wclk.lock, flags);

    return VMM_OK;
}

/**
 * @brief          获取壁钟的时区
 *
 * @param[out]     tz 读取结果时区信息指针
 *
 * @return         VMM_OK 表示读取成功；VMM_ERR_FAIL 表示 tz 为空
 */
int vmm_wall_clock_get_timezone(vmm_timezone_t *tz)
{
    irq_flags_t flags;

    if (!tz) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save(&wclk.lock, flags);

    tz->tz_minutes_greenwich = wclk.tz.tz_minutes_greenwich;
    tz->tz_dsttime           = wclk.tz.tz_dsttime;

    vmm_spin_unlock_irq_restore(&wclk.lock, flags);

    return VMM_OK;
}

/**
 * @brief          一次性设置壁钟的时间与时区
 *
 * @param[in]      tv 时间值结构体指针（可为 NULL 表示不修改时间）
 * @param[in]      tz 时区信息指针（可为 NULL 表示不修改时区）
 *
 * @return         VMM_OK 表示设置成功；否则返回对应子设置函数的
 *                 错误码
 *
 * @note           先设置时区再设置时间，避免时区调整叠加在
 *                 新时间之上
 */
int vmm_wall_clock_set_timeofday(vmm_time_value_t *tv, vmm_timezone_t *tz)
{
    int rc;

    if (tz != NULL) {
        if ((rc = vmm_wall_clock_set_timezone(tz))) {
            return rc;
        }
    }

    if (tv != NULL) {
        if ((rc = vmm_wall_clock_set_local_time(tv))) {
            return rc;
        }
    }

    return VMM_OK;
}

/**
 * @brief          一次性读取壁钟的时间与时区
 *
 * @param[out]     tv 时间值读取结果指针（可为 NULL 表示不读取时间）
 * @param[out]     tz 时区信息读取结果指针（可为 NULL 表示不读取时区）
 *
 * @return         VMM_OK 表示读取成功；否则返回对应子读取函数的
 *                 错误码
 */
int vmm_wall_clock_get_timeofday(vmm_time_value_t *tv, vmm_timezone_t *tz)
{
    int rc;

    if (tz != NULL) {
        if ((rc = vmm_wall_clock_get_timezone(tz))) {
            return rc;
        }
    }

    if (tv != NULL) {
        if ((rc = vmm_wall_clock_get_local_time(tv))) {
            return rc;
        }
    }

    return VMM_OK;
}

/**
 * @brief          初始化壁钟子系统
 *
 * @return         VMM_OK 表示初始化成功
 *
 * @note           系统时间、时区均清零，last_modify_tstamp 记录
 *                 当前定时器时间戳
 */
int vmm_wall_clock_init(void)
{
    memset(&wclk, 0, sizeof(wclk));

    INIT_SPIN_LOCK(&wclk.lock);

    wclk.tv.tv_sec               = 0;
    wclk.tv.tv_nsec              = 0;

    wclk.tz.tz_minutes_greenwich = 0;
    wclk.tz.tz_dsttime           = 0;

    wclk.last_modify_tstamp      = vmm_timer_timestamp();

    return VMM_OK;
}
