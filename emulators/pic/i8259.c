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
 * @file i8259.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief i8259 可编程中断控制器（PIC）模拟器
 *
 * @details 本源码文件实现 i8259 PIC 模拟器：建模 IRR/IMR/ISR 寄存器与边沿
 *          检测，解析 ICW/OCW 初始化与操作命令序列，实现优先级轮换、EOI、
 *          主从 PIC 级联（从 PIC 经 IRQ2 挂接主 PIC），并完成中断向
 *          vcpu（直接断言）或 LAPIC（经 parent_irq 转发）的投递。
 *
 *          代码主要移植自 QEMU hw/intc/i8259.c
 *          （QEMU 8259 interrupt controller emulation,
 *           Copyright (c) 2003-2004 Fabrice Bellard）
 */
#include <vmm_device_emulate.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>
#include <vmm_vcpu_irq.h>

#include <arch_cpu_irq.h>
#include <emu/apic_common.h>
#include <emu/i8259.h>

#define MODULE_DESC      "i8259 PIC Emulator"
#define MODULE_AUTHOR    "Himanshu Chauhan"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      i8259_emulator_init
#define MODULE_EXIT      i8259_emulator_exit

/**
 * @brief PIC 调试日志等级枚举
 *
 * @details 数值越大表示输出越详细。I8259_LOG 宏仅在被打印语句的等级
 *          不大于运行时阈值 default_log_lvl 时才输出。
 */
enum i8259_debug_log_levels {
    I8259_LOG_LVL_ERR,     /**< 错误级：仅记录异常与致命错误 */
    I8259_LOG_LVL_INFO,    /**< 信息级：记录一般状态信息 */
    I8259_LOG_LVL_DEBUG,   /**< 调试级：记录读写与中断细节 */
    I8259_LOG_LVL_VERBOSE  /**< 详尽级：记录最详细的过程信息 */
};

static uint32_t default_log_lvl = I8259_LOG_LVL_INFO; /* 运行时日志阈值，默认输出到信息级 */

