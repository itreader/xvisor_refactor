/**
 * @file drivers/i2c/i2c-core.c
 * @brief 中文简要说明
 */
/* i2c-core.c - a device driver for the iic-bus interface            *
 * ------------------------------------------------------------------------- *
 *
 *   Copyright (C) 1995-99 Simon G. Vogl
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWid
 * All rights reserved.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 *  MA 02110-1301 USA.
 * ------------------------------------------------------------------------- *
 *
 * With some changes from Kyösti Mälkki <kmalkki@cc.hut.fi>.
 * All SMBus-related things are written by Frodo Looijaard <frodol@dds.nl>
 * SMBus 2.0 support by Mark Studebaker <mdsxyz123@yahoo.com> and
 * Jean Delvare <jdelvare@suse.de>
 * Mux support by Rodolfo Giometti <giometti@enneenne.com> and
 * Michael Lawnick <michael.lawnick.ext@nsn.com>
 * OF support is copyright (c) 2008 Jochen Friedrich <jochen@scram.de>
 * (based on a previous patch from Jon Smirl <jonsmirl@gmail.com>) and
 * (c) 2013  Wolfram Sang <wsa@the-dreams.de>
 *
 * Modified by Jimmy Durand Wesolowski to be ported on Xvisor.
 *
 * @file i2c-core.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief Device driver for the iic-bus interface
 */

#include <asm/uaccess.h>
#include <linux/acpi.h>
#include <linux/clk/clk-conf.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/gpio.h>
#include <linux/hardirq.h>
#include <linux/i2c.h>
#include <linux/idr.h>
#include <linux/init.h>
#include <linux/irqflags.h>
#include <linux/jump_label.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/pm_runtime.h>
#include <linux/rwsem.h>
#include <linux/slab.h>

#include "i2c-core.h"

#define CREATE_TRACE_POINTS
#include <trace/events/i2c.h>

/* core_lock protects i2c_adapter_idr, and guarantees
   that device detection, deletion of detected devices, and attach_adapter
   calls are serialized */
static DEFINE_MUTEX(core_lock);
static DEFINE_IDR(i2c_adapter_idr);

static struct device_type i2c_client_type;
static int                i2c_detect(struct i2c_adapter *adapter, struct i2c_driver *driver);

/**
 * @brief 在设备 ID 表中查找与客户端名称匹配的条目
 *
 * @details 从 id 开始逐项比较 id->name 与 client->name，遇到空名称
 *          （name[0]==0）的哨兵项即停止。
 *
 * @param[in] id     以空名项结尾的设备 ID 表
 * @param[in] client I2C 客户端
 *
 * @return 匹配到的表项指针，未找到时返回 NULL
 */

static const struct i2c_device_id *i2c_match_id(const struct i2c_device_id *id, const struct i2c_client *client)
{
    while (id->name[0]) {
        if (strcmp(client->name, id->name) == 0) {
            return id;
        }

        id++;
    }

    return NULL;
}

/**
 * @brief 判断 I2C 设备与驱动是否匹配
 *
 * @details 实现要点：
 *          - 先确认 dev 确实是 I2C 客户端，否则返回 0；
 *          - 依次尝试设备树匹配与 ACPI 匹配；
 *          - 最后若驱动提供 id_table，则按客户端名称查表匹配。
 *
 * @param[in] dev 待匹配设备
 * @param[in] drv 待匹配驱动
 *
 * @return 1 表示匹配，0 表示不匹配
 */

static int i2c_device_match(struct device *dev, struct device_driver *drv)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;

    if (!client) {
        return 0;
    }

    /* Attempt an OF style match */
    if (of_driver_match_device(dev, drv)) {
        return 1;
    }

    /* Then ACPI style match */
    if (acpi_driver_match_device(dev, drv)) {
        return 1;
    }

    driver = to_i2c_driver(drv);

    /* match on an id table if there is one */
    if (driver->id_table) {
        return i2c_match_id(driver->id_table, client) != NULL;
    }

    return 0;
}

#if 0
/**
 * @brief 生成 I2C 设备的 uevent 环境变量
 *
 * @details 该函数位于 \#if 0 中，未参与编译。其原始逻辑为：先让 ACPI
 *          生成 modalias，若返回 -ENODEV 则退化为在环境中添加
 *          MODALIAS=i2c:<client->name>，供热插拔时自动加载驱动。
 *
 * @param[in] dev 设备
 * @param[in] env uevent 环境
 *
 * @return 0 表示成功，-ENOMEM 表示环境变量空间不足
 */
static int i2c_device_uevent(struct device *dev, struct kobj_uevent_env *env)
{
    struct i2c_client   *client = to_i2c_client(dev);
    int rc;

    rc = acpi_device_uevent_modalias(dev, env);

    if (rc != -ENODEV)
        return rc;

    if (add_uevent_var(env, "MODALIAS=%s%s",
                       I2C_MODULE_PREFIX, client->name))
        return -ENOMEM;

    dev_dbg(dev, "uevent\n");
    return 0;
}
#endif /* 0 */

/**
 * @brief 读取总线恢复用 SCL GPIO 的电平
 *
 * @param[in] adap I2C 适配器，需已设置 bus_recovery_info
 *
 * @return GPIO 当前电平
 */
static int get_scl_gpio_value(struct i2c_adapter *adap)
{
    return gpio_get_value(adap->bus_recovery_info->scl_gpio);
}

/**
 * @brief 设置总线恢复用 SCL GPIO 的电平
 *
 * @param[in] adap I2C 适配器，需已设置 bus_recovery_info
 * @param[in] val  目标电平（0 或 1）
 */

static void set_scl_gpio_value(struct i2c_adapter *adap, int val)
{
    gpio_set_value(adap->bus_recovery_info->scl_gpio, val);
}

/**
 * @brief 读取总线恢复用 SDA GPIO 的电平
 *
 * @param[in] adap I2C 适配器，需已设置 bus_recovery_info
 *
 * @return GPIO 当前电平
 */

static int get_sda_gpio_value(struct i2c_adapter *adap)
{
    return gpio_get_value(adap->bus_recovery_info->sda_gpio);
}

/**
 * @brief 为 GPIO 总线恢复申请 SCL/SDA 引脚
 *
 * @details 实现要点：
 *          - 以开漏输出且初始高电平申请 SCL，失败则直接返回错误；
 *          - 若配置了 get_sda，则以输入方式申请 SDA；申请失败时仅告警，
 *            并把 bri->get_sda 置为 NULL，改为不轮询 SDA 的恢复流程。
 *
 * @param[in] adap I2C 适配器
 *
 * @return 0 表示成功（SDA 失败也视为成功），否则为 SCL 申请错误码
 */

static int i2c_get_gpios_for_recovery(struct i2c_adapter *adap)
{
    struct i2c_bus_recovery_info *bri = adap->bus_recovery_info;
    struct device                *dev = &adap->dev;
    int                           ret = 0;

    ret                               = gpio_request_one(bri->scl_gpio, GPIOF_OPEN_DRAIN | GPIOF_OUT_INIT_HIGH, "i2c-scl");

    if (ret) {
        dev_warn(dev, "Can't get SCL gpio: %d\n", bri->scl_gpio);
        return ret;
    }

    if (bri->get_sda) {
        if (gpio_request_one(bri->sda_gpio, GPIOF_IN, "i2c-sda")) {
            /* work without SDA polling */
            dev_warn(dev, "Can't get SDA gpio: %d. Not using SDA polling\n", bri->sda_gpio);
            bri->get_sda = NULL;
        }
    }

    return ret;
}

/**
 * @brief 释放总线恢复占用的 GPIO
 *
 * @details 若 bri->get_sda 非空则释放 SDA，随后释放 SCL。
 *
 * @param[in] adap I2C 适配器
 */

static void i2c_put_gpios_for_recovery(struct i2c_adapter *adap)
{
    struct i2c_bus_recovery_info *bri = adap->bus_recovery_info;

    if (bri->get_sda) {
        gpio_free(bri->sda_gpio);
    }

    gpio_free(bri->scl_gpio);
}

/*
 * We are generating clock pulses. ndelay() determines durating of clk pulses.
 * We will generate clock with rate 100 KHz and so duration of both clock levels
 * is: delay in ns = (10^6 / 100) / 2
 */
#define RECOVERY_NDELAY  5000
#define RECOVERY_CLK_CNT 9

/**
 * @brief 用时钟脉冲恢复被卡住的 I2C 总线
 *
 * @details 实现要点：
 *          - 若提供 prepare_recovery 回调则先调用；
 *          - 最多翻转 SCL 2*9 次：在 SCL 为高时先看 SDA 是否已为高，
 *            是则说明从机已释放总线并提前退出；再检查 SCL 是否被拉低，
 *            若是则报错并返回 -EBUSY；
 *          - 每次翻转后延时 RECOVERY_NDELAY（5us），等效约 100kHz；
 *          - 最后调用 unprepare_recovery。
 *
 * @param[in] adap I2C 适配器，需提供 get_scl/set_scl 回调
 *
 * @return 0 表示恢复成功，-EBUSY 表示 SCL 被卡在低电平
 */

static int i2c_generic_recovery(struct i2c_adapter *adap)
{
    struct i2c_bus_recovery_info *bri = adap->bus_recovery_info;
    int                           i = 0, val = 1, ret = 0;

    if (bri->prepare_recovery) {
        bri->prepare_recovery(bri);
    }

    /*
     * By this time SCL is high, as we need to give 9 falling-rising edges
     */
    while (i++ < RECOVERY_CLK_CNT * 2) {
        if (val) {
            /* Break if SDA is high */
            if (bri->get_sda && bri->get_sda(adap)) {
                break;
            }

            /* SCL shouldn't be low here */
            if (!bri->get_scl(adap)) {
                dev_err(&adap->dev, "SCL is stuck low, exit recovery\n");
                ret = -EBUSY;
                break;
            }
        }

        val = !val;
        bri->set_scl(adap, val);
        ndelay(RECOVERY_NDELAY);
    }

    if (bri->unprepare_recovery) {
        bri->unprepare_recovery(bri);
    }

    return ret;
}

/**
 * @brief 直接驱动 SCL 的通用总线恢复入口
 *
 * @details 先把 SCL 置高，再执行 i2c_generic_recovery() 产生时钟脉冲。
 *
 * @param[in] adap I2C 适配器
 *
 * @return 恢复结果，0 表示成功
 */

int i2c_generic_scl_recovery(struct i2c_adapter *adap)
{
    adap->bus_recovery_info->set_scl(adap, 1);
    return i2c_generic_recovery(adap);
}

/**
 * @brief 基于 GPIO 的通用总线恢复入口
 *
 * @details 先申请 SCL/SDA GPIO，失败直接返回；随后执行通用恢复流程，
 *          无论成功与否都释放 GPIO。
 *
 * @param[in] adap I2C 适配器
 *
 * @return 0 表示恢复成功，否则为 GPIO 申请错误或恢复错误码
 */

int i2c_generic_gpio_recovery(struct i2c_adapter *adap)
{
    int ret;

    ret = i2c_get_gpios_for_recovery(adap);

    if (ret) {
        return ret;
    }

    ret = i2c_generic_recovery(adap);
    i2c_put_gpios_for_recovery(adap);

    return ret;
}

/**
 * @brief 对指定适配器执行总线恢复
 *
 * @details 适配器未配置 bus_recovery_info 时返回 -EOPNOTSUPP，
 *          否则调用其中的 recover_bus 回调。
 *
 * @param[in] adap I2C 适配器
 *
 * @return 恢复结果；不支持恢复时为 -EOPNOTSUPP
 */

int i2c_recover_bus(struct i2c_adapter *adap)
{
    if (!adap->bus_recovery_info) {
        return -EOPNOTSUPP;
    }

    dev_dbg(&adap->dev, "Trying i2c bus recovery\n");
    return adap->bus_recovery_info->recover_bus(adap);
}

/**
 * @brief I2C 总线 probe 回调
 *
 * @details 实现要点：
 *          - 非 I2C 客户端直接返回 0；
 *          - 驱动必须同时提供 probe 与 id_table，否则返回 -ENODEV；
 *          - 先调用 of_clock_set_defaults() 处理设备树时钟，失败即返回；
 *          - 最后调用驱动 probe，并传入按名称匹配到的设备 ID。
 *          （设备唤醒与 ACPI PM 挂接逻辑位于 \#if 0 中未启用。）
 *
 * @param[in] dev 待探测设备
 *
 * @return 驱动 probe 的返回值，或前置检查错误码
 */

static int i2c_device_probe(struct device *dev)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;
    int                status;

    if (!client) {
        return 0;
    }

    driver = to_i2c_driver(dev->driver);

    if (!driver->probe || !driver->id_table) {
        return -ENODEV;
    }

#if 0

    if (!device_can_wakeup(&client->dev))
        device_init_wakeup(&client->dev,
                           client->flags & I2C_CLIENT_WAKE);

#endif /* 0 */
    dev_dbg(dev, "probe\n");

    status = of_clock_set_defaults(dev->of_node, false);

    if (status < 0) {
        return status;
    }

#if 0
    acpi_dev_pm_attach(&client->dev, true);
#endif /* 0 */
    status = driver->probe(client, i2c_match_id(driver->id_table, client));
#if 0

    if (status)
        acpi_dev_pm_detach(&client->dev, true);

#endif /* 0 */

    return status;
}

/**
 * @brief I2C 总线 remove 回调
 *
 * @details 非客户端或设备未绑定驱动时直接返回 0；否则调用驱动的
 *          remove 回调（若提供）。ACPI PM 解绑逻辑位于 \#if 0 中。
 *
 * @param[in] dev 设备
 *
 * @return 驱动 remove 的返回值，未执行时为 0
 */

