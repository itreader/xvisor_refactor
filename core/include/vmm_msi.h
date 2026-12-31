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
 * @file vmm_msi.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 主机 MSI 框架通用接口
 *
 * @details 定义 MSI 消息、MSI 描述符、MSI 域及其回调操作集，并提供
 *          MSI 描述符分配、MSI 域创建/销毁/查找、中断分配/释放以及
 *          平台 MSI 域的封装接口。
 */

#ifndef __VMM_MSI_H__
#define __VMM_MSI_H__

#include <libs/list.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_types.h>
#include <vmm_host_irq.h>

/**
 * @brief MSI 中断消息
 *
 * @details 描述一次 MSI/MSI-X 写操作使用的目标地址与数据。
 */
struct vmm_msi_msg {
    uint32_t address_lo; /**< 消息地址低 32 位 */
    uint32_t address_hi; /**< 消息地址高 32 位（32 位地址时为 0） */
    uint32_t data;       /**< 消息数据（PCI MSI 有效 16 位，MSI-X 为 32 位） */
};

/**
 * @brief 平台设备专有的 MSI 描述符数据
 */
struct vmm_platform_msi_descriptor {
    struct vmm_platform_msi_priv_data *msi_priv_data; /**< 平台 MSI 私有数据指针 */
    uint16_t                           msi_index;     /**< 该描述符在设备 MSI 描述符列表中的索引 */
};

vmm_host_irq_t;
struct vmm_msi_domain;
typedef struct vmm_msi_domain vmm_msi_domain_t;

/**
 * @brief MSI 中断描述符
 *
 * @details 前半部分为与设备/总线类型无关的公共字段；匿名联合体按 MSI 域
 *          类型存放 PCI MSI/MSI-X 或平台设备专有的数据。
 */
struct vmm_msi_descriptor {
    /* 与设备/总线类型无关的公共字段 */
    double_list_t      list;      /**< 挂入设备 MSI 描述符链表的节点 */
    uint32_t           hirq;      /**< 分配到的首个主机中断号（0 表示尚未分配） */
    uint32_t           nvec_used; /**< 该描述符实际使用的向量数 */
    uint32_t           msi_index; /**< MSI 描述符索引（平台 MSI 用作设备内索引） */
    vmm_device_t      *dev;       /**< 使用该描述符的设备 */
    vmm_msi_domain_t  *domain;    /**< 使用该描述符的 MSI 域 */
    struct vmm_msi_msg msg;       /**< 缓存的 MSI 消息（分配时写入，释放时清零） */

    union {
        /* PCI MSI/MSI-X 专有数据 */
        struct {
            uint32_t masked;            /**< 掩码位 */

            struct {
                uint8_t  is_msix   : 1; /**< 是否为 MSI-X */
                uint8_t  multiple  : 3; /**< 已分配消息数的 log2 值 */
                uint8_t  multi_cap : 3; /**< 支持消息数的 log2 值 */
                uint8_t  maskbit   : 1; /**< 是否支持 Mask-Pending 位 */
                uint8_t  is_64     : 1; /**< 地址宽度（0=32 位，1=64 位） */
                uint16_t entry_nr;      /**< 该描述符对应的 MSI-X 表项编号 */
                unsigned default_irq;   /**< 默认预分配的非 MSI 中断号 */
            } msi_attrib;               /**< MSI 属性 */

            union {
                uint8_t mask_pos;       /**< MSI 掩码位在配置空间中的位置 */
                void   *mask_base;      /**< MSI-X 掩码表基地址指针 */
            };
        };

        /* 按域类型区分的专有数据：非 PCI 设备在此添加自定义数据结构 */
        struct vmm_platform_msi_descriptor platform; /**< 平台设备 MSI 描述数据 */
    };
};

/** @brief 架构可提供的 MSI 分配暂存数据个数（默认 2 个） */
#ifndef NUM_MSI_ALLOC_SCRATCHPAD_REGS
#define NUM_MSI_ALLOC_SCRATCHPAD_REGS 2
#endif

/**
 * @brief MSI 中断分配信息
 *
 * @details 由 MSI 核心在分配过程中构造，作为参数传给域操作集回调；
 *          scratchpad 的元素个数可由架构通过定义
 *          NUM_MSI_ALLOC_SCRATCHPAD_REGS 覆盖（默认 2）。
 */
