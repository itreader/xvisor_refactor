/**
 * @file drivers/net/phy/micrel.c
 * @brief 中文简要说明
 */
/*
 * drivers/net/phy/micrel.c
 *
 * Driver for Micrel PHYs
 *
 * Author: David J. Choi
 *
 * Copyright (c) 2010-2013 Micrel, Inc.
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 *
 * Support : Micrel Phys:
 *      Giga phys: ksz9021, ksz9031
 *      100/10 Phys : ksz8001, ksz8721, ksz8737, ksz8041
 *             ksz8021, ksz8031, ksz8051,
 *             ksz8081, ksz8091,
 *             ksz8061,
 *      Switch : ksz8873, ksz886x
 */

#include <linux/clk.h>
#include <linux/kernel.h>
#include <linux/micrel_phy.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/phy.h>

/* Operation Mode Strap Override */
#define MII_KSZPHY_OMSO                 0x16
#define KSZPHY_OMSO_B_CAST_OFF          (1 << 9)
#define KSZPHY_OMSO_RMII_OVERRIDE       (1 << 1)
#define KSZPHY_OMSO_MII_OVERRIDE        (1 << 0)

/* general Interrupt control/status reg in vendor specific block. */
#define MII_KSZPHY_INTCS                0x1B
#define KSZPHY_INTCS_JABBER             (1 << 15)
#define KSZPHY_INTCS_RECEIVE_ERR        (1 << 14)
#define KSZPHY_INTCS_PAGE_RECEIVE       (1 << 13)
#define KSZPHY_INTCS_PARELLEL           (1 << 12)
#define KSZPHY_INTCS_LINK_PARTNER_ACK   (1 << 11)
#define KSZPHY_INTCS_LINK_DOWN          (1 << 10)
#define KSZPHY_INTCS_REMOTE_FAULT       (1 << 9)
#define KSZPHY_INTCS_LINK_UP            (1 << 8)
#define KSZPHY_INTCS_ALL                (KSZPHY_INTCS_LINK_UP | KSZPHY_INTCS_LINK_DOWN)

/* general PHY control reg in vendor specific block. */
#define MII_KSZPHY_CTRL                 0x1F
/* bitmap of PHY register to set interrupt mode */
#define KSZPHY_CTRL_INT_ACTIVE_HIGH     (1 << 9)
#define KSZ9021_CTRL_INT_ACTIVE_HIGH    (1 << 14)
#define KS8737_CTRL_INT_ACTIVE_HIGH     (1 << 14)
#define KSZ8051_RMII_50MHZ_CLK          (1 << 7)

/* Write/read to/from extended registers */
#define MII_KSZPHY_EXTREG               0x0b
#define KSZPHY_EXTREG_WRITE             0x8000

#define MII_KSZPHY_EXTREG_WRITE         0x0c
#define MII_KSZPHY_EXTREG_READ          0x0d

/* Extended registers */
#define MII_KSZPHY_CLK_CONTROL_PAD_SKEW 0x104
#define MII_KSZPHY_RX_DATA_PAD_SKEW     0x105
#define MII_KSZPHY_TX_DATA_PAD_SKEW     0x106

#define PS_TO_REG                       200

/**
 * @brief 依据设备标志配置 KSZ8051 系列 RMII 参考时钟频率
 *
 * @details 仅当 dev_flags 带有 MICREL_PHY_50MHZ_CLK 或 MICREL_PHY_25MHZ_CLK
 *          时动作：读取 MII_KSZPHY_CTRL，50MHz 标志置位 RMII 50MHz 位，
 *          25MHz 标志清除该位，然后写回。未设置时钟标志时不做任何操作。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 未配置时返回 0，否则返回寄存器写入结果（负值表示失败）
 */

static int ksz_config_flags(struct phy_device *phydev)
{
    int regval;

    if (phydev->dev_flags & (MICREL_PHY_50MHZ_CLK | MICREL_PHY_25MHZ_CLK)) {
        regval = phy_read(phydev, MII_KSZPHY_CTRL);

        if (phydev->dev_flags & MICREL_PHY_50MHZ_CLK) {
            regval |= KSZ8051_RMII_50MHZ_CLK;
        } else {
            regval &= ~KSZ8051_RMII_50MHZ_CLK;
        }

        return phy_write(phydev, MII_KSZPHY_CTRL, regval);
    }

    return 0;
}

