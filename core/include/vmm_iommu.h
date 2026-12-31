/**
 * Copyright (c) 2014 Anup Patel.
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
 * @file vmm_iommu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief IOMMU 框架接口
 *
 * @details 定义 IOMMU 控制器、设备组、域、映射属性、域类型、能力/属性
 *          枚举和 IOMMU 操作集，以及控制器、组、域的注册、查找、绑定和
 *          地址映射接口。
 *
 * The source has been largely adapted from Linux sources:
 * include/linux/iommu.h
 *
 * Copyright (C) 2007-2008 Advanced Micro Devices, Inc.
 * Author: Joerg Roedel <joerg.roedel@amd.com>
 *
 * The original source is licensed under GPL.
 */
#ifndef _VMM_IOMMU_H__
#define _VMM_IOMMU_H__

#include <libs/xref.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_types.h>

/** @brief IOMMU 控制器设备使用的设备类名称 */
#define VMM_IOMMU_CONTROLLER_CLASS_NAME "iommu"

struct vmm_iommu_ops;
struct vmm_iommu_group;
struct vmm_iommu_domain;
struct vmm_notifier_block;

typedef struct vmm_notifier_block vmm_notifier_block_t; /**< 通知器块类型别名 */
typedef struct vmm_iommu_ops      vmm_iommu_ops_t;      /**< IOMMU 操作集类型别名 */
typedef struct vmm_iommu_domain   vmm_iommu_domain_t;   /**< IOMMU 域类型别名 */
typedef struct vmm_iommu_group    vmm_iommu_group_t;    /**< IOMMU 设备组类型别名 */

/**
 * @brief 基于设备树节点 ID 表的 IOMMU 初始化回调
 *
 * 回调参数为匹配到的设备树节点；成功返回 0，失败返回错误码。
 */
typedef int (*vmm_iommu_init_t)(vmm_device_tree_node_t *);

/** @brief 声明一条基于设备树节点 ID 表的 IOMMU 初始化匹配项 */
#define VMM_IOMMU_INIT_DECLARE(name, compat, fn) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "iommu", "", "", compat, fn)

/**
 * @brief IOMMU 控制器
 *
 * 控制器以设备形式注册到 "iommu" 设备类，并维护其下的设备组和域链表。
 */
typedef struct vmm_iommu_controller {
    /* 公共成员 */
    char          name[VMM_FIELD_NAME_SIZE]; /**< 控制器名称，注册时复制为内嵌设备名 */
    /* 私有成员 */
    vmm_device_t  dev;          /**< 内嵌的设备对象，注册到 IOMMU 控制器设备类 */
    vmm_mutex_t   groups_lock;  /**< 保护 groups 链表的互斥锁 */
    double_list_t groups;       /**< 控制器下的 IOMMU 组链表（通过 group->head 链接） */
    vmm_mutex_t   domains_lock; /**< 保护 domains 链表的互斥锁 */
    double_list_t domains;      /**< 控制器下的 IOMMU 域链表（通过 domain->head 链接） */
} vmm_iommu_controller_t;

/**
 * @brief IOMMU 设备组
 *
 * 将共享同一 IOMMU 上下文（如相同请求者 ID）的设备分组管理；组是
 * IOMMU 域附加和设备通知的基本单位。
 */
struct vmm_iommu_group {
    char                   *name;             /**< 组名称（独立分配） */
    vmm_iommu_controller_t *ctrl;             /**< 所属控制器 */
    double_list_t           head;             /**< 挂入控制器 groups 链表的节点 */

    struct xref                   ref_count;  /**< 引用计数，归零时释放组 */
    vmm_mutex_t                   mutex;      /**< 保护 devices 链表和 domain 附加状态的互斥锁 */
    vmm_iommu_domain_t           *domain;     /**< 当前附加的域，未附加为 NULL */
    double_list_t                 devices;    /**< 组内设备链表（struct vmm_iommu_device） */
    vmm_blocking_notifier_chain_t notifier;   /**< 组事件（VMM_IOMMU_GROUP_NOTIFY_*）通知链 */
    void                         *iommu_data; /**< IOMMU 驱动私有数据 */
    /** @brief IOMMU 私有数据释放回调 */
    void (*iommu_data_release)(void *iommu_data); /**< 组引用计数归零时若该回调非 NULL，则以 iommu_data 为参数调用 */
};

/**
 * @name IOMMU 映射属性
 * @brief IOMMU 映射属性（prot 参数位掩码）
 * @{
 */
#define VMM_IOMMU_READ            (1 << 0) /**< 允许读 */
#define VMM_IOMMU_WRITE           (1 << 1) /**< 允许写 */
#define VMM_IOMMU_CACHE           (1 << 2) /**< 要求 DMA 缓存一致性 */
#define VMM_IOMMU_NOEXEC          (1 << 3) /**< 禁止取指执行 */
#define VMM_IOMMU_MMIO            (1 << 4) /**< 映射 MMIO 区域 */
/** @} */

