/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_device_driver.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 设备驱动模型框架接口
 *
 * @details 定义设备类（vmm_class）、总线（vmm_bus）、设备类型
 *          （vmm_device_type）、设备（vmm_device）和驱动（vmm_driver）
 *          的描述结构，并提供注册、注销、遍历、查找、匹配、探测、
 *          绑定以及引用计数管理接口。
 */

#ifndef __VMM_DEVDRV_H_
#define __VMM_DEVDRV_H_

#include <libs/list.h>
#include <libs/xref.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_limits.h>
#include <vmm_mutex.h>
#include <vmm_notifier.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/** @brief 构造低 n 位全 1 的 DMA 地址掩码；n 为 64 时返回全 1 */
#define VMM_DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))

struct vmm_device;
struct vmm_driver;
struct vmm_iommu_ops;
struct vmm_iommu_group;
struct vmm_msi_domain;

typedef struct vmm_iommu_group vmm_iommu_group_t;
typedef struct vmm_device      vmm_device_t;
typedef struct vmm_driver      vmm_driver_t;
typedef struct vmm_iommu_ops   vmm_iommu_ops_t;
typedef struct vmm_msi_domain  vmm_msi_domain_t;

/**
 * @brief 设备类描述
 *
 * 设备类管理没有总线归属的一类设备，维护类内设备链表，并可在设备
 * 自身和类型均未提供释放回调时提供默认释放回调。
 */
typedef struct vmm_class {
    /* 私有字段（供设备驱动框架使用） */
    double_list_t head;        /**< 挂入全局设备类链表的节点 */
    vmm_mutex_t   lock;        /**< 保护 device_list 的互斥锁 */
    double_list_t device_list; /**< 属于该类的设备链表（通过 class_head 链接） */
    /* 公有字段 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 设备类名称，注册时用于查重和查找 */
    /**
     * @brief 设备释放回调
     *
     * 当设备自身和 device->type 均未提供 release 回调时，由框架在设备
     * 引用计数归零时调用；参数为待释放的设备。
     */
    void (*release)(vmm_device_t *);
} vmm_class_t;

/**
 * @brief 总线描述
 *
 * 总线是设备与驱动的匹配场所，维护设备链表、驱动链表和事件通知链，
 * 并在设备或驱动注册时触发匹配与探测。
 */
typedef struct vmm_bus {
    /* 私有字段（供设备驱动框架使用） */
    double_list_t                 head;            /**< 挂入全局总线链表的节点 */
    vmm_mutex_t                   lock;            /**< 保护设备链表、驱动链表和探测流程的互斥锁 */
    double_list_t                 device_list;     /**< 注册到该总线的设备链表（通过 bus_head 链接） */
    double_list_t                 driver_list;     /**< 注册到该总线的驱动链表（通过 head 链接） */
    vmm_blocking_notifier_chain_t event_listeners; /**< 总线事件（VMM_BUS_NOTIFY_*）阻塞通知链 */
    /* 公有字段 */
    char                          name[VMM_FIELD_NAME_SIZE]; /**< 总线名称，注册时用于查重和查找 */
    vmm_iommu_ops_t              *iommu_ops;                 /**< 总线 IOMMU 操作集，NULL 表示该总线无 IOMMU */
    /**
     * @brief 设备与驱动的匹配回调
     *
     * 在持有 bus->lock 时调用；返回非 0 表示匹配，返回 0 表示不匹配。
     * 为 NULL 时框架认为该总线上的所有设备与驱动均匹配。
     */
    int (*match)(vmm_device_t *dev, vmm_driver_t *drv);
    /**
     * @brief 总线级设备探测回调
     *
     * 匹配成功后、持有 bus->lock 时调用，优先于 drv->probe。返回 0 表示
     * 探测成功；返回 VMM_ERR_PROBE_DEFER 表示稍后重试；其它非 0 值表示
     * 失败，框架会解除绑定并释放设备已申请的资源。
     */
    int (*probe)(vmm_device_t *);
    /**
     * @brief 总线级设备移除回调
     *
     * 解绑设备时、持有 bus->lock 时调用，优先于 drv->remove。返回 0 表示
     * 成功并发送 UNBOUND 通知；非 0 值仅记录错误，框架仍会释放设备资源
     * 并清除驱动绑定。
     */
    int (*remove)(vmm_device_t *);
    /**
     * @brief 总线级设备关机回调
     *
     * 注销总线时、持有 bus->lock 时对总线上的每个设备调用（若该回调
     * 非 NULL），用于关闭设备；不返回状态。
     */
    void (*shutdown)(vmm_device_t *);
} vmm_bus_t;

