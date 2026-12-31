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
 * @file vmm_manager.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 客户机与虚拟 CPU 管理器接口
 *
 * @details 定义客户机、虚拟 CPU、客户机地址空间及其区域/映射的数据结构，
 *          并提供客户机与 VCPU 的创建、销毁、状态控制、宿主 CPU 与亲和性
 *          设置、资源管理以及异步操作请求接口。
 */
#ifndef _VMM_MANAGER_H__
#define _VMM_MANAGER_H__

#include <arch_atomic.h>
#include <arch_atomic64.h>
#include <arch_regs.h>
#include <libs/list.h>
#include <libs/red_black_tree.h>
#include <vmm_cpumask.h>
#include <vmm_device_tree.h>
#include <vmm_limits.h>
#include <vmm_share_memory.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/**
 * @brief 客户机内存区域标志
 *
 * 描述区域的地址映射方式（manifest 类型）、地址类型、设备类型以及
 * 主机内存的分配方式。
 */
enum vmm_region_flags {
    VMM_REGION_REAL        = 0x00000001, /**< 真实区域：客户机访问直接映射到主机物理内存 */
    VMM_REGION_VIRTUAL     = 0x00000002, /**< 虚拟区域：客户机访问由设备仿真处理，不建立直接的主机物理映射 */
    VMM_REGION_ALIAS       = 0x00000004, /**< 别名区域：客户机物理地址经 alias_physical_addr 重定向到地址空间中的另一区域 */
    VMM_REGION_MEMORY      = 0x00000008, /**< 内存区域 */
    VMM_REGION_IO          = 0x00000010, /**< I/O 区域 */
    VMM_REGION_CACHEABLE   = 0x00000020, /**< 区域可缓存 */
    VMM_REGION_BUFFERABLE  = 0x00000040, /**< 区域可缓冲 */
    VMM_REGION_READONLY    = 0x00000080, /**< 区域只读 */
    VMM_REGION_IS_RAM      = 0x00000100, /**< RAM 区域 */
    VMM_REGION_IS_ROM      = 0x00000200, /**< ROM 区域 */
    VMM_REGION_IS_DEVICE   = 0x00000400, /**< 设备区域 */
    VMM_REGION_IS_RESERVED = 0x00000800, /**< 保留区域：使用设备树描述的主机物理地址，不由 VMM 分配 */
    VMM_REGION_IS_ALLOCED  = 0x00001000, /**< 区域的主机内存由 VMM 动态分配 */
    VMM_REGION_IS_COLORED  = 0x00002000, /**< 区域的主机内存按缓存着色分配 */
    VMM_REGION_IS_SHARED   = 0x00004000, /**< 区域引用共享内存段 */
    VMM_REGION_IS_DYNAMIC  = 0x00008000, /**< 运行时通过 API 动态添加、可被删除的区域 */
};

/** @brief 区域 manifest 类型位掩码（真实、虚拟、别名三者互斥） */
#define VMM_REGION_MANIFEST_MASK (VMM_REGION_REAL | VMM_REGION_VIRTUAL | VMM_REGION_ALIAS)

/**
 * @brief 区域映射标志
 */
enum vmm_region_mapping_flags {
    VMM_REGION_MAPPING_ISHOSTRAM = 0x00000001, /**< 该映射指向主机 RAM，释放区域时需归还主机内存 */
};

struct vmm_region;
struct vmm_region_mapping;
struct vmm_guest_address_space;
struct vmm_vcpu_irqs;
struct vmm_vcpu;
struct vmm_guest;

typedef struct vmm_vcpu vmm_vcpu_t;

/**
 * @brief 区域映射项
 *
 * 描述客户机区域中一个映射单元（通常为 2^map_order 字节，末尾单元
 * 可能更小）对应的主机物理地址。
 */
struct vmm_region_mapping {
    physical_addr_t hphys_addr; /**< 该映射单元对应的主机物理起始地址 */
    uint32_t        flags;      /**< 映射标志（VMM_REGION_MAPPING_*） */
};

/**
 * @brief 客户机内存/I/O 区域
 *
 * 描述客户机地址空间中一段连续的地址范围，以及该范围到主机物理
 * 地址的映射数组。
 */
