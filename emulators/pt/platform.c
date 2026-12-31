/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file platform.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 平台设备直通（pass-through）模拟器
 *
 * @details 本模拟器用于将平台设备直通给客户机访问：把设备产生的宿主
 *          中断路由并脉冲触发到对应客户机中断；当设备树指定了
 *          iommu-device 时，还为客户机内存区域建立 IOMMU 映射。
 */

#include <vmm_cpumask.h>
#include <vmm_device_driver.h>
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_irq.h>
#include <vmm_iommu.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_platform.h>
#include <vmm_stdio.h>

#define MODULE_DESC      "Platform Pass-through Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      platform_pt_init
#define MODULE_EXIT      platform_pt_exit

/**
 * @brief 平台直通模拟器状态
 *
 * @details 保存单个直通设备的宿主/客户机中断映射表、可选的 IOMMU
 *          域/设备引用以及客户机地址空间事件通知块。
 */
struct platform_pt_state {
    char                 name[64];              /**< 状态名（guest 名 + '/' + 设备节点名，用于中断注册与日志） */
    struct vmm_guest    *guest;                 /**< 所属客户机（Guest）实例 */
    uint32_t             irq_count;             /**< 中断映射条目数 */
    uint32_t            *host_irqs;             /**< 宿主侧中断号数组 */
    uint32_t            *host_irqs_type;        /**< 宿主侧中断类型（触发方式）数组 */
    uint32_t            *host_irqs_cpu;         /**< 宿主侧中断目标 CPU 数组（U32_MAX 表示不指定） */
    uint32_t            *guest_irqs;            /**< 客户机侧中断号数组 */
    vmm_device_t        *dev;                   /**< iommu-device 对应的平台设备（未配置时为 NULL） */
    vmm_iommu_domain_t  *dom;                   /**< 直通使用的 IOMMU 域（未配置时为 NULL） */
    vmm_notifier_block_t nb;                    /**< 客户机地址空间事件通知块 */
};

/**
 * @brief          处理设备产生的宿主到客户机路由中断
 *
 * @details        在状态表中查找该宿主中断对应的客户机中断号；找到后
 *                 调用 emulate_irq2 以 level0=0、level1=1 脉冲中断线：
 *                 先拉低清除旧的中断状态，再拉高强制触发客户机中断。
 *                 模拟失败仅打印错误信息，不影响返回值。
 *
 * @param[in]      irq 宿主侧中断号
 * @param[in]      dev 路由中断注册时传入的上下文，实际为
 *                     platform_pt_state 指针
 *
 * @return         固定返回 VMM_IRQ_HANDLED（中断总是被认领）
 */
static vmm_irq_return_t platform_pt_routed_irq(int irq, void *dev)
{
    int                       rc;
    bool                      found = FALSE;
    uint32_t                  i, host_irq = irq, guest_irq = 0;
    struct platform_pt_state *s = dev;

    /* Find guest irq */
    for (i = 0; i < s->irq_count; i++) {
        if (s->host_irqs[i] == host_irq) {
            guest_irq = s->guest_irqs[i];
            found     = TRUE;
            break;
        }
    }

    if (!found) {
        goto done;
    }

    /* First lower the interrupt level to clear previous
     * interrupt state. Next elevate the interrupt level
     * to force interrupt triggering.
     */
    rc = vmm_device_emulate_emulate_irq2(s->guest, guest_irq, 0, 1);

    if (rc) {
        vmm_printf(
            "%s: Emulate Guest=%s irq=%d "
            "level0=0 level1=1 failed (error %d)\n",
            __func__, s->guest->name, guest_irq, rc);
    }

done:
    return VMM_IRQ_HANDLED;
}