/* PIC 日志输出宏：lvl 为日志等级后缀，仅当该等级不超过 default_log_lvl 时才打印 */
#define I8259_LOG(lvl, fmt, args...)                                                                                                                 \
    do {                                                                                                                                             \
        if (I8259_LOG_LVL_##lvl <= default_log_lvl)                                                                                                  \
            vmm_printf("i8259: " fmt, ##args);                                                                                                       \
    } while (0);

/**
 * @name PIC 调试统计编译开关
 * @{
 */
#define DEBUG_IRQ_LATENCY 0        /* 置 1 时记录各 IRQ 断言时刻以统计延迟 */
#define DEBUG_IRQ_COUNT   0        /* 置 1 时统计各 IRQ 断言次数 */
/** @} */

#if DEBUG_PIC || DEBUG_IRQ_COUNT
static int irq_level[16];          /* 16 路 IRQ 的上一次电平，用于调试打印与边沿跟踪 */
#endif
#if DEBUG_IRQ_COUNT
static uint64_t irq_count[16];     /* 16 路 IRQ 的断言次数统计 */
#endif
#if DEBUG_IRQ_LATENCY
static int64_t irq_time[16];       /* 16 路 IRQ 最近一次断言的时间戳 */
#endif

/**
 * @name PIC 中断电平设置值
 * @{
 */
#define PIC_ASSERT_INT   1         /* 断言（置起）中断 */
#define PIC_DEASSERT_INT 0         /* 释放（清除）中断 */
/** @} */

/**
 * @brief 每个 guest 的 PIC 实例登记表
 *
 * @details 以链表挂接 guest 内所有已探测的 i8259 状态，供主 PIC 查找
 *          级联在其 IRQ2 上的从 PIC（见 get_slave_pic）。
 */
struct guest_pic_list {
    vmm_spinlock_t lock;      /**< 保护 pic_list 的自旋锁 */
    double_list_t  pic_list;  /**< i8259_state.head 组成的 PIC 链表头 */
};

/** @brief 请求挂起指定 guest 的所有 vcpu（架构层实现） */
extern void arch_guest_halt(struct vmm_guest *);

/**
 * @brief          返回 mask 中优先级最高的 IRQ（优先级最高即编号最小）
 *
 * @details        考虑 s->priority_add 轮换偏移：从 priority=0 起逐个检查
 *                 位 (priority + priority_add) & 7 是否在 mask 中置位，
 *                 返回第一个命中的偏移量。
 *
 * @param[in]      s    PIC 状态指针，提供优先级轮换值 priority_add
 * @param[in]      mask 待检查的 IRQ 位掩码（bit i 表示 IRQ i 有请求）
 *
 * @return         最高优先级 IRQ 相对 priority_add 的偏移（0..7）；
 *                 mask 为 0 时返回 8，表示没有 IRQ
 */
static int get_priority(i8259_state_t *s, int mask)
{
    int priority;

    if (mask == 0) {
        return 8;
    }

    priority = 0;

    while ((mask & (1 << ((priority + s->priority_add) & 7))) == 0) {
        priority++;
    }

    return priority;
}

/**
 * @brief          计算本 PIC 当前应当产生的中断号
 *
 * @details        以 irr & ~imr 求得待处理请求中的最高优先级，再与 ISR
 *                 （特殊屏蔽模式下还需按 imr 过滤）求得的当前服务优先级
 *                 比较：仅当请求优先级更高时才产生中断。主 PIC 处于特殊
 *                 全嵌套模式时，级联 IRQ（bit 2，来自从 PIC）不参与当前
 *                 优先级计算。
 *
 * @param[in]      s PIC 状态指针
 *
 * @return         应产生中断的 IRQ 号（0..7，已叠加 priority_add 轮换）；
 *                 无需产生中断时返回 -1
 */
static int pic_get_irq(i8259_state_t *s)
{
    int mask, cur_priority, priority;

    mask     = s->irr & ~s->imr;
    priority = get_priority(s, mask);

    if (priority == 8) {
        return -1;
    }

    /* compute current priority. If special fully nested mode on the
       master, the IRQ coming from the slave is not taken into account
       for the priority computation. */
    mask = s->isr;

    if (s->special_mask) {
        mask &= ~s->imr;
    }

    if (s->special_fully_nested_mode && s->master) {
        mask &= ~(1 << 2);
    }

    cur_priority = get_priority(s, mask);

    if (priority < cur_priority) {
        /* higher priority found: an irq should be generated */
        return (priority + s->priority_add) & 7;
    } else {
        return -1;
    }
}

/**
 * @brief          重新评估 INT 输出并按需投递中断
 *
 * @details        凡是可能改变输出的状态更新后都必须调用。取 guest 的
 *                 0 号 vcpu（不可得则直接返回）；pic_get_irq 无有效 IRQ
 *                 则不投递。从 PIC 将结果 IRQ 经 SLAVE_IRQ_ENCODE 编码后
 *                 通过 parent_irq 发给上级芯片；主 PIC 若 parent_irq 为
 *                 256（不经 LAPIC）则调用 pic_read_irq 取得向量号并向
 *                 vcpu 直接断言该 IRQ，否则作为 LAPIC 的从设备把编码后的
 *                 IRQ 发给 LAPIC。
 *
 * @param[in,out]  s PIC 状态指针（主 PIC 直连 vcpu 路径会经 pic_read_irq
 *                  更新其 ISR/IRR）
 */
static void pic_update_irq(i8259_state_t *s)
{
    int         irq;
    vmm_vcpu_t *vcpu = vmm_manager_guest_vcpu(s->guest, 0);
    uint32_t    level;
    uint32_t    vec;

    if (!vcpu) {
        return;
    }

    irq = pic_get_irq(s);

    if (irq < 0) {
        return;
    }

    if (!s->master) {
        level = SLAVE_IRQ_ENCODE(0, 0, 0, irq, 0);
        I8259_LOG(VERBOSE, "[slave]: IRQ# %d Level# 0x%x\n", s->parent_irq, level);
        vmm_device_emulate_emulate_irq(s->guest, s->parent_irq, level);
    } else {
        if (s->parent_irq == 256) {
            vec = pic_read_irq(s);

            if (vec < 32) {
                vmm_printf("vectors not set by guest (%d)\n", vec);
                return;
            }

            vmm_vcpu_irq_assert(vcpu, vec, 0);
            I8259_LOG(VERBOSE, "[master] i8259 assert IRQ# %d\n", irq);
        } else {
            I8259_LOG(
                VERBOSE,
                "[master] i8259 assert IRQ# %d "
                "on LAPIC\n",
                irq);
            /* we are slave to LAPIC. Send interrupt to it. */
            level = SLAVE_IRQ_ENCODE(0, 0, 0, irq, 0);
            vmm_device_emulate_emulate_irq(s->guest, s->parent_irq, level);
        }
    }

    I8259_LOG(VERBOSE, "pic%d: imr=%x irr=%x padd=%d int=0x%x\n", s->master ? 0 : 1, s->imr, s->irr, s->priority_add, irq);
}

/**
 * @brief          设置指定 IRQ 的输入电平，检测到上升沿时置位 IRR
 *
 * @details        elcr 对应位为 1 表示电平触发：电平直接置位/清除 irr 与
 *                 last_irr；否则按边沿触发处理：仅当 last_irr 对应位原先
 *                 为 0 时上升沿才置位 irr，last_irr 始终随电平更新。
 *                 最后调用 pic_update_irq 触发投递评估。调试编译开关下
 *                 还会记录电平变化、断言计数或时间戳（从 PIC 偏移 8）。
 *
 * @param[in,out]  s     PIC 状态指针
 * @param[in]      irq   IRQ 号（本 PIC 内 0..7）
 * @param[in]      level 输入电平：0 释放，非 0 断言
 */
static void pic_set_irq(i8259_state_t *s, int irq, int level)
{
    int mask = 1 << irq;

#if DEBUG_PIC || DEBUG_IRQ_COUNT || DEBUG_IRQ_LATENCY
    int irq_index = s->master ? irq : irq + 8;
#endif
#if DEBUG_PIC || DEBUG_IRQ_COUNT

    if (level != irq_level[irq_index]) {
        I8259_LOG(DEBUG, "pic_set_irq: irq=%d level=%d\n", irq_index, level);
        irq_level[irq_index] = level;
#if DEBUG_IRQ_COUNT

        if (level == 1) {
            irq_count[irq_index]++;
        }

#endif
    }

#endif
#if DEBUG_IRQ_LATENCY

    if (level) {
        irq_time[irq_index] = vmm_timer_timestamp();
    }

#endif

    if (s->elcr & mask) {
        /* level triggered */
        if (level) {
            s->irr |= mask;
            s->last_irr |= mask;
        } else {
            s->irr &= ~mask;
            s->last_irr &= ~mask;
        }
    } else {
        /* edge triggered */
        if (level) {
            if ((s->last_irr & mask) == 0) {
                s->irr |= mask;
            }

            s->last_irr |= mask;
        } else {
            s->last_irr &= ~mask;
        }
    }

    pic_update_irq(s);
}

/**
 * @brief          对中断 'irq' 执行应答（INTA 周期）处理
 *
 * @details        自动 EOI 模式下，若启用轮换则将 priority_add 更新为
 *                 irq+1；否则置位 ISR 中对应位表示进入服务。电平触发
 *                 （elcr 对应位置位）的中断不在此清除 IRR，边沿触发的
 *                 中断则清除 IRR 对应位。最后调用 pic_update_irq。
 *
 * @param[in,out]  s   PIC 状态指针（更新 isr/irr/priority_add）
 * @param[in]      irq 被应答的 IRQ 号（0..7）
 */
static void pic_intack(i8259_state_t *s, int irq)
{
    if (s->auto_eoi) {
        if (s->rotate_on_auto_eoi) {
            s->priority_add = (irq + 1) & 7;
        }
    } else {
        s->isr |= (1 << irq);
    }

    /* We don't clear a level sensitive interrupt here */
    if (!(s->elcr & (1 << irq))) {
        s->irr &= ~(1 << irq);
    }

    pic_update_irq(s);
}

/**
 * @brief          在 guest 的 PIC 链表中查找挂接于指定 parent_irq 的从 PIC
 *
 * @details        取 s 所属 guest 的 guest_pic_list，在自旋锁保护下遍历
 *                 链表，比较各 PIC 的 parent_irq 与给定值，命中即返回。
 *
 * @param[in]  s          主 PIC 状态指针，仅用于定位所属 guest 的 PIC 链表
 * @param[in]  parent_irq 要匹配的从 PIC 父中断号
 *
 * @return         匹配的从 PIC 状态指针；若链表中无匹配项，返回的是
 *                 list_for_each_entry 退出时的迭代游标（一个由链表头换算的
 *                 无效指针而非 NULL），调用方的判空检查因此可能失效，
 *                 见代码问题报告。
 */
i8259_state_t *get_slave_pic(struct i8259_state *s, uint32_t parent_irq)
{
    struct i8259_state    *spic  = NULL;
    struct guest_pic_list *plist = (struct guest_pic_list *)arch_get_guest_pic_list(s->guest);
    irq_flags_t            flags;

    vmm_spin_lock_irq_save(&plist->lock, flags);
    list_for_each_entry(spic, &plist->pic_list, head)
    {
        if (spic->parent_irq == parent_irq) {
            break;
        }
    }
    vmm_spin_unlock_irq_restore(&plist->lock, flags);

    return spic;
}

/**
 * @brief          应答当前中断并返回应投递的 CPU 中断向量号
 *
 * @details        先经 pic_get_irq 求主 PIC 应答的最高优先级 IRQ：
 *                 无有效 IRQ 时按伪中断处理（irq 视为 7），向量号为
 *                 int_base + 7。IRQ 为 2（级联自从 PIC）时查找从 PIC：
 *                 未找到则打印致命错误并挂起 guest（实现未在此返回，
 *                 仍会继续访问无效指针，见代码问题报告）；随后读取从
 *                 PIC 的 IRQ，无有效 IRQ 时按伪中断取 7，向量号按从
 *                 PIC 的 int_base 计算。最后对主 PIC 及（若有）从 PIC
 *                 调用 pic_intack 完成应答。
 *
 * @param[in,out]  s 主 PIC 状态指针（同时可能更新从 PIC 状态）
 *
 * @return         本次应答的 CPU 向量号（int_base + 最终 IRQ 号）
 */
int pic_read_irq(i8259_state_t *s)
{
    int            irq, irq2, intno;
    i8259_state_t *slave_pic;

    irq = pic_get_irq(s);

    if (irq >= 0) {
        if (irq == 2) {
            slave_pic = get_slave_pic(s, 2);

            if (!slave_pic) {
                I8259_LOG(
                    ERR,
                    "FATAL: Interrupt %d from slave"
                    "PIC but no slave PIC registered on "
                    "interrupt!\n",
                    irq);
                arch_guest_halt(s->guest);
            }

            irq2 = pic_get_irq(slave_pic);

            if (irq2 >= 0) {
                pic_intack(slave_pic, irq2);
            } else {
                /* spurious IRQ on slave controller */
                irq2 = 7;
            }

            intno = slave_pic->int_base + irq2;
        } else {
            intno = s->int_base + irq;
        }

        pic_intack(s, irq);
    } else {
        /* spurious IRQ on host controller */
        irq   = 7;
        intno = s->int_base + irq;
    }

#if DEBUG_PIC || DEBUG_IRQ_LATENCY

    if (irq == 2) {
        irq = irq2 + 8;
    }

#endif
#if DEBUG_IRQ_LATENCY
    vmm_printf("IRQ%d latency=%0.3fus\n", irq, (double)(vmm_timer_timestamp() - irq_time[irq]) * 1000000.0 / 1000000000ul);
#endif
    I8259_LOG(DEBUG, "pic_interrupt: irq=%d\n", irq);
    return intno;
}

/**
 * @brief          将 PIC 的运行时寄存器与初始化状态机恢复为复位缺省值
 *
 * @details        清零 elcr、last_irr、imr、isr、priority_add、
 *                 read_reg_select、poll、special_mask、init_state、
 *                 auto_eoi、rotate_on_auto_eoi、special_fully_nested_mode、
 *                 init4、single_mode；由于 elcr 先被清零，irr &= elcr
 *                 等效于清空 irr。int_base 及 master/parent_irq 等探测期
 *                 配置的字段保持不变。
 *
 * @param[in,out]  s 待复位的 PIC 状态指针
 */
static void pic_init_reset(struct i8259_state *s)
{
    s->elcr     = 0;
    s->last_irr = 0;
    s->irr &= s->elcr;
    s->imr                       = 0;
    s->isr                       = 0;
    s->priority_add              = 0;
    s->read_reg_select           = 0;
    s->poll                      = 0;
    s->special_mask              = 0;
    s->init_state                = 0;
    s->auto_eoi                  = 0;
    s->rotate_on_auto_eoi        = 0;
    s->special_fully_nested_mode = 0;
    s->init4                     = 0;
    s->single_mode               = 0;
}

/**
 * @brief          模拟器 reset 回调：复位 PIC 状态并重新评估中断输出
 *
 * @param[in,out]  edev 被复位的模拟器设备，edev->private 为 PIC 状态指针
 *
 * @return         固定返回 VMM_OK
 */
static int i8259_emulator_reset(vmm_emulate_device_t *edev)
{
    i8259_state_t *s = edev->private;

    pic_init_reset(s);
    pic_update_irq(s);

    return VMM_OK;
}

/**
 * @brief          处理对 PIC 命令/数据端口的写操作
 *
 * @details        addr==0（命令端口）：val bit4 置位视为 ICW1，先复位再
 *                 记录 init4（bit0）与 single_mode（bit1），bit3 表示电平
 *                 触发模式，不支持，报错并挂起 guest；否则 bit3 置位视为
 *                 OCW3，按 bit2/bit1/bit6 处理 poll、read_reg_select 与
 *                 special_mask；两者都不满足视为 OCW2，按 val>>5 分派
 *                 自动 EOI 轮换开关（0/4）、普通/轮换 EOI（1/5）、专用
 *                 EOI（3）、优先级轮换（6）与专用 EOI+轮换（7）。
 *                 addr!=0（数据端口）：init_state==0 时写 IMR；==1 时为
 *                 ICW2，取 val&0xF8 为中断向量基址并推进初始化状态机；
 *                 ==2 时为 ICW3；==3 时为 ICW4，解析 special_fully_nested
 *                 _mode（bit4）与 auto_eoi（bit1）后结束初始化。
 *
 * @param[in,out]  s        PIC 状态指针
 * @param[in]      addr     端口相对地址：0 为命令端口，非 0 为数据端口
 * @param[in]      src_mask 写入位掩码（调用方按 8/16/32 位宽传入不同掩码，
 *                          当前实现未使用该参数，写入值未按掩码屏蔽）
 * @param[in]      val      写入值
 *
 * @return         固定返回 VMM_OK
 */
static int pic_ioport_write(i8259_state_t *s, uint32_t addr, uint32_t src_mask, uint32_t val)
{
    int priority, cmd, irq;

    I8259_LOG(DEBUG, "write: addr=0x%02x val=0x%02x\n", addr, val);

    if (addr == 0) {
        if (val & 0x10) {
            pic_init_reset(s);
            s->init_state  = 1;
            s->init4       = val & 1;
            s->single_mode = val & 2;

            if (val & 0x08) {
                I8259_LOG(ERR, "level sensitive irq not supported");
                arch_guest_halt(s->guest);
            }
        } else if (val & 0x08) {
            if (val & 0x04) {
                s->poll = 1;
            }

            if (val & 0x02) {
                s->read_reg_select = val & 1;
            }

            if (val & 0x40) {
                s->special_mask = (val >> 5) & 1;
            }
        } else {
            cmd = val >> 5;

            switch (cmd) {
                case 0:
                case 4:
                    s->rotate_on_auto_eoi = cmd >> 2;
                    break;

                case 1: /* end of interrupt */
                case 5:
                    priority = get_priority(s, s->isr);

                    if (priority != 8) {
                        irq = (priority + s->priority_add) & 7;
                        s->isr &= ~(1 << irq);

                        if (cmd == 5) {
                            s->priority_add = (irq + 1) & 7;
                        }

                        pic_update_irq(s);
                    }

                    break;

                case 3:
                    irq = val & 7;
                    s->isr &= ~(1 << irq);
                    pic_update_irq(s);
                    break;

                case 6:
                    s->priority_add = (val + 1) & 7;
                    pic_update_irq(s);
                    break;

                case 7:
                    irq = val & 7;
                    s->isr &= ~(1 << irq);
                    s->priority_add = (irq + 1) & 7;
                    pic_update_irq(s);
                    break;

                default:
                    /* no operation */
                    break;
            }
        }
    } else {
        switch (s->init_state) {
            case 0:
                /* normal mode */
                s->imr = val;
                pic_update_irq(s);
                break;

            case 1:
                s->int_base   = val & 0xf8;
                s->init_state = s->single_mode ? (s->init4 ? 3 : 0) : 2;
                break;

            case 2:
                if (s->init4) {
                    s->init_state = 3;
                } else {
                    s->init_state = 0;
                }

                break;

            case 3:
                s->special_fully_nested_mode = (val >> 4) & 1;
                s->auto_eoi                  = (val >> 1) & 1;
                s->init_state                = 0;
                break;
            default:
                break;
        }
    }

    return VMM_OK;
}

/**
 * @brief          处理对 PIC 端口的读操作
 *
 * @details        poll 模式（OCW3 置位）：调用 pic_get_irq 取当前应服务
 *                 IRQ，有则同时 pic_intack 应答并在返回值中置 bit7（0x80）
 *                 表示有效，无则返回 0，读后清除 poll；非 poll 模式：
 *                 addr==0 时按 read_reg_select 返回 ISR（=1）或 IRR（=0），
 *                 addr!=0 时返回 IMR。
 *
 * @param[in,out]  s    PIC 状态指针（poll 路径会更新 ISR/IRR 并清除 poll）
 * @param[in]      addr 端口相对地址：0 读 IRR/ISR，非 0 读 IMR
 * @param[out]     dst  读出的寄存器值（低 8 位有效）
 *
 * @return         固定返回 VMM_OK（函数以 uint64_t 承载错误码）
 *
 * @note           poll 分支以 uint32_t 保存 pic_get_irq 的结果并判断
 *                 ret >= 0，无请求时的 -1 变为 0xFFFFFFFF 仍满足条件，
 *                 将以非法 IRQ 调用 pic_intack，见代码问题报告。
 */
static uint64_t pic_ioport_read(i8259_state_t *s, physical_addr_t addr, uint32_t *dst)
{
    uint32_t ret;

    if (s->poll) {
        ret = pic_get_irq(s);

        if (ret >= 0) {
            pic_intack(s, ret);
            ret |= 0x80;
        } else {
            ret = 0;
        }

        s->poll = 0;
    } else {
        if (addr == 0) {
            if (s->read_reg_select) {
                ret = s->isr;
            } else {
                ret = s->irr;
            }
        } else {
            ret = s->imr;
        }
    }

    I8259_LOG(DEBUG, "read: addr=0x%" PRIPADDR " ret=0x%x\n", addr, ret);

    *dst = ret;

    return VMM_OK;
}

/**
 * @brief          模拟器 read8 回调：按 8 位宽度读取 PIC 端口
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[out]     dst    读取结果（寄存器值的低 8 位）
 *
 * @return         pic_ioport_read 的返回码（通常为 VMM_OK）
 */
static int i8259_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pic_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          模拟器 read16 回调：按 16 位宽度读取 PIC 端口
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[out]     dst    读取结果（寄存器值的低 16 位）
 *
 * @return         pic_ioport_read 的返回码（通常为 VMM_OK）
 */
static int i8259_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pic_ioport_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          模拟器 read32 回调：按 32 位宽度读取 PIC 端口
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[out]     dst    读取结果（寄存器值直接写入，不做位宽截断）
 *
 * @return         pic_ioport_read 的返回码（通常为 VMM_OK）
 */
static int i8259_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pic_ioport_read(edev->private, offset, dst);
}

/**
 * @brief          模拟器 write8 回调：按 8 位宽度写入 PIC 端口
 *
 * @details        转呼 pic_ioport_write 并附带掩码 0xFFFFFF00（意在标记
 *                 本次写入未覆盖的高位，下游当前未使用该掩码）。
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[in]      src    写入的字节值
 *
 * @return         pic_ioport_write 的返回值（固定 VMM_OK）
 */
static int i8259_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pic_ioport_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          模拟器 write16 回调：按 16 位宽度写入 PIC 端口
 *
 * @details        转呼 pic_ioport_write 并附带掩码 0xFFFF0000（意在标记
 *                 本次写入未覆盖的高 16 位，下游当前未使用该掩码）。
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[in]      src    写入的 16 位值
 *
 * @return         pic_ioport_write 的返回值（固定 VMM_OK）
 */
static int i8259_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pic_ioport_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          模拟器 write32 回调：按 32 位宽度写入 PIC 端口
 *
 * @details        转呼 pic_ioport_write 并附带掩码 0x00000000（32 位写入
 *                 覆盖全部位，下游当前未使用该掩码）。
 *
 * @param[in]      edev   模拟器设备，edev->private 为 PIC 状态指针
 * @param[in]      offset 端口相对地址
 * @param[in]      src    写入的 32 位值
 *
 * @return         pic_ioport_write 的返回值（固定 VMM_OK）
 */
static int i8259_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pic_ioport_write(edev->private, offset, 0x00000000, src);
}

