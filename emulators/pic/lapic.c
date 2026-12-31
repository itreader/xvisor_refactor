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
 * @file lapic.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief 本地 APIC（LAPIC）中断控制器模拟器
 *
 * @details 本文件为每个虚拟 CPU 建模一个 Local APIC，维护其 TPR/PPR、
 *          IRR/ISR/TMR 位图、LVT 本地向量表、ICR 中断命令寄存器以及
 *          APIC 定时器等状态，并完成 IPI 与来自从设备（IOAPIC/PIC）
 *          中断的解析、优先级判定与向 vcpu 的投递。源码主要移植自
 *          QEMU hw/intc/apic.c（Copyright (c) 2004-2005 Fabrice Bellard）。
 */

#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#include <arch_barrier.h>
#include <arch_cpu_irq.h>
#include <cpu_msr.h>
#include <emu/apic_common.h>
#include <emu/lapic.h>

#define MODULE_DESC      "Local APIC Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      apic_emulator_init
#define MODULE_EXIT      apic_emulator_exit

/**
 * @brief LAPIC 调试日志等级枚举
 *
 * @details 数值越大表示越详细。APIC_LOG 宏仅在被打印语句的等级
 *          不大于运行时阈值 apic_default_log_lvl 时才输出。
 */
enum apic_debug_log_levels {
    APIC_LOG_LVL_ERR,     /**< 错误级：仅记录异常与不支持的操作 */
    APIC_LOG_LVL_INFO,    /**< 信息级：记录一般状态信息 */
    APIC_LOG_LVL_DEBUG,   /**< 调试级：记录调试细节 */
    APIC_LOG_LVL_VERBOSE  /**< 详尽级：记录最详细的过程信息 */
};

static uint32_t apic_default_log_lvl = APIC_LOG_LVL_VERBOSE; /* 运行时日志阈值，默认输出最详尽 */

