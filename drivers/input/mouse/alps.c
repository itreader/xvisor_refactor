/**
 * @file drivers/input/mouse/alps.c
 * @brief 中文简要说明
 */
/*
 * ALPS touchpad PS/2 mouse driver
 *
 * Copyright (c) 2003 Neil Brown <neilb@cse.unsw.edu.au>
 * Copyright (c) 2003-2005 Peter Osterlund <petero2@telia.com>
 * Copyright (c) 2004 Dmitry Torokhov <dtor@mail.ru>
 * Copyright (c) 2005 Vojtech Pavlik <vojtech@suse.cz>
 * Copyright (c) 2009 Sebastian Kapfer <sebastian_kapfer@gmx.net>
 *
 * ALPS detection, tap switching and status querying info is taken from
 * tpconfig utility (by C. Scott Ananian and Bruce Kall).
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include <linux/input.h>
#include <linux/input/mt.h>
#include <linux/libps2.h>
#include <linux/serio.h>
#include <linux/slab.h>

#include "alps.h"
#include "psmouse.h"

/*
 * Definitions for ALPS version 3 and 4 command mode protocol
 */
#define ALPS_V3_X_MAX      2000
#define ALPS_V3_Y_MAX      1400

#define ALPS_BITMAP_X_BITS 15
#define ALPS_BITMAP_Y_BITS 11

#define ALPS_CMD_NIBBLE_10 0x01f2

static const struct alps_nibble_commands alps_v3_nibble_commands[] = {
    {PSMOUSE_CMD_SETPOLL,    0x00}, /* 0 */
    {PSMOUSE_CMD_RESET_DIS,  0x00}, /* 1 */
    {PSMOUSE_CMD_SETSCALE21, 0x00}, /* 2 */
    {PSMOUSE_CMD_SETRATE,    0x0a}, /* 3 */
    {PSMOUSE_CMD_SETRATE,    0x14}, /* 4 */
    {PSMOUSE_CMD_SETRATE,    0x28}, /* 5 */
    {PSMOUSE_CMD_SETRATE,    0x3c}, /* 6 */
    {PSMOUSE_CMD_SETRATE,    0x50}, /* 7 */
    {PSMOUSE_CMD_SETRATE,    0x64}, /* 8 */
    {PSMOUSE_CMD_SETRATE,    0xc8}, /* 9 */
    {ALPS_CMD_NIBBLE_10,     0x00}, /* a */
    {PSMOUSE_CMD_SETRES,     0x00}, /* b */
    {PSMOUSE_CMD_SETRES,     0x01}, /* c */
    {PSMOUSE_CMD_SETRES,     0x02}, /* d */
    {PSMOUSE_CMD_SETRES,     0x03}, /* e */
    {PSMOUSE_CMD_SETSCALE11, 0x00}, /* f */
};

static const struct alps_nibble_commands alps_v4_nibble_commands[] = {
    {PSMOUSE_CMD_ENABLE,     0x00}, /* 0 */
    {PSMOUSE_CMD_RESET_DIS,  0x00}, /* 1 */
    {PSMOUSE_CMD_SETSCALE21, 0x00}, /* 2 */
    {PSMOUSE_CMD_SETRATE,    0x0a}, /* 3 */
    {PSMOUSE_CMD_SETRATE,    0x14}, /* 4 */
    {PSMOUSE_CMD_SETRATE,    0x28}, /* 5 */
    {PSMOUSE_CMD_SETRATE,    0x3c}, /* 6 */
    {PSMOUSE_CMD_SETRATE,    0x50}, /* 7 */
    {PSMOUSE_CMD_SETRATE,    0x64}, /* 8 */
    {PSMOUSE_CMD_SETRATE,    0xc8}, /* 9 */
    {ALPS_CMD_NIBBLE_10,     0x00}, /* a */
    {PSMOUSE_CMD_SETRES,     0x00}, /* b */
    {PSMOUSE_CMD_SETRES,     0x01}, /* c */
    {PSMOUSE_CMD_SETRES,     0x02}, /* d */
    {PSMOUSE_CMD_SETRES,     0x03}, /* e */
    {PSMOUSE_CMD_SETSCALE11, 0x00}, /* f */
};

#define ALPS_DUALPOINT    0x02                                                         /* touchpad has trackstick */
#define ALPS_PASS         0x04                                                         /* device has a pass-through port */

#define ALPS_WHEEL        0x08                                                         /* hardware wheel present */
#define ALPS_FW_BK_1      0x10                                                         /* front & back buttons present */
#define ALPS_FW_BK_2      0x20                                                         /* front & back buttons present */
#define ALPS_FOUR_BUTTONS 0x40                                                         /* 4 direction button present */
#define ALPS_PS2_INTERLEAVED                                                                                                                         \
    0x80                                                                               /* 3-byte PS/2 packet interleaved with                        \
                                                                              6-byte ALPS packet */

static const struct alps_model_info alps_model_data[] = {
    {{0x32, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_PASS | ALPS_DUALPOINT                       }, /* Toshiba Salellite Pro M10 */
    {{0x33, 0x02, 0x0a}, 0x00, ALPS_PROTO_V1, 0x88, 0xf8, 0                                                }, /* UMAX-530T */
    {{0x53, 0x02, 0x0a}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x53, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x60, 0x03, 0xc8}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                }, /* HP ze1115 */
    {{0x63, 0x02, 0x0a}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x63, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x63, 0x02, 0x28}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_FW_BK_2                                     }, /* Fujitsu Siemens S6010 */
    {{0x63, 0x02, 0x3c}, 0x00, ALPS_PROTO_V2, 0x8f, 0x8f, ALPS_WHEEL                                       }, /* Toshiba Satellite S2400-103 */
    {{0x63, 0x02, 0x50}, 0x00, ALPS_PROTO_V2, 0xef, 0xef, ALPS_FW_BK_1                                     }, /* NEC Versa L320 */
    {{0x63, 0x02, 0x64}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x63, 0x03, 0xc8}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_PASS | ALPS_DUALPOINT                       }, /* Dell Latitude D800 */
    {{0x73, 0x00, 0x0a}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_DUALPOINT                                   }, /* ThinkPad R61 8918-5QG */
    {{0x73, 0x02, 0x0a}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, 0                                                },
    {{0x73, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_FW_BK_2                                     }, /* Ahtec Laptop */
    {{0x20, 0x02, 0x0e}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_PASS | ALPS_DUALPOINT                       }, /* XXX */
    {{0x22, 0x02, 0x0a}, 0x00, ALPS_PROTO_V2, 0xf8, 0xf8, ALPS_PASS | ALPS_DUALPOINT                       },
    {{0x22, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xff, 0xff, ALPS_PASS | ALPS_DUALPOINT                       }, /* Dell Latitude D600 */
    /* Dell Latitude E5500, E6400, E6500, Precision M4400 */
    {{0x62, 0x02, 0x14}, 0x00, ALPS_PROTO_V2, 0xcf, 0xcf, ALPS_PASS | ALPS_DUALPOINT | ALPS_PS2_INTERLEAVED},
    {{0x73, 0x02, 0x50}, 0x00, ALPS_PROTO_V2, 0xcf, 0xcf, ALPS_FOUR_BUTTONS                                }, /* Dell Vostro 1400 */
    {{0x52, 0x01, 0x14}, 0x00, ALPS_PROTO_V2, 0xff, 0xff, ALPS_PASS | ALPS_DUALPOINT | ALPS_PS2_INTERLEAVED}, /* Toshiba Tecra A11-11L */
    {{0x73, 0x02, 0x64}, 0x9b, ALPS_PROTO_V3, 0x8f, 0x8f, ALPS_DUALPOINT                                   },
    {{0x73, 0x02, 0x64}, 0x9d, ALPS_PROTO_V3, 0x8f, 0x8f, ALPS_DUALPOINT                                   },
    {{0x73, 0x02, 0x64}, 0x8a, ALPS_PROTO_V4, 0x8f, 0x8f, 0                                                },
};

/*
 * XXX - this entry is suspicious. First byte has zero lower nibble,
 * which is what a normal mouse would report. Also, the value 0x0e
 * isn't valid per PS/2 spec.
 */

/**
 * @brief 判断首字节是否符合指定 ALPS 型号的掩码约定
 *
 * @details 用 model->mask0 屏蔽 data 后与 model->byte0 比较，供组包阶段
 *          拒绝不属于当前型号的数据包。
 *
 * @param[in] model 当前识别出的 ALPS 型号描述
 * @param[in] data 待检查的数据包首字节
 *
 * @return true 表示首字节合法，false 表示不合法
 */

static bool alps_is_valid_first_byte(const struct alps_model_info *model, unsigned char data)
{
    return (data & model->mask0) == model->byte0;
}

/**
 * @brief 按按键当前归属把左/右/中键事件上报到对应设备
 *
 * @details 触摸板与指点杆共享按键：若 dev2 上某个按键当前已处于按下状态，
 *          该按键事件继续走 dev2，否则走 dev1；三个按键分别判断。函数最后
 *          对参数 dev2 调用 input_sync，dev1 的同步由调用者负责。
 *
 * @param[in] psmouse 保留参数，当前实现未使用
 * @param[in] dev1 触摸板输入设备
 * @param[in] dev2 指点杆/双点输入设备
 * @param[in] left 左键状态，非 0 表示按下
 * @param[in] right 右键状态，非 0 表示按下
 * @param[in] middle 中键状态，非 0 表示按下
 */

static void alps_report_buttons(struct psmouse *psmouse, input_device_t *dev1, input_device_t *dev2, int left, int right, int middle)
{
    input_device_t *dev;

    /*
     * If shared button has already been reported on the
     * other device (dev2) then this event should be also
     * sent through that device.
     */
    dev = test_bit(BTN_LEFT, dev2->key) ? dev2 : dev1;
    input_report_key(dev, BTN_LEFT, left);

    dev = test_bit(BTN_RIGHT, dev2->key) ? dev2 : dev1;
    input_report_key(dev, BTN_RIGHT, right);

    dev = test_bit(BTN_MIDDLE, dev2->key) ? dev2 : dev1;
    input_report_key(dev, BTN_MIDDLE, middle);

    /*
     * Sync the _other_ device now, we'll do the first
     * device later once we report the rest of the events.
     */
    input_sync(dev2);
}

/**
 * @brief 解析并上报 V1/V2 协议的 6 字节触摸板数据包
 *
 * @details 先按 model->proto_version 解码按键、坐标和压力：V1 与 V2 的位域
 *          布局不同。若型号带 ALPS_DUALPOINT 且 z 为 127，则把该包解释为
 *          指点杆相对位移，按 768/512 做中心偏移并取反 Y 后经 dev2 上报，
 *          随后直接返回。V2 还支持 ALPS_FW_BK_1/ALPS_FW_BK_2 前后键，
 *          其中 ALPS_FW_BK_2 在两个键同时按下时改报中键。
 *          硬件轻击（ges 且非 fin）被转换为 z=40；当 ges、fin 同时成立且上次
 *          fin 为 0 时，先补发一次 z=0 的 tap-drag 释放序列。z>30 置
 *          BTN_TOUCH，z<25 清除，只有 z>0 时才更新 ABS_X/ABS_Y。最后按型号
 *          能力上报滚轮、前进/后退键或四个方向键，并向 dev 发 SYN。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_packet_v1_v2(struct psmouse *psmouse)
{
    struct alps_data *private            = psmouse->private;
    const struct alps_model_info *model  = private->i;
    unsigned char                *packet = psmouse->packet;
    input_device_t               *dev    = psmouse->dev;
    input_device_t               *dev2   = private->dev2;
    int                           x, y, z, ges, fin, left, right, middle;
    int                           back = 0, forward = 0;

    if (model->proto_version == ALPS_PROTO_V1) {
        left   = packet[2] & 0x10;
        right  = packet[2] & 0x08;
        middle = 0;
        x      = packet[1] | ((packet[0] & 0x07) << 7);
        y      = packet[4] | ((packet[3] & 0x07) << 7);
        z      = packet[5];
    } else {
        left   = packet[3] & 1;
        right  = packet[3] & 2;
        middle = packet[3] & 4;
        x      = packet[1] | ((packet[2] & 0x78) << (7 - 3));
        y      = packet[4] | ((packet[3] & 0x70) << (7 - 4));
        z      = packet[5];
    }

    if (model->flags & ALPS_FW_BK_1) {
        back    = packet[0] & 0x10;
        forward = packet[2] & 4;
    }

    if (model->flags & ALPS_FW_BK_2) {
        back    = packet[3] & 4;
        forward = packet[2] & 4;

        if ((middle = forward && back)) {
            forward = back = 0;
        }
    }

    ges = packet[2] & 1;
    fin = packet[2] & 2;

    if ((model->flags & ALPS_DUALPOINT) && z == 127) {
        input_report_rel(dev2, REL_X, (x > 383 ? (x - 768) : x));
        input_report_rel(dev2, REL_Y, -(y > 255 ? (y - 512) : y));

        alps_report_buttons(psmouse, dev2, dev, left, right, middle);

        input_sync(dev2);
        return;
    }

    alps_report_buttons(psmouse, dev, dev2, left, right, middle);

    /* Convert hardware tap to a reasonable Z value */
    if (ges && !fin) {
        z = 40;
    }

    /*
     * A "tap and drag" operation is reported by the hardware as a transition
     * from (!fin && ges) to (fin && ges). This should be translated to the
     * sequence Z>0, Z==0, Z>0, so the Z==0 event has to be generated manually.
     */
    if (ges && fin && !private->prev_fin) {
        input_report_abs(dev, ABS_X, x);
        input_report_abs(dev, ABS_Y, y);
        input_report_abs(dev, ABS_PRESSURE, 0);
        input_report_key(dev, BTN_TOOL_FINGER, 0);
        input_sync(dev);
    }

    private->prev_fin = fin;

    if (z > 30) {
        input_report_key(dev, BTN_TOUCH, 1);
    }

    if (z < 25) {
        input_report_key(dev, BTN_TOUCH, 0);
    }

    if (z > 0) {
        input_report_abs(dev, ABS_X, x);
        input_report_abs(dev, ABS_Y, y);
    }

    input_report_abs(dev, ABS_PRESSURE, z);
    input_report_key(dev, BTN_TOOL_FINGER, z > 0);

    if (model->flags & ALPS_WHEEL) {
        input_report_rel(dev, REL_WHEEL, ((packet[2] << 1) & 0x08) - ((packet[0] >> 4) & 0x07));
    }

    if (model->flags & (ALPS_FW_BK_1 | ALPS_FW_BK_2)) {
        input_report_key(dev, BTN_FORWARD, forward);
        input_report_key(dev, BTN_BACK, back);
    }

    if (model->flags & ALPS_FOUR_BUTTONS) {
        input_report_key(dev, BTN_0, packet[2] & 4);
        input_report_key(dev, BTN_1, packet[0] & 0x10);
        input_report_key(dev, BTN_2, packet[3] & 4);
        input_report_key(dev, BTN_3, packet[0] & 0x20);
    }

    input_sync(dev);
}

