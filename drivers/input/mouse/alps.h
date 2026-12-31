/**
 * @file drivers/input/mouse/alps.h
 * @brief 中文简要说明
 */
/*
 * ALPS touchpad PS/2 mouse driver
 *
 * Copyright (c) 2003 Peter Osterlund <petero2@telia.com>
 * Copyright (c) 2005 Vojtech Pavlik <vojtech@suse.cz>
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published by
 * the Free Software Foundation.
 */

/**
 * @file alps.h
 * @brief ALPS GlidePoint / DualPoint 触摸板扩展的内部接口
 *
 * @details 本头文件由 `alps.c` 与 `psmouse-base.c` 共用，内容包括：ALPS 私有协议
 *          版本编号（`ALPS_PROTO_V1` 至 `ALPS_PROTO_V4`）、型号指纹表条目
 *          `struct alps_model_info`、半字节写寄存器命令表 `struct alps_nibble_commands`、
 *          每设备私有状态 `struct alps_data`，以及指点杆按键落在指点杆数据包里
 *          这一机型差异对应的 quirk 位。
 *          `CONFIG_MOUSE_PS2_ALPS` 打开时声明探测入口 `alps_detect()` 与激活入口
 *          `alps_init()`（两者实现在 `alps.c`）；关闭时降级为返回 `-ENOSYS` 的
 *          `static inline` 桩，让 psmouse 核心的探测序列无需再做条件编译。
 *          触摸板并非纯相对设备，因此 `alps_init()` 会撤销核心按普通鼠标设置好的
 *          相对事件位，另外注册一个相对输入设备来转发指点杆数据。
 */

#ifndef _ALPS_H
#define _ALPS_H

/** @brief ALPS 私有协议版本编号，`ALPS_PROTO_V1` 至 `ALPS_PROTO_V4` 依次对应四代包格式，写入 `alps_model_info` 的 proto_version 字段供包解析分支选择 */
#define ALPS_PROTO_V1 0
#define ALPS_PROTO_V2 1
#define ALPS_PROTO_V3 2
#define ALPS_PROTO_V4 3

/**
 * @brief 指纹表中一条已知的 ALPS 触摸板型号记录
 *
 * - signature：识别阶段读回的 3 字节 ID 序列，用于在指纹表里匹配型号
 * - command_mode_resp：v3/v4 协议在命令模式下是否回应数据，v1/v2 不使用
 * - proto_version：该型号采用的 ALPS 私有协议版本，取 `ALPS_PROTO_V1` 等编号
 * - byte0, mask0：判定数据包首字节所用的取值与掩码，用于区分包格式
 * - flags：`alps.c` 中定义滚轮、前进后退键、四键、双点等能力位组合
 */
struct alps_model_info {
    unsigned char signature[3];
    unsigned char command_mode_resp; /* v3/v4 only */
    unsigned char proto_version;
    unsigned char byte0, mask0;
    unsigned char flags;
};

/**
 * @brief 把一个 4 位半字节写入触摸板寄存器所需的命令映射项
 *
 * 数组下标即半字节的数值，各项内容按型号协议给出。
 *
 * - command：发给 PS/2 设备的组合命令字（高位段是参数个数，低位段是命令）
 * - data：该命令需要携带的半字节数据
 */
struct alps_nibble_commands {
    int           command;
    unsigned char data;
};

/**
 * @brief ALPS 驱动挂在 `psmouse->private` 上的每设备状态
 *
 * - dev2：转发指点杆等相对事件的第二个输入设备
 * - phys：第二个输入设备对应的物理路径字符串
 * - i：识别阶段命中的指纹表条目
 * - nibble_commands：当前型号写半字节用的命令表
 * - addr_command：设置寄存器地址所用的命令字
 * - prev_fin：上一个数据包留下的"手指离开"标志位
 * - multi_packet：多段数据包是否正在接收中
 * - multi_data：暂存的多段数据包内容
 * - x1, x2, y1, y2：最近一次多点报告给出的两个触点坐标
 * - fingers：最近一次多点报告识别出的手指数量
 * - quirks：机型差异修正位，见 `ALPS_QUIRK_TRACKSTICK_BUTTONS`
 * - timer：把零散收到的按键事件批量冲刷上行的定时器
 */
struct alps_data {
    input_device_t                    *dev2;           /* Relative device */
    char                               phys[32];       /* Phys */
    const struct alps_model_info      *i;              /* Info */
    const struct alps_nibble_commands *nibble_commands;
    int                                addr_command;   /* Command to set register address */
    int                                prev_fin;       /* Finger bit from previous packet */
    int                                multi_packet;   /* Multi-packet data in progress */
    unsigned char                      multi_data[6];  /* Saved multi-packet data */
    int                                x1, x2, y1, y2; /* Coordinates from last MT report */
    int                                fingers;        /* Number of fingers from MT report */
    uint8_t                            quirks;
    struct timer_list                  timer;
};

/** @brief quirk 位：指点杆按键被打包在指点杆数据包中而非触摸板数据包中 */
#define ALPS_QUIRK_TRACKSTICK_BUTTONS 1 /* trakcstick buttons in trackstick packet */

#ifdef CONFIG_MOUSE_PS2_ALPS
/**
 * @brief 探测设备是否为 ALPS 触摸板（实现在 `alps.c`）
 *
 * 通过 ALPS 特有的敲键与 ID 查询序列取回指纹，在型号表中比对；命中即认为设备受支持。
 *
 * @param[in] psmouse        待探测的 psmouse 设备
 * @param[in] set_properties 为真时把厂商、名称与型号编号写入 `psmouse`，为假时只做探测
 * @return 0 表示识别为 ALPS 设备；-1 表示查询失败或不是 ALPS 设备
 */
int alps_detect(struct psmouse *psmouse, bool set_properties);
/**
 * @brief 激活 ALPS 私有协议并注册触摸板与指点杆输入设备（实现在 `alps.c`）
 *
 * 分配私有状态与第二个输入设备，复位并初始化硬件，撤销核心设置的相对事件位、
 * 按协议版本填写绝对坐标与多点能力位，注册第二个设备，最后装上包处理、轮询、
 * 断开与重连回调及包长度。
 *
 * @param[in,out] psmouse 已被 `alps_detect()` 识别为 ALPS 的设备
 * @return 0 表示激活成功；-1 表示内存申请、硬件初始化或设备注册失败，失败时已复位设备并释放私有数据
 */
int alps_init(struct psmouse *psmouse);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_ALPS` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 ALPS 支持
 */
static inline int alps_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_ALPS` 时的空实现：激活恒失败
 *
 * @param[in] psmouse 目标 psmouse 设备，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 ALPS 支持
 */
static inline int alps_init(struct psmouse *psmouse)
{
    return -ENOSYS;
}
#endif /* CONFIG_MOUSE_PS2_ALPS */

#endif
