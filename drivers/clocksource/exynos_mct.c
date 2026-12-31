/**
 * Copyright (c) 2012 Jean-Christophe Dubois.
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
 * @file exynos_mct.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Exynos MCT timer code
 *
 * Adapted from linux/arch/arm/mach-exynos4/mct.c
 *
 * Copyright (c) 2011 Samsung Electronics Co., Ltd.
 *      http://www.samsung.com
 *
 * EXYNOS4 MCT(Multi-Core Timer) support
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <vmm_wall_clock.h>

#include <exynos/irqs.h>
#include <exynos/plat/cpu.h>
#include <exynos/regs-mct.h>

#define HZ (1000 / CONFIG_TSLICE_MS)

static void *exynos4_sys_timer;

static int exynos4_local_timer_init(vmm_device_tree_node_t *node);

/**
 * @brief 读取 Exynos MCT 寄存器
 *
 * @details 以全局映射基址 exynos4_sys_timer 加偏移读取 32 位寄存器。
 *
 * @param[in] offset 相对 MCT 基址的寄存器偏移
 *
 * @return 寄存器值
 */

static inline uint32_t exynos4_mct_read(uint32_t offset)
{
    return vmm_readl(exynos4_sys_timer + offset);
}

/**
 * @brief 写 Exynos MCT 寄存器并等待写入生效
 *
 * @details 实现要点：
 *          - 先写入目标寄存器；
 *          - 局部定时器寄存器与全局寄存器分别对应不同的写入状态寄存器：
 *            按偏移判断属于哪个寄存器，得到状态寄存器地址与对应状态位；
 *          - 轮询状态位，置位后写 1 清除并返回；
 *          - 轮询上限为 1000 次、每次间隔 1 微秒（约 1ms），超时则 panic。
 *
 * @param[in] value 待写入的值
 * @param[in] offset 相对 MCT 基址的寄存器偏移
 *
 * @note 不关心的寄存器偏移会立即返回，不等待状态。
 */

static void exynos4_mct_write(uint32_t value, uint32_t offset)
{
    uint32_t stat_addr;
    uint32_t mask;
    uint32_t i;

    vmm_writel(value, exynos4_sys_timer + offset);

    if (likely(offset >= EXYNOS4_MCT_L_BASE(0))) {
        uint32_t base = offset & EXYNOS4_MCT_L_MASK;

        switch (offset & ~EXYNOS4_MCT_L_MASK) {
            case (uint32_t)MCT_L_TCON_OFFSET:
                stat_addr = base + MCT_L_WSTAT_OFFSET;
                mask      = 1 << 3; /* L_TCON write status */
                break;

            case (uint32_t)MCT_L_ICNTB_OFFSET:
                stat_addr = base + MCT_L_WSTAT_OFFSET;
                mask      = 1 << 1; /* L_ICNTB write status */
                break;

            case (uint32_t)MCT_L_TCNTB_OFFSET:
                stat_addr = base + MCT_L_WSTAT_OFFSET;
                mask      = 1 << 0; /* L_TCNTB write status */
                break;

            default:
                return;
        }
    } else {
        switch (offset) {
            case (uint32_t)EXYNOS4_MCT_G_TCON:
                stat_addr = EXYNOS4_MCT_G_WSTAT;
                mask      = 1 << 16; /* G_TCON write status */
                break;

            case (uint32_t)EXYNOS4_MCT_G_COMP0_L:
                stat_addr = EXYNOS4_MCT_G_WSTAT;
                mask      = 1 << 0; /* G_COMP0_L write status */
                break;

            case (uint32_t)EXYNOS4_MCT_G_COMP0_U:
                stat_addr = EXYNOS4_MCT_G_WSTAT;
                mask      = 1 << 1; /* G_COMP0_U write status */
                break;

            case (uint32_t)EXYNOS4_MCT_G_COMP0_ADD_INCR:
                stat_addr = EXYNOS4_MCT_G_WSTAT;
                mask      = 1 << 2; /* G_COMP0_ADD_INCR w status */
                break;

            case (uint32_t)EXYNOS4_MCT_G_CNT_L:
                stat_addr = EXYNOS4_MCT_G_CNT_WSTAT;
                mask      = 1 << 0; /* G_CNT_L write status */
                break;

            case (uint32_t)EXYNOS4_MCT_G_CNT_U:
                stat_addr = EXYNOS4_MCT_G_CNT_WSTAT;
                mask      = 1 << 1; /* G_CNT_U write status */
                break;

            default:
                return;
        }
    }

    /* Wait maximum 1 ms until written values are applied */
    for (i = 0; i < 1000; i++) {
        /* So we do this loop up to 1000 times */
        if (exynos4_mct_read(stat_addr) & mask) {
            vmm_writel(mask, exynos4_sys_timer + stat_addr);
            return;
        }

        /* We sleep 1 µs each time */
        vmm_udelay(1);
    }

    vmm_panic("MCT hangs after writing %d (offset:0x%03x)\n", value, offset);
}

