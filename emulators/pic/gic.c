/**
 * Copyright (c) 2011 Anup Patel.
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
 * @file gic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief GIC（通用中断控制器）模拟器
 *
 * @details 本文件模拟 GICv2：分发器（Distributor）维护每个中断的使能、
 *          等待、激活、优先级、目标 CPU 与触发方式等状态；CPU 接口
 *          （CPU Interface）按 CPU 维护使能、优先级屏蔽、正在运行与最高
 *          优先级等待中断等状态。中断经设备模拟框架的 irqchip 句柄进入，
 *          由 gic_update() 选出优先级最高且未被屏蔽者向 vCPU（或父 PIC）
 *          拉高，读取 ACK 寄存器应答、写入 EOI 寄存器结束。源码主要移植
 *          自 QEMU hw/intc/arm_gic.c。
 *
 * ARM Generic/Distributed Interrupt Controller.
 *
 * Copyright (c) 2006-2007 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <emu/gic_emulator.h>
#include <libs/stringlib.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_manager.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_vcpu_irq.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "GICv2 Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      gic_emulator_init
#define MODULE_EXIT      gic_emulator_exit

/** @name GIC 建模规模上限
 *  @{
 */
#define GIC_MAX_NCPU 8   /**< 支持的最大 vCPU（CPU 接口）个数 */
#define GIC_MAX_NIRQ 256 /**< 支持的最大中断号线数，同时决定中断位图宽度 */
/** @} */

/** @brief 模拟寄存器窗口描述：相对设备基址的偏移与长度 */
struct memory_region {
    uint32_t offset; /**< 窗口起始偏移 */
    uint32_t length; /**< 窗口长度（字节） */
};

/**
 * @brief 单条中断线的分发器状态
 *
 * @details enabled/pending/active/level/target 均为按 CPU 编号取位的位图
 *          （宽度 GIC_MAX_NCPU）；priority 与 trigger 对所有 CPU 共享。
 */
struct gic_irq_state {
    uint32_t enabled : GIC_MAX_NCPU; /**< 各 CPU 是否使能该中断 */
    uint32_t pending : GIC_MAX_NCPU; /**< 各 CPU 上该中断是否处于等待状态 */
    uint32_t active : GIC_MAX_NCPU;  /**< 各 CPU 上该中断是否正在服务 */
    uint32_t level : GIC_MAX_NCPU;   /**< 各 CPU 采样到的中断原始电平 */
    uint32_t target : GIC_MAX_NCPU;  /**< 1:N 模式下的目标 CPU 位图 */
    uint32_t priority : 8;           /**< 中断优先级（0 最高），仅 SPI 使用 */
    uint32_t model    : 1;           /**< 分发模型：0 = 1:1（单目标），1 = 1:N（多目标） */
    uint32_t trigger  : 1;           /**< 触发方式：0 = 电平触发，非 0 = 边沿触发 */
};

/**
 * @brief 单个 CPU 的 CPU 接口状态
 *
 * @details running_irq / running_priority 描述当前应答未完成的中断；
 *          last_active[] 以"前一个正在运行的中断"构成嵌套链，供 EOI 时
 *          回退到上层中断；1023 在各项中均表示"无中断/伪中断"。
 */
struct gic_cpu_state {
    vmm_rwlock_t cpu_lock;             /**< 保护本结构的读写锁（同时关中断） */
    uint8_t      parent_irq;           /**< 向 vCPU 或父 PIC 投递时使用的中断号 */
    bool         enabled;              /**< CPU 接口使能（CTLR） */
    uint16_t     priority_mask;        /**< 优先级屏蔽阈值（PMR），高于该值的中断被屏蔽 */
    uint16_t     running_irq;          /**< 当前正在运行（已应答未完成）的中断号 */
    uint16_t     running_priority;     /**< 当前运行中断的优先级，1023 号时为 0x100 */
    uint16_t     current_pending;      /**< gic_update() 选出的最高优先级等待中断号 */
    uint16_t     last_active[GIC_MAX_NIRQ]; /**< 中断嵌套链：应答时的上一层 running_irq */
    uint8_t      priority[32];         /**< 0~31 号中断（SGI/PPI）的 per-CPU 优先级 */
};

/**
 * @brief GIC 实例整体状态
 *
 * @details 中断号在框架中按 base_irq 偏移映射：外部 irq 减去 base_irq 才是
 *          本结构内部索引，因此 irq_state[] 的 0~31 项对应 SGI/PPI。
 */
struct gic_state {
    struct vmm_guest *guest;

    /* 静态配置 */
    enum gic_type type;        /**< GIC 变体类型，用于选取 gic_configs 行 */
    bool          is_child_pic; /**< TRUE 表示作为子 PIC，中断向上级 PIC 上报 */

    /* 芯片信息 */
    bool    enabled; /**< 分发器总开关（ICDCTR） */
    uint8_t id[8];   /**< Peripheral/Component ID 寄存器值，读 0xFE0~0xFFF 返回 */

    /* CPU 接口 */
    uint8_t              num_cpu;                     /**< 建模的 CPU 接口个数 */
    struct memory_region cpu;                         /**< CPU 接口寄存器窗口 */
    struct gic_cpu_state cpu_state[GIC_MAX_NCPU];     /**< 每 CPU 的接口状态 */

    /* 分发控制 */
    uint8_t              num_irq;                     /**< 建模的中断线数量 */
    uint8_t              base_irq;                    /**< 框架中断号的起始偏移 */
    struct memory_region dist;                        /**< 分发器寄存器窗口 */
    vmm_rwlock_t         dist_lock;                   /**< 保护 irq_state[] 的读写锁 */
    struct gic_irq_state irq_state[GIC_MAX_NIRQ];     /**< 每条中断线的状态 */
};

/**
 * @name GIC 状态访问宏
 * @{
 * cm 为 CPU 位图；SET/CLEAR 按位图置位或清位，TEST 返回位图与结果；
 * 优先级读取时 0~31 号中断取自 per-CPU 数组，其余取自共享字段。
 */
#define GIC_ALL_CPU_MASK(s)           ((1 << (s)->num_cpu) - 1)
#define GIC_NUM_CPU(s)                ((s)->num_cpu)
#define GIC_NUM_IRQ(s)                ((s)->num_irq)
#define GIC_BASE_IRQ(s)               ((s)->base_irq)
#define GIC_SET_ENABLED(s, irq, cm)   (s)->irq_state[irq].enabled |= (cm)
#define GIC_CLEAR_ENABLED(s, irq, cm) (s)->irq_state[irq].enabled &= ~(cm)
#define GIC_TEST_ENABLED(s, irq, cm)  ((s)->irq_state[irq].enabled & (cm))
#define GIC_SET_PENDING(s, irq, cm)   (s)->irq_state[irq].pending |= (cm)
#define GIC_CLEAR_PENDING(s, irq, cm) (s)->irq_state[irq].pending &= ~(cm)
#define GIC_TEST_PENDING(s, irq, cm)  ((s)->irq_state[irq].pending & (cm))
#define GIC_SET_ACTIVE(s, irq, cm)    (s)->irq_state[irq].active |= (cm)
#define GIC_CLEAR_ACTIVE(s, irq, cm)  (s)->irq_state[irq].active &= ~(cm)
#define GIC_TEST_ACTIVE(s, irq, cm)   ((s)->irq_state[irq].active & (cm))
#define GIC_SET_MODEL(s, irq)         (s)->irq_state[irq].model = 1
#define GIC_CLEAR_MODEL(s, irq)       (s)->irq_state[irq].model = 0
#define GIC_TEST_MODEL(s, irq)        (s)->irq_state[irq].model
#define GIC_SET_LEVEL(s, irq, cm)     (s)->irq_state[irq].level |= (cm)
#define GIC_CLEAR_LEVEL(s, irq, cm)   (s)->irq_state[irq].level &= ~(cm)
#define GIC_TEST_LEVEL(s, irq, cm)    ((s)->irq_state[irq].level & (cm))
#define GIC_SET_TRIGGER(s, irq)       (s)->irq_state[irq].trigger = 1
#define GIC_CLEAR_TRIGGER(s, irq)     (s)->irq_state[irq].trigger = 0
#define GIC_TEST_TRIGGER(s, irq)      (s)->irq_state[irq].trigger
#define GIC_GET_PRIORITY(s, irq, cpu) (((irq) < 32) ? (s)->cpu_state[cpu].priority[irq] : (s)->irq_state[irq].priority)
#define GIC_TARGET(s, irq)            (s)->irq_state[irq].target
/** @} */

