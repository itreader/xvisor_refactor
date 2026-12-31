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
 * @file vmm_host_irq.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 主机中断子系统接口
 *
 * @details 定义中断触发类型、中断状态位、主机中断芯片抽象、主机中断
 *          描述符与动作等数据结构，并提供中断注册、屏蔽/使能、亲和性、
 *          触发类型、路由状态及链式中断处理接口。
 */
#ifndef _VMM_HOST_IRQ_H__
#define _VMM_HOST_IRQ_H__

#include <libs/list.h>
#include <vmm_cpumask.h>
#include <vmm_device_tree.h>
#include <vmm_spinlocks.h>
#include <vmm_types.h>

/**
 * @brief 中断触发类型
 *
 * 描述中断是边沿触发还是电平触发，以及上升/下降沿或高/低电平的
 * 组合；取值占用中断状态字的低 4 位。
 */
enum vmm_irq_trigger_types {
    VMM_IRQ_TYPE_NONE         = 0x00000000,                                             /**< 未指定触发类型 */
    VMM_IRQ_TYPE_EDGE_RISING  = 0x00000001,                                             /**< 上升沿触发 */
    VMM_IRQ_TYPE_EDGE_FALLING = 0x00000002,                                             /**< 下降沿触发 */
    VMM_IRQ_TYPE_EDGE_BOTH    = (VMM_IRQ_TYPE_EDGE_FALLING | VMM_IRQ_TYPE_EDGE_RISING), /**< 双边沿触发 */
    VMM_IRQ_TYPE_LEVEL_HIGH   = 0x00000004,                                             /**< 高电平触发 */
    VMM_IRQ_TYPE_LEVEL_LOW    = 0x00000008,                                             /**< 低电平触发 */
    VMM_IRQ_TYPE_LEVEL_MASK   = (VMM_IRQ_TYPE_LEVEL_LOW | VMM_IRQ_TYPE_LEVEL_HIGH),     /**< 电平触发位掩码 */
    VMM_IRQ_TYPE_SENSE_MASK   = 0x0000000f,                                             /**< 触发类型的全部有效位掩码 */
};

/**
 * @brief 主机中断状态位
 *
 * 描述主机中断描述符 state 字段中使用的状态标志；低 4 位同时保存
 * 触发类型（VMM_IRQ_TYPE_*）。
 */
enum vmm_irq_states {
    VMM_IRQ_STATE_TRIGGER_MASK = 0xf,       /**< 触发类型位掩码 */
    VMM_IRQ_STATE_PER_CPU      = (1 << 11), /**< 该中断为每CPU中断 */
    VMM_IRQ_STATE_AFFINITY_SET = (1 << 12), /**< 已设置中断亲和性 */
    VMM_IRQ_STATE_LEVEL        = (1 << 13), /**< 该中断为电平触发 */
    VMM_IRQ_STATE_ROUTED       = (1 << 14), /**< 该中断已路由到来宾 */
    VMM_IRQ_STATE_IPI          = (1 << 15), /**< 该中断为处理器间中断 */
    VMM_IRQ_STATE_EXTENDED     = (1 << 16), /**< 该中断为扩展中断 */
    VMM_IRQ_STATE_CHAINED      = (1 << 17), /**< 该中断为链式中断 */
};

/**
 * @brief 每 CPU 中断状态位
 *
 * 记录某个中断在单个 CPU 上的处理与屏蔽状态。
 */
enum vmm_per_cpu_irq_states {
    VMM_PERCPU_IRQ_STATE_IN_PROG = (1 << 0), /**< 中断正在处理 */
    VMM_PERCPU_IRQ_STATE_MASKED  = (1 << 1), /**< 中断已屏蔽 */
};

/**
 * @brief 被路由到来宾的中断状态位
 *
 * 描述中断控制器硬件中路由中断的挂起、激活与屏蔽状态，由芯片的
 * irq_get_routed_state/irq_set_routed_state 回调读写，而非每 CPU 软件状态。
 */
enum vmm_routed_irq_states {
    VMM_ROUTED_IRQ_STATE_PENDING = (1 << 0), /**< 路由中断处于挂起状态 */
    VMM_ROUTED_IRQ_STATE_ACTIVE  = (1 << 1), /**< 路由中断处于激活状态 */
    VMM_ROUTED_IRQ_STATE_MASKED  = (1 << 2), /**< 路由中断已屏蔽 */
};

/**
 * @brief 中断处理函数返回值枚举
 *
 * 用于指示中断是否由该设备/处理函数处理。
 */
enum vmm_irq_return {
    VMM_IRQ_NONE    = (0 << 0), /**< 中断并非来自该设备 */
    VMM_IRQ_HANDLED = (1 << 0), /**< 中断已由该设备处理 */
};