/**
 * @brief 读取 MCT 自由运行计数器（FRC）
 *
 * @details 采用“读高-读低-再读高，直到两次高 32 位一致”的方式，
 *          避免读取过程中低 32 位进位造成撕裂，最后拼成 64 位计数。
 *
 * @param[in] cs 时钟源描述符（未使用）
 *
 * @return 64 位 FRC 计数值
 */

static uint64_t exynos4_frc_read(vmm_clocksource_t *cs)
{
    uint32_t lo, hi;

    uint32_t hi2 = exynos4_mct_read(EXYNOS4_MCT_G_CNT_U);

    do {
        hi  = hi2;
        lo  = exynos4_mct_read(EXYNOS4_MCT_G_CNT_L);
        hi2 = exynos4_mct_read(EXYNOS4_MCT_G_CNT_U);
    } while (hi != hi2);

    return ((uint64_t)hi << 32) | lo;
}

static vmm_clocksource_t mct_frc;

/**
 * @brief 初始化 Exynos MCT 时钟源
 *
 * @details 实现要点：
 *          - 读取时钟频率；若全局基址尚未建立则映射第 0 个寄存器区域；
 *          - 填充 64 位、rating 300 的时钟源，按 5 秒最大跨度换算 mult/shift；
 *          - 清零 64 位 FRC 并置 G_TCON 的 START 位启动计数；
 *          - 注册时钟源并返回结果。
 *
 * @param[in] node 设备树节点（compatible 为 "samsung,exynos4210-mct"）
 *
 * @return VMM_OK 表示成功，否则为读取频率、映射或注册失败的错误码
 */

static int __init exynos4_clocksource_init(vmm_device_tree_node_t *node)
{
    int      rc;
    uint32_t clock;

    /* Read clock frequency from node */
    rc = vmm_device_tree_clock_frequency(node, &clock);

    if (rc) {
        goto fail;
    }

    if (!exynos4_sys_timer) {
        /* Map timer registers */
        rc = vmm_device_tree_regmap(node, (virtual_addr_t *)&exynos4_sys_timer, 0);

        if (rc) {
            goto regmap_fail;
        }
    }

    /* Fill the clocksource structure */
    mct_frc.name   = node->name;
    mct_frc.rating = 300;
    mct_frc.read   = exynos4_frc_read;
    mct_frc.mask   = VMM_CLOCKSOURCE_MASK(64);
    mct_frc.freq   = clock;
    vmm_clocks_calc_mult_shift(&mct_frc.mult, &mct_frc.shift, clock, NSEC_PER_SEC, 5);
    mct_frc.private = NULL;

    /* Start the clocksource timer */
    exynos4_mct_write(0, EXYNOS4_MCT_G_CNT_L);
    exynos4_mct_write(0, EXYNOS4_MCT_G_CNT_U);
    exynos4_mct_write(exynos4_mct_read(EXYNOS4_MCT_G_TCON) | MCT_G_TCON_START, EXYNOS4_MCT_G_TCON);

    /* register the clocksource to Xvisor */
    return vmm_clocksource_register(&mct_frc);

regmap_fail:
fail:
    return rc;
}

VMM_CLOCKSOURCE_INIT_DECLARE(exynos4clock_src, "samsung,exynos4210-mct", exynos4_clocksource_init);

