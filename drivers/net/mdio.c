/**
 * @file drivers/net/mdio.c
 * @brief 中文简要说明
 */
/*
 * mdio.c: Generic support for MDIO-compatible transceivers
 * Copyright 2006-2009 Solarflare Communications Inc.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 as published
 * by the Free Software Foundation, incorporated herein by reference.
 */

#include <linux/kernel.h>
// #include <linux/capability.h>
#include <linux/errno.h>
#include <linux/ethtool.h>
#include <linux/mdio.h>
#include <linux/module.h>

#if 0
MODULE_DESCRIPTION("Generic support for MDIO-compatible transceivers");
MODULE_AUTHOR("Copyright 2006-2009 Solarflare Communications Inc.");
MODULE_LICENSE("GPL");
#endif

/**
 * @brief 探测指定地址上是否存在 MDIO（Clause 45）设备并记录其 MMD 能力
 *
 * @details 依次访问 MMD 1~5，读取 STAT2 并要求 DEVPRST 字段匹配约定值；
 *          命中后再读 DEVS1/DEVS2 取得该设备支持的 MMD 位图。任一寄存器
 *          读取失败或特征不匹配即尝试下一个 MMD。成功后把 PHY 地址写入
 *          @c mdio->prtad，把 @c DEVS1 | (DEVS2 << 16) 写入 @c mdio->mmds。
 *
 * @param[in,out] mdio MDIO 接口描述，成功时写入 prtad 与 mmds
 * @param[in] prtad 期望的 PHY 地址
 *
 * @return 探测成功返回 0，五个 MMD 均不匹配返回 -ENODEV
 */
int mdio45_probe(struct mdio_if_info *mdio, int prtad)
{
    int mmd, stat2, devs1, devs2;

    /* Assume PHY must have at least one of PMA/PMD, WIS, PCS, PHY
     * XS or DTE XS; give up if none is present. */
    for (mmd = 1; mmd <= 5; mmd++) {
        /* Is this MMD present? */
        stat2 = mdio->mdio_read(mdio->dev, prtad, mmd, MDIO_STAT2);

        if (stat2 < 0 || (stat2 & MDIO_STAT2_DEVPRST) != MDIO_STAT2_DEVPRST_VAL) {
            continue;
        }

        /* It should tell us about all the other MMDs */
        devs1 = mdio->mdio_read(mdio->dev, prtad, mmd, MDIO_DEVS1);
        devs2 = mdio->mdio_read(mdio->dev, prtad, mmd, MDIO_DEVS2);

        if (devs1 < 0 || devs2 < 0) {
            continue;
        }

        mdio->prtad = prtad;
        mdio->mmds  = devs1 | (devs2 << 16);
        return 0;
    }

    return -ENODEV;
}

EXPORT_SYMBOL(mdio45_probe);

/**
 * @brief 置位或清除 MDIO 寄存器中的单个标志位（带去抖）
 *
 * @details 先读取寄存器原值，读失败直接返回该负错误码；再按 @p sense 用
 *          @p mask 置位或清除，若新值与旧值相同则不产生写操作，否则写回并
 *          返回写操作的结果。
 *
 * @param[in] mdio MDIO 接口
 * @param[in] prtad PHY 地址
 * @param[in] devad MMD 地址
 * @param[in] addr 寄存器地址
 * @param[in] mask 标志位掩码，通常只含一个比特
 * @param[in] sense 为 true 置位，为 false 清除
 *
 * @return 成功（含无需写入）返回 0，读或写失败返回负错误码
 */
int mdio_set_flag(const struct mdio_if_info *mdio, int prtad, int devad, uint16_t addr, int mask, bool sense)
{
    int old_val = mdio->mdio_read(mdio->dev, prtad, devad, addr);
    int new_val;

    if (old_val < 0) {
        return old_val;
    }

    if (sense) {
        new_val = old_val | mask;
    } else {
        new_val = old_val & ~mask;
    }

    if (old_val == new_val) {
        return 0;
    }

    return mdio->mdio_write(mdio->dev, prtad, devad, addr, new_val);
}

EXPORT_SYMBOL(mdio_set_flag);