struct vmm_region {
    red_black_node_t           head;                   /**< 红黑树节点，挂入地址空间的内存或 I/O 区域树 */
    double_list_t                   phead;                  /**< 探测链表节点，挂入地址空间的内存或 I/O 探测链表 */
    vmm_device_tree_node_t         *node;                   /**< 区域对应的设备树节点 */
    struct vmm_guest_address_space *addr_space;             /**< 所属客户机地址空间 */
    uint32_t                        flags;                  /**< 区域标志（VMM_REGION_*） */
    physical_addr_t                 guest_physical_addr;    /**< 客户机物理起始地址 */
    physical_addr_t                 alias_physical_addr;    /**< 别名区域的客户机物理起始地址（解析时据此重定向到目标区域）；非别名区域等于客户机物理起始地址 */
    physical_size_t                 phys_size;              /**< 区域大小（字节） */
    uint32_t                        first_color;            /**< 缓存着色的起始颜色 */
    uint32_t                        num_colors;             /**< 缓存着色使用的颜色数量 */
    vmm_share_memory_t             *share_memory;           /**< 关联的共享内存段；非共享区域为 NULL */
    uint32_t                        align_order;            /**< 主机物理内存分配的对齐阶（2^align_order 字节） */
    uint32_t                        map_order;              /**< 单个映射项覆盖的大小阶（2^map_order 字节） */
    uint32_t                        maps_count;             /**< 映射项数量 */
    struct vmm_region_mapping      *maps;                   /**< 映射项数组 */
    void                           *device_emulate_private; /**< 设备仿真私有数据 */
    void *private;                                          /**< 调用者私有数据 */
};

/** @name 客户机区域访问宏
 * @{
 */
#define VMM_REGION_NAME(reg)                  ((reg)->node->name) /**< 区域名称（取设备树节点名） */
#define VMM_REGION_GPHYS_START(reg)           ((reg)->guest_physical_addr) /**< 客户机物理起始地址（含） */
#define VMM_REGION_GPHYS_END(reg)             ((reg)->guest_physical_addr + (reg)->phys_size) /**< 客户机物理结束地址（不含） */
#define VMM_REGION_PHYS_SIZE(reg)             ((reg)->phys_size) /**< 区域大小（字节） */
/**
 * @brief 将客户机物理地址换算为别名区域的客户机物理地址
 *
 * @param reg 目标区域
 * @param gphys 落在该区域客户机地址范围内的客户机物理地址
 * @return 换算后的别名客户机物理地址
 */
#define VMM_REGION_GPHYS_TO_APHYS(reg, gphys) ((reg)->alias_physical_addr + ((gphys) - (reg)->guest_physical_addr))
#define VMM_REGION_FLAGS(reg)                 ((reg)->flags) /**< 区域标志 */
#define VMM_REGION_ALIGN_ORDER(reg)           ((reg)->align_order) /**< 分配对齐阶 */
#define VMM_REGION_MAP_ORDER(reg)             ((reg)->map_order) /**< 映射大小阶 */
#define VMM_REGION_MAPS_COUNT(reg)            ((reg)->maps_count) /**< 映射项数量 */

/** @} */

/**
 * @brief 客户机地址空间
 *
 * 管理客户机操作系统可见的内存区域和 I/O 区域，按客户机物理地址
 * 分别维护内存区域树和 I/O 区域树；区域同时挂入对应的探测链表，
 * 在映射建立/销毁时使用。
 */
struct vmm_guest_address_space {
    vmm_device_tree_node_t *node;      /**< 地址空间对应的设备树节点（客户机的 addr_space 子节点） */
    struct vmm_guest       *guest;     /**< 所属客户机 */
    bool                    initialized; /**< 地址空间是否已初始化 */

    vmm_rwlock_t          reg_iotree_lock;  /**< I/O 区域树的读写锁 */
    red_black_root_t reg_iotree;           /**< I/O 区域树根，按客户机物理地址索引 vmm_region */
    double_list_t         reg_ioprobe_list; /**< I/O 区域探测链表 */

    vmm_rwlock_t          reg_memory_tree_lock;  /**< 内存区域树的读写锁 */
    red_black_root_t reg_memtree;                /**< 内存区域树根，按客户机物理地址索引 vmm_region */
    double_list_t         reg_memprobe_list;     /**< 内存区域探测链表 */

    void *device_emulate_private;          /**< 设备仿真上下文 */
};

/**
 * @brief 客户机操作请求
 *
 * 由外部提交、经工作队列异步执行的对客户机的管理操作。
 */
struct vmm_guest_request {
    double_list_t head;                       /**< 请求链表节点 */
    void         *data;                       /**< 请求私有数据，由请求处理函数解释 */
    void (*func)(struct vmm_guest *, void *); /**< 请求处理函数，参数为所属客户机和请求私有数据 */
};

/**
 * @brief 单个虚拟中断的状态
 */
struct vmm_vcpu_irq {
    atomic_t assert; /**< 中断断言状态（DEASSERTED、ASSERTED 或 PENDING） */
    uint64_t reason; /**< 中断触发原因，注入中断时传给体系结构代码 */
};