/**
 * @brief 停止 MCT 全局比较器 0
 *
 * @details 清除 G_TCON 中 COMP0 的使能与自增位，并把 G_INT_ENB 写 0
 *          关闭全局比较中断。
 */

static void exynos4_mct_comp0_stop(void)
{
    uint32_t tcon;

    tcon = exynos4_mct_read(EXYNOS4_MCT_G_TCON);
    tcon &= ~(MCT_G_TCON_COMP0_ENABLE | MCT_G_TCON_COMP0_AUTO_INC);

    exynos4_mct_write(tcon, EXYNOS4_MCT_G_TCON);
    exynos4_mct_write(0, EXYNOS4_MCT_G_INT_ENB);
}

/**
 * @brief 启动 MCT 全局比较器 0
 *
 * @details 周期模式下置自增位并把 cycles 写入 COMP0_ADD_INCR，
 *          使比较值每次命中后自动增加该间隔；随后以当前 FRC 加 cycles
 *          作为比较值写入 COMP0 的高低 32 位，打开中断使能，
 *          最后置 COMP0_ENABLE 启动比较器。
 *
 * @param[in] mode 目标模式，仅周期模式需要设置自增
 * @param[in] cycles 延迟或周期（FRC 计数单位）
 */

static void exynos4_mct_comp0_start(vmm_clock_chip_mode_e mode, uint32_t cycles)
{
    uint32_t tcon;
    uint64_t comp_cycle;

    tcon = exynos4_mct_read(EXYNOS4_MCT_G_TCON);

    if (mode == VMM_CLOCKCHIP_MODE_PERIODIC) {
        tcon |= MCT_G_TCON_COMP0_AUTO_INC;
        exynos4_mct_write(cycles, EXYNOS4_MCT_G_COMP0_ADD_INCR);
    }

    comp_cycle = exynos4_frc_read(&mct_frc) + cycles;

    exynos4_mct_write((uint32_t)comp_cycle, EXYNOS4_MCT_G_COMP0_L);
    exynos4_mct_write((uint32_t)(comp_cycle >> 32), EXYNOS4_MCT_G_COMP0_U);

    exynos4_mct_write(0x1, EXYNOS4_MCT_G_INT_ENB);

    tcon |= MCT_G_TCON_COMP0_ENABLE;
    exynos4_mct_write(tcon, EXYNOS4_MCT_G_TCON);
}

/**
 * @brief 设置全局比较器下一次事件
 *
 * @details 以时钟芯片当前模式（evt->mode）调用 exynos4_mct_comp0_start()，
 *          周期模式下会在重启比较器时重新设置自增间隔。
 *
 * @param[in] cycles 距当前 FRC 的延迟（计数单位）
 * @param[in] evt 时钟芯片描述符
 *
 * @return 始终返回 VMM_OK
 */

static int exynos4_comp_set_next_event(uint64_t cycles, vmm_clock_chip_t *evt)
{
    exynos4_mct_comp0_start(evt->mode, cycles);

    return VMM_OK;
}

/**
 * @brief 设置全局比较器工作模式
 *
 * @details 先停止比较器；周期模式下按 1/HZ 秒换算出一个 tick 的计数值，
 *          并以该值启动比较器；单次、空闲、关闭与恢复模式只保持停止状态，
 *          由 set_next_event 负责后续启动。
 *
 * @param[in] mode 目标时钟芯片模式
 * @param[in] evt 时钟芯片描述符，用于取 mult/shift
 */

static void exynos4_comp_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *evt)
{
    uint32_t cycles;

    exynos4_mct_comp0_stop();

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            /* We need to start the timer for one tick */
            cycles = (((uint64_t)NSEC_PER_SEC / HZ * evt->mult) >> evt->shift);
            exynos4_mct_comp0_start(mode, cycles);
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        case VMM_CLOCKCHIP_MODE_RESUME:
            break;
        default:
            break;
    }
}

