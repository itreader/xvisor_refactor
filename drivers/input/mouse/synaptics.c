/**
 * @file drivers/input/mouse/synaptics.c
 * @brief 中文简要说明
 */
/*
 * Synaptics TouchPad PS/2 mouse driver
 *
 *   2003 Dmitry Torokhov <dtor@mail.ru>
 *     Added support for pass-through port. Special thanks to Peter Berg Larsen
 *     for explaining various Synaptics quirks.
 *
 *   2003 Peter Osterlund <petero2@telia.com>
 *     Ported to 2.5 input device infrastructure.
 *
 *   Copyright (C) 2001 Stefan Gmeiner <riddlebox@freesurf.ch>
 *     start merging tpconfig and gpm code to a xfree-input module
 *     adding some changes and extensions (ex. 3rd and 4th button)
 *
 *   Copyright (c) 1997 C. Scott Ananian <cananian@alumni.priceton.edu>
 *   Copyright (c) 1998-2000 Bruce Kalk <kall@compass.com>
 *     code for the special synaptics commands (from the tpconfig-source)
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 *
 * Trademarks are the property of their respective owners.
 */

#include "synaptics.h"
#include <linux/delay.h>
#include <linux/dmi.h>
#include <linux/input/mt.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include "psmouse.h"

/*
 * The x/y limits are taken from the Synaptics TouchPad interfacing Guide,
 * section 2.3.2, which says that they should be valid regardless of the
 * actual size of the sensor.
 * Note that newer firmware allows querying device for maximum useable
 * coordinates.
 */
#define XMIN           0
#define XMAX           6143
#define YMIN           0
#define YMAX           6143
#define XMIN_NOMINAL   1472
#define XMAX_NOMINAL   5472
#define YMIN_NOMINAL   1408
#define YMAX_NOMINAL   4448

/* Size in bits of absolute position values reported by the hardware */
#define ABS_POS_BITS   13

/*
 * These values should represent the absolute maximum value that will
 * be reported for a positive position value. Some Synaptics firmware
 * uses this value to indicate a finger near the edge of the touchpad
 * whose precise position cannot be determined.
 *
 * At least one touchpad is known to report positions in excess of this
 * value which are actually negative values truncated to the 13-bit
 * reporting range. These values have never been observed to be lower
 * than 8184 (i.e. -8), so we treat all values greater than 8176 as
 * negative and any other value as positive.
 */
#define X_MAX_POSITIVE 8176
#define Y_MAX_POSITIVE 8176

/*****************************************************************************
 *  Stuff we need even when we do not want native Synaptics support
 ****************************************************************************/

/**
 * @brief 通过特殊命令写入 Synaptics 模式字节
 *
 * @details 先用 psmouse_sliced_command 把模式字节拆成 4 个 2 位片段发送，
 *          再以 SETRATE 命令发送 SYN_PS_SET_MODE2，告知设备刚才的切片
 *          序列是模式字节。任一步失败立即返回。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] mode 要写入的模式字节
 *
 * @return 0 表示成功，-1 表示命令失败
 */
static int synaptics_mode_cmd(struct psmouse *psmouse, unsigned char mode)
{
    unsigned char param[1];

    if (psmouse_sliced_command(psmouse, mode)) {
        return -1;
    }

    param[0] = SYN_PS_SET_MODE2;

    if (ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_SETRATE)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 探测设备是否为 Synaptics 触摸板
 *
 * @details 连续发送 4 次 SETRES(0) 清空参数，再发 GETINFO 读取识别信息；
 *          只有返回参数第 1 字节为 0x47 才认为是 Synaptics。set_properties
 *          为真时顺带填写 psmouse 的厂商与型号名。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] set_properties 是否填写厂商与型号名称
 *
 * @return 0 表示识别成功，-ENODEV 表示不是 Synaptics 设备
 */

int synaptics_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[4];

    param[0] = 0;

    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO);

    if (param[1] != 0x47) {
        return -ENODEV;
    }

    if (set_properties) {
        psmouse->vendor = "Synaptics";
        psmouse->name   = "TouchPad";
    }

    return 0;
}

/**
 * @brief 把触摸板复位为相对模式
 *
 * @details 写入模式字节 0，即关闭绝对模式与手势禁用位，恢复默认的相对
 *          坐标上报。该函数用于断开连接与协议清理。
 *
 * @param[in] psmouse PS/2 设备
 */

void synaptics_reset(struct psmouse *psmouse)
{
    /* reset touchpad back to relative mode, gestures enabled */
    synaptics_mode_cmd(psmouse, 0);
}

#ifdef CONFIG_MOUSE_PS2_SYNAPTICS

/*****************************************************************************
 *  Synaptics communications functions
 ****************************************************************************/

/**
 * @brief 翻转 Synaptics 的 y 坐标
 *
 * @details 触摸板的 y 轴自下而上，与输入子系统自上而下的约定相反；
 *          按名义范围做镜像：YMAX_NOMINAL + YMIN_NOMINAL - y。
 *
 * @param[in] y 硬件上报的 y 坐标
 *
 * @return 翻转后的 y 坐标
 */
static int synaptics_invert_y(int y)
{
    return YMAX_NOMINAL + YMIN_NOMINAL - y;
}

/**
 * @brief 发送一条 Synaptics 查询命令并读取响应
 *
 * @details 用 psmouse_sliced_command 发送命令码 c，随后用 GETINFO 把
 *          3 字节响应读入 param。任一步失败即返回 -1。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] c Synaptics 查询命令码
 * @param[out] param 接收 3 字节响应的缓冲区
 *
 * @return 0 表示成功，-1 表示命令失败
 */
