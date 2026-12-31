/**
 * @file drivers/net/ethernet/allwinner/sun4i-emac.c
 * @brief 中文简要说明
 */
/*
 * Allwinner EMAC Fast Ethernet driver for Linux.
 *
 * Copyright 2012-2013 Stefan Roese <sr@denx.de>
 * Copyright 2013 Maxime Ripard <maxime.ripard@free-electrons.com>
 *
 * Based on the Linux driver provided by Allwinner:
 * Copyright (C) 1997  Sten Wang
 *
 * This file is licensed under the terms of the GNU General Public
 * License version 2. This program is licensed "as is" without any
 * warranty of any kind, whether express or implied.
 */

#include <asm/errno.h>
#include <linux/delay.h>
#include <linux/ethtool.h>
#include <linux/if_ether.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/mii.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

#include <linux/clk.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/mii.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/of_mdio.h>
#include <linux/of_net.h>
#include <linux/of_platform.h>
#include <linux/phy.h>
#include <linux/platform_device.h>

#include "sun4i-emac.h"

#define DRV_NAME           "sun4i-emac"
#define DRV_VERSION        "1.02"

#define MODULE_DESC        "Allwinner A10 emac network driver"
#define MODULE_AUTHOR      "Pranav Sawargaonkar"
#define MODULE_LICENSE     "GPL"
#define MODULE_IPRIORITY   (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT        emac_driver_init
#define MODULE_EXIT        emac_driver_exit

#define EMAC_MAX_FRAME_LEN 0x0600

/* Transmit timeout, default 5 seconds. */
static int watchdog = 5000;
module_param(watchdog, int, 0400);
MODULE_PARM_DESC(watchdog, "transmit timeout in milliseconds");

/* EMAC register address locking.
 *
 * The EMAC uses an address register to control where data written
 * to the data register goes. This means that the address register
 * must be preserved over interrupts or similar calls.
 *
 * During interrupt and other critical calls, a spinlock is used to
 * protect the system, but the calls themselves save the address
 * in the address register in case they are interrupting another
 * access to the device.
 *
 * For general accesses a lock is provided so that calls which are
 * allowed to sleep are serialised so that the address register does
 * not need to be saved. This lock also serves to serialise access
 * to the EEPROM and PHY access registers which are shared between
 * these two devices.
 */

/* The driver supports the original EMACE, and now the two newer
 * devices, EMACA and EMACB.
 */

struct emac_board_info {
    struct clk        *clk;
    vmm_device_t      *pdev;
    spinlock_t         lock;
    void __iomem      *membase;
    uint32_t           msg_enable;
    struct net_device *ndev;
    struct sk_buff    *skb_last;
    uint16_t           tx_fifo_stat;

    int emacrx_completed_flag;

    struct phy_device  *phy_dev;
    struct device_node *phy_node;
    uint32_t            link;
    uint32_t            speed;
    uint32_t            duplex;

    phy_interface_t phy_interface;
};


/**
 * @brief 依据缓存的链路速率配置 MAC 支持寄存器
 *
 * @details 读取 EMAC_MAC_SUPP_REG，先清除 bit8，再在 db->speed 等于
 *          SPEED_100 时置起 bit8，最后写回；其余位保持不变。函数本身不加锁，
 *          调用者（链路变化回调与设备初始化）均在外层持锁。
 *
 * @param[in] dev 网络设备，其私有数据为 emac_board_info
 */


static void emac_update_speed(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    uint32_t                reg_val;

    /* set EMAC SPEED, depend on PHY  */
    reg_val = readl(db->membase + EMAC_MAC_SUPP_REG);
    reg_val &= ~(0x1 << 8);

    if (db->speed == SPEED_100) {
        reg_val |= 1 << 8;
    }

    writel(reg_val, db->membase + EMAC_MAC_SUPP_REG);
}


/**
 * @brief 依据缓存的双工模式配置 MAC 控制寄存器
 *
 * @details 读取 EMAC_MAC_CTL1_REG，清除 EMAC_MAC_CTL1_DUPLEX_EN 位，当
 *          db->duplex 非 0 时重新置位并写回。db->duplex 为 uint32_t，链路
 *          断开时被赋值为 -1，按非 0 处理同样会置成全双工。函数不加锁。
 *
 * @param[in] dev 网络设备，其私有数据为 emac_board_info
 */


static void emac_update_duplex(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    uint32_t                reg_val;

    /* set duplex depend on phy */
    reg_val = readl(db->membase + EMAC_MAC_CTL1_REG);
    reg_val &= ~EMAC_MAC_CTL1_DUPLEX_EN;

    if (db->duplex) {
        reg_val |= EMAC_MAC_CTL1_DUPLEX_EN;
    }

    writel(reg_val, db->membase + EMAC_MAC_CTL1_REG);
}


/**
 * @brief PHY 链路状态变化回调，同步速率与双工到 MAC
 *
 * @details 链路 up 时分别比较 db->speed、db->duplex 与 phydev 的值，不同则
 *          在关中断的自旋锁内更新缓存并调用 emac_update_speed() 或
 *          emac_update_duplex() 写寄存器，同时置 status_change。链路状态
 *          本身变化时更新 db->link，断开时把 speed 清 0、duplex 置 -1。
 *          只要发生过任一变化就调用 phy_print_status() 输出状态。
 *
 * @param[in] dev 网络设备，私有数据中保存着 phy_dev
 */


static void emac_handle_link_change(struct net_device *dev)
{
    struct emac_board_info *db     = netdev_private(dev);
    struct phy_device      *phydev = db->phy_dev;
    uint64_t                flags;
    int                     status_change = 0;

    if (phydev->link) {
        if (db->speed != phydev->speed) {
            spin_lock_irq_save(&db->lock, flags);
            db->speed = phydev->speed;
            emac_update_speed(dev);
            spin_unlock_irq_restore(&db->lock, flags);
            status_change = 1;
        }

        if (db->duplex != phydev->duplex) {
            spin_lock_irq_save(&db->lock, flags);
            db->duplex = phydev->duplex;
            emac_update_duplex(dev);
            spin_unlock_irq_restore(&db->lock, flags);
            status_change = 1;
        }
    }

    if (phydev->link != db->link) {
        if (!phydev->link) {
            db->speed  = 0;
            db->duplex = -1;
        }

        db->link      = phydev->link;

        status_change = 1;
    }

    if (status_change) {
        phy_print_status(phydev);
    }
}


