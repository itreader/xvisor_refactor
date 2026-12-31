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
 * @file smp_twd.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief SMP Local Timer Implementation
 */

#include <drv/clk.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_per_cpu.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#define TWD_TIMER_LOAD              0x00
#define TWD_TIMER_COUNTER           0x04
#define TWD_TIMER_CONTROL           0x08
#define TWD_TIMER_INTSTAT           0x0C

#define TWD_WDOG_LOAD               0x20
#define TWD_WDOG_COUNTER            0x24
#define TWD_WDOG_CONTROL            0x28
#define TWD_WDOG_INTSTAT            0x2C
#define TWD_WDOG_RESETSTAT          0x30
#define TWD_WDOG_DISABLE            0x34

#define TWD_TIMER_CONTROL_ENABLE    (1 << 0)
#define TWD_TIMER_CONTROL_ONESHOT   (0 << 1)
#define TWD_TIMER_CONTROL_PERIODIC  (1 << 1)
#define TWD_TIMER_CONTROL_IT_ENABLE (1 << 2)

struct twd_clock_chip {
    char             name[32];
    vmm_clock_chip_t clock_chip;
};

static DEFINE_PER_CPU(struct twd_clock_chip, twd_cc);
static uint32_t twd_freq_hz;

static struct clk    *twd_clock;
static virtual_addr_t twd_base;
static uint32_t       twd_ppi_irq;

/**
 * @brief ARM 私有定时器（TWD）中断处理
 *
 * @details 读取 TWD_TIMER_INTSTAT，非零时写 1 清除中断状态；
 *          随后调用当前 CPU 的 clockchip event_handler。由于 TWD 是每 CPU
 *          的 PPI，处理器使用的是 this_cpu(twd_cc) 而不是 dev。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的时钟芯片指针（未使用）
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t twd_clock_chip_irq_handler(int irq_no, void *dev)
{
    struct twd_clock_chip *tcc = &this_cpu(twd_cc);

    if (vmm_readl((void *)(twd_base + TWD_TIMER_INTSTAT))) {
        vmm_writel(1, (void *)(twd_base + TWD_TIMER_INTSTAT));
    }

    tcc->clock_chip.event_handler(&tcc->clock_chip);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 设置 TWD 定时器工作模式
 *
 * @details 实现要点：
 *          - 周期模式：按假定 HZ=100 把 twd_freq_hz/100 写入重装寄存器，
 *            并置使能、中断使能、周期位；
 *          - 单次模式：只置中断使能并选择单次，定时器实际在 set_next_event 中启动；
 *          - 空闲/关闭及其他模式：控制寄存器写 0 以停止计数并关闭中断。
 *
 * @param[in] mode 目标时钟芯片模式
 * @param[in] cc 时钟芯片描述符（未使用，寄存器基址为全局 twd_base）
 */

static void twd_clock_chip_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{
    uint32_t ctrl;

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            /* timer load already set up */
            ctrl = TWD_TIMER_CONTROL_ENABLE | TWD_TIMER_CONTROL_IT_ENABLE | TWD_TIMER_CONTROL_PERIODIC;
            vmm_writel(
                twd_freq_hz / 100, /* Assuming HZ = 100 */
                (void *)(twd_base + TWD_TIMER_LOAD));
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
            /* period set, and timer enabled in 'next_event' hook */
            ctrl = TWD_TIMER_CONTROL_IT_ENABLE | TWD_TIMER_CONTROL_ONESHOT;
            break;

        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        default:
            ctrl = 0;
            break;
    }

    vmm_writel(ctrl, (void *)(twd_base + TWD_TIMER_CONTROL));
}