static int synaptics_send_cmd(struct psmouse *psmouse, unsigned char c, unsigned char *param)
{
    if (psmouse_sliced_command(psmouse, c)) {
        return -1;
    }

    if (ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 读取触摸板型号 ID
 *
 * @details 查询 SYN_QUE_MODEL，把 3 字节响应拼成 24 位 model_id 存入
 *          private，供 SYN_MODEL_* 宏判断按键与坐标格式。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示查询失败
 */
static int synaptics_model_id(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char mi[3];

    if (synaptics_send_cmd(psmouse, SYN_QUE_MODEL, mi)) {
        return -1;
    }

    private->model_id = (mi[0] << 16) | (mi[1] << 8) | mi[2];
    return 0;
}

/**
 * @brief 读取触摸板板级 ID
 *
 * @details 查询 SYN_QUE_MODES，取响应第 0 字节的高 6 位与第 1 字节拼成
 *          board_id；第 2 字节不参与计算。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示查询失败
 */
static int synaptics_board_id(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char bid[3];

    if (synaptics_send_cmd(psmouse, SYN_QUE_MODES, bid)) {
        return -1;
    }

    private->board_id = ((bid[0] & 0xfc) << 6) | bid[1];
    return 0;
}

/**
 * @brief 读取触摸板固件 ID
 *
 * @details 查询 SYN_QUE_FIRMWARE_ID，把 3 字节响应按大端拼成 24 位
 *          firmware_id 存入 private。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示查询失败
 */
static int synaptics_firmware_id(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char fwid[3];

    if (synaptics_send_cmd(psmouse, SYN_QUE_FIRMWARE_ID, fwid)) {
        return -1;
    }

    private->firmware_id = (fwid[0] << 16) | (fwid[1] << 8) | fwid[2];
    return 0;
}

/**
 * @brief 读取并规范化触摸板能力位
 *
 * @details 查询 SYN_QUE_CAPABILITIES 得到 capabilities，并先清零 ext_cap
 *          与 ext_cap_0c。对固件版本低于 0x705 的设备，要求子型号固定为
 *          0x47，否则判定不兼容。未置 EXTENDED 位时其余能力位全部作废。
 *          随后按扩展能力请求数读取 ext_cap（请求数至少 1）和 ext_cap_0c
 *          （至少 4）；扩展按钮数大于 8 视为无效并清零对应字段。扩展查询
 *          失败只告警，不影响整体成功。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示基础能力查询失败或子型号不兼容
 */
static int synaptics_capability(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char cap[3];

    if (synaptics_send_cmd(psmouse, SYN_QUE_CAPABILITIES, cap)) {
        return -1;
    }

    private->capabilities = (cap[0] << 16) | (cap[1] << 8) | cap[2];
    private->ext_cap = private->ext_cap_0c = 0;

    /*
     * Older firmwares had submodel ID fixed to 0x47
     */
    if (SYN_ID_FULL(private->identity) < 0x705 && SYN_CAP_SUBMODEL_ID(private->capabilities) != 0x47) {
        return -1;
    }

    /*
     * Unless capExtended is set the rest of the flags should be ignored
     */
    if (!SYN_CAP_EXTENDED(private->capabilities)) {
        private->capabilities = 0;
    }

    if (SYN_EXT_CAP_REQUESTS(private->capabilities) >= 1) {
        if (synaptics_send_cmd(psmouse, SYN_QUE_EXT_CAPAB, cap)) {
            psmouse_warn(psmouse, "device claims to have extended capabilities, but I'm not able to read them.\n");
        } else {
            private->ext_cap = (cap[0] << 16) | (cap[1] << 8) | cap[2];

            /*
             * if nExtBtn is greater than 8 it should be considered
             * invalid and treated as 0
             */
            if (SYN_CAP_MULTI_BUTTON_NO(private->ext_cap) > 8) {
                private->ext_cap &= 0xff0fff;
            }
        }
    }

    if (SYN_EXT_CAP_REQUESTS(private->capabilities) >= 4) {
        if (synaptics_send_cmd(psmouse, SYN_QUE_EXT_CAPAB_0C, cap)) {
            psmouse_warn(psmouse, "device claims to have extended capability 0x0c, but I'm not able to read it.\n");
        } else {
            private->ext_cap_0c = (cap[0] << 16) | (cap[1] << 8) | cap[2];
        }
    }

    return 0;
}

/**
 * @brief 读取并校验触摸板标识
 *
 * @details 查询 SYN_QUE_IDENTIFY，把 3 字节响应拼成 24 位 identity 存入
 *          private，并用 SYN_ID_IS_SYNAPTICS 校验厂商标识。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示是 Synaptics 设备，-1 表示查询失败或厂商标识不符
 */
static int synaptics_identify(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char id[3];

    if (synaptics_send_cmd(psmouse, SYN_QUE_IDENTIFY, id)) {
        return -1;
    }

    private->identity = (id[0] << 16) | (id[1] << 8) | id[2];

    if (SYN_ID_IS_SYNAPTICS(private->identity)) {
        return 0;
    }

    return -1;
}

/**
 * @brief 读取分辨率与可用的最小/最大坐标
 *
 * @details 主版本号小于 4 的设备直接成功返回并保留默认值。分辨率查询要求
 *          x/y 分辨率均非零且响应第 1 字节最高位为 1，单位是 units/mm。
 *          当扩展能力请求数至少为 5 且支持最大坐标查询时读取 x_max/y_max；
 *          至少为 7 且支持最小坐标查询时读取 x_min/y_min，坐标由响应的
 *          高 5 位与第 1 字节的高低半字节拼接。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 恒为 0；子查询失败仅告警并保留默认坐标
 */
static int synaptics_resolution(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    unsigned char resp[3];

    if (SYN_ID_MAJOR(private->identity) < 4) {
        return 0;
    }

    if (synaptics_send_cmd(psmouse, SYN_QUE_RESOLUTION, resp) == 0) {
        if (resp[0] != 0 && (resp[1] & 0x80) && resp[2] != 0) {
            private->x_res = resp[0]; /* x resolution in units/mm */
            private->y_res = resp[2]; /* y resolution in units/mm */
        }
    }

    if (SYN_EXT_CAP_REQUESTS(private->capabilities) >= 5 && SYN_CAP_MAX_DIMENSIONS(private->ext_cap_0c)) {
        if (synaptics_send_cmd(psmouse, SYN_QUE_EXT_MAX_COORDS, resp)) {
            psmouse_warn(psmouse, "device claims to have max coordinates query, but I'm not able to read it.\n");
        } else {
            private->x_max = (resp[0] << 5) | ((resp[1] & 0x0f) << 1);
            private->y_max = (resp[2] << 5) | ((resp[1] & 0xf0) >> 3);
        }
    }

    if (SYN_EXT_CAP_REQUESTS(private->capabilities) >= 7 && SYN_CAP_MIN_DIMENSIONS(private->ext_cap_0c)) {
        if (synaptics_send_cmd(psmouse, SYN_QUE_EXT_MIN_COORDS, resp)) {
            psmouse_warn(psmouse, "device claims to have min coordinates query, but I'm not able to read it.\n");
        } else {
            private->x_min = (resp[0] << 5) | ((resp[1] & 0x0f) << 1);
            private->y_min = (resp[2] << 5) | ((resp[1] & 0xf0) >> 3);
        }
    }

    return 0;
}

/**
 * @brief 一次性读取触摸板的全部硬件信息
 *
 * @details 依次执行 identify、model_id、firmware_id、board_id、
 *          capability 与 resolution，任一失败立即返回 -1。分辨率查询本身
 *          不传播错误。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示全部成功，-1 表示任一前置查询失败
 */

static int synaptics_query_hardware(struct psmouse *psmouse)
{
    if (synaptics_identify(psmouse)) {
        return -1;
    }

    if (synaptics_model_id(psmouse)) {
        return -1;
    }

    if (synaptics_firmware_id(psmouse)) {
        return -1;
    }

    if (synaptics_board_id(psmouse)) {
        return -1;
    }

    if (synaptics_capability(psmouse)) {
        return -1;
    }

    if (synaptics_resolution(psmouse)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 尝试进入高级手势模式
 *
 * @details 只有 ext_cap_0c 表明支持高级手势或图像传感器时才执行：用
 *          sliced 命令发送 SYN_QUE_MODEL，再以 SETRATE 发送固定参数
 *          0xc8。成功后把 capabilities 的 BIT(1) 置位，表示设备会额外
 *          上报多指数据。不支持时静默返回成功。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功或不支持，-1 表示命令失败
 */

static int synaptics_set_advanced_gesture_mode(struct psmouse *psmouse)
{
    static unsigned char param     = 0xc8;
    struct synaptics_data *private = psmouse->private;

    if (!(SYN_CAP_ADV_GESTURE(private->ext_cap_0c) || SYN_CAP_IMAGE_SENSOR(private->ext_cap_0c))) {
        return 0;
    }

    if (psmouse_sliced_command(psmouse, SYN_QUE_MODEL)) {
        return -1;
    }

    if (ps2_command(&psmouse->ps2dev, &param, PSMOUSE_CMD_SETRATE)) {
        return -1;
    }

    /* Advanced gesture mode also sends multi finger data */
    private->capabilities |= BIT(1);

    return 0;
}

/**
 * @brief 组装并下发当前模式字节
 *
 * @details 从 0 开始按条件置位：绝对模式、禁用手势、速率不低于 80 pps
 *          时的高速率位、支持 EXTENDED 时的 W 模式位。写入后若处于绝对
 *          模式，还要调用 synaptics_set_advanced_gesture_mode。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示模式写入或高级手势初始化失败
 */

static int synaptics_set_mode(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;

    private->mode                  = 0;

    if (private->absolute_mode) {
        private->mode |= SYN_BIT_ABSOLUTE_MODE;
    }

    if (private->disable_gesture) {
        private->mode |= SYN_BIT_DISABLE_GESTURE;
    }

    if (psmouse->rate >= 80) {
        private->mode |= SYN_BIT_HIGH_RATE;
    }

    if (SYN_CAP_EXTENDED(private->capabilities)) {
        private->mode |= SYN_BIT_W_MODE;
    }

    if (synaptics_mode_cmd(psmouse, private->mode)) {
        return -1;
    }

    if (private->absolute_mode && synaptics_set_advanced_gesture_mode(psmouse)) {
        psmouse_err(psmouse, "Advanced gesture mode init failed.\n");
        return -1;
    }

    return 0;
}

/**
 * @brief 调整上报速率并同步模式字节
 *
 * @details 请求速率不低于 80 pps 时置高速率位并把 psmouse->rate 固定为
 *          80，否则清除该位并固定为 40。随后下发模式字节，写入结果不检查。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] rate 请求的上报速率（pps）
 */

static void synaptics_set_rate(struct psmouse *psmouse, uint32_t rate)
{
    struct synaptics_data *private = psmouse->private;

    if (rate >= 80) {
        private->mode |= SYN_BIT_HIGH_RATE;
        psmouse->rate = 80;
    } else {
        private->mode &= ~SYN_BIT_HIGH_RATE;
        psmouse->rate = 40;
    }

    synaptics_mode_cmd(psmouse, private->mode);
}

/**
 * @brief 向直通子端口写入一个字节
 *
 * @details 从 serio->parent 取出父 PS/2 设备，把字节切片发送，再以
 *          SETRATE 发送 SYN_PS_CLIENT_CMD，指示后续数据属于直通客户端。
 *
 * @param[in] serio 直通子端口
 * @param[in] c 待发送字节
 *
 * @return 0 表示成功，-1 表示命令失败
 */
static int synaptics_pt_write(struct serio *serio, unsigned char c)
{
    struct psmouse *parent     = serio_get_drvdata(serio->parent);
    unsigned char   rate_param = SYN_PS_CLIENT_CMD; /* indicates that we want pass-through port */

    if (psmouse_sliced_command(parent, c)) {
        return -1;
    }

    if (ps2_command(&parent->ps2dev, &rate_param, PSMOUSE_CMD_SETRATE)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 启动直通子端口
 *
 * @details 在父设备接收暂停（serio_pause_rx）保护下，把 private->pt_port
 *          指向该 serio，之后中断路径才会转发直通包。
 *
 * @param[in] serio 直通子端口
 *
 * @return 恒为 0
 */

static int synaptics_pt_start(struct serio *serio)
{
    struct psmouse *parent         = serio_get_drvdata(serio->parent);
    struct synaptics_data *private = parent->private;

    serio_pause_rx(parent->ps2dev.serio);
    private->pt_port = serio;
    serio_continue_rx(parent->ps2dev.serio);

    return 0;
}

/**
 * @brief 停止直通子端口
 *
 * @details 在父设备接收暂停保护下把 private->pt_port 清空，停止向该端口
 *          转发数据。
 *
 * @param[in] serio 直通子端口
 */

static void synaptics_pt_stop(struct serio *serio)
{
    struct psmouse *parent         = serio_get_drvdata(serio->parent);
    struct synaptics_data *private = parent->private;

    serio_pause_rx(parent->ps2dev.serio);
    private->pt_port = NULL;
    serio_continue_rx(parent->ps2dev.serio);
}

/**
 * @brief 判断数据包是否为直通子设备的数据
 *
 * @details 检查首字节低 6 位是否为 0x84、第 4 字节经 0xCC 掩码后是否为
 *          0xC4；两者同时成立即认为是 Synaptics 包中内嵌的 PS/2 数据。
 *
 * @param[in] buf 6 字节输入包
 *
 * @return 非零表示是直通包，0 表示不是
 */

static int synaptics_is_pt_packet(unsigned char *buf)
{
    return (buf[0] & 0xFC) == 0x84 && (buf[3] & 0xCC) == 0xC4;
}

/**
 * @brief 把直通数据分发给子设备
 *
 * @details 子设备已激活时，按 Synaptics 包布局依次转发 packet[1]、
 *          packet[4]、packet[5]；若子设备使用 4 字节协议，再补发
 *          packet[2]。子设备未激活或尚未绑定时只转发 packet[1]。
 *
 * @param[in] ptport 直通子端口
 * @param[in] packet 6 字节输入包
 */

static void synaptics_pass_pt_packet(struct serio *ptport, unsigned char *packet)
{
    struct psmouse *child = serio_get_drvdata(ptport);

    if (child && child->state == PSMOUSE_ACTIVATED) {
        serio_interrupt(ptport, packet[1], 0);
        serio_interrupt(ptport, packet[4], 0);
        serio_interrupt(ptport, packet[5], 0);

        if (child->pktsize == 4) {
            serio_interrupt(ptport, packet[2], 0);
        }
    } else {
        serio_interrupt(ptport, packet[1], 0);
    }
}

/**
 * @brief 按子设备协议调整直通模式
 *
 * @details 子设备包长为 4 时置 FOUR_BYTE_CLIENT 位，否则清除；随后下发
 *          模式字节。写入失败只告警，不阻止子设备激活。
 *
 * @param[in,out] psmouse 父 PS/2 设备
 */

static void synaptics_pt_activate(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;
    struct psmouse *child          = serio_get_drvdata(private->pt_port);

    /* adjust the touchpad to child's choice of protocol */
    if (child) {
        if (child->pktsize == 4) {
            private->mode |= SYN_BIT_FOUR_BYTE_CLIENT;
        } else {
            private->mode &= ~SYN_BIT_FOUR_BYTE_CLIENT;
        }

        if (synaptics_mode_cmd(psmouse, private->mode)) {
            psmouse_warn(psmouse, "failed to switch guest protocol\n");
        }
    }
}

/**
 * @brief 创建并注册 Synaptics 直通 serio 端口
 *
 * @details 分配 serio，设置类型 SERIO_PS_PSTHRU、名称与物理路径，挂接
 *          write/start/stop 回调与父端口，并把 synaptics_pt_activate 安装
 *          到 psmouse；最后注册端口。内存不足时记录错误并直接返回。
 *
 * @param[in,out] psmouse PS/2 设备
 */

static void synaptics_pt_create(struct psmouse *psmouse)
{
    struct serio *serio;

    serio = kzalloc(sizeof(struct serio), GFP_KERNEL);

    if (!serio) {
        psmouse_err(psmouse, "not enough memory for pass-through port\n");
        return;
    }

    serio->id.type = SERIO_PS_PSTHRU;
    strlcpy(serio->name, "Synaptics pass-through", sizeof(serio->name));
    strlcpy(serio->phys, "synaptics-pt/serio0", sizeof(serio->name));
    serio->write         = synaptics_pt_write;
    serio->start         = synaptics_pt_start;
    serio->stop          = synaptics_pt_stop;
    serio->parent        = psmouse->ps2dev.serio;

    psmouse->pt_activate = synaptics_pt_activate;

    psmouse_info(psmouse, "serio: %s port at %s\n", serio->name, psmouse->phys);
    serio_register_port(serio);
}

/**
 * @brief 一次性设置多指状态三元组
 *
 * @details 把触点总数 count、单指手势槽 sgm、高级手势槽 agm 写入 state；
 *          -1 表示该槽未知或为空。
 *
 * @param[out] state 待更新的多指状态
 * @param[in] count 触摸板报告的触点总数
 * @param[in] sgm 单指手势对应的槽号
 * @param[in] agm 高级手势对应的槽号
 */

static void synaptics_mt_state_set(struct synaptics_mt_state *state, int count, int sgm, int agm)
{
    state->count = count;
    state->sgm   = sgm;
    state->agm   = agm;
}

/**
 * @brief 解析高级手势（AGM）包
 *
 * @details 由 buf[5] 的 5:4 位得到包类型。类型 1 是手势包：继承当前 w，
 *          按半分辨率解析 x/y（左移 1 复原）与 z；类型 2 是 AGM-CONTACT
 *          包：把 count/sgm/agm 写入 agm->mt_state；其他类型忽略。无论
 *          哪种类型都置 agm_pending，表示自上次 SGM 后收到过 AGM。
 *
 * @param[in] buf 6 字节输入包
 * @param[in,out] private 触摸板私有数据
 * @param[in] hw 本包已解析出的硬件状态
 */

static void synaptics_parse_agm(const unsigned char buf[], struct synaptics_data *private, struct synaptics_hw_state *hw)
{
    struct synaptics_hw_state *agm = &private->agm;
    int                        agm_packet_type;

    agm_packet_type = (buf[5] & 0x30) >> 4;

    switch (agm_packet_type) {
        case 1:
            /* Gesture packet: (x, y, z) half resolution */
            agm->w = hw->w;
            agm->x = (((buf[4] & 0x0f) << 8) | buf[1]) << 1;
            agm->y = (((buf[4] & 0xf0) << 4) | buf[2]) << 1;
            agm->z = ((buf[3] & 0x30) | (buf[5] & 0x0f)) << 1;
            break;

        case 2:
            /* AGM-CONTACT packet: (count, sgm, agm) */
            synaptics_mt_state_set(&agm->mt_state, buf[1], buf[2], buf[4]);
            break;

        default:
            break;
    }

    /* Record that at least one AGM has been received since last SGM */
    private->agm_pending = true;
}

/**
 * @brief 把 6 字节绝对模式包解析为硬件状态
 *
 * @details 先清零 hw。NEWABS 型号：由首字节与第 3 字节拼出 w，bit0/bit1
 *          为左右键；Clickpad 的左键由 buf[0] 与 buf[3] 的 bit0 异或得到；
 *          支持中键时异或 bit0 得中键，w 为 2 时把 buf[1] 作为滚动量；
 *          支持四键时异或 bit0/bit1 得上下键。若支持高级手势或图像传感器
 *          且 w 为 2，则转入 synaptics_parse_agm 并返回 1。随后解析
 *          x/y/z，并在扩展按钮存在时按按钮数量级联填充 ext_buttons。
 *          OLDABS 型号使用另一套位域。最后把超过 8176 的 13 位回绕值转换
 *          为负数，恰好等于 8176 的值映射为坐标最大值 6143。
 *
 * @param[in] buf 6 字节输入包
 * @param[in,out] private 触摸板私有数据
 * @param[out] hw 解析结果
 *
 * @return 0 表示普通包，1 表示该包已作为 AGM 包消费，调用者应丢弃
 */

static int synaptics_parse_hw_state(const unsigned char buf[], struct synaptics_data *private, struct synaptics_hw_state *hw)
{
    memset(hw, 0, sizeof(struct synaptics_hw_state));

    if (SYN_MODEL_NEWABS(private->model_id)) {
        hw->w     = (((buf[0] & 0x30) >> 2) | ((buf[0] & 0x04) >> 1) | ((buf[3] & 0x04) >> 2));

        hw->left  = (buf[0] & 0x01) ? 1 : 0;
        hw->right = (buf[0] & 0x02) ? 1 : 0;

        if (SYN_CAP_CLICKPAD(private->ext_cap_0c)) {
            /*
             * Clickpad's button is transmitted as middle button,
             * however, since it is primary button, we will report
             * it as BTN_LEFT.
             */
            hw->left = ((buf[0] ^ buf[3]) & 0x01) ? 1 : 0;

        } else if (SYN_CAP_MIDDLE_BUTTON(private->capabilities)) {
            hw->middle = ((buf[0] ^ buf[3]) & 0x01) ? 1 : 0;

            if (hw->w == 2) {
                hw->scroll = (signed char)(buf[1]);
            }
        }

        if (SYN_CAP_FOUR_BUTTON(private->capabilities)) {
            hw->up   = ((buf[0] ^ buf[3]) & 0x01) ? 1 : 0;
            hw->down = ((buf[0] ^ buf[3]) & 0x02) ? 1 : 0;
        }

        if ((SYN_CAP_ADV_GESTURE(private->ext_cap_0c) || SYN_CAP_IMAGE_SENSOR(private->ext_cap_0c)) && hw->w == 2) {
            synaptics_parse_agm(buf, private, hw);
            return 1;
        }

        hw->x = (((buf[3] & 0x10) << 8) | ((buf[1] & 0x0f) << 8) | buf[4]);
        hw->y = (((buf[3] & 0x20) << 7) | ((buf[1] & 0xf0) << 4) | buf[5]);
        hw->z = buf[2];

        if (SYN_CAP_MULTI_BUTTON_NO(private->ext_cap) && ((buf[0] ^ buf[3]) & 0x02)) {
            switch (SYN_CAP_MULTI_BUTTON_NO(private->ext_cap) & ~0x01) {
                default:
                    /*
                     * if nExtBtn is greater than 8 it should be
                     * considered invalid and treated as 0
                     */
                    break;

                case 8:
                    hw->ext_buttons |= ((buf[5] & 0x08)) ? 0x80 : 0;
                    hw->ext_buttons |= ((buf[4] & 0x08)) ? 0x40 : 0;

                case 6:
                    hw->ext_buttons |= ((buf[5] & 0x04)) ? 0x20 : 0;
                    hw->ext_buttons |= ((buf[4] & 0x04)) ? 0x10 : 0;

                case 4:
                    hw->ext_buttons |= ((buf[5] & 0x02)) ? 0x08 : 0;
                    hw->ext_buttons |= ((buf[4] & 0x02)) ? 0x04 : 0;

                case 2:
                    hw->ext_buttons |= ((buf[5] & 0x01)) ? 0x02 : 0;
                    hw->ext_buttons |= ((buf[4] & 0x01)) ? 0x01 : 0;
            }
        }
    } else {
        hw->x     = (((buf[1] & 0x1f) << 8) | buf[2]);
        hw->y     = (((buf[4] & 0x1f) << 8) | buf[5]);

        hw->z     = (((buf[0] & 0x30) << 2) | (buf[3] & 0x3F));
        hw->w     = (((buf[1] & 0x80) >> 4) | ((buf[0] & 0x04) >> 1));

        hw->left  = (buf[0] & 0x01) ? 1 : 0;
        hw->right = (buf[0] & 0x02) ? 1 : 0;
    }

    /*
     * Convert wrap-around values to negative. (X|Y)_MAX_POSITIVE
     * is used by some firmware to indicate a finger at the edge of
     * the touchpad whose precise position cannot be determined, so
     * convert these values to the maximum axis value.
     */
    if (hw->x > X_MAX_POSITIVE) {
        hw->x -= 1 << ABS_POS_BITS;
    } else if (hw->x == X_MAX_POSITIVE) {
        hw->x = XMAX;
    }

    if (hw->y > Y_MAX_POSITIVE) {
        hw->y -= 1 << ABS_POS_BITS;
    } else if (hw->y == Y_MAX_POSITIVE) {
        hw->y = YMAX;
    }

    return 0;
}

/**
 * @brief 上报半多指（semi-MT）的一个槽位
 *
 * @details 先选中 slot 并设置 MT_TOOL_FINGER 的接触状态；有效时上报
 *          ABS_MT_POSITION_X 与翻转后的 Y。
 *
 * @param[in,out] dev 输入设备
 * @param[in] slot 槽号
 * @param[in] active 该槽是否有手指
 * @param[in] x 触点 x 坐标
 * @param[in] y 触点 y 坐标（硬件方向，函数内部翻转）
 */

static void synaptics_report_semi_mt_slot(input_device_t *dev, int slot, bool active, int x, int y)
{
    input_mt_slot(dev, slot);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, active);

    if (active) {
        input_report_abs(dev, ABS_MT_POSITION_X, x);
        input_report_abs(dev, ABS_MT_POSITION_Y, synaptics_invert_y(y));
    }
}

/**
 * @brief 根据手指数上报半多指坐标
 *
 * @details 至少两指时，槽 0 取两包坐标的较小值、槽 1 取较大值；单指时
 *          只使用槽 0 并清空槽 1；零指时两个槽都清空。该启发式只能给出
 *          手指的包络，符合 semi-MT 语义。
 *
 * @param[in,out] dev 输入设备
 * @param[in] a 主硬件状态
 * @param[in] b 另一硬件状态（通常为最近一次 AGM）
 * @param[in] num_fingers 触摸板报告的指数
 */

static void synaptics_report_semi_mt_data(
    input_device_t *dev, const struct synaptics_hw_state *a, const struct synaptics_hw_state *b, int num_fingers)
{
    if (num_fingers >= 2) {
        synaptics_report_semi_mt_slot(dev, 0, true, min(a->x, b->x), min(a->y, b->y));
        synaptics_report_semi_mt_slot(dev, 1, true, max(a->x, b->x), max(a->y, b->y));
    } else if (num_fingers == 1) {
        synaptics_report_semi_mt_slot(dev, 0, true, a->x, a->y);
        synaptics_report_semi_mt_slot(dev, 1, false, 0, 0);
    } else {
        synaptics_report_semi_mt_slot(dev, 0, false, 0, 0);
        synaptics_report_semi_mt_slot(dev, 1, false, 0, 0);
    }
}

/**
 * @brief 上报按键状态
 *
 * @details 始终上报左右键；能力支持时补充中键、四键的 up/down（映射为
 *          BTN_FORWARD/BTN_BACK），并按扩展按钮数量逐个上报从 BTN_0 起的
 *          按键。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] hw 本包硬件状态
 */

static void synaptics_report_buttons(struct psmouse *psmouse, const struct synaptics_hw_state *hw)
{
    input_device_t *dev            = psmouse->dev;
    struct synaptics_data *private = psmouse->private;
    int i;

    input_report_key(dev, BTN_LEFT, hw->left);
    input_report_key(dev, BTN_RIGHT, hw->right);

    if (SYN_CAP_MIDDLE_BUTTON(private->capabilities)) {
        input_report_key(dev, BTN_MIDDLE, hw->middle);
    }

    if (SYN_CAP_FOUR_BUTTON(private->capabilities)) {
        input_report_key(dev, BTN_FORWARD, hw->up);
        input_report_key(dev, BTN_BACK, hw->down);
    }

    for (i = 0; i < SYN_CAP_MULTI_BUTTON_NO(private->ext_cap); i++) {
        input_report_key(dev, BTN_0 + i, hw->ext_buttons & (1 << i));
    }
}

/**
 * @brief 上报图像传感器多指的一个槽位
 *
 * @details 选中 slot 并设置接触状态；hw 为 NULL 表示手指抬起，只更新槽
 *          状态即返回。否则上报 MT 位置（Y 翻转）与压力值。
 *
 * @param[in,out] dev 输入设备
 * @param[in] slot 槽号
 * @param[in] hw 触点状态，NULL 表示空槽
 */

static void synaptics_report_slot(input_device_t *dev, int slot, const struct synaptics_hw_state *hw)
{
    input_mt_slot(dev, slot);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, (hw != NULL));

    if (!hw) {
        return;
    }

    input_report_abs(dev, ABS_MT_POSITION_X, hw->x);
    input_report_abs(dev, ABS_MT_POSITION_Y, synaptics_invert_y(hw->y));
    input_report_abs(dev, ABS_MT_PRESSURE, hw->z);
}

/**
 * @brief 按多指状态上报完整 MT 事件并同步
 *
 * @details 触点数为 0 时清空两个槽；为 1 时根据 sgm 取值 -1/0/其他决定
 *          清空、填入槽 0 或槽 1；两指及以上时，若 sgm/agm 有效且与上次
 *          相比未变化或上次为空，则分别填入槽 0/槽 1，否则清空对应槽。
 *          随后关闭基于活动槽数的指针模拟，按触摸板报告的 count 发送
 *          手指数事件，上报按键并同步。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] mt_state 本次多指状态
 * @param[in] sgm 单指手势对应的硬件状态
 */

static void synaptics_report_mt_data(struct psmouse *psmouse, struct synaptics_mt_state *mt_state, const struct synaptics_hw_state *sgm)
{
    input_device_t *dev            = psmouse->dev;
    struct synaptics_data *private = psmouse->private;
    struct synaptics_hw_state *agm = &private->agm;
    struct synaptics_mt_state *old = &private->mt_state;

    switch (mt_state->count) {
        case 0:
            synaptics_report_slot(dev, 0, NULL);
            synaptics_report_slot(dev, 1, NULL);
            break;

        case 1:
            if (mt_state->sgm == -1) {
                synaptics_report_slot(dev, 0, NULL);
                synaptics_report_slot(dev, 1, NULL);
            } else if (mt_state->sgm == 0) {
                synaptics_report_slot(dev, 0, sgm);
                synaptics_report_slot(dev, 1, NULL);
            } else {
                synaptics_report_slot(dev, 0, NULL);
                synaptics_report_slot(dev, 1, sgm);
            }

            break;

        default:

            /*
             * If the finger slot contained in SGM is valid, and either
             * hasn't changed, or is new, then report SGM in MTB slot 0.
             * Otherwise, empty MTB slot 0.
             */
            if (mt_state->sgm != -1 && (mt_state->sgm == old->sgm || old->sgm == -1)) {
                synaptics_report_slot(dev, 0, sgm);
            } else {
                synaptics_report_slot(dev, 0, NULL);
            }

            /*
             * If the finger slot contained in AGM is valid, and either
             * hasn't changed, or is new, then report AGM in MTB slot 1.
             * Otherwise, empty MTB slot 1.
             */
            if (mt_state->agm != -1 && (mt_state->agm == old->agm || old->agm == -1)) {
                synaptics_report_slot(dev, 1, agm);
            } else {
                synaptics_report_slot(dev, 1, NULL);
            }

            break;
    }

    /* Don't use active slot count to generate BTN_TOOL events. */
    input_mt_report_pointer_emulation(dev, false);

    /* Send the number of fingers reported by touchpad itself. */
    input_mt_report_finger_count(dev, mt_state->count);

    synaptics_report_buttons(psmouse, sgm);

    input_sync(dev);
}

/**
 * @brief 处理触点总数为 0 的状态转移
 *
 * @details 直接置为 (0, -1, -1) 并清除 mt_state_lost。
 *
 * @param[in,out] private 触摸板私有数据
 * @param[out] mt_state 待写入的新状态
 */
static void synaptics_image_sensor_0f(struct synaptics_data *private, struct synaptics_mt_state *mt_state)
{
    synaptics_mt_state_set(mt_state, 0, -1, -1);
    private->mt_state_lost = false;
}

/**
 * @brief 处理触点总数为 1 的状态转移
 *
 * @details 若存在待处理 AGM 且其 z 为 0，可确定仅剩槽 0。否则按上一次
 *          count 分情况推导新的 (count, sgm, agm)：从 0 指进入时用槽 0；
 *          1 指时依据 mt_state_lost、待处理 AGM 与旧 sgm 判断是否切换到
 *          槽 1；2 指时根据丢失标记或旧 agm 推断剩余手指；3 指时无法确定
 *          槽号，置空槽并标记 mt_state_lost；4/5 指沿用 AGM-CONTACT 更新
 *          过的状态。
 *
 * @param[in,out] private 触摸板私有数据
 * @param[out] mt_state 待写入的新状态
 */
static void synaptics_image_sensor_1f(struct synaptics_data *private, struct synaptics_mt_state *mt_state)
{
    struct synaptics_hw_state *agm = &private->agm;
    struct synaptics_mt_state *old = &private->mt_state;

    /*
     * If the last AGM was (0,0,0), and there is only one finger left,
     * then we absolutely know that SGM contains slot 0, and all other
     * fingers have been removed.
     */
    if (private->agm_pending && agm->z == 0) {
        synaptics_mt_state_set(mt_state, 1, 0, -1);
        private->mt_state_lost = false;
        return;
    }

    switch (old->count) {
        case 0:
            synaptics_mt_state_set(mt_state, 1, 0, -1);
            break;

        case 1:

            /*
             * If mt_state_lost, then the previous transition was 3->1,
             * and SGM now contains either slot 0 or 1, but we don't know
             * which.  So, we just assume that the SGM now contains slot 1.
             *
             * If pending AGM and either:
             *   (a) the previous SGM slot contains slot 0, or
             *   (b) there was no SGM slot
             * then, the SGM now contains slot 1
             *
             * Case (a) happens with very rapid "drum roll" gestures, where
             * slot 0 finger is lifted and a new slot 1 finger touches
             * within one reporting interval.
             *
             * Case (b) happens if initially two or more fingers tap
             * briefly, and all but one lift before the end of the first
             * reporting interval.
             *
             * (In both these cases, slot 0 will becomes empty, so SGM
             * contains slot 1 with the new finger)
             *
             * Else, if there was no previous SGM, it now contains slot 0.
             *
             * Otherwise, SGM still contains the same slot.
             */
            if (private->mt_state_lost || (private->agm_pending && old->sgm <= 0)) {
                synaptics_mt_state_set(mt_state, 1, 1, -1);
            } else if (old->sgm == -1) {
                synaptics_mt_state_set(mt_state, 1, 0, -1);
            }

            break;

        case 2:

            /*
             * If mt_state_lost, we don't know which finger SGM contains.
             *
             * So, report 1 finger, but with both slots empty.
             * We will use slot 1 on subsequent 1->1
             */
            if (private->mt_state_lost) {
                synaptics_mt_state_set(mt_state, 1, -1, -1);
                break;
            }

            /*
             * Since the last AGM was NOT (0,0,0), it was the finger in
             * slot 0 that has been removed.
             * So, SGM now contains previous AGM's slot, and AGM is now
             * empty.
             */
            synaptics_mt_state_set(mt_state, 1, old->agm, -1);
            break;

        case 3:
            /*
             * Since last AGM was not (0,0,0), we don't know which finger
             * is left.
             *
             * So, report 1 finger, but with both slots empty.
             * We will use slot 1 on subsequent 1->1
             */
            synaptics_mt_state_set(mt_state, 1, -1, -1);
            private->mt_state_lost = true;
            break;

        case 4:
        case 5:
            /* mt_state was updated by AGM-CONTACT packet */
            break;
        default:
            break;
    }
}

/**
 * @brief 处理触点总数为 2 的状态转移
 *
 * @details 上一次为 0 指时使用 (0,1)；1 指时若旧 sgm 不小于 1，则新手指
 *          进槽 0、旧 sgm 进 AGM，否则使用 (0,1)；2 指时仅在 mt_state_lost
 *          时回退到 (0,1)，否则保持原状态；3 指时无法判断被抬起的手指，
 *          清空两个槽并置 mt_state_lost；4/5 指沿用 AGM-CONTACT 的更新。
 *
 * @param[in,out] private 触摸板私有数据
 * @param[out] mt_state 待写入的新状态
 */
static void synaptics_image_sensor_2f(struct synaptics_data *private, struct synaptics_mt_state *mt_state)
{
    struct synaptics_mt_state *old = &private->mt_state;

    switch (old->count) {
        case 0:
            synaptics_mt_state_set(mt_state, 2, 0, 1);
            break;

        case 1:

            /*
             * If previous SGM contained slot 1 or higher, SGM now contains
             * slot 0 (the newly touching finger) and AGM contains SGM's
             * previous slot.
             *
             * Otherwise, SGM still contains slot 0 and AGM now contains
             * slot 1.
             */
            if (old->sgm >= 1) {
                synaptics_mt_state_set(mt_state, 2, 0, old->sgm);
            } else {
                synaptics_mt_state_set(mt_state, 2, 0, 1);
            }

            break;

        case 2:

            /*
             * If mt_state_lost, SGM now contains either finger 1 or 2, but
             * we don't know which.
             * So, we just assume that the SGM contains slot 0 and AGM 1.
             */
            if (private->mt_state_lost) {
                synaptics_mt_state_set(mt_state, 2, 0, 1);
            }

            /*
             * Otherwise, use the same mt_state, since it either hasn't
             * changed, or was updated by a recently received AGM-CONTACT
             * packet.
             */
            break;

        case 3:
            /*
             * 3->2 transitions have two unsolvable problems:
             *  1) no indication is given which finger was removed
             *  2) no way to tell if agm packet was for finger 3
             *     before 3->2, or finger 2 after 3->2.
             *
             * So, report 2 fingers, but empty all slots.
             * We will guess slots [0,1] on subsequent 2->2.
             */
            synaptics_mt_state_set(mt_state, 2, -1, -1);
            private->mt_state_lost = true;
            break;

        case 4:
        case 5:
            /* mt_state was updated by AGM-CONTACT packet */
            break;
        default:
            break;
    }
}

/**
 * @brief 处理触点总数为 3 的状态转移
 *
 * @details 按旧 count 分情况：0 指用 (0,2)；1 指时旧 sgm 不小于 2 则
 *          AGM 沿用旧 sgm，否则用槽 2；2 指时若旧 agm 不小于 3 则新手指进
 *          槽 0；处于 mt_state_lost 时先清空槽；否则新触点槽号未知，先置
 *          AGM 为 -1，待后续 AGM 包修正；3 指时旧 agm 无效则回退 (0,2)，
 *          否则保持；4/5 指沿用 AGM-CONTACT 的更新。
 *
 * @param[in,out] private 触摸板私有数据
 * @param[out] mt_state 待写入的新状态
 */
static void synaptics_image_sensor_3f(struct synaptics_data *private, struct synaptics_mt_state *mt_state)
{
    struct synaptics_mt_state *old = &private->mt_state;

    switch (old->count) {
        case 0:
            synaptics_mt_state_set(mt_state, 3, 0, 2);
            break;

        case 1:

            /*
             * If previous SGM contained slot 2 or higher, SGM now contains
             * slot 0 (one of the newly touching fingers) and AGM contains
             * SGM's previous slot.
             *
             * Otherwise, SGM now contains slot 0 and AGM contains slot 2.
             */
            if (old->sgm >= 2) {
                synaptics_mt_state_set(mt_state, 3, 0, old->sgm);
            } else {
                synaptics_mt_state_set(mt_state, 3, 0, 2);
            }

            break;

        case 2:

            /*
             * If the AGM previously contained slot 3 or higher, then the
             * newly touching finger is in the lowest available slot.
             *
             * If SGM was previously 1 or higher, then the new SGM is
             * now slot 0 (with a new finger), otherwise, the new finger
             * is now in a hidden slot between 0 and AGM's slot.
             *
             * In all such cases, the SGM now contains slot 0, and the AGM
             * continues to contain the same slot as before.
             */
            if (old->agm >= 3) {
                synaptics_mt_state_set(mt_state, 3, 0, old->agm);
                break;
            }

            /*
             * After some 3->1 and all 3->2 transitions, we lose track
             * of which slot is reported by SGM and AGM.
             *
             * For 2->3 in this state, report 3 fingers, but empty all
             * slots, and we will guess (0,2) on a subsequent 0->3.
             *
             * To userspace, the resulting transition will look like:
             *    2:[0,1] -> 3:[-1,-1] -> 3:[0,2]
             */
            if (private->mt_state_lost) {
                synaptics_mt_state_set(mt_state, 3, -1, -1);
                break;
            }

            /*
             * If the (SGM,AGM) really previously contained slots (0, 1),
             * then we cannot know what slot was just reported by the AGM,
             * because the 2->3 transition can occur either before or after
             * the AGM packet. Thus, this most recent AGM could contain
             * either the same old slot 1 or the new slot 2.
             * Subsequent AGMs will be reporting slot 2.
             *
             * To userspace, the resulting transition will look like:
             *    2:[0,1] -> 3:[0,-1] -> 3:[0,2]
             */
            synaptics_mt_state_set(mt_state, 3, 0, -1);
            break;

        case 3:

            /*
             * If, for whatever reason, the previous agm was invalid,
             * Assume SGM now contains slot 0, AGM now contains slot 2.
             */
            if (old->agm <= 2) {
                synaptics_mt_state_set(mt_state, 3, 0, 2);
            }

            /*
             * mt_state either hasn't changed, or was updated by a recently
             * received AGM-CONTACT packet.
             */
            break;

        case 4:
        case 5:
            /* mt_state was updated by AGM-CONTACT packet */
            break;
        default:
            break;
    }
}

/**
 * @brief 处理触点总数为 4 或 5 的状态转移
 *
 * @details 该数量下 AGM-CONTACT 包已给出可靠状态，只需清除 mt_state_lost
 *          并沿用传入的 mt_state。
 *
 * @param[in,out] private 触摸板私有数据
 * @param[in] mt_state 多指状态（内容不变）
 */
static void synaptics_image_sensor_45f(struct synaptics_data *private, struct synaptics_mt_state *mt_state)
{
    /* mt_state was updated correctly by AGM-CONTACT packet */
    private->mt_state_lost = false;
}

/**
 * @brief 图像传感器包的 MT 状态机入口
 *
 * @details 以 agm->mt_state 为初值，根据 SGM 的 z/w 选择转移函数：z 为 0
 *          走 0f；w 不小于 4 走 1f；w 为 0 走 2f；w 为 1 且当前 count 不
 *          超过 3 走 3f；其余走 45f。随后上报 MT 数据，并把结果同时写回
 *          private->mt_state 与 agm->mt_state，清除 agm_pending。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in,out] sgm 本包硬件状态
 */

static void synaptics_image_sensor_process(struct psmouse *psmouse, struct synaptics_hw_state *sgm)
{
    struct synaptics_data *private = psmouse->private;
    struct synaptics_hw_state *agm = &private->agm;
    struct synaptics_mt_state  mt_state;

    /* Initialize using current mt_state (as updated by last agm) */
    mt_state = agm->mt_state;

    /*
     * Update mt_state using the new finger count and current mt_state.
     */
    if (sgm->z == 0) {
        synaptics_image_sensor_0f(private, &mt_state);
    } else if (sgm->w >= 4) {
        synaptics_image_sensor_1f(private, &mt_state);
    } else if (sgm->w == 0) {
        synaptics_image_sensor_2f(private, &mt_state);
    } else if (sgm->w == 1 && mt_state.count <= 3) {
        synaptics_image_sensor_3f(private, &mt_state);
    } else {
        synaptics_image_sensor_45f(private, &mt_state);
    }

    /* Send resulting input events to user space */
    synaptics_report_mt_data(psmouse, &mt_state, sgm);

    /* Store updated mt_state */
    private->mt_state = agm->mt_state = mt_state;
    private->agm_pending              = false;
}

/**
 * @brief 处理一个完整的 Synaptics 数据包
 *
 * @details 解析硬件状态；若返回 1（AGM 包）则直接丢弃。图像传感器走
 *          synaptics_image_sensor_process 后返回。带滚动量时累加到
 *          private->scroll，按正负方向每满 4 个单位产生一次
 *          BTN_BACK/BTN_FORWARD 点击并同步，然后返回。其余情况根据 z 与
 *          x 判断手指数与手指宽度（EXTENDED 下按 w 分支，配合多功能、
 *          笔和掌压检测能力）。支持高级手势时先上报半多指数据；再按
 *          z 大于 30 按下、z 小于 25 抬起 BTN_TOUCH，上报绝对坐标、压力、
 *          手掌宽度、手指数与按键，最后同步。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @note BTN_TOUCH 必须先于坐标事件上报，mousedev 依赖该顺序做绝对到
 *       相对的转换。
 */
static void synaptics_process_packet(struct psmouse *psmouse)
{
    input_device_t *dev            = psmouse->dev;
    struct synaptics_data *private = psmouse->private;
    struct synaptics_hw_state hw;
    int                       num_fingers;
    int                       finger_width;

    if (synaptics_parse_hw_state(psmouse->packet, private, &hw)) {
        return;
    }

    if (SYN_CAP_IMAGE_SENSOR(private->ext_cap_0c)) {
        synaptics_image_sensor_process(psmouse, &hw);
        return;
    }

    if (hw.scroll) {
        private->scroll += hw.scroll;

        while (private->scroll >= 4) {
            input_report_key(dev, BTN_BACK, !hw.down);
            input_sync(dev);
            input_report_key(dev, BTN_BACK, hw.down);
            input_sync(dev);
            private->scroll -= 4;
        }

        while (private->scroll <= -4) {
            input_report_key(dev, BTN_FORWARD, !hw.up);
            input_sync(dev);
            input_report_key(dev, BTN_FORWARD, hw.up);
            input_sync(dev);
            private->scroll += 4;
        }

        return;
    }

    if (hw.z > 0 && hw.x > 1) {
        num_fingers  = 1;
        finger_width = 5;

        if (SYN_CAP_EXTENDED(private->capabilities)) {
            switch (hw.w) {
                case 0 ... 1:
                    if (SYN_CAP_MULTIFINGER(private->capabilities)) {
                        num_fingers = hw.w + 2;
                    }

                    break;

                case 2:
                    if (SYN_MODEL_PEN(private->model_id)) {
                        /* Nothing, treat a pen as a single finger */
                    }

                    break;

                case 4 ... 15:
                    if (SYN_CAP_PALMDETECT(private->capabilities)) {
                        finger_width = hw.w;
                    }

                    break;
                default:
                    break;
            }
        }
    } else {
        num_fingers  = 0;
        finger_width = 0;
    }

    if (SYN_CAP_ADV_GESTURE(private->ext_cap_0c)) {
        synaptics_report_semi_mt_data(dev, &hw, &private->agm, num_fingers);
    }

    /* Post events
     * BTN_TOUCH has to be first as mousedev relies on it when doing
     * absolute -> relative conversion
     */
    if (hw.z > 30) {
        input_report_key(dev, BTN_TOUCH, 1);
    }

    if (hw.z < 25) {
        input_report_key(dev, BTN_TOUCH, 0);
    }

    if (num_fingers > 0) {
        input_report_abs(dev, ABS_X, hw.x);
        input_report_abs(dev, ABS_Y, synaptics_invert_y(hw.y));
    }

    input_report_abs(dev, ABS_PRESSURE, hw.z);

    if (SYN_CAP_PALMDETECT(private->capabilities)) {
        input_report_abs(dev, ABS_TOOL_WIDTH, finger_width);
    }

    input_report_key(dev, BTN_TOOL_FINGER, num_fingers == 1);

    if (SYN_CAP_MULTIFINGER(private->capabilities)) {
        input_report_key(dev, BTN_TOOL_DOUBLETAP, num_fingers == 2);
        input_report_key(dev, BTN_TOOL_TRIPLETAP, num_fingers == 3);
    }

    synaptics_report_buttons(psmouse, &hw);

    input_sync(dev);
}

/**
 * @brief 按包类型校验单个字节
 *
 * @details idx 必须在 0 到 4 之间，越界返回 0。NEWABS 与 NEWABS_RELAXED
 *          使用宽松掩码，NEWABS_STRICT 使用严格掩码，OLDABS 使用旧式
 *          掩码；只有 (packet[idx] & mask) 等于对应结果值才算合法。未知
 *          包类型打印错误并返回 0。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] idx 字节下标（0 到 4）
 * @param[in] pkt_type 包类型
 *
 * @return 1 表示合法，0 表示非法
 */

static int synaptics_validate_byte(struct psmouse *psmouse, int idx, unsigned char pkt_type)
{
    static const unsigned char newabs_mask[]     = {0xC8, 0x00, 0x00, 0xC8, 0x00};
    static const unsigned char newabs_rel_mask[] = {0xC0, 0x00, 0x00, 0xC0, 0x00};
    static const unsigned char newabs_rslt[]     = {0x80, 0x00, 0x00, 0xC0, 0x00};
    static const unsigned char oldabs_mask[]     = {0xC0, 0x60, 0x00, 0xC0, 0x60};
    static const unsigned char oldabs_rslt[]     = {0xC0, 0x00, 0x00, 0x80, 0x00};
    const unsigned char       *packet            = psmouse->packet;

    if (idx < 0 || idx > 4) {
        return 0;
    }

    switch (pkt_type) {

        case SYN_NEWABS:
        case SYN_NEWABS_RELAXED:
            return (packet[idx] & newabs_rel_mask[idx]) == newabs_rslt[idx];

        case SYN_NEWABS_STRICT:
            return (packet[idx] & newabs_mask[idx]) == newabs_rslt[idx];

        case SYN_OLDABS:
            return (packet[idx] & oldabs_mask[idx]) == oldabs_rslt[idx];

        default:
            psmouse_err(psmouse, "unknown packet type %d\n", pkt_type);
            return 0;
    }
}

/**
 * @brief 判定绝对模式包的严格校验类型
 *
 * @details 用 SYN_NEWABS_STRICT 逐字节校验当前 6 字节包的前 5 字节；任一
 *          字节不合法就告警并退回宽松校验，全部通过则保持严格校验。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return SYN_NEWABS_STRICT 或 SYN_NEWABS_RELAXED
 */

static unsigned char synaptics_detect_pkt_type(struct psmouse *psmouse)
{
    int i;

    for (i = 0; i < 5; i++) {
        if (!synaptics_validate_byte(psmouse, i, SYN_NEWABS_STRICT)) {
            psmouse_info(psmouse, "using relaxed packet validation\n");
            return SYN_NEWABS_RELAXED;
        }
    }

    return SYN_NEWABS_STRICT;
}

/**
 * @brief 绝对模式下的协议字节处理回调
 *
 * @details 收满 6 字节后，若包类型仍为 SYN_NEWABS 则先做一次严格/宽松
 *          判定。支持直通且当前包是直通包时转发给子端口（存在 pt_port
 *          时），否则交给 synaptics_process_packet；随后返回整包。未收满
 *          时按当前包类型校验刚到的字节，返回好数据或坏数据。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return PSMOUSE_FULL_PACKET、PSMOUSE_GOOD_DATA 或 PSMOUSE_BAD_DATA
 */

static psmouse_ret_t synaptics_process_byte(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;

    if (psmouse->pktcnt >= 6) { /* Full packet received */
        if (unlikely(private->pkt_type == SYN_NEWABS)) {
            private->pkt_type = synaptics_detect_pkt_type(psmouse);
        }

        if (SYN_CAP_PASS_THROUGH(private->capabilities) && synaptics_is_pt_packet(psmouse->packet)) {
            if (private->pt_port) {
                synaptics_pass_pt_packet(private->pt_port, psmouse->packet);
            }
        } else {
            synaptics_process_packet(psmouse);
        }

        return PSMOUSE_FULL_PACKET;
    }

    return synaptics_validate_byte(psmouse, psmouse->pktcnt - 1, private->pkt_type) ? PSMOUSE_GOOD_DATA : PSMOUSE_BAD_DATA;
}

/**
 * @brief 设置绝对坐标轴的范围与分辨率
 *
 * @details 若设备未报告最小/最大坐标则使用名义值。支持缩减滤波能力时
 *          把 fuzz 设为 SYN_REDUCED_FILTER_FUZZ，否则为 0。最后把私有
 *          数据中的 x/y 分辨率写入对应坐标轴。
 *
 * @param[in,out] dev 输入设备
 * @param[in] private 触摸板私有数据
 * @param[in] x_code x 轴编码（ABS_X 或 ABS_MT_POSITION_X）
 * @param[in] y_code y 轴编码（ABS_Y 或 ABS_MT_POSITION_Y）
 */
static void set_abs_position_params(input_device_t *dev, struct synaptics_data *private, int x_code, int y_code)
{
    int x_min = private->x_min ?: XMIN_NOMINAL;
    int x_max = private->x_max ?: XMAX_NOMINAL;
    int y_min = private->y_min ?: YMIN_NOMINAL;
    int y_max = private->y_max ?: YMAX_NOMINAL;
    int fuzz  = SYN_CAP_REDUCED_FILTERING(private->ext_cap_0c) ? SYN_REDUCED_FILTER_FUZZ : 0;

    input_set_abs_params(dev, x_code, x_min, x_max, fuzz, 0);
    input_set_abs_params(dev, y_code, y_min, y_max, fuzz, 0);
    input_abs_set_res(dev, x_code, private->x_res);
    input_abs_set_res(dev, y_code, private->y_res);
}

/**
 * @brief 根据设备能力配置输入设备的事件位与坐标轴
 *
 * @details 两种模式都需要 POINTER 属性、EV_KEY 与左右键，支持中键时再
 *          加上 BTN_MIDDLE。相对模式只设置 EV_REL 与 REL_X/REL_Y 后返回。
 *          绝对模式设置 EV_ABS、ABS_X/ABS_Y 与 0 到 255 的 ABS_PRESSURE；
 *          图像传感器额外申请 2 个 MT 槽、MT 坐标与压力，并支持四击/五击；
 *          仅支持高级手势时按 semi-MT 申请 2 个槽与 MT 坐标。随后按能力
 *          配置手掌宽度、BTN_TOUCH、单指/双指/三指工具键、四键或中键对应
 *          的前进/后退键以及扩展按钮，并清除相对轴位。Clickpad 设备置
 *          BUTTONPAD 属性并清除右键与中键。
 *
 * @param[in,out] dev 输入设备
 * @param[in] private 触摸板私有数据
 */

static void set_input_params(input_device_t *dev, struct synaptics_data *private)
{
    int i;

    /* Things that apply to both modes */
    __set_bit(INPUT_PROPERTIES_POINTER, dev->propbit);
    __set_bit(EV_KEY, dev->evbit);
    __set_bit(BTN_LEFT, dev->keybit);
    __set_bit(BTN_RIGHT, dev->keybit);

    if (SYN_CAP_MIDDLE_BUTTON(private->capabilities)) {
        __set_bit(BTN_MIDDLE, dev->keybit);
    }

    if (!private->absolute_mode) {
        /* Relative mode */
        __set_bit(EV_REL, dev->evbit);
        __set_bit(REL_X, dev->relbit);
        __set_bit(REL_Y, dev->relbit);
        return;
    }

    /* Absolute mode */
    __set_bit(EV_ABS, dev->evbit);
    set_abs_position_params(dev, private, ABS_X, ABS_Y);
    input_set_abs_params(dev, ABS_PRESSURE, 0, 255, 0, 0);

    if (SYN_CAP_IMAGE_SENSOR(private->ext_cap_0c)) {
        input_mt_init_slots(dev, 2, 0);
        set_abs_position_params(dev, private, ABS_MT_POSITION_X, ABS_MT_POSITION_Y);
        /* Image sensors can report per-contact pressure */
        input_set_abs_params(dev, ABS_MT_PRESSURE, 0, 255, 0, 0);

        /* Image sensors can signal 4 and 5 finger clicks */
        __set_bit(BTN_TOOL_QUADTAP, dev->keybit);
        __set_bit(BTN_TOOL_QUINTTAP, dev->keybit);
    } else if (SYN_CAP_ADV_GESTURE(private->ext_cap_0c)) {
        /* Non-image sensors with AGM use semi-mt */
        __set_bit(INPUT_PROPERTIES_SEMI_MT, dev->propbit);
        input_mt_init_slots(dev, 2, 0);
        set_abs_position_params(dev, private, ABS_MT_POSITION_X, ABS_MT_POSITION_Y);
    }

    if (SYN_CAP_PALMDETECT(private->capabilities)) {
        input_set_abs_params(dev, ABS_TOOL_WIDTH, 0, 15, 0, 0);
    }

    __set_bit(BTN_TOUCH, dev->keybit);
    __set_bit(BTN_TOOL_FINGER, dev->keybit);

    if (SYN_CAP_MULTIFINGER(private->capabilities)) {
        __set_bit(BTN_TOOL_DOUBLETAP, dev->keybit);
        __set_bit(BTN_TOOL_TRIPLETAP, dev->keybit);
    }

    if (SYN_CAP_FOUR_BUTTON(private->capabilities) || SYN_CAP_MIDDLE_BUTTON(private->capabilities)) {
        __set_bit(BTN_FORWARD, dev->keybit);
        __set_bit(BTN_BACK, dev->keybit);
    }

    for (i = 0; i < SYN_CAP_MULTI_BUTTON_NO(private->ext_cap); i++) {
        __set_bit(BTN_0 + i, dev->keybit);
    }

    __clear_bit(EV_REL, dev->evbit);
    __clear_bit(REL_X, dev->relbit);
    __clear_bit(REL_Y, dev->relbit);

    if (SYN_CAP_CLICKPAD(private->ext_cap_0c)) {
        __set_bit(INPUT_PROPERTIES_BUTTONPAD, dev->propbit);
        /* Clickpads report only left button */
        __clear_bit(BTN_RIGHT, dev->keybit);
        __clear_bit(BTN_MIDDLE, dev->keybit);
    }
}

#if 0
/**
 * @brief 读取禁用手势开关（未编译）
 *
 * @details 把 private->disable_gesture 以字符 0 或 1 输出，并附带换行。
 *          该函数位于 \#if 0 块中，当前不会参与编译。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] data 属性回调的未使用参数
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t synaptics_show_disable_gesture(struct psmouse *psmouse,
        void *data, char *buf)
{
    struct synaptics_data *private = psmouse->private;

    return sprintf(buf, "%c\n", private->disable_gesture ? '1' : '0');
}

/**
 * @brief 设置禁用手势开关（未编译）
 *
 * @details 以十进制解析输入，只接受 0 或 1，其他值返回 -EINVAL；值未变化
 *          时直接返回 len。变化时更新私有字段与模式字节中的
 *          SYN_BIT_DISABLE_GESTURE 位并下发模式命令，命令失败返回 -EIO。
 *          该函数位于 \#if 0 块中，当前不会参与编译。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] data 属性回调的未使用参数
 * @param[in] buf 用户输入缓冲区
 * @param[in] len 输入长度
 *
 * @return 成功返回 len，解析或校验失败返回负错误码
 */

static ssize_t synaptics_set_disable_gesture(struct psmouse *psmouse,
        void *data, const char *buf,
        size_t len)
{
    struct synaptics_data *private = psmouse->private;
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    if (value > 1)
        return -EINVAL;

    if (value == private->disable_gesture)
        return len;

    private->disable_gesture = value;

    if (value)
        private->mode |= SYN_BIT_DISABLE_GESTURE;
    else
        private->mode &= ~SYN_BIT_DISABLE_GESTURE;

    if (synaptics_mode_cmd(psmouse, private->mode))
        return -EIO;

    return len;
}

PSMOUSE_DEFINE_ATTR(disable_gesture, S_IWUSR | S_IRUGO, NULL,
                    synaptics_show_disable_gesture,
                    synaptics_set_disable_gesture);
#endif

/**
 * @brief 断开 Synaptics 驱动
 *
 * @details 把触摸板复位为相对模式，释放私有数据并把 psmouse->private
 *          置空。原本用于删除 disable_gesture 属性的代码位于 \#if 0 中，
 *          当前不执行。
 *
 * @param[in,out] psmouse PS/2 设备
 */

static void synaptics_disconnect(struct psmouse *psmouse)
{
    struct synaptics_data *private = psmouse->private;

#if 0

    if (!private->absolute_mode && SYN_ID_DISGEST_SUPPORTED(private->identity))
        device_remove_file(&psmouse->ps2dev.serio->dev,
                           &psmouse_attr_disable_gesture.dattr);

#endif

    synaptics_reset(psmouse);
    kfree(private);
    psmouse->private = NULL;
}

/**
 * @brief 重新连接并校验触摸板
 *
 * @details 先保存一份私有数据副本；最多重试 3 次执行 psmouse_reset 与
 *          synaptics_detect，重试前等待 1 秒以便设备完成校准。识别成功后
 *          重新查询硬件并下发模式，若 identity、model_id、capabilities
 *          或 ext_cap 与重连前不一致则报错，防止硬件被更换。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示重连成功，-1 表示识别、初始化失败或硬件身份变化
 */

static int synaptics_reconnect(struct psmouse *psmouse)
{
    struct synaptics_data *private    = psmouse->private;
    struct synaptics_data old_private = *private;
    int                   retry       = 0;
    int                   error;

    do {
        psmouse_reset(psmouse);

        if (retry) {
            /*
             * On some boxes, right after resuming, the touchpad
             * needs some time to finish initializing (I assume
             * it needs time to calibrate) and start responding
             * to Synaptics-specific queries, so let's wait a
             * bit.
             */
            ssleep(1);
        }

        error = synaptics_detect(psmouse, 0);
    } while (error && ++retry < 3);

    if (error) {
        return -1;
    }

    if (retry > 1) {
        psmouse_dbg(psmouse, "reconnected after %d tries\n", retry);
    }

    if (synaptics_query_hardware(psmouse)) {
        psmouse_err(psmouse, "Unable to query device.\n");
        return -1;
    }

    if (synaptics_set_mode(psmouse)) {
        psmouse_err(psmouse, "Unable to initialize device.\n");
        return -1;
    }

    if (old_private.identity != private->identity || old_private.model_id != private->model_id || old_private.capabilities != private->capabilities ||
        old_private.ext_cap != private->ext_cap) {
        psmouse_err(
            psmouse, "hardware appears to be different: id(%ld-%ld), model(%ld-%ld), caps(%lx-%lx), ext(%lx-%lx).\n", old_private.identity,
            private->identity, old_private.model_id, private->model_id, old_private.capabilities, private->capabilities, old_private.ext_cap,
            private->ext_cap);
        return -1;
    }

    return 0;
}

static bool impaired_toshiba_kbc;

static const struct dmi_system_id __initconst toshiba_dmi_table[] = {
#if defined(CONFIG_DMI) && defined(CONFIG_X86)
    {
                                                  /* Toshiba Satellite */
        .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_NAME, "Satellite"),
            }, },
    {
                                                  /* Toshiba Dynabook */
        .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_NAME, "dynabook"),
            }, },
    {
                                                  /* Toshiba Portege M300 */
        .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_NAME, "PORTEGE M300"),
            }, },
    {
                                                  /* Toshiba Portege M300 */
        .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "TOSHIBA"),
                DMI_MATCH(DMI_PRODUCT_NAME, "Portable PC"),
                DMI_MATCH(DMI_PRODUCT_VERSION, "Version 1.0"),
            }, },
