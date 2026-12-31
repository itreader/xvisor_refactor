/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file plic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief SiFive 平台级中断控制器（PLIC）模拟器
 *
 * @details 本文件依据 RISC-V 特权规范建模 PLIC：实现优先级、使能、
 *          挂起、阈值与认领/完成等内存映射寄存器，以及各 hart 上下文
 *          （M 态/S 态成对）的中断判定与向 guest vcpu 父中断线的投递。
 *          PLIC 中断均为电平触发。
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_vcpu_irq.h>

#define MODULE_DESC       "RISC-V PLIC Emulator"
#define MODULE_AUTHOR     "Anup Patel"
#define MODULE_LICENSE    "GPL"
#define MODULE_IPRIORITY  0
#define MODULE_INIT       plic_emulator_init
#define MODULE_EXIT       plic_emulator_exit

/*
 * 摘自 RISC-V 特权规范 v1.10：
 *
 * 全局中断源被分配较小的无符号整数标识，从 1 开始。中断 ID 0 保留，
 * 表示“无中断”。当两个或更多中断源具有相同的优先级时，中断 ID 还用于
 * 打破平局：ID 较小的中断源优先于 ID 较大的中断源。
 *
 * 特权规范未定义 PLIC 支持的最大设备数，标记为 'riscv,plic0' 的设备
 * （本模拟器唯一支持的类型，也是目前唯一实际存在的 PLIC）支持的最大
 * 值为 1024。如上所述 0 号设备被定义为不存在，因此实际仅支持 1023 个
 * 中断源。
 */

#define MAX_DEVICES       1024     /**< 支持的最大中断源数（0 号保留，实际可用 1023 个） */
#define MAX_CONTEXTS      15872    /**< 支持的最大 hart 上下文数 */

/*
 * PLIC 由一组内存映射控制寄存器构成，其内存布局如下：
 *
 * base + 0x000000: 保留（0 号中断源不存在）
 * base + 0x000004: Interrupt source 1 priority
 * base + 0x000008: Interrupt source 2 priority
 * ...
 * base + 0x000FFC: Interrupt source 1023 priority
 * base + 0x001000: Pending 0
 * base + 0x001FFF: Pending
 * base + 0x002000: Enable bits for sources 0-31 on context 0
 * base + 0x002004: Enable bits for sources 32-63 on context 0
 * ...
 * base + 0x0020FC: Enable bits for sources 992-1023 on context 0
 * base + 0x002080: Enable bits for sources 0-31 on context 1
 * ...
 * base + 0x002100: Enable bits for sources 0-31 on context 2
 * ...
 * base + 0x1F1F80: Enable bits for sources 992-1023 on context 15871
 * base + 0x1F1F84: Reserved
 * ...          (higher context IDs would fit here, but wouldn't fit
 *           inside the per-context priority vector)
 * base + 0x1FFFFC: Reserved
 * base + 0x200000: Priority threshold for context 0
 * base + 0x200004: Claim/complete for context 0
 * base + 0x200008: Reserved
 * ...
 * base + 0x200FFC: Reserved
 * base + 0x201000: Priority threshold for context 1
 * base + 0x201004: Claim/complete for context 1
 * ...
 * base + 0xFFE000: Priority threshold for context 15871
 * base + 0xFFE004: Claim/complete for context 15871
 * base + 0xFFE008: Reserved
 * ...
 * base + 0xFFFFFC: Reserved
 */

/** @name 优先级寄存器区布局
 *  @{
 */
#define PRIORITY_BASE     0        /**< 优先级区起始偏移（每个中断源一个 4 字节优先级寄存器） */
#define PRIORITY_PER_ID   4        /**< 相邻优先级寄存器的字节间隔，同时用作写入值的位宽截断量 */
/** @} */

/** @name 使能寄存器区布局
 *  @{
 */
#define ENABLE_BASE       0x2000   /**< 使能位向量区起始偏移（每个上下文一组 32 位使能字） */
#define ENABLE_PER_HART   0x80     /**< 相邻上下文的使能位向量间隔（字节） */
/** @} */

/** @name 上下文控制寄存器区布局
 *  @{
 */