/**
 * @brief          重新评估各 CPU 的最高优先级等待中断并向上投递电平
 *
 * @details        对每个 CPU：先把 current_pending 复位为 1023（无中断），
 *                 再在分发器已总开启且该 CPU 接口已开启的前提下，遍历所有
 *                 中断线，找出"已使能且已等待"且优先级数值最小（最高）者。
 *                 仅当该优先级高于（数值小于）CPU 的优先级屏蔽阈值时才记入
 *                 current_pending；若它还高于当前正在运行中断的优先级，则
 *                 输出电平 level 置 1。最后：子 PIC 形态直接按 CPU 向上级
 *                 中断线拉高/拉低，否则对相应 vCPU 执行 assert/deassert。
 *
 * @param[in,out]  s GIC 状态指针
 *
 * @note           分发器或某 CPU 接口未开启时使用 break 提前结束循环，
 *                 因此其序号更大的 CPU 不会被更新（沿用 QEMU 行为）。
 */
static void gic_update(struct gic_state *s)
{
    irq_flags_t           dist_flags, cpu_flags;
    int                   best_irq, best_prio;
    int                   irq, level, cpu, cm;
    vmm_vcpu_t           *vcpu;
    struct gic_cpu_state *cpu_state;

    for (cpu = 0; cpu < GIC_NUM_CPU(s); cpu++) {
        cpu_state = &s->cpu_state[cpu];
        cm        = 1 << cpu;

        vmm_write_lock_irq_save(&cpu_state->cpu_lock, cpu_flags);

        cpu_state->current_pending = 1023;

        if (!s->enabled || !cpu_state->enabled) {
            vmm_write_unlock_irq_restore(&cpu_state->cpu_lock, cpu_flags);

            if (s->is_child_pic) {
                vmm_device_emulate_emulate_per_cpu_irq(s->guest, cpu_state->parent_irq, cpu, 0);
            }

            break;
        }

        best_prio = 0x100;
        best_irq  = 1023;

        vmm_read_lock_irq_save(&s->dist_lock, dist_flags);

        for (irq = 0; irq < GIC_NUM_IRQ(s); irq++) {
            if (GIC_TEST_ENABLED(s, irq, cm) && GIC_TEST_PENDING(s, irq, cm)) {
                if (GIC_GET_PRIORITY(s, irq, cpu) < best_prio) {
                    best_prio = GIC_GET_PRIORITY(s, irq, cpu);
                    best_irq  = irq;
                }
            }
        }

        vmm_read_unlock_irq_restore(&s->dist_lock, dist_flags);

        level = 0;

        if (best_prio < cpu_state->priority_mask) {
            cpu_state->current_pending = best_irq;

            if (best_prio < cpu_state->running_priority) {
                level = 1;
            }
        }

        vmm_write_unlock_irq_restore(&cpu_state->cpu_lock, cpu_flags);

        if (s->is_child_pic) {
            /* 向父 PIC 拉高本级中断 */
            vmm_device_emulate_emulate_per_cpu_irq(s->guest, cpu_state->parent_irq, cpu, level);
        } else {
            vcpu = vmm_manager_guest_vcpu(s->guest, cpu);

            if (level && vcpu) {
                /* 向 vCPU 拉高中断 */
                vmm_vcpu_irq_assert(vcpu, cpu_state->parent_irq, 0x0);
            }

            if (!level && vcpu) {
                /* 向 vCPU 释放中断 */
                vmm_vcpu_irq_deassert(vcpu, cpu_state->parent_irq);
            }
        }
    }
}

/**
 * @brief          设备模拟框架的中断入口：更新中断电平并按需置等待位
 *
 * @details        先把框架中断号减去 base_irq 换算为内部索引；0~31 号
 *                 （SGI/PPI）只作用于当前 CPU，其余（SPI）的作用范围取
 *                 所有 CPU、目标位图取自 GIC_TARGET。采样电平与传入电平
 *                 相同则直接返回。电平为 1 时记录 level，并在中断为边沿
 *                 触发或已使能时置起目标 CPU 的 pending；电平为 0 时仅
 *                 清除 level。最后调用 gic_update() 重新投递。
 *
 * @param[in]      irq   设备模拟框架的全局中断号（含 base_irq 偏移）
 * @param[in]      cpu   产生中断的 CPU 编号，用于 SGI/PPI 定位
 * @param[in]      level 中断电平：0 表示释放，非 0 表示拉高
 * @param[in]      opaque GIC 状态指针（注册 irqchip 时传入的私有数据）
 *
 * @note           换算后的 irq 未再次与 GIC_NUM_IRQ 比较，越界的中断号会
 *                 直接访问 irq_state[]，见代码问题报告。
 */
static void gic_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    irq_flags_t       flags;
    int               cm, target;
    struct gic_state *s = opaque;

    irq -= GIC_BASE_IRQ(s);

    if (irq < 32) {
        /* SGI/PPI：仅影响触发它的这个 CPU */
        cm = target = (1 << cpu);
    } else {
        /* SPI：状态覆盖所有 CPU，目标 CPU 由分发器 target 位图决定 */
        cm     = GIC_ALL_CPU_MASK(s);
        target = GIC_TARGET(s, irq);
    }

    vmm_write_lock_irq_save(&s->dist_lock, flags);

    if (level == GIC_TEST_LEVEL(s, irq, cm)) {
        vmm_write_unlock_irq_restore(&s->dist_lock, flags);
        return;
    }

    if (level) {
        GIC_SET_LEVEL(s, irq, cm);

        if (GIC_TEST_TRIGGER(s, irq) || GIC_TEST_ENABLED(s, irq, cm)) {
            GIC_SET_PENDING(s, irq, target);
        }
    } else {
        GIC_CLEAR_LEVEL(s, irq, cm);
    }

    vmm_write_unlock_irq_restore(&s->dist_lock, flags);

    gic_update(s);
}

/**
 * @brief          设置某 CPU 当前正在运行的中断及其优先级
 *
 * @param[in,out]  s   GIC 状态指针
 * @param[in]      cpu 目标 CPU 编号
 * @param[in]      irq 新的运行中断号；1023 表示无运行中断
 */
static void gic_set_running_irq(struct gic_state *s, int cpu, int irq)
{
    struct gic_cpu_state *cpu_state = &s->cpu_state[cpu];

    cpu_state->running_irq          = irq;

    if (irq == 1023) {
        cpu_state->running_priority = 0x100;
    } else {
        cpu_state->running_priority = GIC_GET_PRIORITY(s, irq, cpu);
    }
}

/**
 * @brief          应答（Acknowledge）当前 CPU 的最高优先级等待中断
 *
 * @details        取 gic_update() 选定的 current_pending：若其为 1023 或
 *                 优先级不高于（数值不小于）当前运行中断的优先级，则视为
 *                 伪中断直接返回 1023。否则把该中断的 last_active 记为旧的
 *                 running_irq 以形成嵌套链，清除其 pending 位（1:N 模型下
 *                 清除所有 CPU，否则仅清除本 CPU；电平触发的中断稍后会重新
 *                 置起），更新运行中断，并在非伪中断时重新执行 gic_update()。
 *
 * @param[in,out]  s   GIC 状态指针
 * @param[in]      cpu 执行应答的 CPU 编号
 *
 * @return         被应答的中断号；无有效中断可应答时返回 1023（伪中断）
 *
 * @note           调用方需保证 cpu 与中断号在建模范围内。
 */
