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
 * @file vmm_guest_address_space.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 客户机地址空间接口
 *
 * @details 管理客户机物理地址空间中的内存区域和 I/O 区域，维护按
 *          客户机物理地址索引的红黑树和探测链表，并提供区域查找、
 *          映射遍历、内存读写以及区域增删接口。
 */
#ifndef _VMM_GUEST_ADDRESS_SPACE_H__
#define _VMM_GUEST_ADDRESS_SPACE_H__

#include <vmm_manager.h>
#include <vmm_notifier.h>

/** @name 客户机地址空间通知事件
 * @{
 */
#define VMM_GUEST_ADDRESS_SPACE_EVENT_INIT   0x01 /**< 地址空间初始化完成 */
#define VMM_GUEST_ADDRESS_SPACE_EVENT_DEINIT 0x02 /**< 地址空间即将反初始化（此时区域仍然有效） */
#define VMM_GUEST_ADDRESS_SPACE_EVENT_RESET  0x03 /**< 地址空间已复位 */

/** @} */

/**
 * @brief 客户机地址空间事件
 *
 * 作为阻塞通知器回调的事件数据传递。
 */
struct vmm_guest_address_space_event {
    struct vmm_guest *guest; /**< 事件相关的客户机 */
    void             *data;  /**< 事件附带的数据（当前所有通知均置为 NULL） */
};

/**
 * @brief 注册客户机地址空间通知器客户端
 *
 * @param nb 要注册的通知器块
 * @return VMM_OK 表示成功；其它为通知器注册错误码
 */
int vmm_guest_address_space_register_client(vmm_notifier_block_t *nb);

/**
 * @brief 注销客户机地址空间通知器客户端
 *
 * @param nb 要注销的通知器块
 * @return VMM_OK 表示成功；其它为通知器注销错误码
 */
int vmm_guest_address_space_unregister_client(vmm_notifier_block_t *nb);

/**
 * @brief 遍历客户机中匹配指定标志的区域
 *
 * @param guest 客户机指针
 * @param reg_flags 区域标志过滤条件，仅对
 *                  (reg->flags & reg_flags) == reg_flags 的区域调用回调；
 *                  包含 VMM_REGION_IO 时遍历 I/O 区域树，否则遍历内存
 *                  区域树，因此为 0 时只遍历内存区域树中的全部区域
 * @param func 区域回调，参数为客户机、区域和 private
 * @param private 传给回调的私有数据
 *
 * @note 按红黑树后序遍历；调用回调期间不持有区域树读锁。
 */
void vmm_guest_iterate_region(
    struct vmm_guest *guest, uint32_t reg_flags, void (*func)(struct vmm_guest *, struct vmm_region *, void *), void *private);

/**
 * @brief 查找客户机物理地址所属的区域，并按需解析别名
 *
 * @param guest 客户机指针
 * @param guest_physical_addr 客户机物理地址
 * @param reg_flags 要求区域具备的标志
 * @param resolve_alias 为 TRUE 时沿别名链解析到最终的真实或虚拟区域
 * @return 匹配的客户区域指针；未找到或不满足标志条件时返回 NULL
 *
 * @note 地址定位阶段忽略 VMM_REGION_MANIFEST_MASK 中的位，别名解析
 *       完成后再检查 reg_flags 中的清单类型位。
 */
struct vmm_region *vmm_guest_find_region(struct vmm_guest *guest, physical_addr_t guest_physical_addr, uint32_t reg_flags, bool resolve_alias);

/**
 * @brief 获取客户机物理地址对应的主机物理地址和可用长度
 *
 * @param guest 客户机指针
 * @param reg 客户机物理地址所属的区域
 * @param guest_physical_addr 客户机物理地址，必须位于 reg 范围内
 * @param hphys_addr 返回主机物理地址的位置，可为 NULL
 * @param avail_size 返回从该地址到所在映射块末尾的可用字节数，可为 NULL
 *
 * @note 参数无效或地址不在区域内时，两个输出均置为 0。
 */
void vmm_guest_find_mapping(
    struct vmm_guest *guest, struct vmm_region *reg, physical_addr_t guest_physical_addr, physical_addr_t *hphys_addr, physical_size_t *avail_size);

/**
 * @brief 遍历客户机区域内的每个映射块
 *
 * @param guest 客户机指针
 * @param reg 客户机区域指针
 * @param func 映射回调，参数依次为客户机、区域、映射块起始客户机物理
 *             地址、主机物理地址、映射块大小和 private
 * @param private 传给回调的私有数据
 *
 * @note 每个映射块的大小由区域的 map_order 决定，最后一块可能小于
 *       2^map_order。
 */