/**
 * @name IOMMU 域特性标志
 * @brief IOMMU 域的内部特性标志
 * @{
 */
#define __VMM_IOMMU_DOMAIN_PAGING (1U << 0) /**< 支持 iommu_map/unmap 分页映射 */
/** @brief 供 DMA-API 实现使用的域 */
#define __VMM_IOMMU_DOMAIN_DMA_API                                                                                                                   \
    (1U << 1)                                /* Domain for use in DMA-API                                                                            \
                            implementation              */
#define __VMM_IOMMU_DOMAIN_PT      (1U << 2) /**< 域为恒等映射 */
/** @} */

/**
 * @name IOMMU 域类型
 * @brief IOMMU 域类型
 * @details 取值含义如下：
 *          - VMM_IOMMU_DOMAIN_BLOCKED：阻止所有 DMA，可用于隔离设备
 *          - VMM_IOMMU_DOMAIN_IDENTITY：DMA 地址即系统物理地址
 *          - VMM_IOMMU_DOMAIN_UNMANAGED：映射由 IOMMU-API 使用者管理，
 *            供客户机使用
 *          - VMM_IOMMU_DOMAIN_DMA：供 DMA-API 实现内部使用，允许 IOMMU
 *            驱动针对这类域实现特定优化
 *
 *          vmm_iommu_domain_alloc() 只接受上述四个精确取值。
 * @{
 */
#define VMM_IOMMU_DOMAIN_BLOCKED   (0U) /**< 阻止所有 DMA 的域，不支持地址映射 */
#define VMM_IOMMU_DOMAIN_IDENTITY  (__VMM_IOMMU_DOMAIN_PT) /**< 恒等映射域，DMA 地址即系统物理地址 */
#define VMM_IOMMU_DOMAIN_UNMANAGED (__VMM_IOMMU_DOMAIN_PAGING) /**< 非托管域，映射由 IOMMU-API 使用者管理，供客户机使用 */
#define VMM_IOMMU_DOMAIN_DMA       (__VMM_IOMMU_DOMAIN_PAGING | __VMM_IOMMU_DOMAIN_DMA_API) /**< DMA 域，供 DMA-API 实现内部使用 */
/** @} */

/**
 * @name IOMMU 故障类型
 * @brief IOMMU 故障类型
 * @{
 */
#define VMM_IOMMU_FAULT_READ       0x0 /**< 读操作引发的故障 */
#define VMM_IOMMU_FAULT_WRITE      0x1 /**< 写操作引发的故障 */
/** @} */

/**
 * @brief IOMMU 故障处理回调
 *
 * 回调参数依次为发生故障的域、相关设备、出错的 IOVA、故障类型
 * （VMM_IOMMU_FAULT_READ 或 VMM_IOMMU_FAULT_WRITE）和注册时给出的 token；
 * 返回值由 vmm_report_iommu_fault() 原样返回。
 */
typedef int (*vmm_iommu_fault_handler_t)(vmm_iommu_domain_t *, vmm_device_t *, physical_addr_t, int, void *);

/**
 * @brief IOMMU 域的可映射地址范围
 */
struct vmm_iommu_domain_geometry {
    dma_addr_t aperture_start; /**< 可映射的首地址 */
    dma_addr_t aperture_end;   /**< 可映射的末地址 */
    bool       force_aperture; /**< 为 TRUE 时 DMA 仅允许落在该范围内 */
};

/**
 * @brief IOMMU 域
 *
 * 域代表一组设备的地址翻译和保护上下文；域由总线 IOMMU 操作集分配，
 * 通过引用计数管理生命周期。
 */
struct vmm_iommu_domain {
    /* 公共成员 */
    char                    name[VMM_FIELD_NAME_SIZE]; /**< 域名称 */
    uint32_t                type;                      /**< 域类型（VMM_IOMMU_DOMAIN_*） */
    vmm_bus_t              *bus;                       /**< 域所属总线 */
    vmm_iommu_controller_t *ctrl;                      /**< 所属 IOMMU 控制器 */
    /* 私有成员 */
    double_list_t           head;                   /**< 挂入控制器 domains 链表的节点 */
    struct xref             ref_count;              /**< 引用计数，归零时释放域 */
    vmm_iommu_ops_t        *ops;                    /**< 分配该域的总线 IOMMU 操作集 */
    void *private;                                  /**< IOMMU 驱动私有数据 */
    vmm_iommu_fault_handler_t        handler;       /**< 故障处理回调，NULL 表示未注册 */
    void                            *handler_token; /**< 传给故障处理回调的 token */
    struct vmm_iommu_domain_geometry geometry;      /**< 域的可映射地址范围 */
};

/**
 * @brief IOMMU 能力编号
 *
 * 用于 vmm_iommu_capable() 查询总线 IOMMU 是否支持某项能力。
 */
