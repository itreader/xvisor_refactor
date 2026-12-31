/**
 * @file drivers/net/phy/phy_device.c
 * @brief 中文简要说明
 */
/*
 * drivers/net/phy/phy_device.c
 *
 * Framework for finding and configuring PHYs.
 * Also contains generic PHY driver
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
#include <linux/phy.h>
#include <linux/skbuff.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unistd.h>

#include <asm/io.h>
#include <asm/irq.h>
#include <asm/uaccess.h>

#define MODULE_NAME      libphy
#define MODULE_DESC      "Generic PHY Layer"
#define MODULE_AUTHOR    "Pranav Sawargaonkar"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (VMM_NET_CLASS_IPRIORITY)
#define MODULE_INIT      phy_init
#define MODULE_EXIT      phy_exit

/**
 * @brief 释放 PHY 设备的一个引用
 *
 * @details 通过 put_device 递减内嵌设备的引用计数，计数归零时由
 *          phy_device_release 释放内存。
 *
 * @param[in] phydev 待释放的 PHY 设备
 */

void phy_device_free(struct phy_device *phydev)
{
    put_device(&phydev->dev);
}

EXPORT_SYMBOL(phy_device_free);

/**
 * @brief PHY 内嵌设备的释放回调
 *
 * @details 设备引用计数归零时由设备模型调用，释放包含该 device 的
 *          phy_device 结构。
 *
 * @param[in] dev 内嵌于 phy_device 的设备对象
 */

static void phy_device_release(struct device *dev)
{
    kfree(to_phy_device(dev));
}

static struct phy_driver genphy_driver;
extern int               mdio_bus_init(void);
extern void              mdio_bus_exit(void);

static LIST_HEAD(phy_fixup_list);
static DEFINE_MUTEX(phy_fixup_lock);

static int phy_attach_direct(struct net_device *dev, struct phy_device *phydev, uint32_t flags, phy_interface_t interface);

/**
 * @brief 注册一条 PHY 修正（fixup）规则
 *
 * @details 分配并清零 fixup 结构，记录总线 ID、PHY UID 及其掩码和回调，
 *          然后在互斥锁保护下追加到全局 fixup 链表尾部。
 *
 * @param[in] bus_id 匹配用的总线 ID，可用 PHY_ANY_ID 表示任意
 * @param[in] phy_uid 匹配用的 PHY UID，可用 PHY_ANY_UID 表示任意
 * @param[in] phy_uid_mask 比较 UID 时使用的掩码
 * @param[in] run 匹配成功后执行的回调
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */
int phy_register_fixup(const char *bus_id, uint32_t phy_uid, uint32_t phy_uid_mask, int (*run)(struct phy_device *))
{
    struct phy_fixup *fixup;

    fixup = kzalloc(sizeof(struct phy_fixup), GFP_KERNEL);

    if (!fixup) {
        return -ENOMEM;
    }

    strlcpy(fixup->bus_id, bus_id, sizeof(fixup->bus_id));
    fixup->phy_uid      = phy_uid;
    fixup->phy_uid_mask = phy_uid_mask;
    fixup->run          = run;

    mutex_lock(&phy_fixup_lock);
    list_add_tail(&fixup->list, &phy_fixup_list);
    mutex_unlock(&phy_fixup_lock);

    return 0;
}

EXPORT_SYMBOL(phy_register_fixup);

/**
 * @brief 注册仅按 PHY UID 匹配的修正规则
 *
 * @details 以 PHY_ANY_ID 作为总线 ID 调用 phy_register_fixup，使规则对所有
 *          总线上的匹配 UID 生效。
 *
 * @param[in] phy_uid 匹配用的 PHY UID
 * @param[in] phy_uid_mask 比较 UID 时使用的掩码
 * @param[in] run 匹配成功后执行的回调
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */
int phy_register_fixup_for_uid(uint32_t phy_uid, uint32_t phy_uid_mask, int (*run)(struct phy_device *))
{
    return phy_register_fixup(PHY_ANY_ID, phy_uid, phy_uid_mask, run);
}

EXPORT_SYMBOL(phy_register_fixup_for_uid);

/**
 * @brief 注册仅按总线 ID 匹配的修正规则
 *
 * @details 以 PHY_ANY_UID 与全 1 掩码调用 phy_register_fixup，使规则对指定
 *          设备上的任意 PHY 生效。
 *
 * @param[in] bus_id 匹配用的总线 ID
 * @param[in] run 匹配成功后执行的回调
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM
 */
int phy_register_fixup_for_id(const char *bus_id, int (*run)(struct phy_device *))
{
    return phy_register_fixup(bus_id, PHY_ANY_UID, 0xffffffff, run);
}

EXPORT_SYMBOL(phy_register_fixup_for_id);

/**
 * @brief 判断一条修正规则是否适用于指定 PHY
 *
 * @details 总线 ID 必须与设备名相同或规则取 PHY_ANY_ID；PHY UID 在掩码下
 *          必须相等，或规则 UID 取 PHY_ANY_UID。两项均满足才算匹配。
 *
 * @param[in] phydev 目标 PHY 设备
 * @param[in] fixup 待判断的修正规则
 *
 * @return 匹配返回 1，否则返回 0
 */
static int phy_needs_fixup(struct phy_device *phydev, struct phy_fixup *fixup)
{
    if (strcmp(fixup->bus_id, dev_name(&phydev->dev)) != 0) {
        if (strcmp(fixup->bus_id, PHY_ANY_ID) != 0) {
            return 0;
        }
    }

    if ((fixup->phy_uid & fixup->phy_uid_mask) != (phydev->phy_id & fixup->phy_uid_mask)) {
        if (fixup->phy_uid != PHY_ANY_UID) {
            return 0;
        }
    }

    return 1;
}

