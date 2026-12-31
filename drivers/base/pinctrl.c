/*
 * Driver core interface to the pinctrl subsystem.
 *
 * Copyright (C) 2012 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * Based on bits of regulator core, gpio core and clk core
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * License terms: GNU General Public License (GPL) version 2
 */

#include <linux/device.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pinctrl/devinfo.h>
#include <linux/slab.h>

/**
 * @brief 在设备 probe 之前为设备绑定并激活 pinctrl 状态
 *
 * @details 实现要点：
 *          1. 用 devm_kzalloc 分配 dev_pin_info 并挂到 dev->pins；
 *          2. 通过 devm_pinctrl_get 获取 pinctrl 句柄，失败则记录调试信息并
 *             释放已分配的内存（返回 0，除非是 -EPROBE_DEFER）；
 *          3. 查找并激活 default 状态；若 default 状态不存在或激活失败，
 *             同样走 cleanup 路径释放句柄与容器；
 *          4. 仅在 CONFIG_PM 打开时额外查找可选的 sleep / idle 状态，
 *             这两个状态缺失属正常情况，只打印调试信息。
 *
 * @param[in] dev 即将 probe 的设备，其 pins 字段会被填充
 *
 * @return 成功返回 0；分配内存失败返回 -ENOMEM；pinctrl 句柄获取失败时
 *         仅在错误为 -EPROBE_DEFER 时透传该错误，其余错误统一返回 0，
 *         以便设备核心继续 probe。
 */
int pinctrl_bind_pins(struct device *dev)
{
    int                  ret;
    struct dev_pin_info *pins;

    dev->pins = devm_kzalloc(dev, sizeof(struct dev_pin_info), GFP_KERNEL);

    if (!dev->pins) {
        return -ENOMEM;
    }

    pins    = (struct dev_pin_info *)dev->pins;

    pins->p = devm_pinctrl_get(dev);

    if (IS_ERR(pins->p)) {
        dev_dbg(dev, "no pinctrl handle\n");
        ret = PTR_ERR(pins->p);
        goto cleanup_alloc;
    }

    pins->default_state = pinctrl_lookup_state(pins->p, PINCTRL_STATE_DEFAULT);

    if (IS_ERR(pins->default_state)) {
        dev_dbg(dev, "no default pinctrl state\n");
        ret = 0;
        goto cleanup_get;
    }

    ret = pinctrl_select_state(pins->p, pins->default_state);

    if (ret) {
        dev_dbg(dev, "failed to activate default pinctrl state\n");
        goto cleanup_get;
    }

#ifdef CONFIG_PM
    /*
     * If power management is enabled, we also look for the optional
     * sleep and idle pin states, with semantics as defined in
     * <linux/pinctrl/pinctrl-state.h>
     */
    pins->sleep_state = pinctrl_lookup_state(pins->p, PINCTRL_STATE_SLEEP);

    if (IS_ERR(pins->sleep_state)) {
        /* Not supplying this state is perfectly legal */
        dev_dbg(dev, "no sleep pinctrl state\n");
    }

    pins->idle_state = pinctrl_lookup_state(pins->p, PINCTRL_STATE_IDLE);

    if (IS_ERR(pins->idle_state)) {
        /* Not supplying this state is perfectly legal */
        dev_dbg(dev, "no idle pinctrl state\n");
    }

#endif

    return 0;

    /*
     * If no pinctrl handle or default state was found for this device,
     * let's explicitly free the pin container in the device, there is
     * no point in keeping it around.
     */
cleanup_get:
    devm_pinctrl_put(pins->p);
cleanup_alloc:
    devm_kfree(dev, dev->pins);
    dev->pins = NULL;

    /* Only return deferrals */
    if (ret != -EPROBE_DEFER) {
        ret = 0;
    }

    return ret;
}

/**
 * @brief 平台设备 pinctrl 绑定入口
 *
 * @details 直接转发到 pinctrl_bind_pins，供设备核心在 probe 前调用。
 *
 * @param[in] dev 待绑定的设备
 *
 * @return 与 pinctrl_bind_pins 相同：0 表示绑定成功或错误被忽略，
 *         -ENOMEM 表示内存不足，-EPROBE_DEFER 表示需要延迟 probe。
 */

int vmm_platform_pinctrl_bind(vmm_device_t *dev)
{
    return pinctrl_bind_pins(dev);
}

/**
 * @brief 平台 pinctrl 子系统初始化钩子
 *
 * @details 当前实现为空操作，仅返回成功，用于占位以保持与设备核心的
 *          初始化接口一致。
 *
 * @param[in] dev 设备指针（本实现未使用）
 *
 * @return 恒为 VMM_OK
 */

int vmm_platform_pinctrl_init(vmm_device_t *dev)
{
    return VMM_OK;
}