/* LAPIC 日志输出宏：lvl 为日志等级后缀，仅当该等级不超过 apic_default_log_lvl 时才打印 */
#define APIC_LOG(lvl, fmt, args...)                                                                                                                  \
    do {                                                                                                                                             \
        if (APIC_LOG_LVL_##lvl <= apic_default_log_lvl)                                                                                              \
            vmm_printf("LAPIC: " fmt, ##args);                                                                                                       \
    } while (0);

/**
 * @name LAPIC 常量与同步标志
 * @{
 */
#define MAX_APIC_WORDS        8        /* 中断位图（IRR/ISR/TMR）所用 uint32_t 字的个数，即 256 个中断位 */

#define SYNC_FROM_VAPIC       0x1      /* VAPIC 同步方向：由虚拟 APIC 读回内核状态（预留） */
#define SYNC_TO_VAPIC         0x2      /* VAPIC 同步方向：将内核状态写至虚拟 APIC（预留） */
#define SYNC_ISR_IRR_TO_VAPIC 0x4      /* VAPIC 同步方向：将 ISR/IRR 刷新至虚拟 APIC（预留） */
/** @} */

static void apic_set_irq(apic_state_t *s, int vector_num, int trigger_mode);
static void apic_update_irq(apic_state_t *s);
static void apic_get_delivery_bitmask(apic_state_t *s, uint32_t *deliver_bitmask, uint8_t dest, uint8_t dest_mode);

/**
 * @brief          查找与当前运行 vcpu 相关联的 LAPIC 状态
 *
 * @details        以 apic_base 为起点，遍历最多 MAX_APICS+1（256）个状态表项，
 *                 返回其 vcpu 字段等于当前调度 vcpu 的那一项。
 *
 * @param[in]      apic_base LAPIC 状态数组的基址
 *
 * @return         匹配当前 vcpu 的 apic_state_t 指针；未找到返回 NULL
 *
 * @note           实际数组仅按 vcpu 数量分配，此处固定遍历 256 项可能越界读取，
 *                 见代码问题报告。
 */
static apic_state_t *cpu_get_current_apic(apic_state_t *apic_base)
{
    vmm_vcpu_t   *vcpu = vmm_scheduler_current_vcpu();
    apic_state_t *apic = NULL;
    int           i;

    for (i = 0; i < MAX_APICS + 1; i++) {
        apic = apic_base + i;

        if (apic->vcpu == vcpu) {
            return apic;
        }
    }

    return NULL;
}

/**
 * @brief          自最高位方向查找第一个置位位（fls 封装）
 *
 * @param[in]      value 待查找的 32 位字
 *
 * @return         最高置位位的 1 基位置（fls(0)=0、fls(1)=1、fls(0x80000000)=32）；
 *                 value 为 0 时返回 0
 */
static int apic_fls_bit(uint32_t value)
{
    return fls(value);
}

/**
 * @brief          自最低位方向查找第一个置位位（ffs 封装）
 *
 * @param[in]      value 待查找的 32 位字
 *
 * @return         最低置位位的 1 基位置；value 为 0 时返回 0
 */
static int apic_ffs_bit(uint32_t value)
{
    return ffs(value);
}

/**
 * @brief          在位图数组中置位指定的全局位
 *
 * @param[in,out]  tab   位图数组（uint32_t 数组）指针
 * @param[in]      index 全局位索引，所属字为 tab[index>>5]，位为 index&0x1f
 */
static inline void apic_set_bit(uint32_t *tab, int index)
{
    int i, mask;
    i    = index >> 5;
    mask = 1 << (index & 0x1f);
    tab[i] |= mask;
}

/**
 * @brief          清除位图数组中指定的全局位
 *
 * @param[in,out]  tab   位图数组（uint32_t 数组）指针
 * @param[in]      index 全局位索引
 */
static inline void apic_reset_bit(uint32_t *tab, int index)
{
    int i, mask;
    i    = index >> 5;
    mask = 1 << (index & 0x1f);
    tab[i] &= ~mask;
}

/**
 * @brief          读取位图数组中指定全局位的状态
 *
 * @param[in]      tab   位图数组（uint32_t 数组）指针
 * @param[in]      index 全局位索引
 *
 * @return         该位已置位返回 1，否则返回 0
 */
static inline int apic_get_bit(uint32_t *tab, int index)
{
    int i, mask;
    i    = index >> 5;
    mask = 1 << (index & 0x1f);
    return !!(tab[i] & mask);
}

/**
 * @brief          在 8 字（256 位）位图中求最高优先级（编号最大）的置位位
 *
 * @details        从高位字向低位字扫描，命中第一个非零字后取其中最高置位位。
 *
 * @param[in]      tab 位图数组（含 MAX_APIC_WORDS 个 uint32_t 字）
 *
 * @return         最高置位位的 1 基全局位置；由于内部调用 1 基的 apic_fls_bit，
 *                 数值上等于真实位索引（向量号）+1；若全为 0 返回 -1
 */
static int get_highest_priority_int(uint32_t *tab)
{
    int i;

    for (i = 7; i >= 0; i--) {
        if (tab[i] != 0) {
            return i * 32 + apic_fls_bit(tab[i]);
        }
    }

    return -1;
}

/**
 * @brief          依据指定 LVT 表项将中断投递到本地 LAPIC
 *
 * @details        读取 s->lvt[vector]：若该表项被屏蔽（APIC_LVT_MASKED）则直接返回；
 *                 按投递模式（bits 10..8）分派：SMI/NMI/EXTINT 记录为不支持；
 *                 FIXED 模式默认边沿触发，LINT0/LINT1 且带电平触发位时按电平处理，
 *                 最终以表项低 8 位作为向量号调用 apic_set_irq。
 *
 * @param[in,out]  s      LAPIC 状态指针
 * @param[in]      vector 要使用的本地向量表（LVT）索引，取值 0..APIC_LVT_NB-1
 */
static void apic_local_deliver(apic_state_t *s, int vector)
{
    uint32_t lvt = s->lvt[vector];
    int      trigger_mode;

    if (lvt & APIC_LVT_MASKED) {
        return;
    }

    switch ((lvt >> 8) & 7) {
        case APIC_DM_SMI:
            APIC_LOG(ERR, "SMI Interrupts not supported!\n");
            break;

        case APIC_DM_NMI:
            APIC_LOG(ERR, "NMI Interrupts not supported!\n");
            break;

        case APIC_DM_EXTINT:
            APIC_LOG(ERR, "EXTInterrupts not delivered via apic_local_deliver\n");
            break;

        case APIC_DM_FIXED:
            trigger_mode = APIC_TRIGGER_EDGE;

            if ((vector == APIC_LVT_LINT0 || vector == APIC_LVT_LINT1) && (lvt & APIC_LVT_LEVEL_TRIGGER)) {
                trigger_mode = APIC_TRIGGER_LEVEL;
            }

            apic_set_irq(s, lvt & 0xff, trigger_mode);
        default:
            break;
    }
}

#if 0
/**
 * @brief          经由 LINT1 本地向量表向本 LAPIC 投递一次外部 NMI
 *
 * @details        直接以 APIC_LVT_LINT1 调用 apic_local_deliver，由 LVT1 表项
 *                 决定 NMI 的投递方式；当前位于 #if 0 中未参与编译。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
static void apic_external_nmi(apic_state_t *s)
{
    apic_local_deliver(s, APIC_LVT_LINT1);
}
#endif

/*
 * 遍历宏：按 deliver_bitmask 中每个置位的全局索引定位 apic_base + 索引，
 * 跳过超出 guest->vcpu_count 的项后，对所选调用 code 片段。
 */
#define foreach_apic(apic_base, apic, deliver_bitmask, code)                                                                                         \
    {                                                                                                                                                \
        int __i, __j;                                                                                                                                \
        int nr_apics = apic_base->vcpu->guest->vcpu_count;                                                                                           \
        for (__i = 0; __i < MAX_APIC_WORDS; __i++) {                                                                                                 \
            uint32_t __mask = deliver_bitmask[__i];                                                                                                  \
            if (__mask) {                                                                                                                            \
                for (__j = 0; __j < 32; __j++) {                                                                                                     \
                    if (__mask & (1U << __j)) {                                                                                                      \
                        if ((__i * 32 + __j) >= nr_apics)                                                                                            \
                            continue;                                                                                                                \
                        apic = apic_base + (__i * 32 + __j);                                                                                         \
                        if (apic) {                                                                                                                  \
                            code;                                                                                                                    \
                        }                                                                                                                            \
                    }                                                                                                                                \
                }                                                                                                                                    \
            }                                                                                                                                        \
        }                                                                                                                                            \
    }

/**
 * @brief          在 LAPIC 总线上向目标位图选定的 APIC 投递一次中断
 *
 * @details        按 delivery_mode 分派：LOWPRI 找到位图最低置位项后仅投递给它；
 *                 SMI/NMI/INIT 记录为不支持并返回；FIXED/EXTINT 及后续通过
 *                 foreach_apic 对位图中每个目标调用 apic_set_irq；其余模式直接返回。
 *
 * @param[in]      apic_base       LAPIC 状态数组基址
 * @param[in]      deliver_bitmask 目标位图（MAX_APIC_WORDS 个 uint32_t，置位表示对应索引的 APIC 为目标）
 * @param[in]      delivery_mode   投递模式（APIC_DM_FIXED/LOWPRI/SMI/NMI/INIT/EXTINT 等）
 * @param[in]      vector_num      中断向量号
 * @param[in]      trigger_mode    触发模式（APIC_TRIGGER_EDGE=0 边沿，APIC_TRIGGER_LEVEL=1 电平）
 */
static void apic_bus_deliver(
    apic_state_t *apic_base, const uint32_t *deliver_bitmask, uint8_t delivery_mode, uint8_t vector_num, uint8_t trigger_mode)
{
    apic_state_t *apic_iter;

    switch (delivery_mode) {
        case APIC_DM_LOWPRI:
            /* XXX: search for focus processor, arbitration */
            {
                int i, d;
                d = -1;

                for (i = 0; i < MAX_APIC_WORDS; i++) {
                    if (deliver_bitmask[i]) {
                        d = i * 32 + apic_ffs_bit(deliver_bitmask[i]);
                        break;
                    }
                }

                if (d >= 0) {
                    apic_iter = apic_base + d;

                    if (apic_iter) {
                        apic_set_irq(apic_iter, vector_num, trigger_mode);
                    }
                }
            }

            return;

        case APIC_DM_FIXED:
            break;

        case APIC_DM_SMI:
            APIC_LOG(ERR, "SMI Interrupts not supported.\n");
#if 0
        foreach_apic(apic_iter, deliver_bitmask,
                     cpu_interrupt(CPU(apic_iter->cpu), CPU_INTERRUPT_SMI)
                    );
#endif
            return;

        case APIC_DM_NMI:
            APIC_LOG(ERR, "NMI Interrupts not supported.\n");
#if 0
        foreach_apic(apic_iter, deliver_bitmask,
                     cpu_interrupt(CPU(apic_iter->cpu), CPU_INTERRUPT_NMI)
                    );
#endif
            return;

        case APIC_DM_INIT:
            APIC_LOG(ERR, "INIT Interrupts not supported.\n");
#if 0
        /* normal INIT IPI sent to processors */
        foreach_apic(apic_iter, deliver_bitmask,
                     cpu_interrupt(CPU(apic_iter->cpu),
                                   CPU_INTERRUPT_INIT)
                    );
#endif
            return;

        case APIC_DM_EXTINT:
            /* handled in I/O APIC code */
            break;

        default:
            return;
    }

    foreach_apic(apic_base, apic_iter, deliver_bitmask, apic_set_irq(apic_iter, vector_num, trigger_mode));
}

/**
 * @brief          从模拟的从设备（IOAPIC/PIC）投递一次外部中断到 LAPIC 总线
 *
 * @details        先按 dest/dest_mode 计算目标位图，再调用 apic_bus_deliver 完成投递。
 *                 该入口在 slaves（IOAPIC/PIC）置起中断时被调用。
 *
 * @param[in]      s             LAPIC 状态数组基址（同时作为 apic_base 使用）
 * @param[in]      dest          目标字段（物理模式下为 APIC ID，逻辑模式下为逻辑目标）
 * @param[in]      dest_mode     目标模式：0=物理寻址，1=逻辑寻址
 * @param[in]      delivery_mode 投递模式
 * @param[in]      vector_num    中断向量号
 * @param[in]      trigger_mode  触发模式（边沿/电平）
 */
void apic_deliver_irq(apic_state_t *s, uint8_t dest, uint8_t dest_mode, uint8_t delivery_mode, uint8_t vector_num, uint8_t trigger_mode)
{
    uint32_t deliver_bitmask[MAX_APIC_WORDS];

    apic_get_delivery_bitmask(s, deliver_bitmask, dest, dest_mode);
    apic_bus_deliver(s, deliver_bitmask, delivery_mode, vector_num, trigger_mode);
}

/**
 * @brief          设备模拟框架中的 IRQ 处理回调：解析并投递来自从设备的中断
 *
 * @details        在持有 s->state_lock 的临界区内，用 SLAVE_IRQ_DECODE 从 level 中
 *                 解出 dest/dest_mode/del_mode/vector/tmode，再调用 apic_deliver_irq。
 *                 注意 irq 与 cpu 两个形参在当前实现中未被使用。
 *
 * @param[in]      irq    中断号（当前实现未使用，路由信息全部编码在 level 中）
 * @param[in]      cpu    目标 CPU 编号（当前实现未使用）
 * @param[in]      level  经 SLAVE_IRQ_ENCODE 编码的 IRQ 电平值，作为解码输入
 * @param[in]      opaque 指向 LAPIC 状态数组基址（apic_state_t *）的用户数据
 */
void apic_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    irq_flags_t   flags;
    apic_state_t *s = opaque;
    uint8_t       dest, dest_mode, del_mode, tmode, vnum;

    vmm_spin_lock_irq_save(&s->state_lock, flags);

    SLAVE_IRQ_DECODE(level, dest, dest_mode, del_mode, vnum, tmode);

    apic_deliver_irq(s, dest, dest_mode, del_mode, vnum, tmode);

    vmm_spin_unlock_irq_restore(&s->state_lock, flags);
}

#if 0
/**
 * @brief          依据 MSR 写入值更新 LAPIC 的 APIC 基址（apicbase）
 *
 * @details        新基址取 val 的 0xfffff000（页对齐地址位），BSP 与 ENABLE
 *                 标志位保留自原 s->apicbase；若 val 未置 ENABLE（请求禁用 APIC），
 *                 则强制清除 ENABLE、清除该 CPU 的 APIC 特性并关闭 spurious_vec
 *                 使能位——禁用后无法再次启用；当前位于 #if 0 中未参与编译。
 *
 * @param[in,out]  s   LAPIC 状态指针
 * @param[in]      val 写入的 IA32_APICBASE MSR 值
 */
static void apic_set_base(apic_state_t *s, uint64_t val)
{
    s->apicbase = (val & 0xfffff000) |
                  (s->apicbase & (MSR_IA32_APICBASE_BSP | MSR_IA32_APICBASE_ENABLE));

    /* if disabled, cannot be enabled again */
    if (!(val & MSR_IA32_APICBASE_ENABLE)) {
        s->apicbase &= ~MSR_IA32_APICBASE_ENABLE;
        cpu_clear_apic_feature(&s->cpu->env);
        s->spurious_vec &= ~APIC_SV_ENABLE;
    }
}

/**
 * @brief          以 8 位值设置任务优先级寄存器（TPR）
 *
 * @details        将 val 左移 4 位写入 s->tpr 并调用 apic_update_irq 重估中断；
 *                 当 VAPIC 处于活动状态（s->vapic_paddr 非 0）时，来自 cr8 的
 *                 更新被忽略；当前位于 #if 0 中未参与编译。
 *
 * @param[in,out]  s   LAPIC 状态指针
 * @param[in]      val 8 位优先级值（cr8 形式），内部左移 4 位存入 tpr
 */
static void apic_set_tpr(apic_state_t *s, uint8_t val)
{
    /* Updates from cr8 are ignored while the VAPIC is active */
    if (!s->vapic_paddr) {
        s->tpr = val << 4;
        apic_update_irq(s);
    }
}

/**
 * @brief          读取当前 TPR 并折算为 8 位（cr8 形式）
 *
 * @details        返回 s->tpr 右移 4 位的结果；原先同步 VAPIC 的调用已在内部
 *                 #if 0 中禁用；本函数当前位于外层 #if 0 中未参与编译。
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         8 位任务优先级值（s->tpr >> 4）
 */
static uint8_t apic_get_tpr(apic_state_t *s)
{
#if 0
    apic_sync_vapic(s, SYNC_FROM_VAPIC);
#endif
    return s->tpr >> 4;
}
#endif

/**
 * @brief          计算并返回处理器优先级寄存器（PPR）的值
 *
 * @details        PPR 取 TPR 与 ISR 中最高优先级中断的较大者：比较 tpr>>4 与
 *                 isrv>>4，若 tpr 不小于正在服务的最高优先级则返回 s->tpr，
 *                 否则返回由 ISR 推导出的 isrv<<4。
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         PPR 优先级值（数值越高优先级越低）
 */
static int apic_get_ppr(apic_state_t *s)
{
    int tpr, isrv, ppr;

    tpr  = (s->tpr >> 4);
    isrv = get_highest_priority_int(s->isr);

    if (isrv < 0) {
        isrv = 0;
    }

    isrv >>= 4;

    if (tpr >= isrv) {
        ppr = s->tpr;
    } else {
        ppr = isrv << 4;
    }

    return ppr;
}

/**
 * @brief          获取当前 APIC 的总线仲裁优先级
 *
 * @param[in]      s LAPIC 状态指针（当前实现未使用）
 *
 * @return         恒返回 0：仲裁（arbitration）逻辑尚未实现
 */
static int apic_get_arb_pri(apic_state_t *s)
{
    /* XXX: arbitration */
    return 0;
}

/**
 * @brief          判断是否有可被服务的中断待处理
 *
 * @details        取 IRR 中最高优先级中断 irrv，与 PPR 比较其优先级（高 4 位）。
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         >0：存在待处理中断，返回其优先级编号（数值上为向量号 +1）；
 *                 0 ：无中断待处理；
 *                 <0：有中断但优先级不高于 PPR，被屏蔽（返回 -1）
 */
static int apic_irq_pending(apic_state_t *s)
{
    int irrv, ppr;
    irrv = get_highest_priority_int(s->irr);

    if (irrv < 0) {
        return 0;
    }

    ppr = apic_get_ppr(s);

    if (ppr && (irrv & 0xf0) <= (ppr & 0xf0)) {
        return -1;
    }

    return irrv;
}

/**
 * @brief          向 CPU 应答一个中断（消费 IRR 中最高优先级请求）
 *
 * @details        要求 s 非空且 APIC 已使能（spurious_vec 含 APIC_SV_ENABLE）。
 *                 取 apic_irq_pending 结果：>0 时清除对应 IRR 位并置位 ISR 位后返回。
 *
 * @param[in]      s LAPIC 状态指针，允许为 NULL（此时按无中断处理）
 *
 * @return         被应答中断的优先级编号（数值上为向量号 +1）；
 *                 APIC 未安装/未使能或无待处理中断返回 -1；
 *                 中断被优先级屏蔽时返回伪中断向量（spurious_vec & 0xff）
 */
int apic_get_interrupt(apic_state_t *s)
{
    int intno;

    /* if the APIC is installed or enabled, we let the 8259 handle the
       IRQs */
    if (!s) {
        return -1;
    }

    if (!(s->spurious_vec & APIC_SV_ENABLE)) {
        return -1;
    }

    intno = apic_irq_pending(s);

    if (intno == 0) {
        return -1;
    } else if (intno < 0) {
        return s->spurious_vec & 0xff;
    }

    apic_reset_bit(s->irr, intno);
    apic_set_bit(s->isr, intno);

    return intno;
}

/**
 * @brief          在有待处理中断时通知（置起）关联 vcpu 的 IRQ
 *
 * @details        APIC 未使能则直接返回；若 apic_irq_pending 结果为正，则取中断号
 *                 并通过 vmm_vcpu_irq_assert 置起对应 vcpu 的软中断。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
static void apic_update_irq(apic_state_t *s)
{
    int intno;

    if (!(s->spurious_vec & APIC_SV_ENABLE)) {
        return;
    }

    if (apic_irq_pending(s) > 0) {
        intno = apic_get_interrupt(s);
        vmm_vcpu_irq_assert(s->vcpu, intno, 0);
    }
}

/**
 * @brief          在 IRR 中登记一个中断请求并按触发模式更新 TMR，随后触发投递判定
 *
 * @details        置位 s->irr 中 vector_num 位；trigger_mode 非 0 置位否则清除 TMR 中
 *                 对应位；若启用了 VAPIC（vapic_paddr 非 0）则插入 smp 内存屏障，
 *                 最后调用 apic_update_irq。
 *
 * @param[in,out]  s            LAPIC 状态指针
 * @param[in]      vector_num   中断向量号，同时作为 IRR/TMR 的全局位索引
 * @param[in]      trigger_mode 触发模式：0=边沿触发，非 0=电平触发
 */
static void apic_set_irq(apic_state_t *s, int vector_num, int trigger_mode)
{
    apic_set_bit(s->irr, vector_num);

    if (trigger_mode) {
        apic_set_bit(s->tmr, vector_num);
    } else {
        apic_reset_bit(s->tmr, vector_num);
    }

    if (s->vapic_paddr) {
        /*
         * The vcpu thread needs to see the new IRR before we pull its current
         * TPR value. That way, if we miss a lowering of the TRP, the guest
         * has the chance to notice the new IRR and poll for IRQs on its own.
         */
        arch_smp_mb();
    }

    apic_update_irq(s);
}

/**
 * @brief          处理中断结束（EOI）：清除 ISR 中最高优先级正在服务位
 *
 * @details        取 ISR 最高优先级位 isrv，若存在则复位该位，再调用 apic_update_irq。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
static void apic_eoi(apic_state_t *s)
{
    int isrv;
    isrv = get_highest_priority_int(s->isr);

    if (isrv < 0) {
        return;
    }

    apic_reset_bit(s->isr, isrv);
#if 0

    if (!(s->spurious_vec & APIC_SV_DIRECTED_IO) && apic_get_bit(s->tmr, isrv)) {
        ioapic_eoi_broadcast(isrv);
    }

#endif
    apic_update_irq(s);
}

/**
 * @brief          按目标 ID 在数组中查找其索引，作为数组索引与 ID 相等的快捷路径
 *
 * @param[in]      base LAPIC 状态数组基址
 * @param[in]      dest 目标 APIC ID
 *
 * @return         当 base[dest].id 恰等于 dest 时返回 dest（其数组索引），否则返回 -1
 */
static int apic_find_dest(apic_state_t *base, uint8_t dest)
{
    apic_state_t *apic = base + dest;

    if (apic && apic->id == dest) {
        return dest; /* shortcut in case apic->id == apic->idx */
    }

    return -1;
}

/**
 * @brief          依据目标与目标模式计算投递目标位图
 *
 * @details        物理模式（dest_mode==0）下：dest==0xff 视为广播，全部置 1；
 *                 否则清零后用 apic_find_dest 仅置位命中的那一个目标。
 *                 逻辑模式（dest_mode!=0）当前不支持，仅记录错误。
 *
 * @param[in]      apic_base        LAPIC 状态数组基址
 * @param[out]     deliver_bitmask  输出的目标位图（MAX_APIC_WORDS 个 uint32_t）
 * @param[in]      dest             目标字段（APIC ID / 逻辑目标）
 * @param[in]      dest_mode        目标模式：0=物理寻址，非 0=逻辑寻址（暂不支持）
 */
static void apic_get_delivery_bitmask(apic_state_t *apic_base, uint32_t *deliver_bitmask, uint8_t dest, uint8_t dest_mode)
{
    if (dest_mode == 0) {
        if (dest == 0xff) {
            memset(deliver_bitmask, 0xff, MAX_APIC_WORDS * sizeof(uint32_t));
        } else {
            int idx = apic_find_dest(apic_base, dest);
            memset(deliver_bitmask, 0x00, MAX_APIC_WORDS * sizeof(uint32_t));

            if (idx >= 0) {
                apic_set_bit(deliver_bitmask, idx);
            }
        }
    } else {
        APIC_LOG(ERR, "Logical Interrupt delivery not supported!\n");
    }
}

#if 0
/**
 * @brief          记录 SIPI 启动向量并向关联 CPU 发起 SIPI 中断
 *
 * @details        将 vector_num 存入 s->sipi_vector，再通过 cpu_interrupt 对
 *                 s->cpu 置起 CPU_INTERRUPT_SIPI；当前位于 #if 0 中未参与编译，
 *                 且其调用的 cpu_interrupt/CPU() 为 QEMU 遗留接口。
 *
 * @param[in,out]  s          LAPIC 状态指针
 * @param[in]      vector_num SIPI 启动向量号（启动后代码段基址所在向量）
 */
static void apic_startup(apic_state_t *s, int vector_num)
{
    s->sipi_vector = vector_num;
    cpu_interrupt(CPU(s->cpu), CPU_INTERRUPT_SIPI);
}

/**
 * @brief          处理 SIPI：装载段描述符使 AP 自启动向量开始执行
 *
 * @details        先清除 s->cpu 上的 CPU_INTERRUPT_SIPI；若 s->wait_for_sipi
 *                 为 0（并非在等待 SIPI）则直接返回；否则以 s->sipi_vector 调用
 *                 cpu_x86_load_seg_cache_sipi 装载 SIPI 段并清 wait_for_sipi；
 *                 当前位于 #if 0 中未参与编译。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
void apic_sipi(apic_state_t *s)
{
    cpu_reset_interrupt(CPU(s->cpu), CPU_INTERRUPT_SIPI);

    if (!s->wait_for_sipi)
        return;

    cpu_x86_load_seg_cache_sipi(s->cpu, s->sipi_vector);
    s->wait_for_sipi = 0;
}
#endif

/**
 * @brief          处理由 ICR 发起的 IPI/中断投递，按目的地简写与投递模式选择目标后送总线
 *
 * @details        从 icr[0] 解析目的地简写（bits 19..18）：0 用 dest/dest_mode 计算位图，
 *                 1 仅投递自身，2 投递全体，3 投递除自身外的全体。INIT 模式在特定
 *                 电平/触发组合下仅刷新各目标 arb_id 并返回；其余交由 apic_bus_deliver。
 *
 * @param[in]      s             发起投递的 LAPIC 状态（读取其 icr 寄存器）
 * @param[in]      dest          目标字段
 * @param[in]      dest_mode     目标模式（0=物理，非 0=逻辑）
 * @param[in]      delivery_mode 投递模式
 * @param[in]      vector_num    中断向量号
 * @param[in]      trigger_mode  触发模式（边沿/电平）
 */
static void apic_deliver(apic_state_t *s, uint8_t dest, uint8_t dest_mode, uint8_t delivery_mode, uint8_t vector_num, uint8_t trigger_mode)
{
    uint32_t      deliver_bitmask[MAX_APIC_WORDS];
    int           dest_shorthand = (s->icr[0] >> 18) & 3;
    apic_state_t *apic_iter;

    switch (dest_shorthand) {
        case 0:
            apic_get_delivery_bitmask(s, deliver_bitmask, dest, dest_mode);
            break;

        case 1:
            memset(deliver_bitmask, 0x00, sizeof(deliver_bitmask));
            apic_set_bit(deliver_bitmask, s->idx);
            break;

        case 2:
            memset(deliver_bitmask, 0xff, sizeof(deliver_bitmask));
            break;

        case 3:
            memset(deliver_bitmask, 0xff, sizeof(deliver_bitmask));
            apic_reset_bit(deliver_bitmask, s->idx);
            break;
        default:
            break;
    }

    switch (delivery_mode) {
        case APIC_DM_INIT:
        {
            int trig_mode = (s->icr[0] >> 15) & 1;
            int level     = (s->icr[0] >> 14) & 1;

            if (level == 0 && trig_mode == 1) {
                foreach_apic(s, apic_iter, deliver_bitmask, apic_iter->arb_id = apic_iter->id);
                return;
            }
        } break;

#if 0

    case APIC_DM_SIPI:
        foreach_apic(apic_iter, deliver_bitmask,
                     apic_startup(apic_iter, vector_num) );
        return;
#endif
    }

    apic_bus_deliver(s, deliver_bitmask, delivery_mode, vector_num, trigger_mode);
}

/**
 * @brief          计算 APIC 定时器的当前计数值（Current Count）
 *
 * @details        以 vmm_timer_timestamp() 与 initial_count_load_time 之差右移
 *                 count_shift 得到已流逝的计数 d。周期模式下对 (initial_count+1) 取模
 *                 得到本周期剩余值；一次性模式下若已到时返回 0，否则返回 initial_count-d。
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         当前计数寄存器瞬时值（单位：按 count_shift 缩放后的计数）
 */
static uint32_t apic_get_current_count(apic_state_t *s)
{
    int64_t  d;
    uint32_t val;
    d = (vmm_timer_timestamp() - s->initial_count_load_time) >> s->count_shift;

    if (s->lvt[APIC_LVT_TIMER] & APIC_LVT_TIMER_PERIODIC) {
        /* periodic */
        val = s->initial_count - (d % ((uint64_t)s->initial_count + 1));
    } else {
        if (d >= s->initial_count) {
            val = 0;
        } else {
            val = s->initial_count - d;
        }
    }

    return val;
}

/**
 * @brief          计算下一次定时器到期时间并更新 s->next_time / s->timer_expiry
 *
 * @details        先把 timer_expiry 置 -1。若 LVT 定时器被屏蔽则返回 false；
 *                 周期模式下若 initial_count 为 0 返回 false，否则求下一个周期边界；
 *                 一次性模式下若已流逝时间不小于 initial_count 返回 false，
 *                 否则到期时间为 initial_count+1。成功时把 next_time/expiry 设为绝对时间。
 *
 * @param[in,out]  s            LAPIC 状态指针
 * @param[in]      current_time 当前时间戳，与 initial_count_load_time 同一时钟基准
 *                              （差值右移 count_shift 后换算为计数）
 *
 * @return         TRUE 表示已确定下一次到期时间（next_time/timer_expiry 有效）；
 *                 FALSE 表示定时器被屏蔽、一次性已到期或周期模式未加载计数
 */
bool apic_next_timer(apic_state_t *s, int64_t current_time)
{
    int64_t d;

    /* We need to store the timer state separately to support APIC
     * implementations that maintain a non-QEMU timer, e.g. inside the
     * host kernel. This open-coded state allows us to migrate between
     * both models. */
    s->timer_expiry = -1;

    if (s->lvt[APIC_LVT_TIMER] & APIC_LVT_MASKED) {
        return false;
    }

    d = (current_time - s->initial_count_load_time) >> s->count_shift;

    if (s->lvt[APIC_LVT_TIMER] & APIC_LVT_TIMER_PERIODIC) {
        if (!s->initial_count) {
            return false;
        }

        d = ((d / ((uint64_t)s->initial_count + 1)) + 1) * ((uint64_t)s->initial_count + 1);
    } else {
        if (d >= s->initial_count) {
            return false;
        }

        d = (uint64_t)s->initial_count + 1;
    }

    s->next_time    = s->initial_count_load_time + (d << s->count_shift);
    s->timer_expiry = s->next_time;

    return true;
}

/**
 * @brief          依据下一次到期时间重新装配（启动或停止）APIC 定时器事件
 *
 * @param[in,out]  s            LAPIC 状态指针
 * @param[in]      current_time 当前时间戳，作为 apic_next_timer 的计算基准
 */
static void apic_timer_update(apic_state_t *s, int64_t current_time)
{
    if (apic_next_timer(s, current_time)) {
        vmm_timer_event_stop(&s->timer);
        vmm_timer_event_start(&s->timer, s->next_time);
    } else {
        vmm_timer_event_stop(&s->timer);
    }
}

/**
 * @brief          APIC 定时器到期回调：投递定时器中断并更新下一次到期
 *
 * @param[in]      event 定时器事件，其 private 字段指向 apic_state_t
 *
 * @note           状态指针取自 event->private，即 probe 中绑定的 LAPIC 数组基址项。
 */
static void apic_timer(vmm_timer_event_t *event)
{
    apic_state_t *s = (apic_state_t *)event->private;

    apic_local_deliver(s, APIC_LVT_TIMER);
    apic_timer_update(s, s->next_time);
}

/**
 * @brief          LAPIC MMIO 寄存器读实现（按 32 位粒度返回指定寄存器值）
 *
 * @details        先用 cpu_get_current_apic 定位当前 vcpu 的 LAPIC，再按
 *                 index=(addr>>4)&0xff 选择寄存器（ID/版本/TPR/PPR/ISR/TMR/IRR/
 *                 ICR/LVT/计数器等）读取。非法地址会置 ESR_ILLEGAL_ADDRESS 并返回 0。
 *
 * @param[in]      base LAPIC 状态数组基址，用于定位当前 vcpu 的 LAPIC
 * @param[in]      addr 寄存器访问地址（内部右移 4 位得到寄存器索引）
 * @param[out]     dst  输出读取到的 32 位寄存器值
 *
 * @return         返回值实际用作状态码：读取成功返回 VMM_OK(0)；找不到与当前 vcpu
 *                 关联的 LAPIC 时记录错误并返回 0（两条路径均为 0，故声明为 uint32_t
 *                 但调用方无法据此区分失败，见代码问题报告）
 */
static uint32_t apic_ioport_read(apic_state_t *base, physical_addr_t addr, uint32_t *dst)
{
    apic_state_t *s;
    uint32_t      val;
    int           index;

    s = cpu_get_current_apic(base);

    if (!s) {
        APIC_LOG(ERR, "No LAPIC associated with current VCPU!\n");
        return 0;
    }

    index = (addr >> 4) & 0xff;

    switch (index) {
        case 0x02: /* id */
            val = s->id << 24;
            break;

        case 0x03:                                  /* version */
            val = 0x11 | ((APIC_LVT_NB - 1) << 16); /* version 0x11 */
            break;

        case 0x08:
            val = s->tpr;
            break;

        case 0x09:
            val = apic_get_arb_pri(s);
            break;

        case 0x0a:
            /* ppr */
            val = apic_get_ppr(s);
            break;

        case 0x0b:
            val = 0;
            break;

        case 0x0d:
            val = s->log_dest << 24;
            break;

        case 0x0e:
            val = s->dest_mode << 28;
            break;

        case 0x0f:
            val = s->spurious_vec;
            break;

        case 0x10 ... 0x17:
            val = s->isr[index & 7];
            break;

        case 0x18 ... 0x1f:
            val = s->tmr[index & 7];
            break;

        case 0x20 ... 0x27:
            val = s->irr[index & 7];
            break;

        case 0x28:
            val = s->esr;
            break;

        case 0x30:
        case 0x31:
            val = s->icr[index & 1];
            break;

        case 0x32 ... 0x37:
            val = s->lvt[index - 0x32];
            break;

        case 0x38:
            val = s->initial_count;
            break;

        case 0x39:
            val = apic_get_current_count(s);
            break;

        case 0x3e:
            val = s->divide_conf;
            break;

        default:
            s->esr |= ESR_ILLEGAL_ADDRESS;
            val = 0;
            break;
    }

    *dst = val;

    return VMM_OK;
}

/**
 * @brief          LAPIC MMIO 寄存器写实现（按寄存器索引分派写入与副作用）
 *
 * @details        先确认当前 vcpu 关联的 LAPIC 存在，再按 index=(addr>>4)&0xff 处理：
 *                 如写 TPR/EOI/ICR 等触发 apic_update_irq 或 apic_deliver，写 LVT 或
 *                 初值计数器时重新装配定时器，非法地址置 ESR_ILLEGAL_ADDRESS。
 *
 * @param[in,out]  s        LAPIC 状态数组基址；实际写入操作直接作用于 s 指向的状态
 * @param[in]      addr     寄存器访问地址（右移 4 位得到寄存器索引）
 * @param[in]      src_mask 字节写位掩码（当前实现未使用，由调用方按读宽传入）
 * @param[in]      val      待写入的 32 位寄存器值
 *
 * @return         写入成功返回 VMM_OK(0)；找不到与当前 vcpu 关联的 LAPIC 返回 0
 *
 * @note           虽然通过 cpu_get_current_apic 得到 per-vcpu 指针 apic 并判空，
 *                 但寄存器实际写入的是基址项 s，而非 apic，见代码问题报告。
 */
static int apic_ioport_write(apic_state_t *s, uint32_t addr, uint32_t src_mask, uint32_t val)
{
    apic_state_t *apic = cpu_get_current_apic(s);
    int           index;

    if (!apic) {
        APIC_LOG(ERR, "No LAPIC attached to current VCPU.\n");
        return 0;
    }

    index = (addr >> 4) & 0xff;

    switch (index) {
        case 0x02:
            s->id = (val >> 24);
            break;

        case 0x03:
            break;

        case 0x08:
            s->tpr = val;
            apic_update_irq(s);
            break;

        case 0x09:
        case 0x0a:
            break;

        case 0x0b: /* EOI */
            apic_eoi(s);
            break;

        case 0x0d:
            s->log_dest = val >> 24;
            break;

        case 0x0e:
            s->dest_mode = val >> 28;
            break;

        case 0x0f:
            s->spurious_vec = val & 0x1ff;
            apic_update_irq(s);
            break;

        case 0x10 ... 0x17:
        case 0x18 ... 0x1f:
        case 0x20 ... 0x27:
        case 0x28:
            break;

        case 0x30:
            s->icr[0] = val;
            apic_deliver(s, (s->icr[1] >> 24) & 0xff, (s->icr[0] >> 11) & 1, (s->icr[0] >> 8) & 7, (s->icr[0] & 0xff), (s->icr[0] >> 15) & 1);
            break;

        case 0x31:
            s->icr[1] = val;
            break;

        case 0x32 ... 0x37:
        {
            int n     = index - 0x32;
            s->lvt[n] = val;

            if (n == APIC_LVT_TIMER) {
                apic_timer_update(s, vmm_timer_timestamp());
            } else if (n == APIC_LVT_LINT0) {
                apic_update_irq(s);
            }
        } break;

        case 0x38:
            s->initial_count           = val;
            s->initial_count_load_time = vmm_timer_timestamp();
            apic_timer_update(s, s->initial_count_load_time);
            break;

        case 0x39:
            break;

        case 0x3e:
        {
            int v;
            s->divide_conf = val & 0xb;
            v              = (s->divide_conf & 3) | ((s->divide_conf >> 1) & 4);
            s->count_shift = (v + 1) & 7;
        } break;

        default:
            s->esr |= ESR_ILLEGAL_ADDRESS;
            break;
    }

    return VMM_OK;
}

/**
 * @brief          8 位读设备寄存器适配回调
 *
 * @param[in]      edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]      offset 相对寄存器基址的偏移
 * @param[out]     dst    输出按 8 位截断的寄存器值（仅在底层读取成功时写入）
 *
 * @return         透传 apic_ioport_read 的状态码（VMM_OK/0）
 */
static int apic_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = apic_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          16 位读设备寄存器适配回调
 *
 * @param[in]      edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]      offset 相对寄存器基址的偏移
 * @param[out]     dst    输出按 16 位截断的寄存器值（仅在底层读取成功时写入）
 *
 * @return         透传 apic_ioport_read 的状态码（VMM_OK/0）
 */
