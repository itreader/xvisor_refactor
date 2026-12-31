/**
 * @file drivers/input/mouse/logips2pp.c
 * @brief 中文简要说明
 */
/*
 * Logitech PS/2++ mouse driver
 *
 * Copyright (c) 1999-2003 Vojtech Pavlik <vojtech@suse.cz>
 * Copyright (c) 2003 Eric Wong <eric@yhbt.net>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

#include "logips2pp.h"
#include <linux/input.h>
#include <linux/libps2.h>
#include <linux/serio.h>
#include "psmouse.h"

/* Logitech mouse types */
#define PS2PP_KIND_WHEEL    1
#define PS2PP_KIND_MX       2
#define PS2PP_KIND_TP3      3
#define PS2PP_KIND_TRACKMAN 4

/* Logitech mouse features */
#define PS2PP_WHEEL         0x01
#define PS2PP_HWHEEL        0x02
#define PS2PP_SIDE_BTN      0x04
#define PS2PP_EXTRA_BTN     0x08
#define PS2PP_TASK_BTN      0x10
#define PS2PP_NAV_BTN       0x20

struct ps2pp_info {
    uint8_t  model;
    uint8_t  kind;
    uint16_t features;
};

/**
 * @brief 处理一个 Logitech PS/2++ 数据包并上报输入事件
 *
 * @details 在 psmouse 中断上下文逐字节累积数据：不足 3 字节时返回
 *          @c PSMOUSE_GOOD_DATA 继续等待。凑满 3 字节后按 packet[0] 的 0x48
 *          位与 packet[1] 的 0x02 位区分两类包：
 *          - 扩展包：由 (packet[1] >> 4) | (packet[0] & 0x30) 选择子类型。
 *            0x0d 上报水平/垂直滚轮与 BTN_SIDE、BTN_EXTRA；0x0e 上报
 *            BTN_SIDE、BTN_EXTRA、BTN_BACK、BTN_FORWARD、BTN_TASK；0x0f 为
 *            TouchPad 扩展，上报滚轮后把 packet[2] | 0x08 写回 packet[0]，
 *            使紧随其后的按键上报改用第 3 字节；其他子类型仅打印调试信息。
 *          - 普通包：按标准 PS/2 格式用第 1、2 字节与符号位扩展出 REL_X、
 *            REL_Y 位移。
 *          两条路径最后都用 packet[0] 的低位上报左/中/右键并调用 input_sync。
 *
 * @param[in] psmouse psmouse 设备，packet 与 pktcnt 由上层维护
 *
 * @return 未凑满 3 字节时返回 @c PSMOUSE_GOOD_DATA，凑满后返回
 *         @c PSMOUSE_FULL_PACKET
 */

static psmouse_ret_t ps2pp_process_byte(struct psmouse *psmouse)
{
    input_device_t *dev    = psmouse->dev;
    unsigned char  *packet = psmouse->packet;

    if (psmouse->pktcnt < 3) {
        return PSMOUSE_GOOD_DATA;
    }

    /*
     * Full packet accumulated, process it
     */

    if ((packet[0] & 0x48) == 0x48 && (packet[1] & 0x02) == 0x02) {

        /* Logitech extended packet */
        switch ((packet[1] >> 4) | (packet[0] & 0x30)) {

            case 0x0d: /* Mouse extra info */

                input_report_rel(dev, packet[2] & 0x80 ? REL_HWHEEL : REL_WHEEL, (int)(packet[2] & 8) - (int)(packet[2] & 7));
                input_report_key(dev, BTN_SIDE, (packet[2] >> 4) & 1);
                input_report_key(dev, BTN_EXTRA, (packet[2] >> 5) & 1);

                break;

            case 0x0e: /* buttons 4, 5, 6, 7, 8, 9, 10 info */

                input_report_key(dev, BTN_SIDE, (packet[2]) & 1);
                input_report_key(dev, BTN_EXTRA, (packet[2] >> 1) & 1);
                input_report_key(dev, BTN_BACK, (packet[2] >> 3) & 1);
                input_report_key(dev, BTN_FORWARD, (packet[2] >> 4) & 1);
                input_report_key(dev, BTN_TASK, (packet[2] >> 2) & 1);

                break;

            case 0x0f: /* TouchPad extra info */

                input_report_rel(dev, packet[2] & 0x08 ? REL_HWHEEL : REL_WHEEL, (int)((packet[2] >> 4) & 8) - (int)((packet[2] >> 4) & 7));
                packet[0] = packet[2] | 0x08;
                break;

            default:
                psmouse_dbg(psmouse, "Received PS2++ packet #%x, but don't know how to handle.\n", (packet[1] >> 4) | (packet[0] & 0x30));
                break;
        }
    } else {
        /* Standard PS/2 motion data */
        input_report_rel(dev, REL_X, packet[1] ? (int)packet[1] - (int)((packet[0] << 4) & 0x100) : 0);
        input_report_rel(dev, REL_Y, packet[2] ? (int)((packet[0] << 3) & 0x100) - (int)packet[2] : 0);
    }

    input_report_key(dev, BTN_LEFT, packet[0] & 1);
    input_report_key(dev, BTN_MIDDLE, (packet[0] >> 2) & 1);
    input_report_key(dev, BTN_RIGHT, (packet[0] >> 1) & 1);

    input_sync(dev);

    return PSMOUSE_FULL_PACKET;
}