static int i2c_device_remove(vmm_device_t *dev)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;
    int                status = 0;

    if (!client || !dev->driver) {
        return 0;
    }

    driver = to_i2c_driver(dev->driver);

    if (driver->remove) {
        dev_dbg(dev, "remove\n");
        status = driver->remove(client);
    }

#if 0
    acpi_dev_pm_detach(&client->dev, true);
#endif /* 0 */
    return status;
}

/**
 * @brief I2C 总线 shutdown 回调
 *
 * @details 非客户端或未绑定驱动时直接返回；否则在驱动提供 shutdown
 *          时调用它。
 *
 * @param[in] dev 设备
 */

static void i2c_device_shutdown(struct device *dev)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;

    if (!client || !dev->driver) {
        return;
    }

    driver = to_i2c_driver(dev->driver);

    if (driver->shutdown) {
        driver->shutdown(client);
    }
}

#ifdef CONFIG_PM_SLEEP
/**
 * @brief 调用驱动旧式 suspend 回调
 *
 * @details 非客户端、未绑定驱动或驱动未实现 suspend 时返回 0，
 *          否则把 mesg 原样传给驱动 suspend。
 *
 * @param[in] dev  设备
 * @param[in] mesg 电源管理消息
 *
 * @return 驱动返回值，未执行时为 0
 */

static int i2c_legacy_suspend(struct device *dev, pm_message_t mesg)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;

    if (!client || !dev->driver) {
        return 0;
    }

    driver = to_i2c_driver(dev->driver);

    if (!driver->suspend) {
        return 0;
    }

    return driver->suspend(client, mesg);
}

/**
 * @brief 调用驱动旧式 resume 回调
 *
 * @details 非客户端、未绑定驱动或驱动未实现 resume 时返回 0，
 *          否则调用驱动 resume。
 *
 * @param[in] dev 设备
 *
 * @return 驱动返回值，未执行时为 0
 */

static int i2c_legacy_resume(struct device *dev)
{
    struct i2c_client *client = i2c_verify_client(dev);
    struct i2c_driver *driver;

    if (!client || !dev->driver) {
        return 0;
    }

    driver = to_i2c_driver(dev->driver);

    if (!driver->resume) {
        return 0;
    }

    return driver->resume(client);
}

/**
 * @brief 系统挂起时的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走通用 pm_generic_suspend()，
 *          否则回退到旧式 suspend（PMSG_SUSPEND）。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_suspend(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_suspend(dev);
    } else {
        return i2c_legacy_suspend(dev, PMSG_SUSPEND);
    }
}

/**
 * @brief 系统恢复时的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走通用 pm_generic_resume()，
 *          否则回退到旧式 resume。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_resume(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_resume(dev);
    } else {
        return i2c_legacy_resume(dev);
    }
}

/**
 * @brief 系统休眠（freeze）时的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走 pm_generic_freeze()，
 *          否则回退到旧式 suspend（PMSG_FREEZE）。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_freeze(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_freeze(dev);
    } else {
        return i2c_legacy_suspend(dev, PMSG_FREEZE);
    }
}

/**
 * @brief 系统解冻（thaw）时的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走 pm_generic_thaw()，
 *          否则回退到旧式 resume。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_thaw(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_thaw(dev);
    } else {
        return i2c_legacy_resume(dev);
    }
}

/**
 * @brief 系统关机（poweroff）阶段的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走 pm_generic_poweroff()，
 *          否则回退到旧式 suspend（PMSG_HIBERNATE）。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_poweroff(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_poweroff(dev);
    } else {
        return i2c_legacy_suspend(dev, PMSG_HIBERNATE);
    }
}

/**
 * @brief 从休眠镜像恢复（restore）时的电源管理回调
 *
 * @details 驱动实现了 dev_pm_ops 时走 pm_generic_restore()，
 *          否则回退到旧式 resume。
 *
 * @param[in] dev 设备
 *
 * @return 0 或驱动错误码
 */

static int i2c_device_pm_restore(struct device *dev)
{
    const struct dev_pm_ops *pm = dev->driver ? dev->driver->pm : NULL;

    if (pm) {
        return pm_generic_restore(dev);
    } else {
        return i2c_legacy_resume(dev);
    }
}
#else /* !CONFIG_PM_SLEEP */
#define i2c_device_pm_suspend  NULL
#define i2c_device_pm_resume   NULL
#define i2c_device_pm_freeze   NULL
#define i2c_device_pm_thaw     NULL
#define i2c_device_pm_poweroff NULL
#define i2c_device_pm_restore  NULL
#endif /* !CONFIG_PM_SLEEP */

/**
 * @brief 释放 I2C 客户端设备
 *
 * @details 设备引用计数归零时由驱动模型调用，释放 i2c_client 结构。
 *
 * @param[in] dev 设备，内嵌在 i2c_client 中
 */

static void i2c_client_dev_release(struct device *dev)
{
    kfree(to_i2c_client(dev));
}

#if 0
static ssize_t
/**
 * @brief 导出设备名称的 sysfs 属性读取函数
 *
 * @details 该函数位于 \#if 0 中，未参与编译。其原始逻辑为：按 dev->type
 *          判断是客户端还是适配器，把对应名称加换行写入 buf。
 *
 * @param[in]  dev  设备
 * @param[in]  attr 属性（未使用）
 * @param[out] buf  输出缓冲区
 *
 * @return 写入的字符数
 */
show_name(struct device *dev, struct device_attribute *attr, char *buf)
{
    return sprintf(buf, "%s\n", dev->type == &i2c_client_type ?
                   to_i2c_client(dev)->name : to_i2c_adapter(dev)->name);
}

static ssize_t
/**
 * @brief 导出设备 modalias 的 sysfs 属性读取函数
 *
 * @details 该函数位于 \#if 0 中，未参与编译。其原始逻辑为：先由 ACPI
 *          生成 modalias，若返回 -ENODEV 则输出 "i2c:<client->name>"。
 *
 * @param[in]  dev  设备
 * @param[in]  attr 属性（未使用）
 * @param[out] buf  输出缓冲区
 *
 * @return 写入的字符数
 */
show_modalias(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct i2c_client *client = to_i2c_client(dev);
    int len;

    len = acpi_device_modalias(dev, buf, PAGE_SIZE -1);

    if (len != -ENODEV)
        return len;

    return sprintf(buf, "%s%s\n", I2C_MODULE_PREFIX, client->name);
}

static DEVICE_ATTR(name, S_IRUGO, show_name, NULL);
static DEVICE_ATTR(modalias, S_IRUGO, show_modalias, NULL);

static struct attribute *i2c_dev_attrs[] = {
    &dev_attr_name.attr,
    /* modalias helps coldplug:  modprobe $(cat .../modalias) */
    &dev_attr_modalias.attr,
    NULL
};

static struct attribute_group i2c_dev_attr_group = {
    .attrs      = i2c_dev_attrs,
};

static const struct attribute_group *i2c_dev_attr_groups[] = {
    &i2c_dev_attr_group,
    NULL
};

static const struct dev_pm_ops i2c_device_pm_ops = {
    .suspend = i2c_device_pm_suspend,
    .resume = i2c_device_pm_resume,
    .freeze = i2c_device_pm_freeze,
    .thaw = i2c_device_pm_thaw,
    .poweroff = i2c_device_pm_poweroff,
    .restore = i2c_device_pm_restore,
    SET_RUNTIME_PM_OPS(
        pm_generic_runtime_suspend,
        pm_generic_runtime_resume,
        NULL
    )
};
#endif /* 0 */

struct bus_type i2c_bus_type = {
    .name     = "i2c",
    .match    = i2c_device_match,
    .probe    = i2c_device_probe,
    .remove   = i2c_device_remove,
    .shutdown = i2c_device_shutdown,
#if 0
    .pm     = &i2c_device_pm_ops,
#endif /* 0 */
};
EXPORT_SYMBOL_GPL(i2c_bus_type);

static struct device_type i2c_client_type = {
#if 0
    .groups     = i2c_dev_attr_groups,
    .uevent     = i2c_device_uevent,
#endif /* 0 */
    .release = i2c_client_dev_release,
};

/**
 * @brief 把设备安全地转换为 I2C 客户端
 *
 * @details 仅当 dev->type 为 i2c_client_type 时才转换，否则返回 NULL，
 *          避免在遍历驱动模型树时误把其他设备当作客户端。
 *
 * @param[in] dev 设备
 *
 * @return i2c_client 指针，类型不符时为 NULL
 */
struct i2c_client *i2c_verify_client(struct device *dev)
{
    return (dev->type == &i2c_client_type) ? to_i2c_client(dev) : NULL;
}

EXPORT_SYMBOL(i2c_verify_client);

/**
 * @brief 按客户端标志校验其 I2C 地址
 *
 * @details 10 位地址模式允许 0..0x3ff；7 位地址模式拒绝广播地址 0x00
 *          及大于 0x7f 的值。
 *
 * @param[in] client 客户端
 *
 * @return 0 表示合法，-EINVAL 表示越界
 */
static int i2c_check_client_addr_validity(const struct i2c_client *client)
{
    if (client->flags & I2C_CLIENT_TEN) {
        /* 10-bit address, all values are valid */
        if (client->addr > 0x3ff) {
            return -EINVAL;
        }
    } else {
        /* 7-bit address, reject the general call address */
        if (client->addr == 0x00 || client->addr > 0x7f) {
            return -EINVAL;
        }
    }

    return 0;
}

/**
 * @brief 严格校验探测用的 7 位地址
 *
 * @details 按 I2C 规范拒绝 0x00-0x07（广播、CBUS、保留、Hs-mode）
 *          与 0x78-0x7f（10 位地址及保留）区间，只接受 0x08-0x77。
 *
 * @param[in] addr 7 位地址
 *
 * @return 0 表示可探测，-EINVAL 表示保留地址
 */
static int i2c_check_addr_validity(unsigned short addr)
{
    /*
     * Reserved addresses per I2C specification:
     *  0x00       General call address / START byte
     *  0x01       CBUS address
     *  0x02       Reserved for different bus format
     *  0x03       Reserved for future purposes
     *  0x04-0x07  Hs-mode master code
     *  0x78-0x7b  10-bit slave addressing
     *  0x7c-0x7f  Reserved for future purposes
     */
    if (addr < 0x08 || addr > 0x77) {
        return -EINVAL;
    }

    return 0;
}

/**
 * @brief 检查单个设备是否占用了指定地址
 *
 * @details 若 dev 是 I2C 客户端且 client->addr 等于 *addrp，
 *          返回 -EBUSY。
 *
 * @param[in] dev   待检查设备
 * @param[in] addrp 指向目标地址的 int 指针
 *
 * @return 0 表示未占用，-EBUSY 表示已被占用
 */

static int __i2c_check_addr_busy(struct device *dev, void *addrp)
{
    struct i2c_client *client = i2c_verify_client(dev);
    int                addr   = *(int *)addrp;

    if (client && client->addr == addr) {
        return -EBUSY;
    }

    return 0;
}

/**
 * @brief 沿 mux 树向上检查地址占用
 *
 * @details 先检查本适配器所有子设备是否占用 addr，未发现冲突且存在
 *          父适配器时递归检查父适配器。
 *
 * @param[in] adapter 起始适配器
 * @param[in] addr    待检查地址
 *
 * @return 0 表示可用，-EBUSY 表示被占用
 */
static int i2c_check_mux_parents(struct i2c_adapter *adapter, int addr)
{
    struct i2c_adapter *parent = i2c_parent_is_i2c_adapter(adapter);
    int                 result;

    result = device_for_each_child(&adapter->dev, &addr, __i2c_check_addr_busy);

    if (!result && parent) {
        result = i2c_check_mux_parents(parent, addr);
    }

    return result;
}

/**
 * @brief 沿 mux 树向下递归检查地址占用
 *
 * @details 若 dev 本身是 I2C 适配器（mux 下游总线），则继续遍历其
 *          子设备；否则按普通客户端检查地址。
 *
 * @param[in] dev   当前设备
 * @param[in] addrp 指向目标地址的 int 指针
 *
 * @return 0 表示可用，-EBUSY 表示被占用
 */
static int i2c_check_mux_children(struct device *dev, void *addrp)
{
    int result;

    if (dev->type == &i2c_adapter_type) {
        result = device_for_each_child(dev, addrp, i2c_check_mux_children);
    } else {
        result = __i2c_check_addr_busy(dev, addrp);
    }

    return result;
}

/**
 * @brief 检查地址在整棵 mux 树中是否已被占用
 *
 * @details 先检查父适配器一侧，无冲突时再递归检查本适配器及其下游
 *          mux 的所有子设备。
 *
 * @param[in] adapter 目标适配器
 * @param[in] addr    待检查地址
 *
 * @return 0 表示可用，-EBUSY 表示被占用
 */

static int i2c_check_addr_busy(struct i2c_adapter *adapter, int addr)
{
    struct i2c_adapter *parent = i2c_parent_is_i2c_adapter(adapter);
    int                 result = 0;

    if (parent) {
        result = i2c_check_mux_parents(parent, addr);
    }

    if (!result) {
        result = device_for_each_child(&adapter->dev, &addr, i2c_check_mux_children);
    }

    return result;
}

/**
 * @brief 获取 I2C 总线段的独占访问权
 *
 * @details 若适配器位于 mux 下游，则递归锁定其父适配器，最终对根
 *          适配器的 bus_lock 加锁。
 *
 * @param[in] adapter I2C 适配器
 */
void i2c_lock_adapter(struct i2c_adapter *adapter)
{
    struct i2c_adapter *parent = i2c_parent_is_i2c_adapter(adapter);

    if (parent) {
        i2c_lock_adapter(parent);
    } else {
        rt_mutex_lock(&adapter->bus_lock);
    }
}

EXPORT_SYMBOL_GPL(i2c_lock_adapter);