struct vmm_host_irq;
struct vmm_msi_msg;

typedef struct vmm_host_irq vmm_host_irq_t;

typedef enum vmm_irq_return vmm_irq_return_t;

/**
 * @brief 主机中断的高级处理函数类型
 *
 * 参数依次为主机中断描述符、当前 CPU 编号和 handler 私有数据。
 */
typedef void (*vmm_host_irq_handler_t)(vmm_host_irq_t *, uint32_t, void *);

/**
 * @brief 主机中断的函数式回调类型
 *
 * 参数为中断号和注册时提供的设备指针；返回 VMM_IRQ_HANDLED 表示中断
 * 已由该回调处理，返回 VMM_IRQ_NONE 表示未处理。
 */
typedef vmm_irq_return_t (*vmm_host_irq_function_t)(int irq_no, void *dev);

/**
 * @brief 主机中断动作
 *
 * 注册在某个主机中断上的回调项；同一中断可在每个 CPU 的动作链表中
 * 挂载多个动作。
 */
typedef struct vmm_host_irq_action {
    double_list_t           head; /**< 动作链表节点 */
    vmm_host_irq_function_t func; /**< 中断回调，参数为中断号和 dev；返回 VMM_IRQ_HANDLED 时停止遍历后续动作 */
    void                   *dev;  /**< 注册者提供的设备/上下文指针，原样传给 func */
} vmm_host_irq_action_t;

/**
 * @brief 主机中断控制器抽象
 *
 * 由具体中断控制器驱动实现；各回调参数中的 irq 均指向目标主机中断
 * 描述符，未实现的回调应置为 NULL。
 */
typedef struct vmm_host_irq_chip {
    const char *name;                                                                    /**< 芯片名称，用于日志和调试 */
    void (*irq_enable)(vmm_host_irq_t *irq);                                             /**< 使能中断；irq 为目标中断 */
    void (*irq_disable)(vmm_host_irq_t *irq);                                            /**< 禁止中断；irq 为目标中断 */
    void (*irq_ack)(vmm_host_irq_t *irq);                                                /**< 应答中断；irq 为目标中断 */
    void (*irq_mask)(vmm_host_irq_t *irq);                                               /**< 屏蔽中断；irq 为目标中断 */
    void (*irq_mask_ack)(vmm_host_irq_t *irq);                                           /**< 屏蔽并应答中断；irq 为目标中断 */
    void (*irq_unmask)(vmm_host_irq_t *irq);                                             /**< 解除屏蔽；irq 为目标中断 */
    void (*irq_eoi)(vmm_host_irq_t *irq);                                                /**< 中断结束处理；irq 为目标中断 */
    int (*irq_set_affinity)(vmm_host_irq_t *irq, const vmm_cpumask_t *dest, bool force); /**< 设置亲和性；irq 为目标中断，dest 为新掩码，force 表示强制覆盖；返回 VMM_OK 表示成功，否则返回错误码 */
    int (*irq_set_type)(vmm_host_irq_t *irq, uint32_t flow_type);                        /**< 设置触发类型；irq 为目标中断，flow_type 为 VMM_IRQ_TYPE_*；返回 VMM_OK 表示成功，否则返回错误码 */
    void (*irq_raise)(vmm_host_irq_t *irq, const vmm_cpumask_t *dest);                   /**< 软件触发中断；irq 为目标中断，dest 为目标 CPU 掩码 */
    void (*irq_compose_msi_msg)(vmm_host_irq_t *irq, struct vmm_msi_msg *msg);           /**< 组装 MSI 消息；irq 为目标中断，msg 为输出的消息 */
    uint32_t (*irq_get_routed_state)(vmm_host_irq_t *irq, uint32_t mask);                /**< 获取路由状态；irq 为目标中断，mask 选择要读取的状态位，返回对应状态 */
    void (*irq_set_routed_state)(vmm_host_irq_t *irq, uint32_t val, uint32_t mask);      /**< 设置路由状态；irq 为目标中断，val 为状态值，mask 选择要写入的位 */
} vmm_host_irq_chip_t;

/**
 * @brief 主机中断描述符
 *
 * 表示一个主机可见的中断源，保存其编号、状态、亲和性、每个 CPU 的
 * 状态与统计、绑定的中断芯片、高级处理回调以及按 CPU 划分的动作链表。
 */
