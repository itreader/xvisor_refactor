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
 * @file vmm_msi.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 主机 MSI（Message Signaled Interrupt）框架通用实现
 */

#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_msi.h>
#include <vmm_spinlocks.h>

static DEFINE_SPINLOCK(msi_lock);
static LIST_HEAD(msi_domain_list);

/**
 * @brief          默认 MSI 域初始化回调（空实现）
 *
 * @param[in]      domain     域结构体指针
 * @param[in]      hirq       主机中断号
 * @param[in]      hw_irq_num 硬件中断号
 * @param[in]      arg        MSI 分配信息结构体指针
 *
 * @return         0
 */
static int msi_domain_ops_init(vmm_msi_domain_t *domain, uint32_t hirq, uint32_t hw_irq_num, vmm_msi_alloc_info_t *arg)
{
    return 0;
}

/**
 * @brief          默认 MSI 域释放回调（空实现）
 *
 * @param[in]      domain 域结构体指针
 * @param[in]      hirq   主机中断号
 */
static void msi_domain_ops_free(vmm_msi_domain_t *domain, uint32_t hirq) {}

/**
 * @brief          默认 MSI 域检查回调（空实现）
 *
 * @param[in]      domain 域结构体指针
 * @param[in]      dev    待检查的设备指针
 *
 * @return         0 表示允许该设备使用此 MSI 域
 */
static int msi_domain_ops_check(vmm_msi_domain_t *domain, vmm_device_t *dev)
{
    return 0;
}

/**
 * @brief          默认 MSI 域准备回调：清空分配信息
 *
 * @param[in]      domain 域结构体指针
 * @param[in]      dev    目标设备指针
 * @param[in]      nvec   请求的 MSI 向量数量
 * @param[out]     arg    待填充的 MSI 分配信息结构体指针
 *
 * @return         0
 */
static int msi_domain_ops_prepare(vmm_msi_domain_t *domain, vmm_device_t *dev, int nvec, vmm_msi_alloc_info_t *arg)
{
    memset(arg, 0, sizeof(*arg));
    return 0;
}

/**
 * @brief          默认 MSI 域完成回调（空实现）
 *
 * @param[in]      arg    MSI 分配信息结构体指针
 * @param[in]      retval 分配结果错误码
 */
static void msi_domain_ops_finish(vmm_msi_alloc_info_t *arg, int retval) {}

/**
 * @brief          默认 MSI 域描述符设置回调：记录当前处理的描述符
 *
 * @param[in,out]  arg  MSI 分配信息结构体指针
 * @param[in]      desc MSI 描述符指针
 */
static void msi_domain_ops_set_desc(vmm_msi_alloc_info_t *arg, struct vmm_msi_descriptor *desc)
{
    arg->desc = desc;
}

/**
 * @brief          默认 MSI 域错误处理回调：原样返回错误码
 *
 * @param[in]      domain 域结构体指针
 * @param[in]      desc   MSI 描述符指针
 * @param[in]      error  错误码
 *
 * @return         传入的 error
 */
static int msi_domain_ops_handle_error(vmm_msi_domain_t *domain, struct vmm_msi_descriptor *desc, int error)
{
    return error;
}

/**
 * @brief          默认 MSI 域写消息回调（空实现）
 *
 * @param[in]      domain     域结构体指针
 * @param[in]      desc       MSI 描述符指针
 * @param[in]      hirq       主机中断号
 * @param[in]      hw_irq_num 硬件中断号
 * @param[in]      msg        MSI 消息结构体指针
 */
static void msi_domain_ops_write_msg(
    vmm_msi_domain_t *domain, struct vmm_msi_descriptor *desc, uint32_t hirq, uint32_t hw_irq_num, struct vmm_msi_msg *msg)
{
}

static struct vmm_msi_domain_ops msi_domain_ops_default = {
    .msi_init      = msi_domain_ops_init,
    .msi_free      = msi_domain_ops_free,
    .msi_check     = msi_domain_ops_check,
    .msi_prepare   = msi_domain_ops_prepare,
    .msi_finish    = msi_domain_ops_finish,
    .set_desc      = msi_domain_ops_set_desc,
    .handle_error  = msi_domain_ops_handle_error,
    .msi_write_msg = msi_domain_ops_write_msg,
};

