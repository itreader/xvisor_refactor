/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file vmm_clock_chip.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 时钟芯片（Clock Chip）管理接口
 *
 * @details 时钟芯片负责产生定时中断，供定时器子系统编程下一次事件。
 *          管理器维护已注册时钟芯片的链表，并支持为每个主机 CPU
 *          绑定一个评分最高的空闲时钟芯片。
 */
#ifndef _VMM_CLOCKCHIP_H__
#define _VMM_CLOCKCHIP_H__

#include <libs/list.h>
#include <libs/mathlib.h>
#include <vmm_cpumask.h>
#include <vmm_device_tree.h>
#include <vmm_types.h>

/**
 * @brief 时钟芯片工作模式
 */
enum vmm_clock_chip_mode {
    VMM_CLOCKCHIP_MODE_UNUSED = 0, /**< 未使用（初始状态，等价于关闭） */
    VMM_CLOCKCHIP_MODE_SHUTDOWN,   /**< 关闭，不再产生定时中断 */
    VMM_CLOCKCHIP_MODE_PERIODIC,   /**< 周期触发模式 */
    VMM_CLOCKCHIP_MODE_ONESHOT,    /**< 单次触发模式，每次事件后重新编程 */
    VMM_CLOCKCHIP_MODE_RESUME,     /**< 恢复模式，供驱动在恢复流程中使用 */
};

typedef enum vmm_clock_chip_mode vmm_clock_chip_mode_e;

/** @name 时钟芯片特性标志
 * @{
 */
#define VMM_CLOCKCHIP_FEAT_PERIODIC 0x000001 /**< 支持周期触发模式 */
#define VMM_CLOCKCHIP_FEAT_ONESHOT  0x000002 /**< 支持单次触发模式 */
/** @} */

struct vmm_clock_chip;
typedef struct vmm_clock_chip vmm_clock_chip_t;

/**
 * @brief 时钟芯片设备的硬件抽象
 */
struct vmm_clock_chip {
    double_list_t        head;                                          /**< 注册到时钟芯片管理器的链表节点 */
    const char          *name;                                          /**< 时钟芯片名称 */
    uint32_t             hirq;                                          /**< 主机中断号 */
    int                  rating;                                        /**< 选择时钟芯片时的评分（越高越好） */
    const vmm_cpumask_t *cpumask;                                       /**< 该时钟芯片可服务的主机 CPU 掩码 */
    uint32_t             features;                                      /**< 特性标志（VMM_CLOCKCHIP_FEAT_xxx） */
    uint32_t             freq;                                          /**< 时钟芯片运行频率（Hz） */
    uint32_t             mult;                                          /**< 纳秒到时钟周期的乘数 */
    uint32_t             shift;                                         /**< 纳秒到时钟周期的右移位数（2 的幂） */
    uint64_t             max_delta_ns;                                  /**< 单次可编程的最大时间间隔（纳秒） */
    uint64_t             min_delta_ns;                                  /**< 单次可编程的最小时间间隔（纳秒） */
    void (*event_handler)(vmm_clock_chip_t *cc);                        /**< 事件处理回调，由框架设置、底层中断处理程序调用 */
    void (*set_mode)(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc); /**< 设置工作模式的回调 */
    int (*set_next_event)(uint64_t evt, vmm_clock_chip_t *cc);          /**< 以时钟周期数为参数编程下一次事件的回调 */
    vmm_clock_chip_mode_e mode;                                         /**< 当前工作模式（由管理代码设置） */
    uint32_t              bound_on;                                     /**< 绑定的主机 CPU 编号；UINT_MAX 表示未绑定 */
    uint64_t              next_event;                                   /**< 最近一次编程的事件到期时间（纳秒） */
    void *private;                                                      /**< 驱动私有数据 */
};

/** @brief 每秒的纳秒数 */
#define VMM_NSEC_PER_SEC 1000000000UL

