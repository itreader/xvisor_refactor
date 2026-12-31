/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file rtc-goldfish.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Real Time Clock interface for Goldfish RTC device
 *
 * The source has been largely adapted from Linux 5.x or higher:
 * drivers/rtc/rtc-goldfish.c
 *
 * Copyright (C) 2007 Google, Inc.
 * Copyright (C) 2017 Imagination Technologies Ltd.
 *
 * The original code is licensed under the GPL.
 */

#include <drv/rtc.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>

#define MODULE_DESC           "Goldfish RTC Driver"
#define MODULE_AUTHOR         "Anup Patel"
#define MODULE_LICENSE        "GPL"
#define MODULE_IPRIORITY      (RTC_DEVICE_CLASS_IPRIORITY + 1)
#define MODULE_INIT           goldfish_rtc_driver_init
#define MODULE_EXIT           goldfish_rtc_driver_exit

#define TIMER_TIME_LOW        0x00 /* get low bits of current time  */
/*   and update TIMER_TIME_HIGH  */
#define TIMER_TIME_HIGH       0x04 /* get high bits of time at last */
/*   TIMER_TIME_LOW read         */
#define TIMER_ALARM_LOW       0x08 /* set low bits of alarm and     */
/*   activate it                 */
#define TIMER_ALARM_HIGH      0x0c /* set high bits of next alarm   */
#define TIMER_IRQ_ENABLED     0x10
#define TIMER_CLEAR_ALARM     0x14
#define TIMER_ALARM_STATUS    0x18
#define TIMER_CLEAR_INTERRUPT 0x1c

struct goldfish_rtc {
    void              *base;
    uint32_t           irq;
    struct rtc_device *rtc;
};

/**
 * @brief 读取 Goldfish RTC 的闹钟设置
 *
 * @details 先读 TIMER_ALARM_LOW（硬件同时锁存高 32 位）再读 TIMER_ALARM_HIGH，
 *          拼成 64 位纳秒值并换算为秒，再拆解为日历时间；
 *          最后按 TIMER_ALARM_STATUS 填写 enabled 标志。结构体先整体清零。
 *
 * @param[in] dev RTC 设备，private 指向 struct goldfish_rtc
 * @param[out] alrm 输出的闹钟信息（时间与使能状态）
 *
 * @return 始终返回 0
 */

static int goldfish_rtc_read_alarm(struct rtc_device *dev, struct rtc_wkalrm *alrm)
{
    uint64_t             rtc_alarm;
    uint64_t             rtc_alarm_low;
    uint64_t             rtc_alarm_high;
    void                *base;
    struct goldfish_rtc *rtcdrv;

    rtcdrv         = dev->private;
    base           = rtcdrv->base;

    rtc_alarm_low  = vmm_readl(base + TIMER_ALARM_LOW);
    rtc_alarm_high = vmm_readl(base + TIMER_ALARM_HIGH);
    rtc_alarm      = (rtc_alarm_high << 32) | rtc_alarm_low;

    rtc_alarm      = udiv64(rtc_alarm, NSEC_PER_SEC);
    memset(alrm, 0, sizeof(struct rtc_wkalrm));

    rtc_time64_to_tm(rtc_alarm, &alrm->time);

    if (vmm_readl(base + TIMER_ALARM_STATUS)) {
        alrm->enabled = 1;
    } else {
        alrm->enabled = 0;
    }

    return 0;
}

/**
 * @brief 设置或取消 Goldfish RTC 闹钟
 *
 * @details 实现要点：
 *          - enabled 非 0 时把日历时间换算为纳秒，先写 TIMER_ALARM_HIGH
 *            再写 TIMER_ALARM_LOW（写低位寄存器即激活闹钟）；
 *          - enabled 为 0 时表示取消闹钟，仅当 ALARM_STATUS 显示闹钟处于
 *            激活状态时才向 TIMER_CLEAR_ALARM 写 1。
 *
 * @param[in] dev RTC 设备，private 指向 struct goldfish_rtc
 * @param[in] alrm 待设置的闹钟信息
 *
 * @return 始终返回 0
 */

