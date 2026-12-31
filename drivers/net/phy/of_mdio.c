/**
 * @file drivers/net/phy/of_mdio.c
 * @brief 中文简要说明
 */
/*
 * OF helpers for the MDIO (Ethernet PHY) API
 *
 * Copyright (c) 2009 Secret Lab Technologies, Ltd.
 *
 * This file is released under the GPLv2
 *
 * This file provides helper functions for extracting PHY device information
 * out of the OpenFirmware device tree and using it to populate an mii_bus.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/of_mdio.h>
#include <linux/phy.h>

#if 0
MODULE_AUTHOR("Grant Likely <grant.likely@secretlab.ca>");
MODULE_LICENSE("GPL");
#endif

/**
 * @brief 注册 MDIO 总线，并按设备树子节点创建 PHY 设备
 *
 * @details 先把 phy_mask 置为全 1 禁止自动探测、把所有 irq 复位为 PHY_POLL，
 *          记录设备树节点后注册总线。随后遍历可用子节点：要求 @c reg 属性
 *          至少 4 字节且地址小于 32，解析中断（失败则用 PHY_POLL），按
 *          compatible 判断是否 Clause 45，取得并注册 phy_device，失败时释放
 *          该 PHY。若存在缺少合法 reg 的子节点，则再遍历一遍这些节点，对
 *          每个未占用的地址逐一探测并注册，成功一个即处理下一个节点。
 *
 * @param[in] mdio 待注册的 MII 总线
 * @param[in] np MDIO 总线的设备树节点
 *
 * @return 总线注册失败返回其错误码，其余情况返回 0
 */
int of_mdiobus_register(struct mii_bus *mdio, struct device_node *np)
{
    struct phy_device  *phy;
    struct device_node *child;
    const __be32       *paddr;
    uint32_t            addr;
    bool                is_c45, scanphys = false;
    int                 rc, i, len;

    /* Mask out all PHYs from auto probing.  Instead the PHYs listed in
     * the device tree are populated after the bus has been registered */
    mdio->phy_mask = ~0;

    /* Clear all the IRQ properties */
    if (mdio->irq) {
        for (i = 0; i < PHY_MAX_ADDR; i++) {
            mdio->irq[i] = PHY_POLL;
        }
    }

    mdio->dev.of_node = np;

    /* Register the MDIO bus */
    rc                = mdiobus_register(mdio);

    if (rc) {
        return rc;
    }

    /* Loop over the child nodes and register a phy_device for each one */
    for_each_available_child_of_node(np, child)
    {
        /* A PHY must have a reg property in the range [0-31] */
        paddr = of_get_property(child, "reg", &len);

        if (!paddr || len < sizeof(*paddr)) {
            scanphys = true;
            dev_err(&mdio->dev, "%s has invalid PHY address\n", child->name);
            continue;
        }

        addr = be32_to_cpup(paddr);

        if (addr >= 32) {
            dev_err(&mdio->dev, "%s PHY address %i is too large\n", child->name, addr);
            continue;
        }

        if (mdio->irq) {
            mdio->irq[addr] = irq_of_parse_and_map(child, 0);

            if (!mdio->irq[addr]) {
                mdio->irq[addr] = PHY_POLL;
            }
        }

        is_c45 = of_device_is_compatible(child, "ethernet-phy-ieee802.3-c45");
        phy    = get_phy_device(mdio, addr, is_c45);

        if (!phy || IS_ERR(phy)) {
            dev_err(&mdio->dev, "cannot get PHY at address %i\n", addr);
            continue;
        }

        /* Associate the OF node with the device structure so it
         * can be looked up later */
        of_node_get(child);
        phy->dev.of_node = child;

        /* All data is now stored in the phy struct; register it */
        rc               = phy_device_register(phy);

        if (rc) {
            phy_device_free(phy);
            of_node_put(child);
            continue;
        }

        dev_dbg(&mdio->dev, "registered phy %s at address %i\n", child->name, addr);
    }

    if (!scanphys) {
        return 0;
    }

    /* auto scan for PHYs with empty reg property */
    for_each_available_child_of_node(np, child)
    {
        /* Skip PHYs with reg property set */
        paddr = of_get_property(child, "reg", &len);

        if (paddr) {
            continue;
        }

        is_c45 = of_device_is_compatible(child, "ethernet-phy-ieee802.3-c45");

        for (addr = 0; addr < PHY_MAX_ADDR; addr++) {
            /* skip already registered PHYs */
            if (mdio->phy_map[addr]) {
                continue;
            }

            /* be noisy to encourage people to set reg property */
            dev_info(&mdio->dev, "scan phy %s at address %i\n", child->name, addr);

            phy = get_phy_device(mdio, addr, is_c45);

            if (!phy || IS_ERR(phy)) {
                continue;
            }

            if (mdio->irq) {
                mdio->irq[addr] = irq_of_parse_and_map(child, 0);

                if (!mdio->irq[addr]) {
                    mdio->irq[addr] = PHY_POLL;
                }
            }

            /* Associate the OF node with the device structure so it
             * can be looked up later */
            of_node_get(child);
            phy->dev.of_node = child;

            /* All data is now stored in the phy struct;
             * register it */
            rc               = phy_device_register(phy);

            if (rc) {
                phy_device_free(phy);
                of_node_put(child);
                continue;
            }

            dev_info(&mdio->dev, "registered phy %s at address %i\n", child->name, addr);
            break;
        }
    }

    return 0;
}

