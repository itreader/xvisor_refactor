/**
 * Copyright (c) 2012 Himanshu Chauhan.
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
 * @file hpet.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Declarations related to HPET code.
 */

#ifndef __HPET_H
#define __HPET_H

#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_types.h>

#define HPET_CAP_LEGACY_SUPPORT        (0x01UL << 0)
#define HPET_CAP_FSB_DELIVERY          (0x01UL << 1)

#define HPET_GEN_CAP_ID_BASE           (0x00)
#define HPET_GEN_CONF_BASE             (0x10)
#define HPET_GEN_INT_STATUS_BASE       (0x20)
#define HPET_GEN_MAIN_CNTR_BASE        (0xF0)
#define HPET_TIMER_N_CONF_BASE(__n)    (0x100 + 0x20 * __n)
#define HPET_TIMER_N_COMP_BASE(__n)    (0x108 + 0x20 * __n)

#define HPET_BLOCK_REV_ID(x)           (((uint64_t)x) & 0xFFUL)
#define HPET_BLOCK_NR_TIMERS(x)        ((((uint64_t)x) >> 8) & 0x1fUL)
#define HPET_BLOCK_CNTR_SIZE(x)        (((((uint64_t)x) >> 13) & 0x1UL) ? 64 : 32)
#define HPET_BLOCK_HAS_LEGACY_ROUTE(x) ((((uint64_t)x) >> 15) & 0x1UL)
#define HPET_BLOCK_CLK_PERIOD(x)       ((((uint64_t)x) >> 32) & 0xFFFFFFFFUL)

#define HPET_TIMER_PERIODIC            (0x01UL << 0)
#define HPET_TIMER_INT_TO_FSB          (0x01UL << 1)
#define HPET_TIMER_FORCE_32BIT         (0x01UL << 2)
#define HPET_TIMER_INT_EDGE            (0x01UL << 3)

typedef uint32_t timer_id_t;
#define HPET_TIMER_NR_BITS          (4) /* 4 bits to store timer index */
#define HPET_BLOCK_NR_BITS          (4) /* 4 bits to store timer hpet block */
#define HPET_TIMER_BLOCK_SHIFT      (HPET_TIMER_NR_BITS)
#define HPET_TIMER_CHIP_SHIFT       (HPET_TIMER_NR_BITS + HPET_TIMER_BLOCK_SHIFT)
#define HPET_TIMER_MASK             (0xFUL)
#define HPET_TIMER_BLOCK_MASK       (0xFUL << HPET_TIMER_BLOCK_SHIFT)
#define HPET_TIMER_CHIP_MASK        (0xFUL << HPET_TIMER_CHIP_SHIFT)
#define HPET_TIMER_BLOCK(_timer_id) ((_timer_id & HPET_TIMER_BLOCK_MASK) >> HPET_TIMER_BLOCK_SHIFT)
#define HPET_TIMER(_timer_id)       ((_timer_id & HPET_TIMER_MASK))
#define HPET_TIMER_CHIP(_timer_id)  ((_timer_id & HPET_TIMER_CHIP_MASK) >> HPET_TIMER_CHIP_SHIFT)
#define MK_TIMER_ID(_chip, _block, _timer)                                                                                                           \
    ((timer_id_t)((_chip << HPET_TIMER_CHIP_SHIFT) | (_block << HPET_TIMER_BLOCK_SHIFT) | (_timer & HPET_TIMER_MASK)))

#define DEFAULT_HPET_SYS_TIMER MK_TIMER_ID(0, 0, 0) /* system timer (chip 0, block 0, timer 0) */

/************************************************************************
 * The system can have multiple HPET chips. Each chip can have upto 8
 * timer blocks. Each block can have upto 32 timers.
 ************************************************************************/
struct hpet_devices {
    int           nr_chips;  /* Number of physical HPET on mother board */
    double_list_t chip_list; /* List of all such chips */
};

struct hpet_chip {
    uint32_t             chip_id;
    uint32_t             nr_blocks;
    double_list_t        head;
    double_list_t        block_list; /* list of all blocks in chip. */
    struct hpet_devices *parent;     /* parent HPET device */
};

struct hpet_block {
    uint32_t          block_id;
    uint32_t          nr_timers;    /* Number of timers in this block */
    physical_addr_t   pbase;        /* physical base of the block */
    virtual_addr_t    vbase;        /* virtual base */
    uint64_t          capabilities; /* capabilities of the block */
    double_list_t     head;
    double_list_t     timer_list;   /* list of timers in this block */
    struct hpet_chip *parent;       /* parent hpet chip */
};

struct hpet_timer {
    uint32_t           timer_id;
    uint32_t           armed;
    uint64_t           conf_cap;
    uint32_t           is_busy;     /* If under use */
    uint64_t           hpet_period; /* femto sec */
    uint64_t           hpet_freq;
    vmm_clock_chip_t   clock_chip;  /* clock chip for this timer */
    vmm_clocksource_t  clock_src;   /* clock source for this timer */
    double_list_t      head;
    struct hpet_block *parent;      /* parent block of this timer */
};

/**
 * @brief 初始化并注册基于 HPET 主计数器的时钟源
 *
 * @details 填充时钟源的名称、评级、计数位宽掩码、频率与 mult/shift，
 *          以及 read / enable / disable 操作；随后启动主计数器并连续
 *          读取两次确认计数器可正常递增，最后停止计数器、清零并注册。
 *          实际固定使用 DEFAULT_HPET_SYS_TIMER，参数 timer_id 未被使用。
 *
 * @param timer_id 定时器 ID（当前实现未使用）
 * @param chip_name 时钟源名称
 * @return 定时器不存在时返回 VMM_ERR_NODEV，否则返回 vmm_clocksource_register() 的结果
 */
int __init hpet_clocksource_init(timer_id_t timer_id, const char *chip_name);

/**
 * @brief 初始化并注册指定 HPET 定时器对应的时钟芯片
 *
 * @details 先停止并清零主计数器，再按 legacy 模式或中断路由位图确定
 *          中断引脚，初始化定时器配置后填充时钟芯片的各项参数与
 *          set_mode / set_next_event 操作，最后注册时钟芯片并绑定中断。
 *
 * @param timer_id 定时器 ID（编码了芯片、块与定时器号）
 * @param chip_name 时钟芯片名称，同时用于中断注册与链表匹配
 * @param target_cpu 处理该定时器中断的目标 CPU 编号（SMP 配置下使用）
 * @return 定时器不存在时返回 VMM_ERR_NODEV；SMP 下中断亲和性设置失败透传错误码；成功返回 VMM_OK
 */
int hpet_clock_chip_init(timer_id_t timer_id, const char *chip_name, uint32_t target_cpu);

/**
 * @brief 从设备树枚举 HPET 芯片、块与定时器并注册系统定时器操作
 *
 * @details 期望流程是读取 HPET 芯片数量、映射各块基地址、解析能力寄存器
 *          与定时器周期并挂入链表，最后注册 hpet_sys_timer_ops。当前实现
 *          在函数开头即返回失败，其后枚举与注册代码全部不可达。
 *
 * @return 恒为 VMM_ERR_FAIL
 */
int hpet_init(void);

#endif /* __HPET_H */