/**
 * @brief 设备类型描述
 *
 * 用于标识设备的具体类型，并提供该类型设备的默认释放回调；各子系统
 * 定义自己的 vmm_device_type 实例。
 */
typedef struct vmm_device_type {
    const char *name; /**< 类型名称 */
    /**
     * @brief 类型级设备释放回调
     *
     * 设备自身未提供 release 时由框架调用；仅当设备、类型和类均未提供
     * release 回调时，框架才触发 WARN_ON。
     */
    void (*release)(vmm_device_t *);
} vmm_device_type_t;

/**
 * @brief 设备描述
 *
 * 包含设备名、总线/设备类归属、父设备、驱动绑定、IOMMU 组、MSI 域
 * 以及资源管理等核心属性。
 */
struct vmm_device {
    /* 私有字段（供设备驱动框架使用） */
    double_list_t           bus_head;             /**< 挂入所属总线 device_list 的节点 */
    double_list_t           class_head;           /**< 挂入所属设备类 device_list 的节点 */
    struct xref             ref_count;            /**< 设备引用计数 */
    bool                    is_registered;        /**< 是否已注册到总线或设备类 */
    double_list_t           child_head;           /**< 挂入父设备 child_list 的节点 */
    vmm_mutex_t             child_list_lock;      /**< 保护 child_list 的互斥锁 */
    double_list_t           child_list;           /**< 子设备链表（通过 child_head 链接） */
    vmm_spinlock_t          device_resource_lock; /**< 保护设备资源链表的自旋锁 */
    double_list_t           device_resource_head; /**< 设备资源链表头 */
    double_list_t           deferred_head;        /**< 挂入延迟探测链表的节点 */
    double_list_t           msi_list;             /**< 设备 MSI 描述链表 */
    vmm_msi_domain_t       *msi_domain;           /**< 关联的 MSI 中断域，可为 NULL */
    /* 公有字段 */
    char                    name[VMM_FIELD_NAME_SIZE]; /**< 设备名称 */
    bool                    autoprobe_disabled;        /**< 为 TRUE 时注册到总线后不会自动匹配和探测驱动 */
    vmm_bus_t              *bus;                       /**< 所属总线；与 class 二选一 */
    vmm_device_type_t      *type;                      /**< 设备类型描述，可为 NULL */
    vmm_device_tree_node_t *of_node;                   /**< 对应的设备树节点，可为 NULL */
    vmm_device_t           *parent;                    /**< 父设备，可为 NULL */
    vmm_class_t *class;                                /**< 所属设备类；与 bus 二选一 */
    vmm_driver_t      *driver;                         /**< 当前绑定的驱动，未绑定为 NULL */
    vmm_iommu_group_t *iommu_group;                    /**< 设备所属 IOMMU 组，可为 NULL */
    void              *iommu_private;                  /**< IOMMU 驱动私有的架构数据 */
    uint64_t          *dma_mask;                       /**< 指向 DMA 地址掩码的指针，可为 NULL */
    void              *pins;                           /**< pinctrl 子系统使用的引脚信息（struct dev_pin_info） */
    /**
     * @brief 设备释放回调
     *
     * 引用计数归零时优先调用；为 NULL 时依次尝试 type->release 和
     * class->release。参数为待释放的设备。
     */
    void (*release)(vmm_device_t *);
    void *private; /**< 驱动私有数据，可通过 vmm_device_driver_get_data() 获取 */
};

/**
 * @brief 设备驱动描述
 *
 * 驱动注册到总线后，总线会将其与未绑定设备进行匹配和探测；驱动可通过
 * match_table 描述支持的设备树节点。
 */