#endif
    {}
};

static bool broken_olpc_ec;

static const struct dmi_system_id __initconst olpc_dmi_table[] = {
#if defined(CONFIG_DMI) && defined(CONFIG_OLPC)
    {
                                                   /* OLPC XO-1 or XO-1.5 */
        .matches =
            {
                DMI_MATCH(DMI_SYS_VENDOR, "OLPC"),
                DMI_MATCH(DMI_PRODUCT_NAME, "XO"),
            }, },
#endif
    {}
};

/**
 * @brief 识别存在兼容性缺陷的平台
 *
 * @details 通过 DMI 表匹配 Toshiba Satellite/dynabook/Portege 与 OLPC XO，
 *          分别置位 impaired_toshiba_kbc 和 broken_olpc_ec，供初始化时
 *          限速或拒绝绝对模式。
 */

void __init synaptics_module_init(void)
{
    impaired_toshiba_kbc = dmi_check_system(toshiba_dmi_table);
    broken_olpc_ec       = dmi_check_system(olpc_dmi_table);
}

/**
 * @brief Synaptics 设备的公共初始化例程
 *
 * @details 绝对模式且检测到 OLPC XO 时直接返回 -ENODEV，避免其 EC 被
 *          绝对模式包淹没。随后分配私有数据、复位设备、查询硬件，记录
 *          绝对模式与禁用手势设置并下发模式。根据 NEWABS 型号选择包类型，
 *          打印硬件信息后配置输入设备能力，并把型号编码进
 *          psmouse->model。绝对模式安装 6 字节处理回调，相对模式沿用标准
 *          PS/2 的 3 字节回调；再挂接速率设置、断开、重连与清理回调，
 *          关闭额外重同步。支持直通时创建子端口；Toshiba 平台在高速率下
 *          降为 40 pps；相对模式且支持禁手势时创建 sysfs 属性（当前
 *          \#if 0 分支直接令 err 为 0）。
 *
 * @param[in,out] psmouse PS/2 设备
 * @param[in] absolute_mode 是否启用绝对模式
 *
 * @return 0 表示成功，-ENODEV 表示 OLPC 拒绝绝对模式，-ENOMEM 表示
 *         内存不足，其他负值表示硬件查询或模式设置失败
 *
 * @note 属代码现状，本批仅登记不改：init_fail 只释放 private，未把
 *       psmouse->private 置空，失败返回后该指针悬空。
 */