enum vmm_iommu_cap {
    VMM_IOMMU_CAP_CACHE_COHERENCY, /**< IOMMU 能保证 DMA 事务缓存一致 */
    VMM_IOMMU_CAP_INTR_REMAP,      /**< IOMMU 支持中断重映射（中断隔离） */
    VMM_IOMMU_CAP_NOEXEC,          /**< 支持 VMM_IOMMU_NOEXEC 映射属性 */
};

/**
 * @brief IOMMU 域属性编号
 *
 * 用于 vmm_iommu_domain_get_attr() 和 vmm_iommu_domain_set_attr()。
 *
 * VMM_DOMAIN_ATTR_FSL_PAMUV1 对应 FSL PAMU v1 的额外约束：
 * - aperture 必须为 2 的幂且自然对齐；
 * - 窗口数必须为 2 的幂，每个窗口的地址空间大小为 aperture 大小除以
 *   窗口数；
 * - 每个窗口实际映射区域的大小必须为从 4KB 开始的 2 的幂，物理地址
 *   必须自然对齐。
 *
 * 调用者可通过 vmm_iommu_domain_get_attr() 查询底层实现是否支持这些约束。
 */
enum vmm_iommu_attr {
    VMM_DOMAIN_ATTR_GEOMETRY,        /**< 查询可映射地址范围：get_attr 把 domain->geometry 复制到 struct vmm_iommu_domain_geometry */
    VMM_DOMAIN_ATTR_PAGING,          /**< 查询是否支持分页映射：get_attr 以 bool 返回 ops->pgsize_bitmap 是否非 0 */
    VMM_DOMAIN_ATTR_WINDOWS,         /**< 读写域窗口数（uint32_t）：get_attr/set_attr 分别经 domain_get_windows/domain_set_windows 处理，缺少对应回调时返回 VMM_ERR_NODEV */
    VMM_DOMAIN_ATTR_FSL_PAMU_STASH,  /**< FSL PAMU 暂存属性：get_attr/set_attr 转发给驱动解释，并返回驱动错误码 */
    VMM_DOMAIN_ATTR_FSL_PAMU_ENABLE, /**< FSL PAMU 使能属性：get_attr/set_attr 转发给驱动解释，并返回驱动错误码 */
    VMM_DOMAIN_ATTR_FSL_PAMUV1,      /**< 查询 FSL PAMU v1 约束（bool）：get_attr/set_attr 转发给驱动解释，并返回驱动错误码 */
    VMM_DOMAIN_ATTR_MAX,             /**< 属性编号上界，不是有效属性 */
};

/**
 * @brief IOMMU 操作集
 *
 * 由 IOMMU 驱动实现并通过 vmm_bus_set_iommu() 注册到总线；框架在域
 * 分配/释放、设备附加/分离、地址映射和属性查询等路径上调用对应回调。
 * 除特别说明外，回调返回 0 表示成功，返回负错误码表示失败。
 */
struct vmm_iommu_ops {
    /** @brief 查询 IOMMU 是否具备指定能力 */
    bool (*capable)(enum vmm_iommu_cap); /**< 由 vmm_iommu_capable() 调用；返回 TRUE 表示支持该能力 */

    /** @brief 分配 IOMMU 域 */
    vmm_iommu_domain_t *(*domain_alloc)(uint32_t type, vmm_iommu_controller_t *ctrl); /**< 由 vmm_iommu_domain_alloc() 在总线和域类型校验通过后调用；成功返回已分配的域指针，失败返回 NULL */
    /** @brief 释放 IOMMU 域 */
    void (*domain_free)(vmm_iommu_domain_t *domain); /**< 域引用计数归零且该回调非 NULL 时由框架调用，负责释放域及其底层资源 */
    /** @brief 将设备附加到域 */
    int (*attach_dev)(vmm_iommu_domain_t *domain, vmm_device_t *dev); /**< 附加域时对组内每个设备调用；返回 0 表示成功，非 0 值会中止附加并向上返回 */
    /** @brief 将设备从域分离 */
    void (*detach_dev)(vmm_iommu_domain_t *domain, vmm_device_t *dev); /**< 分离域时对组内每个设备调用；无返回值 */
    /** @brief 建立一段连续物理内存的映射 */
    int (*map)(vmm_iommu_domain_t *domain, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot); /**< 由 vmm_iommu_map() 按页块调用；iova 和 paddr 为页对齐的块起始地址，size 为块长度，prot 为 VMM_IOMMU_* 属性位掩码；返回 0 表示成功，非 0 值会使框架回滚本次已建立的映射 */
    /** @brief 解除一段 IOVA 范围的映射 */
    size_t (*unmap)(vmm_iommu_domain_t *domain, physical_addr_t iova, size_t size); /**< 由 vmm_iommu_unmap() 按页块调用；返回实际解除映射的字节数，返回 0 表示该页块未映射并停止继续解除 */
    /** @brief 将 IOVA 转换为物理地址 */
    physical_addr_t (*iova_to_phys)(vmm_iommu_domain_t *domain, physical_addr_t iova); /**< 由 vmm_iommu_iova_to_phys() 调用；未映射时约定返回 0 */
    /** @brief 将设备加入 IOMMU 分组 */
    int (*add_device)(vmm_device_t *dev); /**< 总线设置 IOMMU 操作集时对已有设备调用，也会在总线添加设备通知时调用；返回 0 表示成功，设备通知路径会把非 0 值传给通知调用者，总线初始化路径则忽略返回值 */
    /** @brief 将设备从 IOMMU 分组移除 */
    void (*remove_device)(vmm_device_t *dev); /**< 在总线删除设备通知且设备已属于某个 IOMMU 组时调用；无返回值 */

