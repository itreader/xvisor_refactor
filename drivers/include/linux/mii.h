/**
 * @file drivers/include/linux/mii.h
 * @brief 中文简要说明
 */
/*
 * linux/mii.h: definitions for MII-compatible transceivers
 * Originally drivers/net/sunhme.h.
 *
 * Copyright (C) 1996, 1999, 2001 David S. Miller (davem@redhat.com)
 */

/**
 * @file linux/mii.h
 * @brief MII 兼容收发器的助手函数与 mii_if_info 公共描述符
 *
 * 除 MII 系以太网卡驱动共用的 `mii_if_info` 描述符外，本头给出一组纯位图
 * 翻译助手：在 ethtool 的 ADVERTISED_xxx 位与 IEEE 802.3 Clause 22 自协商
 * 寄存器（MII_ADVERTISE 寄存器 4、MII_LPA 寄存器 5、MII_CTRL1000 寄存器 9、
 * MII_STAT1000 寄存器 0x0A）之间双向换算，并按优先级挑选协商媒体、解析
 * 全双工流控；寄存器编号与位常量由 uapi/linux/mii.h 提供。
 */

#ifndef __LINUX_MII_H__
#define __LINUX_MII_H__

#include <uapi/linux/if.h>
#include <uapi/linux/mii.h>

struct ethtool_cmd;

/**
 * @struct mii_if_info
 * @brief 10/100/1000M 以太网卡驱动共用的 MDIO/MII 助手描述符
 *
 * - phy_id：当前 netdev 绑定的 PHY 在 MDIO 总线上的地址
 * - advertising：ethtool 风格（ADVERTISED_xxx）的自协商广播位集
 * - phy_id_mask：探测时按 phy_id 区分 PHY 所使用的屏蔽位
 * - reg_num_mask：MII ioctl 中限定合法寄存器编号范围的屏蔽位
 * - full_duplex：1 bit 域，链路工作在全双工时置 1
 * - force_media：1 bit 域，关闭自协商、手工强制媒体时置 1
 * - supports_gmii：1 bit 域，PHY 支持 GMII（1000Base-T）扩展寄存器时置 1
 * - dev：使用该描述符的网络设备
 * - mdio_read：总线读回调，按 dev、phy_id 与寄存器编号返回寄存器值
 * - mdio_write：总线写回调，向指定 PHY 的指定寄存器写入 val
 */
struct mii_if_info {
    int phy_id;
    int advertising;
    int phy_id_mask;
    int reg_num_mask;

    uint32_t full_duplex   : 1; /* is full duplex? */
    uint32_t force_media   : 1; /* is autoneg. disabled? */
    uint32_t supports_gmii : 1; /* are GMII registers supported? */

    struct net_device *dev;
    int (*mdio_read)(struct net_device *dev, int phy_id, int location);
    void (*mdio_write)(struct net_device *dev, int phy_id, int location, int val);
};

extern int      mii_link_ok(struct mii_if_info *mii);
extern int      mii_nway_restart(struct mii_if_info *mii);
extern int      mii_ethtool_gset(struct mii_if_info *mii, struct ethtool_cmd *ecmd);
extern int      mii_ethtool_sset(struct mii_if_info *mii, struct ethtool_cmd *ecmd);
extern int      mii_check_gmii_support(struct mii_if_info *mii);
extern void     mii_check_link(struct mii_if_info *mii);
extern uint32_t mii_check_media(struct mii_if_info *mii, uint32_t ok_to_print, uint32_t init_media);
extern int      generic_mii_ioctl(struct mii_if_info *mii_if, struct mii_ioctl_data *mii_data, int cmd, uint32_t *duplex_changed);

#if 0
/**
 * @brief 把 ifreq 的私有 union 区按 mii_ioctl_data 取出
 *
 * 仅做地址重解释，不检查 ioctl 命令是否确为 MII 相关。
 *
 * @param[in] rq 用户态传入的 ioctl 请求结构
 * @return 指向 rq->ifr_ifru 起始处的 mii_ioctl_data 指针
 * @note 该定义位于零恒假预处理分支内，当前不参与编译，仅保留作历史形态。
 */
static inline struct mii_ioctl_data *if_mii(struct ifreq *rq)
{
    return (struct mii_ioctl_data *) &rq->ifr_ifru;
}
#endif

/**
 * @brief 从 MII 自协商结果中挑选优先级最高的媒体
 *
 * 入参是本端 ANAR 与对端 ANLPAR 按位与的结果；按 IEEE 802.3u 规定的优先级
 * 依次检查 100M 全双工、100BaseT4、100M 半双工、10M 全双工，逐一都不命中
 * 时落到 10M 半双工，并以命中的单个 LPA_xxx 位返回。这里借用了 LPA_xxx
 * 常量，但输入并非单纯的 LPA 寄存器值。对 802.3u 的唯一改动是把 100BaseT4
 * 排在 100M 全双工与半双工之间：PHY 不支持 100T4 时结果不受影响，若 PHY
 * 把 100T4 放在其它优先级位置则需自行实现。
 *
 * @param[in] negotiated ANAR 与 ANLPAR 的按位与结果
 * @return 命中的 LPA_xxx 单 bit 值
 */
