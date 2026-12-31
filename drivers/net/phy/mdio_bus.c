/**
 * @file drivers/net/phy/mdio_bus.c
 * @brief 中文简要说明
 */
/*
 * drivers/net/phy/mdio_bus.c
 *
 * MDIO Bus interface
 *
 * Author: Andy Fleming
 *
 * Copyright (c) 2004 Freescale Semiconductor, Inc.
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 *
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/mii.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/of_device.h>
#include <linux/of_mdio.h>
#include <linux/phy.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/unistd.h>

#include <asm/io.h>
#include <asm/irq.h>
#include <asm/uaccess.h>

/**
 * @brief 分配 mii_bus 结构，可选附带一段私有存储
 *
 * @details 总线结构本体按 NETDEV_ALIGN 对齐；若 @p size 非零，则在分配
 *          对齐后的结构体之后再追加 @p size 字节，并把 @c bus->private 指向
 *          追加区域，否则只分配结构体本身。分配成功后状态置为
 *          MDIOBUS_ALLOCATED。
 *
 * @param[in] size 附加私有存储大小（字节），为 0 表示不需要
 *
 * @return 成功返回总线指针，内存不足返回 NULL
 */
struct mii_bus *mdiobus_alloc_size(size_t size)
{
    struct mii_bus *bus;
    size_t          aligned_size = ALIGN(sizeof(*bus), NETDEV_ALIGN);
    size_t          alloc_size;

    /* If we alloc extra space, it should be aligned */
    if (size) {
        alloc_size = aligned_size + size;
    } else {
        alloc_size = sizeof(*bus);
    }

    bus = kzalloc(alloc_size, GFP_KERNEL);

    if (bus) {
        bus->state = MDIOBUS_ALLOCATED;

        if (size) {
            bus->private = (void *)bus + aligned_size;
        }
    }

    return bus;
}

EXPORT_SYMBOL(mdiobus_alloc_size);

/**
 * @brief mii_bus 内嵌设备的释放回调
 *
 * @details 设备最后一次引用被丢弃时由设备模型回调，确认总线处于
 *          MDIOBUS_RELEASED 或（为兼容驱动错误处理路径）MDIOBUS_ALLOCATED
 *          状态后释放总线内存；状态不符会触发 BUG_ON。
 *
 * @param[in] d 内嵌于 mii_bus 的设备对象
 */
static void mdiobus_release(struct device *d)
{
    struct mii_bus *bus = to_mii_bus(d);
    BUG_ON(
        bus->state != MDIOBUS_RELEASED &&
        /* for compatibility with error handling in drivers */
        bus->state != MDIOBUS_ALLOCATED);
    kfree(bus);
}

#if 0
static struct class mdio_bus_class = {
        .name       = "mdio_bus",
        .dev_release    = mdiobus_release,
        .release    = mdiobus_release,
    };
#endif

static vmm_class_t mdio_bus_class = {
    .name    = "mdio_bus",
    .release = mdiobus_release,
};

#if 0
#if IS_ENABLED(CONFIG_OF_MDIO)
#endif

/**
 * @brief 设备匹配回调，判断设备的设备树节点是否等于给定节点（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译；逻辑为直接比较
 *          @c dev->of_node 与 @p mdio_bus_np，供 class_find_device 使用。
 *
 * @param[in] dev 候选设备
 * @param[in] mdio_bus_np 目标设备树节点
 *
 * @return 节点相同返回 1，否则返回 0
 */
static int of_mdio_bus_match(struct device *dev, const void *mdio_bus_np)
{
    return dev->of_node == mdio_bus_np;
}
/**
 * @brief 根据设备树节点查找已注册的 mii_bus（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译；逻辑为：节点为空返回
 *          NULL，否则在 mdio_bus_class 中按 of_mdio_bus_match 查找并转换为
 *          mii_bus。由于节点与总线的关联由 of_mdiobus_register 建立，
 *          注册之前调用必然找不到。
 *
 * @param[in] mdio_bus_np MDIO 总线的设备树节点
 *
 * @return 找到返回 mii_bus 指针，否则返回 NULL
 */
struct mii_bus *of_mdio_find_bus(struct device_node *mdio_bus_np)
{
    struct device *d;

    if (!mdio_bus_np)
        return NULL;

    d = class_find_device(&mdio_bus_class, NULL,  mdio_bus_np,
                          of_mdio_bus_match);

    return d ? to_mii_bus(d) : NULL;
}
EXPORT_SYMBOL(of_mdio_find_bus);
#endif