/**
 * @brief 从 X/Y 位图推算接触点包围盒及手指数
 *
 * @details 任一方向位图为 0 时返回 0。X 位图从低位向高位扫描连续置位的段，
 *          得到 x_low（第一段）与 x_high（第二段）；Y 位图的方向相反，先左移
 *          对齐到高 ALPS_BITMAP_Y_BITS 位，再从最高位向低位扫描。手指数取
 *          两轴段数的较大值。当手指数大于 1 而某一轴只有一段时，把该段对半
 *          拆成两段，以近似被合并的两个接触点。最后按 ALPS_V3_X_MAX/Y_MAX
 *          与位宽把段中心换算为坐标写入 x1/y1，手指数大于 1 时再写 x2/y2。
 *
 * @param[in] x_map X 方向接触位图
 * @param[in] y_map Y 方向接触位图
 * @param[out] x1 第一个接触点的 X 坐标
 * @param[out] y1 第一个接触点的 Y 坐标
 * @param[out] x2 第二个接触点的 X 坐标（仅手指数大于 1 时有效）
 * @param[out] y2 第二个接触点的 Y 坐标（仅手指数大于 1 时有效）
 *
 * @return 检测到的手指数；0 表示至少一个方向位图为空
 */
static int alps_process_bitmap(uint32_t x_map, uint32_t y_map, int *x1, int *y1, int *x2, int *y2)
{
    struct alps_bitmap_point {
        int start_bit;
        int num_bits;
    };

    int                      fingers_x = 0, fingers_y = 0, fingers;
    int                      i, bit, prev_bit;
    struct alps_bitmap_point x_low =
                                 {
                                     0,
                                 },
                             x_high = {
                                 0,
                             };
    struct alps_bitmap_point y_low =
                                 {
                                     0,
                                 },
                             y_high = {
                                 0,
                             };
    struct alps_bitmap_point *point;

    if (!x_map || !y_map) {
        return 0;
    }

    *x1 = *y1 = *x2 = *y2 = 0;

    prev_bit              = 0;
    point                 = &x_low;

    for (i = 0; x_map != 0; i++, x_map >>= 1) {
        bit = x_map & 1;

        if (bit) {
            if (!prev_bit) {
                point->start_bit = i;
                fingers_x++;
            }

            point->num_bits++;
        } else {
            if (prev_bit) {
                point = &x_high;
            } else {
                point->num_bits = 0;
            }
        }

        prev_bit = bit;
    }

    /*
     * y bitmap is reversed for what we need (lower positions are in
     * higher bits), so we process from the top end.
     */
    y_map    = y_map << (sizeof(y_map) * BITS_PER_BYTE - ALPS_BITMAP_Y_BITS);
    prev_bit = 0;
    point    = &y_low;

    for (i = 0; y_map != 0; i++, y_map <<= 1) {
        bit = y_map & (1 << (sizeof(y_map) * BITS_PER_BYTE - 1));

        if (bit) {
            if (!prev_bit) {
                point->start_bit = i;
                fingers_y++;
            }

            point->num_bits++;
        } else {
            if (prev_bit) {
                point = &y_high;
            } else {
                point->num_bits = 0;
            }
        }

        prev_bit = bit;
    }

    /*
     * Fingers can overlap, so we use the maximum count of fingers
     * on either axis as the finger count.
     */
    fingers = max(fingers_x, fingers_y);

    /*
     * If total fingers is > 1 but either axis reports only a single
     * contact, we have overlapping or adjacent fingers. For the
     * purposes of creating a bounding box, divide the single contact
     * (roughly) equally between the two points.
     */
    if (fingers > 1) {
        if (fingers_x == 1) {
            i                = x_low.num_bits / 2;
            x_low.num_bits   = x_low.num_bits - i;
            x_high.start_bit = x_low.start_bit + i;
            x_high.num_bits  = max(i, 1);
        } else if (fingers_y == 1) {
            i                = y_low.num_bits / 2;
            y_low.num_bits   = y_low.num_bits - i;
            y_high.start_bit = y_low.start_bit + i;
            y_high.num_bits  = max(i, 1);
        }
    }

    *x1 = (ALPS_V3_X_MAX * (2 * x_low.start_bit + x_low.num_bits - 1)) / (2 * (ALPS_BITMAP_X_BITS - 1));
    *y1 = (ALPS_V3_Y_MAX * (2 * y_low.start_bit + y_low.num_bits - 1)) / (2 * (ALPS_BITMAP_Y_BITS - 1));

    if (fingers > 1) {
        *x2 = (ALPS_V3_X_MAX * (2 * x_high.start_bit + x_high.num_bits - 1)) / (2 * (ALPS_BITMAP_X_BITS - 1));
        *y2 = (ALPS_V3_Y_MAX * (2 * y_high.start_bit + y_high.num_bits - 1)) / (2 * (ALPS_BITMAP_Y_BITS - 1));
    }

    return fingers;
}

/**
 * @brief 设置单个半 MT 槽位的状态与坐标
 *
 * @details 先选中 slot，再以 MT_TOOL_FINGER 上报该槽位是否激活；仅当 active
 *          为真时更新 ABS_MT_POSITION_X/Y，未激活的槽位不写坐标。
 *
 * @param[in,out] dev 输入设备
 * @param[in] slot MT 槽位索引
 * @param[in] active 槽位是否有接触
 * @param[in] x 接触点 X 坐标
 * @param[in] y 接触点 Y 坐标
 */