/**
 * @brief VCPU 的虚拟中断集合
 *
 * 维护一个 VCPU 上所有虚拟中断的状态、执行计数、统计计数以及
 * WFI 休眠上下文。
 */
struct vmm_vcpu_irqs {
    uint32_t             irq_count;       /**< 虚拟中断数量 */
    struct vmm_vcpu_irq *irq;             /**< 虚拟中断状态数组 */
    atomic_t             execute_pending; /**< 待执行虚拟中断的原子计数 */
    atomic64_t           assert_count;    /**< 中断断言累计次数 */
    atomic64_t           execute_count;   /**< 中断执行累计次数 */
    atomic64_t           clear_count;     /**< 中断清除累计次数 */
    atomic64_t           deassert_count;  /**< 中断去断言累计次数 */

    struct {
        vmm_spinlock_t lock;              /**< 保护 WFI 上下文的锁 */
        uint32_t       yield_count;       /**< WFI 让出计数，达到阈值后改用定时器休眠 */
        bool           state;             /**< 是否处于 WFI 休眠状态 */
        void *private;                    /**< WFI 超时定时器事件指针 */
    } wfi;                                /**< WFI 休眠上下文 */
};

/**
 * @brief 客户机
 *
 * 描述一个客户机实例的标识、配置、VCPU 集合、操作请求队列和地址空间。
 */
struct vmm_guest {
    double_list_t head; /**< 客户机链表节点 */

    /* 基本信息 */
    uint32_t                id;                        /**< 客户机全局唯一 ID（管理器数组下标） */
    char                    name[VMM_FIELD_NAME_SIZE]; /**< 客户机名称 */
    vmm_device_tree_node_t *node;                      /**< 客户机对应的设备树节点 */
    bool                    is_big_endian;             /**< 客户机是否为大端 */
    uint32_t                reset_count;               /**< 客户机复位次数 */
    uint64_t                reset_timestamp;           /**< 最近一次复位的时间戳（纳秒） */

    /* 请求队列 */
    vmm_spinlock_t request_lock;           /**< 保护操作请求链表的自旋锁 */
    double_list_t  operation_request_list; /**< 待处理的操作请求链表 */

    /* 属于该客户机的 VCPU 实例 */
    vmm_rwlock_t  vcpu_lock;  /**< 保护 VCPU 链表的读写锁 */
    uint32_t      vcpu_count; /**< 客户机拥有的 VCPU 数量 */
    double_list_t vcpu_list;  /**< 客户机的 VCPU 链表 */

    /* 客户机地址空间 */
    struct vmm_guest_address_space addr_space; /**< 客户机地址空间 */

    /* 体系结构相关上下文 */
    void *arch_private; /**< 体系结构私有上下文 */
};

/**
 * @brief VCPU 运行状态
 */
enum vmm_vcpu_states {
    VMM_VCPU_STATE_UNKNOWN = 0x01, /**< 未知状态：尚未初始化或调度上下文已销毁 */
    VMM_VCPU_STATE_RESET   = 0x02, /**< 复位状态 */
    VMM_VCPU_STATE_READY   = 0x04, /**< 就绪状态：位于就绪队列，可被调度 */
    VMM_VCPU_STATE_RUNNING = 0x08, /**< 运行状态 */
    VMM_VCPU_STATE_PAUSED  = 0x10, /**< 暂停状态 */
    VMM_VCPU_STATE_HALTED  = 0x20  /**< 停止状态 */
};

/** @name VCPU 状态掩码
 * @{
 */
#define VMM_VCPU_STATE_ALLMASK       0xff /**< 所有状态位掩码 */
#define VMM_VCPU_STATE_SAVEABLE      (VMM_VCPU_STATE_RUNNING | VMM_VCPU_STATE_PAUSED | VMM_VCPU_STATE_HALTED) /**< 切换出时可保存 VCPU 现场的状态集合 */
#define VMM_VCPU_STATE_INTERRUPTIBLE (VMM_VCPU_STATE_RUNNING | VMM_VCPU_STATE_READY | VMM_VCPU_STATE_PAUSED) /**< 可接受（注入）虚拟中断的状态集合 */
/** @} */

/** @name VCPU 调度参数默认值
 * @{
 */
