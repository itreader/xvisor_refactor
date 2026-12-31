/**
 * @file drivers/net/phy/mdio-sun4i.c
 * @brief 中文简要说明
 */
/*
 * Allwinner EMAC MDIO interface driver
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

#include <linux/delay.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of_address.h>
#include <linux/of_mdio.h>
#include <linux/phy.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>

#define MODULE_DESC       "Allwinner EMAC MDIO interface driver"
#define MODULE_AUTHOR     "Pranav Sawargaonkar"
#define MODULE_LICENSE    "GPL"
#define MODULE_IPRIORITY  (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT       sun4i_mdio_driver_init
#define MODULE_EXIT       sun4i_mdio_driver_exit

#define EMAC_MAC_MCMD_REG (0x00)
#define EMAC_MAC_MADR_REG (0x04)
#define EMAC_MAC_MWTD_REG (0x08)
#define EMAC_MAC_MRDD_REG (0x0c)
#define EMAC_MAC_MIND_REG (0x10)
#define EMAC_MAC_SSRR_REG (0x14)

#define MDIO_TIMEOUT      (msecs_to_jiffies(100))

struct sun4i_mdio_data {
    void __iomem     *membase;
    struct regulator *regulator;
};

/**
 * @brief 通过 Allwinner EMAC 的 MDIO 控制器读取 PHY 寄存器
 *
 * @details 先向 MADR 写入 (PHY 地址 << 8) | 寄存器号，再拉高 MCMD 启动读事务；
 *          随后轮询 MIND 的忙位，直到清零或超过 100ms 超时（返回 -ETIMEDOUT）；
 *          完成后拉低 MCMD，并从 MRDD 读取数据返回。
 *
 * @param[in] bus MII 总线，private 字段指向 sun4i_mdio_data
 * @param[in] mii_id PHY 地址
 * @param[in] regnum PHY 寄存器号
 *
 * @return 成功返回 MRDD 中的原始读值（32 位），超时返回 -ETIMEDOUT
 */

static int sun4i_mdio_read(struct mii_bus *bus, int mii_id, int regnum)
{
    struct sun4i_mdio_data *data = bus->private;
    uint64_t                timeout_jiffies;
    int                     value;

    /* issue the phy address and reg */
    writel((mii_id << 8) | regnum, data->membase + EMAC_MAC_MADR_REG);
    /* pull up the phy io line */
    writel(0x1, data->membase + EMAC_MAC_MCMD_REG);

    /* Wait read complete */
    timeout_jiffies = jiffies + MDIO_TIMEOUT;

    while (readl(data->membase + EMAC_MAC_MIND_REG) & 0x1) {
        if (time_is_before_jiffies(timeout_jiffies)) {
            return -ETIMEDOUT;
        }

        msleep(1);
    }

    /* push down the phy io line */
    writel(0x0, data->membase + EMAC_MAC_MCMD_REG);
    /* and read data */
    value = readl(data->membase + EMAC_MAC_MRDD_REG);

    return value;
}

/**
 * @brief 通过 Allwinner EMAC 的 MDIO 控制器写入 PHY 寄存器
 *
 * @details 与读操作相同，先写 MADR 并拉高 MCMD 启动事务，轮询 MIND 忙位至
 *          清零；若 100ms 内未完成返回 -ETIMEDOUT。事务完成后拉低 MCMD，
 *          再把 @p value 写入 MWTD 完成写操作。
 *
 * @param[in] bus MII 总线，private 字段指向 sun4i_mdio_data
 * @param[in] mii_id PHY 地址
 * @param[in] regnum PHY 寄存器号
 * @param[in] value 待写入的 16 位值
 *
 * @return 成功返回 0，超时返回 -ETIMEDOUT
 */

static int sun4i_mdio_write(struct mii_bus *bus, int mii_id, int regnum, uint16_t value)
{
    struct sun4i_mdio_data *data = bus->private;
    uint64_t                timeout_jiffies;

    /* issue the phy address and reg */
    writel((mii_id << 8) | regnum, data->membase + EMAC_MAC_MADR_REG);
    /* pull up the phy io line */
    writel(0x1, data->membase + EMAC_MAC_MCMD_REG);

    /* Wait read complete */
    timeout_jiffies = jiffies + MDIO_TIMEOUT;

    while (readl(data->membase + EMAC_MAC_MIND_REG) & 0x1) {
        if (time_is_before_jiffies(timeout_jiffies)) {
            return -ETIMEDOUT;
        }

        msleep(1);
    }

    /* push down the phy io line */
    writel(0x0, data->membase + EMAC_MAC_MCMD_REG);
    /* and write data */
    writel(value, data->membase + EMAC_MAC_MWTD_REG);

    return 0;
}

/**
 * @brief MDIO 总线复位回调（空实现）
 *
 * @details 该控制器无需额外复位动作，直接返回成功。
 *
 * @param[in] bus MII 总线（未使用）
 *
 * @return 恒返回 0
 */

static int sun4i_mdio_reset(struct mii_bus *bus)
{
    return 0;
}