static uint32_t gic_acknowledge_irq(struct gic_state *s, int cpu)
{
    int                   new_irq;
    int                   cm = 1 << cpu;
    irq_flags_t           dist_flags, cpu_flags;
    struct gic_cpu_state *cpu_state = &s->cpu_state[cpu];

    vmm_write_lock_irq_save(&cpu_state->cpu_lock, cpu_flags);

    new_irq = cpu_state->current_pending;

    if ((new_irq == 1023) || GIC_GET_PRIORITY(s, new_irq, cpu) >= cpu_state->running_priority) {
        new_irq = 1023;
        goto release_lock;
    }

    cpu_state->last_active[new_irq] = cpu_state->running_irq;

    vmm_write_lock_irq_save(&s->dist_lock, dist_flags);

    /* 电平触发与边沿触发的等待位都需清除；
     * 电平触发的中断在恢复有效后会重新被拉高。 */
    GIC_CLEAR_PENDING(s, new_irq, GIC_TEST_MODEL(s, new_irq) ? GIC_ALL_CPU_MASK(s) : cm);

    vmm_write_unlock_irq_restore(&s->dist_lock, dist_flags);

    gic_set_running_irq(s, cpu, new_irq);

release_lock:
    vmm_write_unlock_irq_restore(&cpu_state->cpu_lock, cpu_flags);

    if (new_irq != 1023) {
        gic_update(s);
    }

    return new_irq;
}

/**
 * @brief          结束中断（EOI）：回退嵌套链并按需重新置起等待位
 *
 * @details        当前 CPU 无运行中断（running_irq 为 1023）时不做任何事。
 *                 否则先对"电平触发 + 已使能 + 电平仍拉高 + 本 CPU 在目标
 *                 列表中"的中断重新置 pending（update 置 1）。随后：
 *                 - 若结束的并非当前运行中断，沿 last_active[] 链查找并
 *                   把该中断从前驱节点上摘除（update 置 2）；
 *                 - 若结束的正是当前运行中断，则把运行中断回退到
 *                   last_active[running_irq]（update 置 2）。
 *                 update 为 2 时调用 gic_update() 重新投递。
 *
 * @param[in,out]  s   GIC 状态指针
 * @param[in]      cpu 执行 EOI 的 CPU 编号
 * @param[in]      irq 被结束的中断号（内部索引，不含 base_irq 偏移）
 *
 * @note           active 位图从未被置位/清除，因此本函数只依赖
 *                 running_irq 与 last_active[] 维护嵌套关系。
 */
static void gic_complete_irq(struct gic_state *s, int cpu, int irq)
{
    int                   update = 0;
    int                   cm     = 1 << cpu;
    irq_flags_t           dist_flags, cpu_flags;
    struct gic_cpu_state *cpu_state = &s->cpu_state[cpu];

    vmm_write_lock_irq_save(&cpu_state->cpu_lock, cpu_flags);

    if (cpu_state->running_irq == 1023) {
        goto release_lock;
    }

    vmm_write_lock_irq_save(&s->dist_lock, dist_flags);

    /* 电平触发的中断若仍处于拉高状态，
     * 结束服务后需重新标记为等待。 */
    if (!GIC_TEST_TRIGGER(s, irq) && GIC_TEST_ENABLED(s, irq, cm) && GIC_TEST_LEVEL(s, irq, cm) && (GIC_TARGET(s, irq) & cm) != 0) {
        GIC_SET_PENDING(s, irq, cm);
        update = 1;
    }

    vmm_write_unlock_irq_restore(&s->dist_lock, dist_flags);

    if (irq != cpu_state->running_irq) {
        /* 结束的不是当前正在运行的中断：从嵌套链中摘除该节点 */
        int tmp = cpu_state->running_irq;

        while (cpu_state->last_active[tmp] != 1023) {
            if (cpu_state->last_active[tmp] == irq) {
                cpu_state->last_active[tmp] = cpu_state->last_active[irq];
                break;
            }

            tmp = cpu_state->last_active[tmp];
        }

        if (update) {
            update = 2;
        }
    } else {
        /* 结束当前正在运行的中断：回退到嵌套链上的上一层中断 */
        gic_set_running_irq(s, cpu, cpu_state->last_active[cpu_state->running_irq]);
        update = 2;
    }

release_lock:
    vmm_write_unlock_irq_restore(&cpu_state->cpu_lock, cpu_flags);

    if (update == 2) {
        gic_update(s);
    }
}

/**
 * @brief          读取分发器寄存器空间的一个字节
 *
 * @details        以 offset>>8 区分寄存器组：
 *                 - 0x000：分发器总开关（仅 offset 恰为 0x000 返回 enabled，
 *                   同字内其余字节返回 0）；
 *                 - 0x004：控制器类型，(num_cpu-1) 置于 bit5 起、
 *                   num_irq/32-1 置于 bit0 起（仅 offset 恰为 0x004）；
 *                 - 0x100~：各中断的使能位图， irq = (offset & 0x7F) * 8，
 *                   按 cpu 位取样；
 *                 - 0x200~：等待位图，0~31 号取本 CPU 位、其余取全体 CPU；
 *                 - 0x300~：激活位图，取样方式同上；
 *                 - 0x400~：优先级，值左移 4 位以还原 8 位实现；
 *                 - 0x800~：目标 CPU 位图，0~31 号恒为本 CPU；
 *                 - 0xC00~：配置位，每字节 4 个中断的 model/trig 位；
 *                 - 0xFE0~0xFFF：PerfID/COMPID 只读 ID，未对齐字节返回 0。
 *
 * @param[in]      s      GIC 状态指针
 * @param[in]      cpu    发起访问的 CPU 编号（决定 per-CPU 状态取样位）
 * @param[in]      offset 分发器窗口内字节偏移
 * @param[out]     dst    读出字节存放地址
 *
 * @return         VMM_OK 表示该偏移可读并已写出 *dst；VMM_ERR_FAIL 表示
 *                 参数为空、偏移落在保留区或中断号超出 num_irq 范围
 *
 * @note           0~31 号中断的使能/等待等位图仍会随 num_irq 上限判断，
 *                 未识别的偏移不会修改 *dst。
 */
static int __gic_dist_readb(struct gic_state *s, int cpu, uint32_t offset, uint8_t *dst)
{
    uint32_t done = 0, i, irq, mask;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    done = 1;

    switch (offset >> 8) {
        case 0x0:           /* 控制寄存器 */
            switch (offset - (offset & 0x3)) {
                case 0x000: /* 分发器总开关 */
                    if (offset == 0x000) {
                        *dst = s->enabled;
                    } else {
                        *dst = 0x0;
                    }

                    break;

                case 0x004: /* 控制器类型 */
                    if (offset == 0x004) {
                        *dst = (GIC_NUM_CPU(s) - 1) << 5;
                        *dst |= (GIC_NUM_IRQ(s) / 32) - 1;
                    } else {
                        *dst = 0x0;
                    }

                    break;

                default:
                    done = 0;
                    break;
            };

            break;

        case 0x1: /* 使能位图 */
            irq = (offset & 0x7F) * 8;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= GIC_TEST_ENABLED(s, irq + i, (1 << cpu)) ? (1 << i) : 0x0;
            }

            break;

        case 0x2: /* 等待位图 */
            irq = (offset & 0x7F) * 8;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            mask = (irq < 32) ? (1 << cpu) : GIC_ALL_CPU_MASK(s);
            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= GIC_TEST_PENDING(s, irq + i, mask) ? (1 << i) : 0x0;
            }

            break;

        case 0x3: /* 激活位图 */
            irq = (offset & 0x7F) * 8;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            mask = (irq < 32) ? (1 << cpu) : GIC_ALL_CPU_MASK(s);
            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= GIC_TEST_ACTIVE(s, irq + i, mask) ? (1 << i) : 0x0;
            }

            break;

        case 0x4: /* 优先级 */
            irq = offset - 0x400;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = GIC_GET_PRIORITY(s, irq, cpu) << 4;
            break;

        case 0x8: /* 目标 CPU */
            irq = offset - 0x800;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                *dst = 1 << cpu;
            } else {
                *dst = GIC_TARGET(s, irq);
            }

            break;

        case 0xC: /* 配置位 */
            irq = (offset - 0xC00) * 4;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = 0;

            for (i = 0; i < 4; i++) {
                if (GIC_TEST_MODEL(s, irq + i)) {
                    *dst |= (1 << (i * 2));
                }

                if (GIC_TEST_TRIGGER(s, irq + i)) {
                    *dst |= (2 << (i * 2));
                }
            }

            break;

        case 0xF:
            if (0xFE0 <= offset) {
                if (offset & 0x3) {
                    *dst = 0;
                } else {
                    *dst = s->id[(offset - 0xFE0) >> 2];
                }
            } else {
                done = 0;
            }

            break;

        default:
            done = 0;
            break;
    };

    return (done) ? VMM_OK : VMM_ERR_FAIL;
}