/**
 * @brief 通过厂商扩展寄存器间接写接口写入 16 位数据
 *
 * @details 先向 MII_KSZPHY_EXTREG 写入带 KSZPHY_EXTREG_WRITE 标志的扩展
 *          寄存器号，再把数据写入 MII_KSZPHY_EXTREG_WRITE 触发实际写入。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] regnum 扩展寄存器号
 * @param[in] val 待写入的 16 位值
 *
 * @return 返回最后一次寄存器写入的结果，负值表示失败
 */

static int kszphy_extended_write(struct phy_device *phydev, uint32_t regnum, uint16_t val)
{
    phy_write(phydev, MII_KSZPHY_EXTREG, KSZPHY_EXTREG_WRITE | regnum);
    return phy_write(phydev, MII_KSZPHY_EXTREG_WRITE, val);
}

/**
 * @brief 通过厂商扩展寄存器间接读接口读取数据
 *
 * @details 先向 MII_KSZPHY_EXTREG 写入扩展寄存器号以选中目标，再从
 *          MII_KSZPHY_EXTREG_READ 读取数据。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] regnum 扩展寄存器号
 *
 * @return 读取到的寄存器值，负值表示失败
 */

static int kszphy_extended_read(struct phy_device *phydev, uint32_t regnum)
{
    phy_write(phydev, MII_KSZPHY_EXTREG, regnum);
    return phy_read(phydev, MII_KSZPHY_EXTREG_READ);
}

/**
 * @brief 应答（清除）KSZ PHY 的中断状态
 *
 * @details 读取 MII_KSZPHY_INTCS 即可清除读后清零的中断状态位，
 *          因此只需一次读操作；读失败时原样返回错误码。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，读取失败返回负错误码
 */

static int kszphy_ack_interrupt(struct phy_device *phydev)
{
    /* bit[7..0] int status, which is a read and clear register. */
    int rc;

    rc = phy_read(phydev, MII_KSZPHY_INTCS);

    return (rc < 0) ? rc : 0;
}

/**
 * @brief 按 PHY 的中断使能状态设置 KSZ 中断掩码
 *
 * @details 当 @c phydev->interrupts 为 PHY_INTERRUPT_ENABLED 时写入
 *          KSZPHY_INTCS_ALL（链路通/断），否则写入 0 关闭全部中断。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 寄存器写入结果，负值表示失败
 */

static int kszphy_set_interrupt(struct phy_device *phydev)
{
    int temp;
    temp = (PHY_INTERRUPT_ENABLED == phydev->interrupts) ? KSZPHY_INTCS_ALL : 0;
    return phy_write(phydev, MII_KSZPHY_INTCS, temp);
}

/**
 * @brief 配置 KSZ PHY 中断引脚为低有效并使能中断
 *
 * @details 读取 MII_KSZPHY_CTRL，清除 KSZPHY_CTRL_INT_ACTIVE_HIGH 位后写回，
 *          再调用 kszphy_set_interrupt 按当前中断使能状态设置掩码。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，设置中断掩码失败返回负错误码
 */

static int kszphy_config_intr(struct phy_device *phydev)
{
    int temp, rc;

    /* set the interrupt pin active low */
    temp = phy_read(phydev, MII_KSZPHY_CTRL);
    temp &= ~KSZPHY_CTRL_INT_ACTIVE_HIGH;
    phy_write(phydev, MII_KSZPHY_CTRL, temp);
    rc = kszphy_set_interrupt(phydev);
    return rc < 0 ? rc : 0;
}

/**
 * @brief 配置 KSZ9021/KSZ9031 PHY 中断引脚为低有效并使能中断
 *
 * @details 读取 MII_KSZPHY_CTRL，清除该型号对应的
 *          KSZ9021_CTRL_INT_ACTIVE_HIGH 位后写回，再设置中断掩码。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，设置中断掩码失败返回负错误码
 */

static int ksz9021_config_intr(struct phy_device *phydev)
{
    int temp, rc;

    /* set the interrupt pin active low */
    temp = phy_read(phydev, MII_KSZPHY_CTRL);
    temp &= ~KSZ9021_CTRL_INT_ACTIVE_HIGH;
    phy_write(phydev, MII_KSZPHY_CTRL, temp);
    rc = kszphy_set_interrupt(phydev);
    return rc < 0 ? rc : 0;
}

/**
 * @brief 配置 KS8737 PHY 中断引脚为低有效并使能中断
 *
 * @details 读取 MII_KSZPHY_CTRL，清除 KS8737_CTRL_INT_ACTIVE_HIGH 位后写回，
 *          再设置中断掩码。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，设置中断掩码失败返回负错误码
 */