struct vmm_host_irq {
    uint32_t               num;                             /**< 主机中断编号；基础中断即数组下标，扩展中断使用独立的扩展编号 */
    uint32_t               hw_irq_num;                      /**< 底层硬件 IRQ 编号 */
    const char            *name;                            /**< 中断名称，用于调试和日志 */
    uint32_t               state;                           /**< 状态位（VMM_IRQ_STATE_*），低 4 位为触发类型 */
    vmm_cpumask_t          affinity;                        /**< CPU 亲和性掩码，指示中断可发送到的 CPU 集合 */
    uint32_t               per_cpu_state[CONFIG_CPU_COUNT]; /**< 每个 CPU 的中断状态（VMM_PERCPU_IRQ_STATE_*） */
    uint32_t               count[CONFIG_CPU_COUNT];         /**< 每个 CPU 的中断触发次数统计 */
    void                  *chip_data;                       /**< 芯片私有数据指针，芯片可通过 vmm_host_irq_get_chip_data() 获取 */
    vmm_host_irq_chip_t   *chip;                            /**< 绑定的中断芯片抽象，可为 NULL */
    void                  *msi_data;                        /**< MSI 相关私有数据指针 */
    vmm_host_irq_handler_t handler;                         /**< 高级中断处理回调，负责遍历动作链表等分发流程 */
    void                  *handler_data;                    /**< handler 的上下文数据指针 */
    vmm_rwlock_t           action_lock[CONFIG_CPU_COUNT];   /**< 每个 CPU 的动作链表读写锁 */
    double_list_t          action_list[CONFIG_CPU_COUNT];   /**< 每个 CPU 的中断动作链表 */
};

/**
 * @brief 主机中断初始化回调类型
 *
 * 参数为匹配到的设备树节点；返回 VMM_OK 表示成功，否则返回错误码。
 */
typedef int (*vmm_host_irq_init_t)(vmm_device_tree_node_t *);

/**
 * @brief 声明按设备树节点 ID 表初始化的主机中断
 *
 * 定义一个 "host_irq" 子系统的设备树节点 ID 表项；当设备树节点的
 * compatible 与 compat 匹配时，调用 fn 进行初始化。name 同时用于
 * 生成 __nidtbl 变量名（即 __ 前缀加 name）。
 *
 * @param name 节点 ID 表项的标识符（用于生成 __nidtbl 变量名）
 * @param compat 匹配的 compatible 字符串
 * @param fn 匹配成功时调用的初始化函数（vmm_host_irq_init_t）
 */
#define VMM_HOST_IRQ_INIT_DECLARE(name, compat, fn) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "host_irq", "", "", compat, fn)

/**
 * @brief 显式上报一个主机中断
 *
 * 统计触发次数、标记中断正在处理，并调用中断的 handler 完成分发；
 * handler 为 NULL 时仅统计次数；handler 返回后清除当前 CPU 的
 * VMM_PERCPU_IRQ_STATE_IN_PROG 位。通常由体系结构代码或嵌套的次级
 * 中断控制器调用。
 *
 * @param hirq_no 主机中断号
 * @return VMM_OK 表示成功；中断号无效时返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_generic_irq_exec(uint32_t hirq_no);

/**
 * @brief 处理 CPU 当前可见的全部活动中断
 *
 * 通过已注册的 active 回调依次获取活动中断号并分发；内部分发计数器
 * 初值为 16，在分发后递减并在减到 0 的那一次停止，因此单次最多处理
 * 17 个中断，以避免缺陷硬件产生伪中断时陷入无限循环。
 *
 * @param cpu_irq_no CPU 本地的中断号
 * @return VMM_OK 表示处理完成；未设置 active 回调时返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_active_irq_exec(uint32_t cpu_irq_no);

/**
 * @brief 设置用于获取活动主机中断号的回调
 *
 * @param active 回调函数，参数为（CPU 本地中断号, 上次处理的中断号），
 *               返回下一个活动主机中断号；为 NULL 时清除已有回调
 */
void vmm_host_irq_set_active_callback(uint32_t (*active)(uint32_t, uint32_t));

/**
 * @brief 初始化主机中断描述符
 *
 * 设置编号、硬件 IRQ 号和初始状态，将亲和性设为默认掩码，把每个
 * CPU 的状态置为已屏蔽、计数清零，清空名称、芯片、芯片数据、MSI
 * 数据、handler 及其上下文，并初始化动作锁和动作链表。
 *
 * @param irq 要初始化的中断描述符
 * @param hirq 主机中断号
 * @param hw_irq_num 底层硬件 IRQ 编号
 * @param state 初始状态位
 *
 * @note 内部接口，请勿直接调用。
 */
void __vmm_host_irq_init_desc(vmm_host_irq_t *irq, uint32_t hirq, uint32_t hw_irq_num, uint32_t state);

/**
 * @brief 获取主机中断数量
 *
 * @return 基础主机中断数量（CONFIG_HOST_IRQ_COUNT），不含扩展中断
 */
