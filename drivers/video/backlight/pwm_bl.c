/**
 * @file drivers/video/backlight/pwm_bl.c
 * @brief 中文简要说明
 */
/*
 * linux/drivers/video/backlight/pwm_bl.c
 *
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * simple PWM based backlight control, board code has to setup
 * 1) pin configuration so PWM waveforms can output
 * 2) platform_data being correctly configured
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * @file pwm_bl.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @brief Blacklight on PWM controller driver
 */

#include <linux/backlight.h>
#include <linux/err.h>
#include <linux/frame_buffer.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pwm.h>
#include <linux/pwm_backlight.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>

#define MODULE_DESC      "PWM based Backlight Driver"
#define MODULE_AUTHOR    "Jimmy Durand Wesolowski"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 1
#define MODULE_INIT      pwm_backlight_driver_init
#define MODULE_EXIT      pwm_backlight_driver_exit

struct pwm_bl_data {
    struct pwm_device *pwm;
    struct device     *dev;
    uint32_t           period;
    uint32_t           lth_brightness;
    uint32_t          *levels;
    bool               enabled;
    struct regulator  *power_supply;
    struct gpio_desc  *enable_gpio;
    uint32_t           scale;
    int (*notify)(struct device *, int brightness);
    void (*notify_after)(struct device *, int brightness);
    int (*check_fb)(struct device *, struct frame_buffer_info *);
    void (*exit)(struct device *);
};

/**
 * @brief 给背光上电并使能 PWM 输出
 *
 * @details 已上电时直接返回。否则依次使能外部电源调节器（失败仅打印
 *          错误而不中止）、把可选的使能 GPIO 拉高、使能 PWM，最后置位
 *          @c enabled 标记。@p brightness 当前未被使用。
 *
 * @param[in,out] pb 背光私有数据
 * @param[in] brightness 目标亮度（本函数未使用）
 *
 * @return 无
 */

static void pwm_backlight_power_on(struct pwm_bl_data *pb, int brightness)
{
    int err;

    if (pb->enabled) {
        return;
    }

    err = regulator_enable(pb->power_supply);

    if (err < 0) {
        dev_err(pb->dev, "failed to enable power supply\n");
    }

    if (pb->enable_gpio) {
        gpiod_set_value(pb->enable_gpio, 1);
    }

    pwm_enable(pb->pwm);
    pb->enabled = true;
}

/**
 * @brief 关闭背光电源与 PWM 输出
 *
 * @details 未上电时直接返回。否则先把 PWM 占空比配置为 0 并关闭 PWM，
 *          再拉低可选的使能 GPIO、关闭外部电源调节器，最后清除
 *          @c enabled 标记。
 *
 * @param[in,out] pb 背光私有数据
 *
 * @return 无
 */

static void pwm_backlight_power_off(struct pwm_bl_data *pb)
{
    if (!pb->enabled) {
        return;
    }

    pwm_config(pb->pwm, 0, pb->period);
    pwm_disable(pb->pwm);

    if (pb->enable_gpio) {
        gpiod_set_value(pb->enable_gpio, 0);
    }

    regulator_disable(pb->power_supply);
    pb->enabled = false;
}

/**
 * @brief 把亮度档位换算成 PWM 占空比
 *
 * @details 若存在亮度档位表则取 @c levels[brightness]，否则直接以
 *          @p brightness 作为强度值；再按
 *          @c duty*(period-lth)/scale + lth 线性映射到周期内，其中
 *          @c lth 为最低有效占空比补偿，保证最暗档仍能驱动背光。
 *
 * @param[in] pb 背光私有数据，提供周期、档次表与缩放系数
 * @param[in] brightness 亮度档位，用作档次表下标
 *
 * @return 计算出的占空比（与周期同一时间单位）
 */

static int compute_duty_cycle(struct pwm_bl_data *pb, int brightness)
{
    uint32_t lth = pb->lth_brightness;
    int      duty_cycle;

    if (pb->levels) {
        duty_cycle = pb->levels[brightness];
    } else {
        duty_cycle = brightness;
    }

    return sdiv64(duty_cycle * (pb->period - lth), pb->scale) + lth;
}

