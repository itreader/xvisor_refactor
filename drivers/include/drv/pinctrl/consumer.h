/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file consumer.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Consumer interface the pin control subsystem
 *
 * Adapted from linux/include/linux/pinctrl/consumer.h
 *
 * Copyright (C) 2012 ST-Ericsson SA
 * Written on behalf of Linaro for ST-Ericsson
 * Based on bits of regulator core, gpio core and clk core
 *
 * Author: Linus Walleij <linus.walleij@linaro.org>
 *
 * The original source is licensed under GPL.
 */
#ifndef __PINCTRL_CONSUMER_H__
#define __PINCTRL_CONSUMER_H__

#include <drv/pinctrl/pinctrl-state.h>
#include <libs/list.h>
#include <vmm_device_driver.h>
#include <vmm_error.h>

/* This struct is private to the core and should be regarded as a cookie */
struct pinctrl;
struct pinctrl_state;
struct vmm_device;
typedef struct vmm_device vmm_device_t;

#ifdef CONFIG_PINCTRL

/* External interface to pin control */
/**
 * @brief 申请把一个 gpio 用作普通 GPIO 功能（声明，转接 pinctrl 核心）
 * @details 实现在 drivers/pinctrl/core.c：先定位引脚控制器与 GPIO 范围，
 *          未命中但判定同片 gpio_chip 已有后端时放行返回 0，否则返回
 *          延迟探测错误；命中后持控制器互斥锁，把 gpio 号换成本地引脚号
 *          并登记复用占用。宏 CONFIG_PINCTRL 关闭时改走恒返回 0 的退化桩。
 * @param[in] gpio GPIO 编号空间里的脚号
 * @return 成功或无需后端返回 0，失败返回负错误码
 */
extern int  pinctrl_gpio_request(unsigned gpio);
/**
 * @brief 释放一个当前用作 GPIO 的引脚（声明，转接 pinctrl 核心）
 * @details 与 pinctrl_gpio_request() 成对；核心实现里找不到范围时直接返回，
 *          命中后持锁递减占用计数。宏 CONFIG_PINCTRL 关闭时退化桩是空函数体。
 * @param[in] gpio GPIO 编号空间里的脚号
 */
extern void pinctrl_gpio_free(unsigned gpio);
/**
 * @brief 请求把某个 gpio 切为输入方向（声明，转接 pinctrl 核心）
 * @param[in] gpio GPIO 编号空间里的脚号
 * @return 成功返回 0，失败返回负错误码；宏 CONFIG_PINCTRL 关闭时退化桩恒返回 0
 */
extern int  pinctrl_gpio_direction_input(unsigned gpio);
/**
 * @brief 请求把某个 gpio 切为输出方向（声明，转接 pinctrl 核心）
 * @param[in] gpio GPIO 编号空间里的脚号
 * @return 成功返回 0，失败返回负错误码；宏 CONFIG_PINCTRL 关闭时退化桩恒返回 0
 */
extern int  pinctrl_gpio_direction_output(unsigned gpio);
/**
 * @brief 给用作 GPIO 的引脚下发一条 pinconf 配置（声明，转接 pinctrl 核心）
 * @details 核心实现把单条配置打包成长度为一的数组，持锁交给 pinconf 层写入硬件。
 * @param[in] gpio   GPIO 编号空间里的脚号
 * @param[in] config 64 位配置编码，格式由控制器与 pinconf 约定
 * @return 成功返回 0，失败返回负错误码；宏 CONFIG_PINCTRL 关闭时退化桩恒返回 0
 */
extern int  pinctrl_gpio_set_config(unsigned gpio, uint64_t config);

/**
 * @brief 取得设备的 pinctrl 句柄（声明，转接 pinctrl 核心）
 * @details 核心实现：设备为空返回负 EINVAL 的错误指针；已有句柄则引用计数加一
 *          后复用，否则展开映射新建。返回句柄须由 pinctrl_put() 成对归还。
 *          宏 CONFIG_PINCTRL 关闭时退化桩恒返回空指针。
 * @param[in] dev 需要引脚控制句柄的设备
 * @return 成功返回句柄，失败返回错误指针；退化桩恒返回空指针
 */
