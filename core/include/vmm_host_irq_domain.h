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
 * @file vmm_host_irq_domain.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 主机中断域支持
 *
 * @details 中断域把设备树中的中断描述符映射为主机中断号，维护域内
 *          硬件中断号的分配位图，并向驱动提供 map/unmap/xlate/alloc/free
 *          回调，功能与 Linux 的 IRQ domain 类似。
 */

#ifndef _VMM_HOST_IRQDOMAIN_H__
#define _VMM_HOST_IRQDOMAIN_H__

#include <libs/list.h>
#include <vmm_device_tree.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

struct vmm_char_device;
struct vmm_host_irq_domain;
typedef struct vmm_char_device vmm_char_device_t;

/**
 * @brief 主机中断域操作集
 *
 * 这些回调由中断控制器驱动提供，在解析、创建或销毁映射以及分配、
 * 释放中断时被调用；驱动可借此维护内部数据结构，并在 map 回调返回前
 * 完成中断描述符的设置。
 */
struct vmm_host_irq_domain_ops {
    /**
     * @brief 匹配中断控制器设备节点
     *
     * 参数为中断域 d 和设备树节点 node；匹配时返回非 0，否则返回 0。
     */
    int (*match)(struct vmm_host_irq_domain *d, vmm_device_tree_node_t *node);
    /**
     * @brief 建立中断映射
     *
     * 参数为中断域 d、主机中断号 hirq 和域内硬件中断号 hw_irq_num；
     * 每个映射只调用一次，返回 0 表示成功，负值为错误码。
     */
    int (*map)(struct vmm_host_irq_domain *d, uint32_t hirq, uint32_t hw_irq_num);
    /**
     * @brief 销毁中断映射
     *
     * 参数为中断域 d 和主机中断号 hirq。
     */
    void (*unmap)(struct vmm_host_irq_domain *d, uint32_t hirq);
    /**
     * @brief 解析设备树中断描述
     *
     * 参数为中断域 d、使用中断的设备树节点 node、中断描述符数组
     * intspec 及其单元格数 intsize；out_hw_irq 和 out_type 分别返回
     * 域内硬件中断号和触发类型。返回 0 表示成功，负值为错误码。
     */
    int (*xlate)(
        struct vmm_host_irq_domain *d, vmm_device_tree_node_t *node, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq,
        uint32_t *out_type);
    /**
     * @brief 分配连续的域内硬件中断
     *
     * 参数为中断域 d、中断数量 nr_irqs 和驱动私有参数 arg；
     * 成功返回起始硬件中断号，失败返回负错误码。
     */
    int (*alloc)(struct vmm_host_irq_domain *d, uint32_t nr_irqs, void *arg);
    /**
     * @brief 释放连续的域内硬件中断
     *
     * 参数为中断域 d、起始硬件中断号 hw_irq_num 和中断数量 nr_irqs。
     */
    void (*free)(struct vmm_host_irq_domain *d, uint32_t hw_irq_num, uint32_t nr_irqs);
};

/**
 * @brief 主机中断域
 *
 * 描述一段连续的主机中断号范围及其操作集和分配位图。
 */
struct vmm_host_irq_domain {
    double_list_t                         head;            /**< 全局中断域链表节点 */
    bool                                  uses_extend_irq; /**< 是否使用扩展中断号空间（创建时 base < 0 为 TRUE） */
    uint32_t                              base;            /**< 域内首个主机中断号 */
    uint32_t                              count;           /**< 域内中断数量 */
    uint32_t                              end;             /**< 域结束主机中断号（不含，等于 base + count） */
    const struct vmm_host_irq_domain_ops *ops;             /**< 中断域操作集 */
    vmm_device_tree_node_t               *of_node;         /**< 关联的中断控制器设备树节点（持有引用，可为 NULL） */
    void                                 *host_data;       /**< 控制器私有数据，中断域核心不访问 */
    vmm_spinlock_t                        bmap_lock;       /**< 保护域内中断分配位图的自旋锁 */
    uint64_t                             *bmap;            /**< 域内硬件中断号分配位图 */
};