typedef struct vmm_msi_alloc_info {
    struct vmm_msi_descriptor *desc;             /**< 当前正在处理的 MSI 描述符指针 */
    uint32_t                   hw_irq_num;       /**< 对应的硬件中断号 */

    union {
        uint64_t ul;                             /**< 以 64 位整数形式保存的暂存值 */
        void    *ptr;                            /**< 以指针形式保存的暂存值 */
    } scratchpad[NUM_MSI_ALLOC_SCRATCHPAD_REGS]; /**< 供域回调使用的暂存数据数组 */
} vmm_msi_alloc_info_t;

/** @name MSI 描述符链表辅助宏
 * @{
 */
/** @brief 获取 MSI 描述符所属设备 */
#define msi_desc_to_dev(desc)         ((desc)->dev)
/** @brief 获取设备的 MSI 描述符链表头 */
#define dev_to_msi_list(dev)          (&(dev)->msi_list)
/** @brief 获取设备 MSI 描述符链表中的第一个描述符 */
#define first_msi_entry(dev)          list_first_entry(dev_to_msi_list((dev)), struct vmm_msi_descriptor, list)
/** @brief 遍历设备的全部 MSI 描述符 */
#define for_each_msi_entry(desc, dev) list_for_each_entry((desc), dev_to_msi_list((dev)), list)
/** @} */

/**
 * @brief 写入 MSI 消息的回调类型
 *
 * 参数为 MSI 描述符和待写入的消息；平台 MSI 域保存该回调并在
 * 写消息时转发调用。
 */
typedef void (*vmm_irq_write_msi_msg_t)(struct vmm_msi_descriptor *desc, struct vmm_msi_msg *msg);

/**
 * @brief MSI 域回调操作集
 *
 * @details 由具体 MSI 域实现提供，MSI 核心在域创建、中断分配和释放
 *          过程中调用；未实现的可选回调可由默认实现补齐。
 */
struct vmm_msi_domain_ops {
    int (*msi_init)(
        vmm_msi_domain_t *domain, uint32_t hirq, uint32_t hw_irq_num,
        vmm_msi_alloc_info_t *arg); /**< 初始化单个 MSI 中断（参数为域、主机中断号、硬件中断号与分配信息）；返回 0 表示成功 */
    void (*msi_free)(vmm_msi_domain_t *domain, uint32_t hirq);     /**< 释放单个 MSI 中断（参数为域与主机中断号） */
    int (*msi_check)(vmm_msi_domain_t *domain, vmm_device_t *dev); /**< 校验设备能否使用该域；返回 0 表示允许 */
    int (*msi_prepare)(
        vmm_msi_domain_t *domain, vmm_device_t *dev, int nvec,
        vmm_msi_alloc_info_t *arg);                            /**< 为设备准备中断分配（arg 为输出参数）；返回 0 表示成功 */
    void (*msi_finish)(vmm_msi_alloc_info_t *arg, int retval); /**< 分配流程结束回调（参数为分配信息与最终错误码），默认实现为空操作 */
    void (*set_desc)(vmm_msi_alloc_info_t *arg, struct vmm_msi_descriptor *desc); /**< 设置当前正在处理的 MSI 描述符 */
    int (*handle_error)(vmm_msi_domain_t *domain, struct vmm_msi_descriptor *desc, int error); /**< 分配失败时的错误处理回调，返回转换后的错误码 */
    void (*msi_write_msg)(
        vmm_msi_domain_t *domain, struct vmm_msi_descriptor *desc, uint32_t hirq, uint32_t hw_irq_num,
        struct vmm_msi_msg *msg);                                                              /**< 将 MSI 消息写入硬件 */
};

/**
 * @brief MSI 域类型
 */
enum vmm_msi_domain_types {
    VMM_MSI_DOMAIN_UNKNOWN = 0, /**< 未知/无效类型 */
    VMM_MSI_DOMAIN_PLATFORM,    /**< 平台设备 MSI 域 */
    VMM_MSI_DOMAIN_PCI,         /**< PCI MSI/MSI-X 域 */
    VMM_MSI_DOMAIN_MAX,         /**< 类型数量上限（非有效类型） */
};