static int apic_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = apic_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          32 位读设备寄存器适配回调（直接透传给 apic_ioport_read）
 *
 * @param[in]      edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]      offset 相对寄存器基址的偏移
 * @param[out]     dst    输出 32 位寄存器值
 *
 * @return         透传 apic_ioport_read 的状态码（VMM_OK/0）
 */
static int apic_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    int ret_val = apic_ioport_read(edev->private, offset, dst);

    return ret_val;
}

/**
 * @brief          8 位写设备寄存器适配回调（调用 apic_ioport_write，src_mask=0xFFFFFF00）
 *
 * @param[in]  edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]  offset 相对寄存器基址的偏移
 * @param[in]  src    待写入的 8 位源值
 *
 * @return     透传 apic_ioport_write 的状态码（VMM_OK/0）
 */
static int apic_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    int ret_val = apic_ioport_write(edev->private, offset, 0xFFFFFF00, src);

    return ret_val;
}

/**
 * @brief          16 位写设备寄存器适配回调（调用 apic_ioport_write，src_mask=0xFFFF0000）
 *
 * @param[in]  edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]  offset 相对寄存器基址的偏移
 * @param[in]  src    待写入的 16 位源值
 *
 * @return     透传 apic_ioport_write 的状态码（VMM_OK/0）
 */