/**
 * @brief 将主机中断号转换为域内硬件中断号
 *
 * @param domain 中断域指针
 * @param hirq 主机中断号
 * @return 成功返回域内硬件中断号（hirq - domain->base）；domain 为空
 *         返回 VMM_ERR_INVALID；hirq 不在域范围内返回 VMM_ERR_NOTAVAIL
 *
 * @note 返回 0 是合法的硬件中断号，调用者应通过返回值是否小于 0
 *       判断失败。
 */
int vmm_host_irq_domain_to_hw_irq(struct vmm_host_irq_domain *domain, uint32_t hirq);

/**
 * @brief 将域内硬件中断号转换为主机中断号
 *
 * @param domain 中断域指针
 * @param hw_irq_num 域内硬件中断号
 * @return 成功返回主机中断号（domain->base + hw_irq_num）；domain 为空
 *         返回 VMM_ERR_INVALID；hw_irq_num 超出域范围返回 VMM_ERR_RANGE
 */
int vmm_host_irq_domain_to_hirq(struct vmm_host_irq_domain *domain, uint32_t hw_irq_num);

/**
 * @brief 查找域内硬件中断号已建立的主机中断映射
 *
 * @param domain 中断域指针
 * @param hw_irq_num 域内硬件中断号
 * @return 已建立映射时返回对应的主机中断号；domain 为空返回
 *         VMM_ERR_INVALID；hw_irq_num 超出域范围返回 VMM_ERR_RANGE；
 *         尚未建立映射返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_domain_find_mapping(struct vmm_host_irq_domain *domain, uint32_t hw_irq_num);

/**
 * @brief 按匹配回调查找首个匹配的主机中断域
 *
 * @param data 传给匹配回调的私有数据
 * @param fn 匹配回调，参数为中断域和 data，返回非 0 表示匹配
 * @return 匹配的中断域指针；未找到返回 NULL
 */
struct vmm_host_irq_domain *vmm_host_irq_domain_match(void *data, int (*fn)(struct vmm_host_irq_domain *, void *));

/**
 * @brief 通过字符设备输出所有主机中断域的调试信息
 *
 * @param cdev 用于输出的字符设备指针
 */
void vmm_host_irq_domain_debug_dump(vmm_char_device_t *cdev);

/**
 * @brief 获取指定主机中断所属的中断域
 *
 * @param hirq 主机中断号
 * @return 中断域指针；没有中断域覆盖该中断号时返回 NULL
 */
struct vmm_host_irq_domain *vmm_host_irq_domain_get(uint32_t hirq);

/**
 * @brief 为域内硬件中断号创建主机中断映射
 *
 * @param domain 中断域指针
 * @param hw_irq_num 域内硬件中断号
 * @return 成功返回对应的主机中断号；该硬件中断号已建立映射时直接
 *         返回主机中断号；domain 为空或 hw_irq_num 越界返回
 *         VMM_ERR_NOTAVAIL；其它为 map 回调或底层映射错误码
 */
int vmm_host_irq_domain_create_mapping(struct vmm_host_irq_domain *domain, uint32_t hw_irq_num);

/**
 * @brief 释放主机中断号对应的中断映射
 *
 * @param hirq 主机中断号
 *
 * @note 找不到所属中断域或该中断未建立映射时直接返回。
 */
void vmm_host_irq_domain_dispose_mapping(uint32_t hirq);

/**
 * @brief 在中断域中分配一段连续中断并建立映射
 *
 * @param domain 中断域指针
 * @param irq_count 请求的中断数量，必须大于 0 且不超过域内中断数
 * @param arg 传给 ops->alloc 回调的私有参数
 * @return 成功返回分配到的首个主机中断号；参数非法返回
 *         VMM_ERR_INVALID；无满足要求的连续空闲中断时返回
 *         VMM_ERR_NOENT；其它为回调或映射错误码
 *
 * @note 若提供 ops->alloc 回调，由回调返回起始硬件中断号；否则从
 *       位图中查找第一段连续空闲的硬件中断号。
 */
int vmm_host_irq_domain_alloc(struct vmm_host_irq_domain *domain, uint32_t irq_count, void *arg);

/**
 * @brief 释放中断域中一段连续中断的映射
 *
 * @param domain 中断域指针
 * @param hirq 起始主机中断号
 * @param irq_count 中断数量
 *
 * @note 参数为空或 [hirq, hirq + irq_count) 超出域范围时直接返回。
 */
