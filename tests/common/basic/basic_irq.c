/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file basic_irq.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief basic 测试固件的中断处理层
 * @details 在架构无关的 `irq_hndls[]` 静态表上实现一层薄的中断分发：
 *          由 `basic_irq_setup()` 复位处理程序表并初始化板级 PIC，
 *          由 `basic_irq_exec_handler()` 在陷入入口调用者里完成
 *          ack、分发、eoi 三步。测试镜像自己维护表项，因此不与
 *          hypervisor 的 `vmm_irq_*` 框架共享任何状态。
 */

#include <arch_board.h>
#include <arch_irq.h>
#include <basic_irq.h>

#define MAX_NR_IRQS 1024 /**< 本文件所能登记的处理程序个数上限（表长） */

irq_handler_t irq_hndls[MAX_NR_IRQS];    /**< 中断号到处理程序的静态映射表 */

/**
 * @brief 实际可操作的中断个数
 *
 * @details 取板级 PIC 提供的中断数与 `MAX_NR_IRQS` 的较小值，用于把
 *          注册/复位循环限制在表长之内。
 * @note 该宏在展开处会多次调用 `arch_board_pic_nr_irqs()`（比较一次、
 *       取值一次），放进 `for` 条件时每次迭代都会重新读板级实现；
 *       且它只约束注册路径，分发路径 `basic_irq_exec_handler()` 并不用它
 *       做边界检查。属代码现状，本批仅登记不改。
 */
#define PIC_NR_IRQS ((arch_board_pic_nr_irqs() < MAX_NR_IRQS) ? arch_board_pic_nr_irqs() : MAX_NR_IRQS)

/**
 * @brief 分发一次中断：ack、调用处理程序、eoi
 *
 * @details 先从板级 PIC 取出当前活动中断号；只要不是"无中断"（返回值
 *          转成 `int` 后为 `-1`），就依次调用 `arch_board_pic_ack_irq()`、
 *          `irq_hndls[irq]`（表项非空时）与 `arch_board_pic_eoi_irq()`，
 *          任一环节返回非零都会立刻带该错误码返回，后续步骤不再执行。
 * @param[in] uregs 陷入现场寄存器快照，原样转发给中断处理程序
 * @return 全链路成功时 0；无活动中断时 0；否则为 PIC ack/eoi 或处理程序
 *         返回的非零错误码
 * @note `irq` 来自 `arch_board_pic_active_irq()`（原型返回 `uint32_t`），
 *       这里用 `int` 接收并只判断 `-1 < irq`，因此大于等于 `MAX_NR_IRQS`
 *       或大于 `INT_MAX` 的中断号会绕过表长约束越界访问 `irq_hndls[]`；
 *       另外 ack 失败时不会执行 eoi，中断可能长期处于 pending。
 *       属代码现状，本批仅登记不改。
 */
int basic_irq_exec_handler(struct pt_regs *uregs)
{
    int rc  = 0;
    int irq = arch_board_pic_active_irq();

    if (-1 < irq) {
        rc = arch_board_pic_ack_irq(irq);

        if (rc) {
            return rc;
        }

        if (irq_hndls[irq]) {
            rc = irq_hndls[irq](irq, uregs);

            if (rc) {
                return rc;
            }
        }

        rc = arch_board_pic_eoi_irq(irq);

        if (rc) {
            return rc;
        }
    }

    return rc;
}

/**
 * @brief 完成中断子系统的初始化
 *
 * @details 三步：调用 `arch_irq_setup()` 建立架构级陷入/中断入口；把
 *          `irq_hndls[]` 的前 `PIC_NR_IRQS` 项清为 `NULL`（表项在分发时被
 *          判空，空即视为该中断无需处理）；最后用 `arch_board_pic_init()`
 *          初始化板级 PIC。
 * @note `arch_board_pic_init()` 返回非零时只陷入 `for (;;)` 死循环，既不打印
 *       也不返回，因此失败表现为无声挂死；清表循环每次迭代都会重新展开
 *       `PIC_NR_IRQS`（见该宏的说明），且表中下标 `PIC_NR_IRQS` 及其之后的
 *       项从不被复位。属代码现状，本批仅登记不改。
 */
void basic_irq_setup(void)
{
    int vec;

    /*
     * Arch specific irq setup
     */
    arch_irq_setup();

    /*
     * Reset irq handlers
     */
    for (vec = 0; vec < PIC_NR_IRQS; vec++) {
        irq_hndls[vec] = NULL;
    }

    /*
     * Initialize board PIC
     */
    vec = arch_board_pic_init();

    if (vec) {
        for (;;) {
        }
    }
}

/**
 * @brief 登记（或注销）某个中断的处理程序
 *
 * @details 仅当 `irq` 小于 `PIC_NR_IRQS` 时写表；写入后若表项非空，则调用
 *          `arch_board_pic_unmask()` 使能该中断源，即"注册即解除屏蔽"。
 *          `hndl` 为 `NULL` 时只清掉表项，等价于注销。
 * @param[in] irq  中断号，超出 `PIC_NR_IRQS` 的请求被静默忽略
 * @param[in] hndl 中断处理程序，形参为中断号与陷入现场，返回非零表示处理失败
 *
 * @note 屏蔽从不在本路径上关闭：传 `NULL` 注销时既不检查 `arch_board_pic_mask()`
 *       也不调用它，PIC 里该中断仍保持 unmask，只是分发时空表项直接 eoi；
 *       另外 `arch_board_pic_unmask()` 的返回值非零时只进入 `for (;;)` 死循环。
 *       属代码现状，本批仅登记不改。
 */
void basic_irq_register(uint32_t irq, irq_handler_t hndl)
{
    int rc = 0;

    if (irq < PIC_NR_IRQS) {
        irq_hndls[irq] = hndl;

        if (irq_hndls[irq]) {
            rc = arch_board_pic_unmask(irq);

            if (rc) {
                for (;;) {
                }
            }
        }
    }
}

/**
 * @brief 打开 CPU 级的中断总开关
 *
 * @details 薄封装，直接转发到 `arch_irq_enable()`（由架构实现决定是设置
 *          状态寄存器还是调用对应指令）。
 */
void basic_irq_enable(void)
{
    arch_irq_enable();
}

/**
 * @brief 关闭 CPU 级的中断总开关
 *
 * @details 薄封装，直接转发到 `arch_irq_disable()`；只影响 CPU 侧的接收，
 *          板级 PIC 的屏蔽位保持不变。
 */
void basic_irq_disable(void)
{
    arch_irq_disable();
}

/**
 * @brief 让当前 CPU 等待中断（WFI/睡眠指令）
 *
 * @details 薄封装，直接转发到 `arch_irq_wfi()`；调用方通常先清好某个
 *          唤醒条件（例如 `basic_cmd_wfi_test()` 读取的定时器中断计数），
 *          否则可能永远等不到中断。
 */
void basic_irq_wfi(void)
{
    arch_irq_wfi();
}