static int goldfish_rtc_set_alarm(struct rtc_device *dev, struct rtc_wkalrm *alrm)
{
    struct goldfish_rtc *rtcdrv;
    uint64_t             rtc_alarm64;
    uint64_t             rtc_status_reg;
    void                *base;

    rtcdrv = dev->private;
    base   = rtcdrv->base;

    if (alrm->enabled) {
        rtc_alarm64 = rtc_tm_to_time64(&alrm->time) * NSEC_PER_SEC;
        vmm_writel((rtc_alarm64 >> 32), base + TIMER_ALARM_HIGH);
        vmm_writel(rtc_alarm64, base + TIMER_ALARM_LOW);
    } else {
        /*
         * if this function was called with enabled=0
         * then it could mean that the application is
         * trying to cancel an ongoing alarm
         */
        rtc_status_reg = vmm_readl(base + TIMER_ALARM_STATUS);

        if (rtc_status_reg) {
            vmm_writel(1, base + TIMER_CLEAR_ALARM);
        }
    }

    return 0;
}

/**
 * @brief 使能或禁止 Goldfish RTC 闹钟中断
 *
 * @details 向 TIMER_IRQ_ENABLED 写入 1（使能）或 0（禁止）。
 *
 * @param[in] dev RTC 设备，private 指向 struct goldfish_rtc
 * @param[in] enabled 非 0 表示使能闹钟中断，0 表示禁止
 *
 * @return 始终返回 0
 */

static int goldfish_rtc_alarm_irq_enable(struct rtc_device *dev, uint32_t enabled)
{
    void                *base;
    struct goldfish_rtc *rtcdrv;

    rtcdrv = dev->private;
    base   = rtcdrv->base;

    if (enabled) {
        vmm_writel(1, base + TIMER_IRQ_ENABLED);
    } else {
        vmm_writel(0, base + TIMER_IRQ_ENABLED);
    }

    return 0;
}

/**
 * @brief Goldfish RTC 闹钟中断处理
 *
 * @details 向 TIMER_CLEAR_INTERRUPT 写 1 清除中断，然后调用 rtc_update_irq()
 *          以上报 1 个事件，事件类型为 RTC_IRQF | RTC_AF（闹钟中断）。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev_id 注册时传入的 struct goldfish_rtc 指针
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t goldfish_rtc_interrupt(int irq, void *dev_id)
{
    struct goldfish_rtc *rtcdrv = dev_id;
    void                *base   = rtcdrv->base;

    vmm_writel(1, base + TIMER_CLEAR_INTERRUPT);

    rtc_update_irq(rtcdrv->rtc, 1, RTC_IRQF | RTC_AF);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 读取 Goldfish RTC 当前时间
 *
 * @details 先读 TIMER_TIME_LOW（硬件同时锁存高 32 位）再读 TIMER_TIME_HIGH，
 *          拼成 64 位纳秒值后除以 NSEC_PER_SEC 得到秒数，再拆解为日历时间。
 *
 * @param[in] dev RTC 设备，private 指向 struct goldfish_rtc
 * @param[out] tm 输出的当前日历时间
 *
 * @return 始终返回 0
 */

static int goldfish_rtc_read_time(struct rtc_device *dev, struct rtc_time *tm)
{
    struct goldfish_rtc *rtcdrv;
    void                *base;
    uint64_t             time_high;
    uint64_t             time_low;
    uint64_t             time;

    rtcdrv    = dev->private;
    base      = rtcdrv->base;

    time_low  = vmm_readl(base + TIMER_TIME_LOW);
    time_high = vmm_readl(base + TIMER_TIME_HIGH);
    time      = (time_high << 32) | time_low;

    time      = udiv64(time, NSEC_PER_SEC);

    rtc_time64_to_tm(time, tm);

    return 0;
}

/**
 * @brief 设置 Goldfish RTC 当前时间
 *
 * @details 把日历时间换算为秒并乘以 NSEC_PER_SEC 得到纳秒值，
 *          先写 TIMER_TIME_HIGH 再写 TIMER_TIME_LOW（写低位即生效）。
 *
 * @param[in] dev RTC 设备，private 指向 struct goldfish_rtc
 * @param[in] tm 待设置的日历时间
 *
 * @return 始终返回 0
 */

static int goldfish_rtc_set_time(struct rtc_device *dev, struct rtc_time *tm)
{
    struct goldfish_rtc *rtcdrv;
    void                *base;
    uint64_t             now64;

    rtcdrv = dev->private;
    base   = rtcdrv->base;

    now64  = rtc_tm_to_time64(tm) * NSEC_PER_SEC;
    vmm_writel((now64 >> 32), base + TIMER_TIME_HIGH);
    vmm_writel(now64, base + TIMER_TIME_LOW);

    return 0;
}

