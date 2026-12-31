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
 * @file rtc-pl031.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Real Time Clock interface for ARM AMBA PrimeCell 031 RTC
 *
 * The source has been largely adapted from Linux 3.x or higher:
 * drivers/rtc/rtc-pl031.c
 *
 * Author: Deepak Saxena <dsaxena@plexity.net>
 *
 * Copyright 2006 (c) MontaVista Software, Inc.
 *
 * Author: Mian Yousaf Kaukab <mian.yousaf.kaukab@stericsson.com>
 * Copyright 2010 (c) ST-Ericsson AB
 *
 * The original code is licensed under the GPL.
 */

#include <drv/amba/bus.h>
#include <drv/rtc.h>
#include <libs/bcd.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "PL031 RTC Driver"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (RTC_DEVICE_CLASS_IPRIORITY + 1)
#define MODULE_INIT      pl031_driver_init
#define MODULE_EXIT      pl031_driver_exit

/*
 * Register definitions
 */
#define RTC_DR           0x00 /* Data read register */
#define RTC_MR           0x04 /* Match register */
#define RTC_LR           0x08 /* Data load register */
#define RTC_CR           0x0c /* Control register */
#define RTC_IMSC         0x10 /* Interrupt mask and set register */
#define RTC_RIS          0x14 /* Raw interrupt status register */
#define RTC_MIS          0x18 /* Masked interrupt status register */
#define RTC_ICR          0x1c /* Interrupt clear register */
/* ST variants have additional timer functionality */
#define RTC_TDR          0x20      /* Timer data read register */
#define RTC_TLR          0x24      /* Timer data load register */
#define RTC_TCR          0x28      /* Timer control register */
#define RTC_YDR          0x30      /* Year data read register */
#define RTC_YMR          0x34      /* Year match register */
#define RTC_YLR          0x38      /* Year data load register */

#define RTC_CR_CWEN      (1 << 26) /* Clockwatch enable bit */

#define RTC_TCR_EN       (1 << 1)  /* Periodic timer enable bit */

/* Common bit definitions for Interrupt status and control registers */
#define RTC_BIT_AI       (1 << 0) /* Alarm interrupt bit */
#define RTC_BIT_PI       (1 << 1) /* Periodic interrupt bit. ST variants only. */

/* Common bit definations for ST v2 for reading/writing time */
#define RTC_SEC_SHIFT    0
#define RTC_SEC_MASK     (0x3F << RTC_SEC_SHIFT)  /* Second [0-59] */
#define RTC_MIN_SHIFT    6
#define RTC_MIN_MASK     (0x3F << RTC_MIN_SHIFT)  /* Minute [0-59] */
#define RTC_HOUR_SHIFT   12
#define RTC_HOUR_MASK    (0x1F << RTC_HOUR_SHIFT) /* Hour [0-23] */
#define RTC_WDAY_SHIFT   17
#define RTC_WDAY_MASK    (0x7 << RTC_WDAY_SHIFT)  /* Day of Week [1-7] 1=Sunday */
#define RTC_MDAY_SHIFT   20
#define RTC_MDAY_MASK    (0x1F << RTC_MDAY_SHIFT) /* Day of Month [1-31] */
#define RTC_MON_SHIFT    25
#define RTC_MON_MASK     (0xF << RTC_MON_SHIFT)   /* Month [1-12] 1=January */

#define RTC_TIMER_FREQ   32768

struct pl031_local {
    struct rtc_device *rtc;
    void              *base;
    uint32_t           irq;
    uint8_t            hw_designer;
    uint8_t            hw_revision : 4;
};

/**
 * @brief 使能或禁止 PL031 闹钟中断
 *
 * @details 先向 RTC_ICR 写 RTC_BIT_AI 清除可能挂起的闹钟中断，
 *          再读 RTC_IMSC：enabled 等于 1 时置 AI 位，否则清除 AI 位，
 *          其他中断屏蔽位保持不变。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[in] enabled 等于 1 表示使能闹钟中断，其余值表示禁止
 *
 * @return 始终返回 0
 */

static int pl031_alarm_irq_enable(struct rtc_device *rd, uint32_t enabled)
{
    uint64_t            imsc;
    struct pl031_local *ldata = rd->private;

    /* Clear any pending alarm interrupts. */
    vmm_writel(RTC_BIT_AI, (void *)(ldata->base + RTC_ICR));

    imsc = vmm_readl((void *)(ldata->base + RTC_IMSC));

    if (enabled == 1) {
        vmm_writel(imsc | RTC_BIT_AI, (void *)(ldata->base + RTC_IMSC));
    } else {
        vmm_writel(imsc & ~RTC_BIT_AI, (void *)(ldata->base + RTC_IMSC));
    }

    return 0;
}