/**
 * @brief          写入分发器寄存器空间的一个字节
 *
 * @details        寄存器组划分与 __gic_dist_readb 一致，写入语义为：
 *                 - 0x000：仅取 src 的 bit0 作为分发器总开关；
 *                 - 0x004：只读，忽略写入；
 *                 - 0x100~：offset & 0x80 为 0 时置使能、为 1 时清使能；
 *                   0~15 号（SGI）强制全使能或全不使能，写入被忽略；置使能
 *                   时若电平触发中断仍拉高则同步置 pending；
 *                 - 0x200~：offset & 0x80 为 0 时按 target 位图置 pending
 *                   （0~15 号写入被忽略），为 1 时对所有 CPU 清 pending；
 *                 - 0x300~：激活位图只读，写入被忽略；
 *                 - 0x400~：优先级，src 右移 4 位保存；0~31 号写入 per-CPU
 *                   优先级数组，其余写入共享字段；
 *                 - 0x800~：目标 CPU；0~15 号强制为 0，16~31 号强制为全体
 *                   CPU，其余与全体 CPU 掩码相与后保存；
 *                 - 0xC00~：配置位，逐中断写 model 与 trigger 位；0~31 号
 *                   先或上 0xAA，即强制 1:1 且边沿触发。
 *
 * @param[in]      s      GIC 状态指针
 * @param[in]      cpu    发起访问的 CPU 编号（决定 per-CPU 状态落在哪一项）
 * @param[in]      offset 分发器窗口内字节偏移
 * @param[in]     src     写入的 8 位寄存器值
 *
 * @return         VMM_OK 表示偏移合法（含写入被忽略的只读区）；
 *                 VMM_ERR_FAIL 表示 s 为空、偏移落在保留区或中断号超出
 *                 num_irq 范围
 *
 * @note           本函数只改动状态，调用方需自行执行 gic_update()。
 */
static int __gic_dist_writeb(struct gic_state *s, int cpu, uint32_t offset, uint8_t src)
{
    uint32_t done = 0, i, irq, mask, cm;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    done = 1;

    switch (offset >> 8) {
        case 0x0:           /* 控制寄存器 */
            switch (offset - (offset & 0x3)) {
                case 0x000: /* 分发器总开关 */
                    if (offset == 0x000) {
                        s->enabled = src & 0x1 ? TRUE : FALSE;
                    }

                    break;

                case 0x004: /* 控制器类型 */
                    /* 只读寄存器，写入被忽略 */
                    break;

                default:
                    done = 0;
                    break;
            };

            break;

        case 0x1: /* 使能位图 */
            irq = (offset & 0x7F) * 8;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (!(offset & 0x80)) { /* 置使能寄存器组 */
                if (irq < 16) {
                    src = 0xFF;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    mask = ((irq + i) < 32) ? (1 << cpu) : GIC_TARGET(s, (irq + i));
                    cm   = ((irq + i) < 32) ? (1 << cpu) : GIC_ALL_CPU_MASK(s);
                    GIC_SET_ENABLED(s, irq + i, cm);

                    /* 电平触发且电平仍拉高的中断在使能后
                     * 需立即标记为等待。 */
                    if (GIC_TEST_LEVEL(s, (irq + i), mask) && !GIC_TEST_TRIGGER(s, (irq + i))) {
                        GIC_SET_PENDING(s, (irq + i), mask);
                    }
                }
            } else { /* 清使能寄存器组 */
                if (irq < 16) {
                    src = 0x00;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    cm = ((irq + i) < 32) ? (1 << cpu) : GIC_ALL_CPU_MASK(s);
                    GIC_CLEAR_ENABLED(s, irq + i, cm);
                }
            }

            break;

        case 0x2: /* 等待位图 */
            irq = (offset & 0x7F) * 8;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (!(offset & 0x80)) { /* 置等待寄存器组 */
                if (irq < 16) {
                    src = 0x00;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    mask = GIC_TARGET(s, irq + i);
                    GIC_SET_PENDING(s, irq + i, mask);
                }
            } else { /* 清等待寄存器组 */
                /* 待确认：此处会清除所有 CPU 的等待位，
                 * 即使该中断是 per-CPU 的；该行为是否正确
                 * 尚未确定（沿用 QEMU）。
                 */
                mask = GIC_ALL_CPU_MASK(s);

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    GIC_CLEAR_PENDING(s, irq + i, mask);
                }
            }

            break;

        case 0x3: /* 激活位图 */
            /* 忽略写入 */
            break;

        case 0x4: /* 优先级 */
            irq = offset - 0x400;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                s->cpu_state[cpu].priority[irq] = src >> 4;
            } else {
                s->irq_state[irq].priority = src >> 4;
            }

            break;

        case 0x8: /* 目标 CPU */
            irq = offset - 0x800;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 16) {
                src = 0x0;
            } else if (irq < 32) {
                src = GIC_ALL_CPU_MASK(s);
            }

            s->irq_state[irq].target = src & GIC_ALL_CPU_MASK(s);
            break;

        case 0xC: /* 配置位 */
            irq = (offset - 0xC00) * 4;

            if (GIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                src |= 0xAA;
            }

            for (i = 0; i < 4; i++) {
                if (src & (1 << (i * 2))) {
                    GIC_SET_MODEL(s, irq + i);
                } else {
                    GIC_CLEAR_MODEL(s, irq + i);
                }

                if (src & (2 << (i * 2))) {
                    GIC_SET_TRIGGER(s, irq + i);
                } else {
                    GIC_CLEAR_TRIGGER(s, irq + i);
                }
            }

            break;

        default:
            done = 0;
            break;
    };

    return (done) ? VMM_OK : VMM_ERR_FAIL;
}

/**
 * @brief          以 32 位字读取分发器寄存器空间
 *
 * @details        持有分发器读锁，按小端序连续调用 __gic_dist_readb 取
 *                 offset+0~3 四个字节并拼成 32 位值；任一字节读失败即跳出
 *                 循环，*dst 保留此前已读出的低位字节。
 *
 * @param[in]      s      GIC 状态指针
 * @param[in]      cpu    发起访问的 CPU 编号，决定 per-CPU 状态取样位
 * @param[in]      offset 分发器窗口内 4 字节对齐的字节偏移
 * @param[out]     dst    读出值存放地址
 *
 * @return         s 或 dst 为空时返回 VMM_ERR_FAIL；其余情况恒返回 VMM_OK，
 *                 字节级失败（保留区、中断号越界）不会透传给调用方
 */