/**
 * @brief 对指定 PHY 依次执行所有匹配的修正规则
 *
 * @details 在互斥锁保护下遍历全局 fixup 链表，对匹配项调用其 run 回调；
 *          任一回调返回负值立即解锁并返回该错误。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 全部成功返回 0，否则返回首个失败回调的错误码
 */
int phy_scan_fixups(struct phy_device *phydev)
{
    struct phy_fixup *fixup;

    mutex_lock(&phy_fixup_lock);
    list_for_each_entry(fixup, &phy_fixup_list, list)
    {
        if (phy_needs_fixup(phydev, fixup)) {
            int err;

            err = fixup->run(phydev);

            if (err < 0) {
                mutex_unlock(&phy_fixup_lock);
                return err;
            }
        }
    }
    mutex_unlock(&phy_fixup_lock);

    return 0;
}

EXPORT_SYMBOL(phy_scan_fixups);

/**
 * @brief 分配并初始化 phy_device 结构
 *
 * @details 零初始化分配设备后填写默认值：速度 0、双工 -1、链路视为已连接、
 *          接口默认 GMII、自协商使能、状态 PHY_DOWN；记录 Clause 45 标志、
 *          地址、PHY ID（必要时复制 c45 设备号表）、所属总线与父设备，设置
 *          总线类型并按 @c bus:addr 规则命名，中断号取自总线的 irq 表或
 *          PHY_POLL。随后初始化互斥锁、状态机延迟工作与中断工作，最后调用
 *          device_initialize 完成设备初始化。
 *
 * @param[in] bus PHY 所属的 MII 总线
 * @param[in] addr PHY 地址
 * @param[in] phy_id PHY 标识（Clause 45 时为 0）
 * @param[in] is_c45 是否为 Clause 45 PHY
 * @param[in] c45_ids Clause 45 设备号信息，可为 NULL
 *
 * @return 成功返回新设备指针，内存不足返回 ERR_PTR(-ENOMEM)
 */

struct phy_device *phy_device_create(struct mii_bus *bus, int addr, int phy_id, bool is_c45, struct phy_c45_device_ids *c45_ids)
{
    struct phy_device *dev;

    /* We allocate the device, and initialize the
     * default values */
    dev = kzalloc(sizeof(*dev), GFP_KERNEL);

    if (NULL == dev) {
        return (struct phy_device *)PTR_ERR((void *)-ENOMEM);
    }

    dev->dev.release = phy_device_release;

    dev->speed       = 0;
    dev->duplex      = -1;
    dev->pause = dev->asym_pause = 0;
    dev->link                    = 1;
    dev->interface               = PHY_INTERFACE_MODE_GMII;

    dev->autoneg                 = AUTONEG_ENABLE;

    dev->is_c45                  = is_c45;
    dev->addr                    = addr;
    dev->phy_id                  = phy_id;

    if (c45_ids) {
        dev->c45_ids = *c45_ids;
    }

    dev->bus        = bus;
    dev->dev.parent = bus->parent;
    dev->dev.bus    = &mdio_bus_type;
    dev->irq        = bus->irq != NULL ? bus->irq[addr] : PHY_POLL;
    dev_set_name(&dev->dev, PHY_ID_FMT, bus->id, addr);

    dev->state = PHY_DOWN;

    mutex_init(&dev->lock);
    INIT_DELAYED_WORK(&dev->state_queue, phy_state_machine);
    INIT_WORK(&dev->phy_queue, phy_change);

    /* Request the appropriate module unconditionally; don't
       bother trying to do so only if it isn't already loaded,
       because that gets complicated. A hotplug event would have
       done an unconditional modprobe anyway.
       We don't do normal hotplug because it won't work for MDIO
       -- because it relies on the device staying around for long
       enough for the driver to get loaded. With MDIO, the NIC
       driver will get bored and give up as soon as it finds that
       there's no driver _already_ loaded. */
#if 0
    request_module(MDIO_MODULE_PREFIX MDIO_ID_FMT, MDIO_ID_ARGS(phy_id));
#endif

    device_initialize(&dev->dev);

    return dev;
}

EXPORT_SYMBOL(phy_device_create);

/**
 * @brief 读取 Clause 45 PHY 的设备包信息与各 MMD 标识
 *
 * @details 从 MMD 1 开始（MMD 0 保留）读取寄存器 6 与 5 拼出 devices-in-package
 *          的高 16 位与低 16 位，直到该字段非零；若低 29 位全为 1 则判定该地址
 *          无设备，写入 0xffffffff 并成功返回。随后对设备包中每个置位的 MMD
 *          读取 PHYSID1/PHYSID2 拼成 32 位 ID 存入 device_ids，最终把
 *          @p phy_id 置 0。
 *
 * @param[in] bus 目标 MII 总线
 * @param[in] addr PHY 地址
 * @param[out] phy_id 输出 PHY 标识，无设备时为 0xffffffff，否则为 0
 * @param[out] c45_ids 输出设备包信息与各 MMD 标识
 *
 * @return 成功返回 0，寄存器读取失败返回 -EIO
 */
