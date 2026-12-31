/**
 * Copyright (C) 2016 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file vmm_platform_msi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 平台 MSI（Platform MSI）域实现
 */

#include <libs/idr.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_msi.h>

#define DEV_ID_SHIFT    21
#define MAX_DEVICE_MSIS (1 << (32 - DEV_ID_SHIFT))

/**
 * @brief 平台 MSI 私有数据结构，保存（虚构但唯一的）设备 ID 与消息写入回调
 */
struct vmm_platform_msi_priv_data {
    vmm_device_t           *dev;       /**< 所属设备 */
    void                   *host_data; /**< MSI 控制器私有数据 */
    vmm_msi_alloc_info_t    arg;       /**< 中断分配信息 */
    vmm_irq_write_msi_msg_t write_msg; /**< 写入 MSI 消息的回调 */
    int                     devid;     /**< 设备 ID（由 IDA 分配器分配） */
};

/* 设备 ID 分配器 */
static DEFINE_IDA(platform_msi_devid_ida);

/**
 * @brief          将 MSI 描述符换算为全局唯一的硬件中断号
 *
 * @param[in]      desc MSI 描述符指针
 *
 * @return         硬件中断号（由设备 ID 与描述符在 MSI 列表中的位置组合而成）
 */
static uint32_t platform_msi_calc_hw_irq(struct vmm_msi_descriptor *desc)
{
    uint32_t devid = desc->platform.msi_priv_data->devid;

    return (devid << (32 - DEV_ID_SHIFT)) | desc->platform.msi_index;
}

/**
 * @brief          填充平台 MSI 的中断分配信息
 *
 * @param[in,out]  arg  中断分配信息（回填描述符指针与硬件中断号）
 * @param[in]      desc MSI 描述符指针
 */
static void platform_msi_set_desc(vmm_msi_alloc_info_t *arg, struct vmm_msi_descriptor *desc)
{
    arg->desc       = desc;
    arg->hw_irq_num = platform_msi_calc_hw_irq(desc);
}

/**
 * @brief          转发 MSI 消息写入请求到底层回调
 *
 * @param[in]      domain     MSI 域指针（未使用）
 * @param[in]      desc       MSI 描述符指针
 * @param[in]      hirq       主机中断号（未使用）
 * @param[in]      hw_irq_num 硬件中断号（未使用）
 * @param[in]      msg        待写入的 MSI 消息
 */
static void platform_msi_write_msg(
    vmm_msi_domain_t *domain, struct vmm_msi_descriptor *desc, uint32_t hirq, uint32_t hw_irq_num, struct vmm_msi_msg *msg)
{
    desc->platform.msi_priv_data->write_msg(desc, msg);
}

/**
 * @brief          为平台 MSI 域补充默认操作回调
 *
 * @param[in,out]  ops MSI 域操作集（缺失的回调将被填入默认实现）
 */
static void platform_msi_update_dom_ops(struct vmm_msi_domain_ops *ops)
{
    if (ops->set_desc == NULL) {
        ops->set_desc = platform_msi_set_desc;
    }

    if (ops->msi_write_msg == NULL) {
        ops->msi_write_msg = platform_msi_write_msg;
    }
}

/**
 * @brief          创建平台 MSI 中断域
 *
 * @param[in]      fwnode 设备树节点指针
 * @param[in,out]  ops    MSI 域操作集
 * @param[in]      parent 父中断域指针
 * @param[in]      flags  创建标志（如 VMM_MSI_FLAG_USE_DEF_DOM_OPS）
 * @param[in]      data   控制器私有数据
 *
 * @return         创建成功的 MSI 域指针；失败返回 NULL
 */
vmm_msi_domain_t *vmm_platform_msi_create_domain(
    vmm_device_tree_node_t *fwnode, struct vmm_msi_domain_ops *ops, struct vmm_host_irq_domain *parent, uint64_t flags, void *data)
{
    if (!fwnode || !ops || !parent) {
        return NULL;
    }

    if ((flags & VMM_MSI_FLAG_USE_DEF_DOM_OPS) != 0) {
        platform_msi_update_dom_ops(ops);
    }

    return vmm_msi_create_domain(VMM_MSI_DOMAIN_PLATFORM, fwnode, ops, parent, flags, data);
}

/**
 * @brief          销毁平台 MSI 中断域
 *
 * @param[in]      domain 待销毁的 MSI 域指针
 */
void vmm_platform_msi_destroy_domain(vmm_msi_domain_t *domain)
{
    vmm_msi_destroy_domain(domain);
}

/**
 * @brief          为平台 MSI 分配私有数据
 *
 * @param[in]      dev           设备指针
 * @param[in]      nvec          申请的向量数量
 * @param[in]      write_msi_msg MSI 消息写入回调
 *
 * @return         成功返回分配的私有数据指针；失败返回错误指针（用 VMM_IS_ERR 判定）
 */
static struct vmm_platform_msi_priv_data *platform_msi_alloc_priv_data(vmm_device_t *dev, uint32_t nvec, vmm_irq_write_msi_msg_t write_msi_msg)
{
    struct vmm_platform_msi_priv_data *datap;