static void alps_set_slot(input_device_t *dev, int slot, bool active, int x, int y)
{
    input_mt_slot(dev, slot);
    input_mt_report_slot_state(dev, MT_TOOL_FINGER, active);

    if (active) {
        input_report_abs(dev, ABS_MT_POSITION_X, x);
        input_report_abs(dev, ABS_MT_POSITION_Y, y);
    }
}

/**
 * @brief 以半 MT 方式上报最多两个接触点
 *
 * @details 槽 0 在 num_fingers 非 0 时激活并写入 (x1,y1)；槽 1 仅在
 *          num_fingers 等于 2 时激活并写入 (x2,y2)。
 *
 * @param[in,out] dev 输入设备
 * @param[in] num_fingers 手指数
 * @param[in] x1 第一个接触点 X 坐标
 * @param[in] y1 第一个接触点 Y 坐标
 * @param[in] x2 第二个接触点 X 坐标
 * @param[in] y2 第二个接触点 Y 坐标
 */

static void alps_report_semi_mt_data(input_device_t *dev, int num_fingers, int x1, int y1, int x2, int y2)
{
    alps_set_slot(dev, 0, num_fingers != 0, x1, y1);
    alps_set_slot(dev, 1, num_fingers == 2, x2, y2);
}

/**
 * @brief 解析并上报 V3 协议中的指点杆数据包
 *
 * @details 要求 packet[0] 的 bit6 置位，否则打印调试信息并丢弃。packet[1]、
 *          packet[2]、packet[4] 全为 0x7f 的包被视为数据流结束标记而忽略。
 *          X/Y 由 packet[0] 的高位与 packet[1]/packet[2] 的低 7 位拼成有符号
 *          8 位数，再除以 8 缩小，REL_Y 取反后上报。按键取自 packet[3] 低
 *          3 位：首次看到任一按键按下时置 ALPS_QUIRK_TRACKSTICK_BUTTONS，
 *          只有该 quirk 生效后才上报按键，避免与触摸板包中的指点杆按键重复。
 *          压力 z 的解析位于 \#if 0 分支，当前未使用。最后同步 dev2。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_trackstick_packet_v3(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    unsigned char  *packet    = psmouse->packet;
    input_device_t *dev       = private->dev2;
#if 0
    int x, y, z, left, right, middle;
#else
    int x, y, left, right, middle;
#endif

    /* Sanity check packet */
    if (!(packet[0] & 0x40)) {
        psmouse_dbg(psmouse, "Bad trackstick packet, discarding\n");
        return;
    }

    /*
     * There's a special packet that seems to indicate the end
     * of a stream of trackstick data. Filter these out.
     */
    if (packet[1] == 0x7f && packet[2] == 0x7f && packet[4] == 0x7f) {
        return;
    }

    x = (int8_t)(((packet[0] & 0x20) << 2) | (packet[1] & 0x7f));
    y = (int8_t)(((packet[0] & 0x10) << 3) | (packet[2] & 0x7f));
#if 0
    z = (packet[4] & 0x7c) >> 2;
#endif

    /*
     * The x and y values tend to be quite large, and when used
     * alone the trackstick is difficult to use. Scale them down
     * to compensate.
     */
    x /= 8;
    y /= 8;

    input_report_rel(dev, REL_X, x);
    input_report_rel(dev, REL_Y, -y);

    /*
     * Most ALPS models report the trackstick buttons in the touchpad
     * packets, but a few report them here. No reliable way has been
     * found to differentiate between the models upfront, so we enable
     * the quirk in response to seeing a button press in the trackstick
     * packet.
     */
    left   = packet[3] & 0x01;
    right  = packet[3] & 0x02;
    middle = packet[3] & 0x04;

    if (!(private->quirks & ALPS_QUIRK_TRACKSTICK_BUTTONS) && (left || right || middle)) {
        private->quirks |= ALPS_QUIRK_TRACKSTICK_BUTTONS;
    }

    if (private->quirks & ALPS_QUIRK_TRACKSTICK_BUTTONS) {
        input_report_key(dev, BTN_LEFT, left);
        input_report_key(dev, BTN_RIGHT, right);
        input_report_key(dev, BTN_MIDDLE, middle);
    }

    input_sync(dev);
    return;
}

/**
 * @brief 解析并上报 V3 协议的触摸板位置包与位图包
 *
 * @details 位图包与位置包无法由单个字节区分，只能依赖"位图包总是跟随在
 *          packet[4] bit6 置位的位置包之后"这一规律。multi_packet 置位时，
 *          若当前包 packet[0] bit6 置位，则从中解析手指数与 X/Y 位图，调用
 *          alps_process_bitmap 得到包围盒；若位图手指数小于 2 而声明的手指数
 *          大于 1，则把声明值降为位图结果。随后改用缓存的位置包继续处理；
 *          当前包不是位图包时清除 multi_packet。
 *          位置包 packet[0] bit6 置位视为可疑数据（如手掌平贴）直接丢弃；
 *          若此前没有待处理位图包且 packet[4] bit6 置位，则缓存该包并返回。
 *          之后解码按键与 x/y/z，丢弃 x、y 非 0 但 z 为 0 的异常包。没有
 *          MT 数据时退回单点 (x,y)，手指数由 z 是否大于 0 决定。z>=64 置
 *          BTN_TOUCH，否则清除；上报半 MT、手指数、按键、ABS_X/Y（z>0）与
 *          压力后同步。若指点杆按键 quirk 未置位，再把 packet[3] 的
 *          bit4..6 作为指点杆按键上报到 dev2 并同步。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_touchpad_packet_v3(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    unsigned char  *packet    = psmouse->packet;
    input_device_t *dev       = psmouse->dev;
    input_device_t *dev2      = private->dev2;
    int             x, y, z;
    int             left, right, middle;
    int             x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    int             fingers = 0, bmap_fingers;
    uint32_t        x_bitmap, y_bitmap;

    /*
     * There's no single feature of touchpad position and bitmap packets
     * that can be used to distinguish between them. We rely on the fact
     * that a bitmap packet should always follow a position packet with
     * bit 6 of packet[4] set.
     */
    if (private->multi_packet) {
        /*
         * Sometimes a position packet will indicate a multi-packet
         * sequence, but then what follows is another position
         * packet. Check for this, and when it happens process the
         * position packet as usual.
         */
        if (packet[0] & 0x40) {
            fingers      = (packet[5] & 0x3) + 1;
            x_bitmap     = ((packet[4] & 0x7e) << 8) | ((packet[1] & 0x7f) << 2) | ((packet[0] & 0x30) >> 4);
            y_bitmap     = ((packet[3] & 0x70) << 4) | ((packet[2] & 0x7f) << 1) | (packet[4] & 0x01);

            bmap_fingers = alps_process_bitmap(x_bitmap, y_bitmap, &x1, &y1, &x2, &y2);

            /*
             * We shouldn't report more than one finger if
             * we don't have two coordinates.
             */
            if (fingers > 1 && bmap_fingers < 2) {
                fingers = bmap_fingers;
            }

            /* Now process position packet */
            packet = private->multi_data;
        } else {
            private->multi_packet = 0;
        }
    }

    /*
     * Bit 6 of byte 0 is not usually set in position packets. The only
     * times it seems to be set is in situations where the data is
     * suspect anyway, e.g. a palm resting flat on the touchpad. Given
     * this combined with the fact that this bit is useful for filtering
     * out misidentified bitmap packets, we reject anything with this
     * bit set.
     */
    if (packet[0] & 0x40) {
        return;
    }

    if (!private->multi_packet && (packet[4] & 0x40)) {
        private->multi_packet = 1;
        memcpy(private->multi_data, packet, sizeof(private->multi_data));
        return;
    }

    private->multi_packet = 0;

    left                  = packet[3] & 0x01;
    right                 = packet[3] & 0x02;
    middle                = packet[3] & 0x04;

    x                     = ((packet[1] & 0x7f) << 4) | ((packet[4] & 0x30) >> 2) | ((packet[0] & 0x30) >> 4);
    y                     = ((packet[2] & 0x7f) << 4) | (packet[4] & 0x0f);
    z                     = packet[5] & 0x7f;

    /*
     * Sometimes the hardware sends a single packet with z = 0
     * in the middle of a stream. Real releases generate packets
     * with x, y, and z all zero, so these seem to be flukes.
     * Ignore them.
     */
    if (x && y && !z) {
        return;
    }

    /*
     * If we don't have MT data or the bitmaps were empty, we have
     * to rely on ST data.
     */
    if (!fingers) {
        x1      = x;
        y1      = y;
        fingers = z > 0 ? 1 : 0;
    }

    if (z >= 64) {
        input_report_key(dev, BTN_TOUCH, 1);
    } else {
        input_report_key(dev, BTN_TOUCH, 0);
    }

    alps_report_semi_mt_data(dev, fingers, x1, y1, x2, y2);

    input_mt_report_finger_count(dev, fingers);

    input_report_key(dev, BTN_LEFT, left);
    input_report_key(dev, BTN_RIGHT, right);
    input_report_key(dev, BTN_MIDDLE, middle);

    if (z > 0) {
        input_report_abs(dev, ABS_X, x);
        input_report_abs(dev, ABS_Y, y);
    }

    input_report_abs(dev, ABS_PRESSURE, z);

    input_sync(dev);

    if (!(private->quirks & ALPS_QUIRK_TRACKSTICK_BUTTONS)) {
        left   = packet[3] & 0x10;
        right  = packet[3] & 0x20;
        middle = packet[3] & 0x40;

        input_report_key(dev2, BTN_LEFT, left);
        input_report_key(dev2, BTN_RIGHT, right);
        input_report_key(dev2, BTN_MIDDLE, middle);
        input_sync(dev2);
    }
}

/**
 * @brief 按末字节区分 V3 指点杆包与触摸板包并分发
 *
 * @details packet[5] 等于 0x3f 时视为指点杆包，交给
 *          alps_process_trackstick_packet_v3；其余交给
 *          alps_process_touchpad_packet_v3。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_packet_v3(struct psmouse *psmouse)
{
    unsigned char *packet = psmouse->packet;

    /*
     * v3 protocol packets come in three types, two representing
     * touchpad data and one representing trackstick data.
     * Trackstick packets seem to be distinguished by always
     * having 0x3f in the last byte. This value has never been
     * observed in the last byte of either of the other types
     * of packets.
     */
    if (packet[5] == 0x3f) {
        alps_process_trackstick_packet_v3(psmouse);
        return;
    }

    alps_process_touchpad_packet_v3(psmouse);
}