static int get_phy_c45_ids(struct mii_bus *bus, int addr, uint32_t *phy_id, struct phy_c45_device_ids *c45_ids)
{
    int       phy_reg;
    int       i, reg_addr;
    const int num_ids = ARRAY_SIZE(c45_ids->device_ids);

    /* Find first non-zero Devices In package.  Device
     * zero is reserved, so don't probe it.
     */
    for (i = 1; i < num_ids && c45_ids->devices_in_package == 0; i++) {
        reg_addr = MII_ADDR_C45 | i << 16 | 6;
        phy_reg  = mdiobus_read(bus, addr, reg_addr);

        if (phy_reg < 0) {
            return -EIO;
        }

        c45_ids->devices_in_package = (phy_reg & 0xffff) << 16;

        reg_addr                    = MII_ADDR_C45 | i << 16 | 5;
        phy_reg                     = mdiobus_read(bus, addr, reg_addr);

        if (phy_reg < 0) {
            return -EIO;
        }

        c45_ids->devices_in_package |= (phy_reg & 0xffff);

        /* If mostly Fs, there is no device there,
         * let's get out of here.
         */
        if ((c45_ids->devices_in_package & 0x1fffffff) == 0x1fffffff) {
            *phy_id = 0xffffffff;
            return 0;
        }
    }

    /* Now probe Device Identifiers for each device present. */
    for (i = 1; i < num_ids; i++) {
        if (!(c45_ids->devices_in_package & (1 << i))) {
            continue;
        }

        reg_addr = MII_ADDR_C45 | i << 16 | MII_PHYSID1;
        phy_reg  = mdiobus_read(bus, addr, reg_addr);

        if (phy_reg < 0) {
            return -EIO;
        }

        c45_ids->device_ids[i] = (phy_reg & 0xffff) << 16;

        reg_addr               = MII_ADDR_C45 | i << 16 | MII_PHYSID2;
        phy_reg                = mdiobus_read(bus, addr, reg_addr);

        if (phy_reg < 0) {
            return -EIO;
        }

        c45_ids->device_ids[i] |= (phy_reg & 0xffff);
    }

    *phy_id = 0;
    return 0;
}

/**
 * @brief 读取指定地址 PHY 的标识
 *
 * @details Clause 45 设备直接转交 get_phy_c45_ids；Clause 22 设备依次读取
 *          PHYSID1 与 PHYSID2，分别作为 ID 的高 16 位与低 16 位。
 *
 * @param[in] bus 目标 MII 总线
 * @param[in] addr PHY 地址
 * @param[out] phy_id 输出读到的 PHY 标识
 * @param[in] is_c45 是否为 Clause 45 PHY
 * @param[out] c45_ids Clause 45 设备号信息输出位置
 *
 * @return 成功返回 0，读取失败返回 -EIO 或子函数的错误码
 */
static int get_phy_id(struct mii_bus *bus, int addr, uint32_t *phy_id, bool is_c45, struct phy_c45_device_ids *c45_ids)
{
    int phy_reg;

    if (is_c45) {
        return get_phy_c45_ids(bus, addr, phy_id, c45_ids);
    }

    /* Grab the bits from PHYIR1, and put them
     * in the upper half */
    phy_reg = mdiobus_read(bus, addr, MII_PHYSID1);

    if (phy_reg < 0) {
        return -EIO;
    }

    *phy_id = (phy_reg & 0xffff) << 16;

    /* Grab the bits from PHYIR2, and put them in the lower half */
    phy_reg = mdiobus_read(bus, addr, MII_PHYSID2);

    if (phy_reg < 0) {
        return -EIO;
    }

    *phy_id |= (phy_reg & 0xffff);

    return 0;
}

/**
 * @brief 探测指定地址并创建对应的 PHY 设备
 *
 * @details 先读取 PHY 标识，读取出错返回错误指针；若标识低 29 位全为 1，
 *          认为该地址没有设备并返回 NULL；否则分配并初始化 phy_device。
 *
 * @param[in] bus 目标 MII 总线
 * @param[in] addr PHY 地址
 * @param[in] is_c45 是否为 Clause 45 PHY
 *
 * @return 成功返回 phy_device，无设备返回 NULL，读取错误返回错误指针
 */
struct phy_device *get_phy_device(struct mii_bus *bus, int addr, bool is_c45)
{
    struct phy_c45_device_ids c45_ids = {0};
    struct phy_device        *dev     = NULL;
    uint32_t                  phy_id  = 0;
    int                       r;

    r = get_phy_id(bus, addr, &phy_id, is_c45, &c45_ids);

    if (r) {
        return ERR_PTR(r);
    }

    /* If the phy_id is mostly Fs, there is no device there */
    if ((phy_id & 0x1fffffff) == 0x1fffffff) {
        return NULL;
    }

    dev = phy_device_create(bus, addr, phy_id, is_c45, &c45_ids);

    return dev;
}

EXPORT_SYMBOL(get_phy_device);

/**
 * @brief 在 MDIO 总线上注册 PHY 设备
 *
 * @details 若该地址已被占用则返回 -EINVAL；否则先占用 phy_map 表项，执行
 *          所有匹配的 fixup，再把内嵌设备加入设备模型。加入失败时打印错误
 *          并清空 phy_map 表项。
 *
 * @param[in] phydev 待注册的 PHY 设备
 *
 * @return 成功返回 0，地址冲突或设备添加失败返回负错误码
 */
int phy_device_register(struct phy_device *phydev)
{
    int err;

    /* Don't register a phy if one is already registered at this
     * address */
    if (phydev->bus->phy_map[phydev->addr]) {
        return -EINVAL;
    }

    phydev->bus->phy_map[phydev->addr] = phydev;

    /* Run all of the fixups for this PHY */
    phy_scan_fixups(phydev);

    err = device_add(&phydev->dev);

    if (err) {
        pr_err("PHY %d failed to add\n", phydev->addr);
        goto out;
    }

    return 0;

out:
    phydev->bus->phy_map[phydev->addr] = NULL;
    return err;
}

EXPORT_SYMBOL(phy_device_register);

/**
 * @brief 查找总线上第一个已注册的 PHY
 *
 * @details 从地址 0 开始扫描 phy_map，返回首个非空表项。
 *
 * @param[in] bus 目标 MII 总线
 *
 * @return 找到返回 phy_device 指针，总线为空返回 NULL
 */
