/*-
 * Finger Sensing Pad PS/2 mouse driver.
 *
 * Copyright (C) 2005-2007 Asia Vital Components Co., Ltd.
 * Copyright (C) 2005-2012 Tai-hwa Liang, Sentelic Corporation.
 *
 *   This program is free software; you can redistribute it and/or
 *   modify it under the terms of the GNU General Public License
 *   as published by the Free Software Foundation; either version 2
 *   of the License, or (at your option) any later version.
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   You should have received a copy of the GNU General Public License
 *   along with this program; if not, write to the Free Software
 *   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 */

/**
 * @file sentelic.h
 * @brief Sentelic 指纹感应板（FSP）PS/2 扩展的内部接口与寄存器定义
 *
 * @details Sentelic 的 Finger Sensing Pad 在标准 PS/2 之上开放了一组可按页访问的
 *          信息寄存器与控制寄存器：`FSP_REG_*` 给出设备标识、版本、修订号、触摸
 *          模式状态、页面选择、系统控制、光学 Z 轴量程、滚轮修正与板上点击锁定等
 *          地址，配套的 `FSP_BIT_*` 掩码说明各比特含义；`FSP_PAGE_*` 与 `FSP_REG_SN_*`
 *          用于切页后读取序列号。数据包格式由首字节高两位的类型字段区分普通、绝对、
 *          通知与光学四种（`FSP_PKT_TYPE_*`），首字节低位则给出左右中键、必须置位的
 *          标志位、物理按键与多点手指信息；`FSP_VER_STL3888_*` 列出已知的硬件修订。
 *          `struct fsp_data` 是每设备私有状态；`CONFIG_MOUSE_PS2_SENTELIC` 打开时
 *          声明 `fsp_detect()` 与 `fsp_init()`（实现在 `sentelic.c`），关闭时降级为
 *          返回 `-ENOSYS` 的 `static inline` 桩。整个内核侧内容位于 `__KERNEL__`
 *          保护之内，用户态仍可只取寄存器定义。
 */

#ifndef __SENTELIC_H
#define __SENTELIC_H

/* Finger-sensing Pad information registers */
#define FSP_REG_DEVICE_ID       0x00
#define FSP_REG_VERSION         0x01
#define FSP_REG_REVISION        0x04
#define FSP_REG_TMOD_STATUS1    0x0B
#define FSP_BIT_NO_ROTATION     BIT(3)
#define FSP_REG_PAGE_CTRL       0x0F

/* Finger-sensing Pad control registers */
#define FSP_REG_SYSCTL1         0x10
#define FSP_BIT_EN_REG_CLK      BIT(5)
#define FSP_REG_TMOD_STATUS     0x20
#define FSP_REG_OPC_QDOWN       0x31
#define FSP_BIT_EN_OPC_TAG      BIT(7)
#define FSP_REG_OPTZ_XLO        0x34
#define FSP_REG_OPTZ_XHI        0x35
#define FSP_REG_OPTZ_YLO        0x36
#define FSP_REG_OPTZ_YHI        0x37
#define FSP_REG_SYSCTL5         0x40
#define FSP_BIT_90_DEGREE       BIT(0)
#define FSP_BIT_EN_MSID6        BIT(1)
#define FSP_BIT_EN_MSID7        BIT(2)
#define FSP_BIT_EN_MSID8        BIT(3)
#define FSP_BIT_EN_AUTO_MSID8   BIT(5)
#define FSP_BIT_EN_PKT_G0       BIT(6)

#define FSP_REG_ONPAD_CTL       0x43
#define FSP_BIT_ONPAD_ENABLE    BIT(0)
#define FSP_BIT_ONPAD_FBBB      BIT(1)
#define FSP_BIT_FIX_VSCR        BIT(3)
#define FSP_BIT_FIX_HSCR        BIT(5)
#define FSP_BIT_DRAG_LOCK       BIT(6)

#define FSP_REG_SWC1            (0x90)
#define FSP_BIT_SWC1_EN_ABS_1F  BIT(0)
#define FSP_BIT_SWC1_EN_GID     BIT(1)
#define FSP_BIT_SWC1_EN_ABS_2F  BIT(2)
#define FSP_BIT_SWC1_EN_FUP_OUT BIT(3)
#define FSP_BIT_SWC1_EN_ABS_CON BIT(4)
#define FSP_BIT_SWC1_GST_GRP0   BIT(5)
#define FSP_BIT_SWC1_GST_GRP1   BIT(6)
#define FSP_BIT_SWC1_BX_COMPAT  BIT(7)

#define FSP_PAGE_0B             (0x0b)
#define FSP_PAGE_82             (0x82)
#define FSP_PAGE_DEFAULT        FSP_PAGE_82

#define FSP_REG_SN0             (0x40)
#define FSP_REG_SN1             (0x41)
#define FSP_REG_SN2             (0x42)

/* Finger-sensing Pad packet formating related definitions */

/* absolute packet type */
#define FSP_PKT_TYPE_NORMAL     (0x00)
#define FSP_PKT_TYPE_ABS        (0x01)
#define FSP_PKT_TYPE_NOTIFY     (0x02)
#define FSP_PKT_TYPE_NORMAL_OPC (0x03)
#define FSP_PKT_TYPE_SHIFT      (6)

