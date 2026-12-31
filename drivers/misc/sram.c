/**
 * @file drivers/misc/sram.c
 * @brief 中文简要说明
 */
/*
 * Generic on-chip SRAM allocation driver
 *
 * Copyright (C) 2012 Philipp Zabel, Pengutronix
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 * @file sram.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief 通用片上 SRAM 分配驱动
 */
#include <drv/clk.h>
#include <libs/genalloc.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_modules.h>

#define MODULE_AUTHOR        "Jimmy Durand Wesolowski"
#define MODULE_LICENSE       "GPL"
#define MODULE_DESC          "Generic on-chip SRAM allocation driver"
#define MODULE_IPRIORITY     1
#define MODULE_INIT          sram_init
#define MODULE_EXIT          sram_exit

/* ilog2 of 4096 */
#define SRAM_GRANULARITY_LOG 12

struct sram_dev {
    struct gen_pool *pool;
    struct clk      *clk;
};

/**
 * @brief 探测并初始化片上 SRAM 分配器
 *
 * @details 读取设备树中的物理基址与长度，映射寄存器后创建 SRAM 设备
 *          实例，按需获取并使能时钟，创建颗粒度为 4 KiB 的内存池并把
 *          该区间加入池中。
 *
 * @param[in] dev 平台设备
 *
 * @return 成功返回 0，解析设备树、映射或创建内存池失败返回相应错误码
 *
 * @note 错误路径存在三处问题：基址/映射失败时 @c sram 仍为 NULL 就
 *       解引用 @c sram->pool；内存池创建失败后未跳转错误处理，继续以
 *       空指针调用 gen_pool_add_virt()；用 vmm_free() 释放
 *       vmm_devm_zalloc() 分配的设备托管内存，与分配器不匹配。
 *       属代码现状，本批仅登记不改。
 */

static int sram_probe(vmm_device_t *dev)
{
    void            *virt_base = NULL;
    struct sram_dev *sram      = NULL;
    physical_addr_t  start     = 0;
    virtual_size_t   size      = 0;
    int              ret       = VMM_OK;

    ret                        = vmm_device_tree_regaddr(dev->of_node, &start, 0);

    if (VMM_OK != ret) {
        vmm_printf("%s: Failed to get device base\n", dev->name);
        return ret;
    }

    ret = vmm_device_tree_regsize(dev->of_node, &size, 0);

    if (VMM_OK != ret) {
        vmm_printf("%s: Failed to get device size\n", dev->name);
        goto err_out;
    }

    virt_base = (void *)vmm_host_iomap(start, size);

    if (NULL == virt_base) {
        vmm_printf("%s: Failed to get remap memory\n", dev->name);
        ret = VMM_ERR_NOMEM;
        goto err_out;
    }

    sram = vmm_devm_zalloc(dev, sizeof(*sram));

    if (!sram) {
        vmm_printf("%s: Failed to allocate structure\n", dev->name);
        ret = VMM_ERR_NOMEM;
        goto err_out;
    }

    sram->clk = devm_clock_get(dev, NULL);

    if (VMM_IS_ERR(sram->clk)) {
        sram->clk = NULL;
    } else {
        clock_prepare_enable(sram->clk);
    }

    sram->pool = devm_gen_pool_create(dev, SRAM_GRANULARITY_LOG);

    if (!sram->pool) {
        vmm_printf("%s: Failed to create memory pool\n", dev->name);
        ret = VMM_ERR_NOMEM;
    }

    ret = gen_pool_add_virt(sram->pool, (uint64_t)virt_base, start, size);

    if (ret < 0) {
        vmm_printf("%s: Failed to add memory chunk\n", dev->name);
        goto err_out;
    }

    vmm_device_driver_set_data(dev, sram);

    vmm_printf("%s: SRAM pool: %" PRISIZE " KiB @ 0x%p\n", dev->name, size / 1024, virt_base);

    return 0;

err_out:

    if (sram->pool) {
        gen_pool_destroy(sram->pool);
    }

#if 0

    if (sram->clk)
        clock_disable_unprepare(sram->clk);

#endif /* 0 */

    if (sram) {
        vmm_free(sram);
    }

    sram = NULL;

    if (virt_base) {
        vmm_host_iounmap((virtual_addr_t)virt_base);
    }

    virt_base = NULL;

    return ret;
}

/**
 * @brief 卸载片上 SRAM 设备
 *
 * @details 若仍有未归还的 SRAM 则打印告警，随后销毁内存池并关闭时钟。
 *
 * @param[in] dev 平台设备
 *
 * @return 恒返回 0
 */

static int sram_remove(vmm_device_t *dev)
{
    struct sram_dev *sram = vmm_device_driver_get_data(dev);

    if (gen_pool_avail(sram->pool) < gen_pool_size(sram->pool)) {
        vmm_printf("%s: removed while SRAM allocated\n", dev->name);
    }

    gen_pool_destroy(sram->pool);

    if (sram->clk) {
        clock_disable_unprepare(sram->clk);
    }

    return 0;
}

static struct vmm_device_tree_nodeid sram_device_tree_ids[] = {{.compatible = "mmio-sram"}, {}};

static vmm_driver_t sram_driver                             = {
                                .name        = "sram",
                                .match_table = sram_device_tree_ids,
                                .probe       = sram_probe,
                                .remove      = sram_remove,
};

/**
 * @brief 模块初始化：注册片上 SRAM 驱动
 *
 * @return 驱动注册结果
 */

static int __init sram_init(void)
{
    return vmm_device_driver_register_driver(&sram_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit sram_exit(void)
{
    vmm_device_driver_unregister_driver(&sram_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