/**
 * @brief 向 Logitech 鼠标发送一条 PS2++ 扩展命令并取回 3 字节响应
 *
 * @details 先用 psmouse_sliced_command 把命令字节拆成 2 bit 片段经 SETRES
 *          下发（笔记本上部分鼠标只认这种方式），再用
 *          @c PSMOUSE_CMD_POLL | 0x0300 轮询读取 3 个响应字节写入 param。
 *          两个步骤任一失败即返回 -1。
 *
 * @param[in] psmouse psmouse 设备
 * @param[out] param 缓冲区，接收轮询返回的响应字节
 * @param[in] command 待下发的 PS2++ 命令字节
 *
 * @return 0 表示命令与响应均成功，-1 表示任一步骤失败
 */

static int ps2pp_cmd(struct psmouse *psmouse, unsigned char *param, unsigned char command)
{
    if (psmouse_sliced_command(psmouse, command)) {
        return -1;
    }

    if (ps2_command(&psmouse->ps2dev, param, PSMOUSE_CMD_POLL | 0x0300)) {
        return -1;
    }

    return 0;
}

/**
 * @brief 开启或关闭 Logitech 鼠标的 SmartScroll（滚轮按键吸附）功能
 *
 * @details 通过 ps2pp_cmd 发送 0x32 进入设置序列，随后连续 3 次以 param[0]=0
 *          调用 SETRES 作为前缀，最后一次把 param[0] 置为 smartscroll 值发出，
 *          从而写入该开关。各次 ps2_command 的返回值均未检查。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] smartscroll true 表示启用，false 表示禁用
 */

static void ps2pp_set_smartscroll(struct psmouse *psmouse, bool smartscroll)
{
    struct ps2dev *ps2dev = &psmouse->ps2dev;
    unsigned char  param[4];

    ps2pp_cmd(psmouse, param, 0x32);

    param[0] = 0;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);

    param[0] = smartscroll;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
}

#if 0
/**
 * @brief 读取 smartscroll 属性的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 把 psmouse->smartscroll 以十进制文本加换行写入 buf。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */

static ssize_t ps2pp_attr_show_smartscroll(struct psmouse *psmouse,
        void *data, char *buf)
{
    return sprintf(buf, "%d\n", psmouse->smartscroll);
}

/**
 * @brief 写入 smartscroll 属性的 sysfs 回调（当前被 \#if 0 屏蔽，不参与编译）
 *
 * @details 用 kstrtouint 以十进制解析 buf；值大于 1 时返回 -EINVAL；否则调用
 *          ps2pp_set_smartscroll 下发并同步 psmouse->smartscroll。
 *
 * @param[in] psmouse 目标设备
 * @param[in] data 属性私有数据，本函数未使用
 * @param[in] buf 用户输入文本
 * @param[in] count buf 的有效长度
 *
 * @return 成功时返回 count；解析失败返回 kstrtouint 的错误码，取值越界返回 -EINVAL
 */

static ssize_t ps2pp_attr_set_smartscroll(struct psmouse *psmouse, void *data,
        const char *buf, size_t count)
{
    uint32_t value;
    int err;

    err = kstrtouint(buf, 10, &value);

    if (err)
        return err;

    if (value > 1)
        return -EINVAL;

    ps2pp_set_smartscroll(psmouse, value);
    psmouse->smartscroll = value;
    return count;
}

