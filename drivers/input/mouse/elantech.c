/**
 * @file drivers/input/mouse/elantech.c
 * @brief 中文简要说明
 */
/*
 * Elantech Touchpad driver (v6)
 *
 * Copyright (C) 2007-2009 Arjan Opmeer <arjan@opmeer.net>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation.
 *
 * Trademarks are the property of their respective owners.
 */

#include "elantech.h"
#include <linux/delay.h>
#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/libps2.h>
#include <linux/module.h>
#include <linux/serio.h>
#include <linux/slab.h>
#include "psmouse.h"

#define elantech_debug(fmt, ...)                                                                                                                     \
    do {                                                                                                                                             \
        if (etd->debug)                                                                                                                              \
            psmouse_printk(KERN_DEBUG, psmouse, fmt, ##__VA_ARGS__);                                                                                 \
    } while (0)

/**
 * @brief 以 Synaptics 风格的分片命令查询设备，返回 3 字节响应
 *
 * @details 先用 psmouse_sliced_command 把命令字节 c 拆成 2 bit 片段经 SETRES
 *          下发，再用 PSMOUSE_CMD_GETINFO 读取响应到 param。任一步失败都会打印
 *          错误日志并返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] c 命令字节（ETP_* 查询命令）
 * @param[out] param 至少 3 字节的响应缓冲区
 *
 * @return 0 成功，-1 表示命令发送或读取失败
 */
static int synaptics_send_cmd(struct psmouse *psmouse, unsigned char c, unsigned char *param)
{
    if (psmouse_sliced_command(psmouse, c) || ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        psmouse_err(psmouse, "%s query 0x%02x failed.\n", __func__, c);
        return -1;
    }

    return 0;
}

/**
 * @brief 以 v3 及以后硬件支持的快速命令查询设备
 *
 * @details 依次发送 ETP_PS2_CUSTOM_COMMAND（0xf8）、命令字节 c，再用
 *          PSMOUSE_CMD_GETINFO 读取响应到 param。任一步失败都会打印错误日志并
 *          返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] c 命令字节（ETP_* 查询命令）
 * @param[out] param 至少 3 字节的响应缓冲区
 *
 * @return 0 成功，-1 表示命令发送或读取失败
 */
static int elantech_send_cmd(struct psmouse *psmouse, unsigned char c, unsigned char *param)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;

    if (ps2_command(ps2dev, NULL, ETP_PS2_CUSTOM_COMMAND) || ps2_command(ps2dev, NULL, c) || ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        psmouse_err(psmouse, "%s query 0x%02x failed.\n", __func__, c);
        return -1;
    }

    return 0;
}

/**
 * @brief 带重试的 ps2_command 封装
 *
 * @details 最多尝试 ETP_PS2_COMMAND_TRIES（3）次；某次成功立即返回，失败则递减
 *          计数、打印调试信息并 msleep(ETP_PS2_COMMAND_DELAY)（500 ms）后重试。
 *          全部失败时打印错误日志并返回最后一次的错误码。调试输出受 etd->debug
 *          控制。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] param 命令响应缓冲区，可为 NULL
 * @param[in] command 交由 ps2_command 解析的编码命令
 *
 * @return 0 成功，非 0 为 ps2_command 的错误码（重试耗尽后仍失败）
 */
static int elantech_ps2_command(struct psmouse *psmouse, unsigned char *param, int command)
{
    struct ps2dev        *ps2dev = &psmouse->ps2dev;
    struct elantech_data *etd    = psmouse->private;
    int                   rc;
    int                   tries = ETP_PS2_COMMAND_TRIES;

    do {
        rc = ps2_command(ps2dev, param, command);

        if (rc == 0) {
            break;
        }

        tries--;
        elantech_debug("retrying ps2 command 0x%02x (%d).\n", command, tries);
        msleep(ETP_PS2_COMMAND_DELAY);
    } while (tries > 0);

    if (rc) {
        psmouse_err(psmouse, "ps2 command 0x%02x failed.\n", command);
    }

    return rc;
}

/**
 * @brief 读取 Elantech 触摸板的一个内部寄存器
 *
 * @details 先做地址合法性检查：reg 必须在 0x07～0x26 之间，且不能落在
 *          0x12～0x1F 这段保留区间，否则直接返回 -1 而不发起任何 I/O。随后按
 *          etd->hw_version 选择访问序列：
 *          - v1：两次分片命令（ETP_REGISTER_READ、reg）+ GETINFO；
 *          - v2：CUSTOM、ETP_REGISTER_READ、CUSTOM、reg、GETINFO，均带重试；
 *          - v3/v4：CUSTOM、ETP_REGISTER_READWRITE、CUSTOM、reg、GETINFO；
 *          - 其他版本：不做任何操作。
 *          成功时 v1～v3 取 param[0]、v4 取 param[1] 写入 val；失败时打印错误
 *          并返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] reg 寄存器地址
 * @param[out] val 接收读到的寄存器值
 *
 * @return 0 成功，-1 表示地址非法或命令失败
 */
static int elantech_read_reg(struct psmouse *psmouse, unsigned char reg, unsigned char *val)
{
    struct elantech_data *etd = psmouse->private;
    unsigned char         param[3];
    int                   rc = 0;

    if (reg < 0x07 || reg > 0x26) {
        return -1;
    }

    if (reg > 0x11 && reg < 0x20) {
        return -1;
    }

    switch (etd->hw_version) {
        case 1:
            if (psmouse_sliced_command(psmouse, ETP_REGISTER_READ) || psmouse_sliced_command(psmouse, reg) ||
                ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_GETINFO)) {
                rc = -1;
            }

            break;

        case 2:
            if (elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_READ) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, reg) ||
                elantech_ps2_command(psmouse, param, PSMOUSE_CMD_GETINFO)) {
                rc = -1;
            }

            break;

        case 3 ... 4:
            if (elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_READWRITE) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, reg) ||
                elantech_ps2_command(psmouse, param, PSMOUSE_CMD_GETINFO)) {
                rc = -1;
            }

            break;
        default:
            break;
    }

    if (rc) {
        psmouse_err(psmouse, "failed to read register 0x%02x.\n", reg);
    } else if (etd->hw_version != 4) {
        *val = param[0];
    } else {
        *val = param[1];
    }

    return rc;
}

/**
 * @brief 写入 Elantech 触摸板的一个内部寄存器
 *
 * @details 与 elantech_read_reg 相同的地址检查（0x07～0x26，排除 0x12～0x1F），
 *          非法地址直接返回 -1。按 etd->hw_version 选择写入序列：
 *          - v1：分片命令 ETP_REGISTER_WRITE、reg、val，最后 SETSCALE11 提交；
 *          - v2：CUSTOM、ETP_REGISTER_WRITE、CUSTOM、reg、CUSTOM、val、
 *            SETSCALE11；
 *          - v3：同上但用 ETP_REGISTER_READWRITE；
 *          - v4：在写 val 之前多插入一组 CUSTOM、ETP_REGISTER_READWRITE；
 *          - 其他版本：不做任何操作。
 *          失败时打印错误日志并返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] reg 寄存器地址
 * @param[in] val 待写入的值
 *
 * @return 0 成功，-1 表示地址非法或命令失败
 */
static int elantech_write_reg(struct psmouse *psmouse, unsigned char reg, unsigned char val)
{
    struct elantech_data *etd = psmouse->private;
    int                   rc  = 0;

    if (reg < 0x07 || reg > 0x26) {
        return -1;
    }

    if (reg > 0x11 && reg < 0x20) {
        return -1;
    }

    switch (etd->hw_version) {
        case 1:
            if (psmouse_sliced_command(psmouse, ETP_REGISTER_WRITE) || psmouse_sliced_command(psmouse, reg) || psmouse_sliced_command(psmouse, val) ||
                ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_SETSCALE11)) {
                rc = -1;
            }

            break;

        case 2:
            if (elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_WRITE) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, reg) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, val) ||
                elantech_ps2_command(psmouse, NULL, PSMOUSE_CMD_SETSCALE11)) {
                rc = -1;
            }

            break;

        case 3:
            if (elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_READWRITE) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, reg) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, val) ||
                elantech_ps2_command(psmouse, NULL, PSMOUSE_CMD_SETSCALE11)) {
                rc = -1;
            }

            break;

        case 4:
            if (elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_READWRITE) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, reg) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, ETP_REGISTER_READWRITE) ||
                elantech_ps2_command(psmouse, NULL, ETP_PS2_CUSTOM_COMMAND) || elantech_ps2_command(psmouse, NULL, val) ||
                elantech_ps2_command(psmouse, NULL, PSMOUSE_CMD_SETSCALE11)) {
                rc = -1;
            }

            break;
        default:
            break;
    }

    if (rc) {
        psmouse_err(psmouse, "failed to write register 0x%02x with value 0x%02x.\n", reg, val);
    }

    return rc;
}

/**
 * @brief 把当前数据包的每个字节以十六进制打印到日志
 *
 * @details 先输出不带换行的 "PS/2 packet ["，再按 psmouse->pktsize 逐个用
 *          printk 输出 0x%02x（字节之间用逗号分隔），最后补上 "]
"。仅用于
 *          调试（etd->debug 大于 1 时被调用）。
 *
 * @param[in] psmouse psmouse 设备，packet 与 pktsize 为待打印内容
 */