static int __synaptics_init(struct psmouse *psmouse, bool absolute_mode)
{
    struct synaptics_data *private;
    int err = -1;

    /*
     * The OLPC XO has issues with Synaptics' absolute mode; the constant
     * packet spew overloads the EC such that key presses on the keyboard
     * are missed.  Given that, don't even attempt to use Absolute mode.
     * Relative mode seems to work just fine.
     */
    if (absolute_mode && broken_olpc_ec) {
        psmouse_info(psmouse, "OLPC XO detected, not enabling Synaptics protocol.\n");
        return -ENODEV;
    }

    psmouse->private = private = kzalloc(sizeof(struct synaptics_data), GFP_KERNEL);

    if (!private) {
        return -ENOMEM;
    }

    psmouse_reset(psmouse);

    if (synaptics_query_hardware(psmouse)) {
        psmouse_err(psmouse, "Unable to query device.\n");
        goto init_fail;
    }

    private->absolute_mode = absolute_mode;

    if (SYN_ID_DISGEST_SUPPORTED(private->identity)) {
        private->disable_gesture = true;
    }

    if (synaptics_set_mode(psmouse)) {
        psmouse_err(psmouse, "Unable to initialize device.\n");
        goto init_fail;
    }

    private->pkt_type = SYN_MODEL_NEWABS(private->model_id) ? SYN_NEWABS : SYN_OLDABS;

    psmouse_info(
        psmouse, "Touchpad model: %ld, fw: %ld.%ld, id: %#lx, caps: %#lx/%#lx/%#lx, board id: %lu, fw id: %lu\n", SYN_ID_MODEL(private->identity),
        SYN_ID_MAJOR(private->identity), SYN_ID_MINOR(private->identity), private->model_id, private->capabilities, private->ext_cap,
        private->ext_cap_0c, private->board_id, private->firmware_id);

    set_input_params(psmouse->dev, private);

    /*
     * Encode touchpad model so that it can be used to set
     * input device->id.version and be visible to userspace.
     * Because version is uint16_t we have to drop something.
     * Hardware info bits seem to be good candidates as they
     * are documented to be for Synaptics corp. internal use.
     */
    psmouse->model = ((private->model_id & 0x00ff0000) >> 8) | (private->model_id & 0x000000ff);

    if (absolute_mode) {
        psmouse->protocol_handler = synaptics_process_byte;
        psmouse->pktsize          = 6;
    } else {
        /* Relative mode follows standard PS/2 mouse protocol */
        psmouse->protocol_handler = psmouse_process_byte;
        psmouse->pktsize          = 3;
    }

    psmouse->set_rate    = synaptics_set_rate;
    psmouse->disconnect  = synaptics_disconnect;
    psmouse->reconnect   = synaptics_reconnect;
    psmouse->cleanup     = synaptics_reset;
    /* Synaptics can usually stay in sync without extra help */
    psmouse->resync_time = 0;

    if (SYN_CAP_PASS_THROUGH(private->capabilities)) {
        synaptics_pt_create(psmouse);
    }

    /*
     * Toshiba's KBC seems to have trouble handling data from
     * Synaptics at full rate.  Switch to a lower rate (roughly
     * the same rate as a standard PS/2 mouse).
     */
    if (psmouse->rate >= 80 && impaired_toshiba_kbc) {
        psmouse_info(psmouse, "Toshiba %s detected, limiting rate to 40pps.\n", dmi_get_system_info(DMI_PRODUCT_NAME));
        psmouse->rate = 40;
    }

    if (!private->absolute_mode && SYN_ID_DISGEST_SUPPORTED(private->identity)) {
#if 0
        err = device_create_file(&psmouse->ps2dev.serio->dev,
                                 &psmouse_attr_disable_gesture.dattr);
#else
        err = 0;
#endif

        if (err) {
            psmouse_err(psmouse, "Failed to create disable_gesture attribute (%d)", err);
            goto init_fail;
        }
    }

    return 0;

init_fail:
    kfree(private);
    return err;
}