struct phy_device *phy_find_first(struct mii_bus *bus)
{
    int addr;

    for (addr = 0; addr < PHY_MAX_ADDR; addr++) {
        if (bus->phy_map[addr]) {
            return bus->phy_map[addr];
        }
    }

    return NULL;
}

EXPORT_SYMBOL(phy_find_first);

/**
 * @brief 记录链路状态变化回调
 *
 * @details 把 @p handler 保存到 phydev->adjust_link，供状态机在链路跃迁时
 *          通知网络设备驱动。
 *
 * @param[in,out] phydev 目标 PHY 设备
 * @param[in] handler 链路状态变化回调，可为 NULL
 */
static void phy_prepare_link(struct phy_device *phydev, void (*handler)(struct net_device *))
{
    phydev->adjust_link = handler;
}

/**
 * @brief 把网络设备连接到指定的 PHY 设备
 *
 * @details 以 PHY 自身的 dev_flags 与给定接口调用 phy_attach_direct 完成绑定
 *          和初始化；成功后再登记链路回调、启动状态机，若中断号有效还申请
 *          并使能 PHY 中断。
 *
 * @param[in] dev 待连接的网络设备
 * @param[in] phydev 目标 PHY 设备
 * @param[in] handler 链路状态变化回调
 * @param[in] interface PHY 与 MAC 之间的接口类型
 *
 * @return 成功返回 0，绑定失败返回其错误码
 */
int phy_connect_direct(struct net_device *dev, struct phy_device *phydev, void (*handler)(struct net_device *), phy_interface_t interface)
{
    int rc;

    rc = phy_attach_direct(dev, phydev, phydev->dev_flags, interface);

    if (rc) {
        return rc;
    }

    phy_prepare_link(phydev, handler);
    phy_start_machine(phydev, NULL);

    if (phydev->irq > 0) {
        phy_start_interrupts(phydev);
    }

    return 0;
}

EXPORT_SYMBOL(phy_connect_direct);

/**
 * @brief 按总线 ID 查找并连接 PHY
 *
 * @details 在 mdio_bus_type 上按名称查找设备，找不到时打印错误并返回
 *          ERR_PTR(-ENODEV)；找到后调用 phy_connect_direct 完成连接。
 *
 * @param[in] dev 待连接的网络设备
 * @param[in] bus_id PHY 设备的总线 ID（形如 bus:addr）
 * @param[in] handler 链路状态变化回调
 * @param[in] interface PHY 与 MAC 之间的接口类型
 *
 * @return 成功返回 phy_device 指针，失败返回错误指针
 */
struct phy_device *phy_connect(struct net_device *dev, const char *bus_id, void (*handler)(struct net_device *), phy_interface_t interface)
{
    struct phy_device *phydev;
    struct device     *d;
    int                rc;

    /* Search the list of PHY devices on the mdio bus for the
     * PHY with the requested name */
    d = bus_find_device_by_name(&mdio_bus_type, NULL, bus_id);

    if (!d) {
        pr_err("PHY %s not found\n", bus_id);
        return ERR_PTR(-ENODEV);
    }

    phydev = to_phy_device(d);

    rc     = phy_connect_direct(dev, phydev, handler, interface);

    if (rc) {
        return ERR_PTR(rc);
    }

    return phydev;
}

EXPORT_SYMBOL(phy_connect);

/**
 * @brief 断开网络设备与 PHY 的连接
 *
 * @details 中断号有效时先停止并释放 PHY 中断，然后停止状态机、清除链路
 *          回调，最后调用 phy_detach 解除与网络设备的绑定。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
void phy_disconnect(struct phy_device *phydev)
{
    if (phydev->irq > 0) {
        phy_stop_interrupts(phydev);
    }

    phy_stop_machine(phydev);

    phydev->adjust_link = NULL;

    phy_detach(phydev);
}

EXPORT_SYMBOL(phy_disconnect);

/**
 * @brief 执行 PHY 硬件初始化
 *
 * @details 无驱动或驱动未实现 config_init 时直接返回 0；否则先执行所有匹配
 *          的 fixup，失败即返回，最后调用驱动的 config_init。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，fixup 或 config_init 失败返回负错误码
 */

int phy_init_hw(struct phy_device *phydev)
{
    int ret;

    if (!phydev->drv || !phydev->drv->config_init) {
        return 0;
    }

    ret = phy_scan_fixups(phydev);

    if (ret < 0) {
        return ret;
    }

    return phydev->drv->config_init(phydev);
}

/**
 * @brief 把网络设备绑定到指定 PHY 并完成初始化
 *
 * @details 若 PHY 尚无驱动：Clause 45 设备直接报错返回 -ENODEV，Clause 22
 *          设备则暂用通用 PHY 驱动，先调用其 probe 再绑定驱动。随后检查是否
 *          已被占用（返回 -EBUSY），填写 attached_dev、dev->phydev、dev_flags、
 *          interface 并把状态置为 PHY_READY，然后调用 phy_init_hw 做初始配置，
 *          失败时回滚解绑。
 *
 * @param[in] dev 待绑定的网络设备
 * @param[in] phydev 目标 PHY 设备
 * @param[in] flags PHY 的 dev_flags
 * @param[in] interface PHY 与 MAC 之间的接口类型
 *
 * @return 成功返回 0，失败返回负错误码
 */