/* 以下为 ELCR（中断类型/电平控制寄存器）端口的读写实现，当前以 #if 0 禁用 */
#if 0
/**
 * @brief          向 ELCR（边沿/电平控制寄存器）端口写入触发模式位
 *
 * @details        将写入值 val 与 s->elcr_mask 相与（仅保留掩码允许的位）后
 *                 存入 s->elcr；addr 与 size 两个形参在当前实现中未被使用；
 *                 当前位于 #if 0 中未参与编译。
 *
 * @param[in,out]  s    PIC 状态指针
 * @param[in]      addr ELCR 端口相对地址（当前实现未使用）
 * @param[in]      val  待写入的 ELCR 原始值（按 elcr_mask 过滤后生效）
 * @param[in]      size 访问宽度（当前实现未使用）
 */
static void elcr_ioport_write(i8259_state_t *s, physical_addr_t addr,
                              uint64_t val, uint32_t size)
{
    s->elcr = val & s->elcr_mask;
}

/**
 * @brief          读取 ELCR（边沿/电平控制寄存器）端口的触发模式位
 *
 * @details        直接返回 s->elcr；addr 与 size 两个形参在当前实现中未被使用；
 *                 当前位于 #if 0 中未参与编译。
 *
 * @param[in]      s    PIC 状态指针
 * @param[in]      addr ELCR 端口相对地址（当前实现未使用）
 * @param[in]      size 访问宽度（当前实现未使用）
 *
 * @return         当前 ELCR 掩码值（每位为 1 表示对应 IRQ 为电平触发）
 */