/**
 * @brief 尝试获取 I2C 总线段的独占访问权
 *
 * @details 与 i2c_lock_adapter() 相同的递归路径，但使用 trylock，
 *          不会阻塞。
 *
 * @param[in] adapter I2C 适配器
 *
 * @return 非 0 表示加锁成功，0 表示总线正被占用
 */
static int i2c_trylock_adapter(struct i2c_adapter *adapter)
{
    struct i2c_adapter *parent = i2c_parent_is_i2c_adapter(adapter);

    if (parent) {
        return i2c_trylock_adapter(parent);
    } else {
        return rt_mutex_trylock(&adapter->bus_lock);
    }
}

/**
 * @brief 释放 I2C 总线段的独占访问权
 *
 * @details 沿 mux 树递归到根适配器后解锁其 bus_lock。
 *
 * @param[in] adapter I2C 适配器
 */
void i2c_unlock_adapter(struct i2c_adapter *adapter)
{
    struct i2c_adapter *parent = i2c_parent_is_i2c_adapter(adapter);

    if (parent) {
        i2c_unlock_adapter(parent);
    } else {
        rt_mutex_unlock(&adapter->bus_lock);
    }
}

EXPORT_SYMBOL_GPL(i2c_unlock_adapter);

/**
 * @brief 为 I2C 客户端生成设备名
 *
 * @details 实现要点：
 *          - 若客户端有 ACPI 伴随设备，命名为 "i2c-<ACPI 名称>"；
 *          - 否则命名为 "<适配器编号>-<四位十六进制地址>"；
 *          - 10 位地址模式给地址加上 0xa000 偏移，避免与 7 位地址冲突。
 *
 * @param[in] adap   客户端所属适配器
 * @param[in] client 客户端
 */

static void i2c_dev_set_name(struct i2c_adapter *adap, struct i2c_client *client)
{
    struct acpi_device *adev = ACPI_COMPANION(&client->dev);

    if (adev) {
        dev_set_name(&client->dev, "i2c-%s", acpi_dev_name(adev));
        return;
    }

    /* For 10-bit clients, add an arbitrary offset to avoid collisions */
    dev_set_name(&client->dev, "%d-%04x", i2c_adapter_id(adap), client->addr | ((client->flags & I2C_CLIENT_TEN) ? 0xa000 : 0));
}

/**
 * @brief 实例化一个 I2C 设备
 *
 * @details 实现要点：
 *          - 分配并清零 i2c_client，记录适配器、标志、地址、中断号，
 *            并从 info->type 复制名称；
 *          - 先做宽松的地址合法性检查，再在整棵 mux 树中检查地址是否
 *            已被占用；
 *          - 初始化内嵌设备，设置父设备、总线、类型、OF 节点与 ACPI
 *            伴随设备，生成设备名后注册；
 *          - 任一步失败都会打印错误（地址非法时静默）并释放客户端，
 *            成功返回客户端指针。
 *
 * @param[in] adap 管理该设备的适配器
 * @param[in] info 设备描述，其中 bus_num 被忽略
 *
 * @return 新客户端指针，失败时返回 NULL
 */
struct i2c_client *i2c_new_device(struct i2c_adapter *adap, struct i2c_board_info const *info)
{
    struct i2c_client *client;
    int                status;

    client = kzalloc(sizeof *client, GFP_KERNEL);

    if (!client) {
        return NULL;
    }

    client->adapter = adap;

#if 0
    client->dev.platform_data = info->platform_data;

    if (info->archdata)
        client->dev.archdata = *info->archdata;

#endif /* 0 */

    client->flags = info->flags;
    client->addr  = info->addr;
    client->irq   = info->irq;

    strlcpy(client->name, info->type, sizeof(client->name));

    /* Check for address validity */
    status = i2c_check_client_addr_validity(client);

    if (status) {
        dev_err(&adap->dev, "Invalid %d-bit I2C address 0x%02hx\n", client->flags & I2C_CLIENT_TEN ? 10 : 7, client->addr);
        goto out_err_silent;
    }

    /* Check for address business */
    status = i2c_check_addr_busy(adap, client->addr);

    if (status) {
        goto out_err;
    }

    device_initialize(&client->dev);
    client->dev.parent  = &client->adapter->dev;
    client->dev.bus     = &i2c_bus_type;
    client->dev.type    = &i2c_client_type;
    client->dev.of_node = info->of_node;
    ACPI_COMPANION_SET(&client->dev, info->acpi_node.companion);

    i2c_dev_set_name(adap, client);
    status = device_register(&client->dev);

    if (status) {
        goto out_err;
    }

    dev_dbg(&adap->dev, "client [%s] registered with bus id %s\n", client->name, dev_name(&client->dev));

    return client;

out_err:
    dev_err(
        &adap->dev,
        "Failed to register i2c client %s at 0x%02x "
        "(%d)\n",
        client->name, client->addr, status);
out_err_silent:
    kfree(client);
    return NULL;
}

EXPORT_SYMBOL_GPL(i2c_new_device);

/**
 * @brief 注销 i2c_new_device() 创建的设备
 *
 * @details 直接调用 device_unregister() 释放设备。
 *
 * @param[in] client 由 i2c_new_device() 返回的客户端
 */
void i2c_unregister_device(struct i2c_client *client)
{
    device_unregister(&client->dev);
}

EXPORT_SYMBOL_GPL(i2c_unregister_device);

static const struct i2c_device_id dummy_id[] = {
    {"dummy", 0},
    {},
};

/**
 * @brief dummy 驱动的空 probe
 *
 * @param[in] client 客户端（未使用）
 * @param[in] id     匹配到的设备 ID（未使用）
 *
 * @return 恒为 0
 */

static int dummy_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    return 0;
}

/**
 * @brief dummy 驱动的空 remove
 *
 * @param[in] client 客户端（未使用）
 *
 * @return 恒为 0
 */

static int dummy_remove(struct i2c_client *client)
{
    return 0;
}

static struct i2c_driver dummy_driver = {
    .driver.name = "dummy",
    .probe       = dummy_probe,
    .remove      = dummy_remove,
    .id_table    = dummy_id,
};

/**
 * @brief 在指定地址创建绑定到 dummy 驱动的客户端
 *
 * @details 构造类型为 "dummy"、地址为 address 的板级信息，再调用
 *          i2c_new_device() 实例化。用于占用同一芯片的额外地址，
 *          并防止该地址被其他驱动绑定。
 *
 * @param[in] adapter 管理该设备的适配器
 * @param[in] address 要占用的 7 位地址
 *
 * @return 新客户端指针，失败时返回 NULL
 */
struct i2c_client *i2c_new_dummy(struct i2c_adapter *adapter, uint16_t address)
{
    struct i2c_board_info info = {
        I2C_BOARD_INFO("dummy", address),
    };

    return i2c_new_device(adapter, &info);
}

EXPORT_SYMBOL_GPL(i2c_new_dummy);

/* ------------------------------------------------------------------------- */

/**
 * @brief 释放 I2C 适配器设备
 *
 * @details 设备引用计数归零时调用，完成 dev_released 完成量，
 *          通知 i2c_del_adapter() 可以继续清理。
 *
 * @param[in] dev 设备，内嵌在 i2c_adapter 中
 */

static void i2c_adapter_dev_release(struct device *dev)
{
    struct i2c_adapter *adap = to_i2c_adapter(dev);
    complete(&adap->dev_released);
}

/**
 * @brief 计算适配器在 mux 树中的深度
 *
 * @details 沿父适配器链向上计数，直到根适配器。
 *
 * @param[in] adapter I2C 适配器
 *
 * @return 父适配器层数，根适配器为 0
 */
static inline uint32_t i2c_adapter_depth(struct i2c_adapter *adapter)
{
    uint32_t depth = 0;

    while ((adapter = i2c_parent_is_i2c_adapter(adapter))) {
        depth++;
    }

    return depth;
}

#if 0
/*
 * Let users instantiate I2C devices through sysfs. This can be used when
 * platform initialization code doesn't contain the proper data for
 * whatever reason. Also useful for drivers that do device detection and
 * detection fails, either because the device uses an unexpected address,
 * or this is a compatible device with different ID register values.
 *
 * Parameter checking may look overzealous, but we really don't want
 * the user to provide incorrect parameters.
 */
static ssize_t
/**
 * @brief 通过 sysfs 实例化 I2C 设备
 *
 * @details 该函数位于 \#if 0 中，未参与编译。其原始逻辑为：
 *          - 缓冲区格式为 "<名称> <地址>"，用空格分隔并检查名称长度；
 *          - 解析地址并拒绝多余参数；
 *          - 调用 i2c_new_device() 创建设备，成功后把客户端加入适配器的
 *            userspace_clients 链表，便于后续通过 sysfs 删除；
 *          - 成功返回 count。
 *
 * @param[in] dev   适配器设备
 * @param[in] attr  属性（未使用）
 * @param[in] buf   用户输入
 * @param[in] count 输入长度
 *
 * @return 成功时为 count，失败时为 -EINVAL
 */

i2c_sysfs_new_device(struct device *dev, struct device_attribute *attr,
                     const char *buf, size_t count)
{
    struct i2c_adapter *adap = to_i2c_adapter(dev);
    struct i2c_board_info info;
    struct i2c_client *client;
    char *blank, end;
    int res;

    memset(&info, 0, sizeof(struct i2c_board_info));

    blank = strchr(buf, ' ');

    if (!blank) {
        dev_err(dev, "%s: Missing parameters\n", "new_device");
        return -EINVAL;
    }

    if (blank - buf > I2C_NAME_SIZE - 1) {
        dev_err(dev, "%s: Invalid device name\n", "new_device");
        return -EINVAL;
    }

    memcpy(info.type, buf, blank - buf);

    /* Parse remaining parameters, reject extra parameters */
    res = sscanf(++blank, "%hi%c", &info.addr, &end);

    if (res < 1) {
        dev_err(dev, "%s: Can't parse I2C address\n", "new_device");
        return -EINVAL;
    }

    if (res > 1  && end != '\n') {
        dev_err(dev, "%s: Extra parameters\n", "new_device");
        return -EINVAL;
    }

    client = i2c_new_device(adap, &info);

    if (!client)
        return -EINVAL;

    /* Keep track of the added device */
    mutex_lock(&adap->userspace_clients_lock);
    list_add_tail(&client->detected, &adap->userspace_clients);
    mutex_unlock(&adap->userspace_clients_lock);
    dev_info(dev, "%s: Instantiated device %s at 0x%02hx\n", "new_device",
             info.type, info.addr);

    return count;
}

/*
 * And of course let the users delete the devices they instantiated, if
 * they got it wrong. This interface can only be used to delete devices
 * instantiated by i2c_sysfs_new_device above. This guarantees that we
 * don't delete devices to which some kernel code still has references.
 *
 * Parameter checking may look overzealous, but we really don't want
 * the user to delete the wrong device.
 */
static ssize_t
/**
 * @brief 通过 sysfs 删除此前由 sysfs 创建的 I2C 设备
 *
 * @details 该函数位于 \#if 0 中，未参与编译。其原始逻辑为：
 *          - 解析地址并拒绝多余参数；
 *          - 在 userspace_clients 链表中按地址查找设备；
 *          - 找到后从链表摘除并调用 i2c_unregister_device() 注销；
 *          - 未找到返回 -ENOENT。
 *
 * @param[in] dev   适配器设备
 * @param[in] attr  属性（未使用）
 * @param[in] buf   用户输入
 * @param[in] count 输入长度
 *
 * @return 成功时为 count，失败时为 -EINVAL 或 -ENOENT
 */

i2c_sysfs_delete_device(struct device *dev, struct device_attribute *attr,
                        const char *buf, size_t count)
{
    struct i2c_adapter *adap = to_i2c_adapter(dev);
    struct i2c_client *client, *next;
    unsigned short addr;
    char end;
    int res;

    /* Parse parameters, reject extra parameters */
    res = sscanf(buf, "%hi%c", &addr, &end);

    if (res < 1) {
        dev_err(dev, "%s: Can't parse I2C address\n", "delete_device");
        return -EINVAL;
    }

    if (res > 1  && end != '\n') {
        dev_err(dev, "%s: Extra parameters\n", "delete_device");
        return -EINVAL;
    }

    /* Make sure the device was added through sysfs */
    res = -ENOENT;
    mutex_lock_nested(&adap->userspace_clients_lock,
                      i2c_adapter_depth(adap));
    list_for_each_entry_safe(client, next, &adap->userspace_clients,
                             detected) {
        if (client->addr == addr) {
            dev_info(dev, "%s: Deleting device %s at 0x%02hx\n",
                     "delete_device", client->name, client->addr);

            list_del(&client->detected);
            i2c_unregister_device(client);
            res = count;
            break;
        }
    }
    mutex_unlock(&adap->userspace_clients_lock);

    if (res < 0)
        dev_err(dev, "%s: Can't find device in list\n",
                "delete_device");

    return res;
}

static DEVICE_ATTR(new_device, S_IWUSR, NULL, i2c_sysfs_new_device);
static DEVICE_ATTR_IGNORE_LOCKDEP(delete_device, S_IWUSR, NULL,
                                  i2c_sysfs_delete_device);

static struct attribute *i2c_adapter_attrs[] = {
    &dev_attr_name.attr,
    &dev_attr_new_device.attr,
    &dev_attr_delete_device.attr,
    NULL
};

static struct attribute_group i2c_adapter_attr_group = {
    .attrs      = i2c_adapter_attrs,
};

static const struct attribute_group *i2c_adapter_attr_groups[] = {
    &i2c_adapter_attr_group,
    NULL
};
#endif /* 0 */

struct device_type i2c_adapter_type = {
#if 0
    .groups     = i2c_adapter_attr_groups,
#endif /* 0 */
    .release = i2c_adapter_dev_release,
};
EXPORT_SYMBOL_GPL(i2c_adapter_type);