static void elantech_packet_dump(struct psmouse *psmouse)
{
    int i;

    psmouse_printk(KERN_DEBUG, psmouse, "PS/2 packet [");

    for (i = 0; i < psmouse->pktsize; i++) {
        printk("%s0x%02x ", i ? ", " : " ", psmouse->packet[i]);
    }

    printk("]\n");
}

/**
 * @brief 解析 v1 硬件的 4 字节绝对模式包并上报输入事件
 *
 * @details 手指数量按固件版本解码：固件低于 0x020000 时取 byte1 的 bit7 加上
 *          bit5:4；否则取 byte0 的 bit7:6。若 etd->jumpy_cursor 置位且本包恰为
 *          单指，则丢弃前两次单指报告（single_finger_reports 计数），避免光标
 *          跳变；手指数不为 1 时清空该计数。随后上报 BTN_TOUCH，手指非零时用
 *          byte1 的高 2 位与 byte2/byte3 组合出 ABS_X、ABS_Y（Y 轴用 y_max 取反），
 *          再上报单指/双指/三指工具键、左右键，以及老固件带摇杆能力时的
 *          BTN_FORWARD、BTN_BACK，最后 input_sync。
 *
 * @param[in] psmouse psmouse 设备，packet 已凑满 4 字节
 */
static void elantech_report_absolute_v1(struct psmouse *psmouse)
{
    input_device_t       *dev    = psmouse->dev;
    struct elantech_data *etd    = psmouse->private;
    unsigned char        *packet = psmouse->packet;
    int                   fingers;

    if (etd->fw_version < 0x020000) {
        /*
         * byte 0:  D   U  p1  p2   1  p3   R   L
         * byte 1:  f   0  th  tw  x9  x8  y9  y8
         */
        fingers = ((packet[1] & 0x80) >> 7) + ((packet[1] & 0x30) >> 4);
    } else {
        /*
         * byte 0: n1  n0  p2  p1   1  p3   R   L
         * byte 1:  0   0   0   0  x9  x8  y9  y8
         */
        fingers = (packet[0] & 0xc0) >> 6;
    }

    if (etd->jumpy_cursor) {
        if (fingers != 1) {
            etd->single_finger_reports = 0;
        } else if (etd->single_finger_reports < 2) {
            /* Discard first 2 reports of one finger, bogus */
            etd->single_finger_reports++;
            elantech_debug("discarding packet\n");
            return;
        }
    }

    input_report_key(dev, BTN_TOUCH, fingers != 0);

    /*
     * byte 2: x7  x6  x5  x4  x3  x2  x1  x0
     * byte 3: y7  y6  y5  y4  y3  y2  y1  y0
     */
    if (fingers) {
        input_report_abs(dev, ABS_X, ((packet[1] & 0x0c) << 6) | packet[2]);
        input_report_abs(dev, ABS_Y, etd->y_max - (((packet[1] & 0x03) << 8) | packet[3]));
    }

    input_report_key(dev, BTN_TOOL_FINGER, fingers == 1);
    input_report_key(dev, BTN_TOOL_DOUBLETAP, fingers == 2);
    input_report_key(dev, BTN_TOOL_TRIPLETAP, fingers == 3);
    input_report_key(dev, BTN_LEFT, packet[0] & 0x01);
    input_report_key(dev, BTN_RIGHT, packet[0] & 0x02);

    if (etd->fw_version < 0x020000 && (etd->capabilities[0] & ETP_CAP_HAS_ROCKER)) {
        /* rocker up */
        input_report_key(dev, BTN_FORWARD, packet[0] & 0x40);
        /* rocker down */
        input_report_key(dev, BTN_BACK, packet[0] & 0x80);
    }

    input_sync(dev);
}

/**
 * @brief 选择 MT 槽并上报其触点的按下/抬起状态与坐标
 *
 * @details 先通过 input_mt_slot 切到指定槽，再以 MT_TOOL_FINGER 上报槽状态；
 *          active 为真时继续上报 ABS_MT_POSITION_X 与 ABS_MT_POSITION_Y，为假
 *          时只上报抬起（跟踪 ID 置 -1）。
 *
 * @param[in,out] dev 输入设备
 * @param[in] slot 槽序号
 * @param[in] active 触点是否处于按下状态
 * @param[in] x 触点横坐标（active 为假时忽略）
 * @param[in] y 触点纵坐标（active 为假时忽略）
 */

static void elantech_set_slot(input_device_t *dev, int slot, bool active, uint32_t x, uint32_t y)
{
    input_mt_slot(dev, slot);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, active);

    if (active) {
        input_report_abs(dev, ABS_MT_POSITION_X, x);
        input_report_abs(dev, ABS_MT_POSITION_Y, y);
    }
}

/**
 * @brief 以半多点（semi-MT）方式把两个触点写入槽 0 与槽 1
 *
 * @details 槽 0 在 num_fingers 非零时激活，坐标为 (x1, y1)；槽 1 仅在恰好两指
 *          时激活，坐标为 (x2, y2)。调用者约定两指时 x1 小于 x2、y1 小于 y2，
 *          未按压时坐标均为 0。
 *
 * @param[in,out] dev 输入设备
 * @param[in] num_fingers 当前手指数量
 * @param[in] x1 第一触点横坐标
 * @param[in] y1 第一触点纵坐标
 * @param[in] x2 第二触点横坐标
 * @param[in] y2 第二触点纵坐标
 */
static void elantech_report_semi_mt_data(input_device_t *dev, uint32_t num_fingers, uint32_t x1, uint32_t y1, uint32_t x2, uint32_t y2)
{
    elantech_set_slot(dev, 0, num_fingers != 0, x1, y1);
    elantech_set_slot(dev, 1, num_fingers == 2, x2, y2);
}

/**
 * @brief 解析 v2 硬件的 6 字节绝对模式包并上报输入事件
 *
 * @details 手指数量取 byte0 的 bit7:6。按数量分支：
 *          - 3 指时若 byte3 的 bit7 置位则改判为 4 指，然后与 1 指共用解析；
 *          - 1 指（含 3/4 指）用 byte1/byte2、byte4/byte5 组合出 12 位 x1、y1，
 *            压力取 byte1 高 4 位与 byte4 高 4 位拼成 8 位，宽度取 byte0 与
 *            byte3 的 bit5:4；
 *          - 2 指时 byte0～byte2 与 byte3～byte5 分别给出两指坐标（低分辨率，
 *            结果左移 2 位），压力/宽度填固定经验值 127 与 7；
 *          - 0 指不解析坐标。
 *          随后上报 BTN_TOUCH、ABS_X/ABS_Y、半多点槽数据、1～4 指工具键、左右键，
 *          并在 reports_pressure 为真时上报 ABS_PRESSURE 与 ABS_TOOL_WIDTH，
 *          最后 input_sync。
 *
 * @param[in] psmouse psmouse 设备，packet 已凑满 6 字节
 */
static void elantech_report_absolute_v2(struct psmouse *psmouse)
{
    struct elantech_data *etd    = psmouse->private;
    input_device_t       *dev    = psmouse->dev;
    unsigned char        *packet = psmouse->packet;
    uint32_t              fingers, x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    uint32_t              width = 0, pres = 0;

    /* byte 0: n1  n0   .   .   .   .   R   L */
    fingers = (packet[0] & 0xc0) >> 6;

    switch (fingers) {
        case 3:

            /*
             * Same as one finger, except report of more than 3 fingers:
             * byte 3:  n4  .   w1  w0   .   .   .   .
             */
            if (packet[3] & 0x80) {
                fingers = 4;
            }

        /* pass through... */
        case 1:
            /*
             * byte 1:  .   .   .   .  x11 x10 x9  x8
             * byte 2: x7  x6  x5  x4  x4  x2  x1  x0
             */
            x1    = ((packet[1] & 0x0f) << 8) | packet[2];
            /*
             * byte 4:  .   .   .   .  y11 y10 y9  y8
             * byte 5: y7  y6  y5  y4  y3  y2  y1  y0
             */
            y1    = etd->y_max - (((packet[4] & 0x0f) << 8) | packet[5]);

            pres  = (packet[1] & 0xf0) | ((packet[4] & 0xf0) >> 4);
            width = ((packet[0] & 0x30) >> 2) | ((packet[3] & 0x30) >> 4);
            break;

        case 2:
            /*
             * The coordinate of each finger is reported separately
             * with a lower resolution for two finger touches:
             * byte 0:  .   .  ay8 ax8  .   .   .   .
             * byte 1: ax7 ax6 ax5 ax4 ax3 ax2 ax1 ax0
             */
            x1    = (((packet[0] & 0x10) << 4) | packet[1]) << 2;
            /* byte 2: ay7 ay6 ay5 ay4 ay3 ay2 ay1 ay0 */
            y1    = etd->y_max - ((((packet[0] & 0x20) << 3) | packet[2]) << 2);
            /*
             * byte 3:  .   .  by8 bx8  .   .   .   .
             * byte 4: bx7 bx6 bx5 bx4 bx3 bx2 bx1 bx0
             */
            x2    = (((packet[3] & 0x10) << 4) | packet[4]) << 2;
            /* byte 5: by7 by8 by5 by4 by3 by2 by1 by0 */
            y2    = etd->y_max - ((((packet[3] & 0x20) << 3) | packet[5]) << 2);

            /* Unknown so just report sensible values */
            pres  = 127;
            width = 7;
            break;
        default:
            break;
    }

    input_report_key(dev, BTN_TOUCH, fingers != 0);

    if (fingers != 0) {
        input_report_abs(dev, ABS_X, x1);
        input_report_abs(dev, ABS_Y, y1);
    }

    elantech_report_semi_mt_data(dev, fingers, x1, y1, x2, y2);
    input_report_key(dev, BTN_TOOL_FINGER, fingers == 1);
    input_report_key(dev, BTN_TOOL_DOUBLETAP, fingers == 2);
    input_report_key(dev, BTN_TOOL_TRIPLETAP, fingers == 3);
    input_report_key(dev, BTN_TOOL_QUADTAP, fingers == 4);
    input_report_key(dev, BTN_LEFT, packet[0] & 0x01);
    input_report_key(dev, BTN_RIGHT, packet[0] & 0x02);

    if (etd->reports_pressure) {
        input_report_abs(dev, ABS_PRESSURE, pres);
        input_report_abs(dev, ABS_TOOL_WIDTH, width);
    }

    input_sync(dev);
}