static uint64_t elcr_ioport_read(i8259_state_t *s, physical_addr_t addr,
                                 uint32_t size)
{
    return s->elcr;
}
#endif

/**
 * @brief          设备模拟框架的 IRQ 回调：把 IRQ 电平注入 PIC
 *
 * @details        在 s->lock 自旋锁保护下调用 pic_set_irq 更新该 IRQ 的
 *                 电平并触发中断评估。
 *
 * @param[in]      irq    设备模拟框架转来的 IRQ 索引（直接作为位号作用于
 *                        本 PIC 的 irr/last_irr，取值应为 0..7）
 * @param[in]      cpu    中断来源 vcpu 编号（当前实现未使用）
 * @param[in]      level  中断电平：0 释放，非 0 断言
 * @param[in,out]  opaque 注册 irqchip 时传入的 cookie，即 PIC 状态指针
 */
static void i8259_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    irq_flags_t    flags;
    i8259_state_t *s = opaque;

    vmm_spin_lock_irq_save(&s->lock, flags);

    pic_set_irq(s, irq, level);

    vmm_spin_unlock_irq_restore(&s->lock, flags);
}

/** @brief 注册到设备模拟框架的 IRQ 芯片描述，回调将 IRQ 交由 i8259_irq_handle 处理 */
static struct vmm_device_emulation_irqchip i8259_irqchip = {
    .name   = "I8259",
    .handle = i8259_irq_handle,
};