/**
 * @brief 以绝对模式初始化 Synaptics 触摸板
 *
 * @details 直接以 absolute_mode 为 true 调用 __synaptics_init，使驱动
 *          使用 6 字节绝对包协议。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，否则为 __synaptics_init 返回的负错误码
 */

int synaptics_init(struct psmouse *psmouse)
{
    return __synaptics_init(psmouse, true);
}

/**
 * @brief 以相对模式初始化 Synaptics 触摸板
 *
 * @details 以 absolute_mode 为 false 调用 __synaptics_init，设备继续按
 *          标准 PS/2 相对鼠标协议上报。
 *
 * @param[in,out] psmouse PS/2 设备
 *
 * @return 0 表示成功，否则为 __synaptics_init 返回的负错误码
 */

int synaptics_init_relative(struct psmouse *psmouse)
{
    return __synaptics_init(psmouse, false);
}

/**
 * @brief 查询是否编译了 Synaptics 支持
 *
 * @return 恒为 true
 */

bool synaptics_supported(void)
{
    return true;
}

#else  /* CONFIG_MOUSE_PS2_SYNAPTICS */

/**
 * @brief 未启用 Synaptics 支持时的模块初始化空实现
 */
void __init synaptics_module_init(void) {}

/**
 * @brief 未启用 Synaptics 支持时的初始化桩
 *
 * @details CONFIG_MOUSE_PS2_SYNAPTICS 关闭时使用，直接报告不支持。
 *
 * @param[in] psmouse PS/2 设备（未使用）
 *
 * @return 恒为 -ENOSYS
 */

int synaptics_init(struct psmouse *psmouse)
{
    return -ENOSYS;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











bool synaptics_supported(void)
{
    return false;
}

#endif /* CONFIG_MOUSE_PS2_SYNAPTICS */