    /*
     * 每设备的中断数量上限为 MAX_DEVICE_MSIS。
     * 若需要提高该上限，应调整 DEV_ID_SHIFT，
     * 但这会影响可支持 MSI 的设备数量上限。
     */
    if (!dev->msi_domain || !write_msi_msg || !nvec || nvec > MAX_DEVICE_MSIS) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    if (dev->msi_domain->type != VMM_MSI_DOMAIN_PLATFORM) {
        vmm_printf("%s: Incompatible msi_domain, giving up\n", dev->name);
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    /* 该设备已分配过 MSI，拒绝重复分配 */
    if (!list_empty(dev_to_msi_list(dev))) {
        return VMM_ERR_RR_PTR(VMM_ERR_BUSY);
    }

    datap = vmm_zalloc(sizeof(*datap));

    if (!datap) {
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    datap->devid = ida_simple_get(&platform_msi_devid_ida, 0, 1 << DEV_ID_SHIFT, 0x0);

    if (datap->devid < 0) {
        int err = datap->devid;
        vmm_free(datap);
        return VMM_ERR_RR_PTR(err);
    }

    datap->write_msg = write_msi_msg;
    datap->dev       = dev;

    return datap;
}

/**
 * @brief          释放平台 MSI 私有数据
 *
 * @param[in]      d 待释放的私有数据指针
 *
 * @note           同时释放其占用的设备 ID
 */
static void platform_msi_free_priv_data(struct vmm_platform_msi_priv_data *d)
{
    ida_simple_remove(&platform_msi_devid_ida, d->devid);
    vmm_free(d);
}

/**
 * @brief          释放指定范围的平台 MSI 描述符
 *
 * @param[in]      dev  设备指针
 * @param[in]      base 起始 MSI 索引
 * @param[in]      nvec 索引范围长度
 */
static void platform_msi_free_descs(vmm_device_t *dev, int base, int nvec)
{
    struct vmm_msi_descriptor *desc = NULL;
    struct vmm_msi_descriptor *tmp  = NULL;

    list_for_each_entry_safe(desc, tmp, dev_to_msi_list(dev), list)
    {
        if (desc->platform.msi_index >= base && desc->platform.msi_index < (base + nvec)) {
            list_del(&desc->list);
            vmm_free_msi_entry(desc);
        }
    }
}

/**
 * @brief          为平台 MSI 分配描述符并关联主机中断
 *
 * @param[in]      dev  设备指针
 * @param[in]      hirq 起始主机中断号（为 0 时暂不关联）
 * @param[in]      nvec 向量数量
 * @param[in]      data 私有数据指针
 *
 * @return         0 表示成功；VMM_ERR_NOMEM 表示描述符分配失败
 */
static int platform_msi_alloc_descs_with_irq(vmm_device_t *dev, int hirq, int nvec, struct vmm_platform_msi_priv_data *data)

{
    struct vmm_msi_descriptor *desc;
    int                        i;
    int                        base = 0;

    if (!list_empty(dev_to_msi_list(dev))) {
        desc = list_last_entry(dev_to_msi_list(dev), struct vmm_msi_descriptor, list);
        base = desc->msi_index + 1;
    }

    for (i = 0; i < nvec; i++) {
        desc = vmm_alloc_msi_entry(dev);

        if (!desc) {
            break;
        }

        desc->platform.msi_priv_data = data;
        desc->msi_index              = base + i;
        desc->nvec_used              = 1;
        desc->hirq                   = hirq ? hirq + i : 0;

        list_add_tail(&desc->list, dev_to_msi_list(dev));
    }

    if (i != nvec) {
        /* 清理已分配的残留描述符 */
        platform_msi_free_descs(dev, base, nvec);

        return VMM_ERR_NOMEM;
    }

    return 0;
}

/**
 * @brief          为平台 MSI 分配描述符（不关联主机中断）
 *
 * @param[in]      dev  设备指针
 * @param[in]      nvec 向量数量
 * @param[in]      data 私有数据指针
 *
 * @return         0 表示成功；其它为错误码
 */
static int platform_msi_alloc_descs(vmm_device_t *dev, int nvec, struct vmm_platform_msi_priv_data *data)

{
    return platform_msi_alloc_descs_with_irq(dev, 0, nvec, data);
}

/**
 * @brief          在平台 MSI 域中为设备分配中断
 *
 * @param[in]      dev           设备指针
 * @param[in]      nvec          向量数量
 * @param[in]      write_msi_msg MSI 消息写入回调
 *
 * @return         0 表示成功；其它为错误码
 */
int vmm_platform_msi_domain_alloc_irqs(vmm_device_t *dev, uint32_t nvec, vmm_irq_write_msi_msg_t write_msi_msg)
{
    struct vmm_platform_msi_priv_data *priv_data;
    int                                err;

    priv_data = platform_msi_alloc_priv_data(dev, nvec, write_msi_msg);

    if (VMM_IS_ERR(priv_data) != 0) {
        return VMM_PTR_ERR(priv_data);
    }

    err = platform_msi_alloc_descs(dev, nvec, priv_data);

    if (err != 0) {
        goto out_free_priv_data;
    }

    err = vmm_msi_domain_alloc_irqs(dev->msi_domain, dev, nvec);

    if (err != 0) {
        goto out_free_desc;
    }

    return 0;

out_free_desc:
    platform_msi_free_descs(dev, 0, nvec);
out_free_priv_data:
    platform_msi_free_priv_data(priv_data);

    return err;
}

/**
 * @brief          释放平台 MSI 域中为设备分配的中断
 *
 * @param[in]      dev 设备指针
 */
void vmm_platform_msi_domain_free_irqs(vmm_device_t *dev)
{
    if (!list_empty(dev_to_msi_list(dev))) {
        struct vmm_msi_descriptor *desc;

        desc = first_msi_entry(dev);
        platform_msi_free_priv_data(desc->platform.msi_priv_data);
    }

    vmm_msi_domain_free_irqs(dev->msi_domain, dev);
    platform_msi_free_descs(dev, 0, MAX_DEVICE_MSIS);
}
