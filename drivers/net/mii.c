/**
 * @file drivers/net/mii.c
 * @brief 中文简要说明
 */
/*

    mii.c: MII interface library

    Maintained by Jeff Garzik <jgarzik@pobox.com>
    Copyright 2001,2002 Jeff Garzik

    Various code came from myson803.c and other files by
    Donald Becker.  Copyright:

        Written 1998-2002 by Donald Becker.

        This software may be used and distributed according
        to the terms of the GNU General Public License (GPL),
        incorporated herein by reference.  Drivers based on
        or derived from this code fall under the GPL and must
        retain the authorship, copyright and license notice.
        This file is not a complete program and may only be
        used when the entire operating system is licensed
        under the GPL.

        The author may be reached as becker@scyld.com, or C/O
        Scyld Computing Corporation
        410 Severn Ave., Suite 210
        Annapolis MD 21403


 */

#include <linux/ethtool.h>
#include <linux/kernel.h>
#include <linux/mii.h>
#include <linux/module.h>
#include <linux/netdevice.h>

/**
 * @brief 读取 MII 自协商寄存器并翻译为 ethtool 广告位图
 *
 * @details 通过 mii_if_info 注册的 mdio_read 读取指定寄存器，再交给
 *          mii_lpa_to_ethtool_lpa_t 转换成 ADVERTISED_* 掩码。
 *
 * @param[in] mii MII 接口信息
 * @param[in] addr MII 寄存器地址（如 MII_ADVERTISE、MII_LPA）
 *
 * @return 转换后的 ADVERTISED_* 位掩码
 *
 * @note 属代码现状，本批仅登记不改：未判断 mdio_read 的负返回值，
 *       读取失败时会被当作全 1 数据参与模式转换。
 */

static uint32_t mii_get_an(struct mii_if_info *mii, uint16_t addr)
{
    int advert;

    advert = mii->mdio_read(mii->dev, mii->phy_id, addr);

    return mii_lpa_to_ethtool_lpa_t(advert);
}

/**
 * @brief 读取 MII PHY 的连接设置并填充 ethtool 命令结构
 *
 * @details 先按固定能力（10/100 Mbps 全半双工、自协商、双绞线、MII）填写
 *          supported，若支持 GMII 再补充 1000 Mbps 两种双工；随后读取 BMCR、
 *          BMSR 以及（GMII 时的）CTRL1000、STAT1000。BMCR 开启自协商时，
 *          合并本端广告、千兆广告，并在协商完成时合并对端 LPA 与 STAT1000，
 *          取双方交集按 1000/100/10 的顺序选择速率与双工；自协商关闭时直接
 *          由 BMCR 的速率位与全双工位推导。最后把双工状态同步到
 *          @c mii->full_duplex。
 *
 * @param[in] mii MII 接口信息
 * @param[out] ecmd ethtool 命令结构，调用前须已清零
 *
 * @return 恒返回 0
 */
