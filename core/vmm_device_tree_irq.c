/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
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
 * @file vmm_device_tree_irq.c
 * @author Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * @author Anup Patel (anup@brainfault.org)
 * @brief 设备树中断（IRQ）解析与映射实现
 *
 * The source has been largely adapted from the Linux kernel v3.16:
 * drivers/of/irq.c and kernel/irq/irq_domain.c
 *
 * The original code is licensed under the GPL.
 */

#include <libs/mathlib.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_stdio.h>

#define pr_warn(msg...) vmm_printf(msg)
#ifdef DEBUG
#define pr_debug(msg...) vmm_printf(msg)
#else
#define pr_debug(msg...)
#endif

/**
 * @brief          获取设备树节点描述的中断数量
 *
 * @param[in]      node 设备树节点指针
 *
 * @return         中断数量；无法解析时返回 0
 *
 * @note           优先解析 "interrupts-extended" 属性；否则按中断父节点的
 *                 "#interrupt-cells" 与 "interrupts" 属性长度换算
 */
uint32_t vmm_device_tree_irq_count(vmm_device_tree_node_t *node)
{
    int                     rc;
    uint32_t                alen;
    uint32_t                tmp;
    vmm_device_tree_node_t *parent;

    rc = vmm_device_tree_count_phandle_with_args(node, "interrupts-extended", "#interrupt-cells");

    if (rc >= 0) {
        return rc;
    }

    parent = vmm_device_tree_irq_find_parent(node);

    if (!node || !parent) {
        return 0;
    }

    rc = vmm_device_tree_read_u32(parent, "#interrupt-cells", &tmp);
    vmm_device_tree_dref_node(parent);

    if (rc != 0) {
        return 0;
    }

    alen = vmm_device_tree_attrlen(node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME);

    return udiv32(alen, (sizeof(uint32_t) * tmp));
}

/**
 * @brief          查找设备树节点的中断控制器父节点
 *
 * @param[in]      child 子设备树节点指针
 *
 * @return         中断控制器父节点指针；未找到返回 NULL
 *
 * @note           沿 "interrupt-parent" 属性逐级向上查找，直到节点具备
 *                 "#interrupt-cells" 属性；调用者负责对返回的节点调用
 *                 vmm_device_tree_dref_node 释放引用
 */
vmm_device_tree_node_t *vmm_device_tree_irq_find_parent(vmm_device_tree_node_t *child)
{
    vmm_device_tree_node_t *p;
    const uint32_t         *parp;

    if (!child) {
        return NULL;
    }

    vmm_device_tree_ref_node(child);

    do {
        parp = vmm_device_tree_attrval(child, "interrupt-parent");

        if (parp == NULL) {
            p = child->parent;
            vmm_device_tree_ref_node(child->parent);
        } else {
            p = vmm_device_tree_find_node_by_phandle(vmm_be32_to_cpu(*parp));
        }

        vmm_device_tree_dref_node(child);
        child = p;
    } while (p && vmm_device_tree_attrval(p, "#interrupt-cells") == NULL);

    return p;
}

/**
 * @brief          解析设备树节点的第 index 个中断描述
 *
 * @param[in]      device  设备树节点指针
 * @param[in]      index   中断属性数组中的索引位置
 * @param[out]     out_irq 用于返回解析后的中断描述（phandle 与单元参数）
 *
 * @return         VMM_OK 表示成功；其它为错误码
 *
 * @note           优先解析 "interrupts-extended" 属性；否则解析 "interrupts"
 *                 属性，未找到中断父节点时直接按属性取值
 */
int vmm_device_tree_irq_parse_one(vmm_device_tree_node_t *device, int index, struct vmm_device_tree_phandle_args *out_irq)
{
    vmm_device_tree_node_t      *p       = NULL;
    struct vmm_device_tree_attr *attr    = NULL;
    uint32_t                    *intspec = NULL;
    uint32_t                     intsize = 0;
    uint32_t                     intlen  = 0;
    int                          res     = VMM_ERR_INVALID;
    int                          i;

    if (!device || (index < 0) || !out_irq) {
        return VMM_ERR_INVALID;
    }

    pr_debug("%s: dev=%s, index=%d\n", __func__, device->name, index);

    /* 优先尝试新式的 interrupts-extended 属性 */
    res = vmm_device_tree_parse_phandle_with_args(device, "interrupts-extended", "#interrupt-cells", index, out_irq);

    if (res == VMM_OK) {
        return res;
    }

    attr = vmm_device_tree_getattr(device, "interrupts");

    if (NULL == attr) {
        return VMM_ERR_INVALID;
    }

    intlen  = attr->len / sizeof(uint32_t);
    intspec = attr->value;
    pr_debug(" intspec=%d intlen=%d\n", vmm_be32_to_cpu(*intspec), intlen);

    /* 查找中断父节点 */
    p = vmm_device_tree_irq_find_parent(device);

    if (NULL == p) {
        /* 未找到中断父节点时，直接读取 interrupts 属性取值 */
        res = vmm_device_tree_read_u32_atindex(device, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &intsize, index);

        if (res != VMM_OK) {
            return res;
        }

        out_irq->np         = NULL;
        out_irq->args_count = 1;
        out_irq->args[0]    = intsize;
        return VMM_OK;
    }

    /* 获取中断描述符的单元数 */
    res = vmm_device_tree_read_u32(p, "#interrupt-cells", &intsize);

    if (VMM_OK != res) {
        vmm_device_tree_dref_node(p);
        return res;
    }

    pr_debug(" intsize=%d intlen=%d\n", intsize, intlen);

    /* 检查索引是否越界 */
    if ((index + 1) * intsize > intlen) {
        vmm_device_tree_dref_node(p);
        return VMM_ERR_INVALID;
    }

    /* 将中断描述复制到输出结构 */
    intspec += index * intsize;
    out_irq->np         = p;
    out_irq->args_count = intsize;

    for (i = 0; i < intsize && i < VMM_MAX_PHANDLE_ARGS; i++) {
        out_irq->args[i] = vmm_be32_to_cpu(*intspec++);
    }

    return VMM_OK;
}

