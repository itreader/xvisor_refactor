/**
 * @file drivers/input/mouse/touchkit_ps2.h
 * @brief 中文简要说明
 */
/* ----------------------------------------------------------------------------
 * touchkit_ps2.h  --  Driver for eGalax TouchKit PS/2 Touchscreens
 *
 * Copyright (C) 2005 by Stefan Lucke
 * Copyright (c) 2005 Vojtech Pavlik
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file touchkit_ps2.h
 * @brief eGalax TouchKit 系列 PS/2 触摸屏扩展的内部接口
 *
 * @details TouchKit 控制器把一块电阻触摸屏挂在 PS/2 端口上，用一条自定义命令查询
 *          设备是否处于"激活"状态，识别成功后上报的是 5 字节绝对坐标包，而不是
 *          普通鼠标的 3 字节相对包，因此它作为 psmouse 的一个附加探测协议接入。
 *          `CONFIG_MOUSE_PS2_TOUCHKIT` 打开时声明唯一入口 `touchkit_ps2_detect()`
 *          （实现在 `touchkit_ps2.c`），关闭时降级为返回 `-ENOSYS` 的
 *          `static inline` 桩。
 */

#ifndef _TOUCHKIT_PS2_H
#define _TOUCHKIT_PS2_H

#ifdef CONFIG_MOUSE_PS2_TOUCHKIT
/**
 * @brief 探测设备是否为 eGalax TouchKit 触摸屏（实现在 `touchkit_ps2.c`）
 *
 * 发送带长度与前缀字符的 TouchKit 自定义命令，核对回包的命令号、参数个数与回显的
 * 激活字符；`set_properties` 为真时把设备改造成只上报绝对坐标与触摸按键的触摸屏，
 * 并装上 5 字节包处理回调。
 *
 * @param[in,out] psmouse        待探测的 psmouse 设备
 * @param[in]     set_properties 为真时登记输入能力与协议回调，为假时只做探测
 * @return 0 表示识别为 TouchKit 触摸屏；-ENODEV 表示命令失败或回包特征不匹配
 */
int touchkit_ps2_detect(struct psmouse *psmouse, bool set_properties);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_TOUCHKIT` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 TouchKit 支持
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int touchkit_ps2_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}
#endif /* CONFIG_MOUSE_PS2_TOUCHKIT */

#endif
