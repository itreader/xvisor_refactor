/**
 * @file drivers/input/mouse/touchkit_ps2.c
 * @brief 中文简要说明
 */
/* ----------------------------------------------------------------------------
 * touchkit_ps2.c  --  Driver for eGalax TouchKit PS/2 Touchscreens
 *
 * Copyright (C) 2005 by Stefan Lucke
 * Copyright (C) 2004 by Daniel Ritz
 * Copyright (C) by Todd E. Johnson (mtouchusb.c)
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * Based upon touchkitusb.c
 *
 * Vendor documentation is available at:
 * http://home.eeti.com.tw/web20/drivers/Software%20Programming%20Guide_v2.0.pdf
 */

/**
 * @file touchkit_ps2.c
 * @brief eGalax TouchKit 系列 PS/2 触摸屏驱动的实现
 *
 * @details 本文件实现 psmouse 的 TouchKit 附加协议，供 `psmouse-base.c` 在扩展探测
 *          阶段调用，包含两部分：`touchkit_ps2_detect()` 用一条自定义命令查询设备
 *          是否回显激活字符，从而判定端口后面是不是 TouchKit 触摸屏，并在登记属性时
 *          把输入设备改造成只上报绝对坐标与触摸按键、包长度为 5 的触摸屏；
 *          `touchkit_ps2_process_byte()` 是协议处理回调，攒满 5 字节后从包中解出
 *          横纵坐标与触摸标志并上报一次输入事件同步。
 *          坐标由 `TOUCHKIT_GET_X`、`TOUCHKIT_GET_Y` 两个宏按"高 7 位拼接低 7 位"
 *          的方式合成，触摸状态取自首字节的最低位；量程上限由 `TOUCHKIT_MAX_XC`、
 *          `TOUCHKIT_MAX_YC` 固定为 0x07ff。
 */

#include <linux/kernel.h>

#include <linux/input.h>
#include <linux/libps2.h>
#include <linux/serio.h>

#include "psmouse.h"
#include "touchkit_ps2.h"

/** @brief 横向与纵向坐标的可上报最大值，对应 12 位有效量程 */
#define TOUCHKIT_MAX_XC               0x07ff
#define TOUCHKIT_MAX_YC               0x07ff

/** @brief TouchKit 自定义命令的命令字节 */
#define TOUCHKIT_CMD                  0x0a
/** @brief 自定义命令携带的参数个数 */
#define TOUCHKIT_CMD_LENGTH           1

/** @brief 查询设备是否已激活的探测字符 */
#define TOUCHKIT_CMD_ACTIVE           'A'
/** @brief 查询固件版本的字符 */
#define TOUCHKIT_CMD_FIRMWARE_VERSION 'D'
/** @brief 查询控制器型号的字符 */
#define TOUCHKIT_CMD_CONTROLLER_TYPE  'E'

/** @brief 按 PS/2 命令打包格式拼出参数个数、结果长度与命令字节 */
#define TOUCHKIT_SEND_PARMS(s, r, c)  ((s) << 12 | (r) << 8 | (c))

/** @brief 从 5 字节数据包中取出触摸标志（首字节最低位为非零即表示手指按下） */
#define TOUCHKIT_GET_TOUCHED(packet)  (((packet)[0]) & 0x01)
/** @brief 从 5 字节数据包中拼出横向坐标：第 2 字节是高 7 位，第 3 字节是低 7 位 */
#define TOUCHKIT_GET_X(packet)        (((packet)[1] << 7) | (packet)[2])
/** @brief 从 5 字节数据包中拼出纵向坐标：第 4 字节是高 7 位，第 5 字节是低 7 位 */
#define TOUCHKIT_GET_Y(packet)        (((packet)[3] << 7) | (packet)[4])

/**
 * @brief 攒齐一个完整 TouchKit 数据包并上报绝对坐标与触摸按键
 *
 * 不足 5 字节时只报告"数据尚有效"，攒满后按 `TOUCHKIT_GET_X`、`TOUCHKIT_GET_Y`、
 * `TOUCHKIT_GET_TOUCHED` 解出三个量，依次上报横坐标、纵坐标、触摸键并做一次
 * 输入事件同步。
 *
 * @param[in] psmouse 正在接收数据的 psmouse 设备，其 packet 字段持有已收到的字节
 * @return 收满一整包返回 PSMOUSE_FULL_PACKET，否则返回 PSMOUSE_GOOD_DATA
 */
static psmouse_ret_t touchkit_ps2_process_byte(struct psmouse *psmouse)
{
    unsigned char  *packet = psmouse->packet;
    input_device_t *dev    = psmouse->dev;

    if (psmouse->pktcnt != 5) {
        return PSMOUSE_GOOD_DATA;
    }

    input_report_abs(dev, ABS_X, TOUCHKIT_GET_X(packet));
    input_report_abs(dev, ABS_Y, TOUCHKIT_GET_Y(packet));
    input_report_key(dev, BTN_TOUCH, TOUCHKIT_GET_TOUCHED(packet));
    input_sync(dev);

    return PSMOUSE_FULL_PACKET;
}

/**
 * @brief 探测端口后面的设备是否为 eGalax TouchKit 触摸屏
 *
 * 组装一条发送 2 个参数、期望读回 3 字节的 TouchKit 查询命令，两个参数依次是参数
 * 个数 1 与激活字符；命令成功后要求回包首字节仍是查询命令号、次字节为 1、末字节回显
 * 激活字符，任一不符即认为不是该设备。`set_properties` 为真时把输入设备改成触摸屏：
 * 事件类型只留按键与绝对轴、去掉鼠标键、加上触摸键与两路 0 至量程上限的绝对坐标，
 * 并把厂商、名称、协议处理回调和 5 字节包长度写入 psmouse。
 *
 * @param[in,out] psmouse        待探测的 psmouse 设备
 * @param[in]     set_properties 为真时登记输入能力与协议回调，为假时只做探测
 * @return 0 表示识别成功；-ENODEV 表示命令失败或回包特征与 TouchKit 不符
 */
int touchkit_ps2_detect(struct psmouse *psmouse, bool set_properties)
{
    input_device_t *dev = psmouse->dev;
    unsigned char   param[3];
    int             command;

    param[0] = TOUCHKIT_CMD_LENGTH;
    param[1] = TOUCHKIT_CMD_ACTIVE;
    command  = TOUCHKIT_SEND_PARMS(2, 3, TOUCHKIT_CMD);

    if (ps2_command(&psmouse->ps2dev, param, command)) {
        return -ENODEV;
    }

    if (param[0] != TOUCHKIT_CMD || param[1] != 0x01 || param[2] != TOUCHKIT_CMD_ACTIVE) {
        return -ENODEV;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (set_properties) {
        dev->evbit[0]                    = BIT_MASK(EV_KEY) | BIT_MASK(EV_ABS);
        dev->keybit[BIT_WORD(BTN_MOUSE)] = 0;
        dev->keybit[BIT_WORD(BTN_TOUCH)] = BIT_MASK(BTN_TOUCH);
        input_set_abs_params(dev, ABS_X, 0, TOUCHKIT_MAX_XC, 0, 0);
        input_set_abs_params(dev, ABS_Y, 0, TOUCHKIT_MAX_YC, 0, 0);

        psmouse->vendor           = "eGalax";
        psmouse->name             = "Touchscreen";
        psmouse->protocol_handler = touchkit_ps2_process_byte;
        psmouse->pktsize          = 5;
    }

    return 0;
}
