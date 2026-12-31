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
 * @file i8259.h
 * @author Himanshu Chauhan <hschauhan@nulltrace.org>
 * @brief Definitions related to i8259 PIC.
 *
 * This file has been largely adapted from QEMU source code. (i8259_internal.h)
 * Copyright (c) 2011 Jan Kiszka, Siemens AG
 */

#ifndef _I8259_INTERNAL_H
#define _I8259_INTERNAL_H

#include <vmm_error.h>
#include <vmm_manager.h>
#include <vmm_types.h>

/** @brief i8259 PIC 状态（前向声明） */
typedef struct i8259_state i8259_state_t;

/**
 * @brief          单片 8259A 可编程中断控制器的模拟状态
 *
 * @details        irr/imr/isr 以 8 位位图表示 8 个 IRQ 的请求、屏蔽与服务状态，
 *                 last_irr 用于边沿检测；级联时主片的 IR 位由从片的 parent_irq
 *                 映射而来，优先级由 priority_add 循环递增实现。
 */
struct i8259_state {
    double_list_t head; /**< 挂入全局 PIC 链表的节点 */

    uint8_t           last_irr;     /* edge detection */ /**< 上次采样到的 IRR，用于边沿触发检测 */
    uint8_t           irr;          /* interrupt request register */ /**< 中断请求寄存器 IRR */
    uint8_t           imr;          /* interrupt mask register */ /**< 中断屏蔽寄存器 IMR */
    uint8_t           isr;          /* interrupt service register */ /**< 中断服务寄存器 ISR */
    uint8_t           priority_add; /**< 当前最高优先级 IRQ 号 */
    uint8_t           int_base;     /* base of CPU programmed vector */ /**< 初始化时写入的中断向量基号 */
    uint8_t           read_reg_select; /**< 读操作目标是 IRR 还是 ISR */
    uint8_t           poll; /**< 处于 Poll 命令模式，等待读取中断字 */
    uint8_t           special_mask; /**< 特殊屏蔽模式（SSMM）已开启 */
    uint8_t           init_state; /**< ICW 初始化序列进度 */
    uint8_t           auto_eoi; /**< 自动 EOI 模式 */
    uint8_t           rotate_on_auto_eoi; /**< 自动 EOI 时同时轮转优先级 */
    uint8_t           special_fully_nested_mode; /**< 完全嵌套的特殊屏蔽模式 */
    uint8_t           init4;       /* true if 4 byte init */ /**< 初始化序列包含 ICW4（即 4 字节 ICW） */
    uint8_t           single_mode; /* true if slave pic is not initialized */ /**< 单片模式：从片未初始化 */
    uint8_t           elcr;        /* PIIX edge/trigger selection*/ /**< 边沿/电平选择寄存器 ELCR */
    uint8_t           elcr_mask; /**< ELCR 中可写的 IRQ 位掩码 */
    uint32_t          master;      /* reflects /SP input pin */ /**< 主片标志，对应 /SP 输入引脚 */
    uint32_t          iobase; /**< PIC 命令/数据端口在 I/O 空间的基地址 */
    uint32_t          elcr_addr; /**< ELCR 端口的 I/O 基地址 */
    struct vmm_guest *guest; /**< 所属游客实例 */
    vmm_spinlock_t    lock; /**< 保护 PIC 状态与中断评估的自旋锁 */
    uint32_t          base_irq; /**< 中断号到向量的映射基号 */
    uint32_t          num_irq; /**< 本 PIC 管理的 IRQ 数量 */
    uint32_t          parent_irq; /**< 级联到父 PIC 的 IRQ 号 */
    uint32_t          pic_slave_id; /* valid only if slave */ /**< 从片编号，仅主片有效时填写 */
};

/**
 * @brief          记录游客的主 PIC（架构侧实现）
 *
 * @details        由 PIC 模拟器在初始化主片时调用，把主片指针交给架构代码，
 *                 便于注入中断；具体实现位于 arch/x86 与 arch/arm 侧。
 *
 */
void  arch_set_guest_master_pic(struct vmm_guest *guest, struct i8259_state *s);

/**
 * @brief          记录游客的 PIC 链表（架构侧实现）
 *
 */
void  arch_set_guest_pic_list(struct vmm_guest *guest, void *pic_list);

/**
 * @brief          取得游客的 PIC 链表（架构侧实现）
 *
 *
 */
void *arch_get_guest_pic_list(struct vmm_guest *guest);

/**
 * @brief          评估并应答 PIC 当前的最高优先级中断
 *
 * @details        在 s->lock 保护下挑选 ISR/IMR 允许的最高优先级 IRQ，
 *                 必要时把级联从片的中断转换为主片对应位；自动 EOI 模式下
 *                 立即清除 ISR 位。
 *
 */
int   pic_read_irq(i8259_state_t *s);

#endif /* !_I8259_INTERNAL_H */