/**
 * @brief 检查 Clause 45 PHY 的链路与故障状态是否正常
 *
 * @details 当 @p mmd_mask 为 0 时，改用 PHYXS 的 STAT2 判断：读成功且没有
 *          RXFAULT 位即认为链路正常。否则遍历掩码中的每个 MMD：先读 STAT1
 *          （对 PMAPMD/PCS/PHYXS/DTEXS 再读 STAT2）以清除锁存的状态与故障位，
 *          然后重新读 STAT1，要求 LSTATUS 置位且 FAULT 清零，任一 MMD 不满足
 *          立即返回失败。
 *
 * @param[in] mdio MDIO 接口
 * @param[in] mmd_mask 需要检查的 MMD 位图，通常取 mdio->mmds
 *
 * @return 链路正常返回 1，否则返回 0
 */
int mdio45_links_ok(const struct mdio_if_info *mdio, uint32_t mmd_mask)
{
    int devad, reg;

    if (!mmd_mask) {
        /* Use absence of XGMII faults in lieu of link state */
        reg = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PHYXS, MDIO_STAT2);
        return reg >= 0 && !(reg & MDIO_STAT2_RXFAULT);
    }

    for (devad = 0; mmd_mask; devad++) {
        if (mmd_mask & (1 << devad)) {
            mmd_mask &= ~(1 << devad);

            /* Reset the latched status and fault flags */
            mdio->mdio_read(mdio->dev, mdio->prtad, devad, MDIO_STAT1);

            if (devad == MDIO_MMD_PMAPMD || devad == MDIO_MMD_PCS || devad == MDIO_MMD_PHYXS || devad == MDIO_MMD_DTEXS) {
                mdio->mdio_read(mdio->dev, mdio->prtad, devad, MDIO_STAT2);
            }

            /* Check the current status and fault flags */
            reg = mdio->mdio_read(mdio->dev, mdio->prtad, devad, MDIO_STAT1);

            if (reg < 0 || (reg & (MDIO_STAT1_FAULT | MDIO_STAT1_LSTATUS)) != MDIO_STAT1_LSTATUS) {
                return false;
            }
        }
    }

    return true;
}

EXPORT_SYMBOL(mdio45_links_ok);

/**
 * @brief 重启 Clause 45 设备的自协商
 *
 * @details 若接口未声明 AN MMD 则不支持该操作；否则在 AN 的 CTRL1 中置位
 *          RESTART 标志触发自协商重启。
 *
 * @param[in] mdio MDIO 接口
 *
 * @return 成功返回 0，设备不支持自协商返回 -EOPNOTSUPP
 *
 * @note 属代码现状，本批仅登记不改：未检查 mdio_set_flag 的返回值，
 *       寄存器写失败时仍返回 0。
 */
int mdio45_nway_restart(const struct mdio_if_info *mdio)
{
    if (!(mdio->mmds & MDIO_DEVS_AN)) {
        return -EOPNOTSUPP;
    }

    mdio_set_flag(mdio, mdio->prtad, MDIO_MMD_AN, MDIO_CTRL1, MDIO_AN_CTRL1_RESTART, true);
    return 0;
}

EXPORT_SYMBOL(mdio45_nway_restart);

/**
 * @brief 把 AN MMD 寄存器中的自协商能力位翻译为 ethtool 广告位图
 *
 * @details 读取 AN MMD 的指定寄存器，逐位检查 10/100 Mbps 半双工、全双工
 *          以及 Pause/Asym Pause 广告位，拼装成 ADVERTISED_* 掩码返回。
 *
 * @param[in] mdio MDIO 接口
 * @param[in] addr AN MMD 内的寄存器地址（如 MDIO_AN_ADVERTISE、MDIO_AN_LPA）
 *
 * @return 由 ADVERTISED_* 位或运算得到的掩码
 *
 * @note 属代码现状，本批仅登记不改：未判断 mdio_read 的负返回值，
 *       读取失败时所有位判断都会成立，从而错误地报告支持全部模式。
 */

static uint32_t mdio45_get_an(const struct mdio_if_info *mdio, uint16_t addr)
{
    uint32_t result = 0;
    int      reg;

    reg = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_AN, addr);

    if (reg & ADVERTISE_10HALF) {
        result |= ADVERTISED_10baseT_Half;
    }

    if (reg & ADVERTISE_10FULL) {
        result |= ADVERTISED_10baseT_Full;
    }

    if (reg & ADVERTISE_100HALF) {
        result |= ADVERTISED_100baseT_Half;
    }

    if (reg & ADVERTISE_100FULL) {
        result |= ADVERTISED_100baseT_Full;
    }

    if (reg & ADVERTISE_PAUSE_CAP) {
        result |= ADVERTISED_Pause;
    }

    if (reg & ADVERTISE_PAUSE_ASYM) {
        result |= ADVERTISED_Asym_Pause;
    }

    return result;
}