uint32_t vmm_host_irq_count(void);

/**
 * @brief 设置主机中断对应的底层硬件 IRQ 编号
 *
 * 若中断已标记为扩展中断（VMM_IRQ_STATE_EXTENDED），则忽略本次设置。
 *
 * @param hirq 主机中断号
 * @param hw_irq_num 新的硬件 IRQ 编号
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 *
 * @note 内部接口，请勿直接调用。
 */
int __vmm_host_irq_set_hw_irq(uint32_t hirq, uint32_t hw_irq_num);

/**
 * @brief 获取主机中断对应的底层硬件 IRQ 编号
 *
 * @param hirq 主机中断号
 * @return 硬件 IRQ 编号；中断不存在时原样返回 hirq
 */
uint32_t vmm_host_irq_get_hw_irq(uint32_t hirq);

/**
 * @brief 根据主机中断号获取中断描述符
 *
 * 中断号位于扩展区时，转由扩展中断实现查找。
 *
 * @param hirq 主机中断号
 * @return 中断描述符指针；不存在时返回 NULL
 */
vmm_host_irq_t *vmm_host_irq_get(uint32_t hirq);

/**
 * @brief 为主机中断绑定中断芯片
 *
 * @param hirq 主机中断号
 * @param chip 中断芯片抽象
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 */
int vmm_host_irq_set_chip(uint32_t hirq, vmm_host_irq_chip_t *chip);

/**
 * @brief 获取主机中断绑定的中断芯片
 *
 * @param irq 主机中断描述符
 * @return 中断芯片指针；irq 为空或未绑定时返回 NULL
 */
vmm_host_irq_chip_t *vmm_host_irq_get_chip(vmm_host_irq_t *irq);

/**
 * @brief 设置主机中断的芯片私有数据
 *
 * @param hirq 主机中断号
 * @param chip_data 芯片私有数据指针
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 */
int vmm_host_irq_set_chip_data(uint32_t hirq, void *chip_data);

/**
 * @brief 获取主机中断的芯片私有数据
 *
 * @param irq 主机中断描述符
 * @return 芯片私有数据指针；irq 为空时返回 NULL
 */
void *vmm_host_irq_get_chip_data(vmm_host_irq_t *irq);

/**
 * @brief 设置主机中断的 MSI 私有数据
 *
 * @param hirq 主机中断号
 * @param msi_data MSI 私有数据指针
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 */
int vmm_host_irq_set_msi_data(uint32_t hirq, void *msi_data);

/**
 * @brief 获取主机中断的 MSI 私有数据
 *
 * @param irq 主机中断描述符
 * @return MSI 私有数据指针；irq 为空时返回 NULL
 */
void *vmm_host_irq_get_msi_data(vmm_host_irq_t *irq);

/**
 * @brief 设置主机中断的高级处理回调
 *
 * 通常传入本文件后面的 vmm_handle_per_cpu_irq、vmm_handle_level_irq、
 * vmm_handle_simple_irq 或 vmm_handle_fast_eoi。
 *
 * @param hirq 主机中断号
 * @param handler 高级处理回调
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 */
int vmm_host_irq_set_handler(uint32_t hirq, vmm_host_irq_handler_t handler);

/**
 * @brief 获取主机中断的高级处理回调
 *
 * @param hirq 主机中断号
 * @return handler 指针；中断不存在时返回 NULL
 */
vmm_host_irq_handler_t vmm_host_irq_get_handler(uint32_t hirq);

/**
 * @brief 设置主机中断 handler 的上下文数据
 *
 * @param hirq 主机中断号
 * @param data handler 上下文数据指针
 * @return VMM_OK 表示成功；中断不存在时返回 VMM_ERR_FAIL
 */
int vmm_host_irq_set_handler_data(uint32_t hirq, void *data);

/**
 * @brief 获取主机中断 handler 的上下文数据
 *
 * @param hirq 主机中断号
 * @return handler 上下文数据指针；中断不存在时返回 NULL
 */
void *vmm_host_irq_get_handler_data(uint32_t hirq);

/**
 * @brief 每 CPU 中断的处理函数
 *
 * 先通过芯片的 irq_ack 应答中断，再遍历当前 CPU 的动作链表调用回调
 * （遇到 VMM_IRQ_HANDLED 即停止），最后调用芯片的 irq_eoi。
 *
 * @param irq 主机中断描述符
 * @param cpu 当前 CPU 编号
 * @param data handler 私有数据，当前未使用
 */
void vmm_handle_per_cpu_irq(vmm_host_irq_t *irq, uint32_t cpu, void *data);