/**
 * @brief MCT 全局比较器中断处理
 *
 * @details 向 G_INT_CSTAT 写 1 清除比较中断，然后调用 clockchip 的
 *          event_handler 上报事件。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的时钟芯片指针
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t exynos4_mct_comp_isr(int irq_no, void *dev)
{
    vmm_clock_chip_t *evt = dev;

    exynos4_mct_write(0x1, EXYNOS4_MCT_G_INT_CSTAT);

    evt->event_handler(evt);

    return VMM_IRQ_HANDLED;
}

static vmm_clock_chip_t mct_comp_device;

/**
 * @brief 初始化 Exynos MCT 全局比较器时钟芯片
 *
 * @details 实现要点：
 *          - 读取时钟频率与第 0 个中断；必要时映射 MCT 寄存器；
 *          - 填充 clockchip：rating 300、全 CPU 掩码、周期与单次能力，
 *            mult/shift 按 5 秒最大跨度换算，最小/最大延迟按 0xF 与
 *            0xFFFFFFFF 换算；
 *          - 注册中断处理与 clockchip；
 *          - 若启用本地定时器配置，继续调用 exynos4_local_timer_init()。
 *
 * @param[in] node 设备树节点（compatible 为 "samsung,exynos4210-mct"）
 *
 * @return VMM_OK 表示成功，否则为频率、中断、映射或注册错误码
 *
 * @note 属代码现状，本批仅登记不改：clockchip 注册失败时直接返回，
 *       已注册的中断处理没有注销。
 */

static int __init exynos4_clock_chip_init(vmm_device_tree_node_t *node)
{
    int      rc;
    uint32_t irq;
    uint32_t clock;

    rc = vmm_device_tree_clock_frequency(node, &clock);

    if (rc) {
        return rc;
    }

    /* Get MCT irq */
    irq = vmm_device_tree_irq_parse_map(node, 0);

    if (!irq) {
        return VMM_ERR_NODEV;
    }

    if (!exynos4_sys_timer) {
        rc = vmm_device_tree_regmap(node, (virtual_addr_t *)&exynos4_sys_timer, 0);

        if (rc) {
            return rc;
        }
    }

    mct_comp_device.name     = node->name;
    mct_comp_device.hirq     = irq;
    mct_comp_device.rating   = 300;
    mct_comp_device.cpumask  = cpu_all_mask;
    mct_comp_device.features = VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT;
    mct_comp_device.freq     = clock;
    vmm_clocks_calc_mult_shift(&mct_comp_device.mult, &mct_comp_device.shift, NSEC_PER_SEC, clock, 5);
    mct_comp_device.min_delta_ns   = vmm_clock_chip_delta2ns(0xF, &mct_comp_device);
    mct_comp_device.max_delta_ns   = vmm_clock_chip_delta2ns(0xFFFFFFFF, &mct_comp_device);
    mct_comp_device.set_mode       = exynos4_comp_set_mode;
    mct_comp_device.set_next_event = exynos4_comp_set_next_event;
    mct_comp_device.private        = NULL;

    /* Register interrupt handler */
    if ((rc = vmm_host_irq_register(irq, node->name, exynos4_mct_comp_isr, &mct_comp_device))) {
        return rc;
    }

    if ((rc = vmm_clock_chip_register(&mct_comp_device))) {
        return rc;
    }

#ifdef CONFIG_SAMSUNG_MCT_LOCAL_TIMERS
    return exynos4_local_timer_init(node);
#else
    return VMM_OK;
#endif
}

VMM_CLOCKCHIP_INIT_DECLARE(exynos4clock_chip, "samsung,exynos4210-mct", exynos4_clock_chip_init);

#ifdef CONFIG_SAMSUNG_MCT_LOCAL_TIMERS

#include <vmm_per_cpu.h>

enum {
    MCT_INT_SPI = 0,
    MCT_INT_PPI,
    MCT_INT_UNKNOWN
};

#define MCT_L_BASE_CNT  1
#define MCT_L_MAX_COUNT 0x7FFFFFFF
#define MCT_L_MIN_COUNT 0xF

struct mct_clock_event_clock_chip {
    char             name[32];
    uint32_t         timer_base;
    vmm_clock_chip_t clock_chip;
};