/**
 * @brief 读取 Clause 45 PHY 的链路设置并填充 ethtool 命令结构
 *
 * @details 先填写收发器类型、PHY 地址与 MDIO 支持模式，再读 PMAPMD 的 CTRL2
 *          判定端口类型：双绞线按 SPEED 寄存器补充支持的速率，背板按异常表
 *          与 FEC 能力补充，其余模式一律按光口处理。若设备带 AN MMD，则读
 *          AN CTRL1 决定自协商开关，开启时把本端广告、下一页面广告合并进
 *          advertising；随后读 AN STAT1，协商完成时以本端与对端广告的交集
 *          选择最高速率与双工，否则退化为本端广告模式；自协商关闭时直接由
 *          PMAPMD CTRL1 推算强制速率与双工。最后写入速率，并对 10GBASE-T
 *          读取 SWAPPOL 填充 MDI/MDI-X 状态。
 *
 * @param[in] mdio MDIO 接口
 * @param[out] ecmd ethtool 命令结构，调用前须已清零
 * @param[in] npage_adv 本端在下一页面中广告的模式
 * @param[in] npage_lpa 对端在下一页面中广告的模式
 */
void mdio45_ethtool_gset_npage(const struct mdio_if_info *mdio, struct ethtool_cmd *ecmd, uint32_t npage_adv, uint32_t npage_lpa)
{
    int      reg;
    uint32_t speed;

#if 0
    BUILD_BUG_ON(MDIO_SUPPORTS_C22 != ETH_MDIO_SUPPORTS_C22);
    BUILD_BUG_ON(MDIO_SUPPORTS_C45 != ETH_MDIO_SUPPORTS_C45);
#endif

    ecmd->transceiver  = XCVR_INTERNAL;
    ecmd->phy_address  = mdio->prtad;
    ecmd->mdio_support = mdio->mode_support & (MDIO_SUPPORTS_C45 | MDIO_SUPPORTS_C22);

    reg                = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_CTRL2);

    switch (reg & MDIO_PMA_CTRL2_TYPE) {
        case MDIO_PMA_CTRL2_10GBT:
        case MDIO_PMA_CTRL2_1000BT:
        case MDIO_PMA_CTRL2_100BTX:
        case MDIO_PMA_CTRL2_10BT:
            ecmd->port      = PORT_TP;
            ecmd->supported = SUPPORTED_TP;
            reg             = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_SPEED);

            if (reg & MDIO_SPEED_10G) {
                ecmd->supported |= SUPPORTED_10000baseT_Full;
            }

            if (reg & MDIO_PMA_SPEED_1000) {
                ecmd->supported |= (SUPPORTED_1000baseT_Full | SUPPORTED_1000baseT_Half);
            }

            if (reg & MDIO_PMA_SPEED_100) {
                ecmd->supported |= (SUPPORTED_100baseT_Full | SUPPORTED_100baseT_Half);
            }

            if (reg & MDIO_PMA_SPEED_10) {
                ecmd->supported |= (SUPPORTED_10baseT_Full | SUPPORTED_10baseT_Half);
            }

            ecmd->advertising = ADVERTISED_TP;
            break;

        case MDIO_PMA_CTRL2_10GBCX4:
            ecmd->port        = PORT_OTHER;
            ecmd->supported   = 0;
            ecmd->advertising = 0;
            break;

        case MDIO_PMA_CTRL2_10GBKX4:
        case MDIO_PMA_CTRL2_10GBKR:
        case MDIO_PMA_CTRL2_1000BKX:
            ecmd->port      = PORT_OTHER;
            ecmd->supported = SUPPORTED_Backplane;
            reg             = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_PMA_EXCEPTION_TABLE);

            if (reg & MDIO_PMA_EXCEPTION_TABLE_10GBKX4) {
                ecmd->supported |= SUPPORTED_10000baseKX4_Full;
            }

            if (reg & MDIO_PMA_EXCEPTION_TABLE_10GBKR) {
                ecmd->supported |= SUPPORTED_10000baseKR_Full;
            }

            if (reg & MDIO_PMA_EXCEPTION_TABLE_1000BKX) {
                ecmd->supported |= SUPPORTED_1000baseKX_Full;
            }

            reg = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_PMA_10GBR_FECABLE);

            if (reg & MDIO_PMA_10GBR_FECABLE_ABLE) {
                ecmd->supported |= SUPPORTED_10000baseR_FEC;
            }

            ecmd->advertising = ADVERTISED_Backplane;
            break;

        /* All the other defined modes are flavours of optical */
        default:
            ecmd->port        = PORT_FIBRE;
            ecmd->supported   = SUPPORTED_FIBRE;
            ecmd->advertising = ADVERTISED_FIBRE;
            break;
    }

    if (mdio->mmds & MDIO_DEVS_AN) {
        ecmd->supported |= SUPPORTED_Autoneg;
        reg = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_AN, MDIO_CTRL1);

        if (reg & MDIO_AN_CTRL1_ENABLE) {
            ecmd->autoneg = AUTONEG_ENABLE;
            ecmd->advertising |= ADVERTISED_Autoneg | mdio45_get_an(mdio, MDIO_AN_ADVERTISE) | npage_adv;
        } else {
            ecmd->autoneg = AUTONEG_DISABLE;
        }
    } else {
        ecmd->autoneg = AUTONEG_DISABLE;
    }

    if (ecmd->autoneg) {
        uint32_t modes   = 0;
        int      an_stat = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_AN, MDIO_STAT1);

        /* If AN is complete and successful, report best common
         * mode, otherwise report best advertised mode. */
        if (an_stat & MDIO_AN_STAT1_COMPLETE) {
            ecmd->lp_advertising = mdio45_get_an(mdio, MDIO_AN_LPA) | npage_lpa;

            if (an_stat & MDIO_AN_STAT1_LPABLE) {
                ecmd->lp_advertising |= ADVERTISED_Autoneg;
            }

            modes = ecmd->advertising & ecmd->lp_advertising;
        }

        if ((modes & ~ADVERTISED_Autoneg) == 0) {
            modes = ecmd->advertising;
        }

        if (modes & (ADVERTISED_10000baseT_Full | ADVERTISED_10000baseKX4_Full | ADVERTISED_10000baseKR_Full)) {
            speed        = SPEED_10000;
            ecmd->duplex = DUPLEX_FULL;
        } else if (modes & (ADVERTISED_1000baseT_Full | ADVERTISED_1000baseT_Half | ADVERTISED_1000baseKX_Full)) {
            speed        = SPEED_1000;
            ecmd->duplex = !(modes & ADVERTISED_1000baseT_Half);
        } else if (modes & (ADVERTISED_100baseT_Full | ADVERTISED_100baseT_Half)) {
            speed        = SPEED_100;
            ecmd->duplex = !!(modes & ADVERTISED_100baseT_Full);
        } else {
            speed        = SPEED_10;
            ecmd->duplex = !!(modes & ADVERTISED_10baseT_Full);
        }
    } else {
        /* Report forced settings */
        reg          = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_CTRL1);
        speed        = (((reg & MDIO_PMA_CTRL1_SPEED1000) ? 100 : 1) * ((reg & MDIO_PMA_CTRL1_SPEED100) ? 100 : 10));
        ecmd->duplex = (reg & MDIO_CTRL1_FULLDPLX || speed == SPEED_10000);
    }

    ethtool_cmd_speed_set(ecmd, speed);

    /* 10GBASE-T MDI/MDI-X */
    if (ecmd->port == PORT_TP && (ethtool_cmd_speed(ecmd) == SPEED_10000)) {
        switch (mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_PMAPMD, MDIO_PMA_10GBT_SWAPPOL)) {
            case MDIO_PMA_10GBT_SWAPPOL_ABNX | MDIO_PMA_10GBT_SWAPPOL_CDNX:
                ecmd->eth_tp_mdix = ETH_TP_MDI;
                break;

            case 0:
                ecmd->eth_tp_mdix = ETH_TP_MDI_X;
                break;

            default:
                /* It's complicated... */
                ecmd->eth_tp_mdix = ETH_TP_MDI_INVALID;
                break;
        }
    }
}