/**
 * @brief Fast EOI 中断控制器的处理函数
 *
 * 直接遍历当前 CPU 的动作链表调用回调，最后调用芯片的 irq_eoi；
 * 进入时不执行屏蔽或应答操作。
 *
 * @param irq 主机中断描述符
 * @param cpu 当前 CPU 编号
 * @param data handler 私有数据，当前未使用
 */
void vmm_handle_fast_eoi(vmm_host_irq_t *irq, uint32_t cpu, void *data);

/**
 * @brief 电平触发中断的处理函数
 *
 * 进入时通过 irq_mask_ack 或 irq_mask + irq_ack 屏蔽并应答中断，
 * 随后遍历动作链表；处理完成后，若该 CPU 上的中断未被显式屏蔽，
 * 则调用 irq_unmask 重新放开中断。
 *
 * @param irq 主机中断描述符
 * @param cpu 当前 CPU 编号
 * @param data handler 私有数据，当前未使用
 */
void vmm_handle_level_irq(vmm_host_irq_t *irq, uint32_t cpu, void *data);

/**
 * @brief 简单中断的处理函数
 *
 * 仅遍历当前 CPU 的动作链表调用回调，不执行应答、屏蔽或 EOI 操作。
 *
 * @param irq 主机中断描述符
 * @param cpu 当前 CPU 编号
 * @param data handler 私有数据，当前未使用
 */
void vmm_handle_simple_irq(vmm_host_irq_t *irq, uint32_t cpu, void *data);

/**
 * @brief 获取主机中断编号
 *
 * @param irq 主机中断描述符
 * @return 中断编号；irq 为空时返回 0
 */
static inline uint32_t vmm_host_irq_get_num(vmm_host_irq_t *irq)
{
    return (irq) ? irq->num : 0;
}

/**
 * @brief 设置主机中断名称
 *
 * @param irq 主机中断描述符
 * @param name 新的中断名称
 *
 * @note 仅保存指针，调用者需保证 name 指向的字符串在中断使用期间有效。
 */
static inline void vmm_host_irq_set_name(vmm_host_irq_t *irq, const char *name)
{
    if (irq) {
        irq->name = name;
    }
}

/**
 * @brief 获取主机中断名称
 *
 * @param irq 主机中断描述符
 * @return 中断名称；irq 为空时返回 NULL
 */
static inline const char *vmm_host_irq_get_name(vmm_host_irq_t *irq)
{
    return (irq) ? irq->name : 0;
}

/**
 * @brief 判断主机中断是否为每 CPU 中断
 *
 * @param irq 主机中断描述符
 * @return 是每 CPU 中断返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_per_cpu(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_PER_CPU) ? TRUE : FALSE;
}

/**
 * @brief 判断主机中断是否已设置过 CPU 亲和性
 *
 * @param irq 主机中断描述符
 * @return 已设置返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_affinity_was_set(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_AFFINITY_SET) ? TRUE : FALSE;
}

/**
 * @brief 获取主机中断的触发类型
 *
 * @param irq 主机中断描述符
 * @return 触发类型位（VMM_IRQ_TYPE_*）
 */
static inline uint32_t vmm_host_irq_get_trigger_type(vmm_host_irq_t *irq)
{
    return irq->state & VMM_IRQ_STATE_TRIGGER_MASK;
}

#if 0
/**
 * @brief 更新中断状态中的触发类型位
 *
 * 只能在 irq_chip.irq_set_type() 内部调用。
 *
 * @param irq 主机中断描述符
 * @param type 新的触发类型（VMM_IRQ_TYPE_*）
 */
static inline void vmm_host_irq_set_trigger_type(vmm_host_irq_t *irq, uint32_t type)
{
    irq->state &= ~VMM_IRQ_STATE_TRIGGER_MASK;
    irq->state |= type & VMM_IRQ_STATE_TRIGGER_MASK;
}
#endif

/**
 * @brief 判断主机中断是否为电平触发
 *
 * @param irq 主机中断描述符
 * @return 电平触发返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_level_type(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_LEVEL) ? TRUE : FALSE;
}

/**
 * @brief 判断主机中断是否已路由到客户机
 *
 * @param irq 主机中断描述符
 * @return 已路由返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_routed(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_ROUTED) ? TRUE : FALSE;
}

/**
 * @brief 判断主机中断是否为处理器间中断（IPI）
 *
 * @param irq 主机中断描述符
 * @return 是 IPI 返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_ipi(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_IPI) ? TRUE : FALSE;
}

/**
 * @brief 判断主机中断是否为链式中断
 *
 * @param irq 主机中断描述符
 * @return 是链式中断返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_chained(vmm_host_irq_t *irq)
{
    return (irq->state & VMM_IRQ_STATE_CHAINED) ? TRUE : FALSE;
}

/**
 * @brief 判断主机中断在当前 CPU 上是否被屏蔽
 *
 * @param irq 主机中断描述符
 * @return 已屏蔽返回 TRUE，否则返回 FALSE；irq 为空时返回 FALSE
 */