#define CONTEXT_BASE      0x200000 /**< 上下文控制区起始偏移（阈值 + 认领/完成寄存器） */
#define CONTEXT_PER_HART  0x1000   /**< 相邻上下文控制区的间隔（字节） */
#define CONTEXT_THRESHOLD 0        /**< 上下文内优先级阈值寄存器的偏移 */
#define CONTEXT_CLAIM     4        /**< 上下文内认领/完成（claim/complete）寄存器的偏移 */
/** @} */

#define REG_SIZE          0x1000000 /**< 模拟器映射的寄存器总空间大小（字节） */

/** @brief PLIC 全局状态前向声明 */
struct plic_state;

/**
 * @brief PLIC 的单个 hart 上下文状态（M 态/S 态各一个）
 *
 * @details num 为偶数表示 M 态上下文、奇数表示 S 态上下文，
 *          c->num / 2 即对应 hart（guest vcpu）的编号。
 */
struct plic_context {
    struct plic_state *s;                    /**< 所属的 PLIC 全局状态 */

    uint32_t num;                            /**< 上下文编号（静态配置） */

    vmm_spinlock_t irq_lock;                 /**< 保护本上下文局部中断状态的自旋锁 */
    uint8_t        irq_priority_threshold;   /**< 上下文优先级阈值，低于该值的中断不投递 */
    uint32_t       irq_enable[MAX_DEVICES / 32];      /**< 中断使能位向量（每个源 1 位） */
    uint32_t       irq_pending[MAX_DEVICES / 32];     /**< 中断挂起位向量（每个源 1 位） */
    uint8_t        irq_pending_priority[MAX_DEVICES]; /**< 挂起时刻各源记录的优先级 */
    uint32_t       irq_claimed[MAX_DEVICES / 32];     /**< 已认领（claim 未 complete）位向量 */
};

/**
 * @brief PLIC 全局（设备级）状态
 */
struct plic_state {
    struct vmm_guest *guest;     /**< 所属 guest */

    uint32_t base_irq;           /**< 映射到 host 中断空间的起始中断号 */
    uint32_t num_irq;            /**< 中断源总数（含 0 号虚拟中断源） */
    uint32_t num_irq_word;       /**< 中断位向量所用 32 位字的个数 */
    uint32_t max_prio;           /**< 允许写入的最大优先级/阈值 */
    uint32_t parent_irq;         /**< 投递到 vcpu 的父中断号 */

    uint32_t             num_context; /**< 上下文个数（vcpu 数 * 2） */
    struct plic_context *contexts;    /**< 上下文数组 */

    vmm_spinlock_t irq_lock;                       /**< 保护全局中断状态的自旋锁 */
    uint8_t        irq_priority[MAX_DEVICES];      /**< 各中断源的全局优先级 */
    uint32_t       irq_level[MAX_DEVICES / 32];    /**< 各中断源的电平位向量 */
};

/**
 * @brief          在上下文挂起位图中挑选优先级最高的可认领中断
 *
 * @param[in]      s  PLIC 全局状态，提供中断源总数与字数
 * @param[in]      c  目标上下文，提供挂起/已认领位向量
 *
 * @return         最佳中断源的本地编号（0 起算）；无可认领中断时返回 0
 *
 * @details        遍历挂起位向量，跳过越界源和已认领源，取
 *                 irq_pending_priority 最大者；比较使用严格大于，故
 *                 同优先级时编号小的中断源胜出（符合规范的中断号裁决）。
 *
 * @note           调用前必须持有 c->irq_lock。
 */
static uint32_t __plic_context_best_pending_irq(struct plic_state *s, struct plic_context *c)
{
    uint8_t  best_irq_prio = 0;
    uint32_t i, j, irq, best_irq = 0;

    for (i = 0; i < s->num_irq_word; i++) {
        if (!c->irq_pending[i]) {
            continue;
        }

        for (j = 0; j < 32; j++) {
            irq = i * 32 + j;

            if ((s->num_irq <= irq) || !(c->irq_pending[i] & (1 << j)) || (c->irq_claimed[i] & (1 << j))) {
                continue;
            }

            if (!best_irq || (best_irq_prio < c->irq_pending_priority[irq])) {
                best_irq      = irq;
                best_irq_prio = c->irq_pending_priority[irq];
            }
        }
    }

    return best_irq;
}