EXPORT_SYMBOL(mdio45_ethtool_gset_npage);

/**
 * @brief 按 ethtool 请求调整自协商流控广告
 *
 * @details 假定设备带有 AN MMD（否则触发 WARN_ON）。读取 AN ADVERTISE 原值，
 *          把 Pause/Asym Pause 位替换为按 @c rx_pause/@c tx_pause 计算出的
 *          流控编码；仅当广告值发生变化时才写回寄存器并重启自协商。
 *
 * @param[in] mdio MDIO 接口
 * @param[in] ecmd 期望的暂停帧参数
 */
void mdio45_ethtool_spauseparam_an(const struct mdio_if_info *mdio, const struct ethtool_pauseparam *ecmd)
{
    int adv, old_adv;

    WARN_ON(!(mdio->mmds & MDIO_DEVS_AN));

    old_adv = mdio->mdio_read(mdio->dev, mdio->prtad, MDIO_MMD_AN, MDIO_AN_ADVERTISE);
    adv =
        ((old_adv & ~(ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM)) |
         mii_advertise_flowctrl((ecmd->rx_pause ? FLOW_CTRL_RX : 0) | (ecmd->tx_pause ? FLOW_CTRL_TX : 0)));

    if (adv != old_adv) {
        mdio->mdio_write(mdio->dev, mdio->prtad, MDIO_MMD_AN, MDIO_AN_ADVERTISE, adv);
        mdio45_nway_restart(mdio);
    }
}