/**
 * @brief          模拟器 remove 回调：注销 IRQ 芯片注册并释放 PIC 状态
 *
 * @details        遍历 [base_irq, base_irq+num_irq) 逐个注销 i8259_irqchip
 *                 注册，随后释放 edev->private 并置空。注意实现未将 s 从
 *                 guest 的 PIC 链表摘除，也未清理记录的 master PIC 指针。
 *
 * @param[in,out]  edev 被移除的模拟器设备
 *
 * @return         edev->private 为空返回 VMM_ERR_FAIL；正常释放返回 VMM_OK
 */
static int i8259_emulator_remove(vmm_emulate_device_t *edev)
{
    uint32_t       i;
    i8259_state_t *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, i, &i8259_irqchip, s);
    }

    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/**
 * @brief          模拟器 probe 回调：创建并登记 i8259 PIC 实例
 *
 * @details        取 guest 的 PIC 链表（不存在则新建）；分配 PIC 状态；
 *                 设备树含 child_pic 属性时读取 parent_irq（用于从 PIC
 *                 级联），含 master 属性则标记为主 PIC；必须读取 base_irq
 *                 与 num_irq；随后将 s 挂入 PIC 链表、写入 edev->private
 *                 并回写 guest 的 PIC 链表指针（master 时另记录 master
 *                 PIC），最后为 [base_irq, base_irq+num_irq) 区间逐个注册
 *                 i8259_irqchip。
 *
 * @param[in]      guest 目标虚拟机实例
 * @param[in,out]  edev  被探测设备，node 提供 child_pic/parent_irq/master/
 *                       base_irq/num_irq 属性，成功后 private 指向 PIC 状态
 * @param[in]      eid   设备树匹配节点 id（当前实现未使用）
 *
 * @return         成功返回 VMM_OK；PIC 状态或 PIC 链表分配失败返回
 *                 VMM_ERR_NOMEM；设备树读取 parent_irq/base_irq/num_irq
 *                 失败时返回对应的读取错误码
 *
 * @note           失败路径仅释放 s，新分配且尚未回写的 plist 不会被释放；
 *                 parent_irq 仅在存在 child_pic 属性时读取，见代码问题报告。
 */