    /** @brief 查询域属性 */
    int (*domain_get_attr)(vmm_iommu_domain_t *domain, enum vmm_iommu_attr attr, void *data); /**< 仅用于核心未直接处理的属性（GEOMETRY、PAGING、WINDOWS 由核心处理）；返回 0 表示成功，非 0 值原样返回给调用者 */
    /** @brief 修改域属性 */
    int (*domain_set_attr)(vmm_iommu_domain_t *domain, enum vmm_iommu_attr attr, void *data); /**< 仅用于核心未直接处理的属性（WINDOWS 由核心处理）；返回 0 表示成功，非 0 值原样返回给调用者 */

    /* 窗口管理函数 */
    /** @brief 配置并使能域的一个窗口 */
    int (*domain_window_enable)(vmm_iommu_domain_t *domain, uint32_t wnd_nr, physical_addr_t paddr, uint64_t size, int prot); /**< 由 vmm_iommu_domain_window_enable() 调用，paddr 为窗口的物理起始地址；返回 0 表示成功 */
    /** @brief 禁用域的一个窗口 */
    void (*domain_window_disable)(vmm_iommu_domain_t *domain, uint32_t wnd_nr); /**< 由 vmm_iommu_domain_window_disable() 调用；无返回值 */
    /** @brief 设置域的窗口数量 */
    int (*domain_set_windows)(vmm_iommu_domain_t *domain, uint32_t w_count); /**< 由 vmm_iommu_domain_set_attr() 处理 VMM_DOMAIN_ATTR_WINDOWS 时调用；返回 0 表示成功 */
    /** @brief 获取域的窗口数量 */
    uint32_t (*domain_get_windows)(vmm_iommu_domain_t *domain); /**< 由 vmm_iommu_domain_get_attr() 处理 VMM_DOMAIN_ATTR_WINDOWS 时调用；返回窗口数量 */

    /** @brief 解析设备树中的 IOMMU phandle 参数 */
    int (*of_xlate)(vmm_device_t *dev, struct vmm_device_tree_phandle_args *args); /**< 供 IOMMU 驱动解析设备树中的 IOMMU 说明符，核心框架当前未调用；返回 0 表示成功 */

    /** @brief 支持的页大小位图 */
    uint64_t pgsize_bitmap; /**< 为 0 表示不支持分页映射 */
};

/**
 * @name IOMMU 组事件通知动作
 * @brief IOMMU 组事件通知动作
 * @details 通知回调以目标设备指针作为参数；DEL/BIND/UNBIND 在动作发生前
 *          通知，ADD/BOUND/UNBOUND 在动作完成后通知。
 * @{
 */
#define VMM_IOMMU_GROUP_NOTIFY_ADD_DEVICE     1 /**< 设备已加入组 */
#define VMM_IOMMU_GROUP_NOTIFY_DEL_DEVICE     2 /**< 设备即将从组中移除 */
#define VMM_IOMMU_GROUP_NOTIFY_BIND_DRIVER    3 /**< 驱动即将绑定到设备 */
#define VMM_IOMMU_GROUP_NOTIFY_BOUND_DRIVER   4 /**< 驱动已绑定到设备 */
#define VMM_IOMMU_GROUP_NOTIFY_UNBIND_DRIVER  5 /**< 驱动即将解绑 */
#define VMM_IOMMU_GROUP_NOTIFY_UNBOUND_DRIVER 6 /**< 驱动已解绑 */
/** @} */

/* =============== IOMMU Controller APIs =============== */

/**
 * @brief 注册 IOMMU 控制器
 *
 * 初始化内嵌设备并复制控制器名称，将控制器作为 "iommu" 设备类的设备
 * 注册；同时初始化组链表、域链表及其互斥锁。
 *
 * @param ctrl 待注册的控制器
 * @return 成功返回 VMM_OK；ctrl 为 NULL 返回 VMM_ERR_INVALID；名称过长
 *         返回 VMM_ERR_OVERFLOW；设备注册失败时返回对应错误码
 */
int vmm_iommu_controller_register(vmm_iommu_controller_t *ctrl);

/**
 * @brief 注销 IOMMU 控制器
 *
 * @param ctrl 待注销的控制器
 * @return 成功返回 VMM_OK；ctrl 为 NULL 返回 VMM_ERR_FAIL；设备注销失败时
 *         返回对应错误码
 */
int vmm_iommu_controller_unregister(vmm_iommu_controller_t *ctrl);