static int ks8737_config_intr(struct phy_device *phydev)
{
    int temp, rc;

    /* set the interrupt pin active low */
    temp = phy_read(phydev, MII_KSZPHY_CTRL);
    temp &= ~KS8737_CTRL_INT_ACTIVE_HIGH;
    phy_write(phydev, MII_KSZPHY_CTRL, temp);
    rc = kszphy_set_interrupt(phydev);
    return rc < 0 ? rc : 0;
}

/**
 * @brief 依据设备树属性设置 PHY 的 LED 模式
 *
 * @details 优先使用 PHY 设备自身的设备树节点，缺失时回退到父节点；读取
 *          @c micrel,led-mode 属性，属性不存在直接返回 0。随后读取目标
 *          寄存器，清空 @p shift 处的 2 位字段，写入属性值并写回寄存器。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] reg LED 控制寄存器地址
 * @param[in] shift LED 字段在寄存器中的起始位
 *
 * @return 成功或无需配置返回 0，读取失败返回其错误码，写入失败返回负值
 */

static int kszphy_setup_led(struct phy_device *phydev, uint32_t reg, uint32_t shift)
{

    struct device      *dev     = &phydev->dev;
    struct device_node *of_node = dev->of_node;
    int                 rc, temp;
    uint32_t            val;

    if (!of_node && dev->parent->of_node) {
        of_node = dev->parent->of_node;
    }

    if (of_property_read_u32(of_node, "micrel,led-mode", &val)) {
        return 0;
    }

    temp = phy_read(phydev, reg);

    if (temp < 0) {
        return temp;
    }

    temp &= ~(3 << shift);
    temp |= val << shift;
    rc = phy_write(phydev, reg, temp);

    return rc < 0 ? rc : 0;
}

/**
 * @brief KSZ PHY 的通用初始化钩子（空实现）
 *
 * @details 这些型号无需额外初始化，直接返回成功。
 *
 * @param[in] phydev 目标 PHY 设备（未使用）
 *
 * @return 恒返回 0
 */

static int kszphy_config_init(struct phy_device *phydev)
{
    return 0;
}

/**
 * @brief KSZ8041 等型号的初始化：配置单 LED 控制字段
 *
 * @details 调用 kszphy_setup_led 设置寄存器 0x1e 的第 15..14 位。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，配置失败返回负错误码
 */

static int kszphy_config_init_led8041(struct phy_device *phydev)
{
    /* single led control, register 0x1e bits 15..14 */
    return kszphy_setup_led(phydev, 0x1e, 14);
}

/**
 * @brief KSZ8021/KSZ8031 的初始化配置
 *
 * @details 先设置寄存器 0x1f 第 5..4 位的 LED 模式（失败仅打印错误不返回），
 *          再按 dev_flags 配置时钟，最后向 MII_KSZPHY_OMSO 写入
 *          “关闭广播 + RMII 覆盖”的操作模式。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，时钟配置或寄存器写入失败返回负错误码
 */

static int ksz8021_config_init(struct phy_device *phydev)
{
    const uint16_t val = KSZPHY_OMSO_B_CAST_OFF | KSZPHY_OMSO_RMII_OVERRIDE;
    int            rc;

    rc = kszphy_setup_led(phydev, 0x1f, 4);

    if (rc) {
        dev_err(&phydev->dev, "failed to set led mode\n");
    }

    rc = ksz_config_flags(phydev);

    if (rc < 0) {
        return rc;
    }

    rc = phy_write(phydev, MII_KSZPHY_OMSO, val);
    return rc < 0 ? rc : 0;
}

/**
 * @brief KSZ8051 的初始化配置
 *
 * @details 设置寄存器 0x1f 第 5..4 位的 LED 模式（失败仅打印错误不返回），
 *          再根据 dev_flags 配置 RMII 参考时钟。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，时钟配置失败返回负错误码
 */

static int ks8051_config_init(struct phy_device *phydev)
{
    int rc;

    rc = kszphy_setup_led(phydev, 0x1f, 4);

    if (rc) {
        dev_err(&phydev->dev, "failed to set led mode\n");
    }

    rc = ksz_config_flags(phydev);
    return rc < 0 ? rc : 0;
}

