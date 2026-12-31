/**
 * @file etherdevice.h
 * @brief Linux 以太网设备助手兼容层
 *
 * 只提供以太网设备分配声明与三个小助手：校验地址是否可用、生成随机本机地址、
 * 按每字节两位十六进制加冒号的格式把地址打印出来。
 * 地址判定与生成来自 netdevice 层的公共实现。
 */

#ifndef _LINUX_ETHERDEVICE_H
#define _LINUX_ETHERDEVICE_H

#include <linux/if_ether.h>
#include <linux/netdevice.h>

/**
 * @brief 分配一个以太网设备对象及其私有数据
 *
 * @param[in] sizeof_private 驱动私有数据字节数
 * @param[in] txqs           发送队列个数
 * @param[in] rxqs           接收队列个数
 *
 * @return 成功返回新的网络设备，失败返回 NULL
 */
struct net_device *alloc_etherdev_mqs(int sizeof_private, uint32_t txqs, uint32_t rxqs);

/**
 * @brief 校验设备的本机以太网地址是否可用
 *
 * 全零、组播或非法地址都算不可用。
 *
 * @param[in] dev 目标网络设备
 *
 * @return 地址可用返回 0，否则返回 -1
 *
 * @note 返回 -1 而不是 Linux 的 EADDRNOTAVAIL，调用方不能按错误码语义解释。
 *       属代码现状，本批仅登记不改。
 */
static inline int eth_validate_addr(struct net_device *dev)
{
    if (!is_valid_ether_addr(dev->dev_addr)) {
        return -1; /* Linux returns EADDRNOTAVAIL on fail */
    }

    return 0;
}

/**
 * @brief 为设备生成一个软件指定的随机以太网地址
 *
 * 直接写入设备的本机地址字段，生成时保证不是组播地址。
 *
 * @param[in] dev 目标网络设备
 */
static inline void eth_hw_addr_random(struct net_device *dev)
{
    random_ether_addr(dev->dev_addr);
}

/**
 * @brief 以冒号分隔的十六进制格式打印一个以太网地址
 *
 * 前五个字节各带尾随冒号，最后一个字节改用换行收尾，因此固定只读六个字节。
 *
 * @param[in] addr 指向至少六个字节地址数据的指针
 */
static inline void print_mac_address_fmt(unsigned char *addr)
{
    int i;

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < 5; i++) {
        vmm_printf("%02X:", addr[i]);
    }

    vmm_printf("%02X\n", addr[5]);
}

#endif
