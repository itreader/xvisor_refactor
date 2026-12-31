/**
 * @file drivers/input/mouse/trackpoint.h
 * @brief 中文简要说明
 */
/*
 * IBM TrackPoint PS/2 mouse driver
 *
 * Stephen Evanchik <evanchsa@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file trackpoint.h
 * @brief IBM TrackPoint 指点杆扩展的内部接口与命令、寄存器定义
 *
 * @details 本头文件把 IBM Watson 第 4 版 TrackPoint 系统文档里的私有命令集搬成
 *          常量：`TP_COMMAND` 是命令前缀，`TP_READ_ID` 配合 `TP_MAGIC_IDENT` 用于
 *          设备识别；`TP_RECALIB`、`TP_POWER_DOWN`、`TP_EXT_DEV`、`TP_EXT_BTN`、
 *          `TP_POR` 等负责重新校准、下电、外部设备与扩展按键状态查询、上电自检；
 *          `TP_SET_SOFT_TRANS`、`TP_CANCEL_SOFT_TRANS`、`TP_SET_HARD_TRANS` 操作
 *          穿透（transparency）模式；`TP_WRITE_MEM`、`TP_READ_MEM` 按 RAM 地址访问
 *          灵敏度、负惯性、速度、回弹、拖拽迟滞、最小拖拽力、Z 轴阈值与上阈值、
 *          按压时长、双击曲率等属性，`TP_DEF_*` 给出对应的上电默认值。
 *          `TP_TOGGLE` 加一组 `TP_TOGGLE_*`、`TP_MASK_*` 用于按位开关中键、外部设备、
 *          漂移补偿、突发模式、按压选择、双手操作、拖拽释放回跳与数据包来源标记等
 *          特性；`MAKE_PS2_CMD()` 把参数个数、结果长度与命令字拼成一个 PS/2 命令值。
 *          `struct trackpoint_data` 缓存可调属性以便 sysfs 与重连时回写；
 *          `CONFIG_MOUSE_PS2_TRACKPOINT` 打开时声明 `trackpoint_detect()`（实现在
 *          `trackpoint.c`），关闭时降级为返回 `-ENOSYS` 的 `static inline` 桩。
 */

#ifndef _TRACKPOINT_H
#define _TRACKPOINT_H

/*
 * These constants are from the TrackPoint System
 * Engineering documentation Version 4 from IBM Watson
 * research:
 *  http://wwwcssrv.almaden.ibm.com/trackpoint/download.html
 */

#define TP_COMMAND           0xE2 /* Commands start with this */

#define TP_READ_ID           0xE1 /* Sent for device identification */
#define TP_MAGIC_IDENT       0x01 /* Sent after a TP_READ_ID followed */
/* by the firmware ID */

/*
 * Commands
 */
#define TP_RECALIB           0x51 /* Recalibrate */
#define TP_POWER_DOWN        0x44 /* Can only be undone through HW reset */
#define TP_EXT_DEV           0x21 /* Determines if external device is connected (RO) */
#define TP_EXT_BTN           0x4B /* Read extended button status */
#define TP_POR               0x7F /* Execute Power on Reset */
#define TP_POR_RESULTS       0x25 /* Read Power on Self test results */
#define TP_DISABLE_EXT       0x40 /* Disable external pointing device */
#define TP_ENABLE_EXT        0x41 /* Enable external pointing device */

/*
 * Mode manipulation
 */
#define TP_SET_SOFT_TRANS    0x4E /* Set mode */
#define TP_CANCEL_SOFT_TRANS 0xB9 /* Cancel mode */
#define TP_SET_HARD_TRANS    0x45 /* Mode can only be set */

/*
 * Register oriented commands/properties
 */
#define TP_WRITE_MEM         0x81
#define TP_READ_MEM          0x80 /* Not used in this implementation */

/*
 * RAM Locations for properties
 */
#define TP_SENS              0x4A /* Sensitivity */
#define TP_MB                0x4C /* Read Middle Button Status (RO) */
#define TP_INERTIA           0x4D /* Negative Inertia */
#define TP_SPEED             0x60 /* Speed of TP Cursor */
#define TP_REACH             0x57 /* Backup for Z-axis press */
#define TP_DRAGHYS           0x58 /* Drag Hysteresis */
/* (how hard it is to drag */
/* with Z-axis pressed) */

#define TP_MINDRAG           0x59 /* Minimum amount of force needed */
/* to trigger dragging */

#define TP_THRESH            0x5C /* Minimum value for a Z-axis press */
#define TP_UP_THRESH         0x5A /* Used to generate a 'click' on Z-axis */
#define TP_Z_TIME            0x5E /* How sharp of a press */
#define TP_JENKS_CURV        0x5D /* Minimum curvature for double click */

/*
 * Toggling Flag bits
 */
#define TP_TOGGLE            0x47 /* Toggle command */