/**
 * @brief          依据当前可挂起中断刷新向 vcpu 投递的父中断线
 *
 * @param[in]      s  PLIC 全局状态，提供 guest、vcpu 映射与父中断号
 * @param[in]      c  目标上下文，决定对应 vcpu（c->num / 2）
 *
 * @details        存在可认领的最高优先级中断时对 vcpu 拉起 parent_irq，
 *                 否则释放该中断线。
 *
 * @note           调用前必须持有 c->irq_lock。另注：本实现中
 *                 irq_priority_threshold 仅可读写，并未参与此处能否
 *                 投递的判定，与规范语义存在偏差。
 */
static void __plic_context_irq_update(struct plic_state *s, struct plic_context *c)
{
    uint32_t    best_irq = __plic_context_best_pending_irq(s, c);
    vmm_vcpu_t *vcpu     = vmm_manager_guest_vcpu(s->guest, c->num / 2);

    if (best_irq) {
        vmm_vcpu_irq_assert(vcpu, s->parent_irq, 0x0);
    } else {
        vmm_vcpu_irq_deassert(vcpu, s->parent_irq);
    }
}

/**
 * @brief          认领（claim）上下文当前最高优先级的挂起中断
 *
 * @param[in]      s  PLIC 全局状态，提供 guest、vcpu 映射与父中断号
 * @param[in]      c  目标上下文，提供挂起/已认领位向量
 *
 * @return         被认领中断源的本地编号；无可认领中断时返回 0
 *
 * @details        先清除 vcpu 上的父中断，再将最佳挂起中断置入
 *                 irq_claimed 位图（不再参与后续挑选），最后刷新中断线。
 *
 * @note           调用前必须持有 c->irq_lock。已认领位仅在电平中断线
 *                 撤销时清除（向 claim/complete 寄存器写完成值的操作
 *                 在本实现中被忽略）。
 */
static uint32_t __plic_context_irq_claim(struct plic_state *s, struct plic_context *c)
{
    uint32_t    best_irq = __plic_context_best_pending_irq(s, c);
    vmm_vcpu_t *vcpu     = vmm_manager_guest_vcpu(s->guest, c->num / 2);

    vmm_vcpu_irq_clear(vcpu, s->parent_irq);

    if (best_irq) {
        c->irq_claimed[best_irq / 32] |= (1 << (best_irq % 32));
    }

    __plic_context_irq_update(s, c);

    return best_irq;
}

/**
 * @brief          PLIC 的中断线处理回调（irqchip handle）
 *
 * @param[in]      irq     host 侧中断号，须落在 [base_irq, base_irq+num_irq) 内
 * @param[in]      cpu     触发中断的 CPU 编号；本实现未使用该参数
 * @param[in]      level   中断电平：非 0 表示拉起，0 表示撤销
 * @param[in]      opaque  注册时传入的 PLIC 全局状态指针（struct plic_state *）
 *
 * @details        将 host 中断号转换为本地源编号并更新全局 irq_level 位图；
 *                 随后按序扫描各上下文，对第一个使能了该源且（level 为 1 时）
 *                 记录其优先级、置起挂起位的上下文同步更新中断线后即停止；
 *                 level 为 0 时清除对应上下文的挂起位、记录的优先级与已认领位。
 *
 * @note           PLIC 中断均为电平触发，不支持边沿触发；越界中断号与
 *                 0 号虚拟源被直接忽略。
 */
static void plic_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    bool                 irq_marked = FALSE;
    irq_flags_t          flags, flags1;
    uint8_t              i, irq_prio, irq_word;
    uint32_t             irq_mask;
    struct plic_context *c = NULL;
    struct plic_state   *s = opaque;

    vmm_spin_lock_irq_save(&s->irq_lock, flags);

    if (irq < s->base_irq || (s->base_irq + s->num_irq) <= irq) {
        goto done;
    }

    irq -= s->base_irq;

    if (irq == 0) {
        goto done;
    }

    irq_prio = s->irq_priority[irq];
    irq_word = irq / 32;
    irq_mask = 1 << (irq % 32);

    if (level) {
        s->irq_level[irq_word] |= irq_mask;
    } else {
        s->irq_level[irq_word] &= ~irq_mask;
    }

    /*
     * Note: PLIC interrupts are level-triggered. As of now,
     * there is no notion of edge-triggered interrupts.
     */
    for (i = 0; i < s->num_context; i++) {
        c = &s->contexts[i];
        vmm_spin_lock_irq_save(&c->irq_lock, flags1);

        if (c->irq_enable[irq_word] & irq_mask) {
            if (level) {
                c->irq_pending[irq_word] |= irq_mask;
                c->irq_pending_priority[irq] = irq_prio;
            } else {
                c->irq_pending[irq_word] &= ~irq_mask;
                c->irq_pending_priority[irq] = 0;
                c->irq_claimed[irq_word] &= ~irq_mask;
            }

            __plic_context_irq_update(s, c);
            irq_marked = TRUE;
        }

        vmm_spin_unlock_irq_restore(&c->irq_lock, flags1);

        if (irq_marked) {
            break;
        }
    }

