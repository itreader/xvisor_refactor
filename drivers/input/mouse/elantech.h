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

/**
 * @file elantech.h
 * @brief Elantech 触摸板扩展的内部接口与寄存器约定
 *
 * @details 本头文件由 `elantech.c` 与 `psmouse-base.c` 共用，集中描述 Elantech
 *          触摸板对外交互所需的全部常量与私有状态：沿用 Synaptics 风格查询命令
 *          编号（固件标识、固件版本、能力、采样率、分辨率）、读写寄存器的三类命令、
 *          v2 硬件的自定义 PS/2 命令、重试次数与间隔，以及 v1/v2 硬件的绝对模式、
 *          四字节模式寄存器位、边缘容差与坐标上下限。
 *          它还定义 v3/v4 硬件的数据包类型编号、v4 最多跟踪的手指数与权重取值、
 *          单指基准坐标 `struct finger_pos` 和挂在 `psmouse->private` 上的
 *          `struct elantech_data`。`CONFIG_MOUSE_PS2_ELANTECH` 打开时声明本驱动的
 *          两个入口 `elantech_detect()` 与 `elantech_init()`（实现在 `elantech.c`），
 *          关闭时降级为返回 `-ENOSYS` 的空桩。
 */

#ifndef _ELANTECH_H
#define _ELANTECH_H

/*
 * Command values for Synaptics style queries
 */
#define ETP_FW_ID_QUERY        0x00
#define ETP_FW_VERSION_QUERY   0x01
#define ETP_CAPABILITIES_QUERY 0x02
#define ETP_SAMPLE_QUERY       0x03
#define ETP_RESOLUTION_QUERY   0x04

/*
 * Command values for register reading or writing
 */
#define ETP_REGISTER_READ      0x10
#define ETP_REGISTER_WRITE     0x11
#define ETP_REGISTER_READWRITE 0x00

/*
 * Hardware version 2 custom PS/2 command value
 */
#define ETP_PS2_CUSTOM_COMMAND 0xf8

/*
 * Times to retry a ps2_command and millisecond delay between tries
 */
#define ETP_PS2_COMMAND_TRIES  3
#define ETP_PS2_COMMAND_DELAY  500

/*
 * Times to try to read back a register and millisecond delay between tries
 */
#define ETP_READ_BACK_TRIES    5
#define ETP_READ_BACK_DELAY    2000

/*
 * Register bitmasks for hardware version 1
 */
#define ETP_R10_ABSOLUTE_MODE  0x04
#define ETP_R11_4_BYTE_MODE    0x02

/*
 * Capability bitmasks
 */
#define ETP_CAP_HAS_ROCKER     0x04

/*
 * One hard to find application note states that X axis range is 0 to 576
 * and Y axis range is 0 to 384 for harware version 1.
 * Edge fuzz might be necessary because of bezel around the touchpad
 */
#define ETP_EDGE_FUZZ_V1       32

#define ETP_XMIN_V1            (0 + ETP_EDGE_FUZZ_V1)
#define ETP_XMAX_V1            (576 - ETP_EDGE_FUZZ_V1)
#define ETP_YMIN_V1            (0 + ETP_EDGE_FUZZ_V1)
#define ETP_YMAX_V1            (384 - ETP_EDGE_FUZZ_V1)

/*
 * The resolution for older v2 hardware doubled.
 * (newer v2's firmware provides command so we can query)
 */
#define ETP_XMIN_V2            0
#define ETP_XMAX_V2            1152
#define ETP_YMIN_V2            0
#define ETP_YMAX_V2            768

#define ETP_PMIN_V2            0
#define ETP_PMAX_V2            255
#define ETP_WMIN_V2            0
#define ETP_WMAX_V2            15

/*
 * v3 hardware has 2 kinds of packet types,
 * v4 hardware has 3.
 */
#define PACKET_UNKNOWN         0x01
#define PACKET_DEBOUNCE        0x02
#define PACKET_V3_HEAD         0x03
#define PACKET_V3_TAIL         0x04
#define PACKET_V4_HEAD         0x05
#define PACKET_V4_MOTION       0x06
#define PACKET_V4_STATUS       0x07

/*
 * track up to 5 fingers for v4 hardware
 */
#define ETP_MAX_FINGERS        5

/*
 * weight value for v4 hardware
 */