static inline uint32_t mii_nway_result(uint32_t negotiated)
{
    uint32_t ret;

    if (negotiated & LPA_100FULL) {
        ret = LPA_100FULL;
    } else if (negotiated & LPA_100BASE4) {
        ret = LPA_100BASE4;
    } else if (negotiated & LPA_100HALF) {
        ret = LPA_100HALF;
    } else if (negotiated & LPA_10FULL) {
        ret = LPA_10FULL;
    } else {
        ret = LPA_10HALF;
    }

    return ret;
}

/**
 * @brief 判断链路是否处于（或被锁定为）全双工
 *
 * 常见场景的小助手：双工被手工锁定时不看协商结果直接判定全双工，
 * 否则依据协商结果的 LPA_DUPLEX 组合位（10M 或 100M 全双工）。
 *
 * @param[in] duplex_lock 双工被强制锁定为全双工时为非零
 * @param[in] negotiated  ANAR 与 ANLPAR 的按位与结果
 * @return 运行或锁定在全双工时返回 1，否则返回 0
 */
static inline uint32_t mii_duplex(uint32_t duplex_lock, uint32_t negotiated)
{
    if (duplex_lock) {
        return 1;
    }

    if (mii_nway_result(negotiated) & LPA_DUPLEX) {
        return 1;
    }

    return 0;
}

/**
 * @brief 把 ethtool 广播位翻译为 MII_ADVERTISE（寄存器 4）的广播位
 *
 * 逐项映射 ADVERTISED_10baseT_Half/Full、ADVERTISED_100baseT_Half/Full 到
 * ADVERTISE_10HALF、ADVERTISE_10FULL、ADVERTISE_100HALF、ADVERTISE_100FULL，
 * 并把 ADVERTISED_Pause、ADVERTISED_Asym_Pause 映射到 ADVERTISE_PAUSE_CAP
 * 与 ADVERTISE_PAUSE_ASYM；其余 ethtool 位全部丢弃。
 *
 * @param[in] ethadv ethtool 风格的广播位集
 * @return 应写入 MII_ADVERTISE 寄存器的位组合
 */
static inline uint32_t ethtool_adv_to_mii_adv_t(uint32_t ethadv)
{
    uint32_t result = 0;

    if (ethadv & ADVERTISED_10baseT_Half) {
        result |= ADVERTISE_10HALF;
    }

    if (ethadv & ADVERTISED_10baseT_Full) {
        result |= ADVERTISE_10FULL;
    }

    if (ethadv & ADVERTISED_100baseT_Half) {
        result |= ADVERTISE_100HALF;
    }

    if (ethadv & ADVERTISED_100baseT_Full) {
        result |= ADVERTISE_100FULL;
    }

    if (ethadv & ADVERTISED_Pause) {
        result |= ADVERTISE_PAUSE_CAP;
    }

    if (ethadv & ADVERTISED_Asym_Pause) {
        result |= ADVERTISE_PAUSE_ASYM;
    }

    return result;
}

/**
 * @brief 把 MII_ADVERTISE（寄存器 4）的位翻译为 ethtool 广播位
 *
 * ethtool_adv_to_mii_adv_t 的反向映射：10/100M 半全双工四个能力位以及
 * PAUSE_CAP、PAUSE_ASYM 各自还原为对应的 ADVERTISED_xxx 位。
 *
 * @param[in] adv 读自 MII_ADVERTISE 寄存器的值
 * @return ethtool 风格的广播位集
 */
static inline uint32_t mii_adv_to_ethtool_adv_t(uint32_t adv)
{
    uint32_t result = 0;

    if (adv & ADVERTISE_10HALF) {
        result |= ADVERTISED_10baseT_Half;
    }

    if (adv & ADVERTISE_10FULL) {
        result |= ADVERTISED_10baseT_Full;
    }

    if (adv & ADVERTISE_100HALF) {
        result |= ADVERTISED_100baseT_Half;
    }

    if (adv & ADVERTISE_100FULL) {
        result |= ADVERTISED_100baseT_Full;
    }

    if (adv & ADVERTISE_PAUSE_CAP) {
        result |= ADVERTISED_Pause;
    }

    if (adv & ADVERTISE_PAUSE_ASYM) {
        result |= ADVERTISED_Asym_Pause;
    }

    return result;
}