done:
    vmm_spin_unlock_irq_restore(&s->irq_lock, flags);
}

/**
 * @brief          读取指定中断源的优先级寄存器
 *
 * @param[in]      s       PLIC 全局状态
 * @param[in]      offset  优先级区内字节偏移，右移 2 位得到本地中断源编号
 * @param[out]     dst     接收读取到的优先级（受写入截断影响，最大 0xF）
 *
 * @return         成功返回 VMM_OK；中断源编号为 0 或不小于 num_irq 时
 *                 返回 VMM_ERR_INVALID 且不写出 dst
 */
static int plic_priority_read(struct plic_state *s, physical_addr_t offset, uint32_t *dst)
{
    irq_flags_t flags;
    uint32_t    irq = (offset >> 2);

    if (irq == 0 || irq >= s->num_irq) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&s->irq_lock, flags);
    *dst = s->irq_priority[irq];
    vmm_spin_unlock_irq_restore(&s->irq_lock, flags);

    return VMM_OK;
}

/**
 * @brief          写指定中断源的优先级寄存器
 *
 * @param[in]      s         PLIC 全局状态
 * @param[in]      offset    优先级区内字节偏移，右移 2 位得到本地中断源编号
 * @param[in]      src_mask  需保留旧值的位掩码（置 1 位保留，置 0 位被更新）
 * @param[in]      src       写入值，与 src_mask 合成的结果截断至低 4 位后生效
 *
 * @return         成功返回 VMM_OK；中断源编号为 0 或不小于 num_irq 时
 *                 返回 VMM_ERR_INVALID 且不修改状态
 *
 * @note           位宽截断量取自 PRIORITY_PER_ID（寄存器步长 4），
 *                 即优先级实际只有 4 位。
 */
static int plic_priority_write(struct plic_state *s, physical_addr_t offset, uint32_t src_mask, uint32_t src)
{
    irq_flags_t flags;
    uint32_t    val, irq = (offset >> 2);

    if (irq == 0 || irq >= s->num_irq) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&s->irq_lock, flags);
    val = s->irq_priority[irq] & src_mask;
    val |= src & ~src_mask;
    val &= ((1 << PRIORITY_PER_ID) - 1);
    s->irq_priority[irq] = val;
    vmm_spin_unlock_irq_restore(&s->irq_lock, flags);

    return VMM_OK;
}

/**
 * @brief          读取上下文使能位向量中的某个 32 位字
 *
 * @param[in]      s       PLIC 全局状态，提供字数上界 num_irq_word
 * @param[in]      c       目标上下文
 * @param[in]      offset  使能区内字节偏移，右移 2 位得到使能字下标
 * @param[out]     dst     接收该使能字的 32 位位向量
 *
 * @return         成功返回 VMM_OK；下标超出 num_irq_word 时返回
 *                 VMM_ERR_INVALID 且不写出 dst
 *
 * @note           边界判断为 num_irq_word < irq_word（严格小于），
 *                 下标恰等于 num_irq_word 时仍会访问越界的使能字。
 */
static int plic_context_enable_read(struct plic_state *s, struct plic_context *c, physical_addr_t offset, uint32_t *dst)
{
    irq_flags_t flags;
    uint32_t    irq_word = offset >> 2;

    if (s->num_irq_word < irq_word) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&c->irq_lock, flags);
    *dst = c->irq_enable[irq_word];
    vmm_spin_unlock_irq_restore(&c->irq_lock, flags);

    return VMM_OK;
}