/**
 * @brief 连接设备树描述的 PHY 并裁剪其支持能力
 *
 * @details 以 db->phy_node、db->phy_interface 调用 of_phy_connect()，注册
 *          emac_handle_link_change 作为状态回调，flags 传 0（不使用 PHY
 *          中断）。连接失败打印提示并返回 -ENODEV。成功后用
 *          PHY_BASIC_FEATURES 裁剪 phy_dev->supported，并令 advertising
 *          与之相同，再把 link、speed、duplex 重置为初始值。裁剪发生在连接
 *          之后，此时 PHY 已按原 supported 完成过能力解析。
 *
 * @param[in] dev 网络设备，私有数据提供 phy_node 与 phy_interface
 *
 * @return 成功返回 0，找不到 PHY 返回 -ENODEV
 */


static int emac_mdio_probe(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);

    /* to-do: PHY interrupts are currently not supported */

    /* attach the mac to the phy */
    db->phy_dev                = of_phy_connect(db->ndev, db->phy_node, &emac_handle_link_change, 0, db->phy_interface);

    if (!db->phy_dev) {
        // netdev_err(db->ndev, "could not find the PHY\n");
        vmm_printf("could not find the PHY\n");
        return -ENODEV;
    }

    /* mask with MAC supported features */
    db->phy_dev->supported &= PHY_BASIC_FEATURES;
    db->phy_dev->advertising = db->phy_dev->supported;

    db->link                 = 0;
    db->speed                = 0;
    db->duplex               = -1;

    return 0;
}


/**
 * @brief 断开 PHY 连接
 *
 * @details 调用 phy_disconnect() 释放 db->phy_dev 并把指针置空；不检查
 *          指针是否为空，调用者需保证此前 probe 成功。
 *
 * @param[in] dev 网络设备，私有数据中保存着 phy_dev
 */


static void emac_mdio_remove(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);

    phy_disconnect(db->phy_dev);
    db->phy_dev = NULL;
}


/**
 * @brief 对 EMAC 控制器做一次硬复位
 *
 * @details 先向 EMAC_CTL_REG 写 0，等待 200 微秒，再写入 EMAC_CTL_RESET，
 *          再等待 200 微秒，使控制器完成复位。
 *
 * @param[in] db 板级信息，提供寄存器基址
 *
 * @note 调试打印使用 db->dev，但 struct emac_board_info 只有 pdev 成员；
 *       仅因未定义 DEV_DEBUG 时 dev_dbg 展开为空宏才能编译。属代码现状，
 *       本批仅登记不改。
 */


static void emac_reset(struct emac_board_info *db)
{
    dev_dbg(db->dev, "resetting device\n");

    /* RESET device */
    writel(0, db->membase + EMAC_CTL_REG);
    udelay(200);
    writel(EMAC_CTL_RESET, db->membase + EMAC_CTL_REG);
    udelay(200);
}


/**
 * @brief 以 32 位字为单位把内存数据写入设备寄存器
 *
 * @details 调用 writesl()，字数为 round_up(count, 4) / 4，即把字节数向上
 *          取整到 4 的倍数后按字写出；count 不是 4 的倍数时会多写尾部填充
 *          字节。
 *
 * @param[in] reg 目标寄存器地址
 * @param[in] data 源缓冲区
 * @param[in] count 要写入的字节数
 */


static void emac_outblock_32bit(void __iomem *reg, void *data, int count)
{
    writesl(reg, data, round_up(count, 4) / 4);
}


/**
 * @brief 以 32 位字为单位从设备寄存器读取数据到内存
 *
 * @details 调用 readsl()，字数为 round_up(count, 4) / 4，即按 4 字节向上
 *          取整读取，count 不是 4 的倍数时会多读尾部字节写入缓冲区。
 *
 * @param[in] reg 源寄存器地址
 * @param[out] data 目标缓冲区
 * @param[in] count 期望读取的字节数
 */


static void emac_inblock_32bit(void __iomem *reg, void *data, int count)
{
    readsl(reg, data, round_up(count, 4) / 4);
}


/**
 * @brief 网络设备 ioctl 入口，转交 PHY 处理 MII 命令
 *
 * @details 设备未处于运行状态时返回 -EINVAL；PHY 尚未连接时返回 -ENODEV；
 *          其余情况直接调用 phy_mii_ioctl()。
 *
 * @param[in] dev 网络设备
 * @param[in,out] rq ifreq 结构，承载 MII 寄存器读写参数
 * @param[in] cmd ioctl 命令号
 *
 * @return phy_mii_ioctl() 的结果，0 表示成功，负值表示错误
 */


static int emac_ioctl(struct net_device *dev, struct ifreq *rq, int cmd)
{
    struct emac_board_info *dm     = netdev_private(dev);
    struct phy_device      *phydev = dm->phy_dev;

    if (!netif_running(dev)) {
        return -EINVAL;
    }

    if (!phydev) {
        return -ENODEV;
    }

    return phy_mii_ioctl(phydev, rq, cmd);
}


/**
 * @brief 填充 ethtool 驱动信息
 *
 * @details driver 字段拷贝 DRV_NAME，version 拷贝 DRV_VERSION，bus_info
 *          拷贝 dev_name(dev->dev)。三处 strlcpy 的长度参数分别取
 *          sizeof(DRV_NAME)、sizeof(DRV_VERSION) 和 sizeof(info->bus_info)。
 *
 * @param[in] dev 网络设备
 * @param[out] info 待填充的 ethtool_drvinfo
 */

static void emac_get_drvinfo(struct net_device *dev, struct ethtool_drvinfo *info)
{
    strlcpy(info->driver, DRV_NAME, sizeof(DRV_NAME));
    strlcpy(info->version, DRV_VERSION, sizeof(DRV_VERSION));
    strlcpy(info->bus_info, dev_name(dev->dev), sizeof(info->bus_info));
}