int mii_ethtool_gset(struct mii_if_info *mii, struct ethtool_cmd *ecmd)
{
    struct net_device *dev = mii->dev;
    uint16_t           bmcr, bmsr, ctrl1000 = 0, stat1000 = 0;
    uint32_t           nego;

    ecmd->supported =
        (SUPPORTED_10baseT_Half | SUPPORTED_10baseT_Full | SUPPORTED_100baseT_Half | SUPPORTED_100baseT_Full | SUPPORTED_Autoneg | SUPPORTED_TP |
         SUPPORTED_MII);

    if (mii->supports_gmii) {
        ecmd->supported |= SUPPORTED_1000baseT_Half | SUPPORTED_1000baseT_Full;
    }

    /* only supports twisted-pair */
    ecmd->port         = PORT_MII;

    /* only supports internal transceiver */
    ecmd->transceiver  = XCVR_INTERNAL;

    /* this isn't fully supported at higher layers */
    ecmd->phy_address  = mii->phy_id;
    ecmd->mdio_support = ETH_MDIO_SUPPORTS_C22;

    ecmd->advertising  = ADVERTISED_TP | ADVERTISED_MII;

    bmcr               = mii->mdio_read(dev, mii->phy_id, MII_BMCR);
    bmsr               = mii->mdio_read(dev, mii->phy_id, MII_BMSR);

    if (mii->supports_gmii) {
        ctrl1000 = mii->mdio_read(dev, mii->phy_id, MII_CTRL1000);
        stat1000 = mii->mdio_read(dev, mii->phy_id, MII_STAT1000);
    }

    if (bmcr & BMCR_ANENABLE) {
        ecmd->advertising |= ADVERTISED_Autoneg;
        ecmd->autoneg = AUTONEG_ENABLE;

        ecmd->advertising |= mii_get_an(mii, MII_ADVERTISE);

        if (mii->supports_gmii) {
            ecmd->advertising |= mii_ctrl1000_to_ethtool_adv_t(ctrl1000);
        }

        if (bmsr & BMSR_ANEGCOMPLETE) {
            ecmd->lp_advertising = mii_get_an(mii, MII_LPA);
            ecmd->lp_advertising |= mii_stat1000_to_ethtool_lpa_t(stat1000);
        } else {
            ecmd->lp_advertising = 0;
        }

        nego = ecmd->advertising & ecmd->lp_advertising;

        if (nego & (ADVERTISED_1000baseT_Full | ADVERTISED_1000baseT_Half)) {
            ethtool_cmd_speed_set(ecmd, SPEED_1000);
            ecmd->duplex = !!(nego & ADVERTISED_1000baseT_Full);
        } else if (nego & (ADVERTISED_100baseT_Full | ADVERTISED_100baseT_Half)) {
            ethtool_cmd_speed_set(ecmd, SPEED_100);
            ecmd->duplex = !!(nego & ADVERTISED_100baseT_Full);
        } else {
            ethtool_cmd_speed_set(ecmd, SPEED_10);
            ecmd->duplex = !!(nego & ADVERTISED_10baseT_Full);
        }
    } else {
        ecmd->autoneg = AUTONEG_DISABLE;

        ethtool_cmd_speed_set(
            ecmd, ((bmcr & BMCR_SPEED1000 && (bmcr & BMCR_SPEED100) == 0) ? SPEED_1000 : ((bmcr & BMCR_SPEED100) ? SPEED_100 : SPEED_10)));
        ecmd->duplex = (bmcr & BMCR_FULLDPLX) ? DUPLEX_FULL : DUPLEX_HALF;
    }

    mii->full_duplex = ecmd->duplex;

    /* ignore maxtxpkt, maxrxpkt for now */

    return 0;
}

/**
 * @brief 按 ethtool 请求配置 MII PHY 的速率、双工与自协商
 *
 * @details 依次校验速率（10/100/1000）、双工、端口类型、收发器类型、PHY
 *          地址、自协商取值，并在请求 1000 Mbps 时要求支持 GMII，任一不满足
 *          返回 -EINVAL。自协商开启时要求至少广告一种速率，随后在保留
 *          ADVERTISE/CTRL1000 其它位的前提下替换速率与双工广告位，仅在有
 *          变化时写寄存器，最后置位 ANENABLE|ANRESTART 强制重新协商并清除
 *          force_media。自协商关闭时清除相关 BMCR 位后按请求写入速率与双工，
 *          并置位 force_media 标记为强制模式。
 *
 * @param[in,out] mii MII 接口信息，更新 advertising/full_duplex/force_media
 * @param[in] ecmd 期望的设置
 *
 * @return 参数合法并完成配置返回 0，参数非法返回 -EINVAL
 */