static int apic_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    int ret_val = apic_ioport_write(edev->private, offset, 0xFFFF0000, src);

    return ret_val;
}

/**
 * @brief          32 位写设备寄存器适配回调（调用 apic_ioport_write，src_mask=0x00000000）
 *
 * @param[in]  edev   被模拟设备，其 private 为 LAPIC 状态数组基址
 * @param[in]  offset 相对寄存器基址的偏移
 * @param[in]  src    待写入的 32 位源值
 *
 * @return     透传 apic_ioport_write 的状态码（VMM_OK/0）
 */
static int apic_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    int ret_val = apic_ioport_write(edev->private, offset, 0x00000000, src);

    return ret_val;
}

/**
 * @brief          设置 CPU 的 APIC 基址 MSR（占位实现，尚未移动映射区域）
 *
 * @param[in]      s   LAPIC 状态指针（当前实现未使用）
 * @param[in]      val 期望写入的 APIC 基址值（当前实现未使用）
 */
void cpu_set_apic_base(apic_state_t *s, uint64_t val)
{
    /* FIXME: Change the APIC base and move the region. */
}

/**
 * @brief          获取 CPU 的 APIC 基址 MSR 值
 *
 * @param[in]      s LAPIC 状态指针，允许为 NULL
 *
 * @return         s 非空时返回其 apicbase 字段；s 为空返回 0
 */
