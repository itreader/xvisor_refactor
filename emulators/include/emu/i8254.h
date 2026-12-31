/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file i8254.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief Definitions related to i8254 PIT
 *
 * This and other PIT related files have largely been adapted
 * from Qemu hw/timer/i8254*
 *
 * Copyright (c) 2003-2004 Fabrice Bellard
 */

#ifndef _I8254_EMU_H
#define _I8254_EMU_H

#include <vmm_error.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/** @brief PIT 频率（Hz），即 8254 计数器输入时钟 1.193182MHz */
#define PIT_FREQ 1193182

/**
 * @brief          PIT 通道的外部可见信息
 *
 * @details        作为 pit_get_channel_info_common() 的输出结构，
 *                 供 HPET 等需要观察 PIT 通道状态的模块使用。
 */
typedef struct pit_channel_info {
    int gate; /**< 通道 GATE 输入电平 */
    int mode; /**< 通道工作模式（0..5） */
    int initial_count; /**< 最近一次装载的计数初值，0 表示 65536 */
    int out; /**< 通道 OUT 输出电平 */
} pit_channel_info_t;

/**
 * @brief          PIT 单个计数器通道的模拟状态
 *
 * @details        count 保存当前计数值（可能为 65536）；读写端口按 rw_mode
 *                 与 read_state/write_state 组合分多次锁存；count_load_time
 *                 记录计数起点时间戳，配合 mode 推算 OUT 翻转时刻与
 *                 next_transition_time，从而驱动 irq_timer。
 */
typedef struct pit_channel_state {
    int               count; /* can be 65536 */ /**< 当前计数值，允许为 65536 */
    uint16_t          latched_count; /**< 锁存等待读出的计数值 */
    uint8_t           count_latched; /**< 计数值已被锁存 */
    uint8_t           status_latched; /**< 状态字节已被锁存 */
    uint8_t           status; /**< 最近一次读出的状态字节 */
    uint8_t           read_state; /**< 读计数值的多字节序列进度 */
    uint8_t           write_state; /**< 写计数值的多字节序列进度 */
    uint8_t           write_latch; /**< 已写入但尚未组合的半字节 */
    uint8_t           rw_mode; /**< 读/写方式位（控制寄存器 bit[6:7]） */
    uint8_t           mode; /**< 计数器工作模式（控制寄存器 bit[1:3]） */
    uint8_t           bcd;  /* not supported */ /**< BCD 计数模式位，本实现未支持 */
    uint8_t           gate; /* timer start */ /**< GATE 输入电平，用于启停计数 */
    int64_t           count_load_time; /**< 计数起点的时间戳（纳秒） */
    /* irq handling */
    int64_t           next_transition_time; /**< OUT 下一次翻转的绝对时间戳 */
    vmm_timer_event_t irq_timer; /**< 用于注入本通道中断的定时器事件 */
    vmm_spinlock_t    channel_lock; /**< 保护本通道状态的自旋锁 */
    uint32_t          irq; /**< 本通道连接的中断号 */
    uint32_t          irq_disabled; /**< 中断被屏蔽（HPET legacy 模式）标志 */
    struct vmm_guest *guest; /**< 所属游客实例 */
} pit_channel_state_t;

/** @brief PIT 公共状态：三个计数器通道 */
typedef struct pit_common_state {
    pit_channel_state_t channels[3]; /**< 通道 0/1/2 的状态数组 */
} pit_common_state_t;

/**
 * @brief          计算给定时刻通道 OUT 引脚的电平
 *
 * @details        依据 mode、rw_mode、gate 与 count_load_time 反推计数差值，
 *                 模式 0/4 由计数是否耗尽决定输出，模式 2/3 由计数值所处半周期
 *                 决定，模式 1/5 由是否触发一次门控周期决定。
 *
 */
int     pit_get_out(pit_channel_state_t *s, int64_t current_time);

/**
 * @brief          推算通道 OUT 下一次翻转的时刻
 *
 * @details        按工作模式计算下一个下降沿或上升沿对应的时间戳，并把结果
 *                 写入 s->next_transition_time 作为返回值的依据；
 *                 对不再产生翻转的模式返回 -1。
 *
 *
 */
int64_t pit_get_next_transition_time(pit_channel_state_t *s, int64_t current_time);

/**
 * @brief          导出通道的 gate/mode/initial_count/out 信息
 *
 * @details        在通道锁外读取状态并填入 info，out 按当前时间求值；
 *                 计数为 0 时按 65536 上报。
 *
 */
void    pit_get_channel_info_common(pit_common_state_t *s, pit_channel_state_t *sc, pit_channel_info_t *info);

/**
 * @brief          复位 PIT 三个通道的公共状态
 *
 * @details        把各通道置为模式 3、计数值 0x10000 并以当前时间戳作为计数
 *                 起点；GATE 除通道 2 置 0 外其余置 1。仅通道 0 在未屏蔽中断时
 *                 重新推算 next_transition_time，不停止已挂起的 irq_timer。
 *
 */
void    pit_reset_common(pit_common_state_t *s);
// void pit_set_gate(ISADevice *dev, int channel, int val);
// void pit_get_channel_info(ISADevice *dev, int channel, PITChannelInfo *info);

#endif /* !_I8254_EMU_H */