/**
 * @brief 获取 PHY 当前链路参数
 *
 * @details PHY 未连接时返回 -ENODEV，否则调用 phy_ethtool_gset() 读取速率、
 *          双工、自协商等设置。
 *
 * @param[in] dev 网络设备
 * @param[out] cmd 用于返回设置的 ethtool_cmd
 *
 * @return 成功返回 0，PHY 不存在返回 -ENODEV，其余为底层错误码
 */


static int emac_get_settings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct emac_board_info *dm     = netdev_private(dev);
    struct phy_device      *phydev = dm->phy_dev;

    if (!phydev) {
        return -ENODEV;
    }

    return phy_ethtool_gset(phydev, cmd);
}


/**
 * @brief 设置 PHY 链路参数
 *
 * @details PHY 未连接时返回 -ENODEV，否则调用 phy_ethtool_sset() 应用用户
 *          指定的速率、双工与自协商配置。
 *
 * @param[in] dev 网络设备
 * @param[in] cmd 携带待设置参数的 ethtool_cmd
 *
 * @return 成功返回 0，PHY 不存在返回 -ENODEV，其余为底层错误码
 */


static int emac_set_settings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct emac_board_info *dm     = netdev_private(dev);
    struct phy_device      *phydev = dm->phy_dev;

    if (!phydev) {
        return -ENODEV;
    }

    return phy_ethtool_sset(phydev, cmd);
}

static const struct ethtool_ops emac_ethtool_ops = {
    .get_drvinfo  = emac_get_drvinfo,
    .get_settings = emac_get_settings,
    .set_settings = emac_set_settings,
    .get_link     = ethtool_op_get_link,
};


/**
 * @brief 配置 EMAC 的收发模式、MAC 参数与帧长
 *
 * @details 按顺序完成：TX_MODE 置 ABORTED_FRAME_EN；RX_CTL 置
 *          PASS_LEN_OOR、ACCEPT_UNICAST、DA_FILTER、ACCEPT_MULTICAST、
 *          ACCEPT_BROADCAST；MAC_CTL0 置收/发流控使能；MAC_CTL1 置长度
 *          检查、CRC 与填充使能；IPGT 写全双工间隔；IPGR 写 IPG1 与 IPG2；
 *          CLRT 写碰撞窗口与重试上限；MAXF 写 EMAC_MAX_FRAME_LEN（0x600）。
 *          读改写操作保留寄存器中的其余位。
 *
 * @param[in] ndev 网络设备，私有数据提供寄存器基址
 *
 * @return 恒返回 0，调用者忽略该返回值
 */


static uint32_t emac_setup(struct net_device *ndev)
{
    struct emac_board_info *db = netdev_private(ndev);
    uint32_t                reg_val;

    /* set up TX */
    reg_val = readl(db->membase + EMAC_TX_MODE_REG);

    writel(reg_val | EMAC_TX_MODE_ABORTED_FRAME_EN, db->membase + EMAC_TX_MODE_REG);

    /* set up RX */
    reg_val = readl(db->membase + EMAC_RX_CTL_REG);

    writel(
        reg_val | EMAC_RX_CTL_PASS_LEN_OOR_EN | EMAC_RX_CTL_ACCEPT_UNICAST_EN | EMAC_RX_CTL_DA_FILTER_EN | EMAC_RX_CTL_ACCEPT_MULTICAST_EN |
            EMAC_RX_CTL_ACCEPT_BROADCAST_EN,
        db->membase + EMAC_RX_CTL_REG);

    /* set MAC */
    /* set MAC CTL0 */
    reg_val = readl(db->membase + EMAC_MAC_CTL0_REG);
    writel(reg_val | EMAC_MAC_CTL0_RX_FLOW_CTL_EN | EMAC_MAC_CTL0_TX_FLOW_CTL_EN, db->membase + EMAC_MAC_CTL0_REG);

    /* set MAC CTL1 */
    reg_val = readl(db->membase + EMAC_MAC_CTL1_REG);
    reg_val |= EMAC_MAC_CTL1_LEN_CHECK_EN;
    reg_val |= EMAC_MAC_CTL1_CRC_EN;
    reg_val |= EMAC_MAC_CTL1_PAD_EN;
    writel(reg_val, db->membase + EMAC_MAC_CTL1_REG);

    /* set up IPGT */
    writel(EMAC_MAC_IPGT_FULL_DUPLEX, db->membase + EMAC_MAC_IPGT_REG);

    /* set up IPGR */
    writel((EMAC_MAC_IPGR_IPG1 << 8) | EMAC_MAC_IPGR_IPG2, db->membase + EMAC_MAC_IPGR_REG);

    /* set up Collison window */
    writel((EMAC_MAC_CLRT_COLLISION_WINDOW << 8) | EMAC_MAC_CLRT_RM, db->membase + EMAC_MAC_CLRT_REG);

    /* set up Max Frame Length */
    writel(EMAC_MAX_FRAME_LEN, db->membase + EMAC_MAC_MAXF_REG);

    return 0;
}


/**
 * @brief 上电初始化 EMAC 控制器
 *
 * @details 置 RX_CTL 的 bit3 冲刷 RX FIFO；清除 MAC_CTL0 的软复位位；
 *          把 MAC_MCFG 的 bit2 至 bit5 设为 0xD 以配置 MII 时钟；RX_FBC
 *          写 0 清接收计数；INT_CTL 写 0 关闭全部中断并把 INT_STA 回写以
 *          清除挂起状态；随后调用 emac_setup()，把 dev_addr 的前 3 字节与
 *          后 3 字节分别写入 MAC_A1、MAC_A0，最后延时 1 毫秒。
 *
 * @param[in] ndev 网络设备，提供 MAC 地址与寄存器基址
 *
 * @return 恒返回 0，调用者忽略该返回值
 */