uint64_t cpu_get_apic_base(apic_state_t *s)
{
    if (s) {
        return s->apicbase;
    }

    return 0;
}

/**
 * @brief          判断该 LAPIC 对应的 CPU 是否为 BSP（启动处理器）
 *
 * @details        读取 apicbase，检查其 MSR_IA32_APICBASE_BSP 位。
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         BSP 位为真返回 TRUE；apicbase 未设置或该位为 0 返回 FALSE
 *
 * @note           当 apicbase 为 0 时错误日志会解引用 s->vcpu->name；若 s 为 NULL
 *                 则 cpu_get_apic_base 返回 0 并触发该解引用导致崩溃，见代码问题报告。
 */
bool cpu_is_bsp(apic_state_t *s)
{
    uint64_t base = cpu_get_apic_base(s);

    if (!base) {
        APIC_LOG(ERR, "LAPIC base not set for vcpu %s\n", s->vcpu->name);
        return 0;
    }

    return (base & MSR_IA32_APICBASE_BSP);
}

/**
 * @brief          设置 CPU 的 TPR（任务优先级寄存器）——占位实现
 *
 * @param[in]      s   LAPIC 状态指针；为空时立即返回
 * @param[in]      val 期望的 TPR 值（当前实现未使用，FIXME 未落地）
 */