/**
 * @brief 从设备树读取 4 个可选的延时参数并写入 KSZ9021 扩展寄存器
 *
 * @details 逐个尝试读取 4 个属性，统计成功个数：一个都没有则直接返回 0；
 *          部分提供时先读出寄存器现值作为基准，全部提供时基准为 0。随后把
 *          每个已提供的时间值除以 PS_TO_REG、截取 4 位，依次放到寄存器的
 *          第 0/4/8/12 位，最后整体写回。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] of_node 提供参数的设备树节点
 * @param[in] reg 目标扩展寄存器号
 * @param[in] field1 第 0 位字段对应的属性名
 * @param[in] field2 第 4 位字段对应的属性名
 * @param[in] field3 第 8 位字段对应的属性名
 * @param[in] field4 第 12 位字段对应的属性名
 *
 * @return 无需配置返回 0，否则返回扩展寄存器写入结果（负值表示失败）
 */

static int ksz9021_load_values_from_of(
    struct phy_device *phydev, struct device_node *of_node, uint16_t reg, char *field1, char *field2, char *field3, char *field4)
{
#if 0
    int val1 = -1;
    int val2 = -2;
    int val3 = -3;
    int val4 = -4;
#else
    uint32_t val1 = (uint32_t)-1;
    uint32_t val2 = (uint32_t)-2;
    uint32_t val3 = (uint32_t)-3;
    uint32_t val4 = (uint32_t)-4;
#endif /* 0 */
    int newval;
    int matches = 0;

    if (!of_property_read_u32(of_node, field1, &val1)) {
        matches++;
    }

    if (!of_property_read_u32(of_node, field2, &val2)) {
        matches++;
    }

    if (!of_property_read_u32(of_node, field3, &val3)) {
        matches++;
    }

    if (!of_property_read_u32(of_node, field4, &val4)) {
        matches++;
    }

    if (!matches) {
        return 0;
    }

    if (matches < 4) {
        newval = kszphy_extended_read(phydev, reg);
    } else {
        newval = 0;
    }

    if (val1 != (uint32_t)-1) {
        newval = ((newval & 0xfff0) | ((val1 / PS_TO_REG) & 0xf) << 0);
    }

    if (val2 != (uint32_t)-2) {
        newval = ((newval & 0xff0f) | ((val2 / PS_TO_REG) & 0xf) << 4);
    }

    if (val3 != (uint32_t)-3) {
        newval = ((newval & 0xf0ff) | ((val3 / PS_TO_REG) & 0xf) << 8);
    }

    if (val4 != (uint32_t)-4) {
        newval = ((newval & 0x0fff) | ((val4 / PS_TO_REG) & 0xf) << 12);
    }

    return kszphy_extended_write(phydev, reg, newval);
}

/**
 * @brief KSZ9021 的初始化：加载时钟、接收与发送通路的延时补偿
 *
 * @details 优先使用 PHY 自身的设备树节点，缺失时回退到父节点；找到节点后
 *          分三组调用 ksz9021_load_values_from_of，分别配置时钟控制、
 *          接收数据与发送数据的 pad skew。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 恒返回 0（各属性读取失败均被忽略）
 */

static int ksz9021_config_init(struct phy_device *phydev)
{
    struct device      *dev     = &phydev->dev;
    struct device_node *of_node = dev->of_node;

    if (!of_node && dev->parent->of_node) {
        of_node = dev->parent->of_node;
    }

    if (of_node) {
        ksz9021_load_values_from_of(phydev, of_node, MII_KSZPHY_CLK_CONTROL_PAD_SKEW, "txen-skew-ps", "txc-skew-ps", "rxdv-skew-ps", "rxc-skew-ps");
        ksz9021_load_values_from_of(phydev, of_node, MII_KSZPHY_RX_DATA_PAD_SKEW, "rxd0-skew-ps", "rxd1-skew-ps", "rxd2-skew-ps", "rxd3-skew-ps");
        ksz9021_load_values_from_of(phydev, of_node, MII_KSZPHY_TX_DATA_PAD_SKEW, "txd0-skew-ps", "txd1-skew-ps", "txd2-skew-ps", "txd3-skew-ps");
    }

    return 0;
}

#define MII_KSZ9031RN_MMD_CTRL_REG     0x0d
#define MII_KSZ9031RN_MMD_REGDATA_REG  0x0e
#define OP_DATA                        1
#define KSZ9031_PS_TO_REG              60

/* Extended registers */
#define MII_KSZ9031RN_CONTROL_PAD_SKEW 4
#define MII_KSZ9031RN_RX_DATA_PAD_SKEW 5
#define MII_KSZ9031RN_TX_DATA_PAD_SKEW 6
#define MII_KSZ9031RN_CLK_PAD_SKEW     8