/**
 * @brief 基于设备树节点初始化的时钟芯片回调
 *
 * 参数为匹配到的设备树节点；成功返回 0，失败返回错误码。
 */
typedef int (*vmm_clock_chip_init_t)(vmm_device_tree_node_t *);

/**
 * @brief 声明基于设备树节点 ID 表的时钟芯片初始化项
 *
 * @param name 节点 ID 表项名称
 * @param compat 匹配的设备树兼容字符串
 * @param fn 匹配节点的初始化回调
 */
#define VMM_CLOCKCHIP_INIT_DECLARE(name, compat, fn) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "clockchip", "", "", compat, fn)

/**
 * @brief 计算时钟缩放运算的乘数/移位因子
 *
 * 求出一组 mult/shift，使 from 单位的计数值乘以 mult 再右移 shift
 * 位后得到 to 单位的值，并保证 maxsec 秒对应的转换范围不会溢出。
 *
 * @param mult 输出的乘数
 * @param shift 输出的右移位数
 * @param from 源计数值的频率
 * @param to 目标单位的频率
 * @param maxsec 需要支持的最大换算时长（秒）
 */
static inline void vmm_clocks_calc_mult_shift(uint32_t *mult, uint32_t *shift, uint32_t from, uint32_t to, uint32_t maxsec)
{
    uint64_t tmp;
    uint32_t sft;
    uint32_t sftacc = 32;

    /*
     * 计算限制可换算范围的移位因子：
     */
    tmp             = ((uint64_t)maxsec * from) >> 32;

    while (tmp) {
        tmp >>= 1;
        sftacc--;
    }

    /*
     * 寻找精度最佳且满足 maxsec 换算范围的移位/乘数组合：
     */
    for (sft = 32; sft > 0; sft--) {
        tmp = (uint64_t)to << sft;
        tmp += from / 2;
        tmp = udiv64(tmp, from);

        if ((tmp >> sftacc) == 0) {
            break;
        }
    }

    *mult  = tmp;
    *shift = sft;
}

/**
 * @brief 将 kHz 频率转换为时钟芯片乘数
 *
 * 结果用于把纳秒时间间隔换算为时钟周期数（向下取整）。
 *
 * @param khz 时钟芯片频率（kHz）
 * @param shift 纳秒到时钟周期换算的右移位数
 * @return 纳秒到时钟周期的乘数
 */
static inline uint32_t vmm_clock_chip_khz2mult(uint32_t khz, uint32_t shift)
{
    uint64_t tmp = ((uint64_t)khz) << shift;
    tmp          = udiv64(tmp, (uint64_t)1000000);
    return (uint32_t)tmp;
}

/**
 * @brief 将 Hz 频率转换为时钟芯片乘数
 *
 * 结果用于把纳秒时间间隔换算为时钟周期数（向下取整）。
 *
 * @param hz 时钟芯片频率（Hz）
 * @param shift 纳秒到时钟周期换算的右移位数
 * @return 纳秒到时钟周期的乘数
 */
static inline uint32_t vmm_clock_chip_hz2mult(uint32_t hz, uint32_t shift)
{
    uint64_t tmp = ((uint64_t)hz) << shift;
    tmp          = udiv64(tmp, (uint64_t)1000000000);
    return (uint32_t)tmp;
}

/**
 * @brief 获取时钟芯片的频率
 *
 * @param cc 时钟芯片结构体指针
 * @return 频率（Hz）；cc 为 NULL 时返回 0
 */
static inline uint32_t vmm_clock_chip_frequency(vmm_clock_chip_t *cc)
{
    return (cc) ? cc->freq : 0;
}

/**
 * @brief 将时钟周期差值换算为纳秒
 *
 * @param delta 时钟周期差值
 * @param cc 时钟芯片结构体指针
 * @return 换算得到的纳秒数
 */
static inline uint64_t vmm_clock_chip_delta2ns(uint64_t delta, vmm_clock_chip_t *cc)
{
    uint64_t tmp = (uint64_t)delta << cc->shift;
    return udiv64(tmp, cc->mult);
}