/**
 * @brief 解析并上报 V4 协议的 8 字节数据包
 *
 * @details V4 的位图数据分散在连续 3 个包的 packet[6]/packet[7] 中。
 *          packet[6] bit6 置位表示新一轮位图序列开始，先清零 multi_packet；
 *          multi_packet 大于 2 时触发 WARN_ON_ONCE 并丢弃该包。按
 *          2*multi_packet 的偏移缓存两个字节，累计到第 3 包时重组 X/Y 位图，
 *          调用 alps_process_bitmap，并把结果保存到 private 的
 *          fingers/x1/x2/y1/y2。随后解码左右键与 x/y/z：若缓存的 fingers
 *          小于 2 则退回单点 (x,y)，否则使用缓存的 MT 坐标。z>=64 置
 *          BTN_TOUCH；上报半 MT、手指数、按键、ABS_X/Y（z>0）与压力后同步。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_packet_v4(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    unsigned char  *packet    = psmouse->packet;
    input_device_t *dev       = psmouse->dev;
    int             offset;
    int             x, y, z;
    int             left, right;
    int             x1, y1, x2, y2;
    int             fingers = 0;
    uint32_t        x_bitmap, y_bitmap;

    /*
     * v4 has a 6-byte encoding for bitmap data, but this data is
     * broken up between 3 normal packets. Use private->multi_packet to
     * track our position in the bitmap packet.
     */
    if (packet[6] & 0x40) {
        /* sync, reset position */
        private->multi_packet = 0;
    }

    if (WARN_ON_ONCE(private->multi_packet > 2)) {
        return;
    }

    offset                          = 2 * private->multi_packet;
    private->multi_data[offset]     = packet[6];
    private->multi_data[offset + 1] = packet[7];

    if (++private->multi_packet > 2) {
        private->multi_packet = 0;

        x_bitmap = ((private->multi_data[2] & 0x1f) << 10) | ((private->multi_data[3] & 0x60) << 3) | ((private->multi_data[0] & 0x3f) << 2) |
                   ((private->multi_data[1] & 0x60) >> 5);
        y_bitmap         = ((private->multi_data[5] & 0x01) << 10) | ((private->multi_data[3] & 0x1f) << 5) | (private->multi_data[1] & 0x1f);

        fingers          = alps_process_bitmap(x_bitmap, y_bitmap, &x1, &y1, &x2, &y2);

        /* Store MT data.*/
        private->fingers = fingers;
        private->x1      = x1;
        private->x2      = x2;
        private->y1      = y1;
        private->y2      = y2;
    }

    left  = packet[4] & 0x01;
    right = packet[4] & 0x02;

    x     = ((packet[1] & 0x7f) << 4) | ((packet[3] & 0x30) >> 2) | ((packet[0] & 0x30) >> 4);
    y     = ((packet[2] & 0x7f) << 4) | (packet[3] & 0x0f);
    z     = packet[5] & 0x7f;

    /*
     * If there were no contacts in the bitmap, use ST
     * points in MT reports.
     * If there were two contacts or more, report MT data.
     */
    if (private->fingers < 2) {
        x1      = x;
        y1      = y;
        fingers = z > 0 ? 1 : 0;
    } else {
        fingers = private->fingers;
        x1      = private->x1;
        x2      = private->x2;
        y1      = private->y1;
        y2      = private->y2;
    }

    if (z >= 64) {
        input_report_key(dev, BTN_TOUCH, 1);
    } else {
        input_report_key(dev, BTN_TOUCH, 0);
    }

    alps_report_semi_mt_data(dev, fingers, x1, y1, x2, y2);

    input_mt_report_finger_count(dev, fingers);

    input_report_key(dev, BTN_LEFT, left);
    input_report_key(dev, BTN_RIGHT, right);

    if (z > 0) {
        input_report_abs(dev, ABS_X, x);
        input_report_abs(dev, ABS_Y, y);
    }

    input_report_abs(dev, ABS_PRESSURE, z);

    input_sync(dev);
}

/**
 * @brief 按型号协议版本分发数据包处理
 *
 * @details V1/V2 调用 alps_process_packet_v1_v2，V3 调用
 *          alps_process_packet_v3，V4 调用 alps_process_packet_v4；
 *          未知版本不做任何处理。
 *
 * @param[in] psmouse 处于组包完成状态的 PS/2 设备
 */

static void alps_process_packet(struct psmouse *psmouse)
{
    struct alps_data *private           = psmouse->private;
    const struct alps_model_info *model = private->i;

    switch (model->proto_version) {
        case ALPS_PROTO_V1:
        case ALPS_PROTO_V2:
            alps_process_packet_v1_v2(psmouse);
            break;

        case ALPS_PROTO_V3:
            alps_process_packet_v3(psmouse);
            break;

        case ALPS_PROTO_V4:
            alps_process_packet_v4(psmouse);
            break;
        default:
            break;
    }
}

/**
 * @brief 把夹在 ALPS 包中的标准 PS/2 三字节包上报到 dev2
 *
 * @details report_buttons 为真时先按 packet[0] 的低 3 位上报左右中键；
 *          然后把 packet[1]/packet[2] 与 packet[0] 中的符号位组合成 REL_X/
 *          REL_Y（对应分量为 0 时位移报 0），最后同步 dev2。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] packet 指向三字节 PS/2 包起始处的缓冲区
 * @param[in] report_buttons 是否同时上报按键
 */

static void alps_report_bare_ps2_packet(struct psmouse *psmouse, unsigned char packet[], bool report_buttons)
{
    struct alps_data *private = psmouse->private;
    input_device_t *dev2      = private->dev2;

    if (report_buttons) {
        alps_report_buttons(psmouse, dev2, psmouse->dev, packet[0] & 1, packet[0] & 2, packet[0] & 4);
    }

    input_report_rel(dev2, REL_X, packet[1] ? packet[1] - ((packet[0] << 4) & 0x100) : 0);
    input_report_rel(dev2, REL_Y, packet[2] ? ((packet[0] << 3) & 0x100) - packet[2] : 0);

    input_sync(dev2);
}

/**
 * @brief 处理 ALPS 包中夹带的标准 PS/2 包
 *
 * @details pktcnt 小于 6 时继续收包；等于 6 时启动 20 ms 定时器（等待判断
 *          后续是否还有数据）并继续；达到 7 字节后先删除定时器。若
 *          packet[6] 最高位为 1，说明前 6 字节是完整 ALPS 包：要求
 *          packet[3..5] 最高位均为 0 且 packet[6] 是合法首字节，否则返回
 *          PSMOUSE_BAD_DATA；合法则处理该包，再把 packet[6] 移到 packet[0]、
 *          pktcnt 置 1 继续解析。最高位为 0 说明夹着 PS/2 包：以
 *          &packet[3] 上报三字节相对位移（不上报按键），再把
 *          packet[6]&0xf7 放回 packet[3]、pktcnt 置 4，避免同一位置被再次
 *          当作 interleaved 包处理。
 *
 * @param[in] psmouse 正在接收的 PS/2 设备
 *
 * @return PSMOUSE_GOOD_DATA 表示继续收包，PSMOUSE_BAD_DATA 表示数据非法
 */

static psmouse_ret_t alps_handle_interleaved_ps2(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;

    if (psmouse->pktcnt < 6) {
        return PSMOUSE_GOOD_DATA;
    }

    if (psmouse->pktcnt == 6) {
        /*
         * Start a timer to flush the packet if it ends up last
         * 6-byte packet in the stream. Timer needs to fire
         * psmouse core times out itself. 20 ms should be enough
         * to decide if we are getting more data or not.
         */
        mod_timer(&private->timer, jiffies + msecs_to_jiffies(20));
        return PSMOUSE_GOOD_DATA;
    }

    del_timer(&private->timer);

    if (psmouse->packet[6] & 0x80) {

        /*
         * Highest bit is set - that means we either had
         * complete ALPS packet and this is start of the
         * next packet or we got garbage.
         */

        if (((psmouse->packet[3] | psmouse->packet[4] | psmouse->packet[5]) & 0x80) || (!alps_is_valid_first_byte(private->i, psmouse->packet[6]))) {
            psmouse_dbg(
                psmouse, "refusing packet %x %x %x %x (suspected interleaved ps/2)\n", psmouse->packet[3], psmouse->packet[4], psmouse->packet[5],
                psmouse->packet[6]);
            return PSMOUSE_BAD_DATA;
        }

        alps_process_packet(psmouse);

        /* Continue with the next packet */
        psmouse->packet[0] = psmouse->packet[6];
        psmouse->pktcnt    = 1;
    } else {

        /*
         * High bit is 0 - that means that we indeed got a PS/2
         * packet in the middle of ALPS packet.
         *
         * There is also possibility that we got 6-byte ALPS
         * packet followed  by 3-byte packet from trackpoint. We
         * can not distinguish between these 2 scenarios but
         * because the latter is unlikely to happen in course of
         * normal operation (user would need to press all
         * buttons on the pad and start moving trackpoint
         * without touching the pad surface) we assume former.
         * Even if we are wrong the wost thing that would happen
         * the cursor would jump but we should not get protocol
         * de-synchronization.
         */

        alps_report_bare_ps2_packet(psmouse, &psmouse->packet[3], false);

        /*
         * Continue with the standard ALPS protocol handling,
         * but make sure we won't process it as an interleaved
         * packet again, which may happen if all buttons are
         * pressed. To avoid this let's reset the 4th bit which
         * is normally 1.
         */
        psmouse->packet[3] = psmouse->packet[6] & 0xf7;
        psmouse->pktcnt    = 4;
    }

    return PSMOUSE_GOOD_DATA;
}

#if 0
/**
 * @brief 定时器回调：超时后处理已收满的 ALPS 包（旧接口）
 *
 * @details 该定义位于 \#if 0 分支，参数是以整数伪装的 psmouse 指针，实际
 *          参与编译的是 struct timer_list 版本。逻辑为：暂停 serio 接收；
 *          若 pktcnt 等于 pktsize，说明一段时间内没有更多数据，校验
 *          packet[3..5] 最高位，合法则处理整包，否则仅打印拒绝日志；随后
 *          清零 pktcnt 并恢复接收。
 *
 * @param[in] data 以整数形式传入的 psmouse 指针
 */