/**
 * @brief          写上下文使能位向量中的某个 32 位字并同步挂起状态
 *
 * @param[in]      s         PLIC 全局状态，提供全局电平与优先级
 * @param[in]      c         目标上下文
 * @param[in]      offset    使能区内字节偏移，右移 2 位得到使能字下标
 * @param[in]      src_mask  需保留旧值的位掩码（置 1 位保留，置 0 位被更新）
 * @param[in]      src       写入的使能位值
 *
 * @return         成功返回 VMM_OK；下标超出 num_irq_word 时返回
 *                 VMM_ERR_INVALID 且不修改状态
 *
 * @details        先按掩码合成新值（下标 0 时强制清除 bit0，禁止使能
 *                 0 号虚拟源），再对每个发生翻转的位：若新值为使能且
 *                 全局电平为 1 则置挂起并记录优先级，若变为禁止则清除
 *                 挂起、记录优先级与已认领位，最后刷新中断线。
 *
 * @note           边界判断与 enable_read 相同，下标等于 num_irq_word 时
 *                 存在越界访问风险。
 */
static int plic_context_enable_write(struct plic_state *s, struct plic_context *c, physical_addr_t offset, uint32_t src_mask, uint32_t src)
{
    uint8_t     irq_prio;
    irq_flags_t flags, flags1;
    uint32_t    i, irq, irq_mask;
    uint32_t    irq_word = offset >> 2;
    uint32_t    old_val, new_val, xor_val;

    if (s->num_irq_word < irq_word) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save(&s->irq_lock, flags);

    vmm_spin_lock_irq_save(&c->irq_lock, flags1);

    old_val = c->irq_enable[irq_word];
    new_val = (old_val & src_mask) | (src & ~src_mask);

    if (irq_word == 0) {
        new_val &= ~0x1;
    }

    c->irq_enable[irq_word] = new_val;

    xor_val                 = old_val ^ new_val;

    for (i = 0; i < 32; i++) {
        irq      = irq_word * 32 + i;
        irq_mask = 1 << i;
        irq_prio = s->irq_priority[irq];

        if (!(xor_val & irq_mask)) {
            continue;
        }

        if ((new_val & irq_mask) && (s->irq_level[irq_word] & irq_mask)) {
            c->irq_pending[irq_word] |= irq_mask;
            c->irq_pending_priority[irq] = irq_prio;
        } else if (!(new_val & irq_mask)) {
            c->irq_pending[irq_word] &= ~irq_mask;
            c->irq_pending_priority[irq] = 0;
            c->irq_claimed[irq_word] &= ~irq_mask;
        }
    }

    __plic_context_irq_update(s, c);

    vmm_spin_unlock_irq_restore(&c->irq_lock, flags1);

    vmm_spin_unlock_irq_restore(&s->irq_lock, flags);

    return VMM_OK;
}

/**
 * @brief          读取上下文控制区的寄存器（阈值或认领）
 *
 * @param[in]      s       PLIC 全局状态
 * @param[in]      c       目标上下文
 * @param[in]      offset  上下文区内偏移：CONTEXT_THRESHOLD 或 CONTEXT_CLAIM
 * @param[out]     dst     阈值偏移时接收优先级阈值；认领偏移时接收本次
 *                         认领到的中断源编号（无中断为 0）
 *
 * @return         成功返回 VMM_OK；offset 非上述两者时返回 VMM_ERR_INVALID
 */
static int plic_context_read(struct plic_state *s, struct plic_context *c, physical_addr_t offset, uint32_t *dst)
{
    int         rc = VMM_OK;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&c->irq_lock, flags);

    switch (offset) {
        case CONTEXT_THRESHOLD:
            *dst = c->irq_priority_threshold;
            break;

        case CONTEXT_CLAIM:
            *dst = __plic_context_irq_claim(s, c);
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    vmm_spin_unlock_irq_restore(&c->irq_lock, flags);

    return rc;
}