/**
 * @brief 把日历时间编码为 ST v2 专有寄存器格式
 *
 * @details 实现要点：
 *          - 校验星期字段：允许 -1（未提供）或 0..6；硬件不做星期掩码，
 *            因此 -1 时先用 rtc_tm_to_time()/rtc_time_to_tm() 反算出真实星期；
 *          - 年份以 BCD 编码：低字节为 year %% 100，高字节为 year / 100；
 *          - 时间字段按位打包：月（1..12）、日、星期（1..7，1 表示周日）、
 *            时、分、秒。
 *
 * @param[in] rd RTC 设备（用于打印错误日志）
 * @param[in] tm 待编码的日历时间
 * @param[out] st_time 打包后的时间寄存器值
 * @param[out] bcd_year 打包后的年份寄存器值
 *
 * @return 0 表示成功，VMM_ERR_INVALID 表示星期字段非法
 */
static int pl031_stv2_tm_to_time(struct rtc_device *rd, struct rtc_time *tm, uint64_t *st_time, uint64_t *bcd_year)
{
    int year = tm->tm_year + 1900;
    int wday = tm->tm_week_of_day;

    /* wday masking is not working in hardware so wday must be valid */
    if (wday < -1 || wday > 6) {
        vmm_lerror(rd->dev.name, "invalid wday value %d\n", tm->tm_week_of_day);
        return VMM_ERR_INVALID;
    } else if (wday == -1) {
        /* wday is not provided, calculate it here */
        uint64_t        time;
        struct rtc_time calc_tm;

        rtc_tm_to_time(tm, &time);
        rtc_time_to_tm(time, &calc_tm);
        wday = calc_tm.tm_week_of_day;
    }

    *bcd_year = (bin2bcd(year % 100) | bin2bcd(year / 100) << 8);

    *st_time  = ((tm->tm_month + 1) << RTC_MON_SHIFT) | (tm->tm_month_of_day << RTC_MDAY_SHIFT) | ((wday + 1) << RTC_WDAY_SHIFT) |
               (tm->tm_hour << RTC_HOUR_SHIFT) | (tm->tm_minute << RTC_MIN_SHIFT) | (tm->tm_second << RTC_SEC_SHIFT);

    return 0;
}

/**
 * @brief 把 ST v2 寄存器格式解码为日历时间
 *
 * @details 由 BCD 年份还原公历年，再逐字段解出月（减 1 变成 0 基）、日、
 *          星期（减 1）、时、分、秒；先用完整年份计算年内序号，
 *          最后把 tm_year 换算为相对 1900 的值。
 *
 * @param[in] st_time 时间寄存器原始值
 * @param[in] bcd_year 年份寄存器原始值（BCD 编码）
 * @param[out] tm 输出的日历时间
 *
 * @return 始终返回 0
 */
static int pl031_stv2_time_to_tm(uint64_t st_time, uint64_t bcd_year, struct rtc_time *tm)
{
    tm->tm_year         = bcd2bin(bcd_year) + (bcd2bin(bcd_year >> 8) * 100);
    tm->tm_month        = ((st_time & RTC_MON_MASK) >> RTC_MON_SHIFT) - 1;
    tm->tm_month_of_day = ((st_time & RTC_MDAY_MASK) >> RTC_MDAY_SHIFT);
    tm->tm_week_of_day  = ((st_time & RTC_WDAY_MASK) >> RTC_WDAY_SHIFT) - 1;
    tm->tm_hour         = ((st_time & RTC_HOUR_MASK) >> RTC_HOUR_SHIFT);
    tm->tm_minute       = ((st_time & RTC_MIN_MASK) >> RTC_MIN_SHIFT);
    tm->tm_second       = ((st_time & RTC_SEC_MASK) >> RTC_SEC_SHIFT);

    tm->tm_year_of_day  = rtc_year_days(tm->tm_month_of_day, tm->tm_month, tm->tm_year);
    tm->tm_year -= 1900;

    return 0;
}

/**
 * @brief 读取 ST v2 变体的当前时间
 *
 * @details 读取 RTC_DR 与 RTC_YDR，经 pl031_stv2_time_to_tm() 解码后写入 tm。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[out] tm 输出的当前日历时间
 *
 * @return 始终返回 0
 */