static int phy_attach_direct(struct net_device *dev, struct phy_device *phydev, uint32_t flags, phy_interface_t interface)
{
    struct device *d = &phydev->dev;
    int            err;

    /* Assume that if there is no driver, that it doesn't
     * exist, and we should use the genphy driver. */
    if (NULL == d->driver) {
        if (phydev->is_c45) {
            pr_err("No driver for phy %x\n", phydev->phy_id);
            return -ENODEV;
        }

        d->driver = &genphy_driver.driver;

        err       = d->driver->probe(d);

        if (err >= 0) {
            err = device_bind_driver(d);
        }

        if (err) {
            return err;
        }
    }

    if (phydev->attached_dev) {
        dev_err(dev->dev, "PHY already attached\n");
        return -EBUSY;
    }

    phydev->attached_dev = dev;
    dev->phydev          = phydev;

    phydev->dev_flags    = flags;

    phydev->interface    = interface;

    phydev->state        = PHY_READY;

    /* Do initial configuration here, now that
     * we have certain key parameters
     * (dev_flags and interface) */
    err                  = phy_init_hw(phydev);

    if (err) {
        phy_detach(phydev);
    }

    return err;
}

/**
 * @brief 按总线 ID 查找并绑定 PHY
 *
 * @details 按名称查找 MDIO 总线上的设备，未找到返回 ERR_PTR(-ENODEV)；
 *          找到后以该 PHY 的 dev_flags 调用 phy_attach_direct。
 *
 * @param[in] dev 待绑定的网络设备
 * @param[in] bus_id PHY 设备的总线 ID
 * @param[in] interface PHY 与 MAC 之间的接口类型
 *
 * @return 成功返回 phy_device 指针，失败返回错误指针
 */
struct phy_device *phy_attach(struct net_device *dev, const char *bus_id, phy_interface_t interface)
{
    struct bus_type   *bus = &mdio_bus_type;
    struct phy_device *phydev;
    struct device     *d;
    int                rc;

    /* Search the list of PHY devices on the mdio bus for the
     * PHY with the requested name */
    d = bus_find_device_by_name(bus, NULL, bus_id);

    if (!d) {
        pr_err("PHY %s not found\n", bus_id);
        return ERR_PTR(-ENODEV);
    }

    phydev = to_phy_device(d);

    rc     = phy_attach_direct(dev, phydev, phydev->dev_flags, interface);

    if (rc) {
        return ERR_PTR(rc);
    }

    return phydev;
}

EXPORT_SYMBOL(phy_attach);

/**
 * @brief 解除 PHY 与网络设备的绑定
 *
 * @details 清空网络设备的 phydev 指针与本设备的 attached_dev；若当前使用的是
 *          通用 PHY 驱动，则释放该驱动绑定，以便之后加载专用驱动。
 *
 * @param[in,out] phydev 目标 PHY 设备
 */
void phy_detach(struct phy_device *phydev)
{
    phydev->attached_dev->phydev = NULL;
    phydev->attached_dev         = NULL;

    /* If the device had no specific driver before (i.e. - it
     * was using the generic driver), we unbind the device
     * from the generic driver so that there's a chance a
     * real driver could be loaded */
    if (phydev->dev.driver == &genphy_driver.driver) {
        device_release_driver(&phydev->dev);
    }
}

EXPORT_SYMBOL(phy_detach);

/* Generic PHY support and helper functions */

/**
 * @brief 按 PHY 能力裁剪并写入自协商广告
 *
 * @details 先用 supported 裁剪 advertising；读取 MII_ADVERTISE，清除速率、
 *          100BASE4 与流控位后并入转换后的广告值，仅在变化时写回并标记
 *          changed。若支持千兆，再对 MII_CTRL1000 做同样处理。
 *
 * @param[in,out] phydev 目标 PHY 设备，advertising 会被裁剪
 *
 * @return 无变化返回 0，发生修改返回 1，任何读写失败返回负错误码
 */
static int genphy_config_advert(struct phy_device *phydev)
{
    uint32_t advertise;
    int      oldadv, adv;
    int      err, changed = 0;

    /* Only allow advertising what
     * this PHY supports */
    phydev->advertising &= phydev->supported;
    advertise = phydev->advertising;

    /* Setup standard advertisement */
    oldadv = adv = phy_read(phydev, MII_ADVERTISE);

    if (adv < 0) {
        return adv;
    }

    adv &= ~(ADVERTISE_ALL | ADVERTISE_100BASE4 | ADVERTISE_PAUSE_CAP | ADVERTISE_PAUSE_ASYM);
    adv |= ethtool_adv_to_mii_adv_t(advertise);

    if (adv != oldadv) {
        err = phy_write(phydev, MII_ADVERTISE, adv);

        if (err < 0) {
            return err;
        }

        changed = 1;
    }

    /* Configure gigabit if it's supported */
    if (phydev->supported & (SUPPORTED_1000baseT_Half | SUPPORTED_1000baseT_Full)) {
        oldadv = adv = phy_read(phydev, MII_CTRL1000);

        if (adv < 0) {
            return adv;
        }

        adv &= ~(ADVERTISE_1000FULL | ADVERTISE_1000HALF);
        adv |= ethtool_adv_to_mii_ctrl1000_t(advertise);

        if (adv != oldadv) {
            err = phy_write(phydev, MII_CTRL1000, adv);

            if (err < 0) {
                return err;
            }

            changed = 1;
        }
    }

    return changed;
}

/**
 * @brief 按 phydev 中的速率与双工强制配置 BMCR
 *
 * @details 清零 pause/asym_pause，依据 speed 设置 1000/100 速率位、依据
 *          duplex 设置全双工位，然后整体写入 MII_BMCR。调用者需保证速率与
 *          双工已通过 phy_sanitize_settings 校验。
 *
 * @param[in,out] phydev 目标 PHY 设备
 *
 * @return 写入结果，负值表示失败
 */