int mii_ethtool_sset(struct mii_if_info *mii, struct ethtool_cmd *ecmd)
{
    struct net_device *dev   = mii->dev;
    uint32_t           speed = ethtool_cmd_speed(ecmd);

    if (speed != SPEED_10 && speed != SPEED_100 && speed != SPEED_1000) {
        return -EINVAL;
    }

    if (ecmd->duplex != DUPLEX_HALF && ecmd->duplex != DUPLEX_FULL) {
        return -EINVAL;
    }

    if (ecmd->port != PORT_MII) {
        return -EINVAL;
    }

    if (ecmd->transceiver != XCVR_INTERNAL) {
        return -EINVAL;
    }

    if (ecmd->phy_address != mii->phy_id) {
        return -EINVAL;
    }

    if (ecmd->autoneg != AUTONEG_DISABLE && ecmd->autoneg != AUTONEG_ENABLE) {
        return -EINVAL;
    }

    if ((speed == SPEED_1000) && (!mii->supports_gmii)) {
        return -EINVAL;
    }

    /* ignore supported, maxtxpkt, maxrxpkt */

    if (ecmd->autoneg == AUTONEG_ENABLE) {
        uint32_t bmcr, advert, tmp;
        uint32_t advert2 = 0, tmp2 = 0;

        if ((ecmd->advertising & (ADVERTISED_10baseT_Half | ADVERTISED_10baseT_Full | ADVERTISED_100baseT_Half | ADVERTISED_100baseT_Full |
                                  ADVERTISED_1000baseT_Half | ADVERTISED_1000baseT_Full)) == 0) {
            return -EINVAL;
        }

        /* advertise only what has been requested */
        advert = mii->mdio_read(dev, mii->phy_id, MII_ADVERTISE);
        tmp    = advert & ~(ADVERTISE_ALL | ADVERTISE_100BASE4);

        if (mii->supports_gmii) {
            advert2 = mii->mdio_read(dev, mii->phy_id, MII_CTRL1000);
            tmp2    = advert2 & ~(ADVERTISE_1000HALF | ADVERTISE_1000FULL);
        }

        tmp |= ethtool_adv_to_mii_adv_t(ecmd->advertising);

        if (mii->supports_gmii) {
            tmp2 |= ethtool_adv_to_mii_ctrl1000_t(ecmd->advertising);
        }

        if (advert != tmp) {
            mii->mdio_write(dev, mii->phy_id, MII_ADVERTISE, tmp);
            mii->advertising = tmp;
        }

        if ((mii->supports_gmii) && (advert2 != tmp2)) {
            mii->mdio_write(dev, mii->phy_id, MII_CTRL1000, tmp2);
        }

        /* turn on autonegotiation, and force a renegotiate */
        bmcr = mii->mdio_read(dev, mii->phy_id, MII_BMCR);
        bmcr |= (BMCR_ANENABLE | BMCR_ANRESTART);
        mii->mdio_write(dev, mii->phy_id, MII_BMCR, bmcr);

        mii->force_media = 0;
    } else {
        uint32_t bmcr, tmp;

        /* turn off auto negotiation, set speed and duplexity */
        bmcr = mii->mdio_read(dev, mii->phy_id, MII_BMCR);
        tmp  = bmcr & ~(BMCR_ANENABLE | BMCR_SPEED100 | BMCR_SPEED1000 | BMCR_FULLDPLX);

        if (speed == SPEED_1000) {
            tmp |= BMCR_SPEED1000;
        } else if (speed == SPEED_100) {
            tmp |= BMCR_SPEED100;
        }

        if (ecmd->duplex == DUPLEX_FULL) {
            tmp |= BMCR_FULLDPLX;
            mii->full_duplex = 1;
        } else {
            mii->full_duplex = 0;
        }

        if (bmcr != tmp) {
            mii->mdio_write(dev, mii->phy_id, MII_BMCR, tmp);
        }

        mii->force_media = 1;
    }

    return 0;
}

/**
 * @brief 探测 PHY 是否支持千兆速率
 *
 * @details 读取 BMSR，若扩展状态能力位 ESTATEN 置位，再读 ESTATUS 并检查
 *          1000BASE-T 全双工或半双工能力位。
 *
 * @param[in] mii MII 接口信息
 *
 * @return 支持千兆返回 1，否则返回 0
 */
int mii_check_gmii_support(struct mii_if_info *mii)
{
    int reg;

    reg = mii->mdio_read(mii->dev, mii->phy_id, MII_BMSR);

    if (reg & BMSR_ESTATEN) {
        reg = mii->mdio_read(mii->dev, mii->phy_id, MII_ESTATUS);

        if (reg & (ESTATUS_1000_TFULL | ESTATUS_1000_THALF)) {
            return 1;
        }
    }

    return 0;
}

/**
 * @brief 查询 MII PHY 的链路状态
 *
 * @details 先对 BMSR 做一次哑读，使部分 PHY 锁存最新状态，再读一次并检查
 *          BMSR_LSTATUS 位。
 *
 * @param[in] mii MII 接口信息
 *
 * @return 链路已建立返回 1，否则返回 0
 */
int mii_link_ok(struct mii_if_info *mii)
{
    /* first, a dummy read, needed to latch some MII phys */
    mii->mdio_read(mii->dev, mii->phy_id, MII_BMSR);

    if (mii->mdio_read(mii->dev, mii->phy_id, MII_BMSR) & BMSR_LSTATUS) {
        return 1;
    }

    return 0;
}

/**
 * @brief 重启 MII PHY 的自协商
 *
 * @details 仅当 BMCR 中自协商已使能时才置位 BMCR_ANRESTART 并写回，
 *          否则视为错误。
 *
 * @param[in] mii MII 接口信息
 *
 * @return 成功返回 0，自协商未开启返回 -EINVAL
 */