struct vmm_driver {
    /* 私有字段（供设备驱动框架使用） */
    double_list_t                   head; /**< 挂入总线 driver_list 的节点 */
    /* 公有字段 */
    char                            name[VMM_FIELD_NAME_SIZE]; /**< 驱动名称，注册时用于查重和查找 */
    vmm_bus_t                      *bus;                       /**< 所属总线；注册时为 NULL 则使用 platform_bus */
    const vmm_device_tree_nodeid_t *match_table;               /**< 以空项结尾的设备树节点匹配表，供平台等总线匹配设备 */
    /**
     * @brief 驱动探测回调
     *
     * 设备与驱动匹配成功后、持有 bus->lock 时调用（总线未提供 probe 时）。
     * 返回 0 表示成功；返回 VMM_ERR_PROBE_DEFER 表示稍后重试；其它非 0
     * 值表示失败，框架会解除绑定并释放设备已申请的资源。
     */
    int (*probe)(vmm_device_t *);
    /**
     * @brief 电源管理挂起回调
     *
     * 参数为设备和挂起状态；返回 VMM_OK 表示成功，否则返回错误码。
     * 设备驱动核心当前未调用此回调。
     */
    int (*suspend)(vmm_device_t *, uint32_t);
    /**
     * @brief 电源管理恢复回调
     *
     * 参数为设备；返回 VMM_OK 表示成功，否则返回错误码。设备驱动核心
     * 当前未调用此回调。
     */
    int (*resume)(vmm_device_t *);
    /**
     * @brief 驱动移除回调
     *
     * 设备解绑时、持有 bus->lock 时调用（总线未提供 remove 时）。返回 0
     * 表示成功；非 0 值仅记录错误，框架仍会清除绑定并释放设备资源。
     */
    int (*remove)(vmm_device_t *);
};

/**
 * @brief 获取设备的驱动私有数据
 *
 * @param dev 设备指针，可为 NULL
 * @return dev 非 NULL 时返回 dev->private，否则返回 NULL
 */
static inline void *vmm_device_driver_get_data(const vmm_device_t *dev)
{
    return (dev) ? dev->private : NULL;
}

/**
 * @brief 设置设备的驱动私有数据
 *
 * @param dev 设备指针，为 NULL 时不做任何操作
 * @param data 驱动私有数据指针
 */
static inline void vmm_device_driver_set_data(vmm_device_t *dev, void *data)
{
    if (dev) {
        dev->private = data;
    }
}

/**
 * @brief 获取设备关联的 MSI 中断域
 *
 * @param dev 设备指针，可为 NULL
 * @return dev 非 NULL 时返回 dev->msi_domain，否则返回 NULL
 */
static inline vmm_msi_domain_t *vmm_device_driver_get_msi_domain(vmm_device_t *dev)
{
    return (dev) ? dev->msi_domain : NULL;
}

/**
 * @brief 设置设备关联的 MSI 中断域
 *
 * @param dev 设备指针，为 NULL 时不做任何操作
 * @param domain MSI 中断域指针，可为 NULL
 */
static inline void vmm_device_driver_set_msi_domain(vmm_device_t *dev, vmm_msi_domain_t *domain)
{
    if (dev) {
        dev->msi_domain = domain;
    }
}

/**
 * @brief 获取设备的 DMA 地址掩码
 *
 * @param dev 设备指针，可为 NULL
 * @return dev->dma_mask 存在且非 0 时返回其值，否则返回 32 位掩码
 *         VMM_DMA_BIT_MASK(32)
 */
static inline uint64_t vmm_dma_get_mask(vmm_device_t *dev)
{
    if (dev && dev->dma_mask && *dev->dma_mask) {
        return *dev->dma_mask;
    }

    return VMM_DMA_BIT_MASK(32);
}

/**
 * @brief 设置设备的 DMA 地址掩码
 *
 * @param dev 设备指针，必须非 NULL 且 dma_mask 字段非 NULL
 * @param mask 要写入的 DMA 地址掩码
 * @return 成功返回 VMM_OK；dev->dma_mask 为 NULL 时返回 VMM_ERR_IO
 */
static inline int vmm_dma_set_mask(vmm_device_t *dev, uint64_t mask)
{
    if (!dev->dma_mask) {
        return VMM_ERR_IO;
    }

    *dev->dma_mask = mask;
    return VMM_OK;
}

/**
 * @brief 注册设备类
 *
 * 将设备类初始化后加入全局设备类链表；类名称不能与已注册类重复。
 *
 * @param cls 待注册的设备类
 * @return 成功返回 VMM_OK；cls 为 NULL 返回 VMM_ERR_FAIL；名称重复返回
 *         VMM_ERR_INVALID
 */
int vmm_device_driver_register_class(vmm_class_t *cls);