#define VMM_VCPU_MIN_PRIORITY        0 /**< 最低优先级 */
#define VMM_VCPU_MAX_PRIORITY        7 /**< 最高优先级 */
#define VMM_VCPU_DEF_PRIORITY        3 /**< 默认优先级 */
#define VMM_VCPU_DEF_TIME_SLICE      (CONFIG_TSLICE_MS * 1000000) /**< 默认时间片（纳秒） */
#define VMM_VCPU_DEF_DEADLINE        (VMM_VCPU_DEF_TIME_SLICE * 10) /**< 默认截止时间（默认时间片的 10 倍） */
#define VMM_VCPU_DEF_PERIODICITY     (VMM_VCPU_DEF_DEADLINE * 10) /**< 默认周期（默认截止时间的 10 倍） */
/** @} */

/**
 * @brief VCPU 资源
 *
 * 表示 VCPU 持有的一项资源，VCPU 销毁时通过 cleanup 回调释放。
 */
struct vmm_vcpu_resource {
    double_list_t head;                                               /**< 资源链表节点 */
    const char   *name;                                               /**< 资源名称（必须非 NULL） */
    void (*cleanup)(vmm_vcpu_t *vcpu, struct vmm_vcpu_resource *res); /**< 清理回调，参数为所属 VCPU 和本资源；必须非 NULL */
};

typedef struct vmm_vcpu_resource vmm_vcpu_resource_t;

/**
 * @brief 虚拟 CPU
 *
 * 包含 VCPU 的标识、所属客户机、调度上下文、架构寄存器、虚拟中断
 * 上下文、资源和等待队列等运行时信息。
 */
struct vmm_vcpu {
    double_list_t head; /**< VCPU 链表节点（孤儿链表或所属客户机的 VCPU 链表） */

    /* 基本信息 */
    uint32_t                id;                        /**< VCPU 全局唯一 ID（管理器数组下标） */
    uint32_t                subid;                     /**< VCPU 在所属客户机内的子 ID；孤儿 VCPU 为 0 */
    char                    name[VMM_FIELD_NAME_SIZE]; /**< VCPU 名称 */
    vmm_device_tree_node_t *node;                      /**< VCPU 对应的设备树节点；孤儿 VCPU 为 NULL */
    bool                    is_normal;                 /**< 是否为客户机拥有的普通 VCPU（FALSE 表示孤儿 VCPU） */
    bool                    is_poweroff;               /**< 是否带 poweroff 标记（客户机唤醒时跳过该 VCPU） */
    struct vmm_guest       *guest;                     /**< 所属客户机；孤儿 VCPU 为 NULL */

    /* 起始 PC 与栈 */
    virtual_addr_t start_pc;              /**< 启动 PC 地址 */
    virtual_addr_t stack_virtual_address; /**< 栈的主机虚拟地址 */
    virtual_size_t stack_size;            /**< 栈大小（字节） */

    /* 调度器动态上下文 */
    vmm_rwlock_t         sched_lock;          /**< 调度上下文读写锁 */
    uint32_t             host_cpu;            /**< 当前分配的主机 CPU 编号 */
    const vmm_cpumask_t *cpu_affinity;        /**< 指向管理器中当前 CPU 亲和性掩码的指针 */
    atomic_t             state;               /**< VCPU 状态（VMM_VCPU_STATE_*） */
    uint64_t             state_tstamp;        /**< 当前状态起始的时间戳（纳秒） */
    uint64_t             state_ready_nsecs;   /**< 累计处于就绪状态的时间（纳秒） */
    uint64_t             state_running_nsecs; /**< 累计处于运行状态的时间（纳秒） */
    uint64_t             state_paused_nsecs;  /**< 累计处于暂停状态的时间（纳秒） */
    uint64_t             state_halted_nsecs;  /**< 累计处于停止状态的时间（纳秒） */
    uint64_t             system_nsecs;        /**< 累计为该 VCPU 处理中断与异常的系统态时间（纳秒） */
    uint32_t             reset_count;         /**< VCPU 复位次数 */
    uint64_t             reset_timestamp;     /**< 最近一次复位的时间戳（纳秒） */
    uint32_t             preempt_count;       /**< 抢占禁用嵌套计数；调度器仅在计数等于允许的最小值时进行抢占切换 */
    bool                 resumed;             /**< VCPU 运行期间收到唤醒请求的标志；调度器据此让唤醒优先于暂停 */
    void                *sched_private;       /**< 调度器私有数据 */

    /* 调度器静态上下文 */
    uint8_t  priority;    /**< 调度优先级 */
    uint64_t time_slice;  /**< 时间片（纳秒） */
    uint64_t deadline;    /**< 截止时间（纳秒） */
    uint64_t periodicity; /**< 调度周期（纳秒） */

    /* 体系结构相关上下文 */
    arch_regs_t regs;         /**< 体系结构寄存器现场 */
    void       *arch_private; /**< 体系结构私有数据 */