/**
 * @brief          写上下文控制区的寄存器（阈值或认领）
 *
 * @param[in]      s         PLIC 全局状态，提供 max_prio 上界
 * @param[in]      c         目标上下文
 * @param[in]      offset    上下文区内偏移：CONTEXT_THRESHOLD 或 CONTEXT_CLAIM
 * @param[in]      src_mask  需保留旧值的位掩码（仅对阈值寄存器有意义）
 * @param[in]      src       写入值；阈值须与掩码合成后截断至低 4 位
 *
 * @return         成功返回 VMM_OK；阈值超过 max_prio 或 offset 非法时
 *                 返回 VMM_ERR_INVALID
 *
 * @details        写 CONTEXT_CLAIM 被忽略（本实现不处理 complete 语义，
 *                 已认领位依赖中断电平撤销清除）；写操作成功后均刷新
 *                 一次中断线。
 */
static int plic_context_write(struct plic_state *s, struct plic_context *c, physical_addr_t offset, uint32_t src_mask, uint32_t src)
{
    uint32_t    val;
    int         rc = VMM_OK;
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&c->irq_lock, flags);

    switch (offset) {
        case CONTEXT_THRESHOLD:
            val = c->irq_priority_threshold & src_mask;
            val |= (src & ~src_mask);
            val &= ((1 << PRIORITY_PER_ID) - 1);

            if (val <= s->max_prio) {
                c->irq_priority_threshold = val;
            } else {
                rc = VMM_ERR_INVALID;
            }

            break;

        case CONTEXT_CLAIM:
            break;

        default:
            rc = VMM_ERR_INVALID;
            break;
    };

    if (rc == VMM_OK) {
        __plic_context_irq_update(s, c);
    }

    vmm_spin_unlock_irq_restore(&c->irq_lock, flags);

    return rc;
}

/**
 * @brief          模拟器统一读入口：按偏移分区派发寄存器读
 *
 * @param[in]      edev    模拟设备，其 private 指向 PLIC 全局状态
 * @param[in]      offset  设备内字节偏移（先按 4 字节对齐后再派发）
 * @param[out]     dst     接收寄存器读出值
 * @param[in]      size    访问宽度；本实现未使用该参数
 *
 * @return         成功返回 VMM_OK；偏移落在优先级区 [0, 0x2000)、
 *                 使能区 [0x2000, 0x200000) 或上下文控制区
 *                 [0x200000, REG_SIZE) 之外，或上下文编号不小于
 *                 num_context 时返回 VMM_ERR_INVALID
 *
 * @details        优先级区直接寻址中断源优先级；使能区与上下文控制区
 *                 先以（偏移-区基址）/每 hart 间隔换算出上下文编号，
 *                 再将偏移折算回区内偏移后访问对应寄存器。
 */
static int plic_emulator_read(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst, uint32_t size)
{
    uint32_t           cntx;
    int                rc = VMM_ERR_INVALID;
    struct plic_state *s  = edev->private;

    offset &= ~0x3;

    if (PRIORITY_BASE <= offset && offset < ENABLE_BASE) {
        rc = plic_priority_read(s, offset, dst);
    } else if (ENABLE_BASE <= offset && offset < CONTEXT_BASE) {
        cntx = (offset - ENABLE_BASE) / ENABLE_PER_HART;
        offset -= cntx * ENABLE_PER_HART + ENABLE_BASE;

        if (cntx < s->num_context) {
            rc = plic_context_enable_read(s, &s->contexts[cntx], offset, dst);
        }
    } else if (CONTEXT_BASE <= offset && offset < REG_SIZE) {
        cntx = (offset - CONTEXT_BASE) / CONTEXT_PER_HART;
        offset -= cntx * CONTEXT_PER_HART + CONTEXT_BASE;

        if (cntx < s->num_context) {
            rc = plic_context_read(s, &s->contexts[cntx], offset, dst);
        }
    }

    return rc;
}

/**
 * @brief          模拟器统一写入口：按偏移分区派发寄存器写
 *
 * @param[in]      edev     模拟设备，其 private 指向 PLIC 全局状态
 * @param[in]      offset   设备内字节偏移（先按 4 字节对齐后再派发）
 * @param[in]      src_mask 需保留旧值的位掩码，透传给各区写函数
 * @param[in]      src      写入值，透传给各区写函数
 * @param[in]      size     访问宽度；本实现未使用该参数
 *
 * @return         成功返回 VMM_OK；偏移落在三个寄存器区之外，或
 *                 上下文编号不小于 num_context 时返回 VMM_ERR_INVALID
 *
 * @details        分区派发规则与 plic_emulator_read 相同。
 */