/**
 * @brief 注册 MDIO 总线并扫描、注册其上的所有 PHY
 *
 * @details 校验总线指针、名称及读写回调齐全（否则 -EINVAL），并断言状态为
 *          MDIOBUS_ALLOCATED 或 MDIOBUS_UNREGISTERED；随后设置父设备与所属
 *          类、按 @c bus->id 命名并注册内嵌设备，初始化 mdio_lock 与总线
 *          （若提供 reset 回调则调用）。之后对 phy_mask 未屏蔽的每个地址
 *          调用 mdiobus_scan，任一失败则回滚已注册的 PHY 并删除设备。
 *          全部成功时状态置为 MDIOBUS_REGISTERED 并打印探测完成信息。
 *
 * @param[in] bus 待注册的总线
 *
 * @return 成功返回 0，参数非法或设备注册失败返回 -EINVAL，
 *         扫描 PHY 失败时返回其错误码
 */
int mdiobus_register(struct mii_bus *bus)
{
    int i, err;

    if (NULL == bus || NULL == bus->name || NULL == bus->read || NULL == bus->write) {
        return -EINVAL;
    }

    BUG_ON(bus->state != MDIOBUS_ALLOCATED && bus->state != MDIOBUS_UNREGISTERED);

    bus->dev.parent = bus->parent;
    bus->dev.class  = &mdio_bus_class;
#if 0
    bus->dev.groups = NULL;
#endif
    dev_set_name(&bus->dev, "%s", bus->id);

    err = device_register(&bus->dev);

    if (err) {
        pr_err("mii_bus %s failed to register\n", bus->id);
        return -EINVAL;
    }

    mutex_init(&bus->mdio_lock);

    if (bus->reset) {
        bus->reset(bus);
    }

    for (i = 0; i < PHY_MAX_ADDR; i++) {
        if ((bus->phy_mask & (1 << i)) == 0) {
            struct phy_device *phydev;

            phydev = mdiobus_scan(bus, i);

            if (IS_ERR(phydev)) {
                err = PTR_ERR(phydev);
                goto error;
            }
        }
    }

    bus->state = MDIOBUS_REGISTERED;
    pr_info("%s: probed\n", bus->name);
    return 0;

error:

    while (--i >= 0) {
        if (bus->phy_map[i]) {
            device_unregister(&bus->phy_map[i]->dev);
        }
    }

    device_del(&bus->dev);

    return err;
}

EXPORT_SYMBOL(mdiobus_register);

/**
 * @brief 注销 MDIO 总线及其上的所有 PHY
 *
 * @details 要求总线处于 MDIOBUS_REGISTERED 状态（否则 BUG_ON），先把状态
 *          改为 MDIOBUS_UNREGISTERED，删除内嵌设备，再逐个注销 phy_map 中
 *          的 PHY 设备并清空表项。
 *
 * @param[in] bus 待注销的总线
 */

void mdiobus_unregister(struct mii_bus *bus)
{
    int i;

    BUG_ON(bus->state != MDIOBUS_REGISTERED);
    bus->state = MDIOBUS_UNREGISTERED;

    device_del(&bus->dev);

    for (i = 0; i < PHY_MAX_ADDR; i++) {
        if (bus->phy_map[i]) {
            device_unregister(&bus->phy_map[i]->dev);
        }

        bus->phy_map[i] = NULL;
    }
}

EXPORT_SYMBOL(mdiobus_unregister);

/**
 * @brief 释放 mii_bus 的引用
 *
 * @details 为兼容驱动错误处理，若总线仍处于 MDIOBUS_ALLOCATED（尚未注册），
 *          直接释放内存；否则要求状态为 MDIOBUS_UNREGISTERED，置为
 *          MDIOBUS_RELEASED 后通过 put_device 释放最后一个引用。
 *
 * @param[in] bus 待释放的总线
 */
void mdiobus_free(struct mii_bus *bus)
{
    /*
     * For compatibility with error handling in drivers.
     */
    if (bus->state == MDIOBUS_ALLOCATED) {
        kfree(bus);
        return;
    }

    BUG_ON(bus->state != MDIOBUS_UNREGISTERED);
    bus->state = MDIOBUS_RELEASED;

    put_device(&bus->dev);
}

EXPORT_SYMBOL(mdiobus_free);

/**
 * @brief 在总线的指定地址上探测并注册一个 Clause 22 PHY
 *
 * @details 调用 get_phy_device 读取 PHY 标识；读取失败或该地址无设备时
 *          原样返回（可能是 NULL 或错误指针）。取得设备后调用
 *          phy_device_register 注册，注册失败则释放 PHY 并返回 NULL。
 *
 * @param[in] bus MII 总线
 * @param[in] addr 待探测的 PHY 地址
 *
 * @return 成功返回已注册的 phy_device，无设备或注册失败返回 NULL，
 *         读取错误时返回错误指针
 */

struct phy_device *mdiobus_scan(struct mii_bus *bus, int addr)
{
    struct phy_device *phydev;
    int                err;