static void alps_flush_packet(uint64_t data)
{
    struct psmouse *psmouse = (struct psmouse *)data;
#else
/**
 * @brief 定时器回调：超时后处理已收满的 ALPS 包
 *
 * @details 从 tl->private 取回 psmouse。暂停 serio 接收；若 pktcnt 等于
 *          pktsize，说明一段时间内没有更多数据，校验 packet[3..5] 最高位均为
 *          0 后调用 alps_process_packet，否则打印拒绝日志；无论是否处理都
 *          清零 pktcnt，最后恢复接收。
 *
 * @param[in] tl 定时器对象，其 private 字段指向 psmouse
 */

static void alps_flush_packet(struct timer_list *tl)
{
    struct psmouse *psmouse = (struct psmouse *)tl->private;
#endif

    serio_pause_rx(psmouse->ps2dev.serio);

    if (psmouse->pktcnt == psmouse->pktsize) {

        /*
         * We did not any more data in reasonable amount of time.
         * Validate the last 3 bytes and process as a standard
         * ALPS packet.
         */
        if ((psmouse->packet[3] | psmouse->packet[4] | psmouse->packet[5]) & 0x80) {
            psmouse_dbg(
                psmouse, "refusing packet %x %x %x (suspected interleaved ps/2)\n", psmouse->packet[3], psmouse->packet[4], psmouse->packet[5]);
        } else {
            alps_process_packet(psmouse);
        }

        psmouse->pktcnt = 0;
    }

    serio_continue_rx(psmouse->ps2dev.serio);
}

/**
 * @brief ALPS 协议逐字节接收与组包入口
 *
 * @details 若首字节满足标准 PS/2 包特征 (packet[0]&0xc8)==0x08，则在收满
 *          3 字节时按裸 PS/2 包上报并返回 PSMOUSE_FULL_PACKET，否则继续收包。
 *          对带 ALPS_PS2_INTERLEAVED 的型号，已收至少 4 字节且 packet[3]
 *          低半字节为 0xf 时交给 alps_handle_interleaved_ps2。首字节不满足
 *          型号的 mask0/byte0 时返回 PSMOUSE_BAD_DATA；第 2 字节起至 pktsize
 *          的最高位必须为 0，否则同样返回 PSMOUSE_BAD_DATA。收满 pktsize 后
 *          处理整包并返回 PSMOUSE_FULL_PACKET，否则返回 PSMOUSE_GOOD_DATA。
 *
 * @param[in] psmouse 正在接收的 PS/2 设备
 *
 * @return PSMOUSE_GOOD_DATA、PSMOUSE_FULL_PACKET 或 PSMOUSE_BAD_DATA
 */

static psmouse_ret_t alps_process_byte(struct psmouse *psmouse)
{
    struct alps_data *private           = psmouse->private;
    const struct alps_model_info *model = private->i;

    if ((psmouse->packet[0] & 0xc8) == 0x08) { /* PS/2 packet */
        if (psmouse->pktcnt == 3) {
            alps_report_bare_ps2_packet(psmouse, psmouse->packet, true);
            return PSMOUSE_FULL_PACKET;
        }

        return PSMOUSE_GOOD_DATA;
    }

    /* Check for PS/2 packet stuffed in the middle of ALPS packet. */

    if ((model->flags & ALPS_PS2_INTERLEAVED) && psmouse->pktcnt >= 4 && (psmouse->packet[3] & 0x0f) == 0x0f) {
        return alps_handle_interleaved_ps2(psmouse);
    }

    if (!alps_is_valid_first_byte(model, psmouse->packet[0])) {
        psmouse_dbg(psmouse, "refusing packet[0] = %x (mask0 = %x, byte0 = %x)\n", psmouse->packet[0], model->mask0, model->byte0);
        return PSMOUSE_BAD_DATA;
    }

    /* Bytes 2 - pktsize should have 0 in the highest bit */
    if (psmouse->pktcnt >= 2 && psmouse->pktcnt <= psmouse->pktsize && (psmouse->packet[psmouse->pktcnt - 1] & 0x80)) {
        psmouse_dbg(psmouse, "refusing packet[%i] = %x\n", psmouse->pktcnt - 1, psmouse->packet[psmouse->pktcnt - 1]);
        return PSMOUSE_BAD_DATA;
    }

    if (psmouse->pktcnt == psmouse->pktsize) {
        alps_process_packet(psmouse);
        return PSMOUSE_FULL_PACKET;
    }

    return PSMOUSE_GOOD_DATA;
}

/**
 * @brief 向命令模式发送一个半字节命令
 *
 * @details 先断言 nibble 不大于 0xf，再从 private->nibble_commands 取出
 *          命令字。若命令字的 bit8..11 非 0（ps2_command 需要接收响应），
 *          使用局部的 dummy 缓冲区；否则把命令表中对应的 data 字节作为
 *          单字节参数发送给设备。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] nibble 0..15 的半字节值
 *
 * @return 0 表示成功，-1 表示 ps2_command 失败
 */

static int alps_command_mode_send_nibble(struct psmouse *psmouse, int nibble)
{
    struct ps2dev *ps2dev     = &psmouse->ps2dev;
    struct alps_data *private = psmouse->private;
    int            command;
    unsigned char *param;
    unsigned char  dummy[4];

    BUG_ON(nibble > 0xf);

    command = private->nibble_commands[nibble].command;
    param   = (command & 0x0f00) ? dummy : (unsigned char *)&private->nibble_commands[nibble].data;

    if (ps2_command(ps2dev, param, command)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 在命令模式下设置寄存器地址
 *
 * @details 先发送 private->addr_command，再从高到低依次发送 addr 的 4 个
 *          半字节（bit15..0），每个半字节由 alps_command_mode_send_nibble
 *          完成；任一命令失败立即返回 -1。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] addr 待设置的寄存器地址
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_command_mode_set_addr(struct psmouse *psmouse, int addr)
{
    struct ps2dev *ps2dev     = &psmouse->ps2dev;
    struct alps_data *private = psmouse->private;
    int i, nibble;

    if (ps2_command(ps2dev, NULL, private->addr_command)) {
        return -1;
    }

    for (i = 12; i >= 0; i -= 4) {
        nibble = (addr >> i) & 0xf;

        if (alps_command_mode_send_nibble(psmouse, nibble)) {
            return -1;
        }
    }

    return 0;
}

/**
 * @brief 读取命令模式寄存器并校验回显地址
 *
 * @details 发送 GETINFO 取 4 字节响应；响应前两字节按高位在前拼成被读地址，
 *          必须与 addr 相同，否则返回 -1；成功时返回第三个字节。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] addr 期望读取的寄存器地址
 *
 * @return 寄存器值（0..255），-1 表示命令失败或地址不匹配
 */

static int __alps_command_mode_read_reg(struct psmouse *psmouse, int addr)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[4];

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        return -1;
    }

    /*
     * The address being read is returned in the first two bytes
     * of the result. Check that this address matches the expected
     * address.
     */
    if (addr != ((param[0] << 8) | param[1])) {
        return -1;
    }

    return param[2];
}

/**
 * @brief 先设置地址再读取命令模式寄存器
 *
 * @details 调用 alps_command_mode_set_addr 设置 addr，成功后调用
 *          __alps_command_mode_read_reg 读取并校验回显地址。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] addr 待读取的寄存器地址
 *
 * @return 寄存器值（0..255），-1 表示失败
 */

static int alps_command_mode_read_reg(struct psmouse *psmouse, int addr)
{
    if (alps_command_mode_set_addr(psmouse, addr)) {
        return -1;
    }

    return __alps_command_mode_read_reg(psmouse, addr);
}

/**
 * @brief 向当前寄存器地址写入一个字节
 *
 * @details 先发送 value 的高 4 位，再发送低 4 位，任一步失败返回 -1；
 *          调用前必须已通过 alps_command_mode_set_addr 设置好地址。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] value 待写入的字节
 *
 * @return 0 表示成功，-1 表示失败
 */

static int __alps_command_mode_write_reg(struct psmouse *psmouse, uint8_t value)
{
    if (alps_command_mode_send_nibble(psmouse, (value >> 4) & 0xf)) {
        return -1;
    }

    if (alps_command_mode_send_nibble(psmouse, value & 0xf)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 设置寄存器地址后写入一个字节
 *
 * @details 先调用 alps_command_mode_set_addr 设置 addr，再通过
 *          __alps_command_mode_write_reg 发送 value 的高、低半字节。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] addr 目标寄存器地址
 * @param[in] value 待写入的字节
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_command_mode_write_reg(struct psmouse *psmouse, int addr, uint8_t value)
{
    if (alps_command_mode_set_addr(psmouse, addr)) {
        return -1;
    }

    return __alps_command_mode_write_reg(psmouse, value);
}

/**
 * @brief 通过三次 RESET_WRAP 加 GETINFO 进入命令模式
 *
 * @details 连续发送 3 次 PSMOUSE_CMD_RESET_WRAP，再发送 GETINFO，任一命令
 *          失败即报错并返回 -1。随后要求响应前两字节分别为 0x88 和 0x07，
 *          不符时打印调试信息并返回 -1；resp 非空时把 param[2] 返回给调用者，
 *          供型号识别使用。
 *
 * @param[in] psmouse PS/2 设备
 * @param[out] resp 可为 NULL；非空时写入响应第 3 字节
 *
 * @return 0 表示成功，-1 表示失败
 *
 * @note 判定条件使用 && 而非 ||：只要 param[0]==0x88 或 param[1]==0x07 之一
 *       成立就会被接受，与"两字节都必须匹配"的意图不符。属代码现状，本批
 *       仅登记不改。
 */

static int alps_enter_command_mode(struct psmouse *psmouse, unsigned char *resp)
{
    unsigned char  param[4];
    struct ps2dev *ps2dev = &psmouse->ps2dev;

    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_RESET_WRAP) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_RESET_WRAP) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_RESET_WRAP) || ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        psmouse_err(psmouse, "failed to enter command mode\n");
        return -1;
    }

    if (param[0] != 0x88 && param[1] != 0x07) {
        psmouse_dbg(psmouse, "unknown response while entering command mode: %2.2x %2.2x %2.2x\n", param[0], param[1], param[2]);
        return -1;
    }

    if (resp) {
        *resp = param[2];
    }

    return 0;
}