static int gic_dist_read(struct gic_state *s, int cpu, uint32_t offset, uint32_t *dst)
{
    int         rc = VMM_OK, i;
    irq_flags_t flags;
    uint8_t     val;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    vmm_read_lock_irq_save(&s->dist_lock, flags);

    *dst = 0;

    for (i = 0; i < 4; i++) {
        if ((rc = __gic_dist_readb(s, cpu, offset + i, &val))) {
            break;
        }

        *dst |= val << (i * 8);
    }

    vmm_read_unlock_irq_restore(&s->dist_lock, flags);

    return VMM_OK;
}

/**
 * @brief          以 32 位方式写入分发器寄存器
 *
 * @details        offset 为 0xF00 时按软件中断生成寄存器处理：中断号取
 *                 src 的 bit0~9，目标位图由 src 的 bit24~25 决定——
 *                 0 取 bit16~23 的目标列表、1 取除本 CPU 外的全体、
 *                 2 只取本 CPU、其余取全体 CPU，随后直接置 pending。
 *                 其他偏移则取反 src_mask 后逐字节调用 __gic_dist_writeb()，
 *                 即 src_mask 中等于 0xFF 的字节被整体跳过不写，其余字节
 *                 （包括部分置位的字节）整字节写入。写完后统一调用
 *                 gic_update() 重新投递。
 *
 * @param[in,out]  s        GIC 状态指针
 * @param[in]      cpu      发起访问的 CPU 编号
 * @param[in]      offset   分发器窗口内 4 字节对齐的偏移
 * @param[in]      src_mask 写入屏蔽位图：取反后非 0 的字节才执行写入，
 *                          字节值 0xFF 表示跳过该字节
 * @param[in]      src      写入的 32 位寄存器值
 *
 * @return         最后一次 __gic_dist_writeb() 的结果；s 为空返回
 *                 VMM_ERR_FAIL；软件中断分支恒返回 VMM_OK
 */
static int gic_dist_write(struct gic_state *s, int cpu, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int         rc = VMM_OK, irq, mask, i;
    irq_flags_t flags;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_write_lock_irq_save(&s->dist_lock, flags);

    if (offset == 0xF00) {
        /* 软件中断生成寄存器（ICDSGIR） */
        irq = src & 0x3ff;

        switch ((src >> 24) & 3) {
            case 0:
                mask = (src >> 16) & GIC_ALL_CPU_MASK(s);
                break;

            case 1:
                mask = GIC_ALL_CPU_MASK(s) ^ (1 << cpu);
                break;

            case 2:
                mask = 1 << cpu;
                break;

            default:
                mask = GIC_ALL_CPU_MASK(s);
                break;
        };

        GIC_SET_PENDING(s, irq, mask);
    } else {
        src_mask = ~src_mask;

        for (i = 0; i < 4; i++) {
            if (src_mask & 0xFF) {
                if ((rc = __gic_dist_writeb(s, cpu, offset + i, src & 0xFF))) {
                    break;
                }
            }

            src_mask = src_mask >> 8;
            src      = src >> 8;
        }
    }

    vmm_write_unlock_irq_restore(&s->dist_lock, flags);

    gic_update(s);

    return rc;
}

/**
 * @brief          读取指定 CPU 的 CPU 接口寄存器
 *
 * @details        支持的偏移：0x00 接口使能、0x04 优先级屏蔽、0x0c 应答
 *                 （触发 gic_acknowledge_irq，有副作用）、0x14 当前运行
 *                 中断优先级、0x18 最高优先级等待中断、0xFC 接口标识
 *                 （固定 0x01043B，报告为 GICv1）。
 *
 * @param[in]      s      GIC 状态指针
 * @param[in]      cpu    CPU 编号，必须小于 num_cpu
 * @param[in]      offset CPU 接口窗口内 4 字节对齐的偏移
 * @param[out]     dst    读出值存放地址
 *
 * @return         VMM_OK 表示命中可读偏移；VMM_ERR_FAIL 表示参数为空、
 *                 cpu 越界或偏移未实现
 *
 * @note           0x08 二进制点未实现，命中该偏移时不会写 *dst，
 *                 调用方若未预清零将读到未初始化值。
 */
static int gic_cpu_read(struct gic_state *s, uint32_t cpu, uint32_t offset, uint32_t *dst)
{
    int rc = VMM_OK;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    if (s->num_cpu <= cpu) {
        return VMM_ERR_FAIL;
    }

    switch (offset) {
        case 0x00: /* 接口控制 */
            *dst = s->cpu_state[cpu].enabled;
            break;

        case 0x04: /* 优先级屏蔽 */
            *dst = s->cpu_state[cpu].priority_mask;
            break;

        case 0x08: /* 二进制点 */
            /* 尚未实现 */
            break;

        case 0x0c: /* 应答寄存器 */
            *dst = gic_acknowledge_irq(s, cpu);
            break;

        case 0x14: /* 当前运行中断的优先级 */
            *dst = s->cpu_state[cpu].running_priority;
            break;

        case 0x18: /* 最高优先级等待中断 */
            *dst = s->cpu_state[cpu].current_pending;
            break;

        case 0xfc:           /* 接口标识寄存器 */
            *dst = 0x01043B; /* 固定报告为 GICv1 CPU 接口 */
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    }

    return rc;
}

/**
 * @brief          以 32 位方式写入指定 CPU 的 CPU 接口寄存器
 *
 * @details        先把 src 中被 src_mask 屏蔽的字节清零（`src &= ~src_mask`），
 *                 再按 offset 分发：
 *                 - 0x00 CTLR：取 bit0 作为 CPU 接口使能位，写入后立即
 *                   调用 gic_update() 重新投递；
 *                 - 0x04 PMR：低 8 位写入优先级屏蔽阈值，写入后调用 gic_update()；
 *                 - 0x08 BPR：本模拟器未实现，忽略写入；
 *                 - 0x10 EOIR：低 10 位作为中断号，调用 gic_complete_irq()
 *                   结束中断（内部完成 gic_update）；
 *                 其余偏移落入 default 分支，返回失败。
 *
 * @param[in,out]  s        GIC 状态指针
 * @param[in]      cpu      目标 CPU 编号，需小于 s->num_cpu
 * @param[in]      offset   CPU 接口窗口内 4 字节对齐的偏移
 * @param[in]      src_mask 字节写入屏蔽：某字节为 0xFF 表示该字节不参与写入
 * @param[in]      src      写入的 32 位寄存器值
 *
 * @return         VMM_OK 表示命中已知寄存器（含忽略写入的 BPR）；
 *                 VMM_ERR_FAIL 表示 s 为空、cpu 越界或 offset 未匹配
 *
 * @note           CTLR/PMR 与 EOIR 均会引发 gic_update()（EOIR 通过
 *                 gic_complete_irq 间接触发），调用方无需再显式刷新。
 */
static int gic_cpu_write(struct gic_state *s, uint32_t cpu, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int rc = VMM_OK;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    if (s->num_cpu <= cpu) {
        return VMM_ERR_FAIL;
    }

    src = src & ~src_mask;

    switch (offset) {
        case 0x00: /* 控制寄存器 */
            s->cpu_state[cpu].enabled = src & 0x1 ? TRUE : FALSE;
            gic_update(s);
            break;

        case 0x04: /* 优先级屏蔽 */
            s->cpu_state[cpu].priority_mask = src & 0xFF;
            gic_update(s);
            break;

        case 0x08: /* 二进制点 */
            /* 尚未实现 */
            break;

        case 0x10: /* 中断结束寄存器（EOI） */
            gic_complete_irq(s, cpu, src & 0x3ff);
            break;

        default:
            rc = VMM_ERR_FAIL;
            break;
    };

    return rc;
}