    /* 虚拟中断上下文 */
    struct vmm_vcpu_irqs irqs; /**< 虚拟中断上下文 */

    /* 已获取的资源 */
    vmm_spinlock_t res_lock; /**< 保护资源链表的自旋锁 */
    double_list_t  res_head; /**< 已获取的资源链表 */

    /* 等待队列上下文 */
    double_list_t   wait_queue_head;    /**< 等待队列链表节点（挂入等待队列的 VCPU 链表） */
    vmm_spinlock_t *wait_queue_lock;    /**< 指向 VCPU 当前等待队列锁的指针 */
    void           *wait_queue_private; /**< 等待队列私有数据 */

    /* 等待队列清理回调 */
    void (*wait_queue_cleanup)(vmm_vcpu_t *); /**< 等待队列清理回调，参数为所属 VCPU；唤醒时仅执行一次 */
};

/**
 * @brief 获取管理器锁
 *
 * 获取保护客户机与 VCPU 全局管理数据的互斥锁。
 */
void vmm_manager_lock(void);

/**
 * @brief 释放管理器锁
 */
void vmm_manager_unlock(void);

/**
 * @brief 获取系统支持的最大 VCPU 数量
 *
 * @return 最大 VCPU 数量（CONFIG_MAX_VCPU_COUNT）
 */
uint32_t vmm_manager_max_vcpu_count(void);

/**
 * @brief 获取当前存在的 VCPU 数量
 *
 * @return 当前 VCPU 数量，包括孤儿 VCPU 和普通 VCPU
 */
uint32_t vmm_manager_vcpu_count(void);

/**
 * @brief 根据 ID 获取 VCPU
 *
 * @param vcpu_id VCPU 的全局 ID
 * @return 存在则返回 VCPU 指针；ID 越界或该槽位空闲时返回 NULL
 */
vmm_vcpu_t *vmm_manager_vcpu(uint32_t vcpu_id);

/**
 * @brief 遍历每个已使用的 VCPU
 *
 * 遍历期间持有管理器锁；回调返回非 0 时提前结束遍历。
 *
 * @param iter 迭代回调，参数为当前 VCPU 和 private
 * @param private 传递给回调的私有数据
 * @return iter 为空时返回 VMM_ERR_INVALID；否则返回最后一个回调的返回值
 */
int vmm_manager_vcpu_iterate(int (*iter)(vmm_vcpu_t *, void *), void *private);

/**
 * @brief 获取 VCPU 的当前状态
 *
 * @param vcpu 目标 VCPU
 * @return VCPU 状态（VMM_VCPU_STATE_*）；vcpu 为空时返回 VMM_VCPU_STATE_UNKNOWN
 */
uint32_t vmm_manager_vcpu_get_state(vmm_vcpu_t *vcpu);

/**
 * @brief 设置 VCPU 状态
 *
 * RESET 状态通过同步 IPI 在 VCPU 所属主机 CPU 上完成，其余状态直接
 * 交给调度器处理。
 *
 * @param vcpu 目标 VCPU
 * @param state 新状态（VMM_VCPU_STATE_*）
 * @return VMM_OK 表示成功；vcpu 为空或状态转换非法时返回错误码
 *
 * @note 避免直接调用此函数，优先使用下面的状态宏。
 */
int vmm_manager_vcpu_set_state(vmm_vcpu_t *vcpu, uint32_t state);

/**
 * @brief 复位 VCPU
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功，否则返回错误码
 */
#define vmm_manager_vcpu_reset(vcpu)  vmm_manager_vcpu_set_state((vcpu), VMM_VCPU_STATE_RESET)

/**
 * @brief 将 VCPU 置为就绪状态（从复位或暂停状态唤醒）
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功，否则返回错误码
 */
#define vmm_manager_vcpu_kick(vcpu)   vmm_manager_vcpu_set_state((vcpu), VMM_VCPU_STATE_READY)

/**
 * @brief 暂停 VCPU
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功，否则返回错误码
 */
#define vmm_manager_vcpu_pause(vcpu)  vmm_manager_vcpu_set_state((vcpu), VMM_VCPU_STATE_PAUSED)

/**
 * @brief 恢复 VCPU（置为就绪状态）
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功，否则返回错误码
 */
#define vmm_manager_vcpu_resume(vcpu) vmm_manager_vcpu_set_state((vcpu), VMM_VCPU_STATE_READY)

/**
 * @brief 停止 VCPU
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功，否则返回错误码
 */
#define vmm_manager_vcpu_halt(vcpu)   vmm_manager_vcpu_set_state((vcpu), VMM_VCPU_STATE_HALTED)