#define ETP_WEIGHT_VALUE       5

/*
 * The base position for one finger, v4 hardware
 */
/**
 * @brief v4 硬件多点报告中一只手指的基准坐标
 *
 * - x：横向坐标原始值
 * - y：纵向坐标原始值
 */
struct finger_pos {
    uint32_t x;
    uint32_t y;
};

/**
 * @brief Elantech 驱动挂在 `psmouse->private` 上的每设备状态
 *
 * - reg_07 至 reg_26：探测阶段读回的各寄存器原始值，用于推导硬件版本与参数
 * - debug：调试输出等级，非零时打印收到的数据包内容
 * - capabilities：能力查询命令返回的 3 字节能力数据
 * - paritycheck：是否对数据包做奇偶校验检查
 * - jumpy_cursor：标记光标跳变问题，影响是否上报压力值
 * - reports_pressure：硬件是否会报告压力值
 * - hw_version：硬件主版本号（1、2、3 或 4），决定包格式与坐标范围
 * - fw_version：固件版本查询命令拼成的 24 位数值
 * - single_finger_reports：单指报告的字节布局类型
 * - y_max：纵向坐标上限，用于按硬件版本推算分辨率
 * - width：v4 硬件上报的触点宽度基准值
 * - mt：v4 硬件下最多 5 指各自的基准坐标缓存
 * - parity：下标为字节值、内容为该字节奇偶校验位的预计算表
 * - send_cmd：向设备发送查询命令的函数指针，按硬件版本选择不同实现
 */
struct elantech_data {
    unsigned char     reg_07;
    unsigned char     reg_10;
    unsigned char     reg_11;
    unsigned char     reg_20;
    unsigned char     reg_21;
    unsigned char     reg_22;
    unsigned char     reg_23;
    unsigned char     reg_24;
    unsigned char     reg_25;
    unsigned char     reg_26;
    unsigned char     debug;
    unsigned char     capabilities[3];
    bool              paritycheck;
    bool              jumpy_cursor;
    bool              reports_pressure;
    unsigned char     hw_version;
    uint32_t          fw_version;
    uint32_t          single_finger_reports;
    uint32_t          y_max;
    uint32_t          width;
    struct finger_pos mt[ETP_MAX_FINGERS];
    unsigned char     parity[256];
    int (*send_cmd)(struct psmouse *psmouse, unsigned char c, unsigned char *param);
};

#ifdef CONFIG_MOUSE_PS2_ELANTECH
/**
 * @brief 探测设备是否为 Elantech 触摸板（实现在 `elantech.c`）
 *
 * 先发送复位禁用与三次等比缩放命令组成的"魔数敲键"，读回 3 字节确认结果符合已知的
 * 魔数组合，再用 Synaptics 风格的固件版本查询确认签名合法，以免把同样响应敲键的
 * Logitech 鼠标误认成 Elantech。
 *
 * @param[in] psmouse        待探测的 psmouse 设备
 * @param[in] set_properties 为真时把厂商与名称写入 `psmouse`，为假时只做探测
 * @return 0 表示识别为 Elantech 设备；-1 表示敲键或查询命令失败、返回值与固件签名不匹配
 */
int elantech_detect(struct psmouse *psmouse, bool set_properties);
/**
 * @brief 激活 Elantech 私有协议并把触摸板切到绝对模式（实现在 `elantech.c`）
 *
 * 分配私有状态、预计算奇偶校验表，重新查询固件版本以推导硬件版本，读取能力寄存器，
 * 设置绝对模式，查询采样率与分辨率后填写输入设备参数，最后装上包处理、断开与重连
 * 回调以及按硬件版本决定的包长度。
 *
 * @param[in,out] psmouse 已被 `elantech_detect()` 识别为 Elantech 的设备
 * @return 0 表示激活成功；-ENOMEM 表示私有状态分配失败；-1 表示固件查询、模式设置或参数查询失败
 */
int elantech_init(struct psmouse *psmouse);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_ELANTECH` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Elantech 支持
 */
static inline int elantech_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_ELANTECH` 时的空实现：激活恒失败
 *
 * @param[in] psmouse 目标 psmouse 设备，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Elantech 支持
 */
static inline int elantech_init(struct psmouse *psmouse)
{
    return -ENOSYS;
}
#endif /* CONFIG_MOUSE_PS2_ELANTECH */

#endif