/**
 * @brief 注销设备类
 *
 * 从全局设备类链表移除设备类；注销前逐个解除类内设备的注册并递减
 * 框架持有的设备引用，引用计数归零时触发释放回调。
 *
 * @param cls 待注销的设备类
 * @return 成功返回 VMM_OK；cls 为 NULL 或类链表为空返回 VMM_ERR_FAIL；
 *         未找到该类返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_driver_unregister_class(vmm_class_t *cls);

/**
 * @brief 按名称查找已注册的设备类
 *
 * @param cname 设备类名称，可为 NULL
 * @return 找到时返回设备类指针，否则返回 NULL
 */
vmm_class_t *vmm_device_driver_find_class(const char *cname);

/* 遍历每个已注册的设备类 */
/**
 * @brief 遍历所有已注册的设备类
 *
 * 对每个设备类调用回调，直到回调返回非 0。
 *
 * @param start 必须为 NULL；当前实现不支持从中间节点开始遍历
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为设备类和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         fn 为 NULL 或 start 非 NULL 时返回 VMM_ERR_INVALID
 */
int vmm_device_driver_class_iterate(vmm_class_t *start, void *data, int (*fn)(vmm_class_t *cls, void *data));

/**
 * @brief 获取已注册设备类的数量
 *
 * @return 设备类数量
 */
uint32_t vmm_device_driver_class_count(void);

/**
 * @brief 在设备类中查找匹配的设备
 *
 * 在持有类锁时对设备链表逐个调用 match，返回首个匹配设备。
 *
 * @param cls 设备类
 * @param data 传给 match 的用户数据
 * @param match 匹配回调，参数为设备和 data；返回非 0 表示匹配
 * @return 找到时返回设备指针，否则返回 NULL；cls 或 match 为 NULL 时也
 *         返回 NULL
 */
vmm_device_t *vmm_device_driver_class_find_device(vmm_class_t *cls, void *data, int (*match)(vmm_device_t *, void *));

/**
 * @brief 在设备类中按名称查找设备
 *
 * @param cls 设备类
 * @param dname 设备名称
 * @return 找到时返回设备指针，否则返回 NULL；cls 或 dname 为 NULL 时也
 *         返回 NULL
 */
vmm_device_t *vmm_device_driver_class_find_device_by_name(vmm_class_t *cls, const char *dname);

/**
 * @brief 遍历设备类中的设备
 *
 * 从 start 指定的设备开始（含 start）依次调用回调，直到回调返回非 0。
 *
 * @param cls 设备类
 * @param start 起始设备，必须属于 cls；为 NULL 时从头开始
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为设备和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         参数无效时返回 VMM_ERR_INVALID
 */
int vmm_device_driver_class_device_iterate(vmm_class_t *cls, vmm_device_t *start, void *data, int (*fn)(vmm_device_t *dev, void *data));

/* 统计设备类中的设备数量 */
/**
 * @brief 获取设备类中的设备数量
 *
 * @param cls 设备类，可为 NULL
 * @return 设备数量；cls 为 NULL 时返回 0
 */
uint32_t vmm_device_driver_class_device_count(vmm_class_t *cls);

/**
 * @brief 注册总线
 *
 * 初始化总线内部链表、锁和事件通知链，并将其加入全局总线链表；总线
 * 名称不能与已注册总线重复。
 *
 * @param bus 待注册的总线
 * @return 成功返回 VMM_OK；bus 为 NULL 返回 VMM_ERR_FAIL；名称重复返回
 *         VMM_ERR_INVALID
 */
int vmm_device_driver_register_bus(vmm_bus_t *bus);

/**
 * @brief 注销总线
 *
 * 从全局总线链表移除总线，并强制关闭、移除该总线上的所有设备。
 *
 * @param bus 待注销的总线
 * @return 成功返回 VMM_OK；bus 为 NULL 或总线链表为空返回 VMM_ERR_FAIL；
 *         未找到该总线返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_driver_unregister_bus(vmm_bus_t *bus);

/**
 * @brief 按名称查找已注册的总线
 *
 * @param bname 总线名称，可为 NULL
 * @return 找到时返回总线指针，否则返回 NULL
 */
vmm_bus_t *vmm_device_driver_find_bus(const char *bname);

/* 遍历每个已注册的总线 */
/**
 * @brief 遍历所有已注册的总线
 *
 * 对每个总线调用回调，直到回调返回非 0。
 *
 * @param start 必须为 NULL；当前实现不支持从中间节点开始遍历
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为总线和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         fn 为 NULL 或 start 非 NULL 时返回 VMM_ERR_INVALID
 */