PSMOUSE_DEFINE_ATTR(smartscroll, S_IWUSR | S_IRUGO, NULL,
                    ps2pp_attr_show_smartscroll, ps2pp_attr_set_smartscroll);
#endif

/**
 * @brief 设置 Logitech 鼠标分辨率，支持切换到 800 dpi
 *
 * @details 分辨率大于 400 时走 Logitech 私有序列：连续 3 次 SETSCALE11 后以
 *          SETRES 参数 3 切换到 800 dpi，并把 psmouse->resolution 记为 800；
 *          否则退化为通用的 psmouse_set_resolution。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] resolution 期望分辨率（dpi），大于 400 时固定按 800 dpi 处理
 */

static void ps2pp_set_resolution(struct psmouse *psmouse, uint32_t resolution)
{
    if (resolution > 400) {
        struct ps2dev *ps2dev = &psmouse->ps2dev;
        unsigned char  param  = 3;

        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
        ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
        ps2_command(ps2dev, &param, PSMOUSE_CMD_SETRES);
        psmouse->resolution = 800;
    } else {
        psmouse_set_resolution(psmouse, resolution);
    }
}

/**
 * @brief Logitech 协议断开回调，当前为空实现
 *
 * @details 唯一动作（移除 smartscroll 的 sysfs 属性）被 \#if 0 屏蔽，因此函数体
 *          为空；保留该回调是为了让 psmouse 核心的 disconnect 钩子非空。
 *
 * @param[in] psmouse psmouse 设备
 */

static void ps2pp_disconnect(struct psmouse *psmouse)
{
#if 0
    device_remove_file(&psmouse->ps2dev.serio->dev, &psmouse_attr_smartscroll.dattr);
#endif
}

/**
 * @brief 按 Logitech 型号编号查表得到鼠标能力描述
 *
 * @details 在静态表 ps2pp_list 中线性查找 model 相同的表项，命中返回其地址，
 *          未命中返回 NULL。表项给出型号、类别（滚轮/MX/TouchPad 3/TrackMan）
 *          与功能位（滚轮、水平滚轮、侧键、额外键、任务键、导航键）。
 *
 * @param[in] model 由 GETINFO 响应解码出的型号编号
 *
 * @return 命中的只读表项指针；未知型号返回 NULL
 */