/**
 * @brief 把 ethtool 广播位翻译为 MII_CTRL1000（寄存器 9）的 1000Base-T 字段
 *
 * 工作在 1000Base-T 模式时，ADVERTISED_1000baseT_Half/Full 分别映射为
 * ADVERTISE_1000HALF（bit 8）与 ADVERTISE_1000FULL（bit 9），其余位丢弃。
 *
 * @param[in] ethadv ethtool 风格的广播位集
 * @return 应写入 MII_CTRL1000 寄存器的 1000Base-T 控制位
 */
static inline uint32_t ethtool_adv_to_mii_ctrl1000_t(uint32_t ethadv)
{
    uint32_t result = 0;

    if (ethadv & ADVERTISED_1000baseT_Half) {
        result |= ADVERTISE_1000HALF;
    }

    if (ethadv & ADVERTISED_1000baseT_Full) {
        result |= ADVERTISE_1000FULL;
    }

    return result;
}

/**
 * @brief 把 MII_CTRL1000（寄存器 9）的 1000Base-T 字段翻译为 ethtool 广播位
 *
 * 工作在 1000Base-T 模式时，ADVERTISE_1000HALF 与 ADVERTISE_1000FULL 分别
 * 还原为 ADVERTISED_1000baseT_Half 与 ADVERTISED_1000baseT_Full。
 *
 * @param[in] adv 读自 MII_CTRL1000 寄存器的值
 * @return ethtool 风格的广播位集
 */
static inline uint32_t mii_ctrl1000_to_ethtool_adv_t(uint32_t adv)
{
    uint32_t result = 0;

    if (adv & ADVERTISE_1000HALF) {
        result |= ADVERTISED_1000baseT_Half;
    }

    if (adv & ADVERTISE_1000FULL) {
        result |= ADVERTISED_1000baseT_Full;
    }

    return result;
}

/**
 * @brief 把 1000Base-T 模式下 MII_LPA（寄存器 5）的值翻译为 ethtool 位集
 *
 * LPA_LPACK（bit 14）置位说明对端已确认本端的自协商，据此追加
 * ADVERTISED_Autoneg；随后复用 mii_adv_to_ethtool_adv_t 解析 LPA 低半部分
 * （其位布局与 MII_ADVERTISE 相同）并合并进结果。
 *
 * @param[in] lpa 读自 MII_LPA 寄存器的值
 * @return ethtool 风格的对端能力位集
 */
static inline uint32_t mii_lpa_to_ethtool_lpa_t(uint32_t lpa)
{
    uint32_t result = 0;

    if (lpa & LPA_LPACK) {
        result |= ADVERTISED_Autoneg;
    }

    return result | mii_adv_to_ethtool_adv_t(lpa);
}

/**
 * @brief 把 MII_STAT1000（寄存器 0x0A）的 1000Base-T 状态翻译为 ethtool 位集
 *
 * 工作在 1000Base-T 模式时，LPA_1000HALF（bit 10）与 LPA_1000FULL（bit 11）
 * 分别还原为 ADVERTISED_1000baseT_Half 与 ADVERTISED_1000baseT_Full；
 * 收发器就绪等其它状态位一律忽略。
 *
 * @param[in] lpa 读自 MII_STAT1000 寄存器的值
 * @return ethtool 风格的对端 1000M 能力位集
 */
static inline uint32_t mii_stat1000_to_ethtool_lpa_t(uint32_t lpa)
{
    uint32_t result = 0;

    if (lpa & LPA_1000HALF) {
        result |= ADVERTISED_1000baseT_Half;
    }

    if (lpa & LPA_1000FULL) {
        result |= ADVERTISED_1000baseT_Full;
    }

    return result;
}

/**
 * @brief 把 ethtool 广播位翻译为 MII_CTRL1000（寄存器 9）的 1000Base-X 字段
 *
 * 工作在 1000Base-X（光纤）模式时，ADVERTISED_1000baseT_Half/Full 映射为
 * ADVERTISE_1000XHALF（bit 6）与 ADVERTISE_1000XFULL（bit 5），
 * ADVERTISED_Pause 与 ADVERTISED_Asym_Pause 映射为 ADVERTISE_1000XPAUSE
 * （bit 7）与 ADVERTISE_1000XPSE_ASYM（bit 8）。
 *
 * @param[in] ethadv ethtool 风格的广播位集
 * @return 应写入 MII_CTRL1000 寄存器的 1000Base-X 广播位
 */
static inline uint32_t ethtool_adv_to_mii_adv_x(uint32_t ethadv)
{
    uint32_t result = 0;

    if (ethadv & ADVERTISED_1000baseT_Half) {
        result |= ADVERTISE_1000XHALF;
    }

    if (ethadv & ADVERTISED_1000baseT_Full) {
        result |= ADVERTISE_1000XFULL;
    }

    if (ethadv & ADVERTISED_Pause) {
        result |= ADVERTISE_1000XPAUSE;
    }

    if (ethadv & ADVERTISED_Asym_Pause) {
        result |= ADVERTISE_1000XPSE_ASYM;
    }

    return result;
}