bool vmm_host_irq_is_masked(vmm_host_irq_t *irq);

/**
 * @brief 判断主机中断是否被禁用
 *
 * 与 vmm_host_irq_is_masked() 等价。
 *
 * @param irq 主机中断描述符
 * @return 已禁用返回 TRUE，否则返回 FALSE
 */
static inline bool vmm_host_irq_is_disabled(vmm_host_irq_t *irq)
{
    return vmm_host_irq_is_masked(irq);
}

/**
 * @brief 判断主机中断在指定 CPU 上是否正在处理
 *
 * @param irq 主机中断描述符
 * @param cpu CPU 编号
 * @return 正在处理返回 TRUE；irq 为空或 cpu 越界时返回 FALSE
 */
static inline bool vmm_host_irq_is_inprogress(vmm_host_irq_t *irq, uint32_t cpu)
{
    if (irq && (cpu < CONFIG_CPU_COUNT)) {
        return (irq->per_cpu_state[cpu] & VMM_PERCPU_IRQ_STATE_IN_PROG) ? TRUE : FALSE;
    }

    return FALSE;
}

/**
 * @brief 获取主机中断在指定 CPU 上的触发次数
 *
 * @param irq 主机中断描述符
 * @param cpu CPU 编号
 * @return 触发次数；irq 为空或 cpu 越界时返回 0
 */
static inline uint32_t vmm_host_irq_get_count(vmm_host_irq_t *irq, uint32_t cpu)
{
    if (cpu < CONFIG_CPU_COUNT) {
        return (irq) ? irq->count[cpu] : 0;
    }

    return 0;
}

/**
 * @brief 设置主机中断的 CPU 亲和性
 *
 * 每 CPU 中断不允许设置亲和性。若中断芯片实现了 irq_set_affinity，
 * 则先置位 VMM_IRQ_STATE_AFFINITY_SET 并调用该回调；回调成功或芯片
 * 未实现回调时，将 dest 复制到本地亲和性掩码。
 *
 * @param hirq 主机中断号
 * @param dest 新的 CPU 亲和性掩码，必须非 NULL
 * @param force 是否强制覆盖芯片中已有的设置
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL；dest 为
 *         NULL 或中断为每 CPU 中断返回 VMM_ERR_INVALID；芯片回调失败
 *         时返回其错误码
 */
int vmm_host_irq_set_affinity(uint32_t hirq, const vmm_cpumask_t *dest, bool force);

/**
 * @brief 获取主机中断的 CPU 亲和性掩码
 *
 * @param irq 主机中断描述符
 * @return 亲和性掩码指针；irq 为空时返回 NULL
 */
static inline const vmm_cpumask_t *vmm_host_irq_get_affinity(vmm_host_irq_t *irq)
{
    return (irq) ? &irq->affinity : NULL;
}

/**
 * @brief 设置主机中断的触发类型
 *
 * type 先与 VMM_IRQ_TYPE_SENSE_MASK 相与；为 VMM_IRQ_TYPE_NONE 时直接
 * 返回成功。若中断芯片未实现 irq_set_type 回调也返回成功。
 * 芯片设置成功后更新中断状态中的触发类型位，并根据是否为电平类型
 * 设置或清除 VMM_IRQ_STATE_LEVEL 状态位。
 *
 * @param hirq 主机中断号
 * @param type 触发类型（VMM_IRQ_TYPE_*），仅低 4 位有效
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL，芯片回调
 *         失败时返回其错误码
 */
int vmm_host_irq_set_type(uint32_t hirq, uint32_t type);

/**
 * @brief 将主机中断标记为每 CPU 中断
 *
 * 设置中断状态的 VMM_IRQ_STATE_PER_CPU 位，表示该中断需要按 CPU
 * 分别注册处理函数和记录屏蔽状态。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_mark_per_cpu(uint32_t hirq);

/**
 * @brief 取消主机中断的每 CPU 标记
 *
 * 清除中断状态的 VMM_IRQ_STATE_PER_CPU 位。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_unmark_per_cpu(uint32_t hirq);

/**
 * @brief 将主机中断标记为已路由到客户机
 *
 * 设置中断状态的 VMM_IRQ_STATE_ROUTED 位，表示该中断已路由到来宾；
 * 具体的挂起、激活与屏蔽状态由芯片通过路由状态回调维护。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_mark_routed(uint32_t hirq);

/**
 * @brief 取消主机中断的路由标记
 *
 * 清除中断状态的 VMM_IRQ_STATE_ROUTED 位。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_unmark_routed(uint32_t hirq);

/**
 * @brief 读取主机中断的路由状态
 *
 * 调用中断芯片的 irq_get_routed_state 回调，由芯片按 mask 选择要读取的
 * 状态位，并将结果写入 val。
 *
 * @param hirq 主机中断号
 * @param val 输出参数，用于存放芯片返回的路由状态，必须非 NULL
 * @param mask 要读取的状态位掩码，原样传给芯片回调
 * @return VMM_OK 表示成功；中断或芯片不存在返回 VMM_ERR_NOTAVAIL，
 *         芯片未实现 irq_get_routed_state 时返回 VMM_ERR_INVALID
 */