/**
 * @brief          按使能状态屏蔽或解除屏蔽对应的宿主中断
 *
 * @details        由客户机中断号在映射表中反查宿主中断号；未找到时
 *                 直接返回，找到后按 enabled 调用
 *                 vmm_host_irq_unmask()/vmm_host_irq_mask()。
 *
 * @param[in]      s         平台直通模拟器状态
 * @param[in]      guest_irq 客户机侧中断号
 * @param[in]      cpu       目标 CPU 编号（当前实现未使用）
 * @param[in]      enabled   TRUE 表示解除屏蔽，FALSE 表示屏蔽
 */
static void platform_pt_notify(struct platform_pt_state *s, uint32_t guest_irq, int cpu, bool enabled)
{
    bool     found = FALSE;
    uint32_t i, host_irq = 0;

    /* Find host irq */
    for (i = 0; i < s->irq_count; i++) {
        if (s->guest_irqs[i] == guest_irq) {
            host_irq = s->host_irqs[i];
            found    = TRUE;
            break;
        }
    }

    if (!found) {
        return;
    }

    if (enabled) {
        vmm_host_irq_unmask(host_irq);
    } else {
        vmm_host_irq_mask(host_irq);
    }
}

/**
 * @brief          irqchip 使能通知回调：解除宿主中断屏蔽
 *
 * @details        guest_irqchip 框架在客户机取消屏蔽中断时回调本函数，
 *                 转而调用 platform_pt_notify() 并置 enabled 为 TRUE。
 *
 * @param[in]      irq    客户机侧中断号
 * @param[in]      cpu    目标 CPU 编号（当前实现未使用）
 * @param[in]      opaque 注册 irqchip 时传入的平台直通状态指针
 */
static void platform_pt_notify_enabled(uint32_t irq, int cpu, void *opaque)
{
    platform_pt_notify(opaque, irq, cpu, TRUE);
}

/**
 * @brief          irqchip 屏蔽通知回调：屏蔽对应的宿主中断
 *
 * @details        guest_irqchip 框架在客户机屏蔽中断时回调本函数，
 *                 转而调用 platform_pt_notify() 并置 enabled 为 FALSE。
 *
 * @param[in]      irq    客户机侧中断号
 * @param[in]      cpu    目标 CPU 编号（当前实现未使用）
 * @param[in]      opaque 注册 irqchip 时传入的平台直通状态指针
 */
static void platform_pt_notify_disabled(uint32_t irq, int cpu, void *opaque)
{
    platform_pt_notify(opaque, irq, cpu, FALSE);
}

/** @brief 直通设备的 irqchip 描述：使能/屏蔽通知回调转操作宿主中断 */
static struct vmm_device_emulation_irqchip platform_pt_irqchip = {
    .name            = "PLATFORM_PT",
    .notify_enabled  = platform_pt_notify_enabled,
    .notify_disabled = platform_pt_notify_disabled,
};

/**
 * @brief          IOMMU 故障（dma 缺页）回调
 *
 * @details        直通场景下出现 IOMMU 故障意味着客户机 DMA 访问了未
 *                 映射地址，无法恢复：记录错误日志后直接挂起（halt）
 *                 所属客户机。
 *
 * @param[in]      dom     发生故障的 IOMMU 域（当前实现未使用）
 * @param[in]      dev     触发故障的设备（当前实现未使用）
 * @param[in]      iova    发生故障的 I/O 虚拟地址
 * @param[in]      flags   IOMMU 故障/权限标志（读写方向等）
 * @param[in]      private 注册故障处理时传入的平台直通状态指针
 *
 * @return         固定返回 0 表示故障已处理
 */
static int platform_pt_fault(vmm_iommu_domain_t *dom, vmm_device_t *dev, physical_addr_t iova, int flags, void *private)
{
    struct platform_pt_state *s = private;

    vmm_lerror("platform_pt", "iommu fault flags=0x%x iova=0x%" PRIPADDR "\n", flags, iova);

    vmm_manager_guest_halt(s->guest);

    return 0;
}