/** @name MSI 域标志
 * @{
 */
enum {
    VMM_MSI_FLAG_USE_DEF_DOM_OPS = (1 << 0), /**< 用默认实现补齐域操作集中未提供的回调 */
    VMM_MSI_FLAG_MULTI_PCI_MSI   = (1 << 1), /**< 域支持多个 PCI MSI 中断 */
    VMM_MSI_FLAG_PCI_MSIX        = (1 << 2), /**< 域支持 PCI MSI-X 中断 */
};

/** @} */

/**
 * @brief MSI 域
 *
 * @details 由 vmm_msi_create_domain() 创建并加入全局 MSI 域链表，
 *          销毁时从链表移除并释放对固件节点的引用。
 */
struct vmm_msi_domain {
    double_list_t               head;   /**< 全局 MSI 域链表节点 */
    enum vmm_msi_domain_types   type;   /**< MSI 域类型 */
    vmm_device_tree_node_t     *fwnode; /**< 关联的固件设备树节点（域持有其引用） */
    struct vmm_msi_domain_ops  *ops;    /**< MSI 域操作集 */
    struct vmm_host_irq_domain *parent; /**< 父级主机中断域，用于分配主机中断号 */
    uint64_t                    flags;  /**< VMM_MSI_FLAG_* 标志位 */
    void                       *data;   /**< 域私有数据 */
};

/**
 * @brief 为设备分配一个 MSI 描述符
 *
 * @details 分配并清零描述符，初始化其链表节点并把 dev 字段指向设备。
 *
 * @param dev 申请 MSI 描述符的设备指针
 * @return 分配成功的描述符指针；内存不足时返回 NULL
 */
struct vmm_msi_descriptor *vmm_alloc_msi_entry(vmm_device_t *dev);

/**
 * @brief 释放 MSI 描述符
 *
 * @param entry 待释放的 MSI 描述符指针
 */
void vmm_free_msi_entry(struct vmm_msi_descriptor *entry);

/**
 * @brief 创建 MSI 域
 *
 * @details 域创建后加入全局 MSI 域链表，并持有 fwnode 的引用；
 *          同一 fwnode 与类型组合只允许存在一个域。置位
 *          VMM_MSI_FLAG_USE_DEF_DOM_OPS 时，未提供的回调会用默认实现补齐。
 *
 * @param type MSI 域类型
 * @param fwnode 固件设备树节点指针
 * @param ops MSI 域操作集指针（不能为 NULL）
 * @param parent 父级主机中断域
 * @param flags MSI 域标志位
 * @param data 域私有数据
 * @return 创建成功的 MSI 域指针；参数非法、类型越界、内存不足或
 *         同 fwnode/类型的域已存在时返回 NULL
 */
vmm_msi_domain_t *vmm_msi_create_domain(
    enum vmm_msi_domain_types type, vmm_device_tree_node_t *fwnode, struct vmm_msi_domain_ops *ops, struct vmm_host_irq_domain *parent,
    uint64_t flags, void *data);

/**
 * @brief 销毁 MSI 域
 *
 * @details 从全局链表移除域、解除对固件节点的引用并释放域内存；
 *          域不在链表中时直接返回。
 *
 * @param domain 待销毁的 MSI 域指针
 */
void vmm_msi_destroy_domain(vmm_msi_domain_t *domain);

/**
 * @brief 获取 MSI 域的私有数据
 *
 * @param domain MSI 域指针
 * @return 域私有数据指针；domain 为 NULL 时返回 NULL
 */
static inline void *vmm_msi_domain_data(vmm_msi_domain_t *domain)
{
    return (domain) ? domain->data : NULL;
}

/**
 * @brief 查找 MSI 域
 *
 * @param fwnode 固件设备树节点指针
 * @param type MSI 域类型
 * @return 匹配的 MSI 域指针；fwnode 为 NULL 或未找到时返回 NULL
 */
vmm_msi_domain_t *vmm_msi_find_domain(vmm_device_tree_node_t *fwnode, enum vmm_msi_domain_types type);