/**
 * @brief          用默认实现补齐 MSI 域未提供的操作回调
 *
 * @param[in,out]  domain 域结构体指针
 */
static void vmm_msi_domain_update_dom_ops(vmm_msi_domain_t *domain)
{
    struct vmm_msi_domain_ops *ops = domain->ops;

    if (ops == NULL) {
        domain->ops = &msi_domain_ops_default;
        return;
    }

    if (ops->msi_init == NULL) {
        ops->msi_init = msi_domain_ops_default.msi_init;
    }

    if (ops->msi_free == NULL) {
        ops->msi_free = msi_domain_ops_default.msi_free;
    }

    if (ops->msi_check == NULL) {
        ops->msi_check = msi_domain_ops_default.msi_check;
    }

    if (ops->msi_prepare == NULL) {
        ops->msi_prepare = msi_domain_ops_default.msi_prepare;
    }

    if (ops->msi_finish == NULL) {
        ops->msi_finish = msi_domain_ops_default.msi_finish;
    }

    if (ops->set_desc == NULL) {
        ops->set_desc = msi_domain_ops_default.set_desc;
    }

    if (ops->handle_error == NULL) {
        ops->handle_error = msi_domain_ops_default.handle_error;
    }

    if (ops->msi_write_msg == NULL) {
        ops->msi_write_msg = msi_domain_ops_default.msi_write_msg;
    }
}

/**
 * @brief          为设备分配一个 MSI 描述符
 *
 * @param[in]      dev 申请 MSI 描述符的设备指针
 *
 * @return         初始化完成的 MSI 描述符指针；内存不足时返回 NULL
 */
struct vmm_msi_descriptor *vmm_alloc_msi_entry(vmm_device_t *dev)
{
    struct vmm_msi_descriptor *desc = vmm_zalloc(sizeof(*desc));

    if (!desc) {
        return NULL;
    }

    INIT_LIST_HEAD(&desc->list);
    desc->dev = dev;

    return desc;
}

/**
 * @brief          释放一个 MSI 描述符
 *
 * @param[in]      entry 待释放的 MSI 描述符指针
 */
void vmm_free_msi_entry(struct vmm_msi_descriptor *entry)
{
    vmm_free(entry);
}

/**
 * @brief          创建一个 MSI 中断域
 *
 * @param[in]      type   MSI 域类型
 * @param[in]      fwnode 固件设备树节点指针
 * @param[in]      ops    MSI 域操作回调集合
 * @param[in]      parent 父主机中断域指针
 * @param[in]      flags  MSI 域标志位
 * @param[in]      data   用户私有数据指针
 *
 * @return         创建的 MSI 域指针；参数非法、类型越界、内存
 *                 分配失败或同类型域已存在时返回 NULL
 *
 * @note           域会引用 fwnode；若指定了
 *                 VMM_MSI_FLAG_USE_DEF_DOM_OPS 标志，未提供的
 *                 操作回调会用默认实现补齐
 */
vmm_msi_domain_t *vmm_msi_create_domain(
    enum vmm_msi_domain_types type, vmm_device_tree_node_t *fwnode, struct vmm_msi_domain_ops *ops, struct vmm_host_irq_domain *parent,
    uint64_t flags, void *data)
{
    irq_flags_t       f;
    bool              found = FALSE;
    vmm_msi_domain_t *domain;
    vmm_msi_domain_t *d;

    if (type <= VMM_MSI_DOMAIN_UNKNOWN || VMM_MSI_DOMAIN_MAX <= type) {
        return NULL;
    }

    if (!fwnode || !ops || !parent) {
        return NULL;
    }

    domain = vmm_zalloc(sizeof(*domain));

    if (!domain) {
        return NULL;
    }

    INIT_LIST_HEAD(&domain->head);
    domain->type = type;
    vmm_device_tree_ref_node(fwnode);
    domain->fwnode = fwnode;
    domain->ops    = ops;
    domain->parent = parent;
    domain->flags  = flags;
    domain->data   = data;

    vmm_spin_lock_irq_save_lite(&msi_lock, f);

    list_for_each_entry(d, &msi_domain_list, head)
    {
        if (d->fwnode == fwnode && d->type == type) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_spin_unlock_irq_restore_lite(&msi_lock, f);
        vmm_device_tree_dref_node(domain->fwnode);
        vmm_free(domain);
        return NULL;
    }

    list_add_tail(&domain->head, &msi_domain_list);

    vmm_spin_unlock_irq_restore_lite(&msi_lock, f);

    if ((domain->flags & VMM_MSI_FLAG_USE_DEF_DOM_OPS) != 0) {
        vmm_msi_domain_update_dom_ops(domain);
    }

    return domain;
}