void vmm_guest_iterate_mapping(
    struct vmm_guest *guest, struct vmm_region *reg,
    void (*func)(
        struct vmm_guest *guest, struct vmm_region *reg, physical_addr_t guest_physical_addr, physical_addr_t hphys_addr, physical_size_t phys_size,
        void *private),
    void *private);

/**
 * @brief 用新的主机物理地址覆盖真实设备区域的映射块
 *
 * @param guest 客户机指针
 * @param reg 客户机区域指针，必须是 VMM_REGION_REAL 且为设备区域
 * @param guest_physical_addr 要覆盖的客户机物理地址
 * @param hphys_addr 新的主机物理地址
 * @return VMM_OK 表示成功；参数为空、区域类型不符或地址不在区域内
 *         时返回 VMM_ERR_INVALID
 */
int vmm_guest_overwrite_real_device_mapping(
    struct vmm_guest *guest, struct vmm_region *reg, physical_addr_t guest_physical_addr, physical_addr_t hphys_addr);

/**
 * @brief 从客户机物理内存读取数据，可跨区域
 *
 * @param guest 客户机指针
 * @param guest_physical_addr 起始客户机物理地址
 * @param dst 接收数据的缓冲区
 * @param len 请求读取的字节数
 * @param cacheable 是否按可缓存方式访问
 * @return 实际读取的字节数；参数为空、没有更多可读区域或底层读取
 *         失败时可能小于 len
 *
 * @note 只访问 REAL|MEMORY 区域并解析别名，按映射块分段读取。
 */
uint32_t vmm_guest_memory_read(struct vmm_guest *guest, physical_addr_t guest_physical_addr, void *dst, uint32_t len, bool cacheable);

/**
 * @brief 向客户机物理内存写入数据，可跨区域
 *
 * @param guest 客户机指针
 * @param guest_physical_addr 起始客户机物理地址
 * @param src 待写入数据的源缓冲区
 * @param len 请求写入的字节数
 * @param cacheable 是否按可缓存方式访问
 * @return 实际写入的字节数；参数为空、没有更多可写区域或底层写入
 *         失败时可能小于 len
 *
 * @note 只访问 REAL|MEMORY 区域并解析别名，按映射块分段写入。
 */
uint32_t vmm_guest_memory_write(struct vmm_guest *guest, physical_addr_t guest_physical_addr, void *src, uint32_t len, bool cacheable);

/**
 * @brief 将客户机物理地址解析为主机物理地址
 *
 * @param guest 客户机指针
 * @param guest_physical_addr 客户机物理地址
 * @param gphys_size 请求解析的最大字节数
 * @param hphys_addr 返回主机物理地址的位置，不能为空
 * @param phys_size 返回实际可映射的字节数，可为 NULL
 * @param reg_flags 返回最终区域的标志，可为 NULL
 * @return VMM_OK 表示成功；guest 或 hphys_addr 为空、或找不到内存
 *         区域时返回 VMM_ERR_FAIL
 *
 * @note 会沿别名链解析地址；返回长度不超过 gphys_size。
 */
int vmm_guest_physical_map(
    struct vmm_guest *guest, physical_addr_t guest_physical_addr, physical_size_t gphys_size, physical_addr_t *hphys_addr, physical_size_t *phys_size,
    uint32_t *reg_flags);

/**
 * @brief 取消客户机物理地址到主机物理地址的映射
 *
 * @param guest 客户机指针（当前未使用）
 * @param guest_physical_addr 客户机物理地址（当前未使用）
 * @param phys_size 物理内存大小（当前未使用）
 * @return 始终返回 VMM_OK
 *
 * @note 客户机区域映射当前是静态的，本函数没有实际动作。
 */
int vmm_guest_physical_unmap(struct vmm_guest *guest, physical_addr_t guest_physical_addr, physical_size_t phys_size);

/**
 * @brief 从已有设备树节点添加客户机区域
 *
 * @param guest 客户机指针
 * @param node 描述区域的设备树节点
 * @param rprivate 区域私有数据
 * @return VMM_OK 表示成功；其它为区域校验或资源分配错误码
 *
 * @note 添加后区域会标记 VMM_REGION_IS_DYNAMIC。当前未校验 node 是否
 *       位于客户机地址空间节点之下。
 */