void cpu_set_apic_tpr(apic_state_t *s, uint8_t val)
{
    if (!s) {
        return;
    }

    /* FIXME: Set the TPR */
}

/**
 * @brief          获取 CPU 的 TPR 值——占位实现
 *
 * @param[in]      s LAPIC 状态指针
 *
 * @return         恒返回 0（TPR 读取逻辑未实现）；s 为空同样返回 0
 */
uint8_t cpu_get_apic_tpr(apic_state_t *s)
{
    if (!s) {
        return 0;
    }

    /* FIXME: Return TPR */
    return 0;
}

/**
 * @brief          将 LAPIC 各寄存器/位图复位到上电初始状态并停止定时器
 *
 * @details        s 为空时直接返回；否则清零 TPR、ISR/TMR/IRR、ICR、ESR、计数器相关
 *                 字段，spurious_vec 置 0xff（APIC 使能位为 0，即默认关闭），
 *                 各 LVT 置 APIC_LVT_MASKED，dest_mode 置 0xf，最后停止定时器并将
 *                 timer_expiry 置 -1。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
void apic_init_reset(apic_state_t *s)
{
    int i;

    if (!s) {
        return;
    }

    s->tpr          = 0;
    s->spurious_vec = 0xff;
    s->log_dest     = 0;
    s->dest_mode    = 0xf;
    memset(s->isr, 0, sizeof(s->isr));
    memset(s->tmr, 0, sizeof(s->tmr));
    memset(s->irr, 0, sizeof(s->irr));

    for (i = 0; i < APIC_LVT_NB; i++) {
        s->lvt[i] = APIC_LVT_MASKED;
    }

    s->esr = 0;
    memset(s->icr, 0, sizeof(s->icr));
    s->divide_conf             = 0;
    s->count_shift             = 0;
    s->initial_count           = 0;
    s->initial_count_load_time = 0;
    s->next_time               = 0;
    s->wait_for_sipi           = 1;

    vmm_timer_event_stop(&s->timer);

    s->timer_expiry = -1;
}

/**
 * @brief          将该 LAPIC 标记为 BSP（在 apicbase 置 MSR_IA32_APICBASE_BSP 位）
 *
 * @param[in,out]  s LAPIC 状态指针
 *
 * @note           当前实现写作 `if (s) return;`，即 s 非空时立即返回而不修改任何状态，
 *                 仅在 s 为空时才执行置位——这实际会解引用空指针；疑似判空条件取反有误，
 *                 见代码问题报告。
 */