extern struct pinctrl       *pinctrl_get(vmm_device_t *dev);
/**
 * @brief 归还 pinctrl_get() 取得的句柄（声明，转接 pinctrl 核心）
 * @details 核心实现只做引用计数减一，归零时拆除状态、设置项与设备树映射；
 *          不判空也不校验归属，devm_pinctrl_get() 取得的句柄应改用
 *          devm_pinctrl_put() 提前归还。宏 CONFIG_PINCTRL 关闭时退化桩是空函数体。
 * @param[in] p 待归还的句柄
 */
extern void                  pinctrl_put(struct pinctrl *p);
/**
 * @brief 在句柄的状态链表里按名字查找状态（声明，转接 pinctrl 核心）
 * @details 核心实现精确匹配名字；查不到时若平台允许伪造则新建同名空状态，
 *          否则返回负 ENODEV 的错误指针，调用方须用 VMM_IS_ERR 判定。
 *          宏 CONFIG_PINCTRL 关闭时退化桩恒返回空指针。
 * @param[in] p    pinctrl 句柄
 * @param[in] name 状态名称字符串，例如 default、sleep
 * @return 命中或伪造成功返回状态指针；退化桩恒返回空指针
 */
extern struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name);
/**
 * @brief 把一个 pinctrl 状态真正写到硬件（声明，转接 pinctrl 核心）
 * @details 核心实现：与当前状态相同则直接返回 0；否则先解除旧状态的复用占用，
 *          再逐条应用新状态设置项，失败时回退已应用的复用并尝试恢复旧状态。
 *          宏 CONFIG_PINCTRL 关闭时退化桩恒返回 0。
 * @param[in] p 句柄
 * @param[in] s 要选中的状态
 * @return 成功返回 0，失败返回负错误码；退化桩恒返回 0
 */
extern int                   pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *s);

/**
 * @brief 资源托管版 pinctrl_get()（声明，转接 pinctrl 核心）
 * @details 核心实现为句柄指针分配设备资源记录，设备卸载时自动 pinctrl_put；
 *          提前归还须用 devm_pinctrl_put()，不要用普通 pinctrl_put()。
 *          宏 CONFIG_PINCTRL 关闭时退化桩恒返回空指针且不登记资源。
 * @param[in] dev 需要引脚控制句柄的设备
 * @return 成功返回句柄，失败返回错误指针；退化桩恒返回空指针
 */
extern struct pinctrl *devm_pinctrl_get(vmm_device_t *dev);
/**
 * @brief 提前归还 devm_pinctrl_get() 取得的句柄（声明，转接 pinctrl 核心）
 * @details 核心实现经设备资源匹配找到记录并触发释放回调，连同记录一起归还；
 *          归还普通 pinctrl_get() 句柄请仍用 pinctrl_put()。
 *          宏 CONFIG_PINCTRL 关闭时退化桩是空函数体。
 * @param[in] p 之前由 devm_pinctrl_get() 取得的句柄
 */
extern void            devm_pinctrl_put(struct pinctrl *p);

#ifdef CONFIG_PM
/**
 * @brief 电源管理路径上切回 default 状态（声明，转接 pinctrl 核心）
 * @details 仅在宏 CONFIG_PINCTRL 与 CONFIG_PM 同时开启时是本声明；核心实现里
 *          设备未挂引脚信息返回 0，缓存的 default 状态为错误指针时静默返回 0，
 *          合法则执行 pinctrl_select_state 并在失败时打印错误。
 *          CONFIG_PM 关闭时改走恒返回 0 的内联桩。
 * @param[in] dev 目标设备
 * @return 成功或无需切换返回 0，切换失败返回负错误码
 */
extern int pinctrl_pm_select_default_state(vmm_device_t *dev);
/**
 * @brief 电源管理路径上切到 sleep 状态（声明，转接 pinctrl 核心）
 * @details 流程与 default 版相同，操作的是设备引脚信息里缓存的 sleep 状态。
 * @param[in] dev 目标设备
 * @return 成功或无需切换返回 0，切换失败返回负错误码
 */
extern int pinctrl_pm_select_sleep_state(vmm_device_t *dev);
/**
 * @brief 电源管理路径上切到 idle 状态（声明，转接 pinctrl 核心）
 * @details 流程与 default 版相同，操作的是设备引脚信息里缓存的 idle 状态。
 * @param[in] dev 目标设备
 * @return 成功或无需切换返回 0，切换失败返回负错误码
 */
