/**
 * @file drivers/include/linux/mdio.h
 * @brief 中文简要说明
 */
/*
 * linux/mdio.h: definitions for MDIO (clause 45) transceivers
 * Copyright 2006-2009 Solarflare Communications Inc.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation, incorporated herein by reference.
 */
#ifndef __LINUX_MDIO_H__
#define __LINUX_MDIO_H__

#include <uapi/linux/mdio.h>

/**
 * @brief 判断 phy_id 编码的是否为 Clause 45 端口/器件地址
 *
 * 要求 C45 标志置位，且除标志位、PRTAD、DEVAD 三个字段外没有多余位置位，
 * 以此区分 C22 的纯 PHY 地址编码。
 *
 * @param[in] phy_id 待判定的 phy_id
 * @return 是合法的 C45 编码返回真
 */
static inline bool mdio_phy_id_is_c45(int phy_id)
{
    return (phy_id & MDIO_PHY_ID_C45) && !(phy_id & ~MDIO_PHY_ID_C45_MASK);
}

/**
 * @brief 从 phy_id 中取出 MDIO 端口地址（PRTAD）
 *
 * 字段位于第 5 至第 9 位，取出时右移 5 位。
 *
 * @param[in] phy_id C45 编码的 phy_id
 * @return 端口地址（0..31）
 */
static inline uint16_t mdio_phy_id_prtad(int phy_id)
{
    return (phy_id & MDIO_PHY_ID_PRTAD) >> 5;
}

/**
 * @brief 从 phy_id 中取出 MDIO 器件地址（DEVAD）
 *
 * 字段位于最低 5 位，直接掩码即可。
 *
 * @param[in] phy_id C45 编码的 phy_id
 * @return 器件地址（0..31）
 */
static inline uint16_t mdio_phy_id_devad(int phy_id)
{
    return phy_id & MDIO_PHY_ID_DEVAD;
}

/**
 * @brief Ethernet controller MDIO interface
 *
 * - prtad：PRTAD of the PHY (%MDIO_PRTAD_NONE if not present/unknown)
 * - mmds：Mask of MMDs expected to be present in the PHY.  This must be
 *  non-zero unless prtad = %MDIO_PRTAD_NONE.
 * - mode_support：MDIO modes supported.  If %MDIO_SUPPORTS_C22 is set then
 *  MII register access will be passed through with devad =
 *  %MDIO_DEVAD_NONE.  If %MDIO_EMULATE_C22 is set then access to
 *  commonly used clause 22 registers will be translated into
 *  clause 45 registers.
 * - dev：Net device structure
 * - mdio_read：Register read function; returns value or negative error code
 * - mdio_write：Register write function; returns 0 or negative error code
 */
struct mdio_if_info {
    int      prtad;
    uint32_t mmds;
    unsigned mode_support;

    struct net_device *dev;
    int (*mdio_read)(struct net_device *dev, int prtad, int devad, uint16_t addr);
    int (*mdio_write)(struct net_device *dev, int prtad, int devad, uint16_t addr, uint16_t val);
};

#define MDIO_PRTAD_NONE   (-1)
#define MDIO_DEVAD_NONE   (-1)
#define MDIO_SUPPORTS_C22 1
#define MDIO_SUPPORTS_C45 2
#define MDIO_EMULATE_C22  4

struct ethtool_cmd;
struct ethtool_pauseparam;
extern int  mdio45_probe(struct mdio_if_info *mdio, int prtad);
extern int  mdio_set_flag(const struct mdio_if_info *mdio, int prtad, int devad, uint16_t addr, int mask, bool sense);
extern int  mdio45_links_ok(const struct mdio_if_info *mdio, uint32_t mmds);
extern int  mdio45_nway_restart(const struct mdio_if_info *mdio);
extern void mdio45_ethtool_gset_npage(const struct mdio_if_info *mdio, struct ethtool_cmd *ecmd, uint32_t npage_adv, uint32_t npage_lpa);
extern void mdio45_ethtool_spauseparam_an(const struct mdio_if_info *mdio, const struct ethtool_pauseparam *ecmd);

/**
 * @brief get settings for ETHTOOL_GSET
 *
 * - mdio：MDIO interface
 * - ecmd：Ethtool request structure
 *
 * Since the CSRs for auto-negotiation using next pages are not fully
 * standardised, this function does not attempt to decode them.  Use
 * mdio45_ethtool_gset_npage() to specify advertisement bits from next
 * pages.
 */
static inline void mdio45_ethtool_gset(const struct mdio_if_info *mdio, struct ethtool_cmd *ecmd)
{
    mdio45_ethtool_gset_npage(mdio, ecmd, 0, 0);
}

extern int mdio_mii_ioctl(const struct mdio_if_info *mdio, struct mii_ioctl_data *mii_data, int cmd);

/**
 * mmd_eee_cap_to_ethtool_sup_t
 * - eee_cap：value of the MMD EEE Capability register
 *
 * A small helper function that translates MMD EEE Capability (3.20) bits
 * to ethtool supported settings.
 */