void apic_designate_bsp(apic_state_t *s)
{
    if (s) {
        return;
    }

    s->apicbase |= MSR_IA32_APICBASE_BSP;
}

/**
 * @brief          公共复位流程：装配 apicbase 后调用 apic_init_reset，并为 BSP 预设 LINT0
 *
 * @details        先由 cpu_is_bsp 判定是否 BSP，据此把 apicbase 设为默认地址并带使能位
 *                 （BSP 再加 BSP 位）；随后 apic_init_reset 复位其余状态；若为 BSP，则
 *                 将 LINT0 设为 0x700（ExtInt 投递）以便 PIC 中断可在 APIC 使能后送达。
 *
 * @param[in,out]  s LAPIC 状态指针
 */
static void apic_reset_common(apic_state_t *s)
{
    bool bsp;

    bsp         = cpu_is_bsp(s);
    s->apicbase = APIC_DEFAULT_ADDRESS | (bsp ? MSR_IA32_APICBASE_BSP : 0) | MSR_IA32_APICBASE_ENABLE;

    apic_init_reset(s);

    if (bsp) {
        /*
         * LINT0 delivery mode on CPU #0 is set to ExtInt at initialization
         * time typically by BIOS, so PIC interrupt can be delivered to the
         * processor when local APIC is enabled.
         */
        s->lvt[APIC_LVT_LINT0] = 0x700;
    }
}

