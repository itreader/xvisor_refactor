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
 * @file vmm_clocksource.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 无状态时钟源（Clock Source）接口
 *
 * @details 时钟源封装底层周期计数器，提供读取、周期到纳秒换算以及
 *          注册/查找接口；时间计数器（vmm_timecounter）在时钟源之上
 *          维护持续递增的纳秒计数。
 */
#ifndef _VMM_CLOCKSOURCE_H__
#define _VMM_CLOCKSOURCE_H__

#include <libs/list.h>
#include <libs/mathlib.h>
#include <vmm_device_tree.h>
#include <vmm_types.h>

struct vmm_clocksource;
typedef struct vmm_clocksource vmm_clocksource_t;

/**
 * @brief 定时器子系统的时钟源硬件抽象
 *
 * 提供对底层硬件基本无状态的访问接口，用于跟踪流逝的时间。
 */
struct vmm_clocksource {
    double_list_t head;                         /**< 注册到时钟源管理器的链表节点 */
    const char   *name;                         /**< 时钟源名称（注册时用于唯一性判断） */
    int           rating;                       /**< 选择时钟源时的评分（越高越好）。为避免评分膨胀，可参考：
                                                 *   1-99：不适合实际使用，仅用于启动和测试；
                                                 *   100-199：基本可用；
                                                 *   200-299：良好，正确且可用；
                                                 *   300-399：理想，较快且准确；
                                                 *   400-499：完美，有则必选。 */
    uint64_t      mask;                         /**< 非 64 位计数器做补码减法时的位掩码 */
    uint32_t      freq;                         /**< 计数器运行频率（Hz） */
    uint32_t      mult;                         /**< 周期到纳秒换算的乘数 */
    uint32_t      shift;                        /**< 周期到纳秒换算的右移位数（2 的幂） */
    uint64_t (*read)(vmm_clocksource_t *cs);    /**< 读取当前周期计数值的回调 */
    int (*enable)(vmm_clocksource_t *cs);       /**< 可选的启用时钟源回调 */
    void (*disable)(vmm_clocksource_t *cs);     /**< 可选的禁用时钟源回调 */
    void (*clocksource)(vmm_clocksource_t *cs); /**< 可选的时钟源回调（当前核心代码未调用） */
    void (*resume)(vmm_clocksource_t *cs);      /**< 可选的恢复回调 */
    void *private;                              /**< 驱动私有数据 */
};

/**
 * @brief 根据计数器位数生成回绕掩码
 *
 * @param bits 计数器位数
 */
#define VMM_CLOCKSOURCE_MASK(bits) (uint64_t)((bits) < 64 ? ((1ULL << (bits)) - 1) : -1)

/**
 * @brief 基于设备树节点初始化的时钟源回调
 *
 * 参数为匹配到的设备树节点；成功返回 0，失败返回错误码。
 */
typedef int (*vmm_clocksource_init_t)(vmm_device_tree_node_t *);

/**
 * @brief 声明基于设备树节点 ID 表的时钟源初始化项
 *
 * @param name 节点 ID 表项名称
 * @param compat 匹配的设备树兼容字符串
 * @param fn 匹配节点的初始化回调
 */
#define VMM_CLOCKSOURCE_INIT_DECLARE(name, compat, fn) VMM_DEVICE_TREE_NIDTBL_ENTRY(name, "clocksource", "", "", compat, fn)

/**
 * @brief 基于时钟源的纳秒时间计数器
 *
 * 保存 vmm_timecounter_read() 检测时钟源回绕所需的状态，使用
 * vmm_timecounter_init() 初始化。使用方需负责初始化底层时钟源硬件、
 * 处理加锁问题，并保证读取频率高于时钟源的回绕周期。纳秒计数大约
 * 585 年后才会回绕。
 */
struct vmm_timecounter {
    vmm_clocksource_t *cs;          /**< 本实例使用的周期计数器（时钟源） */
    uint64_t           cycles_last; /**< vmm_timecounter_read() 最近一次看到的周期计数值 */
    uint64_t           nsec;        /**< 持续递增的纳秒计数 */
};

typedef struct vmm_timecounter vmm_timecounter_t;

/**
 * @brief 将 kHz 频率转换为时钟源乘数
 *
 * 计算结果满足：周期差值乘以该乘数再右移 shift 位即得到纳秒数，
 * 换算时做了四舍五入。
 *
 * @param khz 时钟源频率（kHz）
 * @param shift 周期到纳秒换算的右移位数
 * @return 周期到纳秒换算的乘数
 */
static inline uint32_t vmm_clocksource_khz2mult(uint32_t khz, uint32_t shift)
{
    uint64_t tmp = ((uint64_t)1000000) << shift;
    tmp += khz >> 1;
    tmp = udiv64(tmp, khz);
    return (uint32_t)tmp;
}