static int pl031_stv2_read_time(struct rtc_device *rd, struct rtc_time *tm)
{
    struct pl031_local *ldata = rd->private;

    pl031_stv2_time_to_tm(vmm_readl(ldata->base + RTC_DR), vmm_readl(ldata->base + RTC_YDR), tm);

    return 0;
}

/**
 * @brief 设置 ST v2 变体的当前时间
 *
 * @details 先编码年份与时间，成功时先写 RTC_YLR（年份）再写 RTC_LR（时间）。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[in] tm 待设置的日历时间
 *
 * @return 0 表示成功，否则为编码失败的错误码
 */

static int pl031_stv2_set_time(struct rtc_device *rd, struct rtc_time *tm)
{
    uint64_t            time;
    uint64_t            bcd_year;
    struct pl031_local *ldata = rd->private;
    int                 ret;

    ret = pl031_stv2_tm_to_time(rd, tm, &time, &bcd_year);

    if (ret == 0) {
        vmm_writel(bcd_year, ldata->base + RTC_YLR);
        vmm_writel(time, ldata->base + RTC_LR);
    }

    return ret;
}

/**
 * @brief 读取 ST v2 变体的闹钟设置
 *
 * @details 由 RTC_MR 与 RTC_YMR 解码出闹钟时间；pending 取自 RTC_RIS 的
 *          AI 位，enabled 取自 RTC_IMSC 的 AI 位。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[out] alarm 输出的闹钟信息
 *
 * @return 始终返回 0
 */

static int pl031_stv2_read_alarm(struct rtc_device *rd, struct rtc_wkalrm *alarm)
{
    struct pl031_local *ldata = rd->private;
    int                 ret;

    ret            = pl031_stv2_time_to_tm(vmm_readl(ldata->base + RTC_MR), vmm_readl(ldata->base + RTC_YMR), &alarm->time);

    alarm->pending = vmm_readl(ldata->base + RTC_RIS) & RTC_BIT_AI;
    alarm->enabled = vmm_readl(ldata->base + RTC_IMSC) & RTC_BIT_AI;

    return ret;
}

/**
 * @brief 设置 ST v2 变体的闹钟
 *
 * @details 要求闹钟时间为非通配（逐字段确定）的时间，编码成功后写入
 *          RTC_YMR 与 RTC_MR，并按 alarm->enabled 使能闹钟中断。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[in] alarm 待设置的闹钟信息
 *
 * @return 0 表示成功，否则为校验或编码失败的错误码
 *
 * @note 属代码现状，本批仅登记不改：rtc_valid_tm() 在时间合法时返回
 *       TRUE(1)，本函数却在返回值为 0 时才写入闹钟，判断条件与返回值
 *       语义相反，导致合法闹钟时间不会被真正编程到硬件。
 */

static int pl031_stv2_set_alarm(struct rtc_device *rd, struct rtc_wkalrm *alarm)
{
    struct pl031_local *ldata = rd->private;
    uint64_t            time;
    uint64_t            bcd_year;
    int                 ret;

    /* At the moment, we can only deal with non-wildcarded alarm times. */
    ret = rtc_valid_tm(&alarm->time);

    if (ret == 0) {
        ret = pl031_stv2_tm_to_time(rd, &alarm->time, &time, &bcd_year);

        if (ret == 0) {
            vmm_writel(bcd_year, ldata->base + RTC_YMR);
            vmm_writel(time, ldata->base + RTC_MR);

            pl031_alarm_irq_enable(rd, alarm->enabled);
        }
    }

    return ret;
}

/**
 * @brief PL031 RTC 中断处理
 *
 * @details 读取 RTC_MIS；非零时把该值写回 RTC_ICR 清除中断，
 *          并按位生成事件：AI 对应 RTC_AF | RTC_IRQF，
 *          仅当厂商为 AMBA_VENDOR_ST 时 PI 对应 RTC_PF | RTC_IRQF，
 *          随后调用 rtc_update_irq() 上报。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的 struct pl031_local 指针
 *
 * @return 有中断时返回 VMM_IRQ_HANDLED，否则返回 VMM_IRQ_NONE
 */