    phydev = get_phy_device(bus, addr, false);

    if (IS_ERR(phydev) || phydev == NULL) {
        return phydev;
    }

    err = phy_device_register(phydev);

    if (err) {
        phy_device_free(phydev);
        return NULL;
    }

    return phydev;
}

EXPORT_SYMBOL(mdiobus_scan);

/**
 * @brief 读取 MII 管理寄存器的通用封装
 *
 * @details 断言不在中断上下文（总线操作可能睡眠），持 mdio_lock 调用总线
 *          驱动的 read 回调后解锁，保证同一条总线上的访问串行化。
 *
 * @param[in] bus MII 总线
 * @param[in] addr PHY 地址
 * @param[in] regnum 寄存器号
 *
 * @return 返回底层 read 回调的结果，负值表示失败
 */
int mdiobus_read(struct mii_bus *bus, int addr, uint32_t regnum)
{
    int retval;

    BUG_ON(in_interrupt());

    mutex_lock(&bus->mdio_lock);
    retval = bus->read(bus, addr, regnum);
    mutex_unlock(&bus->mdio_lock);

    return retval;
}

EXPORT_SYMBOL(mdiobus_read);

/**
 * @brief 写入 MII 管理寄存器的通用封装
 *
 * @details 断言不在中断上下文，持 mdio_lock 调用总线驱动的 write 回调后
 *          解锁，保证总线访问互斥。
 *
 * @param[in] bus MII 总线
 * @param[in] addr PHY 地址
 * @param[in] regnum 寄存器号
 * @param[in] val 待写入的 16 位值
 *
 * @return 返回底层 write 回调的结果，负值表示失败
 */
int mdiobus_write(struct mii_bus *bus, int addr, uint32_t regnum, uint16_t val)
{
    int err;

    BUG_ON(in_interrupt());

    mutex_lock(&bus->mdio_lock);
    err = bus->write(bus, addr, regnum, val);
    mutex_unlock(&bus->mdio_lock);

    return err;
}

EXPORT_SYMBOL(mdiobus_write);

/**
 * @brief 判断 PHY 驱动是否支持给定 PHY 设备
 *
 * @details 若驱动提供 match_phy_device 回调则以其结果为准；否则比较驱动与
 *          设备的 PHY ID 在 phy_id_mask 掩码下的值是否相等。基于设备树的
 *          匹配逻辑被 @c \#if 0 屏蔽。
 *
 * @param[in] dev PHY 设备
 * @param[in] drv PHY 驱动
 *
 * @return 匹配返回 1，不匹配返回 0
 */
static int mdio_bus_match(struct device *dev, struct device_driver *drv)
{
    struct phy_device *phydev = to_phy_device(dev);
    struct phy_driver *phydrv = to_phy_driver(drv);

#if 0

    if (of_driver_match_device(dev, drv))
        return 1;

#endif

    if (phydrv->match_phy_device) {
        return phydrv->match_phy_device(phydev);
    }

    return ((phydrv->phy_id & phydrv->phy_id_mask) == (phydev->phy_id & phydrv->phy_id_mask));
}

#if 0
#ifdef CONFIG_PM

/**
 * @brief 判断某个 PHY 是否允许挂起（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为：驱动缺失或未
 *          实现 suspend 时不允许挂起；PHY 未绑定网络设备时允许挂起；若
 *          网络设备或其父设备具备唤醒能力，则不允许挂起。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 允许挂起返回 true，否则返回 false
 */

static bool mdio_bus_phy_may_suspend(struct phy_device *phydev)
{
    struct device_driver *drv = phydev->dev.driver;
    struct phy_driver *phydrv = to_phy_driver(drv);
    struct net_device *netdev = phydev->attached_dev;

    if (!drv || !phydrv->suspend)
        return false;

    /* PHY not attached? May suspend. */
    if (!netdev)
        return true;

    /*
     * Don't suspend PHY if the attched netdev parent may wakeup.
     * The parent may point to a PCI device, as in tg3 driver.
     */
    if (netdev->dev.parent && device_may_wakeup(netdev->dev.parent))
        return false;

    /*
     * Also don't suspend PHY if the netdev itself may wakeup. This
     * is the case for devices w/o underlaying pwr. mgmt. aware bus,
     * e.g. SoC devices.
     */
    if (device_may_wakeup(&netdev->dev))
        return false;

    return true;
}

/**
 * @brief PHY 设备挂起回调（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为：若 PHY 已绑定
 *          网络设备且注册了 adjust_link，则先停止状态机以避免持锁挂起造成
 *          恢复时死锁；随后在允许挂起时调用驱动的 suspend 回调。
 *
 * @param[in] dev PHY 设备
 *
 * @return 驱动 suspend 的返回值，不允许挂起时返回 0
 */