int mii_nway_restart(struct mii_if_info *mii)
{
    int bmcr;
    int r = -EINVAL;

    /* if autoneg is off, it's an error */
    bmcr  = mii->mdio_read(mii->dev, mii->phy_id, MII_BMCR);

    if (bmcr & BMCR_ANENABLE) {
        bmcr |= BMCR_ANRESTART;
        mii->mdio_write(mii->dev, mii->phy_id, MII_BMCR, bmcr);
        r = 0;
    }

    return r;
}

/**
 * @brief 检查链路状态并在变化时更新载波标志
 *
 * @details 比较 mii_link_ok 的当前结果与 netif_carrier_ok 记录的历史状态：
 *          由断到通调用 netif_carrier_on，由通到断调用 netif_carrier_off，
 *          状态未变化时不做任何操作。
 *
 * @param[in] mii MII 接口信息
 */
void mii_check_link(struct mii_if_info *mii)
{
    int cur_link  = mii_link_ok(mii);
    int prev_link = netif_carrier_ok(mii->dev);

    if (cur_link && !prev_link) {
        netif_carrier_on(mii->dev);
    } else if (prev_link && !cur_link) {
        netif_carrier_off(mii->dev);
    }
}

/**
 * @brief 检查 MII 链路与双工状态，必要时打印链路事件
 *
 * @details 强制媒体模式下直接返回 0。否则比较历史与当前载波状态：
 *          - 非初始化调用且状态未变化时认为只是抖动，直接返回；
 *          - 无载波时关闭载波标志，@p ok_to_print 非零则打印 link down；
 *          - 有载波时打开载波标志，取本端广告（非初始化时优先使用缓存的
 *            mii->advertising）与对端 LPA，必要时再读 STAT1000，用
 *            mii_nway_result 计算公共模式与双工；千兆全双工位会强制全双工。
 *          随后按需打印速率/双工/对端 LPA，并在初始化调用或双工发生变化时
 *          更新 @c mii->full_duplex。
 *
 * @param[in] mii MII 接口信息
 * @param[in] ok_to_print 非零时允许打印链路状态变化
 * @param[in] init_media 非零表示初始化调用，跳过抖动判断并强制刷新双工
 *
 * @return 双工模式发生变化（或初始化调用）返回 1，否则返回 0
 */
uint32_t mii_check_media(struct mii_if_info *mii, uint32_t ok_to_print, uint32_t init_media)
{
    uint32_t old_carrier, new_carrier;
    int      advertise, lpa, media, duplex;
    int      lpa2 = 0;

    /* if forced media, go no further */
    if (mii->force_media) {
        return 0; /* duplex did not change */
    }

    /* check current and old link status */
    old_carrier = netif_carrier_ok(mii->dev) ? 1 : 0;
    new_carrier = (uint32_t)mii_link_ok(mii);

    /* if carrier state did not change, this is a "bounce",
     * just exit as everything is already set correctly
     */
    if ((!init_media) && (old_carrier == new_carrier)) {
        return 0; /* duplex did not change */
    }

    /* no carrier, nothing much to do */
    if (!new_carrier) {
        netif_carrier_off(mii->dev);
#if 0

        if (ok_to_print)
            netdev_info(mii->dev, "link down\n");

#endif

        if (ok_to_print) {
            vmm_printf("%s: link down\n", mii->dev->name);
        }

        return 0; /* duplex did not change */
    }

    /*
     * we have carrier, see who's on the other end
     */
    netif_carrier_on(mii->dev);

    /* get MII advertise and LPA values */
    if ((!init_media) && (mii->advertising)) {
        advertise = mii->advertising;
    } else {
        advertise        = mii->mdio_read(mii->dev, mii->phy_id, MII_ADVERTISE);
        mii->advertising = advertise;
    }

    lpa = mii->mdio_read(mii->dev, mii->phy_id, MII_LPA);

    if (mii->supports_gmii) {
        lpa2 = mii->mdio_read(mii->dev, mii->phy_id, MII_STAT1000);
    }

    /* figure out media and duplex from advertise and LPA values */
    media  = mii_nway_result(lpa & advertise);
    duplex = (media & ADVERTISE_FULL) ? 1 : 0;

    if (lpa2 & LPA_1000FULL) {
        duplex = 1;
    }

#if 0

    if (ok_to_print)
        netdev_info(mii->dev, "link up, %uMbps, %s-duplex, lpa 0x%04X\n",
                    lpa2 & (LPA_1000FULL | LPA_1000HALF) ? 1000 :
                    media & (ADVERTISE_100FULL | ADVERTISE_100HALF) ?
                    100 : 10,
                    duplex ? "full" : "half",
                    lpa);

#endif

    if (ok_to_print) {
        vmm_printf(
            "%s: link up, %sMbps, %s-duplex, lpa 0x%04X\n", mii->dev->name,
            lpa2 & (LPA_1000FULL | LPA_1000HALF)              ? "1000"
            : media & (ADVERTISE_100FULL | ADVERTISE_100HALF) ? "100"
                                                              : "10",
            duplex ? "full" : "half", lpa);
    }

    if ((init_media) || (mii->full_duplex != duplex)) {
        mii->full_duplex = duplex;
        return 1; /* duplex changed */
    }

    return 0;     /* duplex did not change */
}