/**
 * @brief 发送 SETSTREAM 退出命令模式
 *
 * @details 仅在命令模式下调用；SETSTREAM 失败时返回 -1。ALPS 设备停留在
 *          命令模式会无法正常上报数据，因此退出路径必须调用本函数。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static inline int alps_exit_command_mode(struct psmouse *psmouse)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;

    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSTREAM)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 通过 E6/E7 报告识别 ALPS 触摸板型号
 *
 * @details 先做 E6 报告：SETRES 参数 0，随后三次 SETSCALE11，再 GETINFO。
 *          要求 param[0] 除低 3 位外为 0、param[1] 为 0、param[2] 为 10 或
 *          100，否则返回 NULL。再做 E7 报告：SETRES 参数 0，随后三次
 *          SETSCALE21，再 GETINFO。version 非空时按
 *          (param[0]<<8)|(param[1]<<4)|速率表下标 组合版本号。用 E7 的三字节
 *          响应与 alps_model_data 的 signature 匹配型号；若匹配到的型号协议
 *          高于 V2，还需进入命令模式，用 command_mode_resp 再次匹配，随后
 *          退出命令模式；最终无法匹配时返回 NULL。
 *
 * @param[in] psmouse PS/2 设备
 * @param[out] version 可为 NULL；非空时写入识别出的版本号
 *
 * @return 匹配到的型号描述，未识别或命令失败时返回 NULL
 */

static const struct alps_model_info *alps_get_model(struct psmouse *psmouse, int *version)
{
    struct ps2dev                *ps2dev  = &psmouse->ps2dev;
    static const unsigned char    rates[] = {0, 10, 20, 40, 60, 80, 100, 200};
    unsigned char                 param[4];
    const struct alps_model_info *model = NULL;
    int                           i;

    /*
     * First try "E6 report".
     * ALPS should return 0,0,10 or 0,0,100 if no buttons are pressed.
     * The bits 0-2 of the first byte will be 1s if some buttons are
     * pressed.
     */
    param[0] = 0;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11)) {
        return NULL;
    }

    param[0] = param[1] = param[2] = 0xff;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        return NULL;
    }

    psmouse_dbg(psmouse, "E6 report: %2.2x %2.2x %2.2x", param[0], param[1], param[2]);

    if ((param[0] & 0xf8) != 0 || param[1] != 0 || (param[2] != 10 && param[2] != 100)) {
        return NULL;
    }

    /*
     * Now try "E7 report". Allowed responses are in
     * alps_model_data[].signature
     */
    param[0] = 0;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21)) {
        return NULL;
    }

    param[0] = param[1] = param[2] = 0xff;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        return NULL;
    }

    psmouse_dbg(psmouse, "E7 report: %2.2x %2.2x %2.2x", param[0], param[1], param[2]);

    if (version) {
        for (i = 0; i < ARRAY_SIZE(rates) && param[2] != rates[i]; i++)
            /* empty */;

        *version = (param[0] << 8) | (param[1] << 4) | i;
    }

    for (i = 0; i < ARRAY_SIZE(alps_model_data); i++) {
        if (!memcmp(param, alps_model_data[i].signature, sizeof(alps_model_data[i].signature))) {
            model = alps_model_data + i;
            break;
        }
    }

    if (model && model->proto_version > ALPS_PROTO_V2) {
        /*
         * Need to check command mode response to identify
         * model
         */
        model = NULL;

        if (alps_enter_command_mode(psmouse, param)) {
            psmouse_warn(psmouse, "touchpad failed to enter command mode\n");
        } else {
            for (i = 0; i < ARRAY_SIZE(alps_model_data); i++) {
                if (alps_model_data[i].proto_version > ALPS_PROTO_V2 && alps_model_data[i].command_mode_resp == param[0]) {
                    model = alps_model_data + i;
                    break;
                }
            }

            alps_exit_command_mode(psmouse);

            if (!model) {
                psmouse_dbg(psmouse, "Unknown command mode response %2.2x\n", param[0]);
            }
        }
    }

    return model;
}

/**
 * @brief 切换 V2 双点设备的 passthrough（指点杆直通）模式
 *
 * @details enable 为真时连续发送 3 次 SETSCALE21，否则发送 3 次 SETSCALE11，
 *          最后发送 DISABLE；随后用 ps2_drain 丢弃最多 3 字节、超时 100 ms
 *          的残留数据。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] enable true 开启 passthrough，false 关闭
 *
 * @return 0 表示成功，-1 表示命令失败
 */
static int alps_passthrough_mode_v2(struct psmouse *psmouse, bool enable)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    int            cmd    = enable ? PSMOUSE_CMD_SETSCALE21 : PSMOUSE_CMD_SETSCALE11;

    if (ps2_command(ps2dev, NULL, cmd) || ps2_command(ps2dev, NULL, cmd) || ps2_command(ps2dev, NULL, cmd) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE)) {
        return -1;
    }

    /* we may get 3 more bytes, just ignore them */
    ps2_drain(ps2dev, 3, 100);

    return 0;
}

/**
 * @brief 用 ALPS 魔术序列把 V1/V2 设备切到绝对模式
 *
 * @details 连续发送 4 次 DISABLE 后再发送 1 次 ENABLE 完成魔术敲击，最后
 *          发送 SETPOLL 进入轮询模式，避免运动数据干扰后续命令。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示命令失败
 */

static int alps_absolute_mode_v1_v2(struct psmouse *psmouse)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;

    /* Try ALPS magic knock - 4 disable before enable */
    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_ENABLE)) {
        return -1;
    }

    /*
     * Switch mouse to poll (remote) mode so motion data will not
     * get in our way
     */
    return ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_SETPOLL);
}

/**
 * @brief 读取 V1/V2 设备状态
 *
 * @details 连续发送 3 次 DISABLE 后发送 GETINFO，响应写入 param（使用前 3
 *          字节），并打印调试日志。
 *
 * @param[in] psmouse PS/2 设备
 * @param[out] param 接收状态字节的缓冲区，至少 4 字节
 *
 * @return 0 表示成功，-1 表示命令失败
 */

static int alps_get_status(struct psmouse *psmouse, unsigned char *param)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;

    /* Get status: 0xF5 0xF5 0xF5 0xE9 */
    if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
        return -1;
    }

    psmouse_dbg(psmouse, "Status: %2.2x %2.2x %2.2x", param[0], param[1], param[2]);

    return 0;
}

/**
 * @brief 打开或关闭 V1/V2 触摸板的硬件轻击
 *
 * @details 先发送 GETINFO 作为同步点，再连续发送 2 次 DISABLE；enable 非 0
 *          时发送 SETRATE 参数 0x0a，否则发送 SETRES 参数 0x00。最后调用
 *          alps_get_status 读取状态确认。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] enable 非 0 开启轻击，0 关闭
 *
 * @return 0 表示成功，-1 表示命令失败
 */
static int alps_tap_mode(struct psmouse *psmouse, int enable)
{
    struct ps2dev *ps2dev  = &psmouse->ps2dev;
    int            cmd     = enable ? PSMOUSE_CMD_SETRATE : PSMOUSE_CMD_SETRES;
    unsigned char  tap_arg = enable ? 0x0A : 0x00;
    unsigned char  param[4];

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) ||
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_DISABLE) || ps2_command(ps2dev, &tap_arg, cmd)) {
        return -1;
    }

    if (alps_get_status(psmouse, param)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 在 resync 时主动轮询触摸板当前数据包
 *
 * @details 若型号带 ALPS_PASS，先开启 passthrough；按 pktsize 发送 POLL
 *          命令把结果读入 buf，再关闭 passthrough。轮询失败或首字节不满足
 *          型号的 mask0/byte0 时返回 -1。若 psmouse->badbyte 呈标准 PS/2
 *          包特征，说明后面还有指点杆数据，再轮询 3 字节并忽略内容。成功后
 *          把 buf 复制到 psmouse->packet。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示轮询失败或数据不合法
 */
static int alps_poll(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    unsigned char buf[sizeof(psmouse->packet)];
    bool          poll_failed;

    if (private->i->flags & ALPS_PASS) {
        alps_passthrough_mode_v2(psmouse, true);
    }

    poll_failed = ps2_command(&psmouse->ps2dev, buf, PSMOUSE_CMD_POLL | (psmouse->pktsize << 8)) < 0;

    if (private->i->flags & ALPS_PASS) {
        alps_passthrough_mode_v2(psmouse, false);
    }

    if (poll_failed || (buf[0] & private->i->mask0) != private->i->byte0) {
        return -1;
    }

    if ((psmouse->badbyte & 0xc8) == 0x08) {
        /*
         * Poll the track stick ...
         */
        if (ps2_command(&psmouse->ps2dev, buf, PSMOUSE_CMD_POLL | (3 << 8))) {
            return -1;
        }
    }

    memcpy(psmouse->packet, buf, sizeof(buf));
    return 0;
}

/**
 * @brief 初始化 V1/V2 协议触摸板
 *
 * @details 若型号带 ALPS_PASS，先开启 passthrough；随后打开硬件轻击，执行
 *          魔术序列进入绝对模式，再关闭 passthrough，最后发送 SETSTREAM。
 *          ALPS 必须处于流模式才会持续上报数据。任一步失败返回 -1。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_hw_init_v1_v2(struct psmouse *psmouse)
{
    struct alps_data *private           = psmouse->private;
    const struct alps_model_info *model = private->i;

    if ((model->flags & ALPS_PASS) && alps_passthrough_mode_v2(psmouse, true)) {
        return -1;
    }

    if (alps_tap_mode(psmouse, true)) {
        psmouse_warn(psmouse, "Failed to enable hardware tapping\n");
        return -1;
    }

    if (alps_absolute_mode_v1_v2(psmouse)) {
        psmouse_err(psmouse, "Failed to enable absolute mode\n");
        return -1;
    }

    if ((model->flags & ALPS_PASS) && alps_passthrough_mode_v2(psmouse, false)) {
        return -1;
    }

    /* ALPS needs stream mode, otherwise it won't report any data */
    if (ps2_command(&psmouse->ps2dev, NULL, PSMOUSE_CMD_SETSTREAM)) {
        psmouse_err(psmouse, "Failed to enable stream mode\n");
        return -1;
    }

    return 0;
}