static uint32_t emac_powerup(struct net_device *ndev)
{
    struct emac_board_info *db = netdev_private(ndev);
    uint32_t                reg_val;

    /* initial EMAC */
    /* flush RX FIFO */
    reg_val = readl(db->membase + EMAC_RX_CTL_REG);
    reg_val |= 0x8;
    writel(reg_val, db->membase + EMAC_RX_CTL_REG);
    udelay(1);

    /* initial MAC */
    /* soft reset MAC */
    reg_val = readl(db->membase + EMAC_MAC_CTL0_REG);
    reg_val &= ~EMAC_MAC_CTL0_SOFT_RESET;
    writel(reg_val, db->membase + EMAC_MAC_CTL0_REG);

    /* set MII clock */
    reg_val = readl(db->membase + EMAC_MAC_MCFG_REG);
    reg_val &= (~(0xf << 2));
    reg_val |= (0xD << 2);
    writel(reg_val, db->membase + EMAC_MAC_MCFG_REG);

    /* clear RX counter */
    writel(0x0, db->membase + EMAC_RX_FBC_REG);

    /* disable all interrupt and clear interrupt status */
    writel(0, db->membase + EMAC_INT_CTL_REG);
    reg_val = readl(db->membase + EMAC_INT_STA_REG);
    writel(reg_val, db->membase + EMAC_INT_STA_REG);

    udelay(1);

    /* set up EMAC */
    emac_setup(ndev);

    /* set mac_address to chip */
    writel(ndev->dev_addr[0] << 16 | ndev->dev_addr[1] << 8 | ndev->dev_addr[2], db->membase + EMAC_MAC_A1_REG);
    writel(ndev->dev_addr[3] << 16 | ndev->dev_addr[4] << 8 | ndev->dev_addr[5], db->membase + EMAC_MAC_A0_REG);

    mdelay(1);

    return 0;
}

#if 0

/**
 * @brief 修改 MAC 地址（未编译）
 *
 * @details 位于 #if 0 块中，不参与编译。逻辑为：设备正在运行时返回
 *          -EBUSY；否则把 sockaddr 中的 sa_data 拷贝到 dev->dev_addr，并把
 *          地址高低两半分别写入 MAC_A1、MAC_A0。
 *
 * @param[in] dev 网络设备
 * @param[in] p 指向 sockaddr 的新地址
 *
 * @return 成功返回 0，设备运行中返回 -EBUSY
 */


static int emac_set_mac_address(struct net_device *dev, void *p)
{
    struct sockaddr *addr = p;
    struct emac_board_info *db = netdev_private(dev);

    if (netif_running(dev))
        return -EBUSY;

    memcpy(dev->dev_addr, addr->sa_data, ETH_ALEN);

    writel(dev->dev_addr[0] << 16 | dev->dev_addr[1] << 8 | dev->
           dev_addr[2], db->membase + EMAC_MAC_A1_REG);
    writel(dev->dev_addr[3] << 16 | dev->dev_addr[4] << 8 | dev->
           dev_addr[5], db->membase + EMAC_MAC_A0_REG);

    return 0;
}
#endif


/**
 * @brief 使能 EMAC 收发与接收中断
 *
 * @details 在关中断的自旋锁内先调用 emac_update_speed()、
 *          emac_update_duplex() 同步 PHY 参数，再向 EMAC_CTL_REG 置起
 *          RESET、TX_EN、RX_EN，最后向 EMAC_INT_CTL_REG 置起低 4 位与
 *          bit8（RX Hlevel）中断使能。
 *
 * @param[in] dev 网络设备
 */

static void emac_init_device(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    uint64_t                flags;
    uint32_t                reg_val;

    spin_lock_irq_save(&db->lock, flags);

    emac_update_speed(dev);
    emac_update_duplex(dev);

    /* enable RX/TX */
    reg_val = readl(db->membase + EMAC_CTL_REG);
    writel(reg_val | EMAC_CTL_RESET | EMAC_CTL_TX_EN | EMAC_CTL_RX_EN, db->membase + EMAC_CTL_REG);

    /* enable RX/TX0/RX Hlevel interrup */
    reg_val = readl(db->membase + EMAC_INT_CTL_REG);
    reg_val |= (0xf << 0) | (0x01 << 8);
    writel(reg_val, db->membase + EMAC_INT_CTL_REG);

    spin_unlock_irq_restore(&db->lock, flags);
}


/**
 * @brief 发送看门狗超时处理
 *
 * @details netif_msg_timer 恒为 1，因此总会上报发送超时。随后在关中断的
 *          自旋锁内停止发送队列、复位控制器、重新初始化设备，刷新
 *          trans_start 并唤醒队列。复位会丢弃尚未发出的数据。
 *
 * @param[in] dev 网络设备
 */

static void emac_timeout(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    uint64_t                flags;

    if (netif_msg_timer(db)) {
        dev_err(db->pdev, "tx time out.\n");
    }

    /* Save previous register address */
    spin_lock_irq_save(&db->lock, flags);

    netif_stop_queue(dev);
    emac_reset(db);
    emac_init_device(dev);
    /* We can accept TX packets again */
    dev->trans_start = jiffies;
    netif_wake_queue(dev);

    /* Restore previous register address */
    spin_unlock_irq_restore(&db->lock, flags);
}


/**
 * @brief 把 skb 写入两通道 TX FIFO 并启动发送
 *
 * @details tx_fifo_stat 的低 2 位表示两个发送通道的占用情况。两位都为 1
 *          时无空闲通道，返回 1（NETDEV_TX_BUSY）且不释放 skb。否则选择
 *          通道 0 或 1，在关中断的自旋锁内写 EMAC_TX_INS_REG 选择通道，
 *          用 emac_outblock_32bit() 把 skb 数据写入 TX_IO_DATA，累计
 *          tx_bytes 并置占用位；通道 0 写 TX_PL0 并置 TX_CTL0 的启动位，
 *          通道 1 写 TX_PL1 并置 TX_CTL1 的启动位，两者都会刷新
 *          trans_start。两通道都被占用后停止发送队列，解锁并释放 skb。
 *
 * @param[in] skb 待发送的数据包
 * @param[in] dev 网络设备
 *
 * @return 正常接管返回 NETDEV_TX_OK（0），FIFO 已满返回 1
 *         （NETDEV_TX_BUSY）
 */