#if 0
/**
 * @brief 通用 MII ioctl 入口（未编译）
 *
 * @details 该函数整体位于 @c \#if 0 中，当前不参与编译。其逻辑为：先按
 *          phy_id_mask/reg_num_mask 规范化请求参数，SIOCGMIIPHY 回填 PHY 地址
 *          后与 SIOCGMIIREG 一起走读寄存器路径；SIOCSMIIREG 在写之前，若目标
 *          正是本 PHY，则根据 BMCR 的 RESET/ANENABLE 位更新 force_media 与
 *          full_duplex（据此报告双工变化），并缓存 MII_ADVERTISE 的写入值；
 *          其他命令返回 -EOPNOTSUPP。最终按需设置 *duplex_chg_out。
 *
 * @param[in,out] mii_if MII 接口信息，更新 force_media/full_duplex/advertising
 * @param[in,out] mii_data MII ioctl 数据，读操作时回填 val_out
 * @param[in] cmd ioctl 命令
 * @param[out] duplex_chg_out 非空时输出双工是否变化
 *
 * @return 成功返回 0，不支持的命令返回 -EOPNOTSUPP
 */
int generic_mii_ioctl(struct mii_if_info *mii_if,
                      struct mii_ioctl_data *mii_data, int cmd,
                      uint32_t *duplex_chg_out)
{
    int rc = 0;
    uint32_t duplex_changed = 0;

    if (duplex_chg_out)
        *duplex_chg_out = 0;

    mii_data->phy_id &= mii_if->phy_id_mask;
    mii_data->reg_num &= mii_if->reg_num_mask;

    switch(cmd) {
    case SIOCGMIIPHY:
        mii_data->phy_id = mii_if->phy_id;

    /* fall through */

    case SIOCGMIIREG:
        mii_data->val_out =
            mii_if->mdio_read(mii_if->dev, mii_data->phy_id,
                              mii_data->reg_num);
        break;

    case SIOCSMIIREG: {
        uint16_t val = mii_data->val_in;

        if (mii_data->phy_id == mii_if->phy_id) {
            switch(mii_data->reg_num) {
            case MII_BMCR: {
                uint32_t new_duplex = 0;

                if (val & (BMCR_RESET|BMCR_ANENABLE))
                    mii_if->force_media = 0;
                else
                    mii_if->force_media = 1;

                if (mii_if->force_media &&
                        (val & BMCR_FULLDPLX))
                    new_duplex = 1;

                /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (mii_if->full_duplex != new_duplex) {
                    duplex_changed = 1;
                    mii_if->full_duplex = new_duplex;
                }

                break;
            }

            case MII_ADVERTISE:
                mii_if->advertising = val;
                break;

            default:
                /* do nothing */
                break;
            }
        }

        mii_if->mdio_write(mii_if->dev, mii_data->phy_id,
                           mii_data->reg_num, val);
        break;
    }

    default:
        rc = -EOPNOTSUPP;
        break;
    }

    if ((rc == 0) && (duplex_chg_out) && (duplex_changed))
        *duplex_chg_out = 1;

    return rc;
}

MODULE_AUTHOR ("Jeff Garzik <jgarzik@pobox.com>");
MODULE_DESCRIPTION ("MII hardware support library");
MODULE_LICENSE("GPL");

EXPORT_SYMBOL(mii_link_ok);
EXPORT_SYMBOL(mii_nway_restart);
EXPORT_SYMBOL(mii_ethtool_gset);
EXPORT_SYMBOL(mii_ethtool_sset);
EXPORT_SYMBOL(mii_check_link);
EXPORT_SYMBOL(mii_check_media);
EXPORT_SYMBOL(mii_check_gmii_support);
EXPORT_SYMBOL(generic_mii_ioctl);
#endif