/**
 * @brief 设置时钟芯片的事件处理回调
 *
 * cc 或 event_handler 为 NULL 时忽略本次设置。
 *
 * @param cc 时钟芯片结构体指针
 * @param event_handler 事件处理回调函数
 */
void vmm_clock_chip_set_event_handler(vmm_clock_chip_t *cc, void (*event_handler)(vmm_clock_chip_t *));

/**
 * @brief 编程时钟芯片的定时事件
 *
 * 仅在单次触发模式下真正编程硬件；时间间隔会被限制在
 * [min_delta_ns, max_delta_ns] 范围内。
 *
 * @param cc 时钟芯片结构体指针
 * @param now_ns 当前时间（纳秒）
 * @param expires_ns 到期时间（纳秒）
 * @return 时钟芯片 set_next_event 回调的返回值；周期模式下返回 0；
 *         expires_ns 早于 now_ns 时返回 VMM_ERR_FAIL
 */
int vmm_clock_chip_program_event(vmm_clock_chip_t *cc, uint64_t now_ns, uint64_t expires_ns);

/**
 * @brief 设置时钟芯片的工作模式
 *
 * 仅当目标模式与当前模式不同时才调用硬件回调；切换到单次触发
 * 模式时若 mult 为 0 将触发内核异常。
 *
 * @param cc 时钟芯片结构体指针
 * @param mode 目标工作模式
 */
void vmm_clock_chip_set_mode(vmm_clock_chip_t *cc, vmm_clock_chip_mode_e mode);

/**
 * @brief 注册时钟芯片
 *
 * 注册后事件处理回调默认为空实现，bound_on 重置为未绑定。
 *
 * @param cc 待注册的时钟芯片
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cc 为空或该时钟芯片
 *         已注册
 */
int vmm_clock_chip_register(vmm_clock_chip_t *cc);

/**
 * @brief 注销时钟芯片
 *
 * @param cc 待注销的时钟芯片
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cc 为空或时钟芯片
 *         链表为空；VMM_ERR_NOTAVAIL 表示该时钟芯片未注册
 */
int vmm_clock_chip_unregister(vmm_clock_chip_t *cc);

/**
 * @brief 为指定主机 CPU 绑定评分最高的空闲时钟芯片
 *
 * 候选芯片须未绑定且其 cpumask 覆盖该 CPU；绑定成功后会把芯片的
 * 中断亲和性设置为该 CPU。
 *
 * @param host_cpu 主机 CPU 编号
 * @return 绑定的时钟芯片；无可用芯片或 CPU 编号越界时返回 NULL
 */
vmm_clock_chip_t *vmm_clock_chip_bind_best(uint32_t host_cpu);

/**
 * @brief 解绑时钟芯片
 *
 * @param cc 待解绑的时钟芯片
 * @return VMM_OK 表示成功；VMM_ERR_INVALID 表示 cc 为空
 */
int vmm_clock_chip_unbind(vmm_clock_chip_t *cc);

/**
 * @brief 按索引获取时钟芯片
 *
 * @param index 时钟芯片链表中的索引（从 0 开始）
 * @return 对应的时钟芯片；索引越界时返回 NULL
 */
vmm_clock_chip_t *vmm_clock_chip_get(int index);

/**
 * @brief 获取已注册时钟芯片的数量
 *
 * @return 时钟芯片数量
 */
uint32_t vmm_clock_chip_count(void);

/**
 * @brief 初始化时钟芯片管理器
 *
 * 初始化链表与锁，创建设备树节点 ID 匹配表并探测匹配节点，最后
 * 注册 CPU 热插拔通知器以完成架构相关的初始化。
 *
 * @return VMM_OK 表示成功；否则返回 CPU 热插拔通知器注册的错误码
 */
int vmm_clock_chip_init(void);

#endif