int vmm_host_irq_get_routed_state(uint32_t hirq, uint32_t *val, uint32_t mask);

/**
 * @brief 更新主机中断的路由状态
 *
 * 调用中断芯片的 irq_set_routed_state 回调，由芯片按 mask 更新 val 中
 * 对应的状态位。
 *
 * @param hirq 主机中断号
 * @param val 要写入的路由状态值
 * @param mask 要更新的状态位掩码，原样传给芯片回调
 * @return VMM_OK 表示成功；中断或芯片不存在返回 VMM_ERR_NOTAVAIL，
 *         芯片未实现 irq_set_routed_state 时返回 VMM_ERR_INVALID
 */
int vmm_host_irq_set_routed_state(uint32_t hirq, uint32_t val, uint32_t mask);

/**
 * @brief 将主机中断标记为处理器间中断
 *
 * 设置中断状态的 VMM_IRQ_STATE_IPI 位。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_mark_ipi(uint32_t hirq);

/**
 * @brief 取消主机中断的处理器间中断标记
 *
 * 清除中断状态的 VMM_IRQ_STATE_IPI 位。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_unmark_ipi(uint32_t hirq);

/**
 * @brief 将主机中断标记为链式中断
 *
 * 设置中断状态的 VMM_IRQ_STATE_CHAINED 位，表示该中断由上级中断
 * 控制器链式转发。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_mark_chained(uint32_t hirq);

/**
 * @brief 取消主机中断的链式中断标记
 *
 * 清除中断状态的 VMM_IRQ_STATE_CHAINED 位。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_unmark_chained(uint32_t hirq);

/**
 * @brief 解除主机中断的屏蔽
 *
 * 仅在中断已绑定芯片时操作：优先调用 irq_enable，否则调用 irq_unmask，
 * 两者都未实现时仅更新本地状态；随后每 CPU 中断只清除当前 CPU 的
 * VMM_PERCPU_IRQ_STATE_MASKED 位，普通中断清除所有 CPU 的该状态位。
 * 未绑定芯片时直接返回成功，不改变屏蔽状态。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_unmask(uint32_t hirq);

/**
 * @brief 屏蔽主机中断
 *
 * 仅在中断已绑定芯片时操作：优先调用 irq_disable，否则调用 irq_mask，
 * 两者都未实现时仅更新本地状态；随后每 CPU 中断只设置当前 CPU 的
 * VMM_PERCPU_IRQ_STATE_MASKED 位，普通中断设置所有 CPU 的该状态位。
 * 未绑定芯片时直接返回成功，不改变屏蔽状态。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_mask(uint32_t hirq);

/**
 * @brief 启用主机中断
 *
 * 等同于 vmm_host_irq_unmask()。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
static inline int vmm_host_irq_enable(uint32_t hirq)
{
    return vmm_host_irq_unmask(hirq);
}

/**
 * @brief 禁用主机中断
 *
 * 等同于 vmm_host_irq_mask()。
 *
 * @param hirq 主机中断号
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
static inline int vmm_host_irq_disable(uint32_t hirq)
{
    return vmm_host_irq_mask(hirq);
}

/**
 * @brief 通过软件方式触发主机中断
 *
 * 若中断芯片实现了 irq_raise 回调则调用它，将中断投递到 dest 指定的
 * CPU；dest 为 NULL 时由芯片决定目标 CPU。芯片未实现该回调时仍返回成功。
 *
 * @param hirq 主机中断号
 * @param dest 目标 CPU 掩码，可为 NULL
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_raise(uint32_t hirq, const vmm_cpumask_t *dest);

/**
 * @brief 为指定主机中断组装 MSI 消息
 *
 * 调用中断芯片的 irq_compose_msi_msg 回调填充 msg。
 *
 * @param hirq 主机中断号
 * @param msg 输出参数，用于存放组装好的 MSI 消息
 * @return VMM_OK 表示成功；msg 为空返回 VMM_ERR_INVALID；
 *         中断不存在返回 VMM_ERR_NOTAVAIL；芯片或回调不存在返回 VMM_ERR_NOSYS
 */