static vmm_irq_return_t pl031_irq_handler(int irq_no, void *dev)
{
    struct pl031_local *ldata = (struct pl031_local *)dev;
    uint64_t            rtcmis;
    uint64_t            events = 0;

    rtcmis                     = vmm_readl((void *)(ldata->base + RTC_MIS));

    if (rtcmis) {
        vmm_writel(rtcmis, (void *)(ldata->base + RTC_ICR));

        if (rtcmis & RTC_BIT_AI) {
            events |= (RTC_AF | RTC_IRQF);
        }

        /* Timer interrupt is only available in ST variants */
        if ((rtcmis & RTC_BIT_PI) && (ldata->hw_designer == AMBA_VENDOR_ST)) {
            events |= (RTC_PF | RTC_IRQF);
        }

        rtc_update_irq(ldata->rtc, 1, events);

        return VMM_IRQ_HANDLED;
    }

    return VMM_IRQ_NONE;
}

/**
 * @brief 读取 PL031 当前时间
 *
 * @details 读取 RTC_DR（32 位秒计数）并拆解为日历时间。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[out] tm 输出的当前日历时间
 *
 * @return 始终返回 0
 */

static int pl031_read_time(struct rtc_device *rd, struct rtc_time *tm)
{
    struct pl031_local *ldata = rd->private;

    rtc_time_to_tm(vmm_readl(ldata->base + RTC_DR), tm);

    return 0;
}

/**
 * @brief 设置 PL031 当前时间
 *
 * @details 把日历时间换算为秒后写入 RTC_LR 触发装载。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[in] tm 待设置的日历时间
 *
 * @return 0 表示成功，否则为时间换算失败的错误码
 */

static int pl031_set_time(struct rtc_device *rd, struct rtc_time *tm)
{
    uint64_t            time;
    struct pl031_local *ldata = rd->private;
    int                 ret;

    ret = rtc_tm_to_time(tm, &time);

    if (ret == 0) {
        vmm_writel(time, ldata->base + RTC_LR);
    }

    return ret;
}

/**
 * @brief 读取 PL031 闹钟设置
 *
 * @details 由 RTC_MR（秒计数）解码出闹钟时间；pending 取自 RTC_RIS 的 AI 位，
 *          enabled 取自 RTC_IMSC 的 AI 位。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[out] alarm 输出的闹钟信息
 *
 * @return 始终返回 0
 */

static int pl031_read_alarm(struct rtc_device *rd, struct rtc_wkalrm *alarm)
{
    struct pl031_local *ldata = rd->private;

    rtc_time_to_tm(vmm_readl(ldata->base + RTC_MR), &alarm->time);

    alarm->pending = vmm_readl(ldata->base + RTC_RIS) & RTC_BIT_AI;
    alarm->enabled = vmm_readl(ldata->base + RTC_IMSC) & RTC_BIT_AI;

    return 0;
}

/**
 * @brief 设置 PL031 闹钟
 *
 * @details 要求闹钟时间为非通配时间，换算为秒后写入 RTC_MR，
 *          并按 alarm->enabled 使能闹钟中断。
 *
 * @param[in] rd RTC 设备，private 指向 struct pl031_local
 * @param[in] alarm 待设置的闹钟信息
 *
 * @return 0 表示成功，否则为校验或换算失败的错误码
 *
 * @note 属代码现状，本批仅登记不改：rtc_valid_tm() 在时间合法时返回
 *       TRUE(1)，本函数却在返回值为 0 时才写入闹钟，判断条件与返回值
 *       语义相反，导致合法闹钟时间不会被真正编程到硬件。
 */

static int pl031_set_alarm(struct rtc_device *rd, struct rtc_wkalrm *alarm)
{
    struct pl031_local *ldata = rd->private;
    uint64_t            time;
    int                 ret;

    /* At the moment, we can only deal with non-wildcarded alarm times. */
    ret = rtc_valid_tm(&alarm->time);

    if (ret == 0) {
        ret = rtc_tm_to_time(&alarm->time, &time);

        if (ret == 0) {
            vmm_writel(time, ldata->base + RTC_MR);
            pl031_alarm_irq_enable(rd, alarm->enabled);
        }
    }

    return ret;
}

static struct rtc_class_ops pl031_arm_ops = {
    .read_time        = pl031_read_time,
    .set_time         = pl031_set_time,
    .read_alarm       = pl031_read_alarm,
    .set_alarm        = pl031_set_alarm,
    .alarm_irq_enable = pl031_alarm_irq_enable,
};

static struct rtc_class_ops pl031_stv1_ops = {
    .read_time        = pl031_read_time,
    .set_time         = pl031_set_time,
    .read_alarm       = pl031_read_alarm,
    .set_alarm        = pl031_set_alarm,
    .alarm_irq_enable = pl031_alarm_irq_enable,
};