void vmm_host_irq_domain_free(struct vmm_host_irq_domain *domain, uint32_t hirq, uint32_t irq_count);

/**
 * @brief 将设备树中断描述转换为主机中断号
 *
 * @param domain 中断域指针
 * @param intspec 中断描述符数组
 * @param intsize 描述符单元格数
 * @param out_hw_irq 返回域内硬件中断号
 * @param out_type 返回中断触发类型
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示参数为空；其它为
 *         ops->xlate 回调返回的错误码
 *
 * @note 中断域未提供 xlate 回调时，直接把 intspec[0] 作为硬件中断号，
 *       且不修改 out_type。
 */
int vmm_host_irq_domain_xlate(
    struct vmm_host_irq_domain *domain, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq, uint32_t *out_type);

/**
 * @brief 单单元格格式的通用 xlate 回调
 *
 * @param domain 中断域指针（当前未使用）
 * @param node 设备树节点（当前未使用）
 * @param intspec 中断描述符数组
 * @param intsize 描述符单元格数，必须为 1
 * @param out_hw_irq 返回 intspec[0] 作为硬件中断号
 * @param out_type 返回 VMM_IRQ_TYPE_NONE
 * @return VMM_OK 表示成功；intsize 不为 1 时触发 WARN_ON 并返回
 *         VMM_ERR_INVALID
 */
int vmm_host_irq_domain_xlate_onecell(
    struct vmm_host_irq_domain *domain, vmm_device_tree_node_t *node, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq,
    uint32_t *out_type);

/**
 * @brief 双单元格格式的通用 xlate 回调
 *
 * @param domain 中断域指针（当前未使用）
 * @param node 设备树节点（当前未使用）
 * @param intspec 中断描述符数组，intspec[0] 为硬件中断号，
 *                intspec[1] 为触发类型
 * @param intsize 描述符单元格数，必须为 2
 * @param out_hw_irq 返回 intspec[0] 作为硬件中断号
 * @param out_type 返回 intspec[1] 与 VMM_IRQ_TYPE_SENSE_MASK 相与后的
 *                 触发类型
 * @return VMM_OK 表示成功；intsize 不为 2 时触发 WARN_ON 并返回
 *         VMM_ERR_INVALID
 */
int vmm_host_irq_domain_xlate_twocells(
    struct vmm_host_irq_domain *domain, vmm_device_tree_node_t *node, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq,
    uint32_t *out_type);

/**
 * @brief 分配并注册一个新的主机中断域
 *
 * @param of_node 中断控制器对应的设备树节点，可为 NULL（函数会增加
 *                节点引用）
 * @param base 起始主机中断号；小于 0 表示从扩展中断号空间动态分配
 * @param size 该中断域中的中断数量，必须大于 0
 * @param ops 中断域操作集，必须非空
 * @param host_data 控制器私有数据指针
 * @return 新建的中断域指针；参数非法、中断号范围冲突或内存分配失败
 *         时返回 NULL
 *
 * @note base 不小于 0 时，[base, base + size) 必须位于
 *       CONFIG_HOST_IRQ_COUNT 范围内；函数仅检查起始和末尾中断号是否
 *       已被现有中断域覆盖。
 */
struct vmm_host_irq_domain *vmm_host_irq_domain_add(
    vmm_device_tree_node_t *of_node, int base, uint32_t size, const struct vmm_host_irq_domain_ops *ops, void *host_data);

/**
 * @brief 从系统中移除主机中断域
 *
 * @param domain 要移除的中断域指针；为空时直接返回
 *
 * @note 移除前会释放该域范围内的扩展中断映射、动态分配的扩展中断号
 *       区间以及设备树节点引用。
 */
void vmm_host_irq_domain_remove(struct vmm_host_irq_domain *domain);

/**
 * @brief 初始化主机中断域子系统
 *
 * @return 始终返回 VMM_OK
 */
int vmm_host_irq_domain_init(void);

/** @brief 预留的通用中断域操作集（当前未启用任何回调） */
extern const struct vmm_host_irq_domain_ops irq_domain_ops;

#endif /* _VMM_HOST_IRQDOMAIN_H__ */