/**
 * @brief          单条客户机映射的 IOMMU 建表回调
 *
 * @details        为给定的客户机物理地址到宿主物理地址的映射，在 IOMMU
 *                 域中建立可读可写（VMM_IOMMU_READ | VMM_IOMMU_WRITE）
 *                 的页表项。映射结果未被检查。
 *
 * @param[in]      guest      客户机实例（当前实现未使用）
 * @param[in]      reg        映射所属的客户机内存区域（当前实现未使用）
 * @param[in]      guest_phys 客户机物理地址
 * @param[in]      host_phys  对应的宿主物理地址
 * @param[in]      size       映射区间大小（字节）
 * @param[in]      private    平台直通状态指针（提供 IOMMU 域）
 */
static void platform_pt_mapping_iter(
    struct vmm_guest *guest, struct vmm_region *reg, physical_addr_t guest_phys, physical_addr_t host_phys, physical_size_t size, void *private)
{
    struct platform_pt_state *s = private;

    /* Create IOMMU mapping for given guest region mapping */
    vmm_iommu_map(s->dom, guest_phys, host_phys, size, VMM_IOMMU_READ | VMM_IOMMU_WRITE);
}

/**
 * @brief          单个客户机区域的 IOMMU 映射迭代回调
 *
 * @details        遍历该客户机区域内的每一条地址映射，并对每条映射
 *                 调用 platform_pt_mapping_iter() 建立 IOMMU 页表项。
 *
 * @param[in]      guest   客户机实例（传入映射迭代接口）
 * @param[in]      reg     待遍历映射的客户机内存区域
 * @param[in]      private 平台直通状态指针，作为回调上下文传入
 */
static void platform_pt_region_iter(struct vmm_guest *guest, struct vmm_region *reg, void *private)
{
    struct platform_pt_state *s = private;

    /* Iterate over each mapping of guest region */
    vmm_guest_iterate_mapping(guest, reg, platform_pt_mapping_iter, s);
}

/**
 * @brief          客户机地址空间事件通知处理
 *
 * @details        仅处理本模块所属客户机的地址空间初始化事件
 *                 （VMM_GUEST_ADDRESS_SPACE_EVENT_INIT）：先建立全部
 *                 宿主中断到客户机中断的映射，再在存在 IOMMU 域时遍历
 *                 客户机的真实 RAM 区域建立 IOMMU 映射。其余事件或非
 *                 本客户机的事件一律忽略。
 *
 * @param[in]      nb   通知块指针（为 platform_pt_state.nb 的成员）
 * @param[in]      evt  事件类型
 * @param[in]      data 事件数据，实际为 vmm_guest_address_space_event 指针
 *
 * @return         处理成功返回 NOTIFY_OK；忽略该事件返回 NOTIFY_DONE
 */
static int platform_pt_guest_address_space_notification(vmm_notifier_block_t *nb, uint64_t evt, void *data)
{
    uint32_t                              i;
    struct vmm_guest_address_space_event *edata = data;
    struct platform_pt_state             *s     = container_of(nb, struct platform_pt_state, nb);

    /* We are only interested in guest addr_space init events so,
     * ignore other events.
     */
    if (evt != VMM_GUEST_ADDRESS_SPACE_EVENT_INIT) {
        return NOTIFY_DONE;
    }

    /* We are only interested in events for our guest */
    if (s->guest != edata->guest) {
        return NOTIFY_DONE;
    }

    /* Map host IRQs to Guest IRQs */
    for (i = 0; i < s->irq_count; i++) {
        vmm_device_emulate_map_host2guest_irq(s->guest, s->guest_irqs[i], s->host_irqs[i]);
    }

    /* Iterate over each real ram regions of guest */
    if (s->dom) {
        vmm_guest_iterate_region(s->guest, VMM_REGION_REAL | VMM_REGION_MEMORY | VMM_REGION_IS_RAM, platform_pt_region_iter, s);
    }

    return NOTIFY_OK;
}