#define TP_TOGGLE_MB         0x23 /* Disable/Enable Middle Button */
#define TP_MASK_MB           0x01
#define TP_TOGGLE_EXT_DEV    0x23 /* Disable external device */
#define TP_MASK_EXT_DEV      0x02
#define TP_TOGGLE_DRIFT      0x23 /* Drift Correction */
#define TP_MASK_DRIFT        0x80
#define TP_TOGGLE_BURST      0x28 /* Burst Mode */
#define TP_MASK_BURST        0x80
#define TP_TOGGLE_PTSON      0x2C /* Press to Select */
#define TP_MASK_PTSON        0x01
#define TP_TOGGLE_HARD_TRANS 0x2C /* Alternate method to set Hard Transparency */
#define TP_MASK_HARD_TRANS   0x80
#define TP_TOGGLE_TWOHAND    0x2D /* Two handed */
#define TP_MASK_TWOHAND      0x01
#define TP_TOGGLE_STICKY_TWO 0x2D /* Sticky two handed */
#define TP_MASK_STICKY_TWO   0x04
#define TP_TOGGLE_SKIPBACK   0x2D /* Suppress movement after drag release */
#define TP_MASK_SKIPBACK     0x08
#define TP_TOGGLE_SOURCE_TAG                                                                                                                         \
    0x20                          /* Bit 3 of the first packet will be set to                                                                        \
                         to the origin of the packet (external or TP) */
#define TP_MASK_SOURCE_TAG 0x80
#define TP_TOGGLE_EXT_TAG                                                                                                                            \
    0x22                          /* Bit 3 of the first packet coming from the                                                                       \
                         external device will be forced to 1 */
#define TP_MASK_EXT_TAG                    0x04

/* Power on Self Test Results */
#define TP_POR_SUCCESS                     0x3B

/*
 * Default power on values
 */
#define TP_DEF_SENS                        0x80
#define TP_DEF_INERTIA                     0x06
#define TP_DEF_SPEED                       0x61
#define TP_DEF_REACH                       0x0A

#define TP_DEF_DRAGHYS                     0xFF
#define TP_DEF_MINDRAG                     0x14

#define TP_DEF_THRESH                      0x08
#define TP_DEF_UP_THRESH                   0xFF
#define TP_DEF_Z_TIME                      0x26
#define TP_DEF_JENKS_CURV                  0x87

/* Toggles */
#define TP_DEF_MB                          0x00
#define TP_DEF_PTSON                       0x00
#define TP_DEF_SKIPBACK                    0x00
#define TP_DEF_EXT_DEV                     0x00 /* 0 means enabled */

/**
 * @brief 把属性写入或读回设备所需的 PS/2 命令字拼装宏
 *
 * @param[in] params  需要发给设备的参数字节数
 * @param[in] results 期望从设备读回的字节数
 * @param[in] cmd     命令字节
 */
#define MAKE_PS2_CMD(params, results, cmd) ((params << 12) | (results << 8) | (cmd))

/**
 * @brief TrackPoint 驱动挂在 `psmouse->private` 上的可调属性缓存
 *
 * 这些字段是写进设备 RAM 的一字节取值，`trackpoint.c` 在重连与属性设置时按
 * `TP_WRITE_MEM` 回写，上电时先由默认值填好。
 *
 * - sensitivity, speed, inertia, reach：灵敏度、速度、负惯性与 Z 轴按压回弹量
 * - draghys, mindrag：拖拽迟滞与触发拖拽所需的最小力度
 * - thresh, upthresh：Z 轴按压阈值与松开阈值，用于生成中键"点按"
 * - ztime, jenks：判定按压锐度的时长与双击识别的最小曲率
 * - press_to_select：按压选择开关状态
 * - skipback：拖拽释放后是否抑制光标回跳
 * - ext_dev：外部指点设备的启用状态（0 表示启用）
 */
struct trackpoint_data {
    unsigned char sensitivity, speed, inertia, reach;
    unsigned char draghys, mindrag;
    unsigned char thresh, upthresh;
    unsigned char ztime, jenks;

    unsigned char press_to_select;
    unsigned char skipback;

    unsigned char ext_dev;
};

#ifdef CONFIG_MOUSE_PS2_TRACKPOINT
/**
 * @brief 探测设备是否为 IBM TrackPoint 指点杆（实现在 `trackpoint.c`）
 *
 * 先用 `TP_READ_ID` 与魔数标识完成握手拿到固件编号，握手失败即认为不是指点杆；
 * `set_properties` 为假时到此为止。随后读取 `TP_EXT_BTN` 得到内外两侧按键数量，
 * 分配 `struct trackpoint_data`，登记厂商、名称与重连、断开回调，按按键数决定
 * 是否上报中键，最后填入上电默认属性并同步写回设备。
 *
 * @param[in,out] psmouse        待探测的 psmouse 设备
 * @param[in]     set_properties 为真时登记属性并分配私有状态，为假时只做握手探测
 * @return 0 表示识别为 TrackPoint；-1 表示协议握手失败或 sysfs 属性创建失败；
 *         -ENOMEM 表示私有状态分配失败
 */
int trackpoint_detect(struct psmouse *psmouse, bool set_properties);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_TRACKPOINT` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 TrackPoint 支持
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int trackpoint_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}
#endif /* CONFIG_MOUSE_PS2_TRACKPOINT */

#endif /* _TRACKPOINT_H */