static int emac_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    uint64_t                channel;
    uint64_t                flags;

    channel = db->tx_fifo_stat & 3;

    if (channel == 3) {
        return 1;
    }

    channel = (channel == 1 ? 1 : 0);

    spin_lock_irq_save(&db->lock, flags);

    writel(channel, db->membase + EMAC_TX_INS_REG);

    emac_outblock_32bit(db->membase + EMAC_TX_IO_DATA_REG, skb_data(skb), skb_len(skb));
    dev->stats.tx_bytes += skb_len(skb);

    db->tx_fifo_stat |= 1 << channel;

    /* TX control: First packet immediately send, second packet queue */
    if (channel == 0) {
        /* set TX len */
        writel(skb_len(skb), db->membase + EMAC_TX_PL0_REG);

        /* start translate from fifo to phy */
        writel(readl(db->membase + EMAC_TX_CTL0_REG) | 1, db->membase + EMAC_TX_CTL0_REG);

        /* save the time stamp */
        dev->trans_start = jiffies;
    } else if (channel == 1) {
        /* set TX len */
        writel(skb_len(skb), db->membase + EMAC_TX_PL1_REG);

        /* start translate from fifo to phy */
        writel(readl(db->membase + EMAC_TX_CTL1_REG) | 1, db->membase + EMAC_TX_CTL1_REG);

        /* save the time stamp */
        dev->trans_start = jiffies;
    }

    if ((db->tx_fifo_stat & 3) == 3) {
        /* Second packet */
        netif_stop_queue(dev);
    }

    spin_unlock_irq_restore(&db->lock, flags);

    /* free this SKB */
    dev_kfree_skb(skb);

    return NETDEV_TX_OK;
}


/**
 * @brief 处理发送完成中断
 *
 * @details 取 tx_status 的低 2 位作为已完成通道掩码，清除 tx_fifo_stat 中
 *          对应占用位；两位同时完成时 tx_packets 加 2，否则加 1；最后唤醒
 *          发送队列。调试打印受 netif_msg_tx_done（恒为 0）控制，并且同样
 *          引用了结构体中不存在的 db->dev 成员。
 *
 * @param[in] dev 网络设备
 * @param[in] db 板级信息
 * @param[in] tx_status 中断状态寄存器值，低 2 位表示完成的发送通道
 */

static void emac_tx_done(struct net_device *dev, struct emac_board_info *db, uint32_t tx_status)
{
    /* One packet sent complete */
    db->tx_fifo_stat &= ~(tx_status & 3);

    if (3 == (tx_status & 3)) {
        dev->stats.tx_packets += 2;
    } else {
        dev->stats.tx_packets++;
    }

    if (netif_msg_tx_done(db)) {
        dev_dbg(db->dev, "tx done, NSR %02x\n", tx_status);
    }

    netif_wake_queue(dev);
}


/**
 * @brief 轮询 RX FIFO 并把完整数据包上交协议栈
 *
 * @details 在 for(;;) 循环中反复读取 EMAC_RX_FBC_REG 获取待收帧数。若
 *          db->skb_last 非空且 rxlen_last 大于 0，则累计字节数、调用
 *          netif_rx() 上交上一帧，然后清空该缓存并关闭 RX DMA；本文件中
 *          没有任何代码给 skb_last 赋值，因此该分支实际不会执行。帧数为 0
 *          时置 emacrx_completed_flag 为 1、重新使能中断，再读一次仍为 0
 *          就返回。读取 RX_IO_DATA 头部，若不等于
 *          EMAC_UNDOCUMENTED_MAGIC，则关闭 RX、置 RX_CTL 的 bit3 冲刷
 *          FIFO 并轮询等待其自清、重新使能 RX 与中断、置完成标志后返回。
 *          头部合法时按 32 位块读出 rxhdr，解析长度与状态：长度小于 0x40
 *          视为 runt，状态缺少 OK 位时按 CRC 错误或长度错误累加统计。
 *          随后分配 rxlen + 4 的 skb，好包则预留 2 字节、skb_put(rxlen - 4)
 *          后再以 emac_inblock_32bit() 读取 rxlen 字节（向上取整到 4 字节），
 *          累计 rx_bytes、调用 netif_rx() 上交，然后继续下一轮。
 *
 * @param[in] dev 网络设备
 *
 * @note 坏包或分配失败时已申请的 skb 不会被释放，循环继续下一帧；另外
 *       skb_put() 声明的长度是 rxlen - 4，而实际按 4 字节对齐读取 rxlen
 *       字节，读取长度与 skb 尾部空间不一致。属代码现状，本批仅登记不改。
 */