/**
 * @brief          复位直通设备
 *
 * @details        屏蔽该设备映射的全部宿主中断，防止复位后残留的
 *                 中断状态影响客户机。
 *
 * @param[in,out]  edev 模拟器设备实例（private 字段为平台直通状态）
 *
 * @return         固定返回 VMM_OK
 */
static int platform_pt_reset(vmm_emulate_device_t *edev)
{
    uint32_t                  i;
    struct platform_pt_state *s = edev->private;

    /* Mask all host IRQs */
    for (i = 0; i < s->irq_count; i++) {
        vmm_host_irq_mask(s->host_irqs[i]);
    }

    return VMM_OK;
}

/**
 * @brief          探测并初始化平台直通设备
 *
 * @details        分配状态并从设备树节点解析：
 *                 - "host-interrupts" 属性：每项 3 个 u32，依次为宿主
 *                   中断号、中断类型、目标 CPU（U32_MAX 表示不指定）；
 *                 - "interrupts" 属性：客户机中断号；
 *                 - "iommu-device" 属性（可选）：平台总线上的 IOMMU
 *                   设备名。
 *                 对每个中断：设置类型与亲和性、标记为路由中断并注册
 *                 platform_pt_routed_irq 处理、默认屏蔽，并向 guest
 *                 注册 irqchip 回调。若指定了 iommu-device：查找该设备
 *                 及其 IOMMU 组，获取或分配非托管（UNMANAGED）域、
 *                 设置故障回调并挂载域。最后注册客户机地址空间通知
 *                 客户端。任一步失败按逆序回滚已注册的资源后返回错误。
 *
 * @param[in]      guest 客户机实例
 * @param[in,out]  edev  模拟器设备实例；成功时 private 字段被设置为
 *                       新分配的平台直通状态
 * @param[in]      eid   匹配到的设备树节点标识（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；失败返回 VMM_ERR_NOMEM、
 *                 VMM_ERR_OVERFLOW、VMM_ERR_INVALID 等错误码
 */