/**
 * @brief          销毁一个 MSI 中断域
 *
 * @param[in]      domain 待销毁的 MSI 域指针
 *
 * @note           从全局域链表中移除并释放域占用的资源，同时
 *                 解除对固件节点的引用；域不在链表中时直接返回
 */
void vmm_msi_destroy_domain(vmm_msi_domain_t *domain)
{
    irq_flags_t       f;
    bool              found = FALSE;
    vmm_msi_domain_t *d;

    if (!domain) {
        return;
    }

    vmm_spin_lock_irq_save_lite(&msi_lock, f);

    list_for_each_entry(d, &msi_domain_list, head)
    {
        if (d == domain) {
            found = TRUE;
            break;
        }
    }

    if (!found) {
        vmm_spin_unlock_irq_restore_lite(&msi_lock, f);
        return;
    }

    list_del(&domain->head);

    vmm_spin_unlock_irq_restore_lite(&msi_lock, f);

    vmm_device_tree_dref_node(domain->fwnode);
    vmm_free(domain);
}

/**
 * @brief          查找指定固件节点与类型的 MSI 中断域
 *
 * @param[in]      fwnode 固件设备树节点指针
 * @param[in]      type   要匹配的 MSI 域类型
 *
 * @return         匹配的 MSI 域指针；未找到或参数非法时返回 NULL
 */
vmm_msi_domain_t *vmm_msi_find_domain(vmm_device_tree_node_t *fwnode, enum vmm_msi_domain_types type)
{
    irq_flags_t       f;
    vmm_msi_domain_t *d      = NULL;
    vmm_msi_domain_t *domain = NULL;

    if (!fwnode) {
        return NULL;
    }

    vmm_spin_lock_irq_save_lite(&msi_lock, f);

    list_for_each_entry(d, &msi_domain_list, head)
    {
        if (d->fwnode == fwnode && d->type == type) {
            domain = d;
            break;
        }
    }

    vmm_spin_unlock_irq_restore_lite(&msi_lock, f);

    return domain;
}

/**
 * @brief          向 MSI 域写入指定中断的消息
 *
 * @param[in]      irq 主机中断描述符指针
 *
 * @note           根据中断描述符组合 MSI 消息，再通过域操作集的
 *                 msi_write_msg 回调写入硬件；无关联描述符或域时
 *                 直接返回
 */
void vmm_msi_domain_write_msg(vmm_host_irq_t *irq)
{
    struct vmm_msi_descriptor *desc = vmm_host_irq_get_msi_data(irq);
    struct vmm_msi_domain_ops *ops;
    vmm_msi_domain_t          *domain;
    int                        ret;

    if (!desc || !desc->domain) {
        return;
    }

    domain = desc->domain;
    ops    = domain->ops;

    memset(&desc->msg, 0, sizeof(desc->msg));
    ret = vmm_host_irq_compose_msi_msg(irq->num, &desc->msg);
    BUG_ON(ret < 0);
    ops->msi_write_msg(domain, desc, irq->num, irq->hw_irq_num, &desc->msg);
}