static DEFINE_PER_CPU(struct mct_clock_event_clock_chip, per_cpu_mct_tick);

/**
 * @brief 停止本 CPU 的 MCT 局部定时器
 *
 * @details 读取该定时器的 L_TCON，若中断使能启动位或定时器启动位已置，
 *          则清除这些位并写回。
 *
 * @param[in] mevt 本 CPU 的局部定时器描述符
 */
static void exynos4_mct_tick_stop(struct mct_clock_event_clock_chip *mevt)
{
    uint32_t tmp;
    uint32_t mask = MCT_L_TCON_INT_START | MCT_L_TCON_TIMER_START;

    tmp           = exynos4_mct_read(mevt->timer_base + MCT_L_TCON_OFFSET);

    if (tmp & mask) {
        tmp &= ~mask;
        exynos4_mct_write(tmp, mevt->timer_base + MCT_L_TCON_OFFSET);
    }
}

/**
 * @brief 启动本 CPU 的 MCT 局部定时器
 *
 * @details 先停止定时器，把“手动更新 + cycles”写入 L_ICNTB，
 *          打开该定时器中断使能，最后置位 L_TCON 的中断启动、定时器启动
 *          与间隔模式位。
 *
 * @param[in] cycles 计时间隔（局部定时器计数单位）
 * @param[in] mevt 本 CPU 的局部定时器描述符
 */

static void exynos4_mct_tick_start(uint32_t cycles, struct mct_clock_event_clock_chip *mevt)
{
    uint32_t tmp;

    exynos4_mct_tick_stop(mevt);

    tmp = MCT_L_ICNTB_MANUAL_UPDATE | cycles;

    /* update interrupt count buffer */
    exynos4_mct_write(tmp, mevt->timer_base + MCT_L_ICNTB_OFFSET);

    /* enable MCT tick interrupt */
    exynos4_mct_write(0x1, mevt->timer_base + MCT_L_INT_ENB_OFFSET);

    tmp = exynos4_mct_read(mevt->timer_base + MCT_L_TCON_OFFSET);
    tmp |= MCT_L_TCON_INT_START | MCT_L_TCON_TIMER_START | MCT_L_TCON_INTERVAL_MODE;
    exynos4_mct_write(tmp, mevt->timer_base + MCT_L_TCON_OFFSET);
}

/**
 * @brief 设置本 CPU 局部定时器的下一次事件
 *
 * @details 直接以当前 CPU 的 per-CPU 描述符调用 exynos4_mct_tick_start()，
 *          不使用传入的 evt。
 *
 * @param[in] cycles 距当前时刻的延迟（计数单位）
 * @param[in] evt 时钟芯片描述符（未使用）
 *
 * @return 始终返回 VMM_OK
 */

static int exynos4_tick_set_next_event(uint64_t cycles, vmm_clock_chip_t *evt)
{
    struct mct_clock_event_clock_chip *mevt = &this_cpu(per_cpu_mct_tick);

    exynos4_mct_tick_start(cycles, mevt);

    return VMM_OK;
}

/**
 * @brief 设置本 CPU 局部定时器工作模式
 *
 * @details 先停止定时器；周期模式下按 1/HZ 秒换算一个 tick 的计数值并启动，
 *          其余模式保持停止状态，等待 set_next_event 启动。
 *
 * @param[in] mode 目标时钟芯片模式
 * @param[in] evt 时钟芯片描述符，用于取 mult/shift
 */

static inline void exynos4_tick_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *evt)
{
    struct mct_clock_event_clock_chip *mevt = &this_cpu(per_cpu_mct_tick);
    uint32_t                           cycles;

    exynos4_mct_tick_stop(mevt);

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            cycles = (((uint64_t)NSEC_PER_SEC / HZ * evt->mult) >> evt->shift);
            exynos4_mct_tick_start(cycles, mevt);
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        case VMM_CLOCKCHIP_MODE_RESUME:
            break;
        default:
            break;
    }
}

/**
 * @brief 清除本 CPU 局部定时器中断
 *
 * @details 非周期模式下先停止定时器（单次模式需要显式停止，否则硬件会周期性
 *          产生中断）；随后检查 L_INT_CSTAT 的最低位，置位时写 1 清除。
 *
 * @param[in] mevt 本 CPU 的局部定时器描述符
 *
 * @return 1 表示确实清除了一次中断，0 表示没有待处理中断
 */