/**
 * @brief 按名称查找 IOMMU 控制器
 *
 * @param name 控制器名称，必须非 NULL
 * @return 找到时返回控制器指针，否则返回 NULL
 */
vmm_iommu_controller_t *vmm_iommu_controller_find(const char *name);

/**
 * @brief 遍历所有已注册的 IOMMU 控制器
 *
 * 对每个控制器调用回调，直到回调返回非 0。
 *
 * @param start 起始控制器；为 NULL 时从头开始
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为控制器和 data
 * @return 所有回调均返回 0 时返回 VMM_OK；否则返回首个非 0 返回值；
 *         fn 为 NULL 时返回 VMM_ERR_INVALID
 */
int vmm_iommu_controller_iterate(vmm_iommu_controller_t *start, void *data, int (*fn)(vmm_iommu_controller_t *, void *));

/**
 * @brief 获取 IOMMU 控制器的数量
 *
 * @return 控制器数量
 */
uint32_t vmm_iommu_controller_count(void);

/**
 * @brief 遍历 IOMMU 控制器下的所有设备组
 *
 * 在持有控制器 groups_lock 时对每个组调用回调，直到回调返回非 0。
 *
 * @param ctrl 控制器
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为组和 data
 * @return 所有回调均返回 0 时返回 0；否则返回首个非 0 返回值；参数无效
 *         时返回 VMM_ERR_INVALID
 */
int vmm_iommu_controller_for_each_group(vmm_iommu_controller_t *ctrl, void *data, int (*fn)(vmm_iommu_group_t *, void *));

/**
 * @brief 获取 IOMMU 控制器下的设备组数量
 *
 * @param ctrl 控制器，可为 NULL
 * @return 设备组数量；ctrl 为 NULL 时返回 0
 */
uint32_t vmm_iommu_controller_group_count(vmm_iommu_controller_t *ctrl);

/**
 * @brief 遍历 IOMMU 控制器下的所有域
 *
 * 在持有控制器 domains_lock 时对每个域调用回调，直到回调返回非 0。
 *
 * @param ctrl 控制器
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为域和 data
 * @return 所有回调均返回 0 时返回 0；否则返回首个非 0 返回值；参数无效
 *         时返回 VMM_ERR_INVALID
 */
int vmm_iommu_controller_for_each_domain(vmm_iommu_controller_t *ctrl, void *data, int (*fn)(vmm_iommu_domain_t *, void *));

/**
 * @brief 获取 IOMMU 控制器下的域数量
 *
 * @param ctrl 控制器，可为 NULL
 * @return 域数量；ctrl 为 NULL 时返回 0
 */
uint32_t vmm_iommu_controller_domain_count(vmm_iommu_controller_t *ctrl);

/* =============== IOMMU Group APIs =============== */

/**
 * @brief 分配 IOMMU 设备组
 *
 * 分配并初始化组对象，复制组名称，并将其加入控制器 groups 链表。
 *
 * @param name 组名称，必须非 NULL
 * @param ctrl 所属控制器，必须非 NULL
 * @return 成功返回组指针；参数无效或内存不足时返回 VMM_ERR_RR_PTR()
 *         编码的错误指针，可用 VMM_IS_ERR_VALUE() 判断
 */
vmm_iommu_group_t *vmm_iommu_group_alloc(const char *name, vmm_iommu_controller_t *ctrl);

/**
 * @brief 获取设备所属的 IOMMU 组
 *
 * 成功获取时增加组的引用计数，调用者使用完毕后需通过
 * vmm_iommu_group_put() 释放引用。
 *
 * @param dev 设备，必须非 NULL
 * @return 设备所属组指针；设备未加入任何组时返回 NULL
 */
vmm_iommu_group_t *vmm_iommu_group_get(vmm_device_t *dev);

/**
 * @brief 释放 IOMMU 设备组引用
 *
 * 减少组的引用计数，计数归零时从控制器链表移除组、释放名称、调用
 * 私有数据释放回调（若已设置），并释放组对象本身。
 *
 * @param group 组指针，为 NULL 时不做任何操作
 */
void vmm_iommu_group_free(vmm_iommu_group_t *group);
#define vmm_iommu_group_put(group) vmm_iommu_group_free(group) /**< vmm_iommu_group_free() 的别名 */

/**
 * @brief 按 ID 获取 IOMMU 设备组
 *
 * @note 该接口目前只有声明，核心框架未提供实现。
 *
 * @param id 组标识符
 * @return 目标组指针，不存在时返回 NULL
 */
vmm_iommu_group_t *vmm_iommu_group_get_by_id(int id);

/**
 * @brief 获取 IOMMU 设备组的私有数据
 *
 * @param group 组指针，可为 NULL
 * @return 组私有数据指针；group 为 NULL 时返回 NULL
 */
void *vmm_iommu_group_get_iommudata(vmm_iommu_group_t *group);