/**
 * @brief 把 1000Base-X 字段的寄存器位翻译为 ethtool 广播位
 *
 * 是 ethtool_adv_to_mii_adv_x 的反向映射；除解析 MII_CTRL1000 的广播位外，
 * 1000Base-X 模式下对端能力复用同样的 bit 位置，故也用于解析 MII_LPA
 * 的相应字段。
 *
 * @param[in] adv 寄存器中 1000Base-X 字段的位组合
 * @return ethtool 风格的广播位集
 */
static inline uint32_t mii_adv_to_ethtool_adv_x(uint32_t adv)
{
    uint32_t result = 0;

    if (adv & ADVERTISE_1000XHALF) {
        result |= ADVERTISED_1000baseT_Half;
    }

    if (adv & ADVERTISE_1000XFULL) {
        result |= ADVERTISED_1000baseT_Full;
    }

    if (adv & ADVERTISE_1000XPAUSE) {
        result |= ADVERTISED_Pause;
    }

    if (adv & ADVERTISE_1000XPSE_ASYM) {
        result |= ADVERTISED_Asym_Pause;
    }

    return result;
}

/**
 * @brief 把 1000Base-X 模式下 MII_LPA（寄存器 5）的值翻译为 ethtool 位集
 *
 * 与 mii_lpa_to_ethtool_lpa_t 结构相同：LPA_LPACK 置位则追加
 * ADVERTISED_Autoneg，其余位交给 mii_adv_to_ethtool_adv_x 解析后合并。
 *
 * @param[in] lpa 读自 MII_LPA 寄存器的值
 * @return ethtool 风格的对端能力位集
 */
static inline uint32_t mii_lpa_to_ethtool_lpa_x(uint32_t lpa)
{
    uint32_t result = 0;

    if (lpa & LPA_LPACK) {
        result |= ADVERTISED_Autoneg;
    }

    return result | mii_adv_to_ethtool_adv_x(lpa);
}

/**
 * @brief 依据流控能力计算 MII_ADVERTISE 的 Pause 广播位
 *
 * FLOW_CTRL_RX 置位时先把 ADVERTISE_PAUSE_CAP 与 ADVERTISE_PAUSE_ASYM
 * 一并置上；再叠加 FLOW_CTRL_TX 时用异或撤掉 PAUSE_ASYM。于是双向收发
 * 只剩 PAUSE_CAP（对称流控），仅接收为 CAP 与 ASYM 同置，仅发送只剩
 * ASYM，两者皆无则返回 0，与 IEEE 802.3 表 28B-1 的编码一致。
 *
 * @param[in] cap 流控能力，取 FLOW_CTRL_RX、FLOW_CTRL_TX 的任意组合
 * @return 应广播的 PAUSE_CAP、PAUSE_ASYM 位组合
 */
static inline uint16_t mii_advertise_flowctrl(int cap)
{
    uint16_t adv = 0;

    if (cap & FLOW_CTRL_RX) {
        adv = ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM;
    }

    if (cap & FLOW_CTRL_TX) {
        adv ^= ADVERTISE_PAUSE_ASYM;
    }

    return adv;
}

/**
 * @brief 按 IEEE 802.3-2005 表 28B-3 解析全双工流控能力
 *
 * 本端与对端的广播同时含 PAUSE_CAP 时得到 TX|RX 双向流控；否则若双方
 * 同时含 PAUSE_ASYM，则具备接收能力（CAP 置位）的一方保留 RX：本端有
 * CAP 得 RX，对端有 CAP 得 TX；两种情形都不满足则无流控。
 *
 * @param[in] lcladv 本端 MII_ADVERTISE 寄存器的值
 * @param[in] rmtadv 对端 MII_LPA 寄存器的值
 * @return 解析出的流控能力（FLOW_CTRL_TX、FLOW_CTRL_RX 的组合或 0）
 */
static inline uint8_t mii_resolve_flowctrl_fdx(uint16_t lcladv, uint16_t rmtadv)
{
    uint8_t cap = 0;

    if (lcladv & rmtadv & ADVERTISE_PAUSE_CAP) {
        cap = FLOW_CTRL_TX | FLOW_CTRL_RX;
    } else if (lcladv & rmtadv & ADVERTISE_PAUSE_ASYM) {
        if (lcladv & ADVERTISE_PAUSE_CAP) {
            cap = FLOW_CTRL_RX;
        } /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









else if (rmtadv & ADVERTISE_PAUSE_CAP) {
            cap = FLOW_CTRL_TX;
        }
    }

    return cap;
}

#endif /* __LINUX_MII_H__ */