/**
 * @brief 按背光设备当前状态刷新硬件
 *
 * @details 若电源或帧缓冲消隐状态不是 @c FB_BLANK_UNBLANK，或核心层
 *          标记了 @c BL_CORE_FBBLANK，则把亮度强制为 0。随后先调用可选
 *          的 @c notify 回调（其返回值可改写亮度），亮度大于 0 时计算
 *          占空比、配置 PWM 并使能背光，否则关闭背光；最后调用可选的
 *          @c notify_after 回调通知最终亮度。
 *
 * @param[in,out] bl 背光设备，其 @c props 为输入
 *
 * @return 恒为 0
 */

static int pwm_backlight_update_status(struct backlight_device *bl)
{
    struct pwm_bl_data *pb         = bl_get_data(bl);
    int                 brightness = bl->props.brightness;
    int                 duty_cycle;

    if (bl->props.power != FB_BLANK_UNBLANK || bl->props.fb_blank != FB_BLANK_UNBLANK || bl->props.state & BL_CORE_FBBLANK) {
        brightness = 0;
    }

    if (pb->notify) {
        brightness = pb->notify(pb->dev, brightness);
    }

    if (brightness > 0) {
        duty_cycle = compute_duty_cycle(pb, brightness);
        pwm_config(pb->pwm, duty_cycle, pb->period);
        pwm_backlight_power_on(pb, brightness);
    } else {
        pwm_backlight_power_off(pb);
    }

    if (pb->notify_after) {
        pb->notify_after(pb->dev, brightness);
    }

    return 0;
}

/**
 * @brief 读取背光设备记录的当前亮度
 *
 * @details 直接返回核心层缓存的亮度值，不访问硬件。
 *
 * @param[in] bl 背光设备
 *
 * @return @c bl->props.brightness 的值
 */

static int pwm_backlight_get_brightness(struct backlight_device *bl)
{
    return bl->props.brightness;
}

/**
 * @brief 判断指定帧缓冲是否由本背光服务
 *
 * @details 驱动未提供 @c check_fb 回调时对任意帧缓冲都返回真；否则把
 *          判断委托给平台数据中的回调，由其根据 @p info 决定。
 *
 * @param[in] bl 背光设备
 * @param[in] info 待判断的帧缓冲信息
 *
 * @return 非 0 表示该帧缓冲由本背光控制，0 表示无关
 */

static int pwm_backlight_check_fb(struct backlight_device *bl, struct frame_buffer_info *info)
{
    struct pwm_bl_data *pb = bl_get_data(bl);

    return !pb->check_fb || pb->check_fb(pb->dev, info);
}

static const struct backlight_ops pwm_backlight_ops = {
    .update_status  = pwm_backlight_update_status,
    .get_brightness = pwm_backlight_get_brightness,
    .check_fb       = pwm_backlight_check_fb,
};

/**
 * @brief 从设备树解析背光平台数据
 *
 * @details 设备节点为空返回 -ENODEV。清零 @p data 后读取
 *          @c brightness-levels 属性，用其字节长度除以 4 得到档位个数写入
 *          @c max_brightness；档位个数大于 0 时分配数组并读入各档位值，
 *          再读 @c default-brightness-level 作为默认亮度，最后把
 *          @c max_brightness 减一（因为档位索引从 0 开始）。缺少属性或
 *          读取失败时返回相应的负错误码。
 *
 * @param[in] dev 提供设备树节点的设备
 * @param[out] data 解析结果，@c levels 由 devm 机制托管
 *
 * @return 0 表示成功，负值为错误码（-ENODEV/-EINVAL/-ENOMEM 等）
 */

static int pwm_backlight_parse_dt(struct device *dev, struct platform_pwm_backlight_data *data)
{
    struct device_node *node = dev->of_node;
    struct property    *prop;
    int                 length;
    uint32_t            value;
    int                 ret;

    if (!node) {
        return -ENODEV;
    }

    memset(data, 0, sizeof(*data));

    /* determine the number of brightness levels */
    prop = of_find_property(node, "brightness-levels", &length);

    if (!prop) {
        return -EINVAL;
    }

    data->max_brightness = length / sizeof(uint32_t);

    /* read brightness levels from DT property */
    if (data->max_brightness > 0) {
        size_t size  = sizeof(*data->levels) * data->max_brightness;

        data->levels = devm_kzalloc(dev, size, GFP_KERNEL);

        if (!data->levels) {
            return -ENOMEM;
        }

        ret = of_property_read_u32_array(node, "brightness-levels", data->levels, data->max_brightness);

        if (ret < 0) {
            return ret;
        }

        ret = of_property_read_u32(node, "default-brightness-level", &value);

        if (ret < 0) {
            return ret;
        }

        data->dft_brightness = value;
        data->max_brightness--;
    }

    return 0;
}