/**
 * @brief 设置 IOMMU 设备组的私有数据
 *
 * 直接替换组私有数据及其释放回调，不会调用旧的释放回调。
 *
 * @param group 组指针，为 NULL 时不做任何操作
 * @param iommu_data IOMMU 私有数据指针
 * @param release 私有数据释放回调，组释放时以 iommu_data 为参数调用；
 *        可为 NULL
 */
void vmm_iommu_group_set_iommudata(vmm_iommu_group_t *group, void *iommu_data, void (*release)(void *iommu_data));

/**
 * @brief 将设备添加到 IOMMU 组
 *
 * 将设备包装为组内条目并加入组链表，设置 dev->iommu_group 并增加组
 * 引用计数；成功后向组通知链发送 ADD_DEVICE 事件。
 *
 * @param group 目标组
 * @param dev 待添加的设备
 * @return 成功返回 0；参数无效返回 VMM_ERR_INVALID；设备已在组中返回
 *         VMM_ERR_EXIST；内存不足返回 VMM_ERR_NOMEM
 */
int vmm_iommu_group_add_device(vmm_iommu_group_t *group, vmm_device_t *dev);

/**
 * @brief 从 IOMMU 组中移除设备
 *
 * 先向组通知链发送 DEL_DEVICE 事件，再将设备从组链表移除、清除
 * dev->iommu_group 并释放组引用；设备不在组中时仅发送通知后返回。
 *
 * @param dev 待移除的设备，必须非 NULL；dev->iommu_group 为 NULL 时直接返回
 */
void vmm_iommu_group_remove_device(vmm_device_t *dev);

/**
 * @brief 遍历 IOMMU 组中的设备
 *
 * 在持有组 mutex 时对每个设备调用回调，直到回调返回非 0。
 *
 * @param group 组
 * @param data 传给回调的用户数据
 * @param fn 遍历回调，参数为设备和 data
 * @return 所有回调均返回 0 时返回 0；否则返回首个非 0 返回值；参数无效
 *         时返回 VMM_ERR_INVALID
 */
int vmm_iommu_group_for_each_dev(vmm_iommu_group_t *group, void *data, int (*fn)(vmm_device_t *, void *));

/**
 * @brief 注册 IOMMU 组通知器
 *
 * @param group 组
 * @param nb 通知器块
 * @return 成功返回 VMM_OK；group 为 NULL 返回 VMM_ERR_INVALID；其它返回值
 *         来自阻塞通知链注册
 */
int vmm_iommu_group_register_notifier(vmm_iommu_group_t *group, vmm_notifier_block_t *nb);

/**
 * @brief 注销 IOMMU 组通知器
 *
 * @param group 组
 * @param nb 通知器块
 * @return 成功返回 VMM_OK；group 为 NULL 返回 VMM_ERR_INVALID；其它返回值
 *         来自阻塞通知链注销
 */
int vmm_iommu_group_unregister_notifier(vmm_iommu_group_t *group, vmm_notifier_block_t *nb);

/**
 * @brief 获取 IOMMU 组的名称
 *
 * @param group 组指针，可为 NULL
 * @return 组名称指针；group 为 NULL 时返回 NULL
 */
const char *vmm_iommu_group_name(vmm_iommu_group_t *group);

/**
 * @brief 获取 IOMMU 组所属的控制器
 *
 * @param group 组指针，可为 NULL
 * @return 控制器指针；group 为 NULL 时返回 NULL
 */
vmm_iommu_controller_t *vmm_iommu_group_controller(vmm_iommu_group_t *group);

/**
 * @brief 将域附加到 IOMMU 组
 *
 * 若组尚未附加域，则对组内每个设备调用域的 attach_dev 回调，成功后
 * 增加域引用计数并记录到 group->domain；若已附加同一域则直接返回成功。
 *
 * @param group 目标组
 * @param domain 待附加的域
 * @return 成功返回 VMM_OK；参数无效返回 VMM_ERR_INVALID；组已附加其它
 *         域返回 VMM_ERR_EXIST；设备附加失败时返回对应错误码
 */
int vmm_iommu_group_attach_domain(vmm_iommu_group_t *group, vmm_iommu_domain_t *domain);

/**
 * @brief 从 IOMMU 组分离域
 *
 * 清除 group->domain，并对组内每个设备调用域的 detach_dev 回调，
 * 最后释放组持有的域引用。
 *
 * @param group 目标组
 * @return 成功返回 VMM_OK；group 为 NULL 返回 VMM_ERR_INVALID；设备分离
 *         失败时返回对应错误码
 */
int vmm_iommu_group_detach_domain(vmm_iommu_group_t *group);

/**
 * @brief 获取 IOMMU 组当前附加的域
 *
 * 返回前增加域的引用计数，调用者使用完毕后需通过
 * vmm_iommu_domain_dref() 释放引用。
 *
 * @param group 组指针，可为 NULL
 * @return 域指针；组为空或未附加域时返回 NULL
 */
vmm_iommu_domain_t *vmm_iommu_group_get_domain(vmm_iommu_group_t *group);

/* =============== IOMMU Domain APIs =============== */