/**
 * @brief          释放 LAPIC 模拟器所分配的私有状态
 *
 * @param[in]      edev 被模拟设备，其 private 指向 vmm_zalloc 分配的 APIC 状态数组
 *
 * @return         成功返回 VMM_OK 并把 edev->private 置 NULL；private 为空返回 VMM_ERR_FAIL
 */
static int apic_emulator_remove(vmm_emulate_device_t *edev)
{
    apic_state_t *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief 注册到设备模拟框架的 IRQ 芯片描述，回调将 IRQ 交由 apic_irq_handle 处理 */
static struct vmm_device_emulation_irqchip apic_irqchip = {
    .name   = "APIC",
    .handle = apic_irq_handle,
};

/**
 * @brief          探测并初始化 LAPIC 模拟器：为每个 vcpu 分配并复位一份 LAPIC 状态，注册 IRQ 芯片
 *
 * @details        按 guest->vcpu_count 以 vmm_zalloc 分配状态数组；遍历 vcpu 链表逐项
 *                 关联 guest/vcpu、设置 id 并调用 apic_reset_common 复位；初始化基址项的
 *                 自旋锁与定时器事件；从设备树读取 base_irq/num_irq 后逐个 IRQ 注册
 *                 apic_irqchip；最终把数组基址存入 edev->private。
 *
 * @param[in]      guest 目标虚拟机实例，提供 vcpu 数量与链表
 * @param[in,out]  edev  被探测设备，其 node 提供 base_irq/num_irq，成功后 private 指向状态数组
 * @param[in]      eid   设备树匹配节点 id（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；内存分配失败返回 VMM_ERR_NOMEM；
 *                 设备树缺少 base_irq/num_irq 时返回对应的读取错误码
 *
 * @note           INIT_SPIN_LOCK 与 INIT_TIMER_EVENT 仅作用于数组基址项 s，循环内重复初始化
 *                 的是 s->state_lock 而非每个 e->state_lock，且仅一个共享定时器，见代码问题报告。
 */
static int apic_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int           rc = VMM_OK;
    apic_state_t *s, *e;
    int           i = 0;
    irq_flags_t   flags;
    int           nr_vcpus = guest->vcpu_count;
    vmm_vcpu_t   *vcpu;

    APIC_LOG(VERBOSE, "Probe start\n");
    s = vmm_zalloc(sizeof(apic_state_t) * nr_vcpus);

    if (!s) {
        APIC_LOG(ERR, "APIC state allocation failed!\n");
        rc = VMM_ERR_NOMEM;
        goto apic_emulator_probe_done;
    }

    APIC_LOG(VERBOSE, "%d APICs in system.\n", nr_vcpus);

    /* initialize and assign each LAPIC to its vcpu */
    vmm_read_lock_irq_save_lite(&guest->vcpu_lock, flags);

    list_for_each_entry(vcpu, &guest->vcpu_list, head)
    {
        e        = s + i;
        e->guest = guest;
        e->vcpu  = vcpu;
        e->id    = i; /* APIC ID  (RO) */
        INIT_SPIN_LOCK(&s->state_lock);
        apic_reset_common(e);
        i++;
    }

    vmm_read_unlock_irq_restore_lite(&guest->vcpu_lock, flags);

    INIT_TIMER_EVENT(&s->timer, &apic_timer, s);

    if ((rc = vmm_device_tree_read_u32(edev->node, "base_irq", &s->base_irq)) != VMM_OK) {
        APIC_LOG(ERR, "Base IRQ not defined!\n");
        goto apic_emulator_probe_freestate_fail;
    }

    if ((rc = vmm_device_tree_read_u32(edev->node, "num_irq", &s->num_irq)) != VMM_OK) {
        APIC_LOG(ERR, "Number of IRQ not defined!\n");
        goto apic_emulator_probe_freestate_fail;
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &apic_irqchip, s);
    }

    edev->private = s;

    return VMM_OK;

apic_emulator_probe_freestate_fail:
    vmm_free(s);

apic_emulator_probe_done:
    return rc;
}

/**
 * @brief          复位设备：对数组中每个 vcpu 的 LAPIC 状态执行公共复位
 *
 * @param[in]      edev 被模拟设备，其 private 指向 APIC 状态数组
 *
 * @return         恒返回 VMM_OK
 */
static int apic_emulator_reset(vmm_emulate_device_t *edev)
{
    apic_state_t *s = edev->private;
    int           i, nr_vcpu = s->vcpu->guest->vcpu_count;

    APIC_LOG(VERBOSE, "Emulator reset.\n");

    for (i = 0; i < nr_vcpu; i++) {
        apic_reset_common(s);
        s++;
    }

    return VMM_OK;
}

/** @brief 设备树匹配表：以 type="pic" 且 compatible="lapic" 命中本模拟器 */
static struct vmm_device_tree_nodeid apic_emulator_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "lapic",
     },
    {/* end of list */                  },
};

/** @brief LAPIC 模拟器对象：声明名称、匹配表、字节序及各读写/复位/移除回调 */
static vmm_emulator_t apic_emulator = {
    .name        = "lapic",
    .match_table = apic_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = apic_emulator_probe,
    .read8       = apic_emulator_read8,
    .write8      = apic_emulator_write8,
    .read16      = apic_emulator_read16,
    .write16     = apic_emulator_write16,
    .read32      = apic_emulator_read32,
    .write32     = apic_emulator_write32,
    .reset       = apic_emulator_reset,
    .remove      = apic_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 LAPIC 模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码（VMM_OK 或错误码）
 */
static int __init apic_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&apic_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit apic_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&apic_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