/**
 * @brief 设置 TWD 下一次单次事件
 *
 * @details 读出控制寄存器并置使能位，把 next 写入计数器寄存器（递减计数初值），
 *          再回写控制寄存器启动定时器。
 *
 * @param[in] next 距当前时刻的延迟（定时器计数单位）
 * @param[in] cc 时钟芯片描述符（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int twd_clock_chip_set_next_event(uint64_t next, vmm_clock_chip_t *cc)
{
    uint32_t ctrl = vmm_readl((void *)(twd_base + TWD_TIMER_CONTROL));

    ctrl |= TWD_TIMER_CONTROL_ENABLE;

    vmm_writel(next, (void *)(twd_base + TWD_TIMER_COUNTER));
    vmm_writel(ctrl, (void *)(twd_base + TWD_TIMER_CONTROL));

    return VMM_OK;
}

/**
 * @brief 为指定 CPU 注册 TWD 时钟芯片（CPU 热插拔回调）
 *
 * @details 在目标 CPU 启动时：清零该 CPU 的 per-CPU 时钟芯片结构，
 *          生成名称 "twd/<cpu>"，按全局 twd_freq_hz 换算 mult/shift，
 *          设置周期与单次能力、最小延迟 0xF、最大延迟 0xFFFFFFFF，
 *          然后注册 PPI 中断处理与 clockchip；任一步失败则注销已注册的中断。
 *
 * @param[in] cpu_hotplug 热插拔通知描述符（未使用）
 * @param[in] cpu 正在启动的 CPU 编号
 *
 * @return VMM_OK 表示成功，否则为中断或 clockchip 注册失败的错误码
 */

static int twd_clock_chip_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int                    rc;
    struct twd_clock_chip *cc = &this_cpu(twd_cc);

    memset(cc, 0, sizeof(struct twd_clock_chip));

    vmm_sprintf(cc->name, "twd/%d", cpu);

    cc->clock_chip.name     = cc->name;
    cc->clock_chip.hirq     = twd_ppi_irq;
    cc->clock_chip.rating   = 350;
    cc->clock_chip.cpumask  = vmm_cpumask_of(cpu);
    cc->clock_chip.features = VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT;
    vmm_clocks_calc_mult_shift(&cc->clock_chip.mult, &cc->clock_chip.shift, VMM_NSEC_PER_SEC, twd_freq_hz, 10);
    cc->clock_chip.min_delta_ns   = vmm_clock_chip_delta2ns(0xF, &cc->clock_chip);
    cc->clock_chip.max_delta_ns   = vmm_clock_chip_delta2ns(0xFFFFFFFF, &cc->clock_chip);
    cc->clock_chip.set_mode       = &twd_clock_chip_set_mode;
    cc->clock_chip.set_next_event = &twd_clock_chip_set_next_event;
    cc->clock_chip.private        = cc;

    /* Register interrupt handler */
    if ((rc = vmm_host_irq_register(twd_ppi_irq, "twd", &twd_clock_chip_irq_handler, cc))) {
        goto fail;
    }

    rc = vmm_clock_chip_register(&cc->clock_chip);

    if (rc) {
        goto fail_unreg_irq;
    }

    return VMM_OK;

fail_unreg_irq:
    vmm_host_irq_unregister(twd_ppi_irq, cc);
fail:
    return rc;
}

static vmm_cpu_hotplug_notify_t twd_clock_chip_cpu_hotplug = {
    .name    = "SMP_TWD",
    .state   = VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,
    .startup = twd_clock_chip_startup,
};

/**
 * @brief 用参考计数器标定 TWD 的工作频率
 *
 * @details 实现要点：
 *          - 使能 TWD 计数（单次、不产生中断），记录参考计数器初值；
 *          - 把 TWD 计数器置为 0xFFFFFFFF 后空转约一百万次循环；
 *          - 读取剩余计数换算已计数值，并取参考计数器差值；
 *          - 关闭 TWD，按 count * ref_counter_freq / ref_count 求出频率写入 twd_freq_hz。
 *
 * @param[in] base TWD 寄存器基址
 * @param[in] ref_counter_addr 参考计数器寄存器地址
 * @param[in] ref_counter_freq 参考计数器频率（Hz）
 *
 * @note 属代码现状，本批仅登记不改：若参考计数器在测量期间未变化
 *       （ref_count 为 0）会触发除零。
 */

static void __init twd_caliberate_freq(virtual_addr_t base, virtual_addr_t ref_counter_addr, uint32_t ref_counter_freq)
{
    uint32_t i, count, ref_count;
    uint64_t tmp;

    /* enable, no interrupt or reload */
    vmm_writel(0x1, (void *)(base + TWD_TIMER_CONTROL));

    /* read reference counter */
    ref_count = vmm_readl((void *)ref_counter_addr);

    /* maximum value */
    vmm_writel(0xFFFFFFFFU, (void *)(base + TWD_TIMER_COUNTER));

    /* wait some arbitary amount of time */
    for (i = 0; i < 1000000; i++) {
    }

    /* read counter */
    count     = vmm_readl((void *)(base + TWD_TIMER_COUNTER));
    count     = 0xFFFFFFFFU - count;

    /* take reference counter difference */
    ref_count = vmm_readl((void *)ref_counter_addr) - ref_count;

    /* disable */
    vmm_writel(0x0, (void *)(base + TWD_TIMER_CONTROL));

    /* determine frequency */
    tmp         = (uint64_t)count * (uint64_t)ref_counter_freq;
    twd_freq_hz = udiv64(tmp, ref_count);
}