/**
 * @brief 通过 MMD 间接访问机制写入 KSZ9031 的扩展寄存器
 *
 * @details 依次向 MMD 控制寄存器写设备地址、向数据寄存器写寄存器号，再把
 *          (mode << 14) | dev_addr 写回控制寄存器以选定操作类型，最后写入
 *          数据。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] mode 操作模式（如 OP_DATA）
 * @param[in] dev_addr MMD 设备地址
 * @param[in] regnum 目标寄存器号
 * @param[in] val 待写入的 16 位值
 *
 * @return 返回最后一次写入的结果，负值表示失败
 */

static int ksz9031_extended_write(struct phy_device *phydev, uint8_t mode, uint32_t dev_addr, uint32_t regnum, uint16_t val)
{
    phy_write(phydev, MII_KSZ9031RN_MMD_CTRL_REG, dev_addr);
    phy_write(phydev, MII_KSZ9031RN_MMD_REGDATA_REG, regnum);
    phy_write(phydev, MII_KSZ9031RN_MMD_CTRL_REG, (mode << 14) | dev_addr);
    return phy_write(phydev, MII_KSZ9031RN_MMD_REGDATA_REG, val);
}

/**
 * @brief 通过 MMD 间接访问机制读取 KSZ9031 的扩展寄存器
 *
 * @details 与写操作相同，先写设备地址、寄存器号，再写入带模式的控制字选中
 *          目标，最后从 MMD 数据寄存器读出结果。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] mode 操作模式（如 OP_DATA）
 * @param[in] dev_addr MMD 设备地址
 * @param[in] regnum 目标寄存器号
 *
 * @return 读取到的寄存器值，负值表示失败
 */

static int ksz9031_extended_read(struct phy_device *phydev, uint8_t mode, uint32_t dev_addr, uint32_t regnum)
{
    phy_write(phydev, MII_KSZ9031RN_MMD_CTRL_REG, dev_addr);
    phy_write(phydev, MII_KSZ9031RN_MMD_REGDATA_REG, regnum);
    phy_write(phydev, MII_KSZ9031RN_MMD_CTRL_REG, (mode << 14) | dev_addr);
    return phy_read(phydev, MII_KSZ9031RN_MMD_REGDATA_REG);
}

/**
 * @brief 从设备树批量读取延时参数并写入 KSZ9031 扩展寄存器
 *
 * @details 逐个尝试读取 @p numfields 个属性并计数。全部缺失时返回 0；
 *          部分提供时读取寄存器现值作为基准，全部提供时基准为 0。字段宽度
 *          @p field_sz 为 4 时每位段 4 位（上限 0xf），为 5 时 5 位（上限
 *          0x1f）。对每个已提供的值除以 KSZ9031_PS_TO_REG、按上限截断后写入
 *          对应位段，其余位保持不变，最后写回寄存器。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] of_node 提供参数的设备树节点
 * @param[in] reg 目标扩展寄存器号
 * @param[in] field_sz 每个字段占用的位数（4 或 5）
 * @param[in] field 属性名数组
 * @param[in] numfields 属性个数
 *
 * @return 无需配置返回 0，否则返回扩展寄存器写入结果（负值表示失败）
 */

static int ksz9031_of_load_skew_values(
    struct phy_device *phydev, struct device_node *of_node, uint16_t reg, size_t field_sz, char *field[], uint8_t numfields)
{
#if 0
    int val[4] = {-1, -2, -3, -4};
#else
    uint32_t val[4] = {(uint32_t)-1, (uint32_t)-2, (uint32_t)-3, (uint32_t)-4};
#endif /* 0 */
    int      matches = 0;
    uint16_t mask;
    uint16_t maxval;
    uint16_t newval;
    int      i;

    for (i = 0; i < numfields; i++) {
        if (!of_property_read_u32(of_node, field[i], val + i)) {
            matches++;
        }
    }

    if (!matches) {
        return 0;
    }

    if (matches < numfields) {
        newval = ksz9031_extended_read(phydev, OP_DATA, 2, reg);
    } else {
        newval = 0;
    }

    maxval = (field_sz == 4) ? 0xf : 0x1f;

    for (i = 0; i < numfields; i++) {
        if (val[i] != (uint32_t) - (i + 1)) {
            mask = 0xffff;
            mask ^= maxval << (field_sz * i);
            newval = (newval & mask) | (((val[i] / KSZ9031_PS_TO_REG) & maxval) << (field_sz * i));
        }
    }