static void emac_rx(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    struct sk_buff         *skb;
    uint8_t                *rdptr;
    bool                    good_packet;
    static int              rxlen_last;
    uint32_t                reg_val;
    uint32_t                rxhdr, rxstatus, rxcount, rxlen;

    /* Check packet ready or not */
    for (;;) {
        /* race warning: the first packet might arrive with
         * the interrupts disabled, but the second will fix
         * it
         */
        rxcount = readl(db->membase + EMAC_RX_FBC_REG);

        if (netif_msg_rx_status(db)) {
            dev_dbg(db->dev, "RXCount: %x\n", rxcount);
        }

        if ((db->skb_last != NULL) && (rxlen_last > 0)) {
            dev->stats.rx_bytes += rxlen_last;

#if 0
            /* Pass to upper layer */
            db->skb_last->protocol = eth_type_trans(db->skb_last,
                                                    dev);
            netif_rx(db->skb_last);
#endif
            netif_rx(db->skb_last, dev);

            dev->stats.rx_packets++;
            db->skb_last = NULL;
            rxlen_last   = 0;

            reg_val      = readl(db->membase + EMAC_RX_CTL_REG);
            reg_val &= ~EMAC_RX_CTL_DMA_EN;
            writel(reg_val, db->membase + EMAC_RX_CTL_REG);
        }

        if (!rxcount) {
            db->emacrx_completed_flag = 1;
            reg_val                   = readl(db->membase + EMAC_INT_CTL_REG);
            reg_val |= (0xf << 0) | (0x01 << 8);
            writel(reg_val, db->membase + EMAC_INT_CTL_REG);

            /* had one stuck? */
            rxcount = readl(db->membase + EMAC_RX_FBC_REG);

            if (!rxcount) {
                return;
            }
        }

        reg_val = readl(db->membase + EMAC_RX_IO_DATA_REG);

        if (netif_msg_rx_status(db)) {
            dev_dbg(db->dev, "receive header: %x\n", reg_val);
        }

        if (reg_val != EMAC_UNDOCUMENTED_MAGIC) {
            /* disable RX */
            reg_val = readl(db->membase + EMAC_CTL_REG);
            writel(reg_val & ~EMAC_CTL_RX_EN, db->membase + EMAC_CTL_REG);

            /* Flush RX FIFO */
            reg_val = readl(db->membase + EMAC_RX_CTL_REG);
            writel(reg_val | (1 << 3), db->membase + EMAC_RX_CTL_REG);

            do {
                reg_val = readl(db->membase + EMAC_RX_CTL_REG);
            } while (reg_val & (1 << 3));

            /* enable RX */
            reg_val = readl(db->membase + EMAC_CTL_REG);
            writel(reg_val | EMAC_CTL_RX_EN, db->membase + EMAC_CTL_REG);
            reg_val = readl(db->membase + EMAC_INT_CTL_REG);
            reg_val |= (0xf << 0) | (0x01 << 8);
            writel(reg_val, db->membase + EMAC_INT_CTL_REG);

            db->emacrx_completed_flag = 1;

            return;
        }

        /* A packet ready now  & Get status/length */
        good_packet = true;

        emac_inblock_32bit(db->membase + EMAC_RX_IO_DATA_REG, &rxhdr, sizeof(rxhdr));

        if (netif_msg_rx_status(db)) {
            dev_dbg(db->dev, "rxhdr: %x\n", *((int *)(&rxhdr)));
        }

        rxlen    = EMAC_RX_IO_DATA_LEN(rxhdr);
        rxstatus = EMAC_RX_IO_DATA_STATUS(rxhdr);

        if (netif_msg_rx_status(db)) {
            dev_dbg(db->dev, "RX: status %02x, length %04x\n", rxstatus, rxlen);
        }

        /* Packet Status check */
        if (rxlen < 0x40) {
            good_packet = false;

            if (netif_msg_rx_err(db)) {
                dev_dbg(db->dev, "RX: Bad Packet (runt)\n");
            }
        }

        if (unlikely(!(rxstatus & EMAC_RX_IO_DATA_STATUS_OK))) {
            good_packet = false;

            if (rxstatus & EMAC_RX_IO_DATA_STATUS_CRC_ERR) {
                if (netif_msg_rx_err(db)) {
                    dev_dbg(db->dev, "crc error\n");
                }

                dev->stats.rx_crc_errors++;
            }

            if (rxstatus & EMAC_RX_IO_DATA_STATUS_LEN_ERR) {
                if (netif_msg_rx_err(db)) {
                    dev_dbg(db->dev, "length error\n");
                }

                dev->stats.rx_length_errors++;
            }
        }

        /* Move data from EMAC */
        skb = dev_alloc_skb(rxlen + 4);

        if (good_packet && skb) {
            skb_reserve(skb, 2);
            rdptr = (uint8_t *)skb_put(skb, rxlen - 4);

            /* Read received packet from RX SRAM */
            if (netif_msg_rx_status(db)) {
                dev_dbg(db->dev, "RxLen %x\n", rxlen);
            }

            emac_inblock_32bit(db->membase + EMAC_RX_IO_DATA_REG, rdptr, rxlen);
            dev->stats.rx_bytes += rxlen;

#if 0
            /* Pass to upper layer */
            skb->protocol = eth_type_trans(skb, dev);
            netif_rx(skb);
#endif
            netif_rx(skb, dev);

            dev->stats.rx_packets++;
        }
    }
}


/**
 * @brief EMAC 中断服务程序
 *
 * @details 持有自旋锁并关中断后，先向 INT_CTL 写 0 关闭全部中断，再读
 *          INT_STA 并回写清除。bit8 置位且 emacrx_completed_flag 为 1 时，
 *          清标志并调用 emac_rx()；bit0 或 bit1 置位时调用 emac_tx_done()；
 *          bit2 或 bit3 置位时打印 " ab " 及状态值。处理完成后仅当
 *          emacrx_completed_flag 为 1 时才重新使能低 4 位与 bit8 中断，
 *          最后解锁并返回 IRQ_HANDLED。
 *
 * @param[in] irq 中断号
 * @param[in] dev_id 注册中断时传入的网络设备指针
 *
 * @return 恒返回 IRQ_HANDLED
 */


static irqreturn_t emac_interrupt(int irq, void *dev_id)
{
    struct net_device      *dev = dev_id;
    struct emac_board_info *db  = netdev_private(dev);
    int                     int_status;
    uint64_t                flags;
    uint32_t                reg_val;

    /* A real interrupt coming */

    /* holders of db->lock must always block IRQs */
    spin_lock_irq_save(&db->lock, flags);

    /* Disable all interrupts */
    writel(0, db->membase + EMAC_INT_CTL_REG);

    /* Got EMAC interrupt status */
    /* Got ISR */
    int_status = readl(db->membase + EMAC_INT_STA_REG);
    /* Clear ISR status */
    writel(int_status, db->membase + EMAC_INT_STA_REG);

    if (netif_msg_intr(db)) {
        dev_dbg(db->dev, "emac interrupt %02x\n", int_status);
    }

    /* Received the coming packet */
    if ((int_status & 0x100) && (db->emacrx_completed_flag == 1)) {
        /* carrier lost */
        db->emacrx_completed_flag = 0;
        emac_rx(dev);
    }

    /* Transmit Interrupt check */
    if (int_status & (0x01 | 0x02)) {
        emac_tx_done(dev, db, int_status);
    }

    if (int_status & (0x04 | 0x08)) {
        // netdev_info(dev, " ab : %x\n", int_status);
        vmm_printf(" ab : %x\n", int_status);
    }

    /* Re-enable interrupt mask */
    if (db->emacrx_completed_flag == 1) {
        reg_val = readl(db->membase + EMAC_INT_CTL_REG);
        reg_val |= (0xf << 0) | (0x01 << 8);
        writel(reg_val, db->membase + EMAC_INT_CTL_REG);
    }

    spin_unlock_irq_restore(&db->lock, flags);

    return IRQ_HANDLED;
}