static const struct rtc_class_ops goldfish_rtc_ops = {
    .read_time        = goldfish_rtc_read_time,
    .set_time         = goldfish_rtc_set_time,
    .read_alarm       = goldfish_rtc_read_alarm,
    .set_alarm        = goldfish_rtc_set_alarm,
    .alarm_irq_enable = goldfish_rtc_alarm_irq_enable};

/**
 * @brief Goldfish RTC 设备探测
 *
 * @details 实现要点：
 *          - 分配并清零设备私有结构；
 *          - 映射第 0 个寄存器区域，解析第 0 个中断映射；
 *          - 注册中断处理；
 *          - 通过 rtc_device_register() 注册 RTC 设备，并把私有结构保存为
 *            设备驱动数据供 remove 使用；
 *          - 任一步失败按逆序注销中断、解除映射并释放内存。
 *
 * @param[in] dev 匹配到的设备（compatible 为 "google,goldfish-rtc"）
 *
 * @return VMM_OK 表示成功，否则为 VMM_ERR_NOMEM、VMM_ERR_NODEV 或注册错误码
 */

static int goldfish_rtc_probe(vmm_device_t *dev)
{
    int                  rc;
    virtual_addr_t       reg_base;
    struct goldfish_rtc *rtcdrv;

    rtcdrv = vmm_zalloc(sizeof(struct goldfish_rtc));

    if (!rtcdrv) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &reg_base, 0, "Goldfish RTC");

    if (rc) {
        goto free_data;
    }

    rtcdrv->base = (void *)reg_base;

    rtcdrv->irq  = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!rtcdrv->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(rtcdrv->irq, dev->name, goldfish_rtc_interrupt, rtcdrv))) {
        goto free_reg;
    }

    rtcdrv->rtc = rtc_device_register(dev, dev->name, &goldfish_rtc_ops, rtcdrv);

    if (VMM_IS_ERR(rtcdrv->rtc)) {
        rc = VMM_PTR_ERR(rtcdrv->rtc);
        goto free_irq;
    }

    vmm_device_driver_set_data(dev, rtcdrv);

    return VMM_OK;

free_irq:
    vmm_host_irq_unregister(rtcdrv->irq, rtcdrv);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)rtcdrv->base, 0);
free_data:
    vmm_free(rtcdrv);
free_nothing:
    return rc;
}

/**
 * @brief Goldfish RTC 设备移除
 *
 * @details 注销 RTC 设备、注销中断处理、解除寄存器映射并释放私有结构，
 *          最后把设备驱动数据清空。
 *
 * @param[in] dev 待移除的设备
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示驱动数据为空（未成功探测）
 */

static int goldfish_rtc_remove(vmm_device_t *dev)
{
    struct goldfish_rtc *rtcdrv = vmm_device_driver_get_data(dev);

    if (!rtcdrv) {
        return VMM_ERR_INVALID;
    }

    rtc_device_unregister(rtcdrv->rtc);
    vmm_host_irq_unregister(rtcdrv->irq, rtcdrv);
    vmm_device_tree_regunmap_release(dev->of_node, (virtual_addr_t)rtcdrv->base, 0);
    vmm_free(rtcdrv);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid goldfish_rtc_of_match[] = {
    {.compatible = "google,goldfish-rtc"},
    {/* end of list */},
};

static vmm_driver_t goldfish_rtc_driver = {
    .name        = "goldfish_rtc",
    .match_table = goldfish_rtc_of_match,
    .probe       = goldfish_rtc_probe,
    .remove      = goldfish_rtc_remove,
};

/**
 * @brief Goldfish RTC 驱动模块初始化
 *
 * @details 向设备驱动框架注册 goldfish_rtc_driver，匹配
 *          "google,goldfish-rtc" 设备树节点后触发 probe。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init goldfish_rtc_driver_init(void)
{
    return vmm_device_driver_register_driver(&goldfish_rtc_driver);
}

/**
 * @brief Goldfish RTC 驱动模块卸载
 *
 * @details 从设备驱动框架注销 goldfish_rtc_driver，触发已绑定设备的 remove。
 */

static void __exit goldfish_rtc_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&goldfish_rtc_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