static const struct ps2pp_info *get_model_info(unsigned char model)
{
    static const struct ps2pp_info ps2pp_list[] = {
        {1,   0,                   0                                                                                               }, /* Simple 2-button mouse */
        {12,  0,                   PS2PP_SIDE_BTN                                                                                  },
        {13,  0,                   0                                                                                               },
        {15,  PS2PP_KIND_MX,       /* MX1000 */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN | PS2PP_NAV_BTN | PS2PP_HWHEEL},
        {40,  0,                   PS2PP_SIDE_BTN                                                                                  },
        {41,  0,                   PS2PP_SIDE_BTN                                                                                  },
        {42,  0,                   PS2PP_SIDE_BTN                                                                                  },
        {43,  0,                   PS2PP_SIDE_BTN                                                                                  },
        {50,  0,                   0                                                                                               },
        {51,  0,                   0                                                                                               },
        {52,  PS2PP_KIND_WHEEL,    PS2PP_SIDE_BTN | PS2PP_WHEEL                                                                    },
        {53,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {56,  PS2PP_KIND_WHEEL,    PS2PP_SIDE_BTN | PS2PP_WHEEL                                                                    }, /* Cordless MouseMan Wheel */
        {61,  PS2PP_KIND_MX,       /* MX700 */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN | PS2PP_NAV_BTN               },
        {66,  PS2PP_KIND_MX,       /* MX3100 reciver */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN | PS2PP_NAV_BTN | PS2PP_HWHEEL},
        {72,  PS2PP_KIND_TRACKMAN, 0                                                                                               }, /* T-CH11: TrackMan Marble */
        {73,  PS2PP_KIND_TRACKMAN, PS2PP_SIDE_BTN                                                                                  }, /* TrackMan FX */
        {75,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {76,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {79,  PS2PP_KIND_TRACKMAN, PS2PP_WHEEL                                                                                     }, /* TrackMan with wheel */
        {80,  PS2PP_KIND_WHEEL,    PS2PP_SIDE_BTN | PS2PP_WHEEL                                                                    },
        {81,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {83,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {85,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {86,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {87,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {88,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {96,  0,                   0                                                                                               },
        {97,  PS2PP_KIND_TP3,      PS2PP_WHEEL | PS2PP_HWHEEL                                                                      },
        {99,  PS2PP_KIND_WHEEL,    PS2PP_WHEEL                                                                                     },
        {100, PS2PP_KIND_MX,       /* MX510 */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN | PS2PP_NAV_BTN               },
        {111, PS2PP_KIND_MX,       PS2PP_WHEEL | PS2PP_SIDE_BTN                                                                    }, /* MX300 reports task button as side */
        {112, PS2PP_KIND_MX,       /* MX500 */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN | PS2PP_NAV_BTN               },
        {114, PS2PP_KIND_MX,       /* MX310 */
         PS2PP_WHEEL | PS2PP_SIDE_BTN | PS2PP_TASK_BTN | PS2PP_EXTRA_BTN                               }
    };
    int i;

    for (i = 0; i < ARRAY_SIZE(ps2pp_list); i++) {
        if (model == ps2pp_list[i].model) {
            return &ps2pp_list[i];
        }
    }

    return NULL;
}

/**
 * @brief 依据型号能力位设置输入设备的按键/相对轴能力与协议名
 *
 * @details 按 model_info->features 逐位调用 __set_bit 打开 BTN_SIDE、
 *          BTN_EXTRA、BTN_TASK、BTN_FORWARD、BTN_BACK、REL_WHEEL、REL_HWHEEL；
 *          再按 kind 设置 psmouse->name（Wheel Mouse、MX Mouse、TouchPad 3、
 *          TrackMan）。未知 kind 时仅在 using_ps2pp 为真时把名字设为 "Mouse"，
 *          以便其他协议处理器再改写名称。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] model_info 由 get_model_info 得到的型号描述
 * @param[in] using_ps2pp 是否已成功启用 PS2++ 扩展协议
 */

static void ps2pp_set_model_properties(struct psmouse *psmouse, const struct ps2pp_info *model_info, bool using_ps2pp)
{
    input_device_t *input_device = psmouse->dev;

    if (model_info->features & PS2PP_SIDE_BTN) {
        __set_bit(BTN_SIDE, input_device->keybit);
    }

    if (model_info->features & PS2PP_EXTRA_BTN) {
        __set_bit(BTN_EXTRA, input_device->keybit);
    }

    if (model_info->features & PS2PP_TASK_BTN) {
        __set_bit(BTN_TASK, input_device->keybit);
    }

    if (model_info->features & PS2PP_NAV_BTN) {
        __set_bit(BTN_FORWARD, input_device->keybit);
        __set_bit(BTN_BACK, input_device->keybit);
    }

    if (model_info->features & PS2PP_WHEEL) {
        __set_bit(REL_WHEEL, input_device->relbit);
    }

    if (model_info->features & PS2PP_HWHEEL) {
        __set_bit(REL_HWHEEL, input_device->relbit);
    }

    switch (model_info->kind) {

        case PS2PP_KIND_WHEEL:
            psmouse->name = "Wheel Mouse";
            break;

        case PS2PP_KIND_MX:
            psmouse->name = "MX Mouse";
            break;

        case PS2PP_KIND_TP3:
            psmouse->name = "TouchPad 3";
            break;

        case PS2PP_KIND_TRACKMAN:
            psmouse->name = "TrackMan";
            break;

        default:

            /*
             * Set name to "Mouse" only when using PS2++,
             * otherwise let other protocols define suitable
             * name
             */
            if (using_ps2pp) {
                psmouse->name = "Mouse";
            }

            break;
    }
}

/**
 * @brief Logitech 鼠标探测与 PS2++ 扩展协议初始化
 *
 * @details 先发 SETRES(0)、3 次 SETSCALE11 与 GETINFO，由响应解码出 model 与
 *          buttons；两者任一为 0 即判定不是 Logitech 鼠标并返回 -1。随后查表：
 *          - 型号为 TouchPad 3 时通过 0x30d1 命令序列解除 RAM 保护、使能功能位
 *            并开启 PS2++，再用 0x13d1 读回 06 00 14 作为成功标志；
 *          - 其他已知型号通过 0x39、0xDB 魔法序列探测，校验响应特征后关闭
 *            SmartScroll 并认定 PS2++ 可用；
 *          - 未知型号仅打印告警。
 *          当 set_properties 为真时登记厂商与型号；若 PS2++ 可用则把协议处理
 *          函数换成 ps2pp_process_byte、包长设为 3，并对非 TouchPad 3 型号挂上
 *          分辨率设置与断开回调，按键数不小于 3 时补充 BTN_MIDDLE 位，最后应用
 *          型号能力。
 *
 * @param[in] psmouse psmouse 设备
 * @param[in] set_properties 是否把探测结果写回 psmouse 并登记协议处理器
 *
 * @return 0 表示已启用 PS2++，-1 表示不是可用 PS2++ 的 Logitech 鼠标
 */

int ps2pp_init(struct psmouse *psmouse, bool set_properties)
{
    struct ps2dev           *ps2dev = &psmouse->ps2dev;
    unsigned char            param[4];
    unsigned char            model, buttons;
    const struct ps2pp_info *model_info;
    bool                     use_ps2pp = false;
    int                      error;

    param[0] = 0;
    ps2_command(ps2dev, param, PSMOUSE_CMD_SETRES);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    ps2_command(ps2dev, NULL, PSMOUSE_CMD_SETSCALE11);
    param[1] = 0;
    ps2_command(ps2dev, param, PSMOUSE_CMD_GETINFO);

    model   = ((param[0] >> 4) & 0x07) | ((param[0] << 3) & 0x78);
    buttons = param[1];

    if (!model || !buttons) {
        return -1;
    }

    model_info = get_model_info(model);

    if (model_info) {

        /*
         * Do Logitech PS2++ / PS2T++ magic init.
         */
        if (model_info->kind == PS2PP_KIND_TP3) { /* Touch Pad 3 */

            /* Unprotect RAM */
            param[0] = 0x11;
            param[1] = 0x04;
            param[2] = 0x68;
            ps2_command(ps2dev, param, 0x30d1);
            /* Enable features */
            param[0] = 0x11;
            param[1] = 0x05;
            param[2] = 0x0b;
            ps2_command(ps2dev, param, 0x30d1);
            /* Enable PS2++ */
            param[0] = 0x11;
            param[1] = 0x09;
            param[2] = 0xc3;
            ps2_command(ps2dev, param, 0x30d1);

            param[0] = 0;

            if (!ps2_command(ps2dev, param, 0x13d1) && param[0] == 0x06 && param[1] == 0x00 && param[2] == 0x14) {
                use_ps2pp = true;
            }

        } else {

            param[0] = param[1] = param[2] = 0;
            ps2pp_cmd(psmouse, param, 0x39); /* Magic knock */
            ps2pp_cmd(psmouse, param, 0xDB);

            if ((param[0] & 0x78) == 0x48 && (param[1] & 0xf3) == 0xc2 && (param[2] & 0x03) == ((param[1] >> 2) & 3)) {
                ps2pp_set_smartscroll(psmouse, false);
                use_ps2pp = true;
            }
        }

    } else {
        psmouse_warn(psmouse, "Detected unknown Logitech mouse model %d\n", model);
    }

    if (set_properties) {
        psmouse->vendor = "Logitech";
        psmouse->model  = model;

        if (use_ps2pp) {
            psmouse->protocol_handler = ps2pp_process_byte;
            psmouse->pktsize          = 3;

            if (model_info->kind != PS2PP_KIND_TP3) {
                psmouse->set_resolution = ps2pp_set_resolution;
                psmouse->disconnect     = ps2pp_disconnect;

#if 0
                error = device_create_file(&psmouse->ps2dev.serio->dev,
                                           &psmouse_attr_smartscroll.dattr);
#else
                error = 0;
#endif

                if (error) {
                    psmouse_err(psmouse, "failed to create smartscroll sysfs attribute, error: %d\n", error);
                    return -1;
                }
            }
        }

        if (buttons >= 3) {
            __set_bit(BTN_MIDDLE, psmouse->dev->keybit);
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (model_info) {
            ps2pp_set_model_properties(psmouse, model_info, use_ps2pp);
        }
    }

    return use_ps2pp ? 0 : -1;
}