/* bit definitions for the first byte of report packet */
#define FSP_PB0_LBTN            BIT(0)
#define FSP_PB0_RBTN            BIT(1)
#define FSP_PB0_MBTN            BIT(2)
#define FSP_PB0_MFMC_FGR2       FSP_PB0_MBTN
#define FSP_PB0_MUST_SET        BIT(3)
#define FSP_PB0_PHY_BTN         BIT(4)
#define FSP_PB0_MFMC            BIT(5)

/* hardware revisions */
#define FSP_VER_STL3888_A4      (0xC1)
#define FSP_VER_STL3888_B0      (0xD0)
#define FSP_VER_STL3888_B1      (0xD1)
#define FSP_VER_STL3888_B2      (0xD2)
#define FSP_VER_STL3888_C0      (0xE0)
#define FSP_VER_STL3888_C1      (0xE1)
#define FSP_VER_STL3888_D0      (0xE2)
#define FSP_VER_STL3888_D1      (0xE3)
#define FSP_VER_STL3888_E0      (0xE4)

#ifdef __KERNEL__

/**
 * @brief FSP 驱动挂在 `psmouse->private` 上的每设备状态
 *
 * - ver：硬件版本寄存器读回的修订编号，取 `FSP_VER_STL3888_*` 系列值
 * - rev：硬件修订号寄存器读回的子版本号
 * - buttons：板上实际存在的物理按键数量
 * - flags：驱动内部行为标记位，见 `FSPDRV_FLAG_EN_OPC`
 * - vscroll：纵向滚动区是否已启用
 * - hscroll：横向滚动区是否已启用
 * - last_reg：最近一次请求读取的寄存器地址，用于异步回包时配对
 * - last_val：该次读取最近回到的数据
 * - last_mt_fgr：多点报告中最近一次记录到的手指编号
 */
struct fsp_data {
    unsigned char ver;             /* hardware version */
    unsigned char rev;             /* hardware revison */
    uint32_t      buttons;         /* Number of buttons */
    uint32_t      flags;
#define FSPDRV_FLAG_EN_OPC (0x001) /* enable on-pad clicking */

    bool vscroll;                  /* Vertical scroll zone enabled */
    bool hscroll;                  /* Horizontal scroll zone enabled */

    unsigned char last_reg;        /* Last register we requested read from */
    unsigned char last_val;
    uint32_t      last_mt_fgr;     /* Last seen finger(multitouch) */
};

#ifdef CONFIG_MOUSE_PS2_SENTELIC
/**
 * @brief 探测设备是否为 Sentelic 指纹感应板（实现在 `sentelic.c`）
 *
 * 先让设备停用数据流、切进命令模式，再用寄存器读序列取回设备标识寄存器
 * `FSP_REG_DEVICE_ID`，只有返回值等于 0x01 才承认是 FSP 设备；`set_properties`
 * 为真时把厂商与名称写入 `psmouse`。
 *
 * @param[in] psmouse        待探测的 psmouse 设备
 * @param[in] set_properties 为真时登记设备属性，为假时只做探测
 * @return 0 表示识别为 FSP 设备；-EIO 表示寄存器读取失败；-ENODEV 表示标识不匹配
 */
extern int fsp_detect(struct psmouse *psmouse, bool set_properties);
/**
 * @brief 激活 FSP 私有协议并注册绝对坐标与板上按键能力（实现在 `sentelic.c`）
 *
 * 读取版本与修订号（C0 之后的固件还会读序列号）填入私有状态，装上包处理、断开、
 * 重连与收尾回调并把包长度设为 4，随后启用私有协议、按能力设置绝对轴与滚动区等
 * 输入参数；sysfs 属性组在本移植版本中被关闭。
 *
 * @param[in,out] psmouse 已被 `fsp_detect()` 识别为 FSP 的设备
 * @return 0 表示激活成功；-ENODEV 表示版本读取失败；-ENOMEM 表示私有状态分配失败；
 *         其余负值来自协议启用或输入参数设置步骤，失败时私有状态已被释放
 */
extern int fsp_init(struct psmouse *psmouse);
#else
/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_SENTELIC` 时的空实现：探测恒不命中
 *
 * @param[in] psmouse        目标 psmouse 设备，本桩不使用
 * @param[in] set_properties 是否登记设备属性，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Sentelic FSP 支持
 */
static inline int fsp_detect(struct psmouse *psmouse, bool set_properties)
{
    return -ENOSYS;
}

/**
 * @brief 未启用 `CONFIG_MOUSE_PS2_SENTELIC` 时的空实现：激活恒失败
 *
 * @param[in] psmouse 目标 psmouse 设备，本桩不使用
 * @return 恒返回 -ENOSYS，表示当前内核未编译 Sentelic FSP 支持
 */
static inline int fsp_init(struct psmouse *psmouse)
{
    return -ENOSYS;
}
#endif

#endif /* __KERNEL__ */

#endif /* !__SENTELIC_H */