/**
 * @brief 通过寄存器 0x0008 的 bit0 切换 V3 passthrough
 *
 * @details 必须在命令模式下调用。读取寄存器 0x0008，enable 为真时置 bit0，
 *          否则清 bit0，然后用 __alps_command_mode_write_reg 写回（无需再次
 *          设置地址）。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] enable true 开启 passthrough，false 关闭
 *
 * @return 0 表示成功，-1 表示读或写失败
 */
static int alps_passthrough_mode_v3(struct psmouse *psmouse, bool enable)
{
    int reg_val;

    reg_val = alps_command_mode_read_reg(psmouse, 0x0008);

    if (reg_val == -1) {
        return -1;
    }

    if (enable) {
        reg_val |= 0x01;
    } else {
        reg_val &= ~0x01;
    }

    if (__alps_command_mode_write_reg(psmouse, reg_val)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 置位寄存器 0x0004 的 bit1/bit2 使 V3 进入绝对模式
 *
 * @details 必须在命令模式下调用；读取 0x0004，或上 0x06 后写回。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示读或写失败
 */
static int alps_absolute_mode_v3(struct psmouse *psmouse)
{
    int reg_val;

    reg_val = alps_command_mode_read_reg(psmouse, 0x0004);

    if (reg_val == -1) {
        return -1;
    }

    reg_val |= 0x06;

    if (__alps_command_mode_write_reg(psmouse, reg_val)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 初始化 V3 协议触摸板（含指点杆探测）
 *
 * @details 选用 V3 半字节命令表与 RESET_WRAP 地址命令，先进入命令模式。
 *          读取寄存器 0x0008，若 bit7 置位则判定存在指点杆：开启 passthrough，
 *          退出命令模式后做指点杆 E7 报告；报告成功时再发送一段"魔术 E6"
 *          序列（三次 SETSCALE11 加半字节 0x9、0x4），随后重新进入命令模式
 *          并关闭 passthrough。接着进入绝对模式，置位 0x0006/0x0007 的 bit0，
 *          并依次写 0x0144=0x04、0x0159=0x03、0x0163=0x03、0x0162=0x04，
 *          最后写 0x0008=0x82 以固定指点杆包格式。退出命令模式后以
 *          SETRATE 0x64 加 ENABLE 开启数据上报。失败路径 error_passthrough
 *          会尝试重新进入命令模式并关闭 passthrough，error 统一退出命令模式，
 *          避免设备停留在命令模式而不可用。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_hw_init_v3(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    struct ps2dev *ps2dev     = &psmouse->ps2dev;
    int            reg_val;
    unsigned char  param[4];

    private->nibble_commands = alps_v3_nibble_commands;
    private->addr_command    = PSMOUSE_CMD_RESET_WRAP;

    if (alps_enter_command_mode(psmouse, NULL)) {
        goto error;
    }

    /* Check for trackstick */
    reg_val = alps_command_mode_read_reg(psmouse, 0x0008);

    if (reg_val == -1) {
        goto error;
    }

    if (reg_val & 0x80) {
        if (alps_passthrough_mode_v3(psmouse, true)) {
            goto error;
        }

        if (alps_exit_command_mode(psmouse)) {
            goto error;
        }

        /*
         * E7 report for the trackstick
         *
         * There have been reports of failures to seem to trace back
         * to the above trackstick check failing. When these occur
         * this E7 report fails, so when that happens we continue
         * with the assumption that there isn't a trackstick after
         * all.
         */
        param[0] = 0x64;

        if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21) ||
            ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE21) || ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO)) {
            psmouse_warn(psmouse, "trackstick E7 report failed\n");
        } else {
            psmouse_dbg(psmouse, "trackstick E7 report: %2.2x %2.2x %2.2x\n", param[0], param[1], param[2]);

            /*
             * Not sure what this does, but it is absolutely
             * essential. Without it, the touchpad does not
             * work at all and the trackstick just emits normal
             * PS/2 packets.
             */
            if (ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) ||
                ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11) || alps_command_mode_send_nibble(psmouse, 0x9) ||
                alps_command_mode_send_nibble(psmouse, 0x4)) {
                psmouse_err(psmouse, "Error sending magic E6 sequence\n");
                goto error_passthrough;
            }
        }

        if (alps_enter_command_mode(psmouse, NULL)) {
            goto error_passthrough;
        }

        if (alps_passthrough_mode_v3(psmouse, false)) {
            goto error;
        }
    }

    if (alps_absolute_mode_v3(psmouse)) {
        psmouse_err(psmouse, "Failed to enter absolute mode\n");
        goto error;
    }

    reg_val = alps_command_mode_read_reg(psmouse, 0x0006);

    if (reg_val == -1) {
        goto error;
    }

    if (__alps_command_mode_write_reg(psmouse, reg_val | 0x01)) {
        goto error;
    }

    reg_val = alps_command_mode_read_reg(psmouse, 0x0007);

    if (reg_val == -1) {
        goto error;
    }

    if (__alps_command_mode_write_reg(psmouse, reg_val | 0x01)) {
        goto error;
    }

    if (alps_command_mode_read_reg(psmouse, 0x0144) == -1) {
        goto error;
    }

    if (__alps_command_mode_write_reg(psmouse, 0x04)) {
        goto error;
    }

    if (alps_command_mode_read_reg(psmouse, 0x0159) == -1) {
        goto error;
    }

    if (__alps_command_mode_write_reg(psmouse, 0x03)) {
        goto error;
    }

    if (alps_command_mode_read_reg(psmouse, 0x0163) == -1) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0163, 0x03)) {
        goto error;
    }

    if (alps_command_mode_read_reg(psmouse, 0x0162) == -1) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0162, 0x04)) {
        goto error;
    }

    /*
     * This ensures the trackstick packets are in the format
     * supported by this driver. If bit 1 isn't set the packet
     * format is different.
     */
    if (alps_command_mode_write_reg(psmouse, 0x0008, 0x82)) {
        goto error;
    }

    alps_exit_command_mode(psmouse);

    /* Set rate and enable data reporting */
    param[0] = 0x64;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_ENABLE)) {
        psmouse_err(psmouse, "Failed to enable data reporting\n");
        return -1;
    }

    return 0;

error_passthrough:

    /* Something failed while in passthrough mode, so try to get out */
    if (!alps_enter_command_mode(psmouse, NULL)) {
        alps_passthrough_mode_v3(psmouse, false);
    }

error:
    /*
     * Leaving the touchpad in command mode will essentially render
     * it unusable until the machine reboots, so exit it here just
     * to be safe
     */
    alps_exit_command_mode(psmouse);
    return -1;
}

/**
 * @brief 置位寄存器 0x0004 的 bit1 使 V4 进入绝对模式
 *
 * @details 必须在命令模式下调用；读取 0x0004，或上 0x02 后写回。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示读或写失败
 */
static int alps_absolute_mode_v4(struct psmouse *psmouse)
{
    int reg_val;

    reg_val = alps_command_mode_read_reg(psmouse, 0x0004);

    if (reg_val == -1) {
        return -1;
    }

    reg_val |= 0x02;

    if (__alps_command_mode_write_reg(psmouse, reg_val)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 初始化 V4 协议触摸板
 *
 * @details 选用 V4 半字节命令表与 DISABLE 地址命令，进入命令模式并切到
 *          绝对模式；随后依次写 0x0007=0x8c、0x0149=0x03、0x0160=0x03、
 *          0x017f=0x15、0x0151=0x01、0x0168=0x03、0x014a=0x03、0x0161=0x03，
 *          再退出命令模式。之后依次发送 SETRATE 0xc8、0x64、0x50，再发
 *          GETID，使输出从 9 字节压缩为 8 字节格式；最后 SETRATE 0x64 加
 *          ENABLE 开启数据上报。失败时退出命令模式，避免设备停留在命令模式。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_hw_init_v4(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;
    struct ps2dev *ps2dev     = &psmouse->ps2dev;
    unsigned char  param[4];

    private->nibble_commands = alps_v4_nibble_commands;
    private->addr_command    = PSMOUSE_CMD_DISABLE;

    if (alps_enter_command_mode(psmouse, NULL)) {
        goto error;
    }

    if (alps_absolute_mode_v4(psmouse)) {
        psmouse_err(psmouse, "Failed to enter absolute mode\n");
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0007, 0x8c)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0149, 0x03)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0160, 0x03)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x017f, 0x15)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0151, 0x01)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0168, 0x03)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x014a, 0x03)) {
        goto error;
    }

    if (alps_command_mode_write_reg(psmouse, 0x0161, 0x03)) {
        goto error;
    }

    alps_exit_command_mode(psmouse);

    /*
     * This sequence changes the output from a 9-byte to an
     * 8-byte format. All the same data seems to be present,
     * just in a more compact format.
     */
    param[0] = 0xc8;
    param[1] = 0x64;
    param[2] = 0x50;

    if (ps2_command(ps2dev, &param[0], PSMOUSE_CMD_SETRATE) || ps2_command(ps2dev, &param[1], PSMOUSE_CMD_SETRATE) ||
        ps2_command(ps2dev, &param[2], PSMOUSE_CMD_SETRATE) || ps2_command(ps2dev, param, PSMOUSE_CMD_GETID)) {
        return -1;
    }

    /* Set rate and enable data reporting */
    param[0] = 0x64;

    if (ps2_command(ps2dev, param, PSMOUSE_CMD_SETRATE) || ps2_command(ps2dev, NULL, PSMOUSE_CMD_ENABLE)) {
        psmouse_err(psmouse, "Failed to enable data reporting\n");
        return -1;
    }

    return 0;

error:
    /*
     * Leaving the touchpad in command mode will essentially render
     * it unusable until the machine reboots, so exit it here just
     * to be safe
     */
    alps_exit_command_mode(psmouse);
    return -1;
}