int vmm_device_driver_bus_iterate(vmm_bus_t *start, void *data, int (*fn)(vmm_bus_t *bus, void *data));

/**
 * @brief 获取已注册总线的数量
 *
 * @return 总线数量
 */
uint32_t vmm_device_driver_bus_count(void);

/**
 * @brief 在总线上查找匹配的设备
 *
 * 从 start 指定的设备开始（含 start）逐个调用 match，返回首个匹配设备。
 *
 * @param bus 总线
 * @param start 起始设备，必须属于 bus；为 NULL 时从头开始
 * @param data 传给 match 的用户数据
 * @param match 匹配回调，参数为设备和 data；返回非 0 表示匹配
 * @return 找到时返回设备指针，否则返回 NULL；bus 或 match 为 NULL 时也
 *         返回 NULL
 */
vmm_device_t *vmm_device_driver_bus_find_device(vmm_bus_t *bus, vmm_device_t *start, void *data, int (*match)(vmm_device_t *, void *));

/**
 * @brief 在总线上按名称查找设备
 *
 * @param bus 总线
 * @param start 起始设备，必须属于 bus；为 NULL 时从头开始
 * @param dname 设备名称，必须非 NULL
 * @return 找到时返回设备指针，否则返回 NULL
 */
vmm_device_t *vmm_device_driver_bus_find_device_by_name(vmm_bus_t *bus, vmm_device_t *start, const char *dname);

/**
 * @brief 在总线上按设备树节点查找设备
 *
 * @param bus 总线
 * @param start 起始设备，必须属于 bus；为 NULL 时从头开始
 * @param np 设备树节点
 * @return 找到时返回设备指针，否则返回 NULL
 */
vmm_device_t *vmm_device_driver_bus_find_device_by_node(vmm_bus_t *bus, vmm_device_t *start, vmm_device_tree_node_t *np);

/**
 * @brief 遍历总线上的设备
 *
 * 从 start 指定的设备开始（含 start）依次调用回调，直到回调返回非 0。
 *
 * @param bus 总线
 * @param start 起始设备，必须属于 bus；为 NULL 时从头开始
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为设备和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         参数无效时返回 VMM_ERR_INVALID
 */
int vmm_device_driver_bus_device_iterate(vmm_bus_t *bus, vmm_device_t *start, void *data, int (*fn)(vmm_device_t *dev, void *data));

/**
 * @brief 获取总线上的设备数量
 *
 * @param bus 总线，可为 NULL
 * @return 设备数量；bus 为 NULL 时返回 0
 */
uint32_t vmm_device_driver_bus_device_count(vmm_bus_t *bus);

/**
 * @brief 在总线上注册驱动
 *
 * 将驱动加入总线的驱动链表，并立即尝试与总线上所有尚未绑定驱动的
 * 设备匹配、探测。
 *
 * @param bus 目标总线
 * @param drv 待注册的驱动，其 bus 字段必须等于 bus
 * @return 成功返回 VMM_OK；参数无效或归属不匹配返回 VMM_ERR_FAIL；
 *         驱动名称重复返回 VMM_ERR_INVALID
 */
int vmm_device_driver_bus_register_driver(vmm_bus_t *bus, vmm_driver_t *drv);

/**
 * @brief 从总线上注销驱动
 *
 * 将驱动从驱动链表移除，并解除该驱动与总线上所有设备的绑定。
 *
 * @param bus 目标总线
 * @param drv 待注销的驱动，其 bus 字段必须等于 bus
 * @return 成功返回 VMM_OK；参数无效或归属不匹配返回 VMM_ERR_FAIL；
 *         驱动链表为空返回 VMM_ERR_FAIL；未找到该驱动返回 VMM_ERR_NOTAVAIL
 */
int vmm_device_driver_bus_unregister_driver(vmm_bus_t *bus, vmm_driver_t *drv);

/**
 * @brief 在总线上按名称查找驱动
 *
 * @param bus 总线
 * @param dname 驱动名称
 * @return 找到时返回驱动指针，否则返回 NULL；bus 或 dname 为 NULL 时也
 *         返回 NULL
 */
vmm_driver_t *vmm_device_driver_bus_find_driver(vmm_bus_t *bus, const char *dname);

/**
 * @brief 遍历总线上的驱动
 *
 * 从 start 指定的驱动开始（含 start）依次调用回调，直到回调返回非 0。
 *
 * @param bus 总线
 * @param start 起始驱动，必须属于 bus；为 NULL 时从头开始
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为驱动和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         参数无效时返回 VMM_ERR_INVALID
 */
