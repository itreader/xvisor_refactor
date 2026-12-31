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
 * @file rtc-dev.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Real-Time Clock Device framework source
 */

#include <drv/rtc.h>
#include <libs/list.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_stdio.h>
#include <vmm_wall_clock.h>

#define MODULE_NAME      rtc_core
#define MODULE_DESC      "RTC Device Framework"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY RTC_DEVICE_CLASS_IPRIORITY
#define MODULE_INIT      rtc_device_init
#define MODULE_EXIT      rtc_device_exit

/**
 * @brief 读取 RTC 当前时间
 *
 * @details 校验参数与操作集后调用底层 read_time 回调。
 *
 * @param[in] rdev RTC 设备
 * @param[out] tm 读出的日历时间
 *
 * @return 回调返回值，VMM_OK 表示成功；参数或回调缺失时返回 VMM_ERR_FAIL
 */

int rtc_device_get_time(struct rtc_device *rdev, struct rtc_time *tm)
{
    if (rdev && tm && rdev->ops && rdev->ops->read_time) {
        return rdev->ops->read_time(rdev, tm);
    }

    return VMM_ERR_FAIL;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_get_time);

/**
 * @brief 设置 RTC 当前时间
 *
 * @details 校验设备与操作集后调用底层 set_time 回调。
 *
 * @param[in] rdev RTC 设备
 * @param[in] tm 待设置的日历时间
 *
 * @return 回调返回值，VMM_OK 表示成功；设备或回调缺失时返回 VMM_ERR_FAIL
 */

int rtc_device_set_time(struct rtc_device *rdev, struct rtc_time *tm)
{
    if (rdev && rdev->ops && rdev->ops->set_time) {
        return rdev->ops->set_time(rdev, tm);
    }

    return VMM_ERR_FAIL;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_set_time);

/**
 * @brief 用 RTC 时间同步系统墙上时钟
 *
 * @details 实现要点：
 *          - 读取 RTC 时间并换算为 UTC 秒；
 *          - 保存当前时区，再用零偏移的 UTC 时区调用
 *            vmm_wall_clock_set_timeofday() 设置系统时间；
 *          - 最后恢复原来的时区设置。
 *
 * @param[in] rdev RTC 设备
 *
 * @return VMM_OK 表示成功，否则为读时间、取时区或设置时间的错误码
 */