extern int pinctrl_pm_select_idle_state(vmm_device_t *dev);
#else
/**
 * @brief pinctrl_pm_select_default_state 的内联桩
 * @details 宏 CONFIG_PINCTRL 开启但 CONFIG_PM 关闭时启用：不做任何切换，
 *          参数未使用，恒返回 0。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_default_state(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief pinctrl_pm_select_sleep_state 的内联桩
 * @details 宏 CONFIG_PINCTRL 开启但 CONFIG_PM 关闭时启用：不做任何切换，
 *          参数未使用，恒返回 0。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_sleep_state(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief pinctrl_pm_select_idle_state 的内联桩
 * @details 宏 CONFIG_PINCTRL 开启但 CONFIG_PM 关闭时启用：不做任何切换，
 *          参数未使用，恒返回 0。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_idle_state(vmm_device_t *dev)
{
    return 0;
}
#endif

#else  /* !CONFIG_PINCTRL */

/**
 * @brief pinctrl_gpio_request 的退化桩：恒返回 0
 * @param[in] gpio 脚号，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_gpio_request(unsigned gpio)
{
    return 0;
}

/**
 * @brief pinctrl_gpio_free 的退化桩：空函数体
 * @param[in] gpio 脚号，桩内未使用
 */
static inline void pinctrl_gpio_free(unsigned gpio) {}

/**
 * @brief pinctrl_gpio_direction_input 的退化桩：恒返回 0
 * @param[in] gpio 脚号，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_gpio_direction_input(unsigned gpio)
{
    return 0;
}

/**
 * @brief pinctrl_gpio_direction_output 的退化桩：恒返回 0
 * @param[in] gpio 脚号，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_gpio_direction_output(unsigned gpio)
{
    return 0;
}

/**
 * @brief pinctrl_gpio_set_config 的退化桩：恒返回 0
 * @param[in] gpio   脚号，桩内未使用
 * @param[in] config 配置编码，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_gpio_set_config(unsigned gpio, uint64_t config)
{
    return 0;
}

/**
 * @brief pinctrl_get 的退化桩：恒返回空指针
 * @details 没有建立句柄也没有引用计数，配套的 pinctrl_put 桩同样是空操作，
 *          因此不存在资源归属问题。
 * @param[in] dev 设备，桩内未使用
 * @return 恒返回空指针
 */
static inline struct pinctrl *pinctrl_get(vmm_device_t *dev)
{
    return NULL;
}

/**
 * @brief pinctrl_put 的退化桩：空函数体
 * @param[in] p 句柄，桩内未使用
 */
static inline void pinctrl_put(struct pinctrl *p) {}

/**
 * @brief pinctrl_lookup_state 的退化桩：恒返回空指针
 * @details 返回空而非错误指针：只用 VMM_IS_ERR 判错的调用方会把空指针当作
 *          合法状态继续传给 pinctrl_select_state（其桩也返回 0）。
 * @param[in] p    句柄，桩内未使用
 * @param[in] name 状态名，桩内未使用
 * @return 恒返回空指针
 */
static inline struct pinctrl_state *pinctrl_lookup_state(struct pinctrl *p, const char *name)
{
    return NULL;
}

/**
 * @brief pinctrl_select_state 的退化桩：恒返回 0
 * @param[in] p 句柄，桩内未使用
 * @param[in] s 状态，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_select_state(struct pinctrl *p, struct pinctrl_state *s)
{
    return 0;
}

/**
 * @brief devm_pinctrl_get 的退化桩：恒返回空指针
 * @details 不向设备登记资源记录，卸载时也就没有自动释放动作。
 * @param[in] dev 设备，桩内未使用
 * @return 恒返回空指针
 */
static inline struct pinctrl *devm_pinctrl_get(vmm_device_t *dev)
{
    return NULL;
}

/**
 * @brief devm_pinctrl_put 的退化桩：空函数体
 * @param[in] p 句柄，桩内未使用
 */
static inline void devm_pinctrl_put(struct pinctrl *p) {}

/**
 * @brief pinctrl_pm_select_default_state 的退化桩：恒返回 0
 * @details 宏 CONFIG_PINCTRL 关闭时启用：没有引脚核心，也就不做任何切换。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_default_state(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief pinctrl_pm_select_sleep_state 的退化桩：恒返回 0
 * @details 宏 CONFIG_PINCTRL 关闭时启用：没有引脚核心，也就不做任何切换。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_sleep_state(vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief pinctrl_pm_select_idle_state 的退化桩：恒返回 0
 * @details 宏 CONFIG_PINCTRL 关闭时启用：没有引脚核心，也就不做任何切换。
 * @param[in] dev 目标设备，桩内未使用
 * @return 恒返回 0
 */