/**
 * @brief 分配 IOMMU 域
 *
 * 校验总线、总线 IOMMU 操作集、控制器和域类型后，调用操作集的
 * domain_alloc 回调分配域，并初始化名称、类型、归属及引用计数，
 * 最后加入控制器域链表。
 *
 * @param name 域名称，必须非 NULL
 * @param bus 域所属总线，必须非 NULL 且已设置 IOMMU 操作集
 * @param ctrl 域所属控制器，必须非 NULL
 * @param type 域类型，必须是 VMM_IOMMU_DOMAIN_* 之一
 * @return 成功返回域指针；参数无效、类型非法、分配失败或名称过长时
 *         返回 NULL
 */
vmm_iommu_domain_t *vmm_iommu_domain_alloc(const char *name, vmm_bus_t *bus, vmm_iommu_controller_t *ctrl, uint32_t type);

/**
 * @brief 增加 IOMMU 域的引用计数
 *
 * @param domain 域指针，为 NULL 时不做任何操作
 */
void vmm_iommu_domain_ref(vmm_iommu_domain_t *domain);

/**
 * @brief 释放 IOMMU 域引用
 *
 * 减少域的引用计数，计数归零时从控制器链表移除域并调用操作集的
 * domain_free 回调（若存在）。
 *
 * @param domain 域指针，为 NULL 时不做任何操作
 */
void vmm_iommu_domain_free(vmm_iommu_domain_t *domain);
#define vmm_iommu_domain_dref(domain) vmm_iommu_domain_free(domain) /**< vmm_iommu_domain_free() 的别名 */

/**
 * @brief 设置 IOMMU 域的故障处理回调
 *
 * 直接替换域的处理回调及 token；domain 为 NULL 时触发 BUG_ON。
 *
 * @param domain 域，必须非 NULL
 * @param handler 故障处理回调，可为 NULL 表示取消处理
 * @param token 传给故障处理回调的私有 token
 */
void vmm_iommu_set_fault_handler(vmm_iommu_domain_t *domain, vmm_iommu_fault_handler_t handler, void *token);

/**
 * @brief 向 IOMMU 域报告故障事件
 *
 * 若域已注册故障处理回调，则以 domain、dev、iova、flags 和
 * handler_token 为参数调用该回调。
 *
 * @param domain 发生故障的域，必须非 NULL
 * @param dev 触发故障的设备，可为 NULL（取决于故障处理回调的约定）
 * @param iova 出错的 IO 虚拟地址
 * @param flags 故障类型（VMM_IOMMU_FAULT_READ 或 VMM_IOMMU_FAULT_WRITE）
 * @return 未注册处理回调时返回 VMM_ERR_NOSYS；否则返回回调的返回值
 */
static inline int vmm_report_iommu_fault(vmm_iommu_domain_t *domain, vmm_device_t *dev, physical_addr_t iova, int flags)
{
    int ret = VMM_ERR_NOSYS;

    /*
     * if upper layers showed interest and installed a fault handler,
     * invoke it.
     */
    if (domain->handler) {
        ret = domain->handler(domain, dev, iova, flags, domain->handler_token);
    }

    return ret;
}

/**
 * @brief 将 IOMMU 域的 IOVA 转换为物理地址
 *
 * 调用操作集的 iova_to_phys 回调完成转换。
 *
 * @param domain 域，必须非 NULL
 * @param iova 待转换的 IO 虚拟地址
 * @return 对应的物理地址；未提供转换回调或未映射时返回 0
 */
physical_addr_t vmm_iommu_iova_to_phys(vmm_iommu_domain_t *domain, physical_addr_t iova);

/**
 * @brief 建立 IOMMU 地址映射
 *
 * 检查 unmap 回调和 pgsize_bitmap 是否可用，要求 iova、paddr 和 size
 * 至少按最小页对齐；随后按页块调用 map 回调，任意块失败时回滚本次
 * 已建立的映射。调用者必须保证操作集提供了 map 回调。
 *
 * @param domain 域，必须非 NULL
 * @param iova IO 虚拟地址起始
 * @param paddr 物理地址起始
 * @param size 映射长度（字节）
 * @param prot 映射属性（VMM_IOMMU_* 位掩码）
 * @return 成功返回 0；未提供 unmap 回调或 pgsize_bitmap 为 0 返回
 *         VMM_ERR_NODEV；地址或长度未对齐返回 VMM_ERR_INVALID；否则返回
 *         map 回调的错误码
 */
int vmm_iommu_map(vmm_iommu_domain_t *domain, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot);

/**
 * @brief 解除 IOMMU 地址映射
 *
 * 要求 iova 和 size 至少按最小页对齐，按页块调用 unmap 回调，直到
 * 解除完 size 字节或遇到未映射区域。
 *
 * @param domain 域，必须非 NULL
 * @param iova IO 虚拟地址起始
 * @param size 待解除的长度（字节）
 * @return 实际解除映射的字节数；参数无效时返回转换为 size_t 的负错误码
 *         （VMM_ERR_NODEV 或 VMM_ERR_INVALID）；未解除任何映射时返回 0
 */
