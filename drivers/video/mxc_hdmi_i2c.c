/**
 * @file drivers/video/mxc_hdmi_i2c.c
 * @brief 中文简要说明
 */
/*
 * Copyright (C) 2016 Open Wide
 * Copyright (C) 2016 Institut de Recherche Technologique SystemX
 *
 *
 * Copyright (C) 2011-2014 Freescale Semiconductor, Inc.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307 USA
 *
 * Copyright (C) 2010, Guennadi Liakhovetski <g.liakhovetski@gmx.de>
 *
 * SH-Mobile High-Definition Multimedia Interface (HDMI) driver
 * for SLISHDMI13T and SLIPHDMIT IP cores
 *
 *
 * @file mxc_hdmi_i2c.c
 * @author Jean Guyomarc'h (jean.guyomarch@openwide.fr)
 * @brief MXC HDMI 控制器的 I2C 适配器驱动
 */

#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_modules.h>
#include <vmm_notifier.h>

#include <linux/clk.h>
#include <linux/frame_buffer.h>
#include <linux/i2c.h>
#include <linux/mod_devicetable.h>
#include <linux/of.h>
#include <linux/printk.h>
#include <linux/types.h>

#include <video/ipu_pixfmt.h>

#include <imx-common.h>
#include <mxc_dispdrv.h>

#define MODULE_AUTHOR    "Jean Guyomarc'h"
#define MODULE_DESC      "MXC HDMI I2C driver"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY I2C_IPRIORITY
#define MODULE_INIT      hdmi_i2c_init
#define MODULE_EXIT      hdmi_i2c_exit

static struct i2c_client *hdmi_i2c = NULL;

/**
 * @brief 获取 HDMI I2C 适配器对应的 i2c_client
 *
 * @details 返回 probe 阶段保存的全局 @c hdmi_i2c 指针，供 HDMI 驱动在
 *          读取 EDID 等操作时直接复用该适配器。驱动未 probe 成功时为
 *          NULL，调用者需自行判空。
 *
 * @return 已注册的 HDMI I2C 客户端指针，未就绪时为 NULL
 */

struct i2c_client *mxc_hdmi_get_i2c_client(void)
{
    return hdmi_i2c;
}

EXPORT_SYMBOL(mxc_hdmi_get_i2c_client);

/**
 * @brief I2C 驱动探测回调
 *
 * @details 检查控制器是否同时支持 SMBus 字节传输与原生 I2C 传输，
 *          两者缺一即视为不满足 HDMI DDC 访问需求并返回错误；检查通过
 *          则把 @p client 记录到全局变量 @c hdmi_i2c 供后续使用。
 *
 * @param[in] client 匹配到的 I2C 客户端
 * @param[in] id 匹配的设备 ID 表项（本函数未使用）
 *
 * @return @c VMM_OK 表示成功，@c VMM_ERR_NODEV 表示适配器能力不足
 */

static int hdmi_i2c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE | I2C_FUNC_I2C)) {
        vmm_lerror(NULL, "Failed to get I2C client\n");
        return VMM_ERR_NODEV;
    }

    hdmi_i2c = client;
    return VMM_OK;
}

/**
 * @brief I2C 驱动移除回调
 *
 * @details 清空全局 @c hdmi_i2c 指针，避免解除绑定后仍被其它模块引用。
 *
 * @param[in] client 被移除的 I2C 客户端（本函数未使用）
 *
 * @return 恒为 @c VMM_OK
 */

static int hdmi_i2c_remove(struct i2c_client *client)
{
    hdmi_i2c = NULL;
    return VMM_OK;
}

static const struct i2c_device_id hdmi_i2c_id[] = {
    {"mxc_hdmi_i2c", 0},
    {/* sentinel */}
};

static const struct of_device_id imx_hdmi_i2c_match[] = {
    {
     .compatible = "fsl,imx6-hdmi-i2c",
     },
    {/* sentinel */}
};

static struct i2c_driver hdmi_i2c_driver = {
    .driver =
        {
                 .name        = "mxc_hdmi_i2c",
                 .match_table = imx_hdmi_i2c_match,
                 },
    .probe    = hdmi_i2c_probe,
    .remove   = hdmi_i2c_remove,
    .id_table = hdmi_i2c_id,
};

/**
 * @brief 模块初始化入口
 *
 * @details 向 I2C 核心注册 @c hdmi_i2c_driver，注册成功后由 I2C 核心
 *          按设备树兼容字符串 "fsl,imx6-hdmi-i2c" 匹配并调用 probe。
 *
 * @return I2C 驱动注册结果，@c VMM_OK 表示成功
 */

static int __init hdmi_i2c_init(void)
{
    return i2c_add_driver(&hdmi_i2c_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit hdmi_i2c_exit(void)
{
    i2c_del_driver(&hdmi_i2c_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