static struct vmm_device_tree_nodeid pwm_backlight_of_match[] = {{.compatible = "pwm-backlight"}, {}};

/**
 * @brief 探测并注册 PWM 背光设备
 *
 * @details 先解析设备树得到平台数据并执行可选的 @c init 回调，然后分配
 *          私有数据、按档位表求出缩放系数（无档位表时取最大亮度）并复制
 *          各回调。接着申请 PWM 设备，失败时回退到传统的 @c pwm_request；
 *          再确定 PWM 周期（优先用 PWM 设备自身周期，缺省时用平台数据并
 *          写入硬件），并按 @c lth_brightness 计算最低占空比补偿。最后
 *          以 @c BACKLIGHT_RAW 类型注册背光设备、校正并应用默认亮度，
 *          并把背光设备指针保存到设备私有数据。
 *
 * @param[in] dev 匹配到的平台设备
 *
 * @return 0 表示成功，负值为解析、内存、PWM 申请或注册失败的错误码
 */

static int pwm_backlight_probe(vmm_device_t *dev)
{
    struct platform_pwm_backlight_data  defdata;
    struct platform_pwm_backlight_data *data = &defdata;
    struct backlight_properties         props;
    struct backlight_device            *bl;
    struct pwm_bl_data                 *pb;
    int                                 ret;

    ret = pwm_backlight_parse_dt(dev, data);

    if (ret < 0) {
        dev_err(dev, "failed to find platform data\n");
        return ret;
    }

    if (data->init) {
        ret = data->init(dev);

        if (ret < 0) {
            return ret;
        }
    }

    pb = devm_kzalloc(dev, sizeof(*pb), GFP_KERNEL);

    if (!pb) {
        ret = -ENOMEM;
        goto err_alloc;
    }

    if (data->levels) {
        uint32_t i;

        for (i = 0; i <= data->max_brightness; i++) {
            if (data->levels[i] > pb->scale) {
                pb->scale = data->levels[i];
            }
        }

        pb->levels = data->levels;
    } else {
        pb->scale = data->max_brightness;
    }

    pb->notify       = data->notify;
    pb->notify_after = data->notify_after;
    pb->check_fb     = data->check_fb;
    pb->exit         = data->exit;
    pb->dev          = dev;
    pb->enabled      = false;

    pb->pwm          = devm_pwm_get(dev, NULL);

    if (IS_ERR(pb->pwm)) {
        dev_err(dev, "unable to request PWM, trying legacy API\n");

        pb->pwm = pwm_request(data->pwm_id, "pwm-backlight");

        if (IS_ERR(pb->pwm)) {
            dev_err(dev, "unable to request legacy PWM\n");
            ret = PTR_ERR(pb->pwm);
            goto err_alloc;
        }
    }

    dev_dbg(dev, "got pwm for backlight\n");

    /*
     * The DT case will set the pwm_period_ns field to 0 and store the
     * period, parsed from the DT, in the PWM device. For the non-DT case,
     * set the period from platform data if it has not already been set
     * via the PWM lookup table.
     */
    pb->period = pwm_get_period(pb->pwm);

    if (!pb->period && (data->pwm_period_ns > 0)) {
        pb->period = data->pwm_period_ns;
        pwm_set_period(pb->pwm, data->pwm_period_ns);
    }

    pb->lth_brightness = data->lth_brightness * sdiv32(pb->period, pb->scale);

    memset(&props, 0, sizeof(struct backlight_properties));
    props.type           = BACKLIGHT_RAW;
    props.max_brightness = data->max_brightness;
    bl                   = backlight_device_register(dev_name(dev), dev, pb, &pwm_backlight_ops, &props);

    if (IS_ERR(bl)) {
        dev_err(dev, "failed to register backlight\n");
        ret = PTR_ERR(bl);
        goto err_alloc;
    }

    if (data->dft_brightness > data->max_brightness) {
        dev_warn(dev, "invalid default brightness level: %u, using %u\n", data->dft_brightness, data->max_brightness);
        data->dft_brightness = data->max_brightness;
    }

    bl->props.brightness = data->dft_brightness;
    backlight_update_status(bl);

    vmm_device_driver_set_data(dev, bl);

    return 0;

err_alloc:

    if (data->exit) {
        data->exit(dev);
    }

    return ret;
}