/**
 * @brief          按物理偏移将读请求路由到 CPU 接口或分发器
 *
 * @details        通过 vmm_scheduler_current_vcpu() 取得发起访问的 vCPU，
 *                 以 vcpu->subid 作为 cpu 索引；再比较 offset 是否落在
 *                 s->cpu 窗口或 s->dist 窗口内：
 *                 - CPU 接口窗口：以 `offset & 0xFC` 作为寄存器偏移调用
 *                   gic_cpu_read()；
 *                 - 分发器窗口：以 `offset & 0xFFC` 作为窗口内偏移调用
 *                   gic_dist_read()；
 *                 - 都不匹配则返回失败。
 *
 * @param[in]      s      GIC 状态指针
 * @param[in]      offset 客户机物理地址空间内观察到的 GIC 寄存器偏移
 * @param[out]     dst    读出值存放地址
 *
 * @return         对应窗口读处理函数的返回值；
 *                 VMM_ERR_FAIL 表示当前无 vCPU、vCPU 未挂载 guest、
 *                 vCPU 所属 guest 与本 s->guest 不一致，或 offset 不在任何窗口内
 *
 * @note           本函数不校验 s 是否为空；guest 一致性仅比较 id 字段。
 *                 读 IAR（0x0C）会触发应答副作用。
 */
int gic_reg_read(struct gic_state *s, physical_addr_t offset, uint32_t *dst)
{
    vmm_vcpu_t *vcpu;

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    if ((offset >= s->cpu.offset) && (offset < (s->cpu.offset + s->cpu.length))) {
        /* 读 CPU 接口 */
        return gic_cpu_read(s, vcpu->subid, offset & 0xFC, dst);
    } else if ((offset >= s->dist.offset) && (offset < (s->dist.offset + s->dist.length))) {
        /* 读分发器 */
        return gic_dist_read(s, vcpu->subid, offset & 0xFFC, dst);
    }

    return VMM_ERR_FAIL;
}

VMM_ERR_XPORT_SYMBOL(gic_reg_read);

/**
 * @brief          按物理偏移将写请求路由到 CPU 接口或分发器
 *
 * @details        流程与 gic_reg_read 对称：取得当前 vCPU 与 subid 后，
 *                 按 offset 落入的窗口分发：
 *                 - CPU 接口窗口：`offset & 0xFC` 交给 gic_cpu_write()；
 *                 - 分发器窗口：`offset & 0xFFC` 交给 gic_dist_write()；
 *                 - 都不匹配返回失败。
 *
 * @param[in,out]  s        GIC 状态指针
 * @param[in]      offset   客户机物理地址空间内观察到的 GIC 寄存器偏移
 * @param[in]      src_mask 字节写入屏蔽位图，透传给下游写处理函数
 * @param[in]      src      写入的 32 位值
 *
 * @return         对应窗口写处理函数的返回值；
 *                 VMM_ERR_FAIL 表示当前无 vCPU、vCPU 未挂载 guest、
 *                 vCPU 与本 s->guest 不符或 offset 不在任何窗口内
 *
 * @note           本函数不校验 s 是否为空；下游写完成后 gic_update() 会
 *                 被自动触发（ICDSGIR 与 CPU 接口 CTLR/PMR/EOIR 均如此）。
 */
int gic_reg_write(struct gic_state *s, physical_addr_t offset, uint32_t src_mask, uint32_t src)
{
    vmm_vcpu_t *vcpu;

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    if ((offset >= s->cpu.offset) && (offset < (s->cpu.offset + s->cpu.length))) {
        /* 写 CPU 接口 */
        return gic_cpu_write(s, vcpu->subid, offset & 0xFC, src_mask, src);
    } else if ((offset >= s->dist.offset) && (offset < (s->dist.offset + s->dist.length))) {
        /* 写分发器 */
        return gic_dist_write(s, vcpu->subid, offset & 0xFFC, src_mask, src);
    }

    return VMM_ERR_FAIL;
}

VMM_ERR_XPORT_SYMBOL(gic_reg_write);

/**
 * @brief          设备模拟框架的 8 位读入口
 *
 * @details        借用 32 位通道 gic_reg_read() 取回整字后截取低 8 位写入 *dst。
 *                 当 gic_reg_read 返回失败时不修改 *dst，直接透传错误码。
 *
 * @param[in]      edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[out]     dst    读出字节存放地址
 *
 * @return         gic_reg_read 的返回值；VMM_OK 表示成功，VMM_ERR_FAIL 表示失败
 *
 * @note           GIC 寄存器以 32 位访问，本入口会引发读 IAR 的副作用；
 *                 未做 edev 与 dst 的空指针校验。
 */
static int gic_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = gic_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          设备模拟框架的 16 位读入口
 *
 * @details        借用 32 位通道 gic_reg_read() 取回整字后截取低 16 位写入 *dst。
 *                 gic_reg_read 失败时不修改 *dst，直接透传错误码。
 *
 * @param[in]      edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[out]     dst    读出半字存放地址
 *
 * @return         gic_reg_read 的返回值；VMM_OK 表示成功，VMM_ERR_FAIL 表示失败
 *
 * @note           与 8 位入口相同，未做 edev/dst 空指针校验；读 IAR 有副作用。
 */
static int gic_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = gic_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          设备模拟框架的 32 位读入口
 *
 * @details        直接透传到 gic_reg_read()，将 edev->private 作为 GIC 状态
 *                 指针、dst 作为输出参数。
 *
 * @param[in]      edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[out]     dst    读出 32 位值存放地址
 *
 * @return         gic_reg_read 的返回值
 *
 * @note           未对 edev 做空指针校验。
 */
static int gic_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return gic_reg_read(edev->private, offset, dst);
}

/**
 * @brief          设备模拟框架的 8 位写入口
 *
 * @details        把 src 零扩展为 32 位后调用 gic_reg_write()，并传入固定
 *                 src_mask 0xFFFFFF00——即高 3 字节被屏蔽，只有字节 0 参与
 *                 实际写入，与硬件按字节写入语义一致。
 *
 * @param[in,out]  edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[in]      src    写入的 8 位值
 *
 * @return         gic_reg_write 的返回值
 *
 * @note           未对 edev 做空指针校验。
 */
static int gic_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return gic_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          设备模拟框架的 16 位写入口
 *
 * @details        把 src 零扩展为 32 位后调用 gic_reg_write()，并传入固定
 *                 src_mask 0xFFFF0000——高 2 字节被屏蔽，只有低 2 字节参与
 *                 实际写入。
 *
 * @param[in,out]  edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[in]      src    写入的 16 位值
 *
 * @return         gic_reg_write 的返回值
 *
 * @note           未对 edev 做空指针校验。
 */
static int gic_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return gic_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          设备模拟框架的 32 位写入口
 *
 * @details        直接透传到 gic_reg_write()，src_mask 传 0x00000000 表示
 *                 全字写入（下游按字节拆分时不会跳过任何字节）。
 *
 * @param[in,out]  edev   设备模拟上下文，private 字段指向本设备的 gic_state
 * @param[in]      offset 客户机观察到的物理地址偏移
 * @param[in]      src    写入的 32 位值
 *
 * @return         gic_reg_write 的返回值
 *
 * @note           未对 edev 做空指针校验。
 */
static int gic_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return gic_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位 GIC 状态到上电默认值
 *
 * @details        分发器侧：清除所有中断的使能/等待/激活位、分发模型与触发
 *                 方式；保留 level 位，避免丢失已经拉高的宿主到客户机中断。
 *                 CPU 接口侧：优先级屏蔽阈值按变体取 0xF0（ARM11MPCore）
 *                 或 0x0，等待/运行中断号复位为 1023、运行优先级复位为
 *                 0x100，并关闭 CPU 接口使能。随后 0~15 号 SGI 强制使能且
 *                 设为边沿触发，最后关闭分发器总开关。
 *
 * @param[in,out]  s GIC 状态指针
 *
 * @return         恒为 VMM_OK
 *
 * @note           未校验 s 是否为 NULL，也不复位 last_active[] 与 per-CPU
 *                 优先级数组。
 */