#ifdef CONFIG_NET_POLL_CONTROLLER

/**
 * @brief 供 netconsole 使用的轮询式收包入口
 *
 * @details 仅在 CONFIG_NET_POLL_CONTROLLER 打开时编译。先后调用
 *          disable_irq()、emac_interrupt()、enable_irq()，在关中断上下文
 *          中直接执行一次中断处理。
 *
 * @param[in] dev 网络设备
 */

static void emac_poll_controller(struct net_device *dev)
{
    disable_irq(dev->irq);
    emac_interrupt(dev->irq, dev);
    enable_irq(dev->irq);
}
#endif


/**
 * @brief 打开网络设备
 *
 * @details 先申请中断，失败返回 VMM_ERR_FAIL；随后复位控制器、初始化
 *          收发与中断，再调用 emac_mdio_probe() 连接 PHY。PHY 连接失败时
 *          直接返回错误码但没有释放已申请的中断。全部成功后启动 PHY 状态
 *          机并允许发送队列出包。
 *
 * @param[in] dev 网络设备
 *
 * @return 成功返回 0，失败返回负错误码或 VMM_ERR_FAIL
 *
 * @note PHY 探测失败路径缺少 free_irq()，会造成中断资源泄漏。属代码现状，
 *       本批仅登记不改。
 */

static int emac_open(struct net_device *dev)
{
    struct emac_board_info *db = netdev_private(dev);
    int                     ret;

    if (netif_msg_ifup(db)) {
        dev_dbg(db->dev, "enabling %s\n", dev->name);
    }

    if (request_irq(dev->irq, &emac_interrupt, 0, dev->name, dev)) {
        return VMM_ERR_FAIL;
    }

    /* Initialize EMAC board */
    emac_reset(db);
    emac_init_device(dev);

    ret = emac_mdio_probe(dev);

    if (ret < 0) {
        // netdev_err(dev, "cannot probe MDIO bus\n");
        vmm_printf("cannot probe MDIO bus\n");
        return ret;
    }

    phy_start(db->phy_dev);
    netif_start_queue(dev);

    return 0;
}


/**
 * @brief 关闭 EMAC 的中断与收发
 *
 * @details 向 INT_CTL 写 0 关闭全部中断，读 INT_STA 并回写清除挂起状态，
 *          再清除 CTL 中的 TX_EN、RX_EN 与 RESET 位停止收发。
 *
 * @param[in] dev 网络设备
 */


static void emac_shutdown(struct net_device *dev)
{
    uint32_t                reg_val;
    struct emac_board_info *db = netdev_private(dev);

    /* Disable all interrupt */
    writel(0, db->membase + EMAC_INT_CTL_REG);

    /* clear interupt status */
    reg_val = readl(db->membase + EMAC_INT_STA_REG);
    writel(reg_val, db->membase + EMAC_INT_STA_REG);

    /* Disable RX/TX */
    reg_val = readl(db->membase + EMAC_CTL_REG);
    reg_val &= ~(EMAC_CTL_TX_EN | EMAC_CTL_RX_EN | EMAC_CTL_RESET);
    writel(reg_val, db->membase + EMAC_CTL_REG);
}


/**
 * @brief 停止网络设备
 *
 * @details 依次停止发送队列、关闭载波、停止 PHY 状态机、断开 PHY、关闭
 *          控制器中断与收发，最后释放中断。与 emac_open() 的申请顺序相反。
 *
 * @param[in] ndev 网络设备
 *
 * @return 恒返回 0
 */

static int emac_stop(struct net_device *ndev)
{
    struct emac_board_info *db = netdev_private(ndev);

    if (netif_msg_ifdown(db)) {
        dev_dbg(db->dev, "shutting down %s\n", ndev->name);
    }

    netif_stop_queue(ndev);
    netif_carrier_off(ndev);

    phy_stop(db->phy_dev);

    emac_mdio_remove(ndev);

    emac_shutdown(ndev);

    free_irq(ndev->irq, ndev);

    return 0;
}

static const struct net_device_ops emac_netdev_ops = {
    .ndo_open          = emac_open,
    .ndo_stop          = emac_stop,
    .ndo_start_xmit    = emac_start_xmit,
    .ndo_tx_timeout    = emac_timeout,
    .ndo_do_ioctl      = emac_ioctl,
    .ndo_change_mtu    = eth_change_mtu,
    .ndo_validate_addr = eth_validate_addr,
#if 0
    .ndo_set_mac_address    = emac_set_mac_address,
#ifdef CONFIG_NET_POLL_CONTROLLER
    .ndo_poll_controller    = emac_poll_controller,
#endif
#endif
};


/**
 * @brief 探测并注册 sun4i EMAC 网络设备
 *
 * @details 分配 net_device 并在私有区保存 emac_board_info：复制设备名、
 *          设置父设备、清零私有区、初始化自旋锁。通过
 *          vmm_device_tree_request_regmap() 获取寄存器基址，失败直接返回
 *          -ENOMEM 且不释放已分配的 netdev；解析 IRQ，为 0 时置 -ENODEV
 *          跳转到 out；clock_get() 失败也跳 out，但此时 ret 仍为 0；成功
 *          则使能时钟。解析 "phy" phandle，缺失返回 -ENODEV。从设备树读取
 *          MAC 地址，无效时生成随机地址并打印。随后置完成标志、上电、复位、
 *          调用 ether_setup()、安装 netdev_ops、看门狗与 ethtool 操作，
 *          保存驱动数据并关闭载波，最后 register_netdev()，失败转 -ENODEV。
 *          out 标签只释放 netdev 并返回 ret，不关闭时钟、不释放 IRQ。
 *
 * @param[in] pdev 匹配到的设备树设备
 *
 * @return 注册成功返回 0，失败返回负错误码
 *
 * @note clock_get() 失败路径中 ret 未被赋值，probe 会向上返回 0 表示成功；
 *       regmap 获取失败路径未释放 netdev。属代码现状，本批仅登记不改。
 */