/**
 * @brief 获取 VCPU 当前分配的主机 CPU
 *
 * @param vcpu 目标 VCPU
 * @param host_cpu 输出参数，返回主机 CPU 编号
 * @return VMM_OK 表示成功，否则返回调度器错误码
 */
int vmm_manager_vcpu_get_hcpu(vmm_vcpu_t *vcpu, uint32_t *host_cpu);

/**
 * @brief 检查 VCPU 是否分配在当前主机 CPU 上
 *
 * @param vcpu 目标 VCPU
 * @return 是当前主机 CPU 返回 TRUE，否则返回 FALSE
 */
bool vmm_manager_vcpu_check_current_hcpu(vmm_vcpu_t *vcpu);

/**
 * @brief 设置 VCPU 分配的主机 CPU
 *
 * @param vcpu 目标 VCPU
 * @param host_cpu 新的主机 CPU 编号
 * @return VMM_OK 表示成功，否则返回调度器错误码
 */
int vmm_manager_vcpu_set_hcpu(vmm_vcpu_t *vcpu, uint32_t host_cpu);

/**
 * @brief 强制在 VCPU 所属主机 CPU 上重新调度
 *
 * @param vcpu 目标 VCPU
 * @return VMM_OK 表示成功；vcpu 为空返回 VMM_ERR_INVALID
 */
int vmm_manager_vcpu_hcpu_resched(vmm_vcpu_t *vcpu);

/**
 * @brief 在 VCPU 所属主机 CPU 上调用指定函数
 *
 * 仅当 VCPU 当前状态与 state_mask 有交集时，才通过 IPI 在 VCPU 的
 * 主机 CPU 上调用 func；否则直接返回 VMM_OK 而不调用。
 *
 * @param vcpu 目标 VCPU
 * @param state_mask 触发调用的状态掩码
 * @param func 要调用的函数，参数为 VCPU 和 data
 * @param data 传给 func 的私有数据
 * @param use_async TRUE 表示异步 IPI 调用，FALSE 表示同步等待调用完成
 * @return VMM_OK 表示成功；vcpu 或 func 为空返回 VMM_ERR_INVALID
 */
int vmm_manager_vcpu_hcpu_func(vmm_vcpu_t *vcpu, uint32_t state_mask, void (*func)(vmm_vcpu_t *, void *), void *data, bool use_async);

/**
 * @brief 获取 VCPU 当前的 CPU 亲和性掩码
 *
 * @param vcpu 目标 VCPU
 * @return 亲和性掩码指针；vcpu 为空时返回 NULL
 */
const vmm_cpumask_t *vmm_manager_vcpu_get_affinity(vmm_vcpu_t *vcpu);

/**
 * @brief 设置 VCPU 的 CPU 亲和性
 *
 * 新掩码必须与当前亲和性有交集；若当前主机 CPU 不在交集中，会先为
 * VCPU 选择新的主机 CPU。
 *
 * @param vcpu 目标 VCPU
 * @param cpu_mask 新的 CPU 亲和性掩码
 * @return VMM_OK 表示成功；参数为空或亲和性无交集时返回错误码
 */
int vmm_manager_vcpu_set_affinity(vmm_vcpu_t *vcpu, const vmm_cpumask_t *cpu_mask);

/**
 * @brief 向 VCPU 注册一项资源
 *
 * @param vcpu 目标 VCPU
 * @param res 资源，name 和 cleanup 必须非 NULL
 * @return VMM_OK 表示成功；参数非法时返回 VMM_ERR_INVALID
 */
int vmm_manager_vcpu_resource_add(vmm_vcpu_t *vcpu, vmm_vcpu_resource_t *res);

/**
 * @brief 从 VCPU 移除一项资源
 *
 * 仅将资源从链表摘除，不调用其 cleanup 回调。
 *
 * @param vcpu 目标 VCPU
 * @param res 要移除的资源
 * @return VMM_OK 表示成功；参数为空时返回 VMM_ERR_INVALID
 */
int vmm_manager_vcpu_resource_remove(vmm_vcpu_t *vcpu, vmm_vcpu_resource_t *res);

/**
 * @brief 创建孤儿 VCPU
 *
 * 孤儿 VCPU 不属于任何客户机，创建后处于 RESET 状态并加入孤儿链表。
 * deadline 小于时间片时会被提升为时间片，periodicity 小于 deadline
 * 时会被提升为 deadline。
 *
 * @param name VCPU 名称，不能为 NULL
 * @param start_pc 启动 PC 地址，不能为 0
 * @param stack_size 栈大小（字节）
 * @param priority 调度优先级，须在 VMM_VCPU_MIN_PRIORITY 与
 *                 VMM_VCPU_MAX_PRIORITY 之间
 * @param time_slice_nsecs 时间片（纳秒），不能为 0
 * @param deadline 截止时间（纳秒）
 * @param periodicity 调度周期（纳秒）
 * @param affinity CPU 亲和性掩码；为 NULL 时使用 cpu_online_mask
 * @return 成功返回新建 VCPU 指针，失败返回 NULL
 */