int gic_state_reset(struct gic_state *s)
{
    uint32_t    i;
    irq_flags_t flags;

    vmm_write_lock_irq_save(&s->dist_lock, flags);

    /*
     * 不能复位 level 位：宿主到客户机的中断可能早已拉高，
     * 清零会导致后续再也无法重新置起等待位。
     */
    for (i = 0; i < GIC_NUM_IRQ(s); i++) {
        GIC_CLEAR_ENABLED(s, i, GIC_ALL_CPU_MASK(s));
        GIC_CLEAR_PENDING(s, i, GIC_ALL_CPU_MASK(s));
        GIC_CLEAR_ACTIVE(s, i, GIC_ALL_CPU_MASK(s));
        GIC_CLEAR_MODEL(s, i);
        GIC_CLEAR_TRIGGER(s, i);
    }

    for (i = 0; i < GIC_NUM_CPU(s); i++) {
        struct gic_cpu_state *cpu_state = &s->cpu_state[i];

        if (s->type == GIC_TYPE_ARM11MPCORE) {
            cpu_state->priority_mask = 0xf0;
        } else {
            cpu_state->priority_mask = 0x0;
        }

        cpu_state->current_pending  = 1023;
        cpu_state->running_irq      = 1023;
        cpu_state->running_priority = 0x100;
        cpu_state->enabled          = FALSE;
    }

    /* 0~15 号为软件中断（SGI），默认使能且边沿触发 */
    for (i = 0; i < 16; i++) {
        GIC_SET_ENABLED(s, i, GIC_ALL_CPU_MASK(s));
        GIC_SET_TRIGGER(s, i);
    }

    s->enabled = FALSE;

    vmm_write_unlock_irq_restore(&s->dist_lock, flags);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(gic_state_reset);

/**
 * @brief          设备模拟框架的复位入口
 *
 * @details        从 edev->private 取出 gic_state 指针，转交
 *                 gic_state_reset() 完成状态清零；本层不做额外校验，
 *                 直接透传返回值。
 *
 * @param[in,out]  edev 设备模拟上下文，private 字段指向本设备的 gic_state
 *
 * @return         gic_state_reset 的返回值（当前实现中恒为 VMM_OK）
 *
 * @note           edev 为 NULL 或 edev->private 未初始化时行为未定义。
 */
static int gic_emulator_reset(vmm_emulate_device_t *edev)
{
    struct gic_state *s = edev->private;

    return gic_state_reset(s);
}

static uint32_t gic_configs[][14] = {
    {
     /* num_irq */ 96,
     /* base_irq */ 0,
     /* id0 */ 0x90,
     /* id1 */ 0x13,
     /* id2 */ 0x04,
     /* id3 */ 0x00,
     /* id4 */ 0x0d,
     /* id5 */ 0xf0,
     /* id6 */ 0x05,
     /* id7 */ 0xb1,
     /* cpu_offset */ 0x100,
     /* cpu_length */ 0x100,
     /* dist_offset */ 0x1000,
     /* dist_length */ 0x1000,
     },
    {
     /* num_irq */ 96,
     /* base_irq */ 0,
     /* id0 */ 0x90,
     /* id1 */ 0x13,
     /* id2 */ 0x04,
     /* id3 */ 0x00,
     /* id4 */ 0x0d,
     /* id5 */ 0xf0,
     /* id6 */ 0x05,
     /* id7 */ 0xb1,
     /* cpu_offset */ 0x0,
     /* cpu_length */ 0x100,
     /* dist_offset */ 0x1000,
     /* dist_length */ 0x1000,
     },
    {
     /* num_irq */ 96,
     /* base_irq */ 0,
     /* id0 */ 0x90,
     /* id1 */ 0x13,
     /* id2 */ 0x04,
     /* id3 */ 0x00,
     /* id4 */ 0x0d,
     /* id5 */ 0xf0,
     /* id6 */ 0x05,
     /* id7 */ 0xb1,
     /* cpu_offset */ 0x100,
     /* cpu_length */ 0x100,
     /* dist_offset */ 0x1000,
     /* dist_length */ 0x1000,
     },
    {
     /* num_irq */ 128,
     /* base_irq */ 0,
     /* id0 */ 0x90,
     /* id1 */ 0x13,
     /* id2 */ 0x04,
     /* id3 */ 0x00,
     /* id4 */ 0x0d,
     /* id5 */ 0xf0,
     /* id6 */ 0x05,
     /* id7 */ 0xb1,
     /* cpu_offset */ 0x1000,
     /* cpu_length */ 0x1000,
     /* dist_offset */ 0x0000,
     /* dist_length */ 0x1000,
     },
    {
     /* num_irq */ 128,
     /* base_irq */ 0,
     /* id0 */ 0x90,
     /* id1 */ 0x13,
     /* id2 */ 0x04,
     /* id3 */ 0x00,
     /* id4 */ 0x0d,
     /* id5 */ 0xf0,
     /* id6 */ 0x05,
     /* id7 */ 0xb1,
     /* cpu_offset */ 0x10000,
     /* cpu_length */ 0x10000,
     /* dist_offset */ 0x0000,
     /* dist_length */ 0x10000,
     },
};

static struct vmm_device_emulation_irqchip gic_irqchip = {
    .name   = "GIC",
    .handle = gic_irq_handle,
};

/**
 * @brief          分配并初始化一个 GIC 实例
 *
 * @details        流程：
 *                 1) 校验 guest->vcpu_count 与 num_irq 是否分别超出
 *                    GIC_MAX_NCPU 与 GIC_MAX_NIRQ 上限，越界直接返回 NULL；
 *                 2) vmm_zalloc 一个 struct gic_state；
 *                 3) 按 gic_configs[type] 填充 num_cpu/num_irq/base_irq、
 *                    八个 Peripheral/Component ID 以及 cpu/dist 窗口的偏移
 *                    与长度；
 *                 4) 记录 is_child_pic，为每个 CPU 接口初始化读写锁并把
 *                    parent_irq 写入 per-CPU 状态；
 *                 5) 初始化 dist_lock，然后以 base_irq 起始注册 num_irq
 *                    个 irqchip 处理器（gic_irqchip + 本实例 s）；
 *                 注意形参 name 在当前实现中未使用。
 *
 * @param[in]      name          GIC 实例名称（当前实现未使用）
 * @param[in]      guest         所属客户机，用于挂载 irqchip 和取 vcpu_count
 * @param[in]      type          GIC 变体类型，决定 gic_configs 索引
 * @param[in]      num_cpu       要建模的 CPU 接口个数，直接写入 s->num_cpu
 * @param[in]      is_child_pic   TRUE 表示作为子 PIC 向上级 PIC 上报中断
 * @param[in]      base_irq      框架中断号的起始偏移
 * @param[in]      num_irq       建模的中断线数量，不得超过 GIC_MAX_NIRQ
 * @param[in]      parent_irq    向 vCPU 或父 PIC 投递时使用的中断号
 *
 * @return         成功返回新建的 gic_state 指针；
 *                 参数越界或 vmm_zalloc 失败返回 NULL
 *
 * @note           调用方需在不再使用时通过 gic_state_free() 释放，否则
 *                 irqchip 注册将残留在 guest 中。
 */
struct gic_state *gic_state_alloc(
    const char *name, struct vmm_guest *guest, enum gic_type type, uint32_t num_cpu, bool is_child_pic, uint32_t base_irq, uint32_t num_irq,
    uint32_t parent_irq)
{
    uint32_t          i;
    struct gic_state *s = NULL;

    if (guest->vcpu_count > GIC_MAX_NCPU) {
        return NULL;
    }

    if (num_irq > GIC_MAX_NIRQ) {
        return NULL;
    }

    s = vmm_zalloc(sizeof(struct gic_state));

    if (!s) {
        return NULL;
    }

    s->num_cpu      = num_cpu;
    s->num_irq      = num_irq;
    s->base_irq     = base_irq;
    s->type         = type;
    s->id[0]        = gic_configs[type][2];
    s->id[1]        = gic_configs[type][3];
    s->id[2]        = gic_configs[type][4];
    s->id[3]        = gic_configs[type][5];
    s->id[4]        = gic_configs[type][6];
    s->id[5]        = gic_configs[type][7];
    s->id[6]        = gic_configs[type][8];
    s->id[7]        = gic_configs[type][9];
    s->cpu.offset   = gic_configs[type][10];
    s->cpu.length   = gic_configs[type][11];
    s->dist.offset  = gic_configs[type][12];
    s->dist.length  = gic_configs[type][13];

    s->is_child_pic = is_child_pic;

    for (i = 0; i < s->num_cpu; i++) {
        INIT_RW_LOCK(&s->cpu_state[i].cpu_lock);
        s->cpu_state[i].parent_irq = parent_irq;
    }

    s->guest = guest;
    INIT_RW_LOCK(&s->dist_lock);

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &gic_irqchip, s);
    }

    return s;
}