size_t vmm_iommu_unmap(vmm_iommu_domain_t *domain, physical_addr_t iova, size_t size);

/**
 * @brief 使能 IOMMU 域的 DMA 窗口
 *
 * @param domain 域，必须非 NULL
 * @param wnd_nr 窗口编号
 * @param offset 窗口的物理起始地址；作为 paddr 传给操作集的
 *        domain_window_enable 回调
 * @param size 窗口大小（字节）
 * @param prot 映射属性（VMM_IOMMU_* 位掩码）
 * @return 成功返回 0；操作集未提供该回调时返回 VMM_ERR_NODEV；否则返回
 *         回调的错误码
 */
int vmm_iommu_domain_window_enable(vmm_iommu_domain_t *domain, uint32_t wnd_nr, physical_addr_t offset, uint64_t size, int prot);

/**
 * @brief 禁用 IOMMU 域的 DMA 窗口
 *
 * 操作集未提供该回调时直接返回。
 *
 * @param domain 域，必须非 NULL
 * @param wnd_nr 窗口编号
 */
void vmm_iommu_domain_window_disable(vmm_iommu_domain_t *domain, uint32_t wnd_nr);

/**
 * @brief 获取 IOMMU 域属性
 *
 * GEOMETRY、PAGING 和 WINDOWS 由核心直接处理：GEOMETRY 直接复制
 * domain->geometry，PAGING 根据 ops->pgsize_bitmap 填写 bool，WINDOWS
 * 通过 domain_get_windows 回调读取；其它属性转发给 domain_get_attr 回调。
 * data 必须指向与属性匹配的存储。
 *
 * @param domain 域，必须非 NULL
 * @param vmm_iommu_attr 属性编号（enum vmm_iommu_attr）；函数声明中该
 *        形参未命名
 * @param data 输出缓冲区，类型由属性决定，必须非 NULL
 * @return 成功返回 0；属性不受支持或缺少转发回调时返回 VMM_ERR_INVALID；
 *         缺少 domain_get_windows 回调时返回 VMM_ERR_NODEV；其它返回值
 *         来自底层回调
 */
int vmm_iommu_domain_get_attr(vmm_iommu_domain_t *domain, enum vmm_iommu_attr, void *data);

/**
 * @brief 设置 IOMMU 域属性
 *
 * WINDOWS 属性由核心通过 domain_set_windows 回调处理，其它属性转发给
 * domain_set_attr 回调。WINDOWS 属性要求 data 指向 uint32_t 窗口数。
 *
 * @param domain 域，必须非 NULL
 * @param vmm_iommu_attr 属性编号（enum vmm_iommu_attr）；函数声明中该
 *        形参未命名
 * @param data 输入数据，类型由属性决定，必须非 NULL
 * @return 成功返回 0；属性不受支持或缺少转发回调时返回 VMM_ERR_INVALID；
 *         缺少 domain_set_windows 回调时返回 VMM_ERR_NODEV；其它返回值
 *         来自底层回调
 */
int vmm_iommu_domain_set_attr(vmm_iommu_domain_t *domain, enum vmm_iommu_attr, void *data);

/* =============== IOMMU Misc APIs =============== */

/**
 * @brief 设置总线的 IOMMU 操作集
 *
 * 保存操作集，注册总线事件通知器，并将总线上已有设备加入 IOMMU 分组；
 * 总线已设置过 IOMMU 时返回 VMM_ERR_BUSY。
 *
 * @param bus 目标总线，必须非 NULL
 * @param ops 要注册的 IOMMU 操作集，必须非 NULL
 * @return 成功返回 VMM_OK；总线已有 IOMMU 返回 VMM_ERR_BUSY。总线初始化
 *         过程中的错误不会向上传播
 */
int vmm_bus_set_iommu(vmm_bus_t *bus, vmm_iommu_ops_t *ops);

/**
 * @brief 检查总线是否设置了 IOMMU
 *
 * @param bus 总线，必须非 NULL
 * @return 总线 IOMMU 操作集非 NULL 时返回 TRUE，否则返回 FALSE
 */
bool vmm_iommu_present(vmm_bus_t *bus);

/**
 * @brief 检查总线 IOMMU 是否具备指定能力
 *
 * @param bus 总线，必须非 NULL
 * @param cap 待查询的能力编号
 * @return 总线未设置 IOMMU、未提供 capable 回调或该能力不支持时返回
 *         FALSE，否则返回 capable 回调的结果
 */
bool vmm_iommu_capable(vmm_bus_t *bus, enum vmm_iommu_cap cap);

/**
 * @brief 初始化 IOMMU 框架
 *
 * 注册 "iommu" 设备类，并遍历设备树中与 IOMMU 节点 ID 表匹配的节点，
 * 调用对应的初始化回调。
 *
 * @return 成功返回 VMM_OK；设备类注册失败时返回其错误码
 */
int __init vmm_iommu_init(void);

#endif