/**
 * @brief 向 MSI 域写入指定中断的消息
 *
 * @details 根据主机中断号重新组装 MSI 消息并调用域的 msi_write_msg
 *          回调写入硬件；中断未关联描述符或域时直接返回。
 *
 * @param irq 主机中断描述符指针
 */
void vmm_msi_domain_write_msg(vmm_host_irq_t *irq);

/**
 * @brief 为设备在 MSI 域中分配中断
 *
 * @details 依次调用 msi_check、msi_prepare，再为设备的每个 MSI 描述符
 *          分配主机中断并调用 msi_init；全部成功后写入 MSI 消息。
 *
 * @param domain MSI 域指针
 * @param dev 需要分配中断的设备指针
 * @param nvec 请求的中断向量数量
 * @return VMM_OK 表示成功；否则返回 msi_check/msi_prepare 的错误码、
 *         VMM_ERR_NOSPC（主机中断号耗尽）或 handle_error 转换后的错误码
 */
int vmm_msi_domain_alloc_irqs(vmm_msi_domain_t *domain, vmm_device_t *dev, int nvec);

/**
 * @brief 释放设备在 MSI 域中占用的中断
 *
 * @details 先向硬件写入清零的消息以屏蔽中断，再逐个调用 msi_free 并
 *          释放主机中断；hirq 为 0（未分配）的描述符会被跳过。
 *
 * @param domain MSI 域指针
 * @param dev 设备指针
 */
void vmm_msi_domain_free_irqs(vmm_msi_domain_t *domain, vmm_device_t *dev);

/**
 * @brief 创建平台 MSI 域
 *
 * @details 当 flags 置位 VMM_MSI_FLAG_USE_DEF_DOM_OPS 时，会就地补齐
 *          ops 中未提供的 set_desc 与 msi_write_msg 回调（平台默认实现），
 *          其余缺失回调由 vmm_msi_create_domain() 补齐。
 *
 * @param fwnode 固件设备树节点指针
 * @param ops MSI 域操作集指针（不能为 NULL）
 * @param parent 父级主机中断域
 * @param flags MSI 域标志位
 * @param data 域私有数据
 * @return 创建成功的 MSI 域指针；失败返回 NULL
 */
vmm_msi_domain_t *vmm_platform_msi_create_domain(
    vmm_device_tree_node_t *fwnode, struct vmm_msi_domain_ops *ops, struct vmm_host_irq_domain *parent, uint64_t flags, void *data);

/**
 * @brief 销毁平台 MSI 域
 *
 * @param domain 待销毁的 MSI 域指针
 */
void vmm_platform_msi_destroy_domain(vmm_msi_domain_t *domain);

/**
 * @brief 获取平台 MSI 域的私有数据
 *
 * @param domain MSI 域指针
 * @return 域私有数据指针；domain 为 NULL 时返回 NULL
 */
static inline void *vmm_platform_msi_domain_data(vmm_msi_domain_t *domain)
{
    return vmm_msi_domain_data(domain);
}

/**
 * @brief 在平台 MSI 域中为设备分配中断
 *
 * @details 分配平台 MSI 私有数据和 nvec 个描述符（每个向量一个描述符），
 *          再通过设备的 msi_domain 完成主机中断分配。失败时会回滚已分配
 *          的描述符和私有数据。
 *
 * @param dev 设备指针（其 msi_domain 必须已指向平台 MSI 域，且此前未分配过 MSI）
 * @param nvec 向量数量
 * @param write_msi_msg MSI 消息写入回调
 * @return 0 表示成功；否则返回 VMM_ERR_INVALID、VMM_ERR_BUSY、
 *         VMM_ERR_NOMEM 等错误码
 */
int vmm_platform_msi_domain_alloc_irqs(vmm_device_t *dev, uint32_t nvec, vmm_irq_write_msi_msg_t write_msi_msg);

/**
 * @brief 释放平台 MSI 域中为设备分配的中断
 *
 * @details 释放私有数据（含设备 ID）、主机中断以及设备 MSI 链表中的
 *          全部描述符。
 *
 * @param dev 设备指针
 */
void vmm_platform_msi_domain_free_irqs(vmm_device_t *dev);

#endif /* __VMM_MSI_H__ */