int vmm_guest_add_region_from_node(struct vmm_guest *guest, vmm_device_tree_node_t *node, void *rprivate);

/**
 * @brief 创建区域节点并添加到客户机地址空间
 *
 * @param guest 客户机指针
 * @param parent 新区域节点的父设备树节点
 * @param name 新区域节点名称
 * @param device_type 设备类型字符串（ram、rom、device 及其变体）
 * @param mainfest_type 清单类型字符串（real、virtual 或 alias）
 * @param address_type 地址类型字符串（memory 或 io）
 * @param compatible 兼容字符串，可为 NULL
 * @param compatible_len compatible 的长度（字节）
 * @param guest_physical_addr 客户机物理地址
 * @param alias_physical_addr 别名物理地址，仅在 alias 清单类型下使用
 * @param phys_size 区域大小（字节）
 * @param align_order 区域对齐阶
 * @param hphys_addr 主机物理地址，仅在 real 清单类型下使用
 * @param rprivate 区域私有数据
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示参数或设备树操作
 *         失败；其它为区域添加错误码
 *
 * @note 成功后区域标记 VMM_REGION_IS_DYNAMIC；任何一步失败都会删除
 *       已创建的区域节点。
 */
int vmm_guest_add_region(
    struct vmm_guest *guest, vmm_device_tree_node_t *parent, const char *name, const char *device_type, const char *mainfest_type,
    const char *address_type, const char *compatible, uint32_t compatible_len, physical_addr_t guest_physical_addr,
    physical_addr_t alias_physical_addr, physical_size_t phys_size, uint32_t align_order, physical_addr_t hphys_addr, void *rprivate);

/**
 * @brief 获取客户机区域的私有指针
 *
 * @param reg 客户机区域指针
 * @return 私有指针；reg 为空时返回 NULL
 */
static inline void *vmm_guest_get_region_private(struct vmm_region *reg)
{
    return (reg) ? reg->private : NULL;
}

/**
 * @brief 设置客户机区域的私有指针
 *
 * @param reg 客户机区域指针；为空时不做任何操作
 * @param rprivate 要设置的私有指针
 */
static inline void vmm_guest_set_region_private(struct vmm_region *reg, void *rprivate)
{
    if (reg) {
        reg->private = rprivate;
    }
}

/**
 * @brief 删除客户机地址空间中的动态区域
 *
 * @param guest 客户机指针
 * @param reg 要删除的客户机区域指针
 * @param del_node 为 TRUE 时同时删除该区域对应的设备树节点
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示参数为空、区域不属于
 *         该客户机或区域不是动态添加的；其它为架构删除回调错误码
 *
 * @note 只有带 VMM_REGION_IS_DYNAMIC 标志的区域才能被删除。
 */
int vmm_guest_del_region(struct vmm_guest *guest, struct vmm_region *reg, bool del_node);

/**
 * @brief 复位客户机地址空间
 *
 * @param guest 客户机指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 guest 为空；其它为设备
 *         仿真上下文复位错误码
 *
 * @note 依次复位 I/O 区域和内存区域中的非别名设备区域，然后发送
 *       VMM_GUEST_ADDRESS_SPACE_EVENT_RESET 通知，最后复位设备仿真
 *       上下文。
 */
int vmm_guest_address_space_reset(struct vmm_guest *guest);

/**
 * @brief 初始化客户机地址空间
 *
 * @param guest 客户机指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 guest 为空或地址空间
 *         设备树节点不存在；VMM_ERR_INVALID 表示地址空间已经初始化；
 *         其它为设备仿真或区域添加错误码
 *
 * @note 查找客户机节点下的 addr_space 子节点，初始化区域树、探测
 *       链表和设备仿真上下文，然后逐个添加子区域并发送
 *       VMM_GUEST_ADDRESS_SPACE_EVENT_INIT 通知。
 */
int vmm_guest_address_space_init(struct vmm_guest *guest);

/**
 * @brief 反初始化客户机地址空间
 *
 * @param guest 客户机指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 guest 为空；其它为设备
 *         仿真上下文反初始化错误码
 *
 * @note 先发送 VMM_GUEST_ADDRESS_SPACE_EVENT_DEINIT 通知（此时区域仍然
 *       有效），再按探测链表的逆序删除所有区域、反初始化设备仿真
 *       上下文并释放地址空间设备树节点引用。
 */
int vmm_guest_address_space_deinit(struct vmm_guest *guest);

#endif