int rtc_device_sync_wall_clock(struct rtc_device *rdev)
{
    int              rc;
    vmm_timezone_t   tz, utc_tz;
    vmm_time_value_t tv;
    struct rtc_time  tm;

    if (!rdev) {
        return VMM_ERR_FAIL;
    }

    if ((rc = rtc_device_get_time(rdev, &tm))) {
        return rc;
    }

    if ((rc = vmm_wall_clock_get_timezone(&tz))) {
        return rc;
    }

    utc_tz.tz_minutes_greenwich = 0;
    utc_tz.tz_dsttime           = 0;

    tv.tv_sec  = vmm_wall_clock_mktime(tm.tm_year + 1900, tm.tm_month + 1, tm.tm_month_of_day, tm.tm_hour, tm.tm_minute, tm.tm_second);
    tv.tv_nsec = 0;

    if ((rc = vmm_wall_clock_set_timeofday(&tv, &utc_tz))) {
        return rc;
    }

    if ((rc = vmm_wall_clock_set_timezone(&tz))) {
        return rc;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_sync_wall_clock);

/**
 * @brief 用系统墙上时钟同步 RTC 时间
 *
 * @details 取得系统时间与时区，把时间按“减去时区偏移”换算为 UTC 秒，
 *          拆解为日历时间后写入 RTC。
 *
 * @param[in] rdev RTC 设备
 *
 * @return VMM_OK 表示成功，否则为取时间或设置 RTC 的错误码
 */

int rtc_device_sync_device(struct rtc_device *rdev)
{
    int              rc;
    vmm_timezone_t   tz;
    vmm_time_value_t tv;
    struct rtc_time  tm;

    if (!rdev) {
        return VMM_ERR_FAIL;
    }

    if ((rc = vmm_wall_clock_get_timeofday(&tv, &tz))) {
        return rc;
    }

    tv.tv_sec -= tz.tz_minutes_greenwich * 60;
    rtc_time_to_tm((uint64_t)tv.tv_sec, &tm);

    if ((rc = rtc_device_set_time(rdev, &tm))) {
        return rc;
    }

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_sync_device);

/**
 * @brief 上报 RTC 中断事件
 *
 * @details 当前版本尚未实现（源码中的 TODO），本函数不产生任何效果，
 *          也不唤醒任何等待者；驱动调用它不会导致错误。
 *
 * @param[in] rtc RTC 设备（未使用）
 * @param[in] num 事件个数（未使用）
 * @param[in] events 事件类型位图（未使用）
 *
 * @note 属代码现状，本批仅登记不改：空实现导致闹钟中断不会通知到上层。
 */

void rtc_update_irq(struct rtc_device *rtc, uint64_t num, uint64_t events)
{
    /* TODO: To be added later */
}

VMM_ERR_XPORT_SYMBOL(rtc_update_irq);

static vmm_class_t rtc_class = {
    .name = RTC_DEVICE_CLASS_NAME,
};

/**
 * @brief 注册一个 RTC 设备
 *
 * @details 实现要点：
 *          - 要求 name、ops 非空，且 ops 至少提供 set_time 与 read_time；
 *          - 分配并清零 struct rtc_device，把名称复制到 rdev->name 与内嵌
 *            设备的 name（任一截断即返回 VMM_ERR_OVERFLOW）；
 *          - 初始化内嵌设备、设置类别为 rtc_class、把 rdev 保存为设备驱动数据，
 *            记录 ops 与驱动私有数据；
 *          - 调用 vmm_device_driver_register_device() 注册设备，失败时释放内存。
 *
 * @param[in] parent 父设备（当前实现未使用）
 * @param[in] name RTC 设备名
 * @param[in] ops RTC 操作集
 * @param[in] private 传给回调的驱动私有数据
 *
 * @return 成功返回 rtc_device 指针，失败返回错误指针（需用 VMM_IS_ERR 判断）
 */

struct rtc_device *rtc_device_register(vmm_device_t *parent, const char *name, const struct rtc_class_ops *ops, void *private)
{
    int                ret;
    struct rtc_device *rdev;

    if (!name || !ops || !ops->set_time || !ops->read_time) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    rdev = vmm_zalloc(sizeof(*rdev));

    if (!rdev) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    if (strlcpy(rdev->name, name, sizeof(rdev->name)) >= sizeof(rdev->name)) {
        vmm_free(rdev);
        return VMM_ERR_RR_PTR(VMM_ERR_OVERFLOW);
    }

    vmm_device_driver_initialize_device(&rdev->dev);

    if (strlcpy(rdev->dev.name, name, sizeof(rdev->dev.name)) >= sizeof(rdev->dev.name)) {
        vmm_free(rdev);
        return VMM_ERR_RR_PTR(VMM_ERR_OVERFLOW);
    }

    rdev->dev.class = &rtc_class;
    vmm_device_driver_set_data(&rdev->dev, rdev);
    rdev->ops     = ops;
    rdev->private = private;

    ret           = vmm_device_driver_register_device(&rdev->dev);

    if (ret) {
        vmm_free(rdev);
        return VMM_ERR_RR_PTR(ret);
    }

    return rdev;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_register);

/**
 * @brief 注销 RTC 设备
 *
 * @details 先从设备驱动框架注销内嵌设备，成功后再释放 rtc_device 结构。
 *
 * @param[in] rdev 待注销的 RTC 设备
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示 rdev 为空，
 *         其他为注销设备返回的错误码
 */

int rtc_device_unregister(struct rtc_device *rdev)
{
    int ret;

    if (!rdev) {
        return VMM_ERR_INVALID;
    }

    ret = vmm_device_driver_unregister_device(&rdev->dev);

    if (ret) {
        return ret;
    }

    vmm_free(rdev);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(rtc_device_unregister);

/**
 * @brief 按名称查找 RTC 设备
 *
 * @details 在 rtc_class 中按名称查找设备，并返回其驱动私有数据。
 *
 * @param[in] name RTC 设备名
 *
 * @return 找到返回 rtc_device 指针，否则返回 NULL
 */

struct rtc_device *rtc_device_find(const char *name)
{
    vmm_device_t *dev;

    dev = vmm_device_driver_class_find_device_by_name(&rtc_class, name);

    if (!dev) {
        return NULL;
    }

    return vmm_device_driver_get_data(dev);
}

VMM_ERR_XPORT_SYMBOL(rtc_device_find);

struct rtc_device_iterate_priv {
    void *data;
    int (*fn)(struct rtc_device *dev, void *data);
};

/**
 * @brief RTC 设备遍历的内部回调
 *
 * @details 从设备取出 rtc_device，再把调用者提供的回调与数据转发出去。
 *
 * @param[in] dev 设备框架传入的设备
 * @param[in] data struct rtc_device_iterate_priv 指针
 *
 * @return 调用者回调的返回值，非 0 时框架将停止遍历
 */

static int __rtc_device_iterate(vmm_device_t *dev, void *data)
{
    struct rtc_device_iterate_priv *p    = data;
    struct rtc_device              *rdev = vmm_device_driver_get_data(dev);

    return p->fn(rdev, p->data);
}

/**
 * @brief 遍历所有 RTC 设备
 *
 * @details 把回调与数据打包后交给类别设备遍历接口，遍历从 start 的下一个
 *          （start 为 NULL 时从头）开始。
 *
 * @param[in] start 起始设备，为 NULL 表示从第一个开始
 * @param[in] data 传给回调的私有数据
 * @param[in] fn 对每个设备调用的回调，返回非 0 时停止遍历
 *
 * @return 遍历接口的返回值；fn 为空时返回 VMM_ERR_INVALID
 */

int rtc_device_iterate(struct rtc_device *start, void *data, int (*fn)(struct rtc_device *rdev, void *data))
{
    vmm_device_t                  *st = (start) ? &start->dev : NULL;
    struct rtc_device_iterate_priv p;

    if (!fn) {
        return VMM_ERR_INVALID;
    }

    p.data = data;
    p.fn   = fn;

    return vmm_device_driver_class_device_iterate(&rtc_class, st, &p, __rtc_device_iterate);
}

VMM_ERR_XPORT_SYMBOL(rtc_device_iterate);

/**
 * @brief 统计已注册的 RTC 设备数量
 *
 * @return rtc_class 中的设备个数
 */

uint32_t rtc_device_count(void)
{
    return vmm_device_driver_class_device_count(&rtc_class);
}

VMM_ERR_XPORT_SYMBOL(rtc_device_count);

/**
 * @brief RTC 设备框架模块初始化
 *
 * @details 向设备驱动框架注册 rtc_class 设备类别。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init rtc_device_init(void)
{
    return vmm_device_driver_register_class(&rtc_class);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit rtc_device_exit(void)
{
    vmm_device_driver_unregister_class(&rtc_class);
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