/**
 * @brief 把设备安全地转换为 I2C 适配器
 *
 * @details 仅当 dev->type 为 i2c_adapter_type 时才转换，否则返回 NULL。
 *
 * @param[in] dev 设备
 *
 * @return i2c_adapter 指针，类型不符时为 NULL
 */
struct i2c_adapter *i2c_verify_adapter(struct device *dev)
{
    return (dev->type == &i2c_adapter_type) ? to_i2c_adapter(dev) : NULL;
}

EXPORT_SYMBOL(i2c_verify_adapter);

#ifdef CONFIG_I2C_COMPAT
static struct class_compat *i2c_adapter_compat_class;
#endif

/**
 * @brief 实例化静态声明的板级 I2C 设备
 *
 * @details 在 __i2c_board_lock 读锁保护下遍历 __i2c_board_list，
 *          对 busnum 等于 adapter->nr 的条目调用 i2c_new_device()；
 *          创建失败时打印错误但继续处理其余条目。
 *
 * @param[in] adapter 新注册的适配器
 */

static void i2c_scan_static_board_info(struct i2c_adapter *adapter)
{
    struct i2c_devinfo *devinfo;

    down_read(&__i2c_board_lock);
    list_for_each_entry(devinfo, &__i2c_board_list, list)
    {
        if (devinfo->busnum == adapter->nr && !i2c_new_device(adapter, &devinfo->board_info)) {
            dev_err(&adapter->dev, "Can't create device at 0x%02x\n", devinfo->board_info.addr);
        }
    }
    up_read(&__i2c_board_lock);
}

/**
 * @brief 根据设备树子节点注册 I2C 设备
 *
 * @details 实现要点：
 *          - 适配器没有 of_node 时直接返回；
 *          - 遍历所有可用子节点，由 of_modalias_node() 得到设备类型；
 *          - 读取 "reg" 属性作为地址，长度不足或地址超过 0x3ff 则跳过；
 *          - 解析第 0 个中断，取得节点引用，若存在 "wakeup-source"
 *            属性则置 I2C_CLIENT_WAKE；
 *          - 调用 i2c_new_device()，失败时释放节点引用并销毁中断映射。
 *
 * @param[in] adap 适配器
 */

static void of_i2c_register_devices(struct i2c_adapter *adap)
{
    void               *result;
    struct device_node *node;

    /* Only register child devices if the adapter has a node pointer set */
    if (!adap->dev.of_node) {
        return;
    }

    dev_dbg(&adap->dev, "of_i2c: walking child nodes\n");

    for_each_available_child_of_node(adap->dev.of_node, node)
    {
        struct i2c_board_info info = {};
#if 0
        struct dev_archdata dev_ad = {};
#endif /* 0 */
        const __be32 *addr;
        int           len;

        dev_dbg(&adap->dev, "of_i2c: register %s\n", node->name);

        if (of_modalias_node(node, info.type, sizeof(info.type)) < 0) {
            dev_err(&adap->dev, "of_i2c: modalias failure on %s\n", node->name);
            continue;
        }

        addr = of_get_property(node, "reg", &len);

        if (!addr || (len < sizeof(int))) {
            dev_err(&adap->dev, "of_i2c: invalid reg on %s\n", node->name);
            continue;
        }

        info.addr = be32_to_cpup(addr);

        if (info.addr > (1 << 10) - 1) {
            dev_err(&adap->dev, "of_i2c: invalid addr=%x on %s\n", info.addr, node->name);
            continue;
        }

        info.irq     = irq_of_parse_and_map(node, 0);
        info.of_node = of_node_get(node);
#if 0
        info.archdata = &dev_ad;
#endif /* 0 */

        if (of_get_property(node, "wakeup-source", NULL)) {
            info.flags |= I2C_CLIENT_WAKE;
        }

#if 0
        request_module("%s%s", I2C_MODULE_PREFIX, info.type);
#endif /* 0 */

        result = i2c_new_device(adap, &info);

        if (result == NULL) {
            dev_err(&adap->dev, "of_i2c: Failure registering %s\n", node->name);
            of_node_put(node);
            irq_dispose_mapping(info.irq);
            continue;
        }
    }
}

/**
 * @brief 比较设备的设备树节点
 *
 * @details 供 bus_find_device() 使用的匹配回调。
 *
 * @param[in] dev  设备
 * @param[in] data 目标 device_node
 *
 * @return 1 表示节点相同，0 表示不同
 */

static int of_dev_node_match(struct device *dev, void *data)
{
    return dev->of_node == data;
}

/**
 * @brief 按设备树节点查找 I2C 客户端
 *
 * @details 在 I2C 总线上查找 of_node 匹配的设备并校验其类型。
 *          调用者用完返回值后必须调用 put_device()。
 *
 * @param[in] node 设备树节点
 *
 * @return 客户端指针，未找到或类型不符时为 NULL
 */
struct i2c_client *of_find_i2c_device_by_node(struct device_node *node)
{
    struct device *dev;

    dev = bus_find_device(&i2c_bus_type, NULL, node, of_dev_node_match);

    if (!dev) {
        return NULL;
    }

    return i2c_verify_client(dev);
}

EXPORT_SYMBOL(of_find_i2c_device_by_node);

/**
 * @brief 按设备树节点查找 I2C 适配器
 *
 * @details 在 I2C 总线上查找 of_node 匹配的设备并校验其类型。
 *          调用者用完返回值后必须调用 put_device()。
 *
 * @param[in] node 设备树节点
 *
 * @return 适配器指针，未找到或类型不符时为 NULL
 */
struct i2c_adapter *of_find_i2c_adapter_by_node(struct device_node *node)
{
    struct device *dev;

    dev = bus_find_device(&i2c_bus_type, NULL, node, of_dev_node_match);

    if (!dev) {
        return NULL;
    }

    return i2c_verify_adapter(dev);
}

EXPORT_SYMBOL(of_find_i2c_adapter_by_node);

/**
 * @brief 让一个驱动处理新出现的适配器
 *
 * @details 先调用 i2c_detect() 探测并实例化受支持的设备；若驱动仍实现
 *          已废弃的 attach_adapter，则打印弃用告警后调用它，且忽略其
 *          返回值。
 *
 * @param[in] driver 驱动
 * @param[in] adap   新适配器
 *
 * @return 恒为 0
 */

static int i2c_do_add_adapter(struct i2c_driver *driver, struct i2c_adapter *adap)
{
    /* Detect supported devices on that bus, and instantiate them */
    i2c_detect(adap, driver);

    /* Let legacy drivers scan this bus for matching devices */
    if (driver->attach_adapter) {
        dev_warn(&adap->dev, "%s: attach_adapter method is deprecated\n", driver->driver.name);
        dev_warn(
            &adap->dev, "Please use another way to instantiate "
                        "your i2c_client\n");
        /* We ignore the return code; if it fails, too bad */
        driver->attach_adapter(adap);
    }

    return 0;
}

/**
 * @brief bus_for_each_drv() 的新适配器处理回调
 *
 * @details 把驱动与适配器转交 i2c_do_add_adapter()。
 *
 * @param[in] d    驱动
 * @param[in] data 适配器
 *
 * @return i2c_do_add_adapter() 的返回值
 */

static int __process_new_adapter(struct device_driver *d, void *data)
{
    return i2c_do_add_adapter(to_i2c_driver(d), data);
}

/**
 * @brief 注册 I2C 适配器并通知现有驱动
 *
 * @details 实现要点：
 *          - 校验适配器名称与 algo 均非空，否则返回 -EINVAL；
 *          - 初始化 bus_lock、userspace_clients 锁与链表，未设置超时时
 *            默认使用 HZ；
 *          - 生成 "i2c-<nr>" 设备名，设置总线与类型后注册设备；
 *          - 总线恢复配置：缺少 recover_bus 则关闭恢复；GPIO 恢复要求
 *            合法 SCL 引脚并绑定默认 get/set 回调，SDA 合法才启用轮询；
 *            SCL 恢复要求驱动已提供 get/set 回调；
 *          - 注册设备树与 ACPI 子设备，静态总线号时扫描板级信息；
 *          - 最后在 core_lock 下遍历所有驱动执行添加回调。
 *
 * @param[in] adap 已分配好编号的适配器
 *
 * @return 0 表示成功，否则为校验或设备注册错误码
 */

static int i2c_register_adapter(struct i2c_adapter *adap)
{
    int res = 0;

#if 0

    /* Can't register until after driver model init */
    if (unlikely(WARN_ON(!i2c_bus_type.p))) {
        res = -EAGAIN;
        goto out_list;
    }

#endif /* 0 */

    /* Sanity checks */
    if (unlikely(adap->name[0] == '\0')) {
        pr_err("i2c-core: Attempt to register an adapter with "
               "no name!\n");
        return -EINVAL;
    }

    if (unlikely(!adap->algo)) {
        pr_err(
            "i2c-core: Attempt to register adapter '%s' with "
            "no algo!\n",
            adap->name);
        return -EINVAL;
    }

    rt_mutex_init(&adap->bus_lock);
    mutex_init(&adap->userspace_clients_lock);
    INIT_LIST_HEAD(&adap->userspace_clients);

    /* Set default timeout to 1 second if not already set */
    if (adap->timeout == 0) {
        adap->timeout = HZ;
    }

    dev_set_name(&adap->dev, "i2c-%d", adap->nr);
    adap->dev.bus  = &i2c_bus_type;
    adap->dev.type = &i2c_adapter_type;
    res            = device_register(&adap->dev);

    if (res) {
        goto out_list;
    }

    dev_dbg(&adap->dev, "adapter [%s] registered\n", adap->name);

#ifdef CONFIG_I2C_COMPAT
    res = class_compat_create_link(i2c_adapter_compat_class, &adap->dev, adap->dev.parent);

    if (res) {
        dev_warn(&adap->dev, "Failed to create compatibility class link\n");
    }

#endif

    /* bus recovery specific initialization */
    if (adap->bus_recovery_info) {
        struct i2c_bus_recovery_info *bri = adap->bus_recovery_info;

        if (!bri->recover_bus) {
            dev_err(&adap->dev, "No recover_bus() found, not using recovery\n");
            adap->bus_recovery_info = NULL;
            goto exit_recovery;
        }

        /* Generic GPIO recovery */
        if (bri->recover_bus == i2c_generic_gpio_recovery) {
            if (!gpio_is_valid(bri->scl_gpio)) {
                dev_err(&adap->dev, "Invalid SCL gpio, not using recovery\n");
                adap->bus_recovery_info = NULL;
                goto exit_recovery;
            }

            if (gpio_is_valid(bri->sda_gpio)) {
                bri->get_sda = get_sda_gpio_value;
            } else {
                bri->get_sda = NULL;
            }

            bri->get_scl = get_scl_gpio_value;
            bri->set_scl = set_scl_gpio_value;
        } else if (!bri->set_scl || !bri->get_scl) {
            /* Generic SCL recovery */
            dev_err(&adap->dev, "No {get|set}_gpio() found, not using recovery\n");
            adap->bus_recovery_info = NULL;
        }
    }

exit_recovery:
    /* create pre-declared device nodes */
    of_i2c_register_devices(adap);
    acpi_i2c_register_devices(adap);
    acpi_i2c_install_space_handler(adap);

    if (adap->nr < __i2c_first_dynamic_bus_num) {
        i2c_scan_static_board_info(adap);
    }

    /* Notify drivers */
    mutex_lock(&core_lock);
    bus_for_each_drv(&i2c_bus_type, NULL, adap, __process_new_adapter);
    mutex_unlock(&core_lock);

    return 0;

out_list:
    mutex_lock(&core_lock);
    idr_remove(&i2c_adapter_idr, adap->nr);
    mutex_unlock(&core_lock);
    return res;
}

/**
 * @brief 以固定编号注册适配器
 *
 * @details 在 core_lock 下用 idr_alloc() 申请精确的 adap->nr；
 *          -ENOSPC 转换为 -EBUSY 返回，成功后进入通用注册流程。
 *
 * @param[in] adap 编号已初始化的适配器
 *
 * @return 0 表示成功，否则为编号冲突或注册错误码
 */
static int __i2c_add_numbered_adapter(struct i2c_adapter *adap)
{
    int id;

    mutex_lock(&core_lock);
    id = idr_alloc(&i2c_adapter_idr, adap, adap->nr, adap->nr + 1, GFP_KERNEL);
    mutex_unlock(&core_lock);

    if (id < 0) {
        return id == -ENOSPC ? -EBUSY : id;
    }

    return i2c_register_adapter(adap);
}

/**
 * @brief 注册 I2C 适配器，优先使用设备树别名编号
 *
 * @details 实现要点：
 *          - 若设备节点存在 "i2c" 别名且编号非负，则按该编号注册；
 *          - 否则从 __i2c_first_dynamic_bus_num 起动态分配编号；
 *          - 记录编号后进入通用注册流程。
 *
 * @param[in] adapter 适配器
 *
 * @return 0 表示成功，否则为编号分配或注册错误码
 */
int i2c_add_adapter(struct i2c_adapter *adapter)
{
    struct device *dev = &adapter->dev;
    int            id;

    if (dev->of_node) {
        id = of_alias_get_id(dev->of_node, "i2c");

        if (id >= 0) {
            adapter->nr = id;
            return __i2c_add_numbered_adapter(adapter);
        }
    }

    mutex_lock(&core_lock);
    id = idr_alloc(&i2c_adapter_idr, adapter, __i2c_first_dynamic_bus_num, 0, GFP_KERNEL);
    mutex_unlock(&core_lock);

    if (id < 0) {
        return id;
    }

    adapter->nr = id;

    return i2c_register_adapter(adapter);
}

EXPORT_SYMBOL(i2c_add_adapter);