/**
 * @brief 解析 v3 硬件的绝对模式包（双指需 HEAD 与 TAIL 两包）并上报事件
 *
 * @details 手指数量取 byte0 的 bit7:6：
 *          - 1 指或 3 指：直接从 byte1/byte2、byte4/byte5 解出 x1、y1；
 *          - 2 指且 packet_type 为 PACKET_V3_HEAD：只把第一只手指坐标存入
 *            etd->mt[0] 后立即返回，等待后续包；
 *          - 2 指且为 PACKET_V3_TAIL：先取回缓存的 mt[0] 作为第一指，再从
 *            当前包解出第二指坐标；
 *          - 0 指：不解析坐标。
 *          之后由 byte1/byte4 拼出压力、byte0/byte3 拼出宽度，上报 BTN_TOUCH、
 *          ABS_X/ABS_Y、半多点槽、1～3 指工具键、左右键、ABS_PRESSURE 与
 *          ABS_TOOL_WIDTH，最后 input_sync。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] packet_type elantech_packet_check_v3 判定的包类型
 */
static void elantech_report_absolute_v3(struct psmouse *psmouse, int packet_type)
{
    input_device_t       *dev     = psmouse->dev;
    struct elantech_data *etd     = psmouse->private;
    unsigned char        *packet  = psmouse->packet;
    uint32_t              fingers = 0, x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    uint32_t              width = 0, pres = 0;

    /* byte 0: n1  n0   .   .   .   .   R   L */
    fingers = (packet[0] & 0xc0) >> 6;

    switch (fingers) {
        case 3:
        case 1:
            /*
             * byte 1:  .   .   .   .  x11 x10 x9  x8
             * byte 2: x7  x6  x5  x4  x4  x2  x1  x0
             */
            x1 = ((packet[1] & 0x0f) << 8) | packet[2];
            /*
             * byte 4:  .   .   .   .  y11 y10 y9  y8
             * byte 5: y7  y6  y5  y4  y3  y2  y1  y0
             */
            y1 = etd->y_max - (((packet[4] & 0x0f) << 8) | packet[5]);
            break;

        case 2:
            if (packet_type == PACKET_V3_HEAD) {
                /*
                 * byte 1:   .    .    .    .  ax11 ax10 ax9  ax8
                 * byte 2: ax7  ax6  ax5  ax4  ax3  ax2  ax1  ax0
                 */
                etd->mt[0].x = ((packet[1] & 0x0f) << 8) | packet[2];
                /*
                 * byte 4:   .    .    .    .  ay11 ay10 ay9  ay8
                 * byte 5: ay7  ay6  ay5  ay4  ay3  ay2  ay1  ay0
                 */
                etd->mt[0].y = etd->y_max - (((packet[4] & 0x0f) << 8) | packet[5]);
                /*
                 * wait for next packet
                 */
                return;
            }

            /* packet_type == PACKET_V3_TAIL */
            x1 = etd->mt[0].x;
            y1 = etd->mt[0].y;
            x2 = ((packet[1] & 0x0f) << 8) | packet[2];
            y2 = etd->y_max - (((packet[4] & 0x0f) << 8) | packet[5]);
            break;
        default:
            break;
    }

    pres  = (packet[1] & 0xf0) | ((packet[4] & 0xf0) >> 4);
    width = ((packet[0] & 0x30) >> 2) | ((packet[3] & 0x30) >> 4);

    input_report_key(dev, BTN_TOUCH, fingers != 0);

    if (fingers != 0) {
        input_report_abs(dev, ABS_X, x1);
        input_report_abs(dev, ABS_Y, y1);
    }

    elantech_report_semi_mt_data(dev, fingers, x1, y1, x2, y2);
    input_report_key(dev, BTN_TOOL_FINGER, fingers == 1);
    input_report_key(dev, BTN_TOOL_DOUBLETAP, fingers == 2);
    input_report_key(dev, BTN_TOOL_TRIPLETAP, fingers == 3);
    input_report_key(dev, BTN_LEFT, packet[0] & 0x01);
    input_report_key(dev, BTN_RIGHT, packet[0] & 0x02);
    input_report_abs(dev, ABS_PRESSURE, pres);
    input_report_abs(dev, ABS_TOOL_WIDTH, width);

    input_sync(dev);
}

/**
 * @brief v4 包处理的收尾：上报左键、做单点指针模拟并结束本帧
 *
 * @details 用 packet[0] 的 bit0 上报 BTN_LEFT（v4 为 clickpad，只有左键），然后
 *          调用 input_mt_report_pointer_emulation（use_count 为真，按触点数模拟
 *          手指数）把 MT 状态折算为 BTN_TOUCH、ABS_X/ABS_Y 等传统事件，最后
 *          input_sync。
 *
 * @param[in] psmouse psmouse 设备
 */

static void elantech_input_sync_v4(struct psmouse *psmouse)
{
    input_device_t *dev    = psmouse->dev;
    unsigned char  *packet = psmouse->packet;

    input_report_key(dev, BTN_LEFT, packet[0] & 0x01);
    input_mt_report_pointer_emulation(dev, true);
    input_sync(dev);
}

/**
 * @brief 处理 v4 的状态包：把位图中缺席的手指槽标记为抬起
 *
 * @details 取 packet[1] 低 5 位作为当前按下手指的位图。对 0～4 每个槽，若位图
 *          对应位为 0，则选中该槽并以 MT_TOOL_FINGER 上报非活动状态（抬指）。
 *          位图为 1 的槽保持原状，其坐标由后续 HEAD/MOTION 包更新。最后调用
 *          elantech_input_sync_v4 收尾。
 *
 * @param[in] psmouse psmouse 设备，packet 已凑满 6 字节
 */

static void process_packet_status_v4(struct psmouse *psmouse)
{
    input_device_t *dev    = psmouse->dev;
    unsigned char  *packet = psmouse->packet;
    unsigned        fingers;
    int             i;

    /* notify finger state change */
    fingers = packet[1] & 0x1f;

    for (i = 0; i < ETP_MAX_FINGERS; i++) {
        if ((fingers & (1 << i)) == 0) {
            input_mt_slot(dev, i);
            input_mt_report_slot_state(dev, MT_TOOL_FINGER, false);
        }
    }

    elantech_input_sync_v4(psmouse);
}

/**
 * @brief 处理 v4 的 HEAD 包：上报一只新触点的完整信息
 *
 * @details 由 packet[3] 的 bit7:5 减 1 得到手指编号 id，id 为负时直接返回。
 *          把 byte1/byte2、byte4/byte5 解出的坐标缓存到 etd->mt[id]，并由
 *          byte1/byte4 拼出压力、由 byte0 高 4 位取出迹线数（traces）。随后选中
 *          该槽、以 MT_TOOL_FINGER 上报按下，依次上报 ABS_MT_POSITION_X/Y、
 *          ABS_MT_PRESSURE、ABS_MT_TOUCH_MAJOR（traces 乘 etd->width），并用
 *          ABS_TOOL_WIDTH 兼容性上报迹线数，最后调用 elantech_input_sync_v4。
 *
 * @param[in] psmouse psmouse 设备，packet 已凑满 6 字节
 *
 * @note 只检查 id 下界，未检查其上界是否小于 ETP_MAX_FINGERS，若固件给出 6 或
 *       7 会越界写 etd->mt。属代码现状，本批仅登记不改。
 */