static struct rtc_class_ops pl031_stv2_ops = {
    .read_time        = pl031_stv2_read_time,
    .set_time         = pl031_stv2_set_time,
    .read_alarm       = pl031_stv2_read_alarm,
    .set_alarm        = pl031_stv2_set_alarm,
    .alarm_irq_enable = pl031_alarm_irq_enable,
};

/**
 * @brief PL031 RTC 设备探测
 *
 * @details 实现要点：
 *          - 分配并清零 struct pl031_local，映射第 0 个寄存器区域；
 *          - 记录 AMBA 厂商号与版本号，解析第 0 个中断并注册中断处理；
 *          - 按 AMBA 外设 ID 选择操作集：0x00041031 为 ARM 变体、
 *            0x00180031 为 ST v1、0x00280031 为 ST v2，其他值视为不支持；
 *          - 调用 rtc_device_register() 注册 RTC 设备并保存驱动数据；
 *          - 失败路径按逆序注销中断、解除映射并释放内存。
 *
 * @param[in] dev 匹配 "arm,pl031" 的设备
 *
 * @return VMM_OK 表示成功，否则为 VMM_ERR_NOMEM、VMM_ERR_NODEV、VMM_ERR_FAIL
 *         或映射/注册错误码
 */

static int pl031_driver_probe(vmm_device_t *dev)
{
    int                   rc;
    uint32_t              periphid;
    virtual_addr_t        reg_base;
    struct rtc_class_ops *ops = NULL;
    struct pl031_local   *ldata;

    ldata = vmm_zalloc(sizeof(struct pl031_local));

    if (!ldata) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &reg_base, 0, "PL031 RTC");

    if (rc) {
        goto free_ldata;
    }

    ldata->base        = (void *)reg_base;

    ldata->hw_designer = amba_manf(dev);
    ldata->hw_revision = amba_rev(dev);

    ldata->irq         = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!ldata->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(ldata->irq, dev->name, pl031_irq_handler, ldata))) {
        goto free_reg;
    }

    periphid = amba_periphid(dev);

    if ((periphid & 0x000fffff) == 0x00041031) {
        /* ARM variant */
        ops = &pl031_arm_ops;
    } else if ((periphid & 0x00ffffff) == 0x00180031) {
        /* ST Micro variant - stv1 */
        ops = &pl031_stv1_ops;
    } else if ((periphid & 0x00ffffff) == 0x00280031) {
        /* ST Micro variant - stv2 */
        ops = &pl031_stv2_ops;
    } else {
        rc = VMM_ERR_FAIL;
        goto free_irq;
    }

    ldata->rtc = rtc_device_register(dev, dev->name, ops, ldata);

    if (VMM_IS_ERR(ldata->rtc)) {
        rc = VMM_PTR_ERR(ldata->rtc);
        goto free_irq;
    }

    vmm_device_driver_set_data(dev, ldata);

    return VMM_OK;

free_irq:
    vmm_host_irq_unregister(ldata->irq, ldata);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)ldata->base, 0);
free_ldata:
    vmm_free(ldata);
free_nothing:
    return rc;
}

/**
 * @brief PL031 RTC 设备移除
 *
 * @details 注销 RTC 设备、注销中断、解除寄存器映射并释放私有结构，
 *          最后清空设备驱动数据；驱动数据为空时不做任何操作。
 *
 * @param[in] dev 待移除的设备
 *
 * @return 始终返回 VMM_OK
 */

static int pl031_driver_remove(vmm_device_t *dev)
{
    struct pl031_local *ldata = vmm_device_driver_get_data(dev);

    if (ldata) {
        rtc_device_unregister(ldata->rtc);
        vmm_host_irq_unregister(ldata->irq, ldata);
        vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)ldata->base, 0);
        vmm_free(ldata);
        dev->private = NULL;
    }

    return VMM_OK;
}

static struct vmm_device_tree_nodeid pl031_devid_table[] = {
    {.compatible = "arm,pl031"},
    {/* end of list */},
};

static vmm_driver_t pl031_driver = {
    .name        = "pl031_rtc",
    .match_table = pl031_devid_table,
    .probe       = pl031_driver_probe,
    .remove      = pl031_driver_remove,
};

/**
 * @brief PL031 RTC 驱动模块初始化
 *
 * @details 向设备驱动框架注册 pl031_driver。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init pl031_driver_init(void)
{
    return vmm_device_driver_register_driver(&pl031_driver);
}

/**
 * @brief PL031 RTC 驱动模块卸载
 *
 * @details 从设备驱动框架注销 pl031_driver，触发已绑定设备的 remove。
 */

static void __exit pl031_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&pl031_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