static int genphy_setup_forced(struct phy_device *phydev)
{
    int err;
    int ctl       = 0;

    phydev->pause = phydev->asym_pause = 0;

    if (SPEED_1000 == phydev->speed) {
        ctl |= BMCR_SPEED1000;
    } else if (SPEED_100 == phydev->speed) {
        ctl |= BMCR_SPEED100;
    }

    if (DUPLEX_FULL == phydev->duplex) {
        ctl |= BMCR_FULLDPLX;
    }

    err = phy_write(phydev, MII_BMCR, ctl);

    return err;
}

/**
 * @brief 使能并重启 PHY 自协商
 *
 * @details 读取 BMCR，置位 ANENABLE 与 ANRESTART，同时清除 ISOLATE 位
 *          （协商期间不应隔离 PHY），再写回寄存器。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回写操作结果（0），读或写失败返回负错误码
 */
int genphy_restart_aneg(struct phy_device *phydev)
{
    int ctl;

    ctl = phy_read(phydev, MII_BMCR);

    if (ctl < 0) {
        return ctl;
    }

    ctl |= (BMCR_ANENABLE | BMCR_ANRESTART);

    /* Don't isolate the PHY if we're negotiating */
    ctl &= ~(BMCR_ISOLATE);

    ctl = phy_write(phydev, MII_BMCR, ctl);

    return ctl;
}

EXPORT_SYMBOL(genphy_restart_aneg);

/**
 * @brief 配置 PHY 的自协商或强制模式
 *
 * @details 自协商未开启时直接调用 genphy_setup_forced 写 BMCR。开启时先
 *          配置广告，出错返回；若广告未变化，则再读 BMCR，发现自协商未使能
 *          或 PHY 处于隔离状态时仍需重启协商；最终仅在需要时调用
 *          genphy_restart_aneg。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 成功返回非负值，失败返回负错误码
 */
int genphy_config_aneg(struct phy_device *phydev)
{
    int result;

    if (AUTONEG_ENABLE != phydev->autoneg) {
        return genphy_setup_forced(phydev);
    }

    result = genphy_config_advert(phydev);

    if (result < 0) { /* error */
        return result;
    }

    if (result == 0) {
        /* Advertisement hasn't changed, but maybe aneg was never on to
         * begin with?  Or maybe phy was isolated? */
        int ctl = phy_read(phydev, MII_BMCR);

        if (ctl < 0) {
            return ctl;
        }

        if (!(ctl & BMCR_ANENABLE) || (ctl & BMCR_ISOLATE)) {
            result = 1; /* do restart aneg */
        }
    }

    /* Only restart aneg if we are advertising something different
     * than we were before.  */
    if (result > 0) {
        result = genphy_restart_aneg(phydev);
    }

    return result;
}

EXPORT_SYMBOL(genphy_config_aneg);

/**
 * @brief 更新 phydev 中的链路状态
 *
 * @details 先对 BMSR 做一次哑读以使状态位锁存，再读一次并以 BMSR_LSTATUS
 *          位更新 @c phydev->link。
 *
 * @param[in,out] phydev 目标 PHY 设备，link 字段被更新
 *
 * @return 成功返回 0，读取失败返回负错误码
 */
int genphy_update_link(struct phy_device *phydev)
{
    int status;

    /* Do a fake read */
    status = phy_read(phydev, MII_BMSR);

    if (status < 0) {
        return status;
    }

    /* Read link and autonegotiation status */
    status = phy_read(phydev, MII_BMSR);

    if (status < 0) {
        return status;
    }

    if ((status & BMSR_LSTATUS) == 0) {
        phydev->link = 0;
    } else {
        phydev->link = 1;
    }

    return 0;
}

EXPORT_SYMBOL(genphy_update_link);

/**
 * @brief 读取链路状态并解析当前速率、双工与流控
 *
 * @details 先调用 genphy_update_link 更新链路。自协商模式下：若支持千兆，
 *          读 STAT1000 与 CTRL1000 并取交集（CTRL1000 位左移 2 位对齐），
 *          再读 LPA 与 ADVERTISE 并取交集；随后默认 10M 半双工，按千兆、
 *          百兆、十兆全双工的顺序选出生效速率与双工，全双工时依据 LPA 的
 *          Pause/Asym Pause 位设置流控。强制模式下直接由 BMCR 的速率位与
 *          全双工位推导，并清零流控。
 *
 * @param[in,out] phydev 目标 PHY 设备，更新 link/speed/duplex/pause 等字段
 *
 * @return 成功返回 0，读取失败返回负错误码
 */