static int emac_probe(vmm_device_t *pdev)
{
    struct device_node     *np = pdev->of_node;
    struct emac_board_info *db;
    struct net_device      *ndev;
    int                     ret = 0;
    const char             *mac_addr;
    virtual_addr_t          reg_addr;

    ndev = alloc_etherdev(sizeof(struct emac_board_info));

    if (!ndev) {
        dev_err(pdev, "%s: could not allocate device.\n", __func__);
        return -ENOMEM;
    }

    strlcpy(ndev->name, pdev->name, sizeof(ndev->name));

    SET_NETDEV_DEV(ndev, pdev);

    db = netdev_private(ndev);
    memset(db, 0, sizeof(*db));

    db->ndev = ndev;
    db->pdev = pdev;

    spin_lock_init(&db->lock);

    if ((ret = vmm_device_tree_request_regmap(np, &reg_addr, 0, "Sun4i EMAC"))) {
        vmm_printf("%s: Failed to ioreamp\n", __func__);
        return -ENOMEM;
    }

    db->membase     = (void *)reg_addr;

    /* fill in parameters for net-dev structure */
    ndev->base_addr = (uint64_t)db->membase;

    ndev->irq       = irq_of_parse_and_map(np, 0);

    if (!ndev->irq) {
        vmm_printf("%s: No irq resource\n", __func__);
        ret = -ENODEV;
        goto out;
    }

    db->clk = clock_get(pdev, NULL);

    if (IS_ERR(db->clk)) {
        goto out;
    }

    clock_prepare_enable(db->clk);

    db->phy_node = vmm_device_tree_parse_phandle(np, "phy", 0);

    if (!db->phy_node) {
        dev_err(pdev, "%s: no associated PHY\n", __func__);
        ret = -ENODEV;
        goto out;
    }

    /* Read MAC-address from DT */
    mac_addr = of_get_mac_address(np);

    if (mac_addr) {
        memcpy(ndev->dev_addr, mac_addr, ETH_ALEN);
    }

    /* Check if the MAC address is valid, if not get a random one */
    if (!is_valid_ether_addr(ndev->dev_addr)) {
        eth_hw_addr_random(ndev);
        dev_info(pdev, "using random MAC address: ");
        print_mac_address_fmt(ndev->dev_addr);
    }

    db->emacrx_completed_flag = 1;
    emac_powerup(ndev);
    emac_reset(db);

    ether_setup(ndev);

    ndev->netdev_ops     = &emac_netdev_ops;
    ndev->watchdog_timeo = msecs_to_jiffies(watchdog);
    ndev->ethtool_ops    = &emac_ethtool_ops;

    platform_set_drvdata(pdev, ndev);

    /* Carrier starts down, phylib will bring it up */
    netif_carrier_off(ndev);

    ret = register_netdev(ndev);

    if (ret) {
        dev_err(pdev, "%s: Registering netdev failed!\n", __func__);
        ret = -ENODEV;
        goto out;
    }

    dev_info(pdev, "%s: at %p, IRQ %d MAC: ", ndev->name, db->membase, ndev->irq);
    print_mac_address_fmt(ndev->dev_addr);

    return 0;

out:
    dev_err(pdev, "%s: not found (%d).\n", __func__, ret);
    free_netdev(ndev);

    return ret;
}


/**
 * @brief 注销并释放网络设备
 *
 * @details 从平台数据取出 net_device，调用 unregister_netdev() 与
 *          free_netdev()，随后打印释放信息。没有 clock_disable() 或
 *          clock_put() 调用，探测阶段使能的时钟保持开启。
 *
 * @param[in] pdev 设备树设备
 *
 * @return 恒返回 0
 *
 * @note 移除路径未关闭时钟，属代码现状，本批仅登记不改。
 */


static int emac_remove(vmm_device_t *pdev)
{
    struct net_device *ndev = platform_get_drvdata(pdev);

    unregister_netdev(ndev);
    free_netdev(ndev);

    dev_dbg(pdev, "released and freed device\n");
    return 0;
}

#if 0

/**
 * @brief 挂起设备（未编译）
 *
 * @details 位于 #if 0 块中，不参与编译。逻辑为关闭载波、从设备模型摘除
 *          设备并调用 emac_shutdown() 停止收发。
 *
 * @param[in] dev 平台设备
 * @param[in] state 电源管理消息
 *
 * @return 恒返回 0
 */


static int emac_suspend(struct platform_device *dev, pm_message_t state)
{
    struct net_device *ndev = platform_get_drvdata(dev);

    netif_carrier_off(ndev);
    netif_device_detach(ndev);
    emac_shutdown(ndev);

    return 0;
}


/**
 * @brief 恢复设备（未编译）
 *
 * @details 位于 #if 0 块中，不参与编译。逻辑为复位控制器、重新初始化收发
 *          与中断，并把设备重新挂回设备模型。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒返回 0
 */


static int emac_resume(struct platform_device *dev)
{
    struct net_device *ndev = platform_get_drvdata(dev);
    struct emac_board_info *db = netdev_private(ndev);

    emac_reset(db);
    emac_init_device(ndev);
    netif_device_attach(ndev);

    return 0;
}
#endif

static struct vmm_device_tree_nodeid emac_of_match[] = {
    {.compatible = "allwinner,sun4i-emac"},
    {/* end of list */},
};

static vmm_driver_t emac_driver = {
    .name        = "sun4i-emac",
    .match_table = emac_of_match,
    .probe       = emac_probe,
    .remove      = emac_remove,
};


/**
 * @brief 驱动模块初始化入口
 *
 * @details 向 VMM 设备模型注册 emac_driver，其匹配表仅包含
 *          "allwinner,sun4i-emac" 一个 compatible 字符串。
 *
 * @return 注册结果，0 表示成功，负值表示失败
 */


static int __init emac_driver_init(void)
{
    return vmm_device_driver_register_driver(&emac_driver);
}


/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */












static void __exit emac_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&emac_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