static inline int pinctrl_pm_select_idle_state(vmm_device_t *dev)
{
    return 0;
}

#endif /* CONFIG_PINCTRL */

/**
 * @brief 一步完成取句柄、查状态、选状态
 * @details 先 pinctrl_get()，句柄为错误指针时原样带出；再
 *          pinctrl_lookup_state()，失败时先 pinctrl_put() 归还句柄，再用
 *          VMM_ERR_RR_CAST 把状态里的错误指针转换为返回值；随后
 *          pinctrl_select_state()，返回值小于 0 时同样先归还句柄再以
 *          VMM_ERR_RR_PTR 打包错误指针；全部成功返回句柄。
 *          宏 CONFIG_PINCTRL 关闭时三步桩分别返回空指针、空指针、零，
 *          VMM_IS_ERR 对空指针判假，因此本函数返回空指针。
 *          成功返回的句柄仍归调用方持有，须自行 pinctrl_put() 归还
 *          （托管版见 devm_pinctrl_get_select()）。
 * @param[in] dev  设备
 * @param[in] name 状态名称字符串
 * @return 成功返回 pinctrl 句柄；失败返回错误指针，退化桩下返回空指针
 */
static inline struct pinctrl *pinctrl_get_select(vmm_device_t *dev, const char *name)
{
    struct pinctrl       *p;
    struct pinctrl_state *s;
    int                   ret;

    p = pinctrl_get(dev);

    if (VMM_IS_ERR(p)) {
        return p;
    }

    s = pinctrl_lookup_state(p, name);

    if (VMM_IS_ERR(s)) {
        pinctrl_put(p);
        return VMM_ERR_RR_CAST(s);
    }

    ret = pinctrl_select_state(p, s);

    if (ret < 0) {
        pinctrl_put(p);
        return VMM_ERR_RR_PTR(ret);
    }

    return p;
}

/**
 * @brief 取句柄并选中 default 状态
 * @details 以 PINCTRL_STATE_DEFAULT 为状态名转调 pinctrl_get_select()，
 *          资源归属与错误语义与其完全一致。
 * @param[in] dev 设备
 * @return 透传 pinctrl_get_select() 的结果
 */
static inline struct pinctrl *pinctrl_get_select_default(vmm_device_t *dev)
{
    return pinctrl_get_select(dev, PINCTRL_STATE_DEFAULT);
}

/**
 * @brief 资源托管版的一步取句柄、查状态、选状态
 * @details 流程与 pinctrl_get_select() 相同，只是获取用 devm_pinctrl_get()、
 *          中途失败回退用 devm_pinctrl_put()；成功后句柄随设备卸载自动归还，
 *          提前释放须用 devm_pinctrl_put()。宏 CONFIG_PINCTRL 关闭时
 *          各桩返回空或空指针，本函数返回空指针。
 * @param[in] dev  设备
 * @param[in] name 状态名称字符串
 * @return 成功返回句柄；失败返回错误指针，退化桩下返回空指针
 */
static inline struct pinctrl *devm_pinctrl_get_select(vmm_device_t *dev, const char *name)
{
    struct pinctrl       *p;
    struct pinctrl_state *s;
    int                   ret;

    p = devm_pinctrl_get(dev);

    if (VMM_IS_ERR(p)) {
        return p;
    }

    s = pinctrl_lookup_state(p, name);

    if (VMM_IS_ERR(s)) {
        devm_pinctrl_put(p);
        return VMM_ERR_RR_CAST(s);
    }

    ret = pinctrl_select_state(p, s);

    if (ret < 0) {
        devm_pinctrl_put(p);
        return VMM_ERR_RR_PTR(ret);
    }

    return p;
}

/**
 * @brief 托管版取句柄并选中 default 状态
 * @details 以 PINCTRL_STATE_DEFAULT 为状态名转调 devm_pinctrl_get_select()。
 * @param[in] dev 设备
 * @return 透传 devm_pinctrl_get_select() 的结果
 */
static inline struct pinctrl */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









devm_pinctrl_get_select_default(vmm_device_t *dev)
{
    return devm_pinctrl_get_select(dev, PINCTRL_STATE_DEFAULT);
}

#endif /* __PINCTRL_CONSUMER_H__ */