static int plic_emulator_write(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src_mask, uint32_t src, uint32_t size)
{
    uint32_t           cntx;
    int                rc = VMM_ERR_INVALID;
    struct plic_state *s  = edev->private;

    offset &= ~0x3;

    if (PRIORITY_BASE <= offset && offset < ENABLE_BASE) {
        rc = plic_priority_write(s, offset, src_mask, src);
    } else if (ENABLE_BASE <= offset && offset < CONTEXT_BASE) {
        cntx = (offset - ENABLE_BASE) / ENABLE_PER_HART;
        offset -= cntx * ENABLE_PER_HART + ENABLE_BASE;

        if (cntx < s->num_context) {
            rc = plic_context_enable_write(s, &s->contexts[cntx], offset, src_mask, src);
        }
    } else if (CONTEXT_BASE <= offset && offset < REG_SIZE) {
        cntx = (offset - CONTEXT_BASE) / CONTEXT_PER_HART;
        offset -= cntx * CONTEXT_PER_HART + CONTEXT_BASE;

        if (cntx < s->num_context) {
            rc = plic_context_write(s, &s->contexts[cntx], offset, src_mask, src);
        }
    }

    return rc;
}

/**
 * @brief          复位 PLIC 全部寄存器状态
 *
 * @param[in]      edev  模拟设备，其 private 指向 PLIC 全局状态
 *
 * @return         恒返回 VMM_OK
 *
 * @details        清零全局优先级与电平位图，再逐个上下文清零阈值、
 *                 使能、挂起、已认领位图及挂起优先级记录。
 *
 * @note           上下文内层清零循环以下标 i（上下文编号）而非 j
 *                 访问 irq_enable/irq_pending/irq_claimed/
 *                 irq_pending_priority 数组，既不能完整清零，也存在
 *                 数组越界风险，见代码问题报告。
 */
static int plic_emulator_reset(vmm_emulate_device_t *edev)
{
    int                  i, j;
    irq_flags_t          flags;
    struct plic_context *c;
    struct plic_state   *s = edev->private;

    vmm_spin_lock_irq_save(&s->irq_lock, flags);

    for (i = 0; i < MAX_DEVICES; i++) {
        s->irq_priority[i] = 0;
    }

    for (i = 0; i < MAX_DEVICES / 32; i++) {
        s->irq_level[i] = 0;
    }

    for (i = 0; i < s->num_context; i++) {
        c = &s->contexts[i];

        vmm_spin_lock_irq_save(&c->irq_lock, flags);

        c->irq_priority_threshold = 0;

        for (j = 0; j < MAX_DEVICES / 32; j++) {
            c->irq_enable[i]  = 0;
            c->irq_pending[i] = 0;
            c->irq_claimed[i] = 0;
        }

        for (j = 0; j < MAX_DEVICES; j++) {
            c->irq_pending_priority[i] = 0;
        }

        vmm_spin_unlock_irq_restore(&c->irq_lock, flags);
    }

    vmm_spin_unlock_irq_restore(&s->irq_lock, flags);

    return VMM_OK;
}

/** @brief PLIC 向中断仿真核心注册的 irqchip 描述 */
static struct vmm_device_emulation_irqchip plic_irqchip = {
    .name   = "PLIC",           /**< 名称，仅用于标识 */
    .handle = plic_irq_handle,  /**< 中断线电平变化时的处理回调 */
};

/**
 * @brief          探测并实例化一个 PLIC 模拟设备
 *
 * @param[in]      guest  所属 guest，提供 vcpu 数以推算上下文个数
 * @param[in]      edev   模拟设备，其 node 提供设备树属性，成功后
 *                        private 指向新建的 PLIC 全局状态
 * @param[in]      eid    匹配到的设备树节点 id；本实现未使用该参数
 *
 * @return         成功返回 VMM_OK；状态分配失败返回 VMM_ERR_NOMEM；
 *                 参数或容量非法（num_irq 超上限、max_priority 超上限、
 *                 上下文数超 MAX_CONTEXTS、缺少 parent_irq）返回
 *                 VMM_ERR_INVALID 或 VMM_ERR_NODEV
 *
 * @details        依次读取设备树属性 base_irq（默认 0）、num_irq
 *                 （默认 1023，另加 1 以容纳 0 号虚拟源）、
 *                 max_priority（默认 1<<PRIORITY_PER_ID，且不得超过
 *                 该值）、parent_irq（必需）；上下文数取 vcpu 数 * 2
 *                 （每 hart 的 M/S 态各一个）；最后为每个 host 中断号
 *                 注册 plic_irqchip 回调。
 *
 * @note           上下文数组分配失败时直接跳转返回，已分配的全局
 *                 状态 s 未释放，存在内存泄漏，见代码问题报告。
 */