int vmm_host_irq_compose_msi_msg(uint32_t hirq, struct vmm_msi_msg *msg);

/**
 * @brief 查找满足状态掩码的主机中断
 *
 * 从 hirq_start 开始遍历到 CONFIG_HOST_IRQ_COUNT（不含），找到第一个
 * 满足 (state & state_mask) == state_mask 的中断，并将其编号写入 hirq。
 *
 * @param hirq_start 起始中断号（包含在查找范围内）
 * @param state_mask 要求全部置位的状态位掩码
 * @param hirq 输出参数，用于返回找到的中断号
 * @return VMM_OK 表示找到；hirq_start 越界或 hirq 为空返回 VMM_ERR_INVALID；
 *         state_mask 为 0 或未找到返回 VMM_ERR_NOTAVAIL
 */
int vmm_host_irq_find(uint32_t hirq_start, uint32_t state_mask, uint32_t *hirq);

/**
 * @brief 为指定主机中断注册处理函数
 *
 * 每 CPU 中断只在当前 CPU 的动作链表上注册，普通中断在所有 CPU 的
 * 动作链表上注册。同一 CPU 上已存在相同 dev 的动作时返回 VMM_ERR_FAIL。
 * 全部注册成功后解除该中断的屏蔽。
 *
 * @note name 仅保存指针，调用者需保证字符串在中断使用期间有效；func
 *       必须非 NULL；普通中断在某个 CPU 上注册失败时不会回滚此前 CPU
 *       上已注册的动作。
 *
 * @param hirq 主机中断号
 * @param name 中断名称，保存到中断描述符中
 * @param func 中断处理函数
 * @param dev 设备标识，用于区分和注销同一中断上的多个动作
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL；
 *         重复注册返回 VMM_ERR_FAIL；内存不足返回 VMM_ERR_NOMEM
 */
int vmm_host_irq_register(uint32_t hirq, const char *name, vmm_host_irq_function_t func, void *dev);

/**
 * @brief 注销指定设备在主机中断上注册的处理函数
 *
 * 按 dev 匹配并移除动作；每 CPU 中断只在当前 CPU 注销，普通中断在所有
 * CPU 注销。若注销后某个 CPU 的动作链表变空，则屏蔽该中断。
 *
 * @note 普通中断在某个 CPU 上未找到匹配动作时立即返回错误，不会回滚
 *       此前 CPU 上已完成的注销。
 *
 * @param hirq 主机中断号
 * @param dev 注册时使用的设备标识
 * @return VMM_OK 表示成功；中断不存在返回 VMM_ERR_NOTAVAIL；
 *         未找到匹配动作返回 VMM_ERR_FAIL
 */
int vmm_host_irq_unregister(uint32_t hirq, void *dev);

/**
 * @brief 初始化主机中断子系统
 *
 * 清空并初始化中断控制结构，设置默认亲和性为所有 CPU，分配中断描述符
 * 数组并逐个初始化，然后初始化扩展中断和中断域，探测设备树中的
 * host_irq 节点，最后注册 CPU 热插拔通知器。
 *
 * @return VMM_OK 表示成功；内存分配失败返回 VMM_ERR_NOMEM，其余失败返回对应错误码
 */
int vmm_host_irq_init(void);

/**
 * @brief 链式中断处理器的进入辅助函数
 *
 * 针对链式中断场景，若上游控制器不是 FastEOI 类型，则执行屏蔽并应答
 * （优先使用 irq_mask_ack，否则执行 irq_mask + irq_ack），供链式中断
 * 处理器在进入时调用。
 *
 * @param chip 中断芯片
 * @param desc 中断描述符
 */
static inline void vmm_chained_irq_enter(vmm_host_irq_chip_t *chip, vmm_host_irq_t *desc)
{
    /* FastEOI 类型的中断控制器在进入时无需任何操作。 */
    if (chip->irq_eoi) {
        return;
    }

    if (chip->irq_mask_ack) {
        chip->irq_mask_ack(desc);
    } else {
        chip->irq_mask(desc);

        if (chip->irq_ack) {
            chip->irq_ack(desc);
        }
    }
}

/**
 * @brief 链式中断处理器的退出辅助函数
 *
 * 若芯片实现了 irq_eoi 则执行中断结束处理，否则解除中断屏蔽。
 *
 * @param chip 中断芯片
 * @param desc 中断描述符
 */
static inline void vmm_chained_irq_exit(vmm_host_irq_chip_t *chip, vmm_host_irq_t *desc)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (chip->irq_eoi) {
        chip->irq_eoi(desc);
    } else {
        chip->irq_unmask(desc);
    }
}

#endif