VMM_ERR_XPORT_SYMBOL(gic_state_alloc);

/**
 * @brief          注销 irqchip 并释放 GIC 实例内存
 *
 * @details        先按 base_irq 起遍历 num_irq 条中断线，逐个调用
 *                 vmm_device_emulate_unregister_irqchip() 摘除 gic_irqchip
 *                 与本实例 s 的绑定；随后 vmm_free(s) 释放状态内存。
 *
 * @param[in]      s  GIC 状态指针，NULL 时不做任何事
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 s 为空
 *
 * @note           未在释放前等待仍在飞行的 irq_handle/update 回调；
 *                 调用方需保证 s 在使用完全停止后再释放。
 */
int gic_state_free(struct gic_state *s)
{
    uint32_t i;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, i, &gic_irqchip, s);
    }

    vmm_free(s);

    return VMM_OK;
}

VMM_ERR_XPORT_SYMBOL(gic_state_free);

/**
 * @brief          设备树匹配成功时构造 GIC 实例
 *
 * @details        流程：
 *                 1) 若 guest->vcpu_count 超过 GIC_MAX_NCPU，返回 VMM_ERR_NODEV；
 *                 2) 通过 vmm_device_tree_getattr 判断 "child_pic" 属性
 *                    是否存在，决定 is_child_pic；
 *                 3) 强制读取 parent_irq：vmm_device_tree_read_u32 失败时
 *                    直接透传其返回值作为错误码；
 *                 4) 从 eid->data 还原 GIC 变体 type；
 *                 5) "base_irq" 与 "num_irq" 属性缺失时按 gic_configs[type]
 *                    的默认值填充；
 *                 6) num_irq 超过 GIC_MAX_NIRQ 时截断到上限；
 *                 7) 调用 gic_state_alloc() 分配状态并写入 edev->private；
 *                 分配失败返回 VMM_ERR_NOMEM，成功返回 VMM_OK。
 *
 * @param[in]      guest 本设备所属客户机
 * @param[in,out]  edev  正在探测的设备实例，节点属性从 edev->node 读取；
 *                        成功后 edev->private 指向新建的 gic_state
 * @param[in]      eid   命中的设备树匹配项，其 data 字段携带 gic_type
 *
 * @return         VMM_OK 表示实例化成功；
 *                 VMM_ERR_NODEV 表示 vCPU 数量超出建模上限；
 *                 VMM_ERR_NOMEM 表示 gic_state_alloc 失败；
 *                 其他非 0 值为 parent_irq 属性读取的原始错误码
 *
 * @note           未清理此前已注册但探测中途失败的 irqchip；gic_state_alloc
 *                 内部完成全部注册，此处一次性写入 edev->private。
 */
static int gic_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int               rc;
    struct gic_state *s;
    bool              is_child_pic;
    enum gic_type     type;
    uint32_t          parent_irq, base_irq, num_irq;

    if (guest->vcpu_count > GIC_MAX_NCPU) {
        return VMM_ERR_NODEV;
    }

    if (vmm_device_tree_getattr(edev->node, "child_pic")) {
        is_child_pic = TRUE;
    } else {
        is_child_pic = FALSE;
    }

    rc = vmm_device_tree_read_u32(edev->node, "parent_irq", &parent_irq);

    if (rc) {
        return rc;
    }

    type = (enum gic_type)(eid->data);

    if (vmm_device_tree_read_u32(edev->node, "base_irq", &base_irq)) {
        base_irq = gic_configs[type][1];
    }

    if (vmm_device_tree_read_u32(edev->node, "num_irq", &num_irq)) {
        num_irq = gic_configs[type][0];
    }

    if (num_irq > GIC_MAX_NIRQ) {
        num_irq = GIC_MAX_NIRQ;
    }

    s = gic_state_alloc(edev->node->name, guest, type, guest->vcpu_count, is_child_pic, base_irq, num_irq, parent_irq);

    if (!s) {
        return VMM_ERR_NOMEM;
    }

    edev->private = s;

    return VMM_OK;
}

/**
 * @brief          设备移除回调：释放 GIC 状态并清空 edev->private
 *
 * @details        从 edev->private 取出 gic_state 指针，调用 gic_state_free()
 *                 注销其 irqchip 绑定并释放内存，然后把 edev->private 置空；
 *                 无论 gic_state_free 返回什么都固定返回 VMM_OK。
 *
 * @param[in,out]  edev 设备模拟上下文；完成后 edev->private 被清为 NULL
 *
 * @return         恒为 VMM_OK（gic_state_free 的错误码不透传）
 *
 * @note           edev 为空或 edev->private 为 NULL 时会向 gic_state_free
 *                 传入 NULL，后者返回 VMM_ERR_FAIL 但被本函数忽略。
 */
static int gic_emulator_remove(vmm_emulate_device_t *edev)
{
    struct gic_state *s = edev->private;

    gic_state_free(s);
    edev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid gic_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "arm11mpcore,gic",
     .data       = (void *)GIC_TYPE_ARM11MPCORE,
     },
    {
     .type       = "pic",
     .compatible = "realview,gic",
     .data       = (void *)GIC_TYPE_REALVIEW,
     },
    {
     .type       = "pic",
     .compatible = "vexpress,gic",
     .data       = (void *)GIC_TYPE_VEXPRESS,
     },
    {
     .type       = "pic",
     .compatible = "vexpress-v2,gic",
     .data       = (void *)GIC_TYPE_VEXPRESS_V2,
     },
    {
     .type       = "pic",
     .compatible = "virt,gic",
     .data       = (void *)GIC_TYPE_VIRT,
     },
    {/* end of list */},
};

static vmm_emulator_t gic_emulator = {
    .name        = "gic",
    .match_table = gic_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = gic_emulator_probe,
    .read8       = gic_emulator_read8,
    .write8      = gic_emulator_write8,
    .read16      = gic_emulator_read16,
    .write16     = gic_emulator_write16,
    .read32      = gic_emulator_read32,
    .write32     = gic_emulator_write32,
    .reset       = gic_emulator_reset,
    .remove      = gic_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 GIC 模拟器
 *
 * @details        把本文件定义好的静态实例 gic_emulator（含匹配表
 *                 gic_emuid_table、probe/remove/reset 与读写回调）交给
 *                 vmm_device_emulate_register_emulator() 挂入模拟器链表。
 *                 由 MODULE_INIT 宏经 VMM_DECLARE_MODULE 触发。
 *
 * @return         vmm_device_emulate_register_emulator 的返回值；
 *                 成功为 VMM_OK，重名或参数非法时透传相应错误码
 */
static int __init gic_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&gic_emulator);
}

/**
 * @brief          模块退出：从设备模拟框架注销 GIC 模拟器
 *
 * @details        调用 vmm_device_emulate_unregister_emulator() 将
 *                 gic_emulator 摘出模拟器链表；由 MODULE_EXIT 宏经
 *                 VMM_DECLARE_MODULE 在卸载阶段触发。
 *
 * @note           注销返回的错误码在此被丢弃；已实例化的 GIC 状态需由
 *                 上层设备拆除流程单独释放。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static void __exit gic_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&gic_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