/**
 * @brief 卸载 PWM 背光设备
 *
 * @details 取出背光设备并注销，随后关闭背光电源与 PWM，最后执行可选的
 *          @c exit 回调清理平台资源。
 *
 * @param[in] dev 待移除的平台设备
 *
 * @return 恒为 0
 */

static int pwm_backlight_remove(vmm_device_t *dev)
{
    struct backlight_device *bl = vmm_device_driver_get_data(dev);
    struct pwm_bl_data      *pb = bl_get_data(bl);

    backlight_device_unregister(bl);
    pwm_backlight_power_off(pb);

    if (pb->exit) {
        pb->exit(dev);
    }

    return 0;
}

#if 0
/**
 * @brief 关机时关闭背光
 *
 * @details 取出背光私有数据并关闭 PWM 与电源。该函数整体处于
 *          @c \#if 0 中，当前驱动未注册 shutdown 回调。
 *
 * @param[in] dev 平台设备
 *
 * @return 无
 */

static void pwm_backlight_shutdown(vmm_device_t *dev)
{
    struct backlight_device *bl = vmm_device_driver_get_data(dev);
    struct pwm_bl_data *pb = bl_get_data(bl);

    pwm_backlight_power_off(pb);
}
#endif /* 0 */

#ifdef CONFIG_PM_SLEEP
/**
 * @brief 系统休眠时关闭背光
 *
 * @details 先以亮度 0 调用可选的 @c notify 通知平台，再关闭 PWM 与电源，
 *          最后以亮度 0 调用 @c notify_after。仅在定义
 *          @c CONFIG_PM_SLEEP 时编入，但当前 @c pm 操作集未被注册。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒为 0
 */

static int pwm_backlight_suspend(vmm_device_t *dev)
{
    struct backlight_device *bl = vmm_device_driver_get_data(dev);
    struct pwm_bl_data      *pb = bl_get_data(bl);

    if (pb->notify) {
        pb->notify(pb->dev, 0);
    }

    pwm_backlight_power_off(pb);

    if (pb->notify_after) {
        pb->notify_after(pb->dev, 0);
    }

    return 0;
}

/**
 * @brief 系统唤醒时恢复背光状态
 *
 * @details 调用 @c backlight_update_status 按缓存的亮度重新配置硬件。
 *          仅在定义 @c CONFIG_PM_SLEEP 时编入，但当前 @c pm 操作集未被
 *          注册。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒为 0
 */

static int pwm_backlight_resume(struct device *dev)
{
    struct backlight_device *bl = vmm_device_driver_get_data(dev);

    backlight_update_status(bl);

    return 0;
}
#endif

#ifdef CONFIG_PM_SLEEP
static const struct dev_pm_ops pwm_backlight_pm_ops = {
    .suspend  = pwm_backlight_suspend,
    .resume   = pwm_backlight_resume,
    .poweroff = pwm_backlight_suspend,
    .restore  = pwm_backlight_resume,
};
#endif

static vmm_driver_t pwm_backlight_driver = {
    .name = "pwm-backlight",
#if 0
    .pm     = &pwm_backlight_pm_ops,
#endif /* 0 */
    .match_table = pwm_backlight_of_match,
    .probe       = pwm_backlight_probe,
    .remove      = pwm_backlight_remove,
#if 0
    .shutdown   = pwm_backlight_shutdown,
#endif /* 0 */
};

/**
 * @brief 模块初始化入口
 *
 * @details 向设备驱动框架注册 @c pwm_backlight_driver，由框架按兼容
 *          字符串 "pwm-backlight" 匹配设备后调用 probe。
 *
 * @return 驱动注册结果，0 表示成功
 */

static int __init pwm_backlight_driver_init(void)
{
    return vmm_device_driver_register_driver(&pwm_backlight_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit pwm_backlight_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&pwm_backlight_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