int genphy_read_status(struct phy_device *phydev)
{
    int adv;
    int err;
    int lpa;
    int lpagb = 0;

    /* Update the link, but return if there
     * was an error */
    err       = genphy_update_link(phydev);

    if (err) {
        return err;
    }

    if (AUTONEG_ENABLE == phydev->autoneg) {
        if (phydev->supported & (SUPPORTED_1000baseT_Half | SUPPORTED_1000baseT_Full)) {
            lpagb = phy_read(phydev, MII_STAT1000);

            if (lpagb < 0) {
                return lpagb;
            }

            adv = phy_read(phydev, MII_CTRL1000);

            if (adv < 0) {
                return adv;
            }

            lpagb &= adv << 2;
        }

        lpa = phy_read(phydev, MII_LPA);

        if (lpa < 0) {
            return lpa;
        }

        adv = phy_read(phydev, MII_ADVERTISE);

        if (adv < 0) {
            return adv;
        }

        lpa &= adv;

        phydev->speed  = SPEED_10;
        phydev->duplex = DUPLEX_HALF;
        phydev->pause = phydev->asym_pause = 0;

        if (lpagb & (LPA_1000FULL | LPA_1000HALF)) {
            phydev->speed = SPEED_1000;

            if (lpagb & LPA_1000FULL) {
                phydev->duplex = DUPLEX_FULL;
            }
        } else if (lpa & (LPA_100FULL | LPA_100HALF)) {
            phydev->speed = SPEED_100;

            if (lpa & LPA_100FULL) {
                phydev->duplex = DUPLEX_FULL;
            }
        } else if (lpa & LPA_10FULL) {
            phydev->duplex = DUPLEX_FULL;
        }

        if (phydev->duplex == DUPLEX_FULL) {
            phydev->pause      = lpa & LPA_PAUSE_CAP ? 1 : 0;
            phydev->asym_pause = lpa & LPA_PAUSE_ASYM ? 1 : 0;
        }
    } else {
        int bmcr = phy_read(phydev, MII_BMCR);

        if (bmcr < 0) {
            return bmcr;
        }

        if (bmcr & BMCR_FULLDPLX) {
            phydev->duplex = DUPLEX_FULL;
        } else {
            phydev->duplex = DUPLEX_HALF;
        }

        if (bmcr & BMCR_SPEED1000) {
            phydev->speed = SPEED_1000;
        } else if (bmcr & BMCR_SPEED100) {
            phydev->speed = SPEED_100;
        } else {
            phydev->speed = SPEED_10;
        }

        phydev->pause = phydev->asym_pause = 0;
    }

    return 0;
}

EXPORT_SYMBOL(genphy_read_status);

/**
 * @brief 通用 PHY 的能力探测与初始化
 *
 * @details 先把 TP/MII/AUI/FIBRE/BNC 端口能力作为基础，再读 BMSR 按
 *          ANEGCAPABLE、100/10 Mbps 全半双工能力位补充；若 ESTATEN 置位，
 *          继续读 ESTATUS 补充千兆能力。最终把结果同时写入 supported 与
 *          advertising。
 *
 * @param[in,out] phydev 目标 PHY 设备
 *
 * @return 成功返回 0，读取失败返回负错误码
 */

static int genphy_config_init(struct phy_device *phydev)
{
    int      val;
    uint32_t features;

    /* For now, I'll claim that the generic driver supports
     * all possible port types */
    features = (SUPPORTED_TP | SUPPORTED_MII | SUPPORTED_AUI | SUPPORTED_FIBRE | SUPPORTED_BNC);

    /* Do we support autonegotiation? */
    val      = phy_read(phydev, MII_BMSR);

    if (val < 0) {
        return val;
    }

    if (val & BMSR_ANEGCAPABLE) {
        features |= SUPPORTED_Autoneg;
    }

    if (val & BMSR_100FULL) {
        features |= SUPPORTED_100baseT_Full;
    }

    if (val & BMSR_100HALF) {
        features |= SUPPORTED_100baseT_Half;
    }

    if (val & BMSR_10FULL) {
        features |= SUPPORTED_10baseT_Full;
    }

    if (val & BMSR_10HALF) {
        features |= SUPPORTED_10baseT_Half;
    }

    if (val & BMSR_ESTATEN) {
        val = phy_read(phydev, MII_ESTATUS);

        if (val < 0) {
            return val;
        }

        if (val & ESTATUS_1000_TFULL) {
            features |= SUPPORTED_1000baseT_Full;
        }

        if (val & ESTATUS_1000_THALF) {
            features |= SUPPORTED_1000baseT_Half;
        }
    }

    phydev->supported   = features;
    phydev->advertising = features;

    return 0;
}

/**
 * @brief 通用 PHY 挂起
 *
 * @details 持锁读取 BMCR，置位 BMCR_PDOWN 后写回，使 PHY 进入低功耗状态。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 恒返回 0
 *
 * @note 属代码现状，本批仅登记不改：未检查 BMCR 读写结果，失败时仍返回 0。
 */

int genphy_suspend(struct phy_device *phydev)
{
    int value;

    mutex_lock(&phydev->lock);

    value = phy_read(phydev, MII_BMCR);
    phy_write(phydev, MII_BMCR, (value | BMCR_PDOWN));

    mutex_unlock(&phydev->lock);

    return 0;
}

EXPORT_SYMBOL(genphy_suspend);

/**
 * @brief 通用 PHY 恢复
 *
 * @details 持锁读取 BMCR，清除 BMCR_PDOWN 位后写回，使 PHY 退出低功耗状态。
 *
 * @param[in] phydev 目标 PHY 设备
 *
 * @return 恒返回 0
 *
 * @note 属代码现状，本批仅登记不改：未检查 BMCR 读写结果，失败时仍返回 0。
 */

int genphy_resume(struct phy_device *phydev)
{
    int value;

    mutex_lock(&phydev->lock);

    value = phy_read(phydev, MII_BMCR);
    phy_write(phydev, MII_BMCR, (value & ~BMCR_PDOWN));

    mutex_unlock(&phydev->lock);

    return 0;
}

EXPORT_SYMBOL(genphy_resume);

/**
 * @brief PHY 设备的总线 probe 回调
 *
 * @details 记录匹配到的 phy_driver；若驱动未声明 PHY_HAS_INTERRUPT 而中断号
 *          有效，则退化为 PHY_POLL；驱动声明 PHY_IS_INTERNAL 时标记为内部
 *          PHY。持锁把 supported/advertising 初始化为驱动能力、状态置为
 *          PHY_READY，并调用驱动自身的 probe 回调。
 *
 * @param[in,out] dev 待探测的 PHY 内嵌设备
 *
 * @return 驱动 probe 的结果，0 表示成功
 */