static int plic_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    uint32_t             i;
    int                  rc = VMM_OK;
    struct plic_context *c;
    struct plic_state   *s;

    s = vmm_zalloc(sizeof(struct plic_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto plic_emulator_probe_done;
    }

    s->guest = guest;

    if (vmm_device_tree_read_u32(edev->node, "base_irq", &s->base_irq)) {
        s->base_irq = 0;
    }

    if (vmm_device_tree_read_u32(edev->node, "num_irq", &s->num_irq)) {
        s->num_irq = MAX_DEVICES - 1;
    }

    s->num_irq += 1; /* IRQ0 is dummy */

    if (s->num_irq > MAX_DEVICES) {
        rc = VMM_ERR_INVALID;
        goto plic_emulator_probe_freestate_fail;
    }

    s->num_irq_word = s->num_irq / 32;

    if ((s->num_irq_word * 32) < s->num_irq) {
        s->num_irq_word++;
    }

    if (vmm_device_tree_read_u32(edev->node, "max_priority", &s->max_prio)) {
        s->max_prio = 1UL << PRIORITY_PER_ID;
    }

    if (s->max_prio > (1UL << PRIORITY_PER_ID)) {
        rc = VMM_ERR_INVALID;
        goto plic_emulator_probe_freestate_fail;
    }

    rc = vmm_device_tree_read_u32(edev->node, "parent_irq", &s->parent_irq);

    if (rc) {
        goto plic_emulator_probe_freestate_fail;
    }

    s->num_context = guest->vcpu_count * 2;

    if (s->num_context > MAX_CONTEXTS) {
        rc = VMM_ERR_NODEV;
        goto plic_emulator_probe_freestate_fail;
    }

    s->contexts = vmm_zalloc(sizeof(*s->contexts) * s->num_context);

    if (!s->contexts) {
        rc = VMM_ERR_NOMEM;
        goto plic_emulator_probe_done;
    }

    for (i = 0; i < s->num_context; i++) {
        c      = &s->contexts[i];
        c->s   = s;
        c->num = i;
        INIT_SPIN_LOCK(&c->irq_lock);
    }

    INIT_SPIN_LOCK(&s->irq_lock);
    edev->private = s;

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &plic_irqchip, s);
    }

    goto plic_emulator_probe_done;

plic_emulator_probe_freestate_fail:
    vmm_free(s);

plic_emulator_probe_done:
    return rc;
}

/**
 * @brief          销毁 PLIC 模拟设备并释放其状态
 *
 * @param[in]      edev  模拟设备，其 private 指向 PLIC 全局状态
 *
 * @return         成功返回 VMM_OK；private 为空时返回 VMM_ERR_FAIL
 *
 * @details        注销探测时注册的每个 host 中断号的 irqchip 回调，
 *                 释放上下文数组与全局状态并清空 private。
 */
static int plic_emulator_remove(vmm_emulate_device_t *edev)
{
    uint32_t           i;
    struct plic_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, i, &plic_irqchip, s);
    }

    vmm_free(s->contexts);
    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/** @brief 设备树匹配表：兼容 "sifive,plic0" 类型的 "pic" 节点 */
static struct vmm_device_tree_nodeid plic_emulator_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "sifive,plic0",
     },
    {/* end of list */                  },
};

VMM_DECLARE_EMULATOR_SIMPLE(
    plic_emulator, "plic", plic_emulator_emuid_table, VMM_DEVICE_EMULATE_LITTLE_ENDIAN, plic_emulator_probe, plic_emulator_remove,
    plic_emulator_reset, NULL, plic_emulator_read, plic_emulator_write);

/**
 * @brief          模块初始化：向设备仿真核心注册 PLIC 模拟器
 *
 * @return         vmm_device_emulate_register_emulator() 的返回值，
 *                 成功为 VMM_OK
 */
static int __init plic_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&plic_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit plic_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&plic_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