/**
 * @brief          中断域匹配回调：判断中断域是否绑定指定设备树节点
 *
 * @param[in]      domain 主机中断域指针
 * @param[in]      node   设备树节点指针
 *
 * @return         匹配返回 1，否则返回 0
 */
static int device_tree_irq_domain_match_node(struct vmm_host_irq_domain *domain, void *node)
{
    if (domain->of_node == node) {
        return 1;
    }

    return 0;
}

/**
 * @brief          查找绑定指定设备树节点的中断域
 *
 * @param[in]      node 设备树节点指针
 *
 * @return         匹配的中断域指针；未找到返回 NULL
 */
struct vmm_host_irq_domain *vmm_device_tree_irq_domain_find(vmm_device_tree_node_t *node)
{
    return vmm_host_irq_domain_match(node, &device_tree_irq_domain_match_node);
}

/**
 * @brief          将解析出的设备树中断描述映射为主机中断号
 *
 * @param[in]      irq_data 中断描述（phandle 与单元参数）
 *
 * @return         主机中断号；失败返回 0 或负错误码
 */
static uint32_t vmm_device_tree_irq_create_mapping(struct vmm_device_tree_phandle_args *irq_data)
{
    int                         rc;
    struct vmm_host_irq_domain *domain = NULL;
    vmm_host_irq_t             *irq    = NULL;
    uint64_t                    hw_irq_num;
    uint32_t                    hirq;
    uint32_t                    type = VMM_IRQ_TYPE_NONE;

    if (irq_data->np != NULL) {
        domain = vmm_device_tree_irq_domain_find(irq_data->np);

        if (!domain) {
            /* 未找到中断域，直接失败 */
            return 0;
        }
    } else {
        return irq_data->args[0];
    }

    pr_debug("Domain %s found\n", domain->of_node->name);

    /* 将中断描述翻译为硬件中断号与触发类型 */
    rc = vmm_host_irq_domain_xlate(domain, irq_data->args, irq_data->args_count, &hw_irq_num, &type);

    if (rc < 0) {
        return rc;
    }

    /* 创建中断映射 */
    rc = vmm_host_irq_domain_create_mapping(domain, hw_irq_num);

    if (rc < 0) {
        return rc;
    }

    hirq = rc;

    pr_debug("Extended IRQ %d set as the %ldth irq on %s\n", hirq, hw_irq_num, domain->of_node->name);

    irq = vmm_host_irq_get(hirq);

    if (!irq) {
        return VMM_ERR_FAIL;
    }

    /* 若指定了触发类型且与当前不同，则更新之 */
    if (type != VMM_IRQ_TYPE_NONE && type != irq->state) {
        vmm_host_irq_set_type(hirq, type);
    }

    return hirq;
}

/**
 * @brief          解析设备树节点的中断并映射为主机中断号
 *
 * @param[in]      dev   设备树节点指针
 * @param[in]      index 中断属性数组中的索引位置
 *
 * @return         主机中断号；解析或映射失败返回 0
 */
uint32_t vmm_device_tree_irq_parse_map(vmm_device_tree_node_t *dev, int index)
{
    int                                 hirq = 0;
    struct vmm_device_tree_phandle_args oirq = {.np = NULL, .args_count = 0};

    if (vmm_device_tree_irq_parse_one(dev, index, &oirq) != 0) {
        return 0;
    }

    if (oirq.args_count != 0) {
        hirq = vmm_device_tree_irq_create_mapping(&oirq);
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (oirq.np != NULL) {
        vmm_device_tree_dref_node(oirq.np);
    }

    return (hirq < 0) ? 0 : hirq;
}