static void process_packet_head_v4(struct psmouse *psmouse)
{
    input_device_t       *dev    = psmouse->dev;
    struct elantech_data *etd    = psmouse->private;
    unsigned char        *packet = psmouse->packet;
    int                   id     = ((packet[3] & 0xe0) >> 5) - 1;
    int                   pres, traces;

    if (id < 0) {
        return;
    }

    etd->mt[id].x = ((packet[1] & 0x0f) << 8) | packet[2];
    etd->mt[id].y = etd->y_max - (((packet[4] & 0x0f) << 8) | packet[5]);
    pres          = (packet[1] & 0xf0) | ((packet[4] & 0xf0) >> 4);
    traces        = (packet[0] & 0xf0) >> 4;

    input_mt_slot(dev, id);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, true);

    input_report_abs(dev, ABS_MT_POSITION_X, etd->mt[id].x);
    input_report_abs(dev, ABS_MT_POSITION_Y, etd->mt[id].y);
    input_report_abs(dev, ABS_MT_PRESSURE, pres);
    input_report_abs(dev, ABS_MT_TOUCH_MAJOR, traces * etd->width);
    /* report this for backwards compatibility */
    input_report_abs(dev, ABS_TOOL_WIDTH, traces);

    elantech_input_sync_v4(psmouse);
}

/**
 * @brief 处理 v4 的 MOTION 包：按增量更新一或两只手指的坐标
 *
 * @details 由 packet[0] 的 bit7:5 减 1 得到主手指 id，为负则返回；由 packet[3]
 *          同法得到次手指 sid（可为负，表示无第二指）。packet[0] 的 bit4 决定
 *          权重：置位时用 ETP_WEIGHT_VALUE，否则为 1。byte1/byte2 与 byte4/byte5
 *          分别作为两指的有符号增量，主指坐标做 x 加、y 减的累加后上报
 *          ABS_MT_POSITION_X/Y；sid 非负时对第二指做同样处理。本包不改变按下
 *          状态，最后调用 elantech_input_sync_v4 收尾。
 *
 * @param[in] psmouse psmouse 设备，packet 已凑满 6 字节
 *
 * @note 与 HEAD 包一样未校验 id、sid 的上界（etd->mt 只有 ETP_MAX_FINGERS 项）。
 *       属代码现状，本批仅登记不改。
 */

static void process_packet_motion_v4(struct psmouse *psmouse)
{
    input_device_t       *dev    = psmouse->dev;
    struct elantech_data *etd    = psmouse->private;
    unsigned char        *packet = psmouse->packet;
    int                   weight, delta_x1 = 0, delta_y1 = 0, delta_x2 = 0, delta_y2 = 0;
    int                   id, sid;

    id = ((packet[0] & 0xe0) >> 5) - 1;

    if (id < 0) {
        return;
    }

    sid      = ((packet[3] & 0xe0) >> 5) - 1;
    weight   = (packet[0] & 0x10) ? ETP_WEIGHT_VALUE : 1;
    /*
     * Motion packets give us the delta of x, y values of specific fingers,
     * but in two's complement. Let the compiler do the conversion for us.
     * Also _enlarge_ the numbers to int, in case of overflow.
     */
    delta_x1 = (signed char)packet[1];
    delta_y1 = (signed char)packet[2];
    delta_x2 = (signed char)packet[4];
    delta_y2 = (signed char)packet[5];

    etd->mt[id].x += delta_x1 * weight;
    etd->mt[id].y -= delta_y1 * weight;
    input_mt_slot(dev, id);
    input_report_abs(dev, ABS_MT_POSITION_X, etd->mt[id].x);
    input_report_abs(dev, ABS_MT_POSITION_Y, etd->mt[id].y);

    if (sid >= 0) {
        etd->mt[sid].x += delta_x2 * weight;
        etd->mt[sid].y -= delta_y2 * weight;
        input_mt_slot(dev, sid);
        input_report_abs(dev, ABS_MT_POSITION_X, etd->mt[sid].x);
        input_report_abs(dev, ABS_MT_POSITION_Y, etd->mt[sid].y);
    }

    elantech_input_sync_v4(psmouse);
}

/**
 * @brief v4 绝对模式包的分发器
 *
 * @details 按 packet_type 调用对应处理函数：PACKET_V4_STATUS 走
 *          process_packet_status_v4，PACKET_V4_HEAD 走 process_packet_head_v4，
 *          PACKET_V4_MOTION 走 process_packet_motion_v4；PACKET_UNKNOWN 及其他
 *          取值不做任何处理（按注释此处不应出现）。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] packet_type elantech_packet_check_v4 判定的包类型
 */

static void elantech_report_absolute_v4(struct psmouse *psmouse, int packet_type)
{
    switch (packet_type) {
        case PACKET_V4_STATUS:
            process_packet_status_v4(psmouse);
            break;

        case PACKET_V4_HEAD:
            process_packet_head_v4(psmouse);
            break;

        case PACKET_V4_MOTION:
            process_packet_motion_v4(psmouse);
            break;

        case PACKET_UNKNOWN:
        default:
            /* impossible to get here */
            break;
    }
}

/**
 * @brief 用奇偶校验位验证 v1 数据包是否完整
 *
 * @details 按固件版本确定校验位位置：固件低于 0x020000 时 p1、p2 分别取 byte0
 *          的 bit5、bit4，否则取 bit4、bit5；p3 固定取 bit2。然后比较预计算的
 *          etd->parity 表中 byte1～byte3 的奇偶值与 p1～p3，全部相等才认为包
 *          有效。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 奇偶校验全部匹配返回 1，否则返回 0
 */

static int elantech_packet_check_v1(struct psmouse *psmouse)
{
    struct elantech_data *etd    = psmouse->private;
    unsigned char        *packet = psmouse->packet;
    unsigned char         p1, p2, p3;

    /* Parity bits are placed differently */
    if (etd->fw_version < 0x020000) {
        /* byte 0:  D   U  p1  p2   1  p3   R   L */
        p1 = (packet[0] & 0x20) >> 5;
        p2 = (packet[0] & 0x10) >> 4;
    } else {
        /* byte 0: n1  n0  p2  p1   1  p3   R   L */
        p1 = (packet[0] & 0x10) >> 4;
        p2 = (packet[0] & 0x20) >> 5;
    }

    p3 = (packet[0] & 0x04) >> 2;

    return etd->parity[packet[1]] == p1 && etd->parity[packet[2]] == p2 && etd->parity[packet[3]] == p3;
}

/**
 * @brief 判断 v2 数据包是否是硬件去抖状态产生的固定图案
 *
 * @details 把包的前 6 字节与固定序列 {0x84, 0xff, 0xff, 0x02, 0xff, 0xff}
 *          逐字节比较，完全一致说明硬件正处于去抖状态，整包应予丢弃。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 与去抖图案完全一致返回非 0，否则返回 0
 */

static int elantech_debounce_check_v2(struct psmouse *psmouse)
{
    /*
     * When we encounter packet that matches this exactly, it means the
     * hardware is in debounce status. Just ignore the whole packet.
     */
    const uint8_t  debounce_packet[] = {0x84, 0xff, 0xff, 0x02, 0xff, 0xff};
    unsigned char *packet            = psmouse->packet;

    return !memcmp(packet, debounce_packet, sizeof(debounce_packet));
}

/**
 * @brief 通过常量位校验 v2 数据包格式
 *
 * @details v2 硬件分两类：会报告压力的新硬件，以及不报告压力的老硬件。
 *          - reports_pressure 为真：要求 (byte0 & 0x0c)==0x04 且
 *            (byte3 & 0x0f)==0x02；
 *          - 否则若 (byte0 & 0xc0)==0x80（双指包特征）：要求
 *            (byte0 & 0x0c)==0x0c 且 (byte3 & 0x0e)==0x08；
 *          - 其余按单指/三指包处理：要求 (byte0 & 0x3c)==0x3c、
 *            (byte1 & 0xf0)==0x00、(byte3 & 0x3e)==0x38、(byte4 & 0xf0)==0x00。
 *          常量位不符即视为无效包。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 符合对应格式返回 1，否则返回 0
 */

static int elantech_packet_check_v2(struct psmouse *psmouse)
{
    struct elantech_data *etd    = psmouse->private;
    unsigned char        *packet = psmouse->packet;

    /*
     * V2 hardware has two flavors. Older ones that do not report pressure,
     * and newer ones that reports pressure and width. With newer ones, all
     * packets (1, 2, 3 finger touch) have the same constant bits. With
     * older ones, 1/3 finger touch packets and 2 finger touch packets
     * have different constant bits.
     * With all three cases, if the constant bits are not exactly what I
     * expected, I consider them invalid.
     */
    if (etd->reports_pressure) {
        return (packet[0] & 0x0c) == 0x04 && (packet[3] & 0x0f) == 0x02;
    }

    if ((packet[0] & 0xc0) == 0x80) {
        return (packet[0] & 0x0c) == 0x0c && (packet[3] & 0x0e) == 0x08;
    }

    return (packet[0] & 0x3c) == 0x3c && (packet[1] & 0xf0) == 0x00 && (packet[3] & 0x3e) == 0x38 && (packet[4] & 0xf0) == 0x00;
}

/**
 * @brief 依据常量位识别 v3 数据包类型
 *
 * @details 先与去抖图案 {0xc4, 0xff, 0xff, 0x02, 0xff, 0xff} 比较（其 byte0、
 *          byte3 与 HEAD 包特征相同，必须优先排除），命中返回 PACKET_DEBOUNCE；
 *          再判断 (byte0 & 0x0c)==0x04 且 (byte3 & 0xcf)==0x02 为 PACKET_V3_HEAD；
 *          (byte0 & 0x0c)==0x0c 且 (byte3 & 0xce)==0x0c 为 PACKET_V3_TAIL；其余
 *          返回 PACKET_UNKNOWN。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return PACKET_DEBOUNCE、PACKET_V3_HEAD、PACKET_V3_TAIL 或 PACKET_UNKNOWN
 */