/**
 * @brief 把 MMD EEE 能力寄存器（3.20）翻译成 ethtool 支持能力位
 *
 * 逐位映射 100BASE-TX、1000BASE-T、10GBASE-T、1000BASE-KX、
 * 10GBASE-KX4 与 10GBASE-KR；未识别的位被忽略。
 *
 * @param[in] eee_cap MMD EEE 能力寄存器原值
 * @return `SUPPORTED_*` 位掩码，无任何位置位时返回 0
 */
static inline uint32_t mmd_eee_cap_to_ethtool_sup_t(uint16_t eee_cap)
{
    uint32_t supported = 0;

    if (eee_cap & MDIO_EEE_100TX) {
        supported |= SUPPORTED_100baseT_Full;
    }

    if (eee_cap & MDIO_EEE_1000T) {
        supported |= SUPPORTED_1000baseT_Full;
    }

    if (eee_cap & MDIO_EEE_10GT) {
        supported |= SUPPORTED_10000baseT_Full;
    }

    if (eee_cap & MDIO_EEE_1000KX) {
        supported |= SUPPORTED_1000baseKX_Full;
    }

    if (eee_cap & MDIO_EEE_10GKX4) {
        supported |= SUPPORTED_10000baseKX4_Full;
    }

    if (eee_cap & MDIO_EEE_10GKR) {
        supported |= SUPPORTED_10000baseKR_Full;
    }

    return supported;
}

/**
 * mmd_eee_adv_to_ethtool_adv_t
 * - eee_adv：value of the MMD EEE Advertisement/Link Partner Ability registers
 *
 * A small helper function that translates the MMD EEE Advertisment (7.60)
 * and MMD EEE Link Partner Ability (7.61) bits to ethtool advertisement
 * settings.
 */
/**
 * @brief 把 MMD EEE 通告/对端能力寄存器（7.60/7.61）翻译成 ethtool 通告位
 *
 * 与能力寄存器使用同一套位定义，输出改为 `ADVERTISED_*` 掩码。
 *
 * @param[in] eee_adv MMD EEE 通告或对端能力寄存器原值
 * @return `ADVERTISED_*` 位掩码，无任何位置位时返回 0
 */
static inline uint32_t mmd_eee_adv_to_ethtool_adv_t(uint16_t eee_adv)
{
    uint32_t adv = 0;

    if (eee_adv & MDIO_EEE_100TX) {
        adv |= ADVERTISED_100baseT_Full;
    }

    if (eee_adv & MDIO_EEE_1000T) {
        adv |= ADVERTISED_1000baseT_Full;
    }

    if (eee_adv & MDIO_EEE_10GT) {
        adv |= ADVERTISED_10000baseT_Full;
    }

    if (eee_adv & MDIO_EEE_1000KX) {
        adv |= ADVERTISED_1000baseKX_Full;
    }

    if (eee_adv & MDIO_EEE_10GKX4) {
        adv |= ADVERTISED_10000baseKX4_Full;
    }

    if (eee_adv & MDIO_EEE_10GKR) {
        adv |= ADVERTISED_10000baseKR_Full;
    }

    return adv;
}

/**
 * ethtool_adv_to_mmd_eee_adv_t
 * - adv：the ethtool advertisement settings
 *
 * A small helper function that translates ethtool advertisement settings
 * to EEE advertisements for the MMD EEE Advertisement (7.60) and
 * MMD EEE Link Partner Ability (7.61) registers.
 */
/**
 * @brief 把 ethtool 通告位反向翻译成 MMD EEE 通告寄存器值
 *
 * 只处理 100BASE-TX、1000BASE-T、10GBASE-T、1000BASE-KX、10GBASE-KX4
 * 与 10GBASE-KR 六种能力，其余通告位被丢弃。
 *
 * @param[in] adv ethtool 的 `ADVERTISED_*` 掩码
 * @return MMD EEE 通告寄存器值，无匹配位时返回 0
 */
static inline uint16_t ethtool_adv_to_mmd_eee_adv_t(uint32_t adv)
{
    uint16_t reg = 0;

    if (adv & ADVERTISED_100baseT_Full) {
        reg |= MDIO_EEE_100TX;
    }

    if (adv & ADVERTISED_1000baseT_Full) {
        reg |= MDIO_EEE_1000T;
    }

    if (adv & ADVERTISED_10000baseT_Full) {
        reg |= MDIO_EEE_10GT;
    }

    if (adv & ADVERTISED_1000baseKX_Full) {
        reg |= MDIO_EEE_1000KX;
    }

    if (adv & ADVERTISED_10000baseKX4_Full) {
        reg |= MDIO_EEE_10GKX4;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (adv & ADVERTISED_10000baseKR_Full) {
        reg |= MDIO_EEE_10GKR;
    }

    return reg;
}

#endif /* __LINUX_MDIO_H__ */
