/**
 * @file drivers/net/of_net.c
 * @brief 中文简要说明
 */
/*
 * OF helpers for network devices.
 *
 * This file is released under the GPLv2
 *
 * Initially copied out of arch/powerpc/kernel/prom_parse.c
 */
#include <linux/kernel.h>
#include <linux/of_net.h>
#include <linux/phy.h>

/**
 * It maps 'enum phy_interface_t' found in include/linux/phy.h
 * into the device tree binding of 'phy-mode', so that Ethernet
 * device driver can get phy interface from device tree.
 */
static const char *phy_modes[] = {
    [PHY_INTERFACE_MODE_NA]         = "",
    [PHY_INTERFACE_MODE_MII]        = "mii",
    [PHY_INTERFACE_MODE_GMII]       = "gmii",
    [PHY_INTERFACE_MODE_SGMII]      = "sgmii",
    [PHY_INTERFACE_MODE_TBI]        = "tbi",
    [PHY_INTERFACE_MODE_REVMII]     = "rev-mii",
    [PHY_INTERFACE_MODE_RMII]       = "rmii",
    [PHY_INTERFACE_MODE_RGMII]      = "rgmii",
    [PHY_INTERFACE_MODE_RGMII_ID]   = "rgmii-id",
    [PHY_INTERFACE_MODE_RGMII_RXID] = "rgmii-rxid",
    [PHY_INTERFACE_MODE_RGMII_TXID] = "rgmii-txid",
    [PHY_INTERFACE_MODE_RTBI]       = "rtbi",
    [PHY_INTERFACE_MODE_SMII]       = "smii",
};

/**
 * @brief 从设备树节点读取 PHY 接口模式
 *
 * @details 读取节点的 @c phy-mode 属性字符串，在 phy_modes 表中做忽略大小写的
 *          匹配，返回命中项的下标（即 @c phy_interface_t 枚举值）。
 *          属性缺失或字符串无法识别时统一返回 -ENODEV。
 *
 * @param[in] np 设备树节点
 *
 * @return 成功返回 @c phy_interface_t 枚举下标，失败返回 -ENODEV
 */
int of_get_phy_mode(struct device_node *np)
{
    const char *pm;
    int         i;

    pm = vmm_device_tree_attrval(np, "phy-mode");

    if (!pm) {
        return -ENODEV;
    }

    for (i = 0; i < ARRAY_SIZE(phy_modes); i++) {
        if (!strcasecmp(pm, phy_modes[i])) {
            return i;
        }
    }

    return -ENODEV;
}

/**
 * @brief 从设备树节点中挑选一个有效的 MAC 地址
 *
 * @details 依次检查 @c mac-address、@c local-mac-address、@c address 三个属性，
 *          每个属性都要求长度为 6 字节且通过 is_valid_ether_addr 校验
 *          （全零或组播地址会被拒绝），返回第一个满足条件的属性原始数据。
 *          三个属性都不可用时返回 NULL。
 *
 * @param[in] np 设备树节点
 *
 * @return 指向 6 字节 MAC 地址数据的指针，未找到时返回 NULL
 *
 * @note 返回的指针指向设备树属性内部存储，调用者不应修改或释放。
 */
const void */**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









of_get_mac_address(struct device_node *np)
{
    const uint8_t *pp;
    uint32_t       length = 0;

    length                = vmm_device_tree_attrlen(np, "mac-address");
    pp                    = vmm_device_tree_attrval(np, "mac-address");

    if (pp && (length == 6) && is_valid_ether_addr(pp)) {
        return pp;
    }

    length = vmm_device_tree_attrlen(np, "local-mac-address");
    pp     = vmm_device_tree_attrval(np, "local-mac-address");

    if (pp && (length == 6) && is_valid_ether_addr(pp)) {
        return pp;
    }

    length = vmm_device_tree_attrlen(np, "address");
    pp     = vmm_device_tree_attrval(np, "address");

    if (pp && (length == 6) && is_valid_ether_addr(pp)) {
        return pp;
    }

    return NULL;
}