/**
 * @brief 以指定编号注册 I2C 适配器
 *
 * @details adap->nr 为 -1 时退化为动态分配（i2c_add_adapter），
 *          否则按固定编号注册。
 *
 * @param[in] adap 适配器
 *
 * @return 0 表示成功，否则为编号或注册错误码
 */
int i2c_add_numbered_adapter(struct i2c_adapter *adap)
{
    if (adap->nr == -1) { /* -1 means dynamically assign bus id */
        return i2c_add_adapter(adap);
    }

    return __i2c_add_numbered_adapter(adap);
}

EXPORT_SYMBOL_GPL(i2c_add_numbered_adapter);

/**
 * @brief 删除某驱动在此适配器上探测出的客户端
 *
 * @details 遍历 driver->clients，把 adapter 匹配的客户端从链表摘除并
 *          调用 i2c_unregister_device() 注销。
 *
 * @param[in] driver  驱动
 * @param[in] adapter 正在移除的适配器
 */

static void i2c_do_del_adapter(struct i2c_driver *driver, struct i2c_adapter *adapter)
{
    struct i2c_client *client, *_n;

    /* Remove the devices we created ourselves as the result of hardware
     * probing (using a driver's detect method) */
    list_for_each_entry_safe(client, _n, &driver->clients, detected)
    {
        if (client->adapter == adapter) {
            dev_dbg(&adapter->dev, "Removing %s at 0x%x\n", client->name, client->addr);
            list_del(&client->detected);
            i2c_unregister_device(client);
        }
    }
}

/**
 * @brief 注销适配器下除 dummy 之外的客户端
 *
 * @details 第一遍清理时调用，跳过名为 "dummy" 的客户端，给真实驱动
 *          机会先完成自身清理。
 *
 * @param[in] dev   子设备
 * @param[in] dummy 未使用
 *
 * @return 恒为 0
 */

static int __unregister_client(struct device *dev, void *dummy)
{
    struct i2c_client *client = i2c_verify_client(dev);

    if (client && strcmp(client->name, "dummy")) {
        i2c_unregister_device(client);
    }

    return 0;
}

/**
 * @brief 注销适配器下所有剩余客户端
 *
 * @details 第二遍清理时调用，包含 dummy 客户端。
 *
 * @param[in] dev   子设备
 * @param[in] dummy 未使用
 *
 * @return 恒为 0
 */

static int __unregister_dummy(struct device *dev, void *dummy)
{
    struct i2c_client *client = i2c_verify_client(dev);

    if (client) {
        i2c_unregister_device(client);
    }

    return 0;
}

/**
 * @brief bus_for_each_drv() 的适配器移除回调
 *
 * @details 把驱动与适配器转交 i2c_do_del_adapter()。
 *
 * @param[in] d    驱动
 * @param[in] data 适配器
 *
 * @return 恒为 0
 */

static int __process_removed_adapter(struct device_driver *d, void *data)
{
    i2c_do_del_adapter(to_i2c_driver(d), data);
    return 0;
}

/**
 * @brief 注销 I2C 适配器
 *
 * @details 实现要点：
 *          - 先在 core_lock 下确认该编号确实属于此适配器，否则打印
 *            调试信息后直接返回；
 *          - 移除 ACPI 地址空间处理器，通知所有驱动清理其探测出的客户端；
 *          - 清理 sysfs 创建的客户端；
 *          - 分两遍注销子设备：先非 dummy，再 dummy；
 *          - 移除兼容类链接，注销设备并等待 dev_released 完成；
 *          - 释放总线编号，最后清零设备结构以便适配器可再次注册。
 *
 * @param[in] adap 要注销的适配器
 */
void i2c_del_adapter(struct i2c_adapter *adap)
{
    struct i2c_adapter *found;
    struct i2c_client  *client, *next;

    /* First make sure that this adapter was ever added */
    mutex_lock(&core_lock);
    found = idr_find(&i2c_adapter_idr, adap->nr);
    mutex_unlock(&core_lock);

    if (found != adap) {
        pr_debug(
            "i2c-core: attempting to delete unregistered "
            "adapter [%s]\n",
            adap->name);
        return;
    }

    acpi_i2c_remove_space_handler(adap);
    /* Tell drivers about this removal */
    mutex_lock(&core_lock);
    bus_for_each_drv(&i2c_bus_type, NULL, adap, __process_removed_adapter);
    mutex_unlock(&core_lock);

    /* Remove devices instantiated from sysfs */
    mutex_lock_nested(&adap->userspace_clients_lock, i2c_adapter_depth(adap));
    list_for_each_entry_safe(client, next, &adap->userspace_clients, detected)
    {
        dev_dbg(&adap->dev, "Removing %s at 0x%x\n", client->name, client->addr);
        list_del(&client->detected);
        i2c_unregister_device(client);
    }
    mutex_unlock(&adap->userspace_clients_lock);

    /* Detach any active clients. This can't fail, thus we do not
     * check the returned value. This is a two-pass process, because
     * we can't remove the dummy devices during the first pass: they
     * could have been instantiated by real devices wishing to clean
     * them up properly, so we give them a chance to do that first. */
    device_for_each_child(&adap->dev, NULL, __unregister_client);
    device_for_each_child(&adap->dev, NULL, __unregister_dummy);

#ifdef CONFIG_I2C_COMPAT
    class_compat_remove_link(i2c_adapter_compat_class, &adap->dev, adap->dev.parent);
#endif

    /* device name is gone after device_unregister */
    dev_dbg(&adap->dev, "adapter [%s] unregistered\n", adap->name);

    /* clean up the sysfs representation */
    init_completion(&adap->dev_released);
    device_unregister(&adap->dev);

    /* wait for sysfs to drop all references */
    wait_for_completion(&adap->dev_released);

    /* free bus id */
    mutex_lock(&core_lock);
    idr_remove(&i2c_adapter_idr, adap->nr);
    mutex_unlock(&core_lock);

    /* Clear the device structure in case this adapter is ever going to be
       added again */
    memset(&adap->dev, 0, sizeof(adap->dev));
}

EXPORT_SYMBOL(i2c_del_adapter);

/**
 * @brief 从固件属性解析 I2C 时序参数
 *
 * @details 实现要点：
 *          - 先清零整个结构；
 *          - 读取 clock-frequency，缺失且 use_defaults 时用 100kHz；
 *          - SCL 上升时间缺失时按速率取 1000/300/120ns；
 *          - SCL 下降时间缺失时按速率取 300/120ns；
 *          - SDA 下降时间缺失时默认与 SCL 下降时间相同；
 *          - i2c-scl-internal-delay-ns 无默认值，缺失保持 0。
 *
 * @param[in]  dev          设备，使用其 of_node
 * @param[out] t            待填充的时序结构
 * @param[in]  use_defaults 属性缺失时是否套用规范默认值
 */

void i2c_parse_fw_timings(struct device *dev, struct i2c_timings *t, bool use_defaults)
{
    int ret;

    memset(t, 0, sizeof(*t));

    ret = of_property_read_u32(dev->of_node, "clock-frequency", &t->bus_freq_hz);

    if (ret && use_defaults) {
        t->bus_freq_hz = 100000;
    }

    ret = of_property_read_u32(dev->of_node, "i2c-scl-rising-time-ns", &t->scl_rise_ns);

    if (ret && use_defaults) {
        if (t->bus_freq_hz <= 100000) {
            t->scl_rise_ns = 1000;
        } else if (t->bus_freq_hz <= 400000) {
            t->scl_rise_ns = 300;
        } else {
            t->scl_rise_ns = 120;
        }
    }

    ret = of_property_read_u32(dev->of_node, "i2c-scl-falling-time-ns", &t->scl_fall_ns);

    if (ret && use_defaults) {
        if (t->bus_freq_hz <= 400000) {
            t->scl_fall_ns = 300;
        } else {
            t->scl_fall_ns = 120;
        }
    }

    of_property_read_u32(dev->of_node, "i2c-scl-internal-delay-ns", &t->scl_int_delay_ns);

    ret = of_property_read_u32(dev->of_node, "i2c-sda-falling-time-ns", &t->sda_fall_ns);

    if (ret && use_defaults) {
        t->sda_fall_ns = t->scl_fall_ns;
    }
}

EXPORT_SYMBOL_GPL(i2c_parse_fw_timings);

/**
 * @brief 在 core_lock 保护下遍历所有 I2C 设备
 *
 * @param[in] data 传给回调的参数
 * @param[in] fn   回调函数
 *
 * @return bus_for_each_dev() 的返回值
 */

int i2c_for_each_dev(void *data, int (*fn)(struct device *, void *))
{
    int res;

    mutex_lock(&core_lock);
    res = bus_for_each_dev(&i2c_bus_type, NULL, data, fn);
    mutex_unlock(&core_lock);

    return res;
}

EXPORT_SYMBOL_GPL(i2c_for_each_dev);

/**
 * @brief bus_for_each_dev() 的新驱动回调
 *
 * @details 只处理适配器类型的设备，其余设备跳过。
 *
 * @param[in] dev  设备
 * @param[in] data 驱动
 *
 * @return 0 或 i2c_do_add_adapter() 的返回值
 */

static int __process_new_driver(struct device *dev, void *data)
{
    if (dev->type != &i2c_adapter_type) {
        return 0;
    }

    return i2c_do_add_adapter(data, to_i2c_adapter(dev));
}

/**
 * @brief 注册 I2C 驱动
 *
 * @details 设置驱动的总线类型后调用 driver_register()，成功后初始化
 *          driver->clients 链表并遍历所有已存在适配器执行添加回调，
 *          使已插入的设备立即得到探测。
 *
 * @param[in] owner  模块所有者（当前移植版未使用）
 * @param[in] driver 驱动
 *
 * @return 0 表示成功，否则为 driver_register() 错误码
 */

int i2c_register_driver(struct module *owner, struct i2c_driver *driver)
{
    int res;

#if 0

    /* Can't register until after driver model init */
    if (unlikely(WARN_ON(!i2c_bus_type.p)))
        return -EAGAIN;

#endif /* 0 */

    /* add the driver to the list of i2c drivers in the driver core */
#if 0
    driver->driver.owner = owner;
#endif /* 0 */
    driver->driver.bus = &i2c_bus_type;

    /* When registration returns, the driver core
     * will have called probe() for all matching-but-unbound devices.
     */
    res                = driver_register(&driver->driver);

    if (res) {
        return res;
    }

#if 0

    /* Drivers should switch to dev_pm_ops instead. */
    if (driver->suspend)
        pr_warn("i2c-core: driver [%s] using legacy suspend method\n",
                driver->driver.name);

    if (driver->resume)
        pr_warn("i2c-core: driver [%s] using legacy resume method\n",
                driver->driver.name);

#endif /* 0 */

    pr_debug("i2c-core: driver [%s] registered\n", driver->driver.name);

    INIT_LIST_HEAD(&driver->clients);
    /* Walk the adapters that are already present */
    i2c_for_each_dev(driver, __process_new_driver);

    return 0;
}

EXPORT_SYMBOL(i2c_register_driver);

/**
 * @brief bus_for_each_dev() 的驱动移除回调
 *
 * @details 对适配器类型设备调用 i2c_do_del_adapter() 清理该驱动探测出的
 *          客户端，其他设备跳过。
 *
 * @param[in] dev  设备
 * @param[in] data 驱动
 *
 * @return 恒为 0
 */

static int __process_removed_driver(struct device *dev, void *data)
{
    if (dev->type == &i2c_adapter_type) {
        i2c_do_del_adapter(data, to_i2c_adapter(dev));
    }

    return 0;
}

/**
 * @brief 注销 I2C 驱动
 *
 * @details 先遍历所有设备清理该驱动探测出的客户端，再调用
 *          driver_unregister() 注销驱动本身。
 *
 * @param[in] driver 驱动
 */
void i2c_del_driver(struct i2c_driver *driver)
{
    i2c_for_each_dev(driver, __process_removed_driver);

    driver_unregister(&driver->driver);
    pr_debug("i2c-core: driver [%s] unregistered\n", driver->driver.name);
}

EXPORT_SYMBOL(i2c_del_driver);

/* ------------------------------------------------------------------------- */

/**
 * @brief 增加 I2C 客户端的引用计数
 *
 * @param[in] client 客户端
 *
 * @return 引用成功时返回 client，client 为空或取引用失败时返回 NULL
 */
struct i2c_client *i2c_use_client(struct i2c_client *client)
{
    if (client && get_device(&client->dev)) {
        return client;
    }

    return NULL;
}

EXPORT_SYMBOL(i2c_use_client);

/**
 * @brief 释放 I2C 客户端的一次引用
 *
 * @details client 非空时调用 put_device()。
 *
 * @param[in] client 客户端
 */
void i2c_release_client(struct i2c_client *client)
{
    if (client) {
        put_device(&client->dev);
    }
}

EXPORT_SYMBOL(i2c_release_client);

struct i2c_cmd_arg {
    unsigned cmd;
    void    *arg;
};

/**
 * @brief 向单个客户端转发命令
 *
 * @details 非客户端或客户端未绑定驱动时跳过；驱动实现 command 回调时
 *          以 arg->cmd 与 arg->arg 调用。
 *
 * @param[in] dev  子设备
 * @param[in] _arg 指向 struct i2c_cmd_arg
 *
 * @return 恒为 0
 */

static int i2c_cmd(struct device *dev, void *_arg)
{
    struct i2c_client  *client = i2c_verify_client(dev);
    struct i2c_cmd_arg *arg    = _arg;
    struct i2c_driver  *driver;

    if (!client || !client->dev.driver) {
        return 0;
    }

    driver = to_i2c_driver(client->dev.driver);

    if (driver->command) {
        driver->command(client, arg->cmd, arg->arg);
    }

    return 0;
}