static int exynos4_mct_tick_clear(struct mct_clock_event_clock_chip *mevt)
{
    vmm_clock_chip_t *evt = &mevt->clock_chip;

    /*
     * This is for supporting oneshot mode.
     * MCT would generate interrupt periodically
     * without explicit stopping.
     */
    if (evt->mode != VMM_CLOCKCHIP_MODE_PERIODIC) {
        exynos4_mct_tick_stop(mevt);
    }

    /* Clear the MCT tick interrupt */
    if (exynos4_mct_read(mevt->timer_base + MCT_L_INT_CSTAT_OFFSET) & 1) {
        exynos4_mct_write(0x1, mevt->timer_base + MCT_L_INT_CSTAT_OFFSET);
        return 1;
    } else {
        return 0;
    }
}

/**
 * @brief MCT 局部定时器中断处理
 *
 * @details 若当前 CPU 不在该时钟芯片的 CPU 掩码内则忽略本次中断（返回
 *          VMM_IRQ_NONE）；否则清除中断并调用 event_handler。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev_id 注册时传入的 struct mct_clock_event_clock_chip 指针
 *
 * @return VMM_IRQ_HANDLED 或 VMM_IRQ_NONE
 */

static vmm_irq_return_t exynos4_mct_tick_isr(int irq_no, void *dev_id)
{
    uint32_t                           cpu  = vmm_smp_processor_id();
    struct mct_clock_event_clock_chip *mevt = dev_id;

    /* If we got MCT interrupt on wrong CPU then ignore it. */
    if (!vmm_cpumask_test_cpu(cpu, mevt->clock_chip.cpumask)) {
        return VMM_IRQ_NONE;
    }

    exynos4_mct_tick_clear(mevt);

    mevt->clock_chip.event_handler(&mevt->clock_chip);

    return VMM_IRQ_HANDLED;
}

static vmm_device_tree_node_t *mct_node  = NULL;
static uint32_t                mct_clock = 0, mct_int_type = MCT_INT_UNKNOWN;

/**
 * @brief 为指定 CPU 建立 MCT 局部定时器时钟芯片（热插拔回调）
 *
 * @details 实现要点：
 *          - 取当前 CPU 的 per-CPU 描述符，基址为 EXYNOS4_MCT_L_BASE(cpu)，
 *            名称 "mct_tickN"，rating 450，频率为 mct_clock/(MCT_L_BASE_CNT+1)；
 *          - 组装周期与单次能力、按 10 秒跨度换算 mult/shift，
 *            最大/最小延迟由 MCT_L_MAX_COUNT 与 MCT_L_MIN_COUNT 换算；
 *          - 向 L_TCNTB 写入 MCT_L_BASE_CNT 完成初始化；
 *          - 按中断类型注册中断：SPI 用 1+cpu 号中断并把亲和性绑定到该 CPU，
 *            PPI 用 1 号中断；最后注册 clockchip。
 *
 * @param[in] cpu_hotplug 热插拔通知描述符（未使用）
 * @param[in] cpu 正在启动的 CPU 编号
 *
 * @return VMM_OK 表示成功，否则为中断解析、注册或 clockchip 注册错误码
 *
 * @note 属代码现状，本批仅登记不改：时钟芯片的 cpumask 被设为 cpu_all_mask
 *       而非本 CPU，使 exynos4_mct_tick_isr() 中的“错误 CPU 忽略”检查恒不成立。
 */