    return ksz9031_extended_write(phydev, OP_DATA, 2, reg, newval);
}

/**
 * @brief KSZ9031 的初始化：加载各组 pad skew 延时补偿
 *
 * @details 优先使用 PHY 自身的设备树节点，缺失时回退到父节点；随后依次
 *          配置时钟（2 项、5 位）、控制信号（2 项、4 位）、接收数据（4 项、
 *          4 位）与发送数据（4 项、4 位）的延时。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 恒返回 0（各属性读取失败均被忽略）
 */

static int ksz9031_config_init(struct phy_device *phydev)
{
    struct device      *dev              = &phydev->dev;
    struct device_node *of_node          = dev->of_node;
    char               *clock_skews[2]   = {"rxc-skew-ps", "txc-skew-ps"};
    char               *rx_data_skews[4] = {"rxd0-skew-ps", "rxd1-skew-ps", "rxd2-skew-ps", "rxd3-skew-ps"};
    char               *tx_data_skews[4] = {"txd0-skew-ps", "txd1-skew-ps", "txd2-skew-ps", "txd3-skew-ps"};
    char               *control_skews[2] = {"txen-skew-ps", "rxdv-skew-ps"};

    if (!of_node && dev->parent->of_node) {
        of_node = dev->parent->of_node;
    }

    if (of_node) {
        ksz9031_of_load_skew_values(phydev, of_node, MII_KSZ9031RN_CLK_PAD_SKEW, 5, clock_skews, 2);

        ksz9031_of_load_skew_values(phydev, of_node, MII_KSZ9031RN_CONTROL_PAD_SKEW, 4, control_skews, 2);

        ksz9031_of_load_skew_values(phydev, of_node, MII_KSZ9031RN_RX_DATA_PAD_SKEW, 4, rx_data_skews, 4);

        ksz9031_of_load_skew_values(phydev, of_node, MII_KSZ9031RN_TX_DATA_PAD_SKEW, 4, tx_data_skews, 4);
    }

    return 0;
}

#define KSZ8873MLL_GLOBAL_CONTROL_4        0x06
#define KSZ8873MLL_GLOBAL_CONTROL_4_DUPLEX (1 << 6)
#define KSZ8873MLL_GLOBAL_CONTROL_4_SPEED  (1 << 4)

/**
 * @brief 读取 KSZ8873MLL 交换机的链路、速率与双工状态
 *
 * @details 对全局控制寄存器 4 做一次哑读以刷新状态，再读一次解析：
 *          DUPLEX 位置位表示半双工，否则全双工；SPEED 位置位表示 10 Mbps，
 *          否则 100 Mbps。该型号不具备标准链路状态寄存器，因此固定把
 *          link 置 1，并清空 pause/asym_pause。
 *
 * @param[in,out] phydev 目标 PHY 设备，就地写入 link/speed/duplex 等字段
 *
 * @return 恒返回 0
 */

static int ksz8873mll_read_status(struct phy_device *phydev)
{
    int regval;

    /* dummy read */
    regval = phy_read(phydev, KSZ8873MLL_GLOBAL_CONTROL_4);

    regval = phy_read(phydev, KSZ8873MLL_GLOBAL_CONTROL_4);

    if (regval & KSZ8873MLL_GLOBAL_CONTROL_4_DUPLEX) {
        phydev->duplex = DUPLEX_HALF;
    } else {
        phydev->duplex = DUPLEX_FULL;
    }

    if (regval & KSZ8873MLL_GLOBAL_CONTROL_4_SPEED) {
        phydev->speed = SPEED_10;
    } else {
        phydev->speed = SPEED_100;
    }

    phydev->link  = 1;
    phydev->pause = phydev->asym_pause = 0;

    return 0;
}

/**
 * @brief KSZ8873MLL 的自协商配置钩子（空实现）
 *
 * @details 该交换机不支持标准自协商流程，直接返回成功。
 *
 * @param[in] phydev 目标 PHY 设备（未使用）
 *
 * @return 恒返回 0
 */

static int ksz8873mll_config_aneg(struct phy_device *phydev)
{
    return 0;
}

/**
 * @brief KSZ9021 的 MMD 间接读钩子，恒表示不支持
 *
 * @details KSZ9021 不支持标准 IEEE MMD 扩展寄存器，因此不做任何访问，
 *          直接返回 -1 告知调用者改用厂商私有方式。
 *
 * @param[in] phydev 目标 PHY 设备（未使用）
 * @param[in] ptrad PHY 地址（未使用）
 * @param[in] devnum MMD 设备号（未使用）
 * @param[in] regnum 寄存器号（未使用）
 *
 * @return 恒返回 -1
 */
