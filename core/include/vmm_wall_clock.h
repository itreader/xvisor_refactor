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
 * @file vmm_wall_clock.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 壁钟（Wall Clock）子系统接口
 *
 * @details 壁钟保存最近一次设置的系统时间与时区，读取时叠加自设置
 *          时刻起由定时器累计的时间，从而提供当前时间。
 */
#ifndef _VMM_WALLCLOCK_H__
#define _VMM_WALLCLOCK_H__

#include <vmm_limits.h>
#include <vmm_types.h>

/**
 * @brief 时间值，包含秒和纳秒两部分
 */
typedef struct vmm_time_value {
    time64_t tv_sec;  /**< 秒数 */
    time64_t tv_nsec; /**< 纳秒数（归一化后为 0 到 NSEC_PER_SEC-1） */
} vmm_time_value_t;

/**
 * @brief 时区信息
 */
typedef struct vmm_timezone {
    int tz_minutes_greenwich; /**< 时区相对格林威治的分钟偏移，设置时按该偏移调整本地时间 */
    int tz_dsttime;           /**< 夏令时校正类型（当前仅保存，不参与时间计算） */
} vmm_timezone_t;

/**
 * @brief 日历时间信息
 */
typedef struct vmm_time_info {
    uint32_t tm_second;       /**< 分钟内的秒数，范围为 0 到 59 */
    uint32_t tm_minute;       /**< 小时内的分钟数，范围为 0 到 59 */
    uint32_t tm_hour;         /**< 午夜之后的小时数，范围为 0 到 23 */
    uint32_t tm_month_of_day; /**< 月内的日期，范围为 1 到 31 */
    uint32_t tm_month;        /**< 自一月起的月份数，范围为 0 到 11 */
    uint32_t tm_year;         /**< 自 1900 年起的年数 */
    uint32_t tm_week_of_day;  /**< 自周日起的天数，范围为 0 到 6 */
    uint32_t tm_year_of_day;  /**< 自 1 月 1 日起的天数，范围为 0 到 365 */
} vmm_time_info_t;

/**
 * @brief 时间值中秒数的最大值（time64_t 可表示的正数上限）
 */
#define VMM_TIMEVAL_SEC_MAX  ((1ULL << ((sizeof(time64_t) << 3) - 1)) - 1)
/** @brief 时间值中纳秒数的上限（一秒） */
#define VMM_TIMEVAL_NSEC_MAX NSEC_PER_SEC

/**
 * @brief 比较两个时间值
 *
 * @param lhs 左侧操作数
 * @param rhs 右侧操作数
 * @return lhs 小于 rhs 返回负值，相等返回 0，大于返回正值
 *         （秒数相同时比较纳秒差值）
 */
static inline int vmm_time_value_compare(const vmm_time_value_t *lhs, const vmm_time_value_t *rhs)
{
    if (lhs->tv_sec < rhs->tv_sec) {
        return -1;
    }

    if (lhs->tv_sec > rhs->tv_sec) {
        return 1;
    }

    return lhs->tv_nsec - rhs->tv_nsec;
}

/**
 * @brief 检查时间值是否已归一化
 *
 * @param tv 时间值结构体指针
 */
#define vmm_time_value_valid(tv) (((tv)->tv_sec >= 0) && (((uint64_t)(tv)->tv_nsec) < NSEC_PER_SEC))

/**
 * @brief 设置时间值的归一化值
 *
 * 把可能超出范围或为负的纳秒值折算进秒数，保证 tv_nsec 落在
 * [0, NSEC_PER_SEC) 区间。
 *
 * @param tv 目标时间值结构体指针
 * @param sec 秒数
 * @param nsec 纳秒值（可超过一秒或为负）
 */
void vmm_time_value_set_normalized(vmm_time_value_t *tv, time64_t sec, time64_t nsec);

/**
 * @brief 将两个时间值相加
 *
 * @param lhs 左侧操作数
 * @param rhs 右侧操作数
 * @return 两个时间值之和；秒数发生回绕时饱和为 VMM_TIMEVAL_SEC_MAX
 */
vmm_time_value_t vmm_time_value_add(vmm_time_value_t lhs, vmm_time_value_t rhs);