/**
 * @brief 初始化 ARM 私有定时器（TWD）clockchip 驱动
 *
 * @details 实现要点：
 *          - 全局 twd_base、twd_ppi_irq、twd_freq_hz 只在首次为空时填充，
 *            三种兼容字符串共用同一份硬件状态；
 *          - 频率优先取自 TWD 时钟（设备树 clocks 第 0 项，失败则 clock_get_sys("smp_twd")）；
 *            没有时钟时映射第 1 个寄存器区域并读取 ref-counter-freq 进行标定；
 *          - 最后注册 CPU 热插拔通知（立即为已上线 CPU 回调），由
 *            twd_clock_chip_startup 完成每 CPU 的时钟芯片注册；
 *          - 失败时释放寄存器映射。
 *
 * @param[in] node 设备树节点（arm,cortex-a9/a5-twd-timer 或 arm11mp-twd-timer）
 *
 * @return VMM_OK 表示成功，否则为映射、中断解析、时钟或热插拔注册的错误码
 *
 * @note 属代码现状，本批仅登记不改：失败路径调用 regunmap_release 后未把
 *       twd_base 清零，若随后以其他兼容字符串再次初始化会复用已释放的映射。
 */

static int __init twd_clock_chip_init(vmm_device_tree_node_t *node)
{
    int            rc = VMM_OK;
    uint32_t       ref_cnt_freq;
    virtual_addr_t ref_cnt_addr;

    if (!twd_base) {
        rc = vmm_device_tree_request_regmap(node, &twd_base, 0, "ARM Local Timer");

        if (rc) {
            goto fail;
        }
    }

    if (!twd_ppi_irq) {
        twd_ppi_irq = vmm_device_tree_irq_parse_map(node, 0);

        if (!twd_ppi_irq) {
            rc = VMM_ERR_NODEV;
            goto fail_regunmap;
        }
    }

    if (!twd_freq_hz) {
        /* First try to find TWD clock */
        if (!twd_clock) {
            twd_clock = of_clock_get(node, 0);
        }

        if (VMM_IS_ERR_OR_NULL(twd_clock)) {
            twd_clock = clock_get_sys("smp_twd", NULL);
        }

        if (!VMM_IS_ERR_OR_NULL(twd_clock)) {
            /* Use TWD clock to find frequency */
            rc = clock_prepare_enable(twd_clock);

            if (rc) {
                clock_put(twd_clock);
                goto fail_regunmap;
            }

            twd_freq_hz = clock_get_rate(twd_clock);
        } else {
            /* No TWD clock found hence caliberate */
            rc = vmm_device_tree_regmap(node, &ref_cnt_addr, 1);

            if (rc) {
                goto fail_regunmap;
            }

            if (vmm_device_tree_read_u32(node, "ref-counter-freq", &ref_cnt_freq)) {
                vmm_device_tree_regunmap(node, ref_cnt_addr, 1);
                goto fail_regunmap;
            }

            twd_caliberate_freq(twd_base, ref_cnt_addr, ref_cnt_freq);
            vmm_device_tree_regunmap(node, ref_cnt_addr, 1);
        }
    }

    rc = vmm_cpu_hotplug_register(&twd_clock_chip_cpu_hotplug, TRUE);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
        goto fail_regunmap;
    }

    return VMM_OK;

fail_regunmap:
    vmm_device_tree_regunmap_release(node, twd_base, 0);
fail:
    return rc;
}

VMM_CLOCKCHIP_INIT_DECLARE(ca9twd, "arm,cortex-a9-twd-timer", twd_clock_chip_init);
VMM_CLOCKCHIP_INIT_DECLARE(ca5twd, "arm,cortex-a5-twd-timer", twd_clock_chip_init);
VMM_CLOCKCHIP_INIT_DECLARE(arm11mptwd, "arm,arm11mp-twd-timer", twd_clock_chip_init);