static int phy_probe(struct device *dev)
{
    struct phy_device    *phydev;
    struct phy_driver    *phydrv;
    struct device_driver *drv;
    int                   err = 0;

    phydev                    = to_phy_device(dev);

    drv                       = phydev->dev.driver;
    phydrv                    = to_phy_driver(drv);
    phydev->drv               = phydrv;

    /* Disable the interrupt if the PHY doesn't support it
     * but the interrupt is still a valid one
     */
    if (!(phydrv->flags & PHY_HAS_INTERRUPT) && phy_interrupt_is_valid(phydev)) {
        phydev->irq = PHY_POLL;
    }

    if (phydrv->flags & PHY_IS_INTERNAL) {
        phydev->is_internal = true;
    }

    mutex_lock(&phydev->lock);

    /* Start out supporting everything. Eventually,
     * a controller will attach, and may modify one
     * or both of these values */
    phydev->supported   = phydrv->features;
    phydev->advertising = phydrv->features;

    /* Set the state to READY by default */
    phydev->state       = PHY_READY;

    if (phydev->drv->probe) {
        err = phydev->drv->probe(phydev);
    }

    mutex_unlock(&phydev->lock);

    return err;
}

/**
 * @brief PHY 设备的总线 remove 回调
 *
 * @details 持锁把状态置为 PHY_DOWN，调用驱动的 remove 回调（若提供），
 *          最后清空 phydev->drv。
 *
 * @param[in,out] dev 待移除的 PHY 内嵌设备
 *
 * @return 恒返回 0
 */

static int phy_remove(struct device *dev)
{
    struct phy_device *phydev;

    phydev = to_phy_device(dev);

    mutex_lock(&phydev->lock);
    phydev->state = PHY_DOWN;
    mutex_unlock(&phydev->lock);

    if (phydev->drv->remove) {
        phydev->drv->remove(phydev);
    }

    phydev->drv = NULL;

    return 0;
}

/**
 * @brief 向 PHY 层注册一个 PHY 驱动
 *
 * @details 若驱动名称为空则以 @c new_driver->name 补齐；随后把内嵌
 *          device_driver 的总线设为 mdio_bus_type、probe/remove 设为
 *          phy_probe/phy_remove，再调用 driver_register 注册。
 *
 * @param[in,out] new_driver 待注册的 PHY 驱动
 *
 * @return 成功返回 0，注册失败返回其错误码
 */
int phy_driver_register(struct phy_driver *new_driver)
{
    int retval;

    if (!strlen(new_driver->driver.name)) {
        strncpy(new_driver->driver.name, new_driver->name, sizeof(new_driver->driver.name));
    }

    new_driver->driver.bus    = &mdio_bus_type;
    new_driver->driver.probe  = phy_probe;
    new_driver->driver.remove = phy_remove;

    retval                    = driver_register(&new_driver->driver);

    if (retval) {
        pr_err("%s: Error %d in registering driver\n", new_driver->name, retval);

        return retval;
    }

    pr_debug("%s: Registered new driver\n", new_driver->name);

    return 0;
}

EXPORT_SYMBOL(phy_driver_register);

/**
 * @brief 批量注册 PHY 驱动
 *
 * @details 从数组首元素开始逐个注册；某个失败时，按逆序注销此前已注册的
 *          驱动后退出循环。
 *
 * @param[in] new_driver 驱动数组首地址
 * @param[in] n 驱动个数
 *
 * @return 全部成功返回 0，否则返回首个失败驱动的错误码
 */

int phy_drivers_register(struct phy_driver *new_driver, int n)
{
    int i, ret = 0;

    for (i = 0; i < n; i++) {
        ret = phy_driver_register(new_driver + i);

        if (ret) {
            while (i-- > 0) {
                phy_driver_unregister(new_driver + i);
            }

            break;
        }
    }

    return ret;
}

EXPORT_SYMBOL(phy_drivers_register);

/**
 * @brief 注销单个 PHY 驱动
 *
 * @details 调用 driver_unregister 把内嵌 device_driver 从总线移除。
 *
 * @param[in] drv 待注销的 PHY 驱动
 */

void phy_driver_unregister(struct phy_driver *drv)
{
    driver_unregister(&drv->driver);
}

EXPORT_SYMBOL(phy_driver_unregister);

/**
 * @brief 批量注销 PHY 驱动
 *
 * @details 按数组顺序逐个注销共 @p n 个驱动。
 *
 * @param[in] drv 驱动数组首地址
 * @param[in] n 驱动个数
 */

void phy_drivers_unregister(struct phy_driver *drv, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        phy_driver_unregister(drv + i);
    }
}

EXPORT_SYMBOL(phy_drivers_unregister);

static struct phy_driver genphy_driver = {
    .phy_id      = 0xffffffff,
    .phy_id_mask = 0xffffffff,
    .name        = "Generic PHY",
    .config_init = genphy_config_init,
    .features    = 0,
    .config_aneg = genphy_config_aneg,
    .read_status = genphy_read_status,
    .suspend     = genphy_suspend,
    .resume      = genphy_resume,
#if 0
    .driver     = {.owner= THIS_MODULE, },
#endif
};

/**
 * @brief 模块初始化入口，初始化 MDIO 总线并注册通用 PHY 驱动
 *
 * @details 先初始化 MDIO 总线子系统，失败直接返回；再注册通用 PHY 驱动，
 *          失败时回滚 MDIO 总线初始化。
 *
 * @return 成功返回 0，否则返回失败步骤的错误码
 */

static int __init phy_init(void)
{
    int rc;

    rc = mdio_bus_init();

    if (rc) {
        return rc;
    }

    rc = phy_driver_register(&genphy_driver);

    if (rc) {
        mdio_bus_exit();
    }

    return rc;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit phy_exit(void)
{
    phy_driver_unregister(&genphy_driver);
    mdio_bus_exit();
}

VMM_DECLARE_MODULE2(MODULE_NAME, MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