static int platform_pt_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                       rc = VMM_OK;
    uint32_t                  i, irq_reg_count = 0;
    const char               *iommu_device = NULL;
    struct platform_pt_state *s;

    s = vmm_zalloc(sizeof(struct platform_pt_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto platform_pt_probe_fail;
    }

    strlcpy(s->name, guest->name, sizeof(s->name));
    strlcat(s->name, "/", sizeof(s->name));

    if (strlcat(s->name, edev->node->name, sizeof(s->name)) >= sizeof(s->name)) {
        rc = VMM_ERR_OVERFLOW;
        goto platform_pt_probe_freestate_fail;
    }

    s->guest          = guest;
    s->irq_count      = vmm_device_tree_attrlen(edev->node, "host-interrupts");
    s->irq_count      = s->irq_count / (sizeof(uint32_t) * 3);
    s->guest_irqs     = NULL;
    s->host_irqs      = NULL;
    s->host_irqs_type = NULL;

    if (s->irq_count) {
        s->host_irqs = vmm_zalloc(sizeof(uint32_t) * s->irq_count);

        if (!s->host_irqs) {
            rc = VMM_ERR_NOMEM;
            goto platform_pt_probe_freestate_fail;
        }

        s->host_irqs_type = vmm_zalloc(sizeof(uint32_t) * s->irq_count);

        if (!s->host_irqs_type) {
            rc = VMM_ERR_NOMEM;
            goto platform_pt_probe_freehirqs_fail;
        }

        s->host_irqs_cpu = vmm_zalloc(sizeof(uint32_t) * s->irq_count);

        if (!s->host_irqs_cpu) {
            rc = VMM_ERR_NOMEM;
            goto platform_pt_probe_freehirqst_fail;
        }

        s->guest_irqs = vmm_zalloc(sizeof(uint32_t) * s->irq_count);

        if (!s->guest_irqs) {
            rc = VMM_ERR_NOMEM;
            goto platform_pt_probe_freehirqsc_fail;
        }
    }

    for (i = 0; i < s->irq_count; i++) {
        rc = vmm_device_tree_read_u32_atindex(edev->node, "host-interrupts", &s->host_irqs[i], i * 3);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_device_tree_read_u32_atindex(edev->node, "host-interrupts", &s->host_irqs_type[i], i * 3 + 1);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_device_tree_read_u32_atindex(edev->node, "host-interrupts", &s->host_irqs_cpu[i], i * 3 + 2);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_device_tree_read_u32_atindex(edev->node, VMM_DEVICE_TREE_INTERRUPTS_ATTR_NAME, &s->guest_irqs[i], i);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_host_irq_set_type(s->host_irqs[i], s->host_irqs_type[i]);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        if ((s->host_irqs_cpu[i] != U32_MAX) && (s->host_irqs_cpu[i] < vmm_num_online_cpus())) {
            rc = vmm_host_irq_set_affinity(s->host_irqs[i], vmm_cpumask_of(s->host_irqs_cpu[i]), TRUE);

            if (rc) {
                goto platform_pt_probe_cleanupirqs_fail;
            }
        } else if ((s->host_irqs_cpu[i] != U32_MAX) && (s->host_irqs_cpu[i] >= vmm_num_online_cpus())) {
            vmm_printf("%s: %s invalid cpu=%d\n", __func__, s->name, s->host_irqs_cpu[i]);
            rc = VMM_ERR_INVALID;
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_host_irq_mark_routed(s->host_irqs[i]);

        if (rc) {
            goto platform_pt_probe_cleanupirqs_fail;
        }

        rc = vmm_host_irq_register(s->host_irqs[i], s->name, platform_pt_routed_irq, s);

        if (rc) {
            vmm_host_irq_unmark_routed(s->host_irqs[i]);
            goto platform_pt_probe_cleanupirqs_fail;
        }

        vmm_host_irq_mask(s->host_irqs[i]);

        rc = vmm_device_emulate_register_irqchip(s->guest, s->guest_irqs[i], &platform_pt_irqchip, s);

        if (rc) {
            vmm_host_irq_unregister(s->host_irqs[i], s);
            vmm_host_irq_unmark_routed(s->host_irqs[i]);
            goto platform_pt_probe_cleanupirqs_fail;
        }

        irq_reg_count++;
    }

    iommu_device = NULL;
    vmm_device_tree_read_string(edev->node, "iommu-device", &iommu_device);

    if (iommu_device) {
        s->dev = vmm_device_driver_bus_find_device_by_name(&platform_bus, NULL, iommu_device);

        if (!s->dev) {
            rc = VMM_ERR_INVALID;
            goto platform_pt_probe_cleanupirqs_fail;
        }

        if (!s->dev->iommu_group) {
            rc = VMM_ERR_INVALID;
            goto platform_pt_probe_cleanupirqs_fail;
        }

        vmm_device_driver_ref_device(s->dev);

        s->dom = vmm_iommu_group_get_domain(s->dev->iommu_group);

        if (!s->dom) {
            s->dom = vmm_iommu_domain_alloc(s->name, &platform_bus, vmm_iommu_group_controller(s->dev->iommu_group), VMM_IOMMU_DOMAIN_UNMANAGED);
        }

        if (!s->dom) {
            rc = VMM_ERR_FAIL;
            goto platform_pt_probe_dref_dev_fail;
        }

        vmm_iommu_set_fault_handler(s->dom, platform_pt_fault, s);

        rc = vmm_iommu_group_attach_domain(s->dev->iommu_group, s->dom);

        if (rc) {
            goto platform_pt_probe_free_dom_fail;
        }
    }

    s->nb.notifier_call = &platform_pt_guest_address_space_notification;
    s->nb.priority      = 0;
    rc                  = vmm_guest_address_space_register_client(&s->nb);

    if (rc) {
        goto platform_pt_probe_detach_dom_fail;
    }

    edev->private = s;

    return VMM_OK;

platform_pt_probe_detach_dom_fail:

    if (s->dom) {
        vmm_iommu_group_detach_domain(s->dev->iommu_group);
    }

platform_pt_probe_free_dom_fail:

    if (s->dom) {
        vmm_iommu_domain_dref(s->dom);
    }

platform_pt_probe_dref_dev_fail:

    if (s->dev) {
        vmm_device_driver_dref_device(s->dev);
    }

platform_pt_probe_cleanupirqs_fail:

    for (i = 0; i < irq_reg_count; i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, s->guest_irqs[i], &platform_pt_irqchip, s);
        vmm_host_irq_unregister(s->host_irqs[i], s);
        vmm_host_irq_unmark_routed(s->host_irqs[i]);
    }

    if (s->guest_irqs) {
        vmm_free(s->guest_irqs);
    }

platform_pt_probe_freehirqsc_fail:

    if (s->host_irqs_cpu) {
        vmm_free(s->host_irqs_cpu);
    }

platform_pt_probe_freehirqst_fail:

    if (s->host_irqs_type) {
        vmm_free(s->host_irqs_type);
    }

platform_pt_probe_freehirqs_fail:

    if (s->host_irqs) {
        vmm_free(s->host_irqs);
    }

platform_pt_probe_freestate_fail:
    vmm_free(s);
platform_pt_probe_fail:
    return rc;
}