static int elantech_packet_check_v3(struct psmouse *psmouse)
{
    const uint8_t  debounce_packet[] = {0xc4, 0xff, 0xff, 0x02, 0xff, 0xff};
    unsigned char *packet            = psmouse->packet;

    /*
     * check debounce first, it has the same signature in byte 0
     * and byte 3 as PACKET_V3_HEAD.
     */
    if (!memcmp(packet, debounce_packet, sizeof(debounce_packet))) {
        return PACKET_DEBOUNCE;
    }

    if ((packet[0] & 0x0c) == 0x04 && (packet[3] & 0xcf) == 0x02) {
        return PACKET_V3_HEAD;
    }

    if ((packet[0] & 0x0c) == 0x0c && (packet[3] & 0xce) == 0x0c) {
        return PACKET_V3_TAIL;
    }

    return PACKET_UNKNOWN;
}

/**
 * @brief 依据常量位识别 v4 数据包类型
 *
 * @details 三类包都要求 (byte0 & 0x0c)==0x04，再按 byte3 的低 5 位区分：
 *          0x11 为 PACKET_V4_HEAD，0x12 为 PACKET_V4_MOTION，0x10 为
 *          PACKET_V4_STATUS；其他取值返回 PACKET_UNKNOWN。v4 没有去抖包。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return PACKET_V4_HEAD、PACKET_V4_MOTION、PACKET_V4_STATUS 或 PACKET_UNKNOWN
 */

static int elantech_packet_check_v4(struct psmouse *psmouse)
{
    unsigned char *packet = psmouse->packet;

    if ((packet[0] & 0x0c) == 0x04 && (packet[3] & 0x1f) == 0x11) {
        return PACKET_V4_HEAD;
    }

    if ((packet[0] & 0x0c) == 0x04 && (packet[3] & 0x1f) == 0x12) {
        return PACKET_V4_MOTION;
    }

    if ((packet[0] & 0x0c) == 0x04 && (packet[3] & 0x1f) == 0x10) {
        return PACKET_V4_STATUS;
    }

    return PACKET_UNKNOWN;
}

/**
 * @brief Elantech 协议入口：凑包、校验并上报
 *
 * @details pktcnt 小于 pktsize（v1 为 4，其余版本由初始化设为 6）时返回
 *          @c PSMOUSE_GOOD_DATA 继续收字节。凑满后若 etd->debug 大于 1 先转储
 *          数据包，再按硬件版本处理：
 *          - v1：启用 paritycheck 时做奇偶校验，失败返回 @c PSMOUSE_BAD_DATA，
 *            否则交给 elantech_report_absolute_v1；
 *          - v2：命中去抖图案直接返回 @c PSMOUSE_FULL_PACKET 丢弃，奇偶校验失败
 *            返回 @c PSMOUSE_BAD_DATA，否则上报；
 *          - v3：识别包类型，去抖包丢弃，未知包返回 @c PSMOUSE_BAD_DATA，
 *            其余交给 elantech_report_absolute_v3；
 *          - v4：未知包返回 @c PSMOUSE_BAD_DATA，其余交给
 *            elantech_report_absolute_v4。
 *          正常处理完均返回 @c PSMOUSE_FULL_PACKET。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return @c PSMOUSE_GOOD_DATA、@c PSMOUSE_FULL_PACKET 或 @c PSMOUSE_BAD_DATA
 */
static psmouse_ret_t elantech_process_byte(struct psmouse *psmouse)
{
    struct elantech_data *etd = psmouse->private;
    int                   packet_type;

    if (psmouse->pktcnt < psmouse->pktsize) {
        return PSMOUSE_GOOD_DATA;
    }

    if (etd->debug > 1) {
        elantech_packet_dump(psmouse);
    }

    switch (etd->hw_version) {
        case 1:
            if (etd->paritycheck && !elantech_packet_check_v1(psmouse)) {
                return PSMOUSE_BAD_DATA;
            }

            elantech_report_absolute_v1(psmouse);
            break;

        case 2:

            /* ignore debounce */
            if (elantech_debounce_check_v2(psmouse)) {
                return PSMOUSE_FULL_PACKET;
            }

            if (etd->paritycheck && !elantech_packet_check_v2(psmouse)) {
                return PSMOUSE_BAD_DATA;
            }

            elantech_report_absolute_v2(psmouse);
            break;

        case 3:
            packet_type = elantech_packet_check_v3(psmouse);

            /* ignore debounce */
            if (packet_type == PACKET_DEBOUNCE) {
                return PSMOUSE_FULL_PACKET;
            }

            if (packet_type == PACKET_UNKNOWN) {
                return PSMOUSE_BAD_DATA;
            }

            elantech_report_absolute_v3(psmouse, packet_type);
            break;

        case 4:
            packet_type = elantech_packet_check_v4(psmouse);

            if (packet_type == PACKET_UNKNOWN) {
                return PSMOUSE_BAD_DATA;
            }

            elantech_report_absolute_v4(psmouse, packet_type);
            break;
        default:
            break;
    }

    return PSMOUSE_FULL_PACKET;
}

/**
 * @brief 把触摸板从相对模式切换到绝对模式
 *
 * @details 按硬件版本写入模式寄存器并记录到 etd：v1 写 0x10=0x16、0x11=0x8f；
 *          v2 写 0x10=0x54、0x11=0x88、0x21=0x60；v3 只写 0x10=0x0b；v4 写
 *          0x07=0x01 后跳过 0x10 回读。写寄存器成功时进入回读阶段：最多尝试
 *          ETP_READ_BACK_TRIES（5）次、每次间隔 ETP_READ_BACK_DELAY（2000 ms）
 *          读回 0x10，v1 还要求 ETP_R10_ABSOLUTE_MODE 位已置位，否则判为失败；
 *          这一步同时用于等待 v2 硬件完成初始化。任何失败都会打印错误日志并返回
 *          非 0。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 0 成功，-1 表示写寄存器、回读或模式位检查失败
 */
static int elantech_set_absolute_mode(struct psmouse *psmouse)
{
    struct elantech_data *etd = psmouse->private;
    unsigned char         val;
    int                   tries = ETP_READ_BACK_TRIES;
    int                   rc    = 0;

    switch (etd->hw_version) {
        case 1:
            etd->reg_10 = 0x16;
            etd->reg_11 = 0x8f;

            if (elantech_write_reg(psmouse, 0x10, etd->reg_10) || elantech_write_reg(psmouse, 0x11, etd->reg_11)) {
                rc = -1;
            }

            break;

        case 2:
            /* Windows driver values */
            etd->reg_10 = 0x54;
            etd->reg_11 = 0x88; /* 0x8a */
            etd->reg_21 = 0x60; /* 0x00 */

            if (elantech_write_reg(psmouse, 0x10, etd->reg_10) || elantech_write_reg(psmouse, 0x11, etd->reg_11) ||
                elantech_write_reg(psmouse, 0x21, etd->reg_21)) {
                rc = -1;
            }

            break;

        case 3:
            etd->reg_10 = 0x0b;

            if (elantech_write_reg(psmouse, 0x10, etd->reg_10)) {
                rc = -1;
            }

            break;

        case 4:
            etd->reg_07 = 0x01;

            if (elantech_write_reg(psmouse, 0x07, etd->reg_07)) {
                rc = -1;
            }

            goto skip_readback_reg_10; /* v4 has no reg 0x10 to read */
        default:
            break;
    }

    if (rc == 0) {
        /*
         * Read back reg 0x10. For hardware version 1 we must make
         * sure the absolute mode bit is set. For hardware version 2
         * the touchpad is probably initializing and not ready until
         * we read back the value we just wrote.
         */
        do {
            rc = elantech_read_reg(psmouse, 0x10, &val);

            if (rc == 0) {
                break;
            }

            tries--;
            elantech_debug("retrying read (%d).\n", tries);
            msleep(ETP_READ_BACK_DELAY);
        } while (tries > 0);

        if (rc) {
            psmouse_err(psmouse, "failed to read back register 0x10.\n");
        } else if (etd->hw_version == 1 && !(val & ETP_R10_ABSOLUTE_MODE)) {
            psmouse_err(psmouse, "touchpad refuses to switch to absolute mode.\n");
            rc = -1;
        }
    }

skip_readback_reg_10:

    if (rc) {
        psmouse_err(psmouse, "failed to initialise registers.\n");
    }

    return rc;
}