EXPORT_SYMBOL(mdio45_ethtool_spauseparam_an);

#if 0
/**
 * @brief MDIO（Clause 22/45）PHY 的 MII ioctl 接口
 *
 * @details 该函数整体位于 @c \#if 0 中，当前不参与编译。其逻辑为：把
 *          SIOCGMIIPHY 转换为 SIOCGMIIREG 并回填 PHY 地址，其余命令只接受
 *          SIOCGMIIREG/SIOCSMIIREG；再依据设备支持的 C45、C22 或模拟 C22
 *          模式解析 phy_id 得到 prtad/devad，模拟模式下还会把常用 MII 寄存器
 *          重映射到对应 MMD；最后执行读操作并回填 @c val_out，或执行写操作。
 *
 * @param[in] mdio MDIO 接口
 * @param[in,out] mii_data MII ioctl 数据，读操作时回填 val_out
 * @param[in] cmd ioctl 命令
 *
 * @return 成功返回 0，命令或地址不被支持时返回 -EOPNOTSUPP/-EINVAL，
 *         寄存器读写失败返回底层错误码
 */
int mdio_mii_ioctl(const struct mdio_if_info *mdio,
                   struct mii_ioctl_data *mii_data, int cmd)
{
    int prtad, devad;
    uint16_t addr = mii_data->reg_num;

    /* Validate/convert cmd to one of SIOC{G,S}MIIREG */
    switch (cmd) {
    case SIOCGMIIPHY:
        if (mdio->prtad == MDIO_PRTAD_NONE)
            return -EOPNOTSUPP;

        mii_data->phy_id = mdio->prtad;
        cmd = SIOCGMIIREG;
        break;

    case SIOCGMIIREG:
    case SIOCSMIIREG:
        break;

    default:
        return -EOPNOTSUPP;
    }

    /* Validate/convert phy_id */
    if ((mdio->mode_support & MDIO_SUPPORTS_C45) &&
            mdio_phy_id_is_c45(mii_data->phy_id)) {
        prtad = mdio_phy_id_prtad(mii_data->phy_id);
        devad = mdio_phy_id_devad(mii_data->phy_id);
    } else if ((mdio->mode_support & MDIO_SUPPORTS_C22) &&
               mii_data->phy_id < 0x20) {
        prtad = mii_data->phy_id;
        devad = MDIO_DEVAD_NONE;
        addr &= 0x1f;
    } else if ((mdio->mode_support & MDIO_EMULATE_C22) &&
               mdio->prtad != MDIO_PRTAD_NONE &&
               mii_data->phy_id == mdio->prtad) {
        /* Remap commonly-used MII registers. */
        prtad = mdio->prtad;

        switch (addr) {
        case MII_BMCR:
        case MII_BMSR:
        case MII_PHYSID1:
        case MII_PHYSID2:
            devad = __ffs(mdio->mmds);
            break;

        case MII_ADVERTISE:
        case MII_LPA:
            if (!(mdio->mmds & MDIO_DEVS_AN))
                return -EINVAL;

            devad = MDIO_MMD_AN;

            if (addr == MII_ADVERTISE)
                addr = MDIO_AN_ADVERTISE;
            else
                addr = MDIO_AN_LPA;

            break;

        default:
            return -EINVAL;
        }
    } else {
        return -EINVAL;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (cmd == SIOCGMIIREG) {
        int rc = mdio->mdio_read(mdio->dev, prtad, devad, addr);

        if (rc < 0)
            return rc;

        mii_data->val_out = rc;
        return 0;
    } else {
        return mdio->mdio_write(mdio->dev, prtad, devad, addr,
                                mii_data->val_in);
    }
}
EXPORT_SYMBOL(mdio_mii_ioctl);
#endif