int vmm_device_driver_bus_driver_iterate(vmm_bus_t *bus, vmm_driver_t *start, void *data, int (*fn)(vmm_driver_t *drv, void *data));

/**
 * @brief 获取总线上的驱动数量
 *
 * @param bus 总线，可为 NULL
 * @return 驱动数量；bus 为 NULL 时返回 0
 */
uint32_t vmm_device_driver_bus_driver_count(vmm_bus_t *bus);

/**
 * @brief 在总线上注册事件通知器
 *
 * @param bus 总线
 * @param nb 通知器块
 * @return 成功返回 VMM_OK；bus 或 nb 为 NULL 返回 VMM_ERR_INVALID；
 *         其它返回值来自阻塞通知链注册
 */
int vmm_device_driver_bus_register_notifier(vmm_bus_t *bus, vmm_notifier_block_t *nb);

/**
 * @brief 从总线上注销事件通知器
 *
 * @param bus 总线
 * @param nb 通知器块
 * @return 成功返回 VMM_OK；bus 或 nb 为 NULL 返回 VMM_ERR_INVALID；
 *         其它返回值来自阻塞通知链注销
 */
int vmm_device_driver_bus_unregister_notifier(vmm_bus_t *bus, vmm_notifier_block_t *nb);

/**
 * @brief 总线事件通知动作
 *
 * 以下 6 个通知均以目标设备指针作为回调参数；核心层调用通知链时通常
 * 持有总线锁，回调中应避免睡眠或重入总线操作。
 */
/** @name 总线事件通知动作
 * @{
 */
#define VMM_BUS_NOTIFY_ADD_DEVICE 0x00000001 /**< 设备已添加到总线 */
#define VMM_BUS_NOTIFY_DEL_DEVICE 0x00000002 /**< 设备已从总线移除 */
/** @brief 驱动即将绑定到设备（绑定前通知） */
#define VMM_BUS_NOTIFY_BIND_DRIVER                                                                                                                   \
    0x00000003                                 /* 驱动即将绑定到设备                                                                                 \
*/
#define VMM_BUS_NOTIFY_BOUND_DRIVER 0x00000004 /**< 驱动已绑定到设备 */
/** @brief 驱动即将从设备解绑（解绑前通知） */
#define VMM_BUS_NOTIFY_UNBIND_DRIVER                                                                                                                 \
    0x00000005 /* 驱动即将从设备解绑                                                                                                                   \
*/
/** @brief 驱动已从设备解绑（解绑后通知） */
#define VMM_BUS_NOTIFY_UNBOUND_DRIVER                                                                                                                \
    0x00000006 /* 驱动已从设备解绑                                                                                                                   \
*/
/** @} */

/**
 * @brief 初始化设备的框架私有字段
 *
 * 初始化总线/类/子设备链表节点、引用计数、资源锁、延迟探测节点和
 * MSI 链表等私有字段；name、bus、class 等公有字段需由调用者设置。
 *
 * @param dev 待初始化的设备，为 NULL 时直接返回
 */
void vmm_device_driver_initialize_device(vmm_device_t *dev);

/**
 * @brief 增加设备的引用计数
 *
 * @param dev 设备指针，可为 NULL
 * @return 成功时返回 dev 本身；dev 为 NULL 时返回 NULL
 */
vmm_device_t *vmm_device_driver_ref_device(vmm_device_t *dev);

/**
 * @brief 减少设备的引用计数
 *
 * 计数归零时按 device->release、type->release、class->release 的顺序
 * 调用释放回调；若三者均未提供则触发 WARN_ON。
 *
 * @param dev 设备指针，为 NULL 时不做任何操作
 */
void vmm_device_driver_dref_device(vmm_device_t *dev);

/**
 * @brief 检查设备是否已注册到设备驱动框架
 *
 * @param dev 设备指针，可为 NULL
 * @return 已注册返回 TRUE，否则返回 FALSE
 */
bool vmm_device_driver_isregistered_device(vmm_device_t *dev);

/**
 * @brief 检查设备是否已绑定驱动
 *
 * @param dev 设备指针，可为 NULL
 * @return 已绑定返回 TRUE，否则返回 FALSE
 */
bool vmm_device_driver_isattached_device(vmm_device_t *dev);