/**
 * @brief 向适配器下所有已绑定客户端广播命令
 *
 * @details 组装 i2c_cmd_arg 后遍历适配器的所有子设备。
 *
 * @param[in] adap 适配器
 * @param[in] cmd  命令码
 * @param[in] arg  命令参数
 */

void i2c_clients_command(struct i2c_adapter *adap, uint32_t cmd, void *arg)
{
    struct i2c_cmd_arg cmd_arg;

    cmd_arg.cmd = cmd;
    cmd_arg.arg = arg;
    device_for_each_child(&adap->dev, &cmd_arg, i2c_cmd);
}

EXPORT_SYMBOL(i2c_clients_command);

/**
 * @brief I2C 核心模块初始化
 *
 * @details 实现要点：
 *          - 查询 "i2c" 别名的最大编号，必要时抬高动态总线号起点；
 *          - 注册 I2C 总线类型；
 *          - 启用兼容类时注册 "i2c-adapter" 兼容类；
 *          - 最后注册 dummy 驱动；任一步失败按相反顺序回滚。
 *
 * @return 0 表示成功，否则为总线/类/驱动注册错误码
 */

static int __init i2c_init(void)
{
    int retval;

    retval = of_alias_get_highest_id("i2c");

    down_write(&__i2c_board_lock);

    if (retval >= __i2c_first_dynamic_bus_num) {
        __i2c_first_dynamic_bus_num = retval + 1;
    }

    up_write(&__i2c_board_lock);

    retval = bus_register(&i2c_bus_type);

    if (retval) {
        return retval;
    }

#ifdef CONFIG_I2C_COMPAT
    i2c_adapter_compat_class = class_compat_register("i2c-adapter");

    if (!i2c_adapter_compat_class) {
        retval = -ENOMEM;
        goto bus_err;
    }

#endif
    retval = i2c_add_driver(&dummy_driver);

    if (retval) {
        goto class_err;
    }

    return 0;

class_err:
#ifdef CONFIG_I2C_COMPAT
    class_compat_unregister(i2c_adapter_compat_class);
bus_err:
#endif
    bus_unregister(&i2c_bus_type);
    return retval;
}

/**
 * @brief I2C 核心模块退出
 *
 * @details 依次注销 dummy 驱动、兼容类（若启用）、I2C 总线，并同步
 *          等待 tracepoint 注销完成。
 */

static void __exit i2c_exit(void)
{
    i2c_del_driver(&dummy_driver);
#ifdef CONFIG_I2C_COMPAT
    class_compat_unregister(i2c_adapter_compat_class);
#endif
    bus_unregister(&i2c_bus_type);
    tracepoint_synchronize_unregister();
}

#if 0
/* We must initialize early, because some subsystems register i2c drivers
 * in subsys_initcall() code, but are linked (and initialized) before i2c.
 */
postcore_initcall(i2c_init);
module_exit(i2c_exit);
#endif /* 0 */

/* ----------------------------------------------------
 * the functional interface to the i2c busses.
 * ----------------------------------------------------
 */

/**
 * @brief 不加锁的 I2C 消息传输
 *
 * @details 实现要点（调用者必须已持有适配器锁）：
 *          - tracepoint 启用时，逐条按读/写记录消息；
 *          - 调用 algo->master_xfer，遇 -EAGAIN（仲裁丢失）时在
 *            adap->retries 次数与 adap->timeout 时间内重试；
 *          - tracepoint 启用时再记录成功读取的消息与最终结果。
 *
 * @param[in] adap 适配器
 * @param[in] msgs 消息数组，每条消息以 START 开始，最后统一发 STOP
 * @param[in] num  消息条数
 *
 * @return 负错误码，或实际执行的消息条数
 */
int __i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    uint64_t orig_jiffies;

    int ret, try;

    /* i2c_trace_msg gets enabled when tracepoint i2c_transfer gets
     * enabled.  This is an efficient way of keeping the for-loop from
     * being executed when not needed.
     */
    if (static_key_false(&i2c_trace_msg)) {
        int i;

        for (i = 0; i < num; i++) {
            if (msgs[i].flags & I2C_M_RD) {
                trace_i2c_read(adap, &msgs[i], i);
            } else {
                trace_i2c_write(adap, &msgs[i], i);
            }
        }
    }

    /* Retry automatically on arbitration loss */
    orig_jiffies = jiffies;

    for (ret = 0, try = 0; try <= adap->retries; try++) {
        ret = adap->algo->master_xfer(adap, msgs, num);

        if (ret != -EAGAIN) {
            break;
        }

        if (time_after(jiffies, orig_jiffies + adap->timeout)) {
            break;
        }
    }

    if (static_key_false(&i2c_trace_msg)) {
        int i;

        for (i = 0; i < ret; i++) {
            if (msgs[i].flags & I2C_M_RD) {
                trace_i2c_reply(adap, &msgs[i], i);
            }
        }

        trace_i2c_result(adap, i, ret);
    }

    return ret;
}

EXPORT_SYMBOL(__i2c_transfer);

/**
 * @brief 执行一条或多条 I2C 消息
 *
 * @details 实现要点：
 *          - 适配器未实现 master_xfer 时返回 -EOPNOTSUPP；
 *          - 调试构建下先打印每条消息的方向、地址与长度；
 *          - 原子上下文或中断关闭时使用 trylock，总线忙则立即返回
 *            -EAGAIN；否则阻塞加锁；
 *          - 调用 __i2c_transfer() 后释放适配器锁。
 *
 * @param[in] adap 适配器
 * @param[in] msgs 消息数组
 * @param[in] num  消息条数
 *
 * @return 负错误码，或实际执行的消息条数
 */
int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)
{
    int ret;

    /* REVISIT the fault reporting model here is weak:
     *
     *  - When we get an error after receiving N bytes from a slave,
     *    there is no way to report "N".
     *
     *  - When we get a NAK after transmitting N bytes to a slave,
     *    there is no way to report "N" ... or to let the master
     *    continue executing the rest of this combined message, if
     *    that's the appropriate response.
     *
     *  - When for example "num" is two and we successfully complete
     *    the first message but get an error part way through the
     *    second, it's unclear whether that should be reported as
     *    one (discarding status on the second message) or errno
     *    (discarding status on the first one).
     */

    if (adap->algo->master_xfer) {
#ifdef DEBUG

        for (ret = 0; ret < num; ret++) {
            dev_dbg(
                &adap->dev,
                "master_xfer[%d] %c, addr=0x%02x, "
                "len=%d%s\n",
                ret, (msgs[ret].flags & I2C_M_RD) ? 'R' : 'W', msgs[ret].addr, msgs[ret].len, (msgs[ret].flags & I2C_M_RECV_LEN) ? "+" : "");
        }

#endif

        if (in_atomic() || irqs_disabled()) {
            ret = i2c_trylock_adapter(adap);

            if (!ret) {
                /* I2C activity is ongoing. */
                return -EAGAIN;
            }
        } else {
            i2c_lock_adapter(adap);
        }

        ret = __i2c_transfer(adap, msgs, num);
        i2c_unlock_adapter(adap);

        return ret;
    } else {
        dev_dbg(&adap->dev, "I2C level transfers not supported\n");
        return -EOPNOTSUPP;
    }
}

EXPORT_SYMBOL(i2c_transfer);

/**
 * @brief 以主发送模式发送一段数据
 *
 * @details 构造一条写消息（标志仅保留 I2C_M_TEN），调用 i2c_transfer()
 *          执行单条消息。
 *
 * @param[in] client 从设备客户端
 * @param[in] buf    待发送数据
 * @param[in] count  字节数，必须小于 64K（msg.len 为 uint16_t）
 *
 * @return 成功时返回 count，否则返回负错误码
 */
int i2c_master_send(const struct i2c_client *client, const char *buf, int count)
{
    int                 ret;
    struct i2c_adapter *adap = client->adapter;
    struct i2c_msg      msg;

    msg.addr  = client->addr;
    msg.flags = client->flags & I2C_M_TEN;
    msg.len   = count;
    msg.buf   = (uint8_t *)buf;

    ret       = i2c_transfer(adap, &msg, 1);

    /*
     * If everything went ok (i.e. 1 msg transmitted), return #bytes
     * transmitted, else error code.
     */
    return (ret == 1) ? count : ret;
}

EXPORT_SYMBOL(i2c_master_send);

/**
 * @brief 以主接收模式读取一段数据
 *
 * @details 构造一条读消息（I2C_M_TEN 加 I2C_M_RD），调用
 *          i2c_transfer() 执行单条消息。
 *
 * @param[in]  client 从设备客户端
 * @param[out] buf    接收缓冲区
 * @param[in]  count  字节数，必须小于 64K（msg.len 为 uint16_t）
 *
 * @return 成功时返回 count，否则返回负错误码
 */
int i2c_master_recv(const struct i2c_client *client, char *buf, int count)
{
    struct i2c_adapter *adap = client->adapter;
    struct i2c_msg      msg;
    int                 ret;

    msg.addr  = client->addr;
    msg.flags = client->flags & I2C_M_TEN;
    msg.flags |= I2C_M_RD;
    msg.len = count;
    msg.buf = (uint8_t *)buf;

    ret     = i2c_transfer(adap, &msg, 1);

    /*
     * If everything went ok (i.e. 1 msg received), return #bytes received,
     * else error code.
     */
    return (ret == 1) ? count : ret;
}

EXPORT_SYMBOL(i2c_master_recv);

/* ----------------------------------------------------
 * the i2c address scanning function
 * Will not work for 10-bit addresses!
 * ----------------------------------------------------
 */

/**
 * @brief 默认的地址探测方法
 *
 * @details 实现要点：
 *          - x86 且适配器属于 HWMON 类时，0x73 使用读字节数据；
 *          - 对 0x30-0x37、0x50-0x5f 之外的地址，若支持 QUICK 则用
 *            quick write 探测（这些 EEPROM 地址改用读字节，避免误写）；
 *          - 不支持 QUICK 时退回读字节；
 *          - 都不支持则告警并返回失败。
 *
 * @param[in] adap 适配器
 * @param[in] addr 待探测地址
 *
 * @return 1 表示探测成功，0 表示失败
 */
static int i2c_default_probe(struct i2c_adapter *adap, unsigned short addr)
{
    int                  err;
    union i2c_smbus_data dummy;

#ifdef CONFIG_X86

    if (addr == 0x73 && (adap->class & I2C_CLASS_HWMON) && i2c_check_functionality(adap, I2C_FUNC_SMBUS_READ_BYTE_DATA)) {
        err = i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_READ, 0, I2C_SMBUS_BYTE_DATA, &dummy);
    } else
#endif
        if (!((addr & ~0x07) == 0x30 || (addr & ~0x0f) == 0x50) && i2c_check_functionality(adap, I2C_FUNC_SMBUS_QUICK)) {
        err = i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_WRITE, 0, I2C_SMBUS_QUICK, NULL);
    } else if (i2c_check_functionality(adap, I2C_FUNC_SMBUS_READ_BYTE)) {
        err = i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_READ, 0, I2C_SMBUS_BYTE, &dummy);
    } else {
        dev_warn(&adap->dev, "No suitable probing method supported for address 0x%02X\n", addr);
        err = -EOPNOTSUPP;
    }

    return err >= 0;
}

/**
 * @brief 探测并实例化单个地址上的设备
 *
 * @details 实现要点：
 *          - 严格校验地址，非法则告警返回；
 *          - 地址已被占用时直接返回 0（不视为错误）；
 *          - 默认探测无响应返回 0；
 *          - 调用驱动 detect 回调填充板级信息，-ENODEV 视为未发现；
 *          - detect 未提供设备名则报错，否则创建客户端并挂入
 *            driver->clients；适配器标记为 DEPRECATED 时额外告警。
 *
 * @param[in] temp_client 承载目标地址的临时客户端
 * @param[in] driver      正在探测的驱动
 *
 * @return 0 表示处理完成，否则为地址校验或 detect 回调的错误码
 */

static int i2c_detect_address(struct i2c_client *temp_client, struct i2c_driver *driver)
{
    struct i2c_board_info info;
    struct i2c_adapter   *adapter = temp_client->adapter;
    int                   addr    = temp_client->addr;
    int                   err;

    /* Make sure the address is valid */
    err = i2c_check_addr_validity(addr);

    if (err) {
        dev_warn(&adapter->dev, "Invalid probe address 0x%02x\n", addr);
        return err;
    }

    /* Skip if already in use */
    if (i2c_check_addr_busy(adapter, addr)) {
        return 0;
    }

    /* Make sure there is something at this address */
    if (!i2c_default_probe(adapter, addr)) {
        return 0;
    }

    /* Finally call the custom detection function */
    memset(&info, 0, sizeof(struct i2c_board_info));
    info.addr = addr;
    err       = driver->detect(temp_client, &info);

    if (err) {
        /* -ENODEV is returned if the detection fails. We catch it
           here as this isn't an error. */
        return err == -ENODEV ? 0 : err;
    }

    /* Consistency check */
    if (info.type[0] == '\0') {
        dev_err(
            &adapter->dev,
            "%s detection function provided "
            "no name for 0x%x\n",
            driver->driver.name, addr);
    } else {
        struct i2c_client *client;

        /* Detection succeeded, instantiate the device */
        if (adapter->class & I2C_CLASS_DEPRECATED) {
            dev_warn(
                &adapter->dev,
                "This adapter will soon drop class based instantiation of devices. "
                "Please make sure client 0x%02x gets instantiated by other means. "
                "Check 'Documentation/i2c/instantiating-devices' for details.\n",
                info.addr);
        }

        dev_dbg(&adapter->dev, "Creating %s at 0x%02x\n", info.type, info.addr);
        client = i2c_new_device(adapter, &info);

        if (client) {
            list_add_tail(&client->detected, &driver->clients);
        } else {
            dev_err(&adapter->dev, "Failed creating %s at 0x%02x\n", info.type, info.addr);
        }
    }

    return 0;
}