/**
 * @brief 按硬件版本确定坐标量程（v4 还计算触点宽度基准）
 *
 * @details 分版本处理：
 *          - v1：直接使用 ETP_XMIN_V1/ETP_YMIN_V1/ETP_XMAX_V1/ETP_YMAX_V1；
 *          - v2：特定固件（0x020800、0x020b00、0x020030）用 ETP_*_V2 常量；
 *            否则查询 ETP_FW_ID_QUERY，取 param[1] 的 bit4 判断是否固定 DPI：
 *            当 IC 版本为 0x14 且固定 DPI 时再查 ETP_SAMPLE_QUERY，用
 *            capabilities 与采样值推算 x_max/y_max；固件 0x040216 固定
 *            819×405，0x040219、0x040215 固定 900×500；其余按
 *            (capabilities - i) × 64 计算，i 在固件 0x0208xx 时取 1、否则取 2；
 *          - v3：查询 FW_ID，用 param[0] 的高低半字节与 param[1]、param[2]
 *            拼出 12 位 x_max 与 y_max；
 *          - v4：同 v3 拼出量程，再取 capabilities[1] 作为迹线数 traces，要求
 *            traces 在 2～x_max 之间，否则判为非法；宽度基准
 *            width = x_max / (traces - 1)。
 *          v2 的部分分支与 v3/v4 不写 x_min、y_min，由调用者初始化为 0。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] x_min 横向最小值
 * @param[out] y_min 纵向最小值
 * @param[out] x_max 横向最大值
 * @param[out] y_max 纵向最大值
 * @param[out] width v4 触点宽度基准，其他版本不变
 *
 * @return 0 成功；-1 表示查询命令失败或 v4 迹线数非法
 */

static int elantech_set_range(struct psmouse *psmouse, uint32_t *x_min, uint32_t *y_min, uint32_t *x_max, uint32_t *y_max, uint32_t *width)
{
    struct elantech_data *etd = psmouse->private;
    unsigned char         param[3];
    unsigned char         traces;

    switch (etd->hw_version) {
        case 1:
            *x_min = ETP_XMIN_V1;
            *y_min = ETP_YMIN_V1;
            *x_max = ETP_XMAX_V1;
            *y_max = ETP_YMAX_V1;
            break;

        case 2:
            if (etd->fw_version == 0x020800 || etd->fw_version == 0x020b00 || etd->fw_version == 0x020030) {
                *x_min = ETP_XMIN_V2;
                *y_min = ETP_YMIN_V2;
                *x_max = ETP_XMAX_V2;
                *y_max = ETP_YMAX_V2;
            } else {
                int i;
                int fixed_dpi;

                i = (etd->fw_version > 0x020800 && etd->fw_version < 0x020900) ? 1 : 2;

                if (etd->send_cmd(psmouse, ETP_FW_ID_QUERY, param)) {
                    return -1;
                }

                fixed_dpi = param[1] & 0x10;

                if (((etd->fw_version >> 16) == 0x14) && fixed_dpi) {
                    if (etd->send_cmd(psmouse, ETP_SAMPLE_QUERY, param)) {
                        return -1;
                    }

                    *x_max = (etd->capabilities[1] - i) * param[1] / 2;
                    *y_max = (etd->capabilities[2] - i) * param[2] / 2;
                } else if (etd->fw_version == 0x040216) {
                    *x_max = 819;
                    *y_max = 405;
                } else if (etd->fw_version == 0x040219 || etd->fw_version == 0x040215) {
                    *x_max = 900;
                    *y_max = 500;
                } else {
                    *x_max = (etd->capabilities[1] - i) * 64;
                    *y_max = (etd->capabilities[2] - i) * 64;
                }
            }

            break;

        case 3:
            if (etd->send_cmd(psmouse, ETP_FW_ID_QUERY, param)) {
                return -1;
            }

            *x_max = (0x0f & param[0]) << 8 | param[1];
            *y_max = (0xf0 & param[0]) << 4 | param[2];
            break;

        case 4:
            if (etd->send_cmd(psmouse, ETP_FW_ID_QUERY, param)) {
                return -1;
            }

            *x_max = (0x0f & param[0]) << 8 | param[1];
            *y_max = (0xf0 & param[0]) << 4 | param[2];
            traces = etd->capabilities[1];

            if ((traces < 2) || (traces > *x_max)) {
                return -1;
            }

#if 0
        *width = *x_max / (traces - 1);
#else
            *width = udiv32(*x_max, (traces - 1));
#endif
            break;
    }

    return 0;
}

/**
 * @brief 把固件给出的分辨率编码换算为点每毫米
 *
 * @details 固件值满足 dpi = val × 10 + 790；函数再按 1 英寸 = 25.4 mm 把它换算成
 *          dots/mm，用先乘 10 再除以 254 的方式避免浮点运算，返回
 *          (val × 10 + 790) × 10 / 254。
 *
 * @param[in] val 固件分辨率编码
 *
 * @return 换算后的点每毫米值
 */
static uint32_t elantech_convert_res(uint32_t val)
{
    return (val * 10 + 790) * 10 / 254;
}

/**
 * @brief 查询 v4 硬件并换算 X/Y 分辨率
 *
 * @details 用 elantech_send_cmd 发送 ETP_RESOLUTION_QUERY；失败返回 -1。成功时
 *          取 param[1] 的低半字节换算为 x_res、高半字节换算为 y_res，换算由
 *          elantech_convert_res 完成。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] x_res 横向分辨率（点每毫米）
 * @param[out] y_res 纵向分辨率（点每毫米）
 *
 * @return 0 成功，-1 查询失败
 */

static int elantech_get_resolution_v4(struct psmouse *psmouse, uint32_t *x_res, uint32_t *y_res)
{
    unsigned char param[3];

    if (elantech_send_cmd(psmouse, ETP_RESOLUTION_QUERY, param)) {
        return -1;
    }

    *x_res = elantech_convert_res(param[1] & 0x0f);
    *y_res = elantech_convert_res((param[1] & 0xf0) >> 4);

    return 0;
}

/**
 * @brief 按硬件版本登记输入设备的按键、绝对轴与 MT 能力
 *
 * @details 先调用 elantech_set_range 取得量程（失败返回 -1），统一置位
 *          INPUT_PROPERTIES_POINTER、EV_KEY、EV_ABS，清除 EV_REL，并登记
 *          BTN_LEFT、BTN_RIGHT、BTN_TOUCH、BTN_TOOL_FINGER、BTN_TOOL_DOUBLETAP、
 *          BTN_TOOL_TRIPLETAP。随后分版本补充：
 *          - v1：老固件且具备摇杆能力时加 BTN_FORWARD、BTN_BACK，登记 ABS_X/Y；
 *          - v2：加 BTN_TOOL_QUADTAP 与 INPUT_PROPERTIES_SEMI_MT 后落穿到 v3；
 *          - v3：登记 ABS_X/Y，reports_pressure 时加 ABS_PRESSURE 与
 *            ABS_TOOL_WIDTH，初始化 2 个 MT 槽与 MT 位置轴；
 *          - v4：查询分辨率（失败仅告警，分辨率保持 0），加 BUTTONPAD 属性、
 *            去掉 BTN_RIGHT、加 BTN_TOOL_QUADTAP，登记 ABS_X/Y 及其分辨率、
 *            压力与宽度，初始化 ETP_MAX_FINGERS 个 MT 槽、MT 位置轴及分辨率、
 *            MT 压力，并以 ETP_WMAX_V2×width 作为 ABS_MT_TOUCH_MAJOR 上限。
 *          最后把 y_max 与 width 记入 etd，供包解析时做 Y 轴翻转与宽度换算。
 *
 * @param[in,out] psmouse psmouse 设备
 *
 * @return 0 成功，-1 表示量程查询失败
 */