vmm_vcpu_t *vmm_manager_vcpu_orphan_create(
    const char *name, virtual_addr_t start_pc, virtual_size_t stack_size, uint8_t priority, uint64_t time_slice_nsecs, uint64_t deadline,
    uint64_t periodicity, const vmm_cpumask_t *affinity);

/**
 * @brief 销毁孤儿 VCPU
 *
 * 先将 VCPU 强制移出等待队列，再依次复位 VCPU、清理已获取的资源、
 * 切换到 UNKNOWN 状态以清理调度上下文、反初始化体系结构，最后释放
 * 栈内存和管理器槽位。
 *
 * @param vcpu 要销毁的孤儿 VCPU
 * @return VMM_OK 表示成功；vcpu 为空或属于客户机时返回 VMM_ERR_FAIL
 */
int vmm_manager_vcpu_orphan_destroy(vmm_vcpu_t *vcpu);

/**
 * @brief 获取系统支持的最大客户机数量
 *
 * @return 最大客户机数量（CONFIG_MAX_GUEST_COUNT）
 */
uint32_t vmm_manager_max_guest_count(void);

/**
 * @brief 获取当前存在的客户机数量
 *
 * @return 当前客户机数量
 */
uint32_t vmm_manager_guest_count(void);

/**
 * @brief 根据 ID 获取客户机
 *
 * @param guest_id 客户机 ID
 * @return 存在则返回客户机指针；ID 越界或该槽位空闲时返回 NULL
 */
struct vmm_guest *vmm_manager_guest(uint32_t guest_id);

/**
 * @brief 按名称查找客户机
 *
 * @param guest_name 客户机名称
 * @return 匹配的客户机指针；guest_name 为空或未找到时返回 NULL
 */
struct vmm_guest *vmm_manager_guest_find(const char *guest_name);

/**
 * @brief 遍历每个已使用的客户机
 *
 * 遍历期间持有管理器锁；回调返回非 0 时提前结束遍历。
 *
 * @param iter 迭代回调，参数为当前客户机和 private
 * @param private 传递给回调的私有数据
 * @return iter 为空时返回 VMM_ERR_INVALID；否则返回最后一个回调的返回值
 */
int vmm_manager_guest_iterate(int (*iter)(struct vmm_guest *, void *), void *private);

/**
 * @brief 获取客户机拥有的 VCPU 数量
 *
 * @param guest 目标客户机
 * @return VCPU 数量；guest 为空时返回 0
 */
uint32_t vmm_manager_guest_vcpu_count(struct vmm_guest *guest);

/**
 * @brief 按客户机内子 ID 获取 VCPU
 *
 * @param guest 目标客户机
 * @param subid VCPU 在客户机内的子 ID
 * @return 匹配的 VCPU 指针；guest 为空或未找到时返回 NULL
 */
vmm_vcpu_t *vmm_manager_guest_vcpu(struct vmm_guest *guest, uint32_t subid);

/**
 * @brief 获取客户机 VCPU 链表中的下一个 VCPU
 *
 * current 为 NULL 时返回第一个 VCPU；否则返回 current 的下一个；
 * current 已是最后一个时返回 NULL。
 *
 * @param guest 目标客户机
 * @param current 当前 VCPU，可为 NULL
 * @return 下一个 VCPU 指针；guest 为空或已到链表末尾时返回 NULL
 */
vmm_vcpu_t *vmm_manager_guest_next_vcpu(const struct vmm_guest *guest, vmm_vcpu_t *current);

/**
 * @brief 遍历指定客户机的每个 VCPU
 *
 * @param __v 作为迭代变量的 VCPU 指针
 * @param __g 目标客户机
 */
#define vmm_manager_for_each_guest_vcpu(__v, __g) for (__v = vmm_manager_guest_next_vcpu(__g, NULL); __v; __v = vmm_manager_guest_next_vcpu(__g, __v))

/**
 * @brief 遍历客户机的每个 VCPU 并调用迭代回调
 *
 * 遍历期间持有客户机 VCPU 链表的读锁；回调返回非 0 时提前结束。
 *
 * @param guest 目标客户机
 * @param iter 迭代回调，参数为当前 VCPU 和 private
 * @param private 传递给回调的私有数据
 * @return guest 或 iter 为空时返回 VMM_ERR_FAIL；否则返回最后一个
 *         回调的返回值
 */