static int exynos4_local_timer_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    int                                rc;
    uint32_t                           irq;
    struct mct_clock_event_clock_chip *mevt;
    vmm_clock_chip_t                  *evt;

    mevt             = &this_cpu(per_cpu_mct_tick);
    evt              = &(mevt->clock_chip);

    mevt->timer_base = EXYNOS4_MCT_L_BASE(cpu);
    vmm_sprintf(mevt->name, "mct_tick%d", cpu);

    evt->name           = mevt->name;
    evt->cpumask        = cpu_all_mask;
    evt->set_next_event = exynos4_tick_set_next_event;
    evt->set_mode       = exynos4_tick_set_mode;
    evt->features       = VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT;
    evt->rating         = 450;
    evt->freq           = mct_clock / (MCT_L_BASE_CNT + 1);
    vmm_clocks_calc_mult_shift(&evt->mult, &evt->shift, NSEC_PER_SEC, evt->freq, 10);
    evt->max_delta_ns = vmm_clock_chip_delta2ns(MCT_L_MAX_COUNT, evt);
    evt->min_delta_ns = vmm_clock_chip_delta2ns(MCT_L_MIN_COUNT, evt);
    evt->private      = mevt;

    exynos4_mct_write(MCT_L_BASE_CNT, mevt->timer_base + MCT_L_TCNTB_OFFSET);

    if (mct_int_type == MCT_INT_SPI) {
        /* Get MCT irq */
        irq = vmm_device_tree_irq_parse_map(mct_node, 1 + cpu);

        if (!irq) {
            return VMM_ERR_NODEV;
        }

        rc = vmm_host_irq_register(irq, mevt->name, exynos4_mct_tick_isr, mevt);

        if (rc) {
            return rc;
        }

        rc = vmm_host_irq_set_affinity(irq, vmm_cpumask_of(cpu), TRUE);

        if (rc) {
            vmm_host_irq_unregister(irq, mevt);
            return rc;
        }
    } else {
        /* Get MCT irq */
        irq = vmm_device_tree_irq_parse_map(mct_node, 1);

        if (!irq) {
            return VMM_ERR_NODEV;
        }

        rc = vmm_host_irq_register(irq, "mct_tick_local", exynos4_mct_tick_isr, mevt);

        if (rc) {
            return rc;
        }
    }

    return vmm_clock_chip_register(evt);
}

static vmm_cpu_hotplug_notify_t exynos4_local_timer_cpu_hotplug = {
    .name    = "EXYNOS4_LOCAL_TIMER",
    .state   = VMM_CPU_HOTPLUG_STATE_CLOCKCHIP,
    .startup = exynos4_local_timer_startup,
};

/**
 * @brief 初始化 Exynos MCT 本地定时器支持
 *
 * @details 实现要点：
 *          - 首次调用时解析第 1 个中断并据其是否为 per-CPU 中断确定
 *            中断类型（PPI 或 SPI）；
 *          - 缓存时钟频率并确保 MCT 寄存器已映射；
 *          - 记录节点并增加引用计数，最后注册 CPU 热插拔通知（立即为
 *            已上线 CPU 回调），由 exynos4_local_timer_startup() 完成注册。
 *
 * @param[in] node 设备树节点（compatible 为 "samsung,exynos4210-mct"）
 *
 * @return VMM_OK 表示成功，否则为中断解析、频率读取、映射或热插拔注册错误码
 */

static int __init exynos4_local_timer_init(vmm_device_tree_node_t *node)
{
    int      rc;
    uint32_t irq;

    if (mct_int_type == MCT_INT_UNKNOWN) {
        /* Get MCT irq */
        irq = vmm_device_tree_irq_parse_map(node, 1);

        if (!irq) {
            return VMM_ERR_NODEV;
        }

        if (vmm_host_irq_is_per_cpu(vmm_host_irq_get(irq))) {
            mct_int_type = MCT_INT_PPI;
        } else {
            mct_int_type = MCT_INT_SPI;
        }
    }

    if (!mct_clock) {
        rc = vmm_device_tree_clock_frequency(node, &mct_clock);

        if (rc) {
            return rc;
        }
    }

    if (!exynos4_sys_timer) {
        rc = vmm_device_tree_regmap(node, (virtual_addr_t *)&exynos4_sys_timer, 0);

        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
            return rc;
        }
    }

    mct_node = node;
    vmm_device_tree_ref_node(node);

    return vmm_cpu_hotplug_register(&exynos4_local_timer_cpu_hotplug, TRUE);
}

#endif /* CONFIG_SAMSUNG_MCT_LOCAL_TIMERS */