static int i8259_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                    rc = VMM_OK;
    i8259_state_t         *s;
    struct guest_pic_list *plist = NULL;
    int                    i;
    irq_flags_t            flags;

    plist = arch_get_guest_pic_list(guest);

    if (!plist) {
        plist = vmm_zalloc(sizeof(struct guest_pic_list));

        if (!plist) {
            return VMM_ERR_NOMEM;
        }

        INIT_SPIN_LOCK(&plist->lock);
        INIT_LIST_HEAD(&plist->pic_list);
    }

    s = vmm_zalloc(sizeof(i8259_state_t));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto i8259_emulator_probe_done;
    }

    if (vmm_device_tree_getattr(edev->node, "child_pic")) {
        /* if child get parent irq */
        rc = vmm_device_tree_read_u32(edev->node, "parent_irq", &s->parent_irq);

        if (rc) {
            goto i8259_emulator_probe_freestate_fail;
        }
    }

    if (vmm_device_tree_getattr(edev->node, "master")) {
        s->master = true;
    } else {
        s->master = false;
    }

    if (vmm_device_tree_read_u32(edev->node, "base_irq", &s->base_irq)) {
        I8259_LOG(ERR, "Base IRQ not defined!\n");
        goto i8259_emulator_probe_freestate_fail;
    }

    if (vmm_device_tree_read_u32(edev->node, "num_irq", &s->num_irq)) {
        I8259_LOG(ERR, "Number of IRQ not defined!\n");
        goto i8259_emulator_probe_freestate_fail;
    }

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);
    INIT_LIST_HEAD(&s->head);

    edev->private = s;

    vmm_spin_lock_irq_save(&plist->lock, flags);
    list_add_tail(&s->head, &plist->pic_list);
    vmm_spin_unlock_irq_restore(&plist->lock, flags);

    arch_set_guest_pic_list(guest, (void *)plist);

    if (s->master) {
        arch_set_guest_master_pic(guest, s);
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &i8259_irqchip, s);
    }

    goto i8259_emulator_probe_done;

i8259_emulator_probe_freestate_fail:
    vmm_free(s);

i8259_emulator_probe_done:
    return rc;
}

/** @brief 设备树匹配表：以 type="pic" 且 compatible="i8259a" 命中本模拟器 */
static struct vmm_device_tree_nodeid i8259_emulator_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "i8259a",
     },
    {/* end of list */                  },
};

/** @brief i8259 模拟器对象：声明名称、匹配表、字节序及各读写/复位/移除回调 */
static vmm_emulator_t i8259_emulator = {
    .name        = "i8259a",
    .match_table = i8259_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = i8259_emulator_probe,
    .read8       = i8259_emulator_read8,
    .write8      = i8259_emulator_write8,
    .read16      = i8259_emulator_read16,
    .write16     = i8259_emulator_write16,
    .read32      = i8259_emulator_read32,
    .write32     = i8259_emulator_write32,
    .reset       = i8259_emulator_reset,
    .remove      = i8259_emulator_remove,
};

/**
 * @brief          模块初始化：向设备模拟框架注册 i8259 模拟器
 *
 * @return         透传 vmm_device_emulate_register_emulator 的返回码（VMM_OK 或错误码）
 */
static int __init i8259_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&i8259_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit i8259_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&i8259_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