static int elantech_set_input_params(struct psmouse *psmouse)
{
    input_device_t       *dev   = psmouse->dev;
    struct elantech_data *etd   = psmouse->private;
    uint32_t              x_min = 0, y_min = 0, x_max = 0, y_max = 0, width = 0;
    uint32_t              x_res = 0, y_res = 0;

    if (elantech_set_range(psmouse, &x_min, &y_min, &x_max, &y_max, &width)) {
        return -1;
    }

    __set_bit(INPUT_PROPERTIES_POINTER, dev->propbit);
    __set_bit(EV_KEY, dev->evbit);
    __set_bit(EV_ABS, dev->evbit);
    __clear_bit(EV_REL, dev->evbit);

    __set_bit(BTN_LEFT, dev->keybit);
    __set_bit(BTN_RIGHT, dev->keybit);

    __set_bit(BTN_TOUCH, dev->keybit);
    __set_bit(BTN_TOOL_FINGER, dev->keybit);
    __set_bit(BTN_TOOL_DOUBLETAP, dev->keybit);
    __set_bit(BTN_TOOL_TRIPLETAP, dev->keybit);

    switch (etd->hw_version) {
        case 1:

            /* Rocker button */
            if (etd->fw_version < 0x020000 && (etd->capabilities[0] & ETP_CAP_HAS_ROCKER)) {
                __set_bit(BTN_FORWARD, dev->keybit);
                __set_bit(BTN_BACK, dev->keybit);
            }

            input_set_abs_params(dev, ABS_X, x_min, x_max, 0, 0);
            input_set_abs_params(dev, ABS_Y, y_min, y_max, 0, 0);
            break;

        case 2:
            __set_bit(BTN_TOOL_QUADTAP, dev->keybit);
            __set_bit(INPUT_PROPERTIES_SEMI_MT, dev->propbit);

        /* fall through */
        case 3:
            input_set_abs_params(dev, ABS_X, x_min, x_max, 0, 0);
            input_set_abs_params(dev, ABS_Y, y_min, y_max, 0, 0);

            if (etd->reports_pressure) {
                input_set_abs_params(dev, ABS_PRESSURE, ETP_PMIN_V2, ETP_PMAX_V2, 0, 0);
                input_set_abs_params(dev, ABS_TOOL_WIDTH, ETP_WMIN_V2, ETP_WMAX_V2, 0, 0);
            }

            input_mt_init_slots(dev, 2, 0);
            input_set_abs_params(dev, ABS_MT_POSITION_X, x_min, x_max, 0, 0);
            input_set_abs_params(dev, ABS_MT_POSITION_Y, y_min, y_max, 0, 0);
            break;

        case 4:
            if (elantech_get_resolution_v4(psmouse, &x_res, &y_res)) {
                /*
                 * if query failed, print a warning and leave the values
                 * zero to resemble synaptics.c behavior.
                 */
                psmouse_warn(psmouse, "couldn't query resolution data.\n");
            }

            /* v4 is clickpad, with only one button. */
            __set_bit(INPUT_PROPERTIES_BUTTONPAD, dev->propbit);
            __clear_bit(BTN_RIGHT, dev->keybit);
            __set_bit(BTN_TOOL_QUADTAP, dev->keybit);
            /* For X to recognize me as touchpad. */
            input_set_abs_params(dev, ABS_X, x_min, x_max, 0, 0);
            input_set_abs_params(dev, ABS_Y, y_min, y_max, 0, 0);
            input_abs_set_res(dev, ABS_X, x_res);
            input_abs_set_res(dev, ABS_Y, y_res);
            /*
             * range of pressure and width is the same as v2,
             * report ABS_PRESSURE, ABS_TOOL_WIDTH for compatibility.
             */
            input_set_abs_params(dev, ABS_PRESSURE, ETP_PMIN_V2, ETP_PMAX_V2, 0, 0);
            input_set_abs_params(dev, ABS_TOOL_WIDTH, ETP_WMIN_V2, ETP_WMAX_V2, 0, 0);
            /* Multitouch capable pad, up to 5 fingers. */
            input_mt_init_slots(dev, ETP_MAX_FINGERS, 0);
            input_set_abs_params(dev, ABS_MT_POSITION_X, x_min, x_max, 0, 0);
            input_set_abs_params(dev, ABS_MT_POSITION_Y, y_min, y_max, 0, 0);
            input_abs_set_res(dev, ABS_MT_POSITION_X, x_res);
            input_abs_set_res(dev, ABS_MT_POSITION_Y, y_res);
            input_set_abs_params(dev, ABS_MT_PRESSURE, ETP_PMIN_V2, ETP_PMAX_V2, 0, 0);
            /*
             * The firmware reports how many trace lines the finger spans,
             * convert to surface unit as Protocol-B requires.
             */
            input_set_abs_params(dev, ABS_MT_TOUCH_MAJOR, 0, ETP_WMAX_V2 * width, 0, 0);
            break;
        default:
            break;
    }

    etd->y_max = y_max;
    etd->width = width;

    return 0;
}

#if 0
struct elantech_attr_data {
    size_t      field_offset;
    unsigned char   reg;
};

/**
 * @brief 读取寄存器属性的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 由 field_offset 定位 etd 中的字段；attr->reg 非 0 时先调用
 *          elantech_read_reg 把寄存器值刷新到该字段。输出时若读寄存器失败则打印
 *          -1，否则打印字段值（十六进制 0x%02x）。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性描述，提供字段偏移与寄存器地址
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */
static ssize_t elantech_show_int_attr(struct psmouse *psmouse, void *data,
                                      char *buf)
{
    struct elantech_data *etd = psmouse->private;
    struct elantech_attr_data *attr = data;
    unsigned char *reg = (unsigned char *) etd + attr->field_offset;
    int rc = 0;

    if (attr->reg)
        rc = elantech_read_reg(psmouse, attr->reg, reg);

    return sprintf(buf, "0x%02x\n", (attr->reg && rc) ? -1 : *reg);
}

/**
 * @brief 写入寄存器属性的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 用 kstrtou8 以十六进制解析 buf（失败返回错误码）。v1 硬件对 0x10 号
 *          寄存器强制置 ETP_R10_ABSOLUTE_MODE 位、对 0x11 号强制置
 *          ETP_R11_4_BYTE_MODE 位，防止用户关闭绝对模式或四字节模式。随后在
 *          attr->reg 为 0（纯软件字段）或写寄存器成功时更新对应字段，最后返回
 *          count；写寄存器失败也返回 count，仅字段不更新。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性描述，提供字段偏移与寄存器地址
 * @param[in] buf 用户输入文本（十六进制）
 * @param[in] count buf 的有效长度
 *
 * @return 成功返回 count，解析失败返回 kstrtou8 的错误码
 */
static ssize_t elantech_set_int_attr(struct psmouse *psmouse,
                                     void *data, const char *buf, size_t count)
{
    struct elantech_data *etd = psmouse->private;
    struct elantech_attr_data *attr = data;
    unsigned char *reg = (unsigned char *) etd + attr->field_offset;
    unsigned char value;
    int err;

    err = kstrtou8(buf, 16, &value);

    if (err)
        return err;

    /* Do we need to preserve some bits for version 2 hardware too? */
    if (etd->hw_version == 1) {
        if (attr->reg == 0x10)
            /* Force absolute mode always on */
            value |= ETP_R10_ABSOLUTE_MODE;
        else if (attr->reg == 0x11)
            /* Force 4 byte mode always on */
            value |= ETP_R11_4_BYTE_MODE;
    }

    if (!attr->reg || elantech_write_reg(psmouse, attr->reg, value) == 0)
        *reg = value;

    return count;
}

#define ELANTECH_INT_ATTR(_name, _register)                                                                                                          \
    static struct elantech_attr_data elantech_attr_##_name = {                                                                                       \
        .field_offset = offsetof(struct elantech_data, _name),                                                                                       \
        .reg          = _register,                                                                                                                   \
    };                                                                                                                                               \
    PSMOUSE_DEFINE_ATTR(_name, S_IWUSR | S_IRUGO, &elantech_attr_##_name, elantech_show_int_attr, elantech_set_int_attr)

ELANTECH_INT_ATTR(reg_07, 0x07);
ELANTECH_INT_ATTR(reg_10, 0x10);
ELANTECH_INT_ATTR(reg_11, 0x11);
ELANTECH_INT_ATTR(reg_20, 0x20);
ELANTECH_INT_ATTR(reg_21, 0x21);
ELANTECH_INT_ATTR(reg_22, 0x22);
ELANTECH_INT_ATTR(reg_23, 0x23);
ELANTECH_INT_ATTR(reg_24, 0x24);
ELANTECH_INT_ATTR(reg_25, 0x25);
ELANTECH_INT_ATTR(reg_26, 0x26);
ELANTECH_INT_ATTR(debug, 0);
ELANTECH_INT_ATTR(paritycheck, 0);

static struct attribute *elantech_attrs[] = {
    &psmouse_attr_reg_07.dattr.attr,
    &psmouse_attr_reg_10.dattr.attr,
    &psmouse_attr_reg_11.dattr.attr,
    &psmouse_attr_reg_20.dattr.attr,
    &psmouse_attr_reg_21.dattr.attr,
    &psmouse_attr_reg_22.dattr.attr,
    &psmouse_attr_reg_23.dattr.attr,
    &psmouse_attr_reg_24.dattr.attr,
    &psmouse_attr_reg_25.dattr.attr,
    &psmouse_attr_reg_26.dattr.attr,
    &psmouse_attr_debug.dattr.attr,
    &psmouse_attr_paritycheck.dattr.attr,
    NULL
};

static struct attribute_group elantech_attr_group = {
    .attrs = elantech_attrs,
};
#endif

/**
 * @brief 判断固件版本查询结果是否像真正的 Elantech 触摸板
 *
 * @details param[0] 为 0 时直接判为无效；param[1] 为 0 时视为有效；否则若
 *          param[2] 恰好等于通用 PS/2 鼠标的采样率之一（200、100、80、60、40、
 *          20、10），说明更像普通鼠标，判为无效；其余情况判为有效。此检查用于
 *          排除同样会响应 Elantech 魔数敲键的 Logitech 等设备。
 *
 * @param[in] param 固件版本查询返回的 3 字节
 *
 * @return true 表示签名有效，false 表示疑似非 Elantech 设备
 */

static bool elantech_is_signature_valid(const unsigned char *param)
{
    static const unsigned char rates[] = {200, 100, 80, 60, 40, 20, 10};
    int                        i;

    if (param[0] == 0) {
        return false;
    }

    if (param[1] == 0) {
        return true;
    }

    for (i = 0; i < ARRAY_SIZE(rates); i++) {
        if (param[2] == rates[i]) {
            return false;
        }
    }

    return true;
}

/**
 * @brief 用魔数敲键探测 Elantech 触摸板
 *
 * @details 先发 RESET_DIS，再发 DISABLE 与 3 次 SETSCALE11，最后 GETINFO 读取
 *          3 字节应答；任一命令失败即返回 -1。应答必须为 0x3c、0x03 且第 3
 *          字节为 0xc8 或 0x00，否则判为不是 Elantech。随后用 Synaptics 风格
 *          命令查询固件版本，并由 elantech_is_signature_valid 过滤掉伪装设备。
 *          探测成功且 set_properties 为真时登记厂商 "Elantech" 与名称
 *          "Touchpad"。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] set_properties 是否把厂商与名称写入 psmouse
 *
 * @return 0 表示识别为 Elantech，-1 表示命令失败或签名不匹配
 */
int elantech_detect(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[3];

    ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_RESET_DIS);

    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) ||
        ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        psmouse_dbg(psmouse, "sending Elantech magic knock failed.\n");
        return -1;
    }

    /*
     * Report this in case there are Elantech models that use a different
     * set of magic numbers
     */
    if (param[0] != 0x3c || param[1] != 0x03 || (param[2] != 0xc8 && param[2] != 0x00)) {
        psmouse_dbg(psmouse, "unexpected magic knock result 0x%02x, 0x%02x, 0x%02x.\n", param[0], param[1], param[2]);
        return -1;
    }

    /*
     * Query touchpad's firmware version and see if it reports known
     * value to avoid mis-detection. Logitech mice are known to respond
     * to Elantech magic knock and there might be more.
     */
    if (synaptics_send_cmd(psmouse, ETP_FW_VERSION_QUERY, param)) {
        psmouse_dbg(psmouse, "failed to query firmware version.\n");
        return -1;
    }

    psmouse_dbg(psmouse, "Elantech version query result 0x%02x, 0x%02x, 0x%02x.\n", param[0], param[1], param[2]);

    if (!elantech_is_signature_valid(param)) {
        psmouse_dbg(psmouse, "Probably not a real Elantech touchpad. Aborting.\n");
        return -1;
    }

    if (set_properties) {
        psmouse->vendor = "Elantech";
        psmouse->name   = "Touchpad";
    }

    return 0;
}

