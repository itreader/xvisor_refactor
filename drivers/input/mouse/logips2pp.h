/**
 * @file drivers/input/mouse/logips2pp.h
 * @brief 中文简要说明
 */
/*
 * Logitech PS/2++ mouse driver header
 *
 * Copyright (c) 2003 Vojtech Pavlik <vojtech@suse.cz>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file logips2pp.h
 * @brief Logitech PS/2++ 与 PS2T++ 私有协议扩展的内部接口
 *
 * @details PS/2++ 是罗技在标准 IMPS/2 之上扩展的协议：设备用一个"魔数敲键"序列
 *          回答自身型号与按键数，型号表 `ps2pp.c` 中的 `struct ps2pp_info` 再决定
 *          它是否支持滚轮/侧滚（smart scroll）、按压选择、滚轮按键等附加能力，
 *          数据包长度也从普通的 3 字节语义变为携带扩展按键信息的 3 字节私有格式。
 *          本头文件只暴露一个入口 `ps2pp_init()`：`CONFIG_MOUSE_PS2_LOGIPS2PP`
 *          打开时声明它（实现在 `logips2pp.c`，被 `psmouse-base.c` 作为
 *          Intellimouse 之后的附加探测步骤调用），关闭时降级为返回 `-ENOSYS` 的
 *          `static inline` 桩。
 */

#ifndef _LOGIPS2PP_H
#define _LOGIPS2PP_H

#ifdef CONFIG_MOUSE_PS2_LOGIPS2PP
/**
 * @brief 识别罗技型号并按需切换到 PS/2++ / PS2T++ 私有协议（实现在 `logips2pp.c`）
 *
 * 先用分辨率与三次等比缩放命令组成的敲键序列读回型号与按键数，在型号表中查该型号；
 * 对 Touch Pad 3 走写 RAM 解锁加使能命令，其余型号走两次魔数敲键并校验回包，以判定
 * 是否支持 smart scroll。`set_properties` 为真时登记厂商与型号，装上私有包处理回调、
 * 包长度、分辨率与断开回调，并按按键数与型号表设置附加按键能力位。
 *
 * @param[in,out] psmouse        待探测并配置的 psmouse 设备
 * @param[in]     set_properties 为真时把协议回调与能力位写入设备，为假时只做识别
 * @return 0 表示设备确实支持 PS/2++ 私有协议；-1 表示型号未知或魔数校验不通过，
 *         调用方应继续停留在标准 IMPS/2 协议上
 */
int ps2pp_init(struct psmouse *psmouse, bool set_properties);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_LOGIPS2PP` 时的空实现：私有协议恒不可用
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译罗技 PS/2++ 支持
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int ps2pp_init(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}
#endif /* CONFIG_MOUSE_PS2_LOGIPS2PP */

#endif