/**
 * @brief 在一个适配器上执行驱动的地址探测
 *
 * @details 实现要点：
 *          - 驱动未提供 detect 或 address_list 时不做任何事；
 *          - 适配器已放弃 class 机制或 class 与驱动不匹配时跳过；
 *          - 分配临时客户端，遍历地址表逐个调用 i2c_detect_address()，
 *            遇错误立即停止；
 *          - 最后释放临时客户端。
 *
 * @param[in] adapter 适配器
 * @param[in] driver  驱动
 *
 * @return 0 表示成功，否则为内存分配或探测错误码
 */

static int i2c_detect(struct i2c_adapter *adapter, struct i2c_driver *driver)
{
    const unsigned short *address_list;
    struct i2c_client    *temp_client;
    int                   i, err = 0;
#if defined(DEV_DEBUG)
    int adap_id = i2c_adapter_id(adapter);
#endif

    address_list = driver->address_list;

    if (!driver->detect || !address_list) {
        return 0;
    }

    /* Warn that the adapter lost class based instantiation */
    if (adapter->class == I2C_CLASS_DEPRECATED) {
        dev_dbg(
            &adapter->dev,
            "This adapter dropped support for I2C classes and "
            "won't auto-detect %s devices anymore. If you need it, check "
            "'Documentation/i2c/instantiating-devices' for alternatives.\n",
            driver->driver.name);
        return 0;
    }

    /* Stop here if the classes do not match */
    if (!(adapter->class & driver->class)) {
        return 0;
    }

    /* Set up a temporary client to help detect callback */
    temp_client = kzalloc(sizeof(struct i2c_client), GFP_KERNEL);

    if (!temp_client) {
        return -ENOMEM;
    }

    temp_client->adapter = adapter;

    for (i = 0; address_list[i] != I2C_CLIENT_END; i += 1) {
        dev_dbg(
            &adapter->dev,
            "found normal entry for adapter %d, "
            "addr 0x%02x\n",
            adap_id, address_list[i]);
        temp_client->addr = address_list[i];
        err               = i2c_detect_address(temp_client, driver);

        if (unlikely(err)) {
            break;
        }
    }

    kfree(temp_client);
    return err;
}

/**
 * @brief 用 SMBus quick read 探测地址
 *
 * @param[in] adap 适配器
 * @param[in] addr 待探测地址
 *
 * @return 传输成功返回 1，失败返回 0
 */

int i2c_probe_func_quick_read(struct i2c_adapter *adap, unsigned short addr)
{
    return i2c_smbus_xfer(adap, addr, 0, I2C_SMBUS_READ, 0, I2C_SMBUS_QUICK, NULL) >= 0;
}

EXPORT_SYMBOL_GPL(i2c_probe_func_quick_read);

/**
 * @brief 在候选地址表中探测并创建设备
 *
 * @details 实现要点：
 *          - probe 为 NULL 时使用默认探测函数；
 *          - 依次跳过非法地址与已被占用的地址；
 *          - 第一个探测成功的地址即被采用，随后以其填充 info->addr
 *            并调用 i2c_new_device()；
 *          - 遍历到 I2C_CLIENT_END 仍未找到则返回 NULL。
 *
 * @param[in] adap      适配器
 * @param[in,out] info  设备描述，成功时 addr 被改写为探测到的地址
 * @param[in] addr_list 以 I2C_CLIENT_END 结尾的候选地址表
 * @param[in] probe     自定义探测函数，NULL 表示使用默认实现
 *
 * @return 新客户端指针，未探测到设备时返回 NULL
 */

struct i2c_client *i2c_new_probed_device(
    struct i2c_adapter *adap, struct i2c_board_info *info, unsigned short const *addr_list, int (*probe)(struct i2c_adapter *, unsigned short addr))
{
    int i;

    if (!probe) {
        probe = i2c_default_probe;
    }

    for (i = 0; addr_list[i] != I2C_CLIENT_END; i++) {
        /* Check address validity */
        if (i2c_check_addr_validity(addr_list[i]) < 0) {
            dev_warn(
                &adap->dev,
                "Invalid 7-bit address "
                "0x%02x\n",
                addr_list[i]);
            continue;
        }

        /* Check address availability */
        if (i2c_check_addr_busy(adap, addr_list[i])) {
            dev_dbg(
                &adap->dev,
                "Address 0x%02x already in "
                "use, not probing\n",
                addr_list[i]);
            continue;
        }

        /* Test address responsiveness */
        if (probe(adap, addr_list[i])) {
            break;
        }
    }

    if (addr_list[i] == I2C_CLIENT_END) {
        dev_dbg(&adap->dev, "Probing failed, no device found\n");
        return NULL;
    }

    info->addr = addr_list[i];
    return i2c_new_device(adap, info);
}

EXPORT_SYMBOL_GPL(i2c_new_probed_device);

/**
 * @brief 按编号获取 I2C 适配器并增加其模块引用
 *
 * @details 在 core_lock 下从 idr 查找适配器，并对 owner 调用
 *          try_module_get()；取引用失败时返回 NULL。
 *
 * @param[in] nr 适配器编号
 *
 * @return 适配器指针，不存在或取引用失败时为 NULL
 */

struct i2c_adapter *i2c_get_adapter(int nr)
{
    struct i2c_adapter *adapter;

    mutex_lock(&core_lock);
    adapter = idr_find(&i2c_adapter_idr, nr);

    if (adapter && !try_module_get(adapter->owner)) {
        adapter = NULL;
    }

    mutex_unlock(&core_lock);
    return adapter;
}

EXPORT_SYMBOL(i2c_get_adapter);

/**
 * @brief 释放 i2c_get_adapter() 取得的模块引用
 *
 * @param[in] adap 适配器，可为 NULL
 */

void i2c_put_adapter(struct i2c_adapter *adap)
{
    if (adap) {
        module_put(adap->owner);
    }
}

EXPORT_SYMBOL(i2c_put_adapter);

/* The SMBus parts */

#define POLY (0x1070U << 3)

/**
 * @brief 计算 8 位 CRC
 *
 * @details 以 POLY（0x1070 << 3）为多项式，对 16 位输入迭代 8 次，
 *          每次最高位为 1 时异或多项式，最后取高 8 位。
 *
 * @param[in] data 待计算数据
 *
 * @return CRC8 结果
 */

static uint8_t crc8(uint16_t data)
{
    int i;

    for (i = 0; i < 8; i++) {
        if (data & 0x8000) {
            data = data ^ POLY;
        }

        data = data << 1;
    }

    return (uint8_t)(data >> 8);
}

/**
 * @brief 对字节数组增量计算 SMBus PEC
 *
 * @details 对每个字节执行 crc = crc8((crc ^ byte) << 8)，支持在已有
 *          CRC 基础上继续累加。
 *
 * @param[in] crc   初始 CRC
 * @param[in] p     数据缓冲区
 * @param[in] count 字节数
 *
 * @return 更新后的 CRC
 */
static uint8_t i2c_smbus_pec(uint8_t crc, uint8_t *p, size_t count)
{
    int i;

    for (i = 0; i < count; i++) {
        crc = crc8((crc ^ p[i]) << 8);
    }

    return crc;
}

/**
 * @brief 计算一条 I2C 消息的 PEC
 *
 * @details 先按 (addr << 1) | 读标志 计算地址字节的 CRC，再累加消息
 *          数据缓冲区中的 msg->len 个字节。
 *
 * @param[in] pec 初始 PEC（写后读场景传入写阶段的中间值）
 * @param[in] msg 消息
 *
 * @return 计算出的 PEC
 */
static uint8_t i2c_smbus_msg_pec(uint8_t pec, struct i2c_msg *msg)
{
    /* The address will be sent first */
    uint8_t addr = (msg->addr << 1) | !!(msg->flags & I2C_M_RD);
    pec          = i2c_smbus_pec(pec, &addr, 1);

    /* The data buffer follows */
    return i2c_smbus_pec(pec, msg->buf, msg->len);
}

/**
 * @brief 在消息末尾追加 PEC 字节
 *
 * @details 把计算出的 PEC 写入 buf[len]，并把消息长度加 1。
 *
 * @param[in,out] msg 只写消息，缓冲区需预留一个字节
 */
static inline void i2c_smbus_add_pec(struct i2c_msg *msg)
{
    msg->buf[msg->len] = i2c_smbus_msg_pec(0, msg);
    msg->len++;
}

/* Return <0 on CRC error
   If there was a write before this read (most cases) we need to take the
   partial CRC from the write part into account.
   Note that this function does modify the message (we need to decrease the
   message length to hide the CRC byte from the caller). */
/**
 * @brief 校验消息末尾的 PEC
 *
 * @details 先把消息长度减 1 以隐藏 PEC 字节，再按剩余内容重新计算
 *          PEC 并与缓冲区最后一个字节比较。
 *
 * @param[in]     cpec 写阶段累积的中间 PEC
 * @param[in,out] msg  读消息，长度会被就地减 1
 *
 * @return 0 表示校验通过，-EBADMSG 表示不匹配
 */

static int i2c_smbus_check_pec(uint8_t cpec, struct i2c_msg *msg)
{
    uint8_t rpec = msg->buf[--msg->len];
    cpec         = i2c_smbus_msg_pec(cpec, msg);

    if (rpec != cpec) {
        pr_debug("i2c-core: Bad PEC 0x%02x vs. 0x%02x\n", rpec, cpec);
        return -EBADMSG;
    }

    return 0;
}

/**
 * @brief 执行 SMBus "receive byte" 协议
 *
 * @param[in] client 客户端
 *
 * @return 读到的字节，失败时为负错误码
 */
int32_t i2c_smbus_read_byte(const struct i2c_client *client)
{
    union i2c_smbus_data data;
    int                  status;

    status = i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_READ, 0, I2C_SMBUS_BYTE, &data);
    return (status < 0) ? status : data.byte;
}

EXPORT_SYMBOL(i2c_smbus_read_byte);

/**
 * @brief 执行 SMBus "send byte" 协议
 *
 * @param[in] client 客户端
 * @param[in] value  要发送的字节（作为 command 字段）
 *
 * @return 0 表示成功，否则为负错误码
 */
int32_t i2c_smbus_write_byte(const struct i2c_client *client, uint8_t value)
{
    return i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_WRITE, value, I2C_SMBUS_BYTE, NULL);
}

EXPORT_SYMBOL(i2c_smbus_write_byte);

/**
 * @brief 执行 SMBus "read byte" 协议
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 *
 * @return 读到的数据字节，失败时为负错误码
 */
int32_t i2c_smbus_read_byte_data(const struct i2c_client *client, uint8_t command)
{
    union i2c_smbus_data data;
    int                  status;

    status = i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_READ, command, I2C_SMBUS_BYTE_DATA, &data);
    return (status < 0) ? status : data.byte;
}

EXPORT_SYMBOL(i2c_smbus_read_byte_data);

/**
 * @brief 执行 SMBus "write byte" 协议
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 * @param[in] value   要写入的数据字节
 *
 * @return 0 表示成功，否则为负错误码
 */
int32_t i2c_smbus_write_byte_data(const struct i2c_client *client, uint8_t command, uint8_t value)
{
    union i2c_smbus_data data;
    data.byte = value;
    return i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_WRITE, command, I2C_SMBUS_BYTE_DATA, &data);
}

EXPORT_SYMBOL(i2c_smbus_write_byte_data);

/**
 * @brief 执行 SMBus "read word" 协议
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 *
 * @return 读到的 16 位字，失败时为负错误码
 */
int32_t i2c_smbus_read_word_data(const struct i2c_client *client, uint8_t command)
{
    union i2c_smbus_data data;
    int                  status;

    status = i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_READ, command, I2C_SMBUS_WORD_DATA, &data);
    return (status < 0) ? status : data.word;
}

EXPORT_SYMBOL(i2c_smbus_read_word_data);

/**
 * @brief 执行 SMBus "write word" 协议
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 * @param[in] value   要写入的 16 位字
 *
 * @return 0 表示成功，否则为负错误码
 */
int32_t i2c_smbus_write_word_data(const struct i2c_client *client, uint8_t command, uint16_t value)
{
    union i2c_smbus_data data;
    data.word = value;
    return i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_WRITE, command, I2C_SMBUS_WORD_DATA, &data);
}

EXPORT_SYMBOL(i2c_smbus_write_word_data);

/**
 * @brief 执行 SMBus "block read" 协议
 *
 * @details 传输成功后把 data.block[1..] 处 data.block[0] 个字节复制到
 *          values，并返回块长度。
 *
 * @param[in]  client  客户端
 * @param[in]  command 从设备解释的命令字节
 * @param[out] values  输出缓冲区，至少能容纳 32 字节
 *
 * @return 读到的数据字节数，失败时为负错误码
 */
int32_t i2c_smbus_read_block_data(const struct i2c_client *client, uint8_t command, uint8_t *values)
{
    union i2c_smbus_data data;
    int                  status;

    status = i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_READ, command, I2C_SMBUS_BLOCK_DATA, &data);

    if (status) {
        return status;
    }

    memcpy(values, &data.block[1], data.block[0]);
    return data.block[0];
}

EXPORT_SYMBOL(i2c_smbus_read_block_data);

/**
 * @brief 执行 SMBus "block write" 协议
 *
 * @details 长度超过 I2C_SMBUS_BLOCK_MAX 时截断；block[0] 记录长度，
 *          数据依次复制到 block[1..] 后发起传输。
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 * @param[in] length  数据块长度
 * @param[in] values  待写入数据
 *
 * @return 0 表示成功，否则为负错误码
 */