EXPORT_SYMBOL(of_mdiobus_register);

/**
 * @brief 设备匹配回调，判断设备的设备树节点是否等于给定节点
 *
 * @details 供 bus_find_device 使用，直接比较 @c dev->of_node 与 @p phy_np。
 *
 * @param[in] dev 候选设备
 * @param[in] phy_np 目标设备树节点
 *
 * @return 节点相同返回 1，否则返回 0
 */
static int of_phy_match(struct device *dev, void *phy_np)
{
    return dev->of_node == phy_np;
}

/**
 * @brief 根据设备树节点查找对应的 phy_device
 *
 * @details 节点为空时直接返回 NULL；否则在 mdio_bus_type 总线上以
 *          of_phy_match 为匹配函数查找设备，找到后转换为 phy_device 返回。
 *
 * @param[in] phy_np PHY 的设备树节点
 *
 * @return 找到返回 phy_device 指针，否则返回 NULL
 */
struct phy_device *of_phy_find_device(struct device_node *phy_np)
{
    struct device *d;

    if (!phy_np) {
        return NULL;
    }

    d = bus_find_device(&mdio_bus_type, NULL, phy_np, of_phy_match);
    return d ? to_phy_device(d) : NULL;
}

EXPORT_SYMBOL(of_phy_find_device);

/**
 * @brief 连接设备树中描述的 PHY
 *
 * @details 先由节点查找 phy_device，找不到返回 NULL；再调用 phy_connect_direct
 *          把 PHY 绑定到网络设备并登记链路状态回调，连接失败返回 NULL。
 *
 * @param[in] dev 申请该 PHY 的网络设备
 * @param[in] phy_np PHY 的设备树节点
 * @param[in] hndlr 链路状态变化回调
 * @param[in] flags 连接标志（本实现未使用）
 * @param[in] iface PHY 与 MAC 之间的数据接口类型
 *
 * @return 成功返回 phy_device 指针，失败返回 NULL
 */
struct phy_device *of_phy_connect(
    struct net_device *dev, struct device_node *phy_np, void (*hndlr)(struct net_device *), uint32_t flags, phy_interface_t iface)
{
    struct phy_device *phy = of_phy_find_device(phy_np);

    if (!phy) {
        return NULL;
    }

    return phy_connect_direct(dev, phy, hndlr, iface) ? NULL : phy;
}

EXPORT_SYMBOL(of_phy_connect);

/**
 * @brief 依据 fixed-link 属性连接一个固定链路 PHY
 *
 * @details 从网络设备的设备树节点读取 @c fixed-link 属性，要求至少包含一个
 *          32 位单元；取第一个单元作为 PHY 地址，拼出 @c fixed-0:NN 形式的总线
 *          ID，再调用 phy_connect 完成连接。
 *
 * @param[in] dev 申请该 PHY 的网络设备
 * @param[in] hndlr 链路状态变化回调
 * @param[in] iface PHY 与 MAC 之间的数据接口类型
 *
 * @return 成功返回 phy_device 指针，节点或属性缺失、连接失败时返回 NULL
 */
struct phy_device *of_phy_connect_fixed_link(struct net_device *dev, void (*hndlr)(struct net_device *), phy_interface_t iface)
{
    struct device_node *net_np;
    char                bus_id[MII_BUS_ID_SIZE + 3];
    struct phy_device  *phy;
    const __be32       *phy_id;
    int                 size;

    net_np = dev->dev->of_node;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!net_np) {
        return NULL;
    }

    phy_id = of_get_property(net_np, "fixed-link", &size);

    if (!phy_id || size < sizeof(*phy_id)) {
        return NULL;
    }

    sprintf(bus_id, PHY_ID_FMT, "fixed-0", be32_to_cpu(phy_id[0]));

    phy = phy_connect(dev, bus_id, hndlr, iface);
    return IS_ERR(phy) ? NULL : phy;
}

EXPORT_SYMBOL(of_phy_connect_fixed_link);