/**
 * @brief Elantech 断开回调：释放私有状态
 *
 * @details 移除 sysfs 属性组的动作被 \#if 0 屏蔽，实际只释放 psmouse->private
 *          指向的 elantech_data 并把该指针置空。
 *
 * @param[in,out] psmouse psmouse 设备
 */
static void elantech_disconnect(struct psmouse *psmouse)
{
#if 0
    sysfs_remove_group(&psmouse->ps2dev.serio->dev.kobj,
                       &elantech_attr_group);
#endif
    kfree(psmouse->private);
    psmouse->private = NULL;
}

/**
 * @brief Elantech 重连回调：复位后重新探测并回到绝对模式
 *
 * @details 依次执行 psmouse_reset、elantech_detect（不登记属性）与
 *          elantech_set_absolute_mode；探测或模式设置失败返回 -1，成功返回 0。
 *          psmouse_reset 的返回值未被检查。
 *
 * @param[in] psmouse psmouse 设备
 *
 * @return 0 成功，-1 表示探测失败或无法切回绝对模式
 */
static int elantech_reconnect(struct psmouse *psmouse)
{
    psmouse_reset(psmouse);

    if (elantech_detect(psmouse, 0)) {
        return -1;
    }

    if (elantech_set_absolute_mode(psmouse)) {
        psmouse_err(psmouse, "failed to put touchpad back into absolute mode.\n");
        return -1;
    }

    return 0;
}

/**
 * @brief 由固件版本推导硬件版本并设置相应工作参数
 *
 * @details 取固件版本 bit19:16 作为 IC 版本号 ver。固件低于 0x020030 或恰为
 *          0x020600 的老设备一律按硬件版本 1 处理；否则 ver 为 2 或 4 映射为
 *          硬件版本 2、5 映射为 3、6 映射为 4，其他取值返回 -1。随后选择查询
 *          命令实现（硬件版本不低于 3 用 elantech_send_cmd，否则用
 *          synaptics_send_cmd），默认打开奇偶校验；对固件 0x020022、0x020600
 *          打开 jumpy_cursor 坐标跳变规避；硬件版本大于 1 时把 debug 设为 1，
 *          且固件不低于 0x020800 时置 reports_pressure。
 *
 * @param[in,out] etd 待填充的设备状态，fw_version 须已就绪
 *
 * @return 0 成功，-1 表示未知的硬件版本
 */
static int elantech_set_properties(struct elantech_data *etd)
{
    /* This represents the version of IC body. */
    int ver = (etd->fw_version & 0x0f0000) >> 16;

    /* Early version of Elan touchpads doesn't obey the rule. */
    if (etd->fw_version < 0x020030 || etd->fw_version == 0x020600) {
        etd->hw_version = 1;
    } else {
        switch (ver) {
            case 2:
            case 4:
                etd->hw_version = 2;
                break;

            case 5:
                etd->hw_version = 3;
                break;

            case 6:
                etd->hw_version = 4;
                break;

            default:
                return -1;
        }
    }

    /* decide which send_cmd we're gonna use early */
    etd->send_cmd     = etd->hw_version >= 3 ? elantech_send_cmd : synaptics_send_cmd;

    /* Turn on packet checking by default */
    etd->paritycheck  = 1;

    /*
     * This firmware suffers from misreporting coordinates when
     * a touch action starts causing the mouse cursor or scrolled page
     * to jump. Enable a workaround.
     */
    etd->jumpy_cursor = (etd->fw_version == 0x020022 || etd->fw_version == 0x020600);

    if (etd->hw_version > 1) {
        /* For now show extra debug information */
        etd->debug = 1;

        if (etd->fw_version >= 0x020800) {
            etd->reports_pressure = true;
        }
    }

    return 0;
}

/**
 * @brief 初始化 Elantech 触摸板并登记协议回调
 *
 * @details 分配并清零 elantech_data 挂到 psmouse->private（失败返回 -ENOMEM），
 *          复位设备后预计算 256 项奇偶校验表（parity[i] = parity[i & (i-1)] ^ 1）。
 *          随后重新查询固件版本拼成 24 位 fw_version，调用
 *          elantech_set_properties 判定硬件版本，打印版本信息，再查询能力字节
 *          存入 etd->capabilities。接着设置绝对模式、登记输入设备参数，创建
 *          sysfs 属性组（实际被 \#if 0 禁用，error 恒为 0），最后装上
 *          elantech_process_byte 协议处理函数、disconnect/reconnect 回调，并按
 *          硬件版本设置包长（版本 1 为 4 字节，其余为 6 字节）。任一步失败都跳转
 *          init_fail 释放私有数据并返回 -1。
 *
 * @param[in,out] psmouse 已被 elantech_detect 识别的设备
 *
 * @return 0 成功；-ENOMEM 表示内存不足；-1 表示版本/能力查询、模式设置或参数
 *         登记失败
 */
int elantech_init(struct psmouse *psmouse)
{
    struct elantech_data *etd;
    int                   i, error;
    unsigned char         param[3];

    psmouse->private = etd = kzalloc(sizeof(struct elantech_data), GFP_KERNEL);

    if (!etd) {
        return -ENOMEM;
    }

    psmouse_reset(psmouse);

    etd->parity[0] = 1;

    for (i = 1; i < 256; i++) {
        etd->parity[i] = etd->parity[i & (i - 1)] ^ 1;
    }

    /*
     * Do the version query again so we can store the result
     */
    if (synaptics_send_cmd(psmouse, ETP_FW_VERSION_QUERY, param)) {
        psmouse_err(psmouse, "failed to query firmware version.\n");
        goto init_fail;
    }

    etd->fw_version = (param[0] << 16) | (param[1] << 8) | param[2];

    if (elantech_set_properties(etd)) {
        psmouse_err(psmouse, "unknown hardware version, aborting...\n");
        goto init_fail;
    }

    psmouse_info(psmouse, "assuming hardware version %d (with firmware version 0x%02x%02x%02x)\n", etd->hw_version, param[0], param[1], param[2]);

    if (etd->send_cmd(psmouse, ETP_CAPABILITIES_QUERY, etd->capabilities)) {
        psmouse_err(psmouse, "failed to query capabilities.\n");
        goto init_fail;
    }

    psmouse_info(
        psmouse, "Synaptics capabilities query result 0x%02x, 0x%02x, 0x%02x.\n", etd->capabilities[0], etd->capabilities[1], etd->capabilities[2]);

    if (elantech_set_absolute_mode(psmouse)) {
        psmouse_err(psmouse, "failed to put touchpad into absolute mode.\n");
        goto init_fail;
    }

    if (elantech_set_input_params(psmouse)) {
        psmouse_err(psmouse, "failed to query touchpad range.\n");
        goto init_fail;
    }

#if 0
    error = sysfs_create_group(&psmouse->ps2dev.serio->dev.kobj,
                               &elantech_attr_group);
#else
    error = 0;
#/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









endif

    if (error) {
        psmouse_err(psmouse, "failed to create sysfs attributes, error: %d.\n", error);
        goto init_fail;
    }

    psmouse->protocol_handler = elantech_process_byte;
    psmouse->disconnect       = elantech_disconnect;
    psmouse->reconnect        = elantech_reconnect;
    psmouse->pktsize          = etd->hw_version > 1 ? 6 : 4;

    return 0;

init_fail:
    kfree(etd);
    return -1;
}