static int ksz9021_rd_mmd_phyreg(struct phy_device *phydev, int ptrad, int devnum, int regnum)
{
    return -1;
}

/**
 * @brief KSZ9021 的 MMD 间接写钩子（空实现）
 *
 * @details KSZ9021 不支持标准 IEEE MMD 扩展寄存器，写操作被忽略。
 *
 * @param[in] phydev 目标 PHY 设备（未使用）
 * @param[in] ptrad PHY 地址（未使用）
 * @param[in] devnum MMD 设备号（未使用）
 * @param[in] regnum 寄存器号（未使用）
 * @param[in] val 待写入值（未使用）
 */
static void ksz9021_wr_mmd_phyreg(struct phy_device *phydev, int ptrad, int devnum, int regnum, uint32_t val) {}

/**
 * @brief KSZ8021/KSZ8031 的探测钩子：根据 RMII 参考时钟频率设置标志
 *
 * @details 获取名为 @c rmii-ref 的时钟；若获取成功，读取频率并判定：
 *          24.5~25.5 MHz 置 MICREL_PHY_25MHZ_CLK，49.5~50.5 MHz 置
 *          MICREL_PHY_50MHZ_CLK，超出范围打印错误并返回 -EINVAL。
 *          时钟获取失败（含不存在）时不报错，直接返回成功。
 *
 * @param[in,out] phydev 目标 PHY 设备，可能更新 dev_flags
 *
 * @return 成功返回 0，时钟频率不在支持范围返回 -EINVAL
 */

static int ksz8021_probe(struct phy_device *phydev)
{
    struct clk *clk;

    clk = devm_clock_get(&phydev->dev, "rmii-ref");

    if (!IS_ERR(clk)) {
        uint64_t rate = clock_get_rate(clk);

        if (rate > 24500000 && rate < 25500000) {
            phydev->dev_flags |= MICREL_PHY_25MHZ_CLK;
        } else if (rate > 49500000 && rate < 50500000) {
            phydev->dev_flags |= MICREL_PHY_50MHZ_CLK;
        } else {
            dev_err(&phydev->dev, "Clock rate out of range: %ld\n", rate);
            return -EINVAL;
        }
    }

    return 0;
}

static struct phy_driver ksphy_driver[] = {
    {
     .phy_id        = PHY_ID_KS8737,
     .phy_id_mask   = 0x00fffff0,
     .name          = "Micrel KS8737",
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = ks8737_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8021,
     .phy_id_mask   = 0x00ffffff,
     .name          = "Micrel KSZ8021 or KSZ8031",
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause | SUPPORTED_Asym_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .probe         = ksz8021_probe,
     .config_init   = ksz8021_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8031,
     .phy_id_mask   = 0x00ffffff,
     .name          = "Micrel KSZ8031",
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause | SUPPORTED_Asym_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .probe         = ksz8021_probe,
     .config_init   = ksz8021_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8041,
     .phy_id_mask   = 0x00fffff0,
     .name          = "Micrel KSZ8041",
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause | SUPPORTED_Asym_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init_led8041,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8041RNLI,
     .phy_id_mask   = 0x00fffff0,
     .name          = "Micrel KSZ8041RNLI",
     .features      = PHY_BASIC_FEATURES | SUPPORTED_Pause | SUPPORTED_Asym_Pause,
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init_led8041,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8051,
     .phy_id_mask   = 0x00fffff0,
     .name          = "Micrel KSZ8051",
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause | SUPPORTED_Asym_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = ks8051_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8001,
     .name          = "Micrel KSZ8001 or KS8721",
     .phy_id_mask   = 0x00ffffff,
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init_led8041,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8081,
     .name          = "Micrel KSZ8081 or KSZ8091",
     .phy_id_mask   = 0x00fffff0,
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ8061,
     .name          = "Micrel KSZ8061",
     .phy_id_mask   = 0x00fffff0,
     .features      = (PHY_BASIC_FEATURES | SUPPORTED_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = kszphy_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = kszphy_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE,},
#endif /* 0 */
     },
    {
     .phy_id             = PHY_ID_KSZ9021,
     .phy_id_mask        = 0x000ffffe,
     .name               = "Micrel KSZ9021 Gigabit PHY",
     .features           = (PHY_GBIT_FEATURES | SUPPORTED_Pause),
     .flags              = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init        = ksz9021_config_init,
     .config_aneg        = genphy_config_aneg,
     .read_status        = genphy_read_status,
     .ack_interrupt      = kszphy_ack_interrupt,
     .config_intr        = ksz9021_config_intr,
     .suspend            = genphy_suspend,
     .resume             = genphy_resume,
     .read_mmd_indirect  = ksz9021_rd_mmd_phyreg,
     .write_mmd_indirect = ksz9021_wr_mmd_phyreg,
#if 0
        .driver     = { .owner = THIS_MODULE, },
#endif /* 0 */
     },
    {
     .phy_id        = PHY_ID_KSZ9031,
     .phy_id_mask   = 0x00fffff0,
     .name          = "Micrel KSZ9031 Gigabit PHY",
     .features      = (PHY_GBIT_FEATURES | SUPPORTED_Pause),
     .flags         = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init   = ksz9031_config_init,
     .config_aneg   = genphy_config_aneg,
     .read_status   = genphy_read_status,
     .ack_interrupt = kszphy_ack_interrupt,
     .config_intr   = ksz9021_config_intr,
     .suspend       = genphy_suspend,
     .resume        = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE, },
#endif /* 0 */
     },
    {
     .phy_id      = PHY_ID_KSZ8873MLL,
     .phy_id_mask = 0x00fffff0,
     .name        = "Micrel KSZ8873MLL Switch",
     .features    = (SUPPORTED_Pause | SUPPORTED_Asym_Pause),
     .flags       = PHY_HAS_MAGICANEG,
     .config_init = kszphy_config_init,
     .config_aneg = ksz8873mll_config_aneg,
     .read_status = ksz8873mll_read_status,
     .suspend     = genphy_suspend,
     .resume      = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE, },