/**
 * @brief          移除平台直通设备并释放资源
 *
 * @details        注销客户机地址空间通知、卸载并释放 IOMMU 域、放弃
 *                 设备引用、注销全部 irqchip/路由中断注册，释放中断
 *                 数组与状态结构，并将 edev->private 置空。
 *
 * @param[in,out]  edev 模拟器设备实例
 *
 * @return         成功返回 VMM_OK；private 状态为空（未探测或已移除）
 *                 返回 VMM_ERR_FAIL
 */
static int platform_pt_remove(vmm_emulate_device_t *edev)
{
    uint32_t                  i;
    struct platform_pt_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_guest_address_space_unregister_client(&s->nb);

    if (s->dom) {
        vmm_iommu_group_detach_domain(s->dev->iommu_group);
    }

    if (s->dom) {
        vmm_iommu_domain_dref(s->dom);
    }

    if (s->dev) {
        vmm_device_driver_dref_device(s->dev);
    }

    for (i = 0; i < s->irq_count; i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, s->guest_irqs[i], &platform_pt_irqchip, s);
        vmm_host_irq_unregister(s->host_irqs[i], s);
        vmm_host_irq_unmark_routed(s->host_irqs[i]);
    }

    if (s->guest_irqs) {
        vmm_free(s->guest_irqs);
    }

    if (s->host_irqs_cpu) {
        vmm_free(s->host_irqs_cpu);
    }

    if (s->host_irqs_type) {
        vmm_free(s->host_irqs_type);
    }

    if (s->host_irqs) {
        vmm_free(s->host_irqs);
    }

    vmm_free(s);

    edev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid platform_pt_emuid_table[] = {
    {
     .type       = "pt",
     .compatible = "platform",
     },
    {/* end of list */                 },
};

static vmm_emulator_t platform_pt_emulator = {
    .name        = "platform",
    .match_table = platform_pt_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_NATIVE_ENDIAN,
    .probe       = platform_pt_probe,
    .reset       = platform_pt_reset,
    .remove      = platform_pt_remove,
};

/**
 * @brief          模块初始化：注册平台直通模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator() 的结果，
 *                 成功为 VMM_OK
 */
static int __init platform_pt_init(void)
{
    return vmm_device_emulate_register_emulator(&platform_pt_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit platform_pt_exit(void)
{
    vmm_device_emulate_unregister_emulator(&platform_pt_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