/**
 * @brief 将两个时间值相减
 *
 * @param lhs 被减数
 * @param rhs 减数
 * @return 两个时间值之差；若结果秒数小于 lhs 或 rhs 的秒数，则
 *         秒数被置为 VMM_TIMEVAL_SEC_MAX
 */
vmm_time_value_t vmm_time_value_sub(vmm_time_value_t lhs, vmm_time_value_t rhs);

/**
 * @brief 将时间值转换为纳秒
 *
 * @param tv 时间值结构体指针
 * @return 对应的纳秒数
 */
static inline time64_t vmm_time_value_to_ns(const vmm_time_value_t *tv)
{
    return ((time64_t)tv->tv_sec * NSEC_PER_SEC) + tv->tv_nsec;
}

/**
 * @brief 将纳秒值转换为时间值
 *
 * @param nsec 纳秒值（可为负）
 * @return 对应的时间值，tv_nsec 归一化为 0 到 NSEC_PER_SEC-1
 */
vmm_time_value_t vmm_ns_to_timeval(const time64_t nsec);

/**
 * @brief 根据总秒数生成日历信息
 *
 * @param totalsecs 自 1970-01-01 00:00:00 起的总秒数
 * @param offset 时区偏移（分钟）
 * @param result 日历信息输出指针
 */
void vmm_wall_clock_mkinfo(time64_t totalsecs, int offset, vmm_time_info_t *result);

/**
 * @brief 将公历日期转换为自 1970-01-01 起的秒数
 *
 * @param year0 年份（如 2026）
 * @param mon0 月份（1 到 12）
 * @param day 日
 * @param hour 小时
 * @param min 分钟
 * @param sec 秒
 * @return 自 1970-01-01 00:00:00 起的总秒数
 */
time64_t vmm_wall_clock_mktime(
    const uint32_t year0, const uint32_t mon0, const uint32_t day, const uint32_t hour, const uint32_t min, const uint32_t sec);

/**
 * @brief 设置壁钟的本地时间
 *
 * 同时记录设置时刻的定时器时间戳，供后续读取时补算已流逝时间。
 *
 * @param tv 新的时间值结构体指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 tv 为空
 */
int vmm_wall_clock_set_local_time(vmm_time_value_t *tv);

/**
 * @brief 获取壁钟的本地时间
 *
 * 在最近一次设置时间的基础上叠加自设置时刻起流逝的时间。
 *
 * @param tv 读取结果时间值结构体指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 tv 为空
 */
int vmm_wall_clock_get_local_time(vmm_time_value_t *tv);

/**
 * @brief 设置壁钟的时区
 *
 * 根据新旧时区相对格林威治偏移的差值同步调整当前系统时间的秒数。
 *
 * @param tz 新时区信息指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 tz 为空
 */
int vmm_wall_clock_set_timezone(vmm_timezone_t *tz);

/**
 * @brief 获取壁钟的时区
 *
 * @param tz 读取结果时区信息指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 tz 为空
 */
int vmm_wall_clock_get_timezone(vmm_timezone_t *tz);

/**
 * @brief 设置壁钟的时间与时区
 *
 * 先设置时区再设置时间，避免时区调整叠加在新时间之上。
 *
 * @param tv 时间值结构体指针；为 NULL 表示不修改时间
 * @param tz 时区信息指针；为 NULL 表示不修改时区
 * @return VMM_OK 表示成功；否则返回对应子设置函数的错误码
 */
int vmm_wall_clock_set_timeofday(vmm_time_value_t *tv, vmm_timezone_t *tz);

/**
 * @brief 获取壁钟的时间与时区
 *
 * @param tv 时间值读取结果指针；为 NULL 表示不读取时间
 * @param tz 时区信息读取结果指针；为 NULL 表示不读取时区
 * @return VMM_OK 表示成功；否则返回对应子读取函数的错误码
 */
int vmm_wall_clock_get_timeofday(vmm_time_value_t *tv, vmm_timezone_t *tz);

/**
 * @brief 初始化壁钟子系统
 *
 * 系统时间与时区均清零，并记录当前定时器时间戳。
 *
 * @return VMM_OK 表示成功
 */
int vmm_wall_clock_init(void);

#endif