/**
 * @brief          为设备在 MSI 域中分配中断
 *
 * @param[in]      domain MSI 域指针
 * @param[in]      dev    目标设备指针
 * @param[in]      nvec   请求的 MSI 向量数量
 *
 * @return         VMM_OK 表示分配成功；否则返回检查/准备回调的
 *                 错误码，或 VMM_ERR_NOSPC 表示中断号耗尽；
 *                 失败时经 handle_error 回调转换后的错误码
 *
 * @note           分配过程会遍历设备的 MSI 描述符，为每个描述符
 *                 分配主机中断并调用 msi_init 完成硬件配置，
 *                 全部成功后写入 MSI 消息
 */
int vmm_msi_domain_alloc_irqs(vmm_msi_domain_t *domain, vmm_device_t *dev, int nvec)
{
    vmm_msi_alloc_info_t       arg;
    struct vmm_msi_descriptor *desc;
    int                        i;
    int                        ret = VMM_OK;
    int                        hw_irq_num;
    int                        hirq = -1;
    struct vmm_msi_domain_ops *ops  = domain->ops;

    ret                             = ops->msi_check(domain, dev);

    if (ret != 0) {
        return ret;
    }

    ret = ops->msi_prepare(domain, dev, nvec, &arg);

    if (ret != 0) {
        return ret;
    }

    for_each_msi_entry(desc, dev)
    {
        ops->set_desc(&arg, desc);

        hirq = vmm_host_irq_domain_alloc(domain->parent, desc->nvec_used, &arg);

        if (hirq < 0) {
            ret = VMM_ERR_NOSPC;
            goto fail_handle_error;
        }

        hw_irq_num   = vmm_host_irq_domain_to_hw_irq(domain->parent, hirq);
        desc->hirq   = hirq;
        desc->domain = domain;

        for (i = 0; i < desc->nvec_used; i++) {
            vmm_host_irq_set_msi_data(hirq + i, desc);
            ret = ops->msi_init(domain, hirq + i, hw_irq_num + i, &arg);

            if (ret < 0) {
                for (i--; i > 0; i--) {
                    ops->msi_free(domain, hirq + i);
                }

                vmm_host_irq_domain_free(domain->parent, desc->hirq, desc->nvec_used);
                goto fail_handle_error;
            }
        }
    }

    ops->msi_finish(&arg, 0);

    /* 全部成功，写入 MSI 消息 */
    for_each_msi_entry(desc, dev)
    {
        for (i = 0; i < desc->nvec_used; i++) {
            vmm_msi_domain_write_msg(vmm_host_irq_get(desc->hirq + i));
        }
    }

    return VMM_OK;

fail_handle_error:
    ret = ops->handle_error(domain, desc, ret);
    ops->msi_finish(&arg, ret);
    return ret;
}

/**
 * @brief          释放设备在 MSI 域中占用的中断
 *
 * @param[in]      domain MSI 域指针
 * @param[in]      dev    目标设备指针
 *
 * @note           先写入空消息屏蔽硬件，再逐个调用 msi_free
 *                 回调并释放主机中断；未分配过中断的描述符会被跳过
 */
void vmm_msi_domain_free_irqs(vmm_msi_domain_t *domain, vmm_device_t *dev)
{
    uint32_t                   i;
    uint32_t                   hirq;
    uint32_t                   hw_irq_num;
    struct vmm_msi_descriptor *desc;
    struct vmm_msi_domain_ops *ops;

    if (!domain || !dev) {
        return;
    }

    ops = domain->ops;

    for_each_msi_entry(desc, dev)
    {
        /*
         * 可能因早期分配失败，该描述符还没有关联主机中断，
         * 此时无需做任何处理
         */
        if (!desc->hirq) {
            continue;
        }

        hirq       = desc->hirq;
        hw_irq_num = vmm_host_irq_domain_to_hw_irq(domain->parent, hirq);

        memset(&desc->msg, 0, sizeof(desc->msg));

        for (i = 0; i < desc->nvec_used; i++) {
            ops->msi_write_msg(domain, desc, hirq + i, hw_irq_num + i, &desc->msg);
        }

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < desc->nvec_used; i++) {
            ops->msi_free(domain, hirq + i);
        }

        vmm_host_irq_domain_free(domain->parent, desc->hirq, desc->nvec_used);
        desc->hirq = 0;
    }
}
