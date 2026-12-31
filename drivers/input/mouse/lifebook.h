/*
 * Fujitsu B-series Lifebook PS/2 TouchScreen driver
 *
 * Copyright (c) 2005 Vojtech Pavlik
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file lifebook.h
 * @brief 富士通 B 系列 Lifebook 触摸屏（LBPS/2）扩展的内部接口
 *
 * @details 这类机型把一块电阻触摸屏挂在 PS/2 辅助端口上，上报的是绝对坐标而不是
 *          相对位移，因此驱动需要在激活时撤销 psmouse 核心按普通鼠标设置好的相对
 *          事件位，改写为绝对轴与触摸按键。
 *          由于该触摸屏的识别特征与标准 Intellimouse 无法靠命令区分，驱动改用 DMI
 *          机型信息判定，模块加载时匹配一次白名单与黑名单，探测阶段只读缓存结果、
 *          不向设备发送任何命令，因此不会打扰同一端口上的普通鼠标。
 *          `CONFIG_MOUSE_PS2_LIFEBOOK` 打开时声明 `lifebook_module_init()`、
 *          `lifebook_detect()`、`lifebook_init()`（实现在配套的 lifebook 源文件中，
 *          本仓库当前未包含）；关闭时降级为空桩或返回 `-ENOSYS` 的桩。
 */

#ifndef _LIFEBOOK_H
#define _LIFEBOOK_H

#ifdef CONFIG_MOUSE_PS2_LIFEBOOK
/**
 * @brief 模块加载阶段做一次 DMI 机型匹配，把"本机是否为受支持的 Lifebook"缓存下来
 */
void lifebook_module_init(void);
/**
 * @brief 依据缓存的 DMI 判定结果确认端口后面是否为 Lifebook 触摸屏
 *
 * 只读取模块初始化阶段得到的机型判定，不向设备发送探测命令；必要时还会核对设备
 * 上报的附加能力。`set_properties` 为真时把厂商与名称登记进 `psmouse`。
 *
 * @param[in] psmouse        待探测的 psmouse 设备
 * @param[in] set_properties 为真时登记设备属性，为假时只做判定
 * @return 0 表示机型匹配、可当作 Lifebook 触摸屏使用；负的错误码表示机型不符或能力校验失败
 */
int  lifebook_detect(struct psmouse *psmouse, bool set_properties);
/**
 * @brief 把设备配置成绝对坐标触摸屏并装上 Lifebook 包处理回调
 *
 * 清除核心设置的相对事件位，填写横纵坐标范围与触摸按键，设置包长度与协议处理函数，
 * 使同一输入设备只上报绝对坐标。
 *
 * @param[in,out] psmouse 已被 `lifebook_detect()` 判定为 Lifebook 的设备
 * @return 0 表示激活成功；负的错误码表示设备能力不满足触摸屏要求
 */
int  lifebook_init(struct psmouse *psmouse);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_LIFEBOOK` 时的空实现：模块加载阶段不做任何事
 */
static inline void lifebook_module_init(void) {}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_LIFEBOOK` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Lifebook 触摸屏支持
 */
static inline int lifebook_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_LIFEBOOK` 时的空实现：激活恒失败
 *
 * @param[in] psmouse 目标 psmouse 设备，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Lifebook 触摸屏支持
 */
static inline int lifebook_init(struct psmouse *psmouse)
{
    return -ENOSYS;
}
#endif

#endif