/**
 * @brief 将 Hz 频率转换为时钟源乘数
 *
 * 计算结果满足：周期差值乘以该乘数再右移 shift 位即得到纳秒数，
 * 换算时做了四舍五入。
 *
 * @param hz 时钟源频率（Hz）
 * @param shift 周期到纳秒换算的右移位数
 * @return 周期到纳秒换算的乘数
 */
static inline uint32_t vmm_clocksource_hz2mult(uint32_t hz, uint32_t shift)
{
    uint64_t tmp = ((uint64_t)1000000000) << shift;
    tmp += hz >> 1;
    tmp = udiv64(tmp, hz);
    return (uint32_t)tmp;
}

/**
 * @brief 将周期差值换算为纳秒
 *
 * @param cycles 周期差值
 * @param mult 周期到纳秒换算的乘数
 * @param shift 周期到纳秒换算的右移位数
 */
#define vmm_clocksource_delta2nsecs(cycles, mult, shift) (((cycles) * (mult)) >> (shift))

/**
 * @brief 获取时间计数器所用时钟源的频率
 *
 * @param tc 时钟计数器指针
 * @return 时钟源频率（Hz）；tc 或其时钟源为空时返回 0
 */
uint32_t vmm_timecounter_clocksource_frequency(vmm_timecounter_t *tc);

/**
 * @brief 读取时间计数器当前值
 *
 * 读取硬件周期计数，累加自上次读取以来经过的纳秒数，并更新
 * cycles_last 以防止时钟源回绕造成误差。
 *
 * @param tc 时钟计数器指针
 * @return 当前累计纳秒计数；tc 或其时钟源为空时返回 0
 */
uint64_t vmm_timecounter_read(vmm_timecounter_t *tc);

#if defined(CONFIG_PROFILE)
/**
 * @brief 读取时间计数器用于性能分析
 *
 * 不更新 tc 的 cycles_last 与 nsec 成员，避免性能分析期间修改
 * 结构体状态导致系统挂死。
 *
 * @param tc 时钟计数器指针
 * @return 当前纳秒计数；tc 或其时钟源为空时返回 0
 */
uint64_t vmm_timecounter_read_for_profile(vmm_timecounter_t *tc);
#endif

/**
 * @brief 启动时间计数器
 *
 * 仅在时钟源提供 enable 回调时调用硬件。
 *
 * @param tc 时钟计数器指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 */
int vmm_timecounter_start(vmm_timecounter_t *tc);

/**
 * @brief 停止时间计数器
 *
 * 仅在时钟源提供 disable 回调时调用硬件。
 *
 * @param tc 时钟计数器指针
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 */
int vmm_timecounter_stop(vmm_timecounter_t *tc);

/**
 * @brief 初始化时间计数器
 *
 * @param tc 时钟计数器指针
 * @param cs 关联的时钟源
 * @param start_nsec 初始纳秒计数
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示参数非法
 */
int vmm_timecounter_init(vmm_timecounter_t *tc, vmm_clocksource_t *cs, uint64_t start_nsec);

/**
 * @brief 注册时钟源
 *
 * 以名称作为唯一性判断依据。
 *
 * @param cs 待注册的时钟源
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cs 为空或同名时钟源
 *         已存在
 */
int vmm_clocksource_register(vmm_clocksource_t *cs);

/**
 * @brief 注销时钟源
 *
 * 以名称作为匹配依据。
 *
 * @param cs 待注销的时钟源
 * @return VMM_OK 表示成功；VMM_ERR_FAIL 表示 cs 为空或时钟源链表
 *         为空；VMM_ERR_NOTAVAIL 表示该时钟源未注册
 */
int vmm_clocksource_unregister(vmm_clocksource_t *cs);

/**
 * @brief 获取评分最高的时钟源
 *
 * @return 评分最高的时钟源；无已注册时钟源时返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_best(void);

/**
 * @brief 按名称查找时钟源
 *
 * @param name 时钟源名称
 * @return 匹配的时钟源；未找到或 name 为空时返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_find(const char *name);

/**
 * @brief 按索引获取时钟源
 *
 * @param index 时钟源链表中的索引（从 0 开始）
 * @return 对应的时钟源；索引越界时返回 NULL
 */
vmm_clocksource_t *vmm_clocksource_get(int index);

/**
 * @brief 获取已注册时钟源的数量
 *
 * @return 时钟源数量
 */
uint32_t vmm_clocksource_count(void);

/**
 * @brief 初始化时钟源子系统
 *
 * 初始化链表与锁，创建设备树节点 ID 匹配表，调用架构初始化并
 * 探测匹配的时钟源节点。
 *
 * @return VMM_OK 表示成功；否则返回架构初始化的错误码
 */
int vmm_clocksource_init(void);

#endif