static int mdio_bus_suspend(struct device *dev)
{
    struct phy_driver *phydrv = to_phy_driver(dev->driver);
    struct phy_device *phydev = to_phy_device(dev);

    /*
     * We must stop the state machine manually, otherwise it stops out of
     * control, possibly with the phydev->lock held. Upon resume, netdev
     * may call phy routines that try to grab the same lock, and that may
     * lead to a deadlock.
     */
    if (phydev->attached_dev && phydev->adjust_link)
        phy_stop_machine(phydev);

    if (!mdio_bus_phy_may_suspend(phydev))
        return 0;

    return phydrv->suspend(phydev);
}

/**
 * @brief PHY 设备恢复回调（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为：允许挂起时调用
 *          驱动的 resume 回调，失败立即返回；之后若 PHY 已绑定网络设备且
 *          注册了 adjust_link，则重新启动状态机。
 *
 * @param[in] dev PHY 设备
 *
 * @return 成功返回 0，驱动 resume 失败返回其错误码
 */

static int mdio_bus_resume(struct device *dev)
{
    struct phy_driver *phydrv = to_phy_driver(dev->driver);
    struct phy_device *phydev = to_phy_device(dev);
    int ret;

    if (!mdio_bus_phy_may_suspend(phydev))
        goto no_resume;

    ret = phydrv->resume(phydev);

    if (ret < 0)
        return ret;

no_resume:

    if (phydev->attached_dev && phydev->adjust_link)
        phy_start_machine(phydev, NULL);

    return 0;
}

/**
 * @brief PHY 设备恢复（restore）回调（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译。逻辑为：未绑定网络设备
 *          时直接返回；否则重新初始化硬件，把链路状态清零、状态机置为
 *          PHY_UP 并重新启动，促使 PHY 重新协商。
 *
 * @param[in] dev PHY 设备
 *
 * @return 成功返回 0，phy_init_hw 失败返回其错误码
 */

static int mdio_bus_restore(struct device *dev)
{
    struct phy_device *phydev = to_phy_device(dev);
    struct net_device *netdev = phydev->attached_dev;
    int ret;

    if (!netdev)
        return 0;

    ret = phy_init_hw(phydev);

    if (ret < 0)
        return ret;

    /* The PHY needs to renegotiate. */
    phydev->link = 0;
    phydev->state = PHY_UP;

    phy_start_machine(phydev, NULL);

    return 0;
}

static struct dev_pm_ops mdio_bus_pm_ops = {
    .suspend = mdio_bus_suspend,
    .resume = mdio_bus_resume,
    .freeze = mdio_bus_suspend,
    .thaw = mdio_bus_resume,
    .restore = mdio_bus_restore,
};

#define MDIO_BUS_PM_OPS (&mdio_bus_pm_ops)

#else

#define MDIO_BUS_PM_OPS NULL

#endif /* CONFIG_PM */

static ssize_t
/**
 * @brief sysfs 属性 phy_id 的读取回调（未编译）
 *
 * @details 该函数位于 @c \#if 0 中，当前不参与编译；若启用，会把 PHY 的
 *          32 位标识格式化为 @c 0x 前缀的 8 位十六进制字符串。
 *
 * @param[in] dev PHY 设备
 * @param[in] attr 设备属性（未使用）
 * @param[out] buf 输出缓冲区
 *
 * @return 写入的字符数
 */
phy_id_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct phy_device *phydev = to_phy_device(dev);

    return sprintf(buf, "0x%.8lx\n", (uint64_t)phydev->phy_id);
}

static struct device_attribute mdio_dev_attrs[] = {
    __ATTR_RO(phy_id),
    __ATTR_NULL
};
#endif

struct bus_type mdio_bus_type = {
    .name  = "mdio_bus",
    .match = mdio_bus_match,
#if 0
    .pm     = MDIO_BUS_PM_OPS,
    .dev_attrs  = mdio_dev_attrs,
#endif
};
EXPORT_SYMBOL(mdio_bus_type);

/**
 * @brief MDIO 子系统初始化：注册设备类与总线类型
 *
 * @details 先注册 mdio_bus_class，成功后再注册 mdio_bus_type；总线注册失败
 *          时回滚并注销已注册的类。
 *
 * @return 全部成功返回 0，否则返回失败步骤的错误码
 */

int __init mdio_bus_init(void)
{
    int ret;

    ret = class_register(&mdio_bus_class);

    if (!ret) {
        ret = bus_register(&mdio_bus_type);

        if (ret) {
            class_unregister(&mdio_bus_class);
        }
    }

    return ret;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











void mdio_bus_exit(void)
{
    class_unregister(&mdio_bus_class);
    bus_unregister(&mdio_bus_type);
}