#endif /* 0 */
     },
    {
     .phy_id      = PHY_ID_KSZ886X,
     .phy_id_mask = 0x00fffff0,
     .name        = "Micrel KSZ886X Switch",
     .features    = (PHY_BASIC_FEATURES | SUPPORTED_Pause),
     .flags       = PHY_HAS_MAGICANEG | PHY_HAS_INTERRUPT,
     .config_init = kszphy_config_init,
     .config_aneg = genphy_config_aneg,
     .read_status = genphy_read_status,
     .suspend     = genphy_suspend,
     .resume      = genphy_resume,
#if 0
        .driver     = { .owner = THIS_MODULE, },
#endif /* 0 */
     }
};

/**
 * @brief 模块初始化入口，注册全部 Micrel PHY 驱动
 *
 * @details 把 ksphy_driver 数组中的驱动一次性注册到 PHY 驱动框架。
 *
 * @return 注册结果，0 表示成功
 */

static int __init ksphy_init(void)
{
    return phy_drivers_register(ksphy_driver, ARRAY_SIZE(ksphy_driver));
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit ksphy_exit(void)
{
    phy_drivers_unregister(ksphy_driver, ARRAY_SIZE(ksphy_driver));
}

#if 0
module_init(ksphy_init);
module_exit(ksphy_exit);

MODULE_DESCRIPTION("Micrel PHY driver");
MODULE_AUTHOR("David J. Choi");
MODULE_LICENSE("GPL");
#else
VMM_DECLARE_MODULE("Micrel PHY driver", "Jimmy Durand Wesolowski", "GPL", (VMM_NET_CLASS_IPRIORITY + 1), ksphy_init, ksphy_exit);
#endif /* 0 */

static struct mdio_device_id __maybe_unused micrel_tbl[] = {
    {PHY_ID_KSZ9021, 0x000ffffe},
    {PHY_ID_KSZ9031, 0x00fffff0},
    {PHY_ID_KSZ8001, 0x00ffffff},
    {PHY_ID_KS8737, 0x00fffff0},
    {PHY_ID_KSZ8021, 0x00ffffff},
    {PHY_ID_KSZ8031, 0x00ffffff},
    {PHY_ID_KSZ8041, 0x00fffff0},
    {PHY_ID_KSZ8051, 0x00fffff0},
    {PHY_ID_KSZ8061, 0x00fffff0},
    {PHY_ID_KSZ8081, 0x00fffff0},
    {PHY_ID_KSZ8873MLL, 0x00fffff0},
    {PHY_ID_KSZ886X, 0x00fffff0},
    {}
};

MODULE_DEVICE_TABLE(mdio, micrel_tbl);