/**
 * @brief 按协议版本调用对应的硬件初始化函数
 *
 * @details V1/V2 调用 alps_hw_init_v1_v2，V3 调用 alps_hw_init_v3，V4 调用
 *          alps_hw_init_v4；未知版本保持 ret 为 -1。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_hw_init(struct psmouse *psmouse)
{
    struct alps_data *private           = psmouse->private;
    const struct alps_model_info *model = private->i;
    int                           ret   = -1;

    switch (model->proto_version) {
        case ALPS_PROTO_V1:
        case ALPS_PROTO_V2:
            ret = alps_hw_init_v1_v2(psmouse);
            break;

        case ALPS_PROTO_V3:
            ret = alps_hw_init_v3(psmouse);
            break;

        case ALPS_PROTO_V4:
            ret = alps_hw_init_v4(psmouse);
            break;
        default:
            break;
    }

    return ret;
}

/**
 * @brief 设备重新连接后的恢复流程
 *
 * @details 先复位 PS/2 设备，再重新识别型号；识别失败返回 -1，否则重新执行
 *          alps_hw_init 恢复硬件工作模式。
 *
 * @param[in] psmouse PS/2 设备
 *
 * @return 0 表示成功，-1 表示失败
 */

static int alps_reconnect(struct psmouse *psmouse)
{
    const struct alps_model_info *model;

    psmouse_reset(psmouse);

    model = alps_get_model(psmouse, NULL);

    if (!model) {
        return -1;
    }

    return alps_hw_init(psmouse);
}

/**
 * @brief 注销 ALPS 设备并释放驱动资源
 *
 * @details 复位触摸板，同步删除刷新定时器（确保 alps_flush_packet 不再
 *          运行），注销 second device（private->dev2），最后释放 private。
 *
 * @param[in] psmouse PS/2 设备
 */

static void alps_disconnect(struct psmouse *psmouse)
{
    struct alps_data *private = psmouse->private;

    psmouse_reset(psmouse);
    del_timer_sync(&private->timer);
    input_unregister_device(private->dev2);
    kfree(private);
}

/**
 * @brief 探测成功后初始化 ALPS 触摸板并注册输入设备
 *
 * @details 分配 private 与第二个 input_device（用于指点杆、双点或裸 PS/2
 *          鼠标），初始化 20 ms 刷新定时器并把 private 挂到 psmouse。复位后
 *          识别型号并执行硬件初始化，然后撤销 psmouse 核心为相对设备设置的
 *          EV_REL/REL_X/REL_Y。按协议配置第一设备能力：V1/V2 使用绝对坐标
 *          0..1023 与 0..767；V3/V4 标记 INPUT_PROPERTIES_SEMI_MT、初始化
 *          2 个 MT 槽、设置 0..2000/0..1400 的 MT 与 ABS 坐标范围，并支持
 *          双击、三击、四击按键；所有型号都支持 0..127 的压力。再按型号
 *          flags 启用滚轮、前进/后退键或四个方向键，否则启用中键。第二设备
 *          名称在带 ALPS_DUALPOINT 时为 "DualPoint Stick"，否则为
 *          "PS/2 Mouse"，id 为 BUS_I8042/0x0002/PSMOUSE_ALPS，注册成功后
 *          设置协议处理、轮询、断开/重连回调与 pktsize（V4 为 8，其余为 6），
 *          并禁用 resync（ALPS 难以重新同步）。
 *
 * @param[in] psmouse PS/2 设备，其 dev 字段为触摸板输入设备
 *
 * @return 0 表示成功，-1 表示失败（失败时复位设备并释放已分配资源）
 *
 * @note 第二设备初始化处把 serio 的 vmm_device 整体赋值给 dev2->dev（Linux
 *       原意是设置 dev.parent），会复制设备状态与链表节点。属代码现状，
 *       本批仅登记不改。
 */

int alps_init(struct psmouse *psmouse)
{
    struct alps_data *private;
    const struct alps_model_info *model;
    input_device_t               *dev1 = psmouse->dev, *dev2;
    int                           version;

    private = kzalloc(sizeof(struct alps_data), GFP_KERNEL);
    dev2    = input_allocate_device();

    if (!private || !dev2) {
        goto init_fail;
    }

    private->dev2 = dev2;
    setup_timer(&private->timer, alps_flush_packet, (uint64_t)psmouse);

    psmouse->private = private;

    psmouse_reset(psmouse);

    model = alps_get_model(psmouse, &version);

    if (!model) {
        goto init_fail;
    }

    private->i = model;

    if (alps_hw_init(psmouse)) {
        goto init_fail;
    }

    /*
     * Undo part of setup done for us by psmouse core since touchpad
     * is not a relative device.
     */
    __clear_bit(EV_REL, dev1->evbit);
    __clear_bit(REL_X, dev1->relbit);
    __clear_bit(REL_Y, dev1->relbit);

    /*
     * Now set up our capabilities.
     */
    dev1->evbit[BIT_WORD(EV_KEY)] |= BIT_MASK(EV_KEY);
    dev1->keybit[BIT_WORD(BTN_TOUCH)] |= BIT_MASK(BTN_TOUCH);
    dev1->keybit[BIT_WORD(BTN_TOOL_FINGER)] |= BIT_MASK(BTN_TOOL_FINGER);
    dev1->keybit[BIT_WORD(BTN_LEFT)] |= BIT_MASK(BTN_LEFT) | BIT_MASK(BTN_RIGHT);

    dev1->evbit[BIT_WORD(EV_ABS)] |= BIT_MASK(EV_ABS);

    switch (model->proto_version) {
        case ALPS_PROTO_V1:
        case ALPS_PROTO_V2:
            input_set_abs_params(dev1, ABS_X, 0, 1023, 0, 0);
            input_set_abs_params(dev1, ABS_Y, 0, 767, 0, 0);
            break;

        case ALPS_PROTO_V3:
        case ALPS_PROTO_V4:
            set_bit(INPUT_PROPERTIES_SEMI_MT, dev1->propbit);
            input_mt_init_slots(dev1, 2, 0);
            input_set_abs_params(dev1, ABS_MT_POSITION_X, 0, ALPS_V3_X_MAX, 0, 0);
            input_set_abs_params(dev1, ABS_MT_POSITION_Y, 0, ALPS_V3_Y_MAX, 0, 0);

            set_bit(BTN_TOOL_DOUBLETAP, dev1->keybit);
            set_bit(BTN_TOOL_TRIPLETAP, dev1->keybit);
            set_bit(BTN_TOOL_QUADTAP, dev1->keybit);

            input_set_abs_params(dev1, ABS_X, 0, ALPS_V3_X_MAX, 0, 0);
            input_set_abs_params(dev1, ABS_Y, 0, ALPS_V3_Y_MAX, 0, 0);
            break;
        default:
            break;
    }

    input_set_abs_params(dev1, ABS_PRESSURE, 0, 127, 0, 0);

    if (model->flags & ALPS_WHEEL) {
        dev1->evbit[BIT_WORD(EV_REL)] |= BIT_MASK(EV_REL);
        dev1->relbit[BIT_WORD(REL_WHEEL)] |= BIT_MASK(REL_WHEEL);
    }

    if (model->flags & (ALPS_FW_BK_1 | ALPS_FW_BK_2)) {
        dev1->keybit[BIT_WORD(BTN_FORWARD)] |= BIT_MASK(BTN_FORWARD);
        dev1->keybit[BIT_WORD(BTN_BACK)] |= BIT_MASK(BTN_BACK);
    }

    if (model->flags & ALPS_FOUR_BUTTONS) {
        dev1->keybit[BIT_WORD(BTN_0)] |= BIT_MASK(BTN_0);
        dev1->keybit[BIT_WORD(BTN_1)] |= BIT_MASK(BTN_1);
        dev1->keybit[BIT_WORD(BTN_2)] |= BIT_MASK(BTN_2);
        dev1->keybit[BIT_WORD(BTN_3)] |= BIT_MASK(BTN_3);
    } else {
        dev1->keybit[BIT_WORD(BTN_MIDDLE)] |= BIT_MASK(BTN_MIDDLE);
    }

    snprintf(private->phys, sizeof(private->phys), "%s/input1", psmouse->ps2dev.serio->phys);
    dev2->phys       = private->phys;
    dev2->name       = (model->flags & ALPS_DUALPOINT) ? "DualPoint Stick" : "PS/2 Mouse";
    dev2->id.bustype = BUS_I8042;
    dev2->id.vendor  = 0x0002;
    dev2->id.product = PSMOUSE_ALPS;
    dev2->id.version = 0x0000;
#if 0
    dev2->dev.parent = &psmouse->ps2dev.serio->dev;
#else
    dev2->dev = psmouse->ps2dev.serio->dev;
#endif

    dev2->evbit[0]                   = BIT_MASK(EV_KEY) | BIT_MASK(EV_REL);
    dev2->relbit[BIT_WORD(REL_X)]    = BIT_MASK(REL_X) | BIT_MASK(REL_Y);
    dev2->keybit[BIT_WORD(BTN_LEFT)] = BIT_MASK(BTN_LEFT) | BIT_MASK(BTN_MIDDLE) | BIT_MASK(BTN_RIGHT);

    if (input_register_device(private->dev2)) {
        goto init_fail;
    }

    psmouse->protocol_handler = alps_process_byte;
    psmouse->poll             = alps_poll;
    psmouse->disconnect       = alps_disconnect;
    psmouse->reconnect        = alps_reconnect;
    psmouse->pktsize          = model->proto_version == ALPS_PROTO_V4 ? 8 : 6;

    /* We are having trouble resyncing ALPS touchpads so disable it for now */
    psmouse->resync_time      = 0;

    return 0;

init_fail:
    psmouse_reset(psmouse);
    input_free_device(dev2);
    kfree(private);
    psmouse->private = NULL;
    return -1;
}

/**
 * @brief 探测 ALPS 设备并按需填充 psmouse 属性
 *
 * @details 调用 alps_get_model 识别型号，失败返回 -1。set_properties 为真时
 *          设置 vendor 为 "ALPS"，根据 ALPS_DUALPOINT 选择名称
 *          "DualPoint TouchPad" 或 "GlidePoint"，并把识别出的版本号写入
 *          psmouse->model。
 *
 * @param[in] psmouse PS/2 设备
 * @param[in] set_properties 是否写入 vendor/name/model
 *
 * @return 0 表示识别成功，-1 表示未识别到 ALPS 设备
 */

int alps_detect(struct psmouse *psmouse, bool set_properties)
{
    int                           version;
    const struct alps_model_info *model;

    model = alps_get_model(psmouse, &version);

    if (!model) {
        return -1;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (set_properties) {
        psmouse->vendor = "ALPS";
        psmouse->name   = model->flags & ALPS_DUALPOINT ? "DualPoint TouchPad" : "GlidePoint";
        psmouse->model  = version;
    }

    return 0;
}