int32_t i2c_smbus_write_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, const uint8_t *values)
{
    union i2c_smbus_data data;

    if (length > I2C_SMBUS_BLOCK_MAX) {
        length = I2C_SMBUS_BLOCK_MAX;
    }

    data.block[0] = length;
    memcpy(&data.block[1], values, length);
    return i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_WRITE, command, I2C_SMBUS_BLOCK_DATA, &data);
}

EXPORT_SYMBOL(i2c_smbus_write_block_data);

/**
 * @brief 执行 I2C 块读（非 SMBus 块长度编码）
 *
 * @details 长度先截断到 I2C_SMBUS_BLOCK_MAX 并写入 block[0] 作为读取
 *          字节数；成功后把 block[1..] 的数据复制到 values，返回实际
 *          读取的字节数。
 *
 * @param[in]  client  客户端
 * @param[in]  command 从设备解释的命令字节
 * @param[in]  length  期望读取的字节数
 * @param[out] values  输出缓冲区
 *
 * @return 实际读取字节数，失败时为负错误码
 */
int32_t i2c_smbus_read_i2c_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, uint8_t *values)
{
    union i2c_smbus_data data;
    int                  status;

    if (length > I2C_SMBUS_BLOCK_MAX) {
        length = I2C_SMBUS_BLOCK_MAX;
    }

    data.block[0] = length;
    status        = i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_READ, command, I2C_SMBUS_I2C_BLOCK_DATA, &data);

    if (status < 0) {
        return status;
    }

    memcpy(values, &data.block[1], data.block[0]);
    return data.block[0];
}

EXPORT_SYMBOL(i2c_smbus_read_i2c_block_data);

/**
 * @brief 执行 I2C 块写（非 SMBus 块长度编码）
 *
 * @details 长度截断到 I2C_SMBUS_BLOCK_MAX 并写入 block[0]，数据复制到
 *          block[1..] 后发起传输。
 *
 * @param[in] client  客户端
 * @param[in] command 从设备解释的命令字节
 * @param[in] length  数据块长度
 * @param[in] values  待写入数据
 *
 * @return 0 表示成功，否则为负错误码
 */

int32_t i2c_smbus_write_i2c_block_data(const struct i2c_client *client, uint8_t command, uint8_t length, const uint8_t *values)
{
    union i2c_smbus_data data;

    if (length > I2C_SMBUS_BLOCK_MAX) {
        length = I2C_SMBUS_BLOCK_MAX;
    }

    data.block[0] = length;
    memcpy(data.block + 1, values, length);
    return i2c_smbus_xfer(client->adapter, client->addr, client->flags, I2C_SMBUS_WRITE, command, I2C_SMBUS_I2C_BLOCK_DATA, &data);
}

EXPORT_SYMBOL(i2c_smbus_write_i2c_block_data);

/* Simulate a SMBus command using the i2c protocol
   No checking of parameters is done!  */
/**
 * @brief 用普通 I2C 消息模拟 SMBus 协议
 *
 * @details 实现要点：
 *          - 默认按“先写命令字节、再读数据”准备两条消息，写操作只用
 *            一条；随后按协议调整长度与标志：QUICK 不带数据，BYTE 读
 *            只需一条读消息，BYTE/WORD_DATA 区分读写长度，PROC_CALL 与
 *            BLOCK_PROC_CALL 使用两条消息，BLOCK_DATA 读用 I2C_M_RECV_LEN
 *            由底层驱动补充长度，I2C_BLOCK_DATA 使用显式长度；
 *          - 写协议会检查块长度上限，越界返回 -EINVAL，未知协议返回
 *            -EOPNOTSUPP；
 *          - 若客户端启用 I2C_CLIENT_PEC 且协议支持，写消息追加 PEC，
 *            写后读场景保留中间 PEC，最后一条读消息预留 PEC 字节并在
 *            传输后校验；
 *          - 读操作按协议把接收缓冲区内容回填到 data。
 *
 * @param[in]     adapter   适配器
 * @param[in]     addr      从设备地址
 * @param[in]     flags     客户端标志
 * @param[in]     read_write I2C_SMBUS_READ 或 I2C_SMBUS_WRITE
 * @param[in]     command   命令字节
 * @param[in]     size      SMBus 协议类型
 * @param[in,out] data      读写数据
 *
 * @return 0 表示成功，否则为负错误码
 */

static int32_t i2c_smbus_xfer_emulated(
    struct i2c_adapter *adapter, uint16_t addr, unsigned short flags, char read_write, uint8_t command, int size, union i2c_smbus_data *data)
{
    /* So we need to generate a series of msgs. In the case of writing, we
      need to use only one message; when reading, we need two. We initialize
      most things with sane defaults, to keep the code below somewhat
      simpler. */
    unsigned char  msgbuf0[I2C_SMBUS_BLOCK_MAX + 3];
    unsigned char  msgbuf1[I2C_SMBUS_BLOCK_MAX + 2];
    int            num = read_write == I2C_SMBUS_READ ? 2 : 1;
    int            i;
    uint8_t        partial_pec = 0;
    int            status;
    struct i2c_msg msg[2] = {
        {
         .addr  = addr,
         .flags = flags,
         .len   = 1,
         .buf   = msgbuf0,
         },
        {
         .addr  = addr,
         .flags = flags | I2C_M_RD,
         .len   = 0,
         .buf   = msgbuf1,
         },
    };

    msgbuf0[0] = command;

    switch (size) {
        case I2C_SMBUS_QUICK:
            msg[0].len   = 0;
            /* Special case: The read/write field is used as data */
            msg[0].flags = flags | (read_write == I2C_SMBUS_READ ? I2C_M_RD : 0);
            num          = 1;
            break;

        case I2C_SMBUS_BYTE:
            if (read_write == I2C_SMBUS_READ) {
                /* Special case: only a read! */
                msg[0].flags = I2C_M_RD | flags;
                num          = 1;
            }

            break;

        case I2C_SMBUS_BYTE_DATA:
            if (read_write == I2C_SMBUS_READ) {
                msg[1].len = 1;
            } else {
                msg[0].len = 2;
                msgbuf0[1] = data->byte;
            }

            break;

        case I2C_SMBUS_WORD_DATA:
            if (read_write == I2C_SMBUS_READ) {
                msg[1].len = 2;
            } else {
                msg[0].len = 3;
                msgbuf0[1] = data->word & 0xff;
                msgbuf0[2] = data->word >> 8;
            }

            break;

        case I2C_SMBUS_PROC_CALL:
            num        = 2; /* Special case */
            read_write = I2C_SMBUS_READ;
            msg[0].len = 3;
            msg[1].len = 2;
            msgbuf0[1] = data->word & 0xff;
            msgbuf0[2] = data->word >> 8;
            break;

        case I2C_SMBUS_BLOCK_DATA:
            if (read_write == I2C_SMBUS_READ) {
                msg[1].flags |= I2C_M_RECV_LEN;
                msg[1].len = 1; /* block length will be added by
                                           the underlying bus driver */
            } else {
                msg[0].len = data->block[0] + 2;

                if (msg[0].len > I2C_SMBUS_BLOCK_MAX + 2) {
                    dev_err(&adapter->dev, "Invalid block write size %d\n", data->block[0]);
                    return -EINVAL;
                }

                for (i = 1; i < msg[0].len; i++) {
                    msgbuf0[i] = data->block[i - 1];
                }
            }

            break;

        case I2C_SMBUS_BLOCK_PROC_CALL:
            num        = 2; /* Another special case */
            read_write = I2C_SMBUS_READ;

            if (data->block[0] > I2C_SMBUS_BLOCK_MAX) {
                dev_err(&adapter->dev, "Invalid block write size %d\n", data->block[0]);
                return -EINVAL;
            }

            msg[0].len = data->block[0] + 2;

            for (i = 1; i < msg[0].len; i++) {
                msgbuf0[i] = data->block[i - 1];
            }

            msg[1].flags |= I2C_M_RECV_LEN;
            msg[1].len = 1; /* block length will be added by
                                       the underlying bus driver */
            break;

        case I2C_SMBUS_I2C_BLOCK_DATA:
            if (read_write == I2C_SMBUS_READ) {
                msg[1].len = data->block[0];
            } else {
                msg[0].len = data->block[0] + 1;

                if (msg[0].len > I2C_SMBUS_BLOCK_MAX + 1) {
                    dev_err(&adapter->dev, "Invalid block write size %d\n", data->block[0]);
                    return -EINVAL;
                }

                for (i = 1; i <= data->block[0]; i++) {
                    msgbuf0[i] = data->block[i];
                }
            }

            break;

        default:
            dev_err(&adapter->dev, "Unsupported transaction %d\n", size);
            return -EOPNOTSUPP;
    }

    i = ((flags & I2C_CLIENT_PEC) && size != I2C_SMBUS_QUICK && size != I2C_SMBUS_I2C_BLOCK_DATA);

    if (i) {
        /* Compute PEC if first message is a write */
        if (!(msg[0].flags & I2C_M_RD)) {
            if (num == 1) { /* Write only */
                i2c_smbus_add_pec(&msg[0]);
            } else {        /* Write followed by read */
                partial_pec = i2c_smbus_msg_pec(0, &msg[0]);
            }
        }

        /* Ask for PEC if last message is a read */
        if (msg[num - 1].flags & I2C_M_RD) {
            msg[num - 1].len++;
        }
    }

    status = i2c_transfer(adapter, msg, num);

    if (status < 0) {
        return status;
    }

    /* Check PEC if last message is a read */
    if (i && (msg[num - 1].flags & I2C_M_RD)) {
        status = i2c_smbus_check_pec(partial_pec, &msg[num - 1]);

        if (status < 0) {
            return status;
        }
    }

    if (read_write == I2C_SMBUS_READ) {
        switch (size) {
            case I2C_SMBUS_BYTE:
                data->byte = msgbuf0[0];
                break;

            case I2C_SMBUS_BYTE_DATA:
                data->byte = msgbuf1[0];
                break;

            case I2C_SMBUS_WORD_DATA:
            case I2C_SMBUS_PROC_CALL:
                data->word = msgbuf1[0] | (msgbuf1[1] << 8);
                break;

            case I2C_SMBUS_I2C_BLOCK_DATA:
                for (i = 0; i < data->block[0]; i++) {
                    data->block[i + 1] = msgbuf1[i];
                }

                break;

            case I2C_SMBUS_BLOCK_DATA:
            case I2C_SMBUS_BLOCK_PROC_CALL:
                for (i = 0; i < msgbuf1[0] + 1; i++) {
                    data->block[i] = msgbuf1[i];
                }

                break;
            default:
                break;
        }
    }

    return 0;
}

/**
 * @brief 执行 SMBus 协议操作
 *
 * @details 实现要点：
 *          - 记录读写 tracepoint，并把标志裁剪为 TEN/PEC/SCCB；
 *          - 适配器实现 smbus_xfer 时加锁调用，遇 -EAGAIN 在重试次数
 *            与超时时间内重试，然后解锁；
 *          - 原生实现返回 -EOPNOTSUPP 且适配器支持 master_xfer 时，
 *            退化为 i2c_smbus_xfer_emulated()；
 *          - 最后记录回复与结果 tracepoint。
 *
 * @param[in]     adapter    适配器
 * @param[in]     addr       从设备地址
 * @param[in]     flags      I2C_CLIENT_* 标志
 * @param[in]     read_write I2C_SMBUS_READ 或 I2C_SMBUS_WRITE
 * @param[in]     command    命令字节
 * @param[in]     protocol   SMBus 协议类型
 * @param[in,out] data       读写数据
 *
 * @return 0 表示成功，否则为负错误码
 */
int32_t i2c_smbus_xfer(
    struct i2c_adapter *adapter, uint16_t addr, unsigned short flags, char read_write, uint8_t command, int protocol, union i2c_smbus_data *data)
{
    uint64_t orig_jiffies;

    int try;

    int32_t res;

    /* If enabled, the following two tracepoints are conditional on
     * read_write and protocol.
     */
    trace_smbus_write(adapter, addr, flags, read_write, command, protocol, data);
    trace_smbus_read(adapter, addr, flags, read_write, command, protocol);

    flags &= I2C_M_TEN | I2C_CLIENT_PEC | I2C_CLIENT_SCCB;

    if (adapter->algo->smbus_xfer) {
        i2c_lock_adapter(adapter);

        /* Retry automatically on arbitration loss */
        orig_jiffies = jiffies;

        for (res = 0, try = 0; try <= adapter->retries; try++) {
            res = adapter->algo->smbus_xfer(adapter, addr, flags, read_write, command, protocol, data);

            if (res != -EAGAIN) {
                break;
            }

            if (time_after(jiffies, orig_jiffies + adapter->timeout)) {
                break;
            }
        }

        i2c_unlock_adapter(adapter);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (res != -EOPNOTSUPP || !adapter->algo->master_xfer) {
            goto trace;
        }

        /*
         * Fall back to i2c_smbus_xfer_emulated if the adapter doesn't
         * implement native support for the SMBus operation.
         */
    }

    res = i2c_smbus_xfer_emulated(adapter, addr, flags, read_write, command, protocol, data);

trace:
    /* If enabled, the reply tracepoint is conditional on read_write. */
    trace_smbus_reply(adapter, addr, flags, read_write, command, protocol, data);
    trace_smbus_result(adapter, addr, flags, read_write, command, protocol, res);

    return res;
}

EXPORT_SYMBOL(i2c_smbus_xfer);

#if 0
MODULE_AUTHOR("Simon G. Vogl <simon@tk.uni-linz.ac.at>");
MODULE_DESCRIPTION("I2C-Bus main module");
MODULE_LICENSE("GPL");
#endif /* 0 */

VMM_DECLARE_MODULE("I2C-Bus main module", "Jimmy Durand Wesolowski", "GPL", I2C_IPRIORITY, i2c_init, i2c_exit);