/**
 * @brief 遍历设备的所有子设备
 *
 * 在持有 child_list_lock 时对每个子设备调用回调，直到回调返回非 0。
 *
 * @param dev 父设备
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为子设备和 data；必须非 NULL
 * @return 所有回调均返回 VMM_OK 时返回 VMM_OK；否则返回首个失败回调的
 *         错误码；dev 为 NULL 时返回 VMM_ERR_FAIL
 */
int vmm_device_driver_for_each_child(vmm_device_t *dev, void *data, int (*fn)(vmm_device_t *dev, void *data));

/**
 * @brief 注册设备
 *
 * 设备必须且只能属于总线或设备类之一：属于总线时注册到总线，并在
 * autoprobe_disabled 为 FALSE 时立即尝试匹配和探测；属于设备类时仅
 * 加入类设备链表。
 *
 * @param dev 待注册的设备
 * @return 成功返回 VMM_OK；设备归属无效、名称重复或参数错误时返回
 *         对应错误码
 */
int vmm_device_driver_register_device(vmm_device_t *dev);

/**
 * @brief 触发设备与总线上驱动的匹配和探测
 *
 * 仅在设备已注册且属于总线时有效；autoprobe_disabled 为 TRUE 的设备
 * 会跳过探测。函数本身不返回探测结果，即使没有匹配驱动或探测失败也
 * 返回 VMM_OK（探测失败由框架内部解绑并记录）。
 *
 * @param dev 已注册的总线设备
 * @return 参数或设备状态无效时返回 VMM_ERR_FAIL，否则返回 VMM_OK
 */
int vmm_device_driver_attach_device(vmm_device_t *dev);

/**
 * @brief 解除设备与驱动的绑定
 *
 * 将设备从延迟探测链表移除并执行驱动移除流程；设备未绑定驱动时
 * 直接返回成功。
 *
 * @param dev 已注册的总线设备
 * @return 参数或设备状态无效时返回 VMM_ERR_FAIL，否则返回 VMM_OK
 */
int vmm_device_driver_dettach_device(vmm_device_t *dev);

/**
 * @brief 注销设备
 *
 * 根据设备归属从总线或设备类中移除，并释放框架持有的引用。
 *
 * @param dev 待注销的设备
 * @return 成功返回 VMM_OK；设备归属无效、未找到或参数错误时返回
 *         对应错误码
 */
int vmm_device_driver_unregister_device(vmm_device_t *dev);

/**
 * @brief 注册驱动
 *
 * 若 drv->bus 为 NULL，则默认使用 platform_bus；随后在总线上注册该
 * 驱动并触发设备探测。
 *
 * @param drv 待注册的驱动
 * @return 成功返回 VMM_OK；drv 为 NULL 或总线注册失败时返回错误码
 */
int vmm_device_driver_register_driver(vmm_driver_t *drv);

/**
 * @brief 触发驱动与总线上设备的匹配和探测
 *
 * 对 drv->bus 上所有尚未绑定驱动的设备尝试匹配和探测；函数本身不返回
 * 单个设备的探测结果。
 *
 * @param drv 已注册的驱动
 * @return drv 或 drv->bus 为 NULL 时返回 VMM_ERR_FAIL，否则返回 VMM_OK
 */
int vmm_device_driver_attach_driver(vmm_driver_t *drv);

/**
 * @brief 解除驱动与所有设备的绑定
 *
 * 解除 drv 在总线上绑定的所有设备，但驱动仍保留在总线驱动链表中。
 *
 * @param drv 已注册的驱动
 * @return drv 或 drv->bus 为 NULL 时返回 VMM_ERR_FAIL，否则返回 VMM_OK
 */
int vmm_device_driver_dettach_driver(vmm_driver_t *drv);

/**
 * @brief 注销驱动
 *
 * 从 drv->bus 上注销驱动，同时解除其与所有设备的绑定。
 *
 * @param drv 待注销的驱动
 * @return 成功返回 VMM_OK；drv 或 drv->bus 为 NULL 或总线注销失败时
 *         返回错误码
 */
int vmm_device_driver_unregister_driver(vmm_driver_t *drv);

/**
 * @brief 初始化设备驱动框架
 *
 * 初始化全局类/总线锁和链表、延迟探测工作项，并注册 platform_bus。
 *
 * @return 成功返回 VMM_OK；platform_bus 注册失败时返回错误码
 */
int vmm_device_driver_init(void);

#endif /* __VMM_DEVDRV_H_ */