/**
 * @brief 探测并初始化 Allwinner EMAC MDIO 总线
 *
 * @details 分配 mii_bus（附带 sun4i_mdio_data 私有区），设置名称、读写与复位
 *          回调、总线 ID 及父设备；分配并初始化每个 PHY 的中断号为 PHY_POLL；
 *          从设备树映射寄存器基址；获取名为 @c phy 的稳压器并在成功获取时
 *          使能；最后调用 of_mdiobus_register 按设备树注册 PHY，并把总线保存
 *          为驱动数据。稳压器返回 -EPROBE_DEFER 时向上透传以便稍后重试，
 *          其它错误仅打印提示并继续。
 *
 * @param[in] pdev 平台设备
 *
 * @return 成功返回 0，内存不足返回 -ENOMEM，需延迟探测返回 -EPROBE_DEFER，
 *         其余失败返回对应错误码
 *
 * @note 属代码现状，本批仅登记不改：寄存器映射失败时直接 return -ENOMEM，
 *       未释放已分配的 bus 与 irq 数组；另外稳压器获取失败后
 *       data->regulator 为错误指针，后续 of_mdiobus_register 失败会走到
 *       regulator_disable 并解引用该错误指针。
 */

static int sun4i_mdio_probe(vmm_device_t *pdev)
{
    struct device_node     *np = pdev->of_node;
    struct mii_bus         *bus;
    struct sun4i_mdio_data *data;
    int                     ret, i;
    virtual_addr_t          reg_addr;

    bus = mdiobus_alloc_size(sizeof(*data));

    if (!bus) {
        return -ENOMEM;
    }

    bus->name  = "sun4i_mii_bus";
    bus->read  = &sun4i_mdio_read;
    bus->write = &sun4i_mdio_write;
    bus->reset = &sun4i_mdio_reset;
    snprintf(bus->id, MII_BUS_ID_SIZE, "%s-mii", dev_name(pdev));
    bus->parent = pdev;

#if 0
    bus->irq = devm_kzalloc(&pdev->dev, sizeof(int) * PHY_MAX_ADDR,
                            GFP_KERNEL);
#endif
    bus->irq = kzalloc(sizeof(int) * PHY_MAX_ADDR, GFP_KERNEL);

    if (!bus->irq) {
        ret = -ENOMEM;
        goto err_out_free_mdiobus;
    }

    for (i = 0; i < PHY_MAX_ADDR; i++) {
        bus->irq[i] = PHY_POLL;
    }

    data = bus->private;
#if 0
    res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    data->membase = devm_ioremap_resource(&pdev->dev, res);

    if (IS_ERR(data->membase)) {
        ret = PTR_ERR(data->membase);
        goto err_out_free_mdiobus;
    }

#endif

    if ((ret = vmm_device_tree_request_regmap(np, &reg_addr, 0, "Sun4i MDIO"))) {
        vmm_printf("%s: Failed to ioremap\n", __func__);
        return -ENOMEM;
    }

    data->membase = (void *)reg_addr;

#if 0
    data->regulator = devm_regulator_get(&pdev->dev, "phy");
#endif
    data->regulator = devm_regulator_get(pdev, "phy");

    if (IS_ERR(data->regulator)) {
        if (PTR_ERR(data->regulator) == -EPROBE_DEFER) {
            return -EPROBE_DEFER;
        }

        dev_info(pdev, "no regulator found\n");
    } else {
        ret = regulator_enable(data->regulator);

        if (ret) {
            goto err_out_free_mdiobus;
        }
    }

    ret = of_mdiobus_register(bus, np);

    if (ret < 0) {
        goto err_out_disable_regulator;
    }

    platform_set_drvdata(pdev, bus);

    return 0;

err_out_disable_regulator:
    regulator_disable(data->regulator);
err_out_free_mdiobus:
    mdiobus_free(bus);
    return ret;
}

/**
 * @brief 卸载 Allwinner EMAC MDIO 总线
 *
 * @details 注销 mii_bus，释放 probe 中手工分配的 irq 数组，再释放总线结构。
 *
 * @param[in] pdev 平台设备
 *
 * @return 恒返回 0
 *
 * @note 属代码现状，本批仅登记不改：probe 中使能的稳压器在此未关闭。
 */

static int sun4i_mdio_remove(vmm_device_t *pdev)
{
    struct mii_bus *bus = platform_get_drvdata(pdev);

    mdiobus_unregister(bus);
    /* since we have not used devm_kzalloc to alloc this meomory */
    kfree(bus->irq);
    mdiobus_free(bus);

    return 0;
}

static struct vmm_device_tree_nodeid sun4i_mdio_device_tree_ids[] = {
    {.compatible = "allwinner,sun4i-mdio"},
    {/* end of list */},
};

static vmm_driver_t sun4i_mdio_driver = {
    .probe       = sun4i_mdio_probe,
    .remove      = sun4i_mdio_remove,
    .name        = "sun4i-mdio",
    .match_table = sun4i_mdio_device_tree_ids,
};

/**
 * @brief 模块初始化入口，注册 sun4i MDIO 平台驱动
 *
 * @details 把 sun4i_mdio_driver 注册到 vmm 设备驱动框架，由框架按设备树
 *          compatible 匹配后回调 probe。
 *
 * @return 注册结果，0 表示成功
 */

static int __init sun4i_mdio_driver_init(void)
{
    return vmm_device_driver_register_driver(&sun4i_mdio_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit sun4i_mdio_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&sun4i_mdio_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