int vmm_manager_guest_vcpu_iterate(struct vmm_guest *guest, int (*iter)(vmm_vcpu_t *, void *), void *private);

/**
 * @brief 复位客户机及其所有 VCPU
 *
 * 先更新客户机的复位次数和时间戳，再逐个复位 VCPU，最后重新初始化
 * 体系结构上下文并复位客户机地址空间。
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示成功；guest 为空或任一阶段失败时返回错误码
 */
int vmm_manager_guest_reset(struct vmm_guest *guest);

/**
 * @brief 获取客户机最近一次复位的时间戳
 *
 * @param guest 目标客户机
 * @return 复位时间戳（纳秒）；guest 为空时返回 0
 */
uint64_t vmm_manager_guest_reset_timestamp(struct vmm_guest *guest);

/**
 * @brief 唤醒客户机的所有 VCPU
 *
 * 带 poweroff 标记的 VCPU 会被跳过。
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示成功；guest 为空或某个 VCPU 唤醒失败时返回错误码
 */
int vmm_manager_guest_kick(struct vmm_guest *guest);

/**
 * @brief 暂停客户机的所有 VCPU
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示成功；guest 为空或某个 VCPU 暂停失败时返回错误码
 */
int vmm_manager_guest_pause(struct vmm_guest *guest);

/**
 * @brief 恢复客户机的所有 VCPU
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示成功；guest 为空或某个 VCPU 恢复失败时返回错误码
 */
int vmm_manager_guest_resume(struct vmm_guest *guest);

/**
 * @brief 停止客户机的所有 VCPU
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示成功；guest 为空或某个 VCPU 停止失败时返回错误码
 */
int vmm_manager_guest_halt(struct vmm_guest *guest);

/**
 * @brief 提交客户机操作请求
 *
 * 请求被加入客户机的操作请求链表，并由工作队列异步执行 req_func。
 *
 * @param guest 目标客户机
 * @param req_func 请求处理函数，参数为 guest 和 req_data
 * @param req_data 传给 req_func 的私有数据
 * @return VMM_OK 表示请求已入队；guest 或 req_func 为空返回
 *         VMM_ERR_INVALID，分配请求失败返回 VMM_ERR_NOMEM
 */
int vmm_manager_guest_operation_request(struct vmm_guest *guest, void (*req_func)(struct vmm_guest *, void *), void *req_data);

/**
 * @brief 请求重启客户机
 *
 * 若当前 VCPU 属于该客户机且处于普通调度上下文，则先暂停当前 VCPU；
 * 随后提交一个复位并唤醒客户机的异步请求。
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示请求已提交，否则返回错误码
 */
int vmm_manager_guest_reboot_request(struct vmm_guest *guest);

/**
 * @brief 请求关闭客户机
 *
 * 若当前 VCPU 属于该客户机且处于普通调度上下文，则先暂停当前 VCPU；
 * 随后提交一个复位客户机的异步请求。
 *
 * @param guest 目标客户机
 * @return VMM_OK 表示请求已提交，否则返回错误码
 */
int vmm_manager_guest_shutdown_request(struct vmm_guest *guest);

/**
 * @brief 根据设备树节点创建客户机及其全部 VCPU
 *
 * 节点必须为 device_type = "guest"，且名称和节点不能与现有客户机重复；
 * VCPU 由 guest 节点下的 vcpus 子节点创建，至少需要一个 VCPU。
 *
 * @param gnode 客户机设备树节点
 * @return 成功返回新建客户机指针，失败返回 NULL
 */
struct vmm_guest *vmm_manager_guest_create(vmm_device_tree_node_t *gnode);

/**
 * @brief 销毁客户机及其所有资源
 *
 * 复位客户机、清空未处理的操作请求，反初始化地址空间与体系结构上下文，
 * 逐个销毁 VCPU，最后释放客户机槽位。
 *
 * @param guest 要销毁的客户机
 * @return VMM_OK 表示成功；guest 为空或清理过程中出错时返回错误码
 */
int vmm_manager_guest_destroy(struct vmm_guest *guest);

/**
 * @brief 初始化客户机与 VCPU 管理器
 *
 * 初始化全局锁和链表，并为 VCPU、客户机、亲和性掩码及客户机工作项
 * 分配管理数组。
 *
 * @return VMM_OK 表示成功；内存分配失败返回 VMM_ERR_NOMEM
 */
int vmm_manager_init(void);

#endif
