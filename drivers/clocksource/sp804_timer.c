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
 * @file sp804_timer.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief SP804 Dual-Mode Timer Implementation
 */

#include <drv/clk.h>
#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define TIMER_LOAD          0x00
#define TIMER_VALUE         0x04
#define TIMER_CTRL          0x08
#define TIMER_CTRL_ONESHOT  (1 << 0)
#define TIMER_CTRL_32BIT    (1 << 1)
#define TIMER_CTRL_DIV1     (0 << 2)
#define TIMER_CTRL_DIV16    (1 << 2)
#define TIMER_CTRL_DIV256   (2 << 2)
#define TIMER_CTRL_IE       (1 << 5)
#define TIMER_CTRL_PERIODIC (1 << 6)
#define TIMER_CTRL_ENABLE   (1 << 7)
#define TIMER_INTCLR        0x0c
#define TIMER_RIS           0x10
#define TIMER_MIS           0x14
#define TIMER_BGLOAD        0x18

/**
 * @brief 准备并使能 SP804 时钟后取得其频率
 *
 * @details 依次调用 clock_prepare、clock_enable、clock_get_rate。
 *          任一步失败都会按逆序回滚（unprepare、disable、put）并返回错误；
 *          成功时时钟保持“已准备+已使能”状态且引用计数不释放，
 *          由对应的 clocksource/clockchip 长期持有。
 *
 * @param[in] clk 已取得的时钟句柄
 *
 * @return 成功返回频率（Hz），失败返回负的错误码
 */

static long __init sp804_get_clock_rate(struct clk *clk)
{
    long rate;
    int  err;

    err = clock_prepare(clk);

    if (err) {
        vmm_printf("sp804: clock failed to prepare: %d\n", err);
        clock_put(clk);
        return err;
    }

    err = clock_enable(clk);

    if (err) {
        vmm_printf("sp804: clock failed to enable: %d\n", err);
        clock_unprepare(clk);
        clock_put(clk);
        return err;
    }

    rate = clock_get_rate(clk);

    if (rate < 0) {
        vmm_printf("sp804: clock failed to get rate: %ld\n", rate);
        clock_disable(clk);
        clock_unprepare(clk);
        clock_put(clk);
    }

    return rate;
}

struct sp804_clocksource {
    virtual_addr_t    base;
    vmm_clocksource_t clock_src;
};

/**
 * @brief 读取 SP804 递减计数器的时钟源计数
 *
 * @details 硬件计数寄存器 TIMER_VALUE 递减计数，这里取反后作为递增计数返回，
 *          与时钟源的递增语义保持一致。
 *
 * @param[in] cs 时钟源描述符，private 指向 struct sp804_clocksource
 *
 * @return 取反后的 32 位计数值
 */

static uint64_t sp804_clocksource_read(vmm_clocksource_t *cs)
{
    uint32_t                  count;
    struct sp804_clocksource *tcs = cs->private;

    count                         = vmm_readl((void *)(tcs->base + TIMER_VALUE));

    return ~count;
}

/**
 * @brief 初始化 SP804 时钟源
 *
 * @details 实现要点：
 *          - 映射第 0 个寄存器区域；
 *          - 依次尝试 clocks 第 1 项、第 0 项、名为 "sp804"/"arm,sp804" 的系统时钟；
 *          - 取得时钟频率后组装 32 位、rating 300 的时钟源；
 *          - 配置定时器：控制寄存器清零、装载值 0xFFFFFFFF、
 *            以 32 位周期模式启动，使计数器自由递减；
 *          - 注册时钟源并返回注册结果。
 *
 * @param[in] node 设备树节点（compatible 为 "arm,sp804"）
 *
 * @return VMM_OK 表示成功，否则为映射、时钟、内存或注册失败的错误码
 *
 * @note 属代码现状，本批仅登记不改：vmm_zalloc 失败时直接返回，
 *       未调用 vmm_device_tree_regunmap_release 释放已建立的寄存器映射。
 */

static int __init sp804_clocksource_init(vmm_device_tree_node_t *node)
{
    int                       rc;
    long                      hz;
    uint32_t                  ctrl, freq_hz;
    virtual_addr_t            base;
    struct clk               *clk;
    struct sp804_clocksource *cs;

    rc = vmm_device_tree_request_regmap(node, &base, 0, "SP804 Timer");

    if (rc) {
        return rc;
    }

    clk = of_clock_get(node, 1);

    if (!clk) {
        clk = of_clock_get(node, 0);
    }

    if (!clk) {
        clk = clock_get_sys("sp804", "arm,sp804");
    }

    if (!clk) {
        vmm_device_tree_regunmap_release(node, base, 0);
        return VMM_ERR_NODEV;
    }

    hz = sp804_get_clock_rate(clk);

    if (hz < 0) {
        vmm_device_tree_regunmap_release(node, base, 0);
        return (int)hz;
    }

    freq_hz = (uint32_t)hz;

    DPRINTF("%s: name=%s base=0x%08x freq_hz=%d\n", __func__, node->name, base, freq_hz);

    cs = vmm_zalloc(sizeof(struct sp804_clocksource));

    if (!cs) {
        return VMM_ERR_FAIL;
    }

    cs->base             = base;
    cs->clock_src.name   = node->name;
    cs->clock_src.rating = 300;
    cs->clock_src.read   = &sp804_clocksource_read;
    cs->clock_src.mask   = VMM_CLOCKSOURCE_MASK(32);
    cs->clock_src.freq   = freq_hz;
    vmm_clocks_calc_mult_shift(&cs->clock_src.mult, &cs->clock_src.shift, freq_hz, VMM_NSEC_PER_SEC, 10);
    cs->clock_src.private = cs;

    vmm_writel(0x0, (void *)(base + TIMER_CTRL));
    vmm_writel(0xFFFFFFFF, (void *)(base + TIMER_LOAD));
    ctrl = (TIMER_CTRL_ENABLE | TIMER_CTRL_32BIT | TIMER_CTRL_PERIODIC);
    vmm_writel(ctrl, (void *)(base + TIMER_CTRL));

    return vmm_clocksource_register(&cs->clock_src);
}

VMM_CLOCKSOURCE_INIT_DECLARE(sp804clock_src, "arm,sp804", sp804_clocksource_init);

struct sp804_clock_chip {
    virtual_addr_t   base;
    vmm_clock_chip_t clock_chip;
};

/**
 * @brief SP804 时钟事件中断处理
 *
 * @details 向 TIMER_INTCLR 写 1 清除中断，然后调用 clockchip 的
 *          event_handler 上报事件；不做中断来源判断。
 *
 * @param[in] irq_no 中断号（未使用）
 * @param[in] dev 注册时传入的 struct sp804_clock_chip 指针
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t sp804_clock_chip_irq_handler(int irq_no, void *dev)
{
    struct sp804_clock_chip *tcc = dev;

    /* clear the interrupt */
    vmm_writel(1, (void *)(tcc->base + TIMER_INTCLR));

    tcc->clock_chip.event_handler(&tcc->clock_chip);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 设置 SP804 定时器工作模式
 *
 * @details 先以“32 位 + 中断使能但不启动”的配置写入控制寄存器以停止计数，然后：
 *          - 周期模式：装载值写 10000，并置周期与使能位后启动；
 *          - 单次模式：置单次位，等待 set_next_event 装载并启动；
 *          - 空闲/关闭及其他模式：保持停止。
 *
 * @param[in] mode 目标时钟芯片模式
 * @param[in] cc 时钟芯片描述符，private 指向 struct sp804_clock_chip
 *
 * @note 属代码现状，本批仅登记不改：周期模式的装载值被硬编码为 10000
 *       （源码中的 FIXME），未按时钟频率换算，实际周期与 HZ 无关。
 */

static void sp804_clock_chip_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *cc)
{
    struct sp804_clock_chip *tcc  = cc->private;
    uint64_t                 ctrl = TIMER_CTRL_32BIT | TIMER_CTRL_IE;

    vmm_writel(ctrl, (void *)(tcc->base + TIMER_CTRL));

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            /* FIXME: */
            vmm_writel(10000, (void *)(tcc->base + TIMER_LOAD));
            ctrl |= TIMER_CTRL_PERIODIC | TIMER_CTRL_ENABLE;
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
            ctrl |= TIMER_CTRL_ONESHOT;
            break;

        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        default:
            break;
    }

    vmm_writel(ctrl, (void *)(tcc->base + TIMER_CTRL));
}

/**
 * @brief 设置 SP804 下一次单次事件
 *
 * @details 把延迟 next 写入装载寄存器 TIMER_LOAD，并在保留原有控制位的前提下
 *          置使能位启动计数；定时器为递减计数，next 即到期所需的计数次数。
 *
 * @param[in] next 距当前时刻的延迟（定时器计数单位）
 * @param[in] cc 时钟芯片描述符，private 指向 struct sp804_clock_chip
 *
 * @return 始终返回 VMM_OK
 */

static int sp804_clock_chip_set_next_event(uint64_t next, vmm_clock_chip_t *cc)
{
    struct sp804_clock_chip *tcc  = cc->private;
    uint64_t                 ctrl = vmm_readl((void *)(tcc->base + TIMER_CTRL));

    vmm_writel(next, (void *)(tcc->base + TIMER_LOAD));
    vmm_writel(ctrl | TIMER_CTRL_ENABLE, (void *)(tcc->base + TIMER_CTRL));

    return VMM_OK;
}

/**
 * @brief 初始化 SP804 时钟事件芯片
 *
 * @details 实现要点：
 *          - 解析第 0 个中断映射并映射第 0 个寄存器区域；
 *          - 寄存器基址追加 0x20，即使用双定时器中的第二个定时器；
 *          - 时钟查找顺序同时钟源（clocks 第 1 项、第 0 项、系统时钟）；
 *          - 组装 clockchip：rating 300、全 CPU 掩码、周期与单次能力，
 *            最小延迟按 0xF、最大延迟按 0xFFFFFFFF 换算；
 *          - 注册中断处理与 clockchip，注册失败时注销中断并释放内存。
 *
 * @param[in] node 设备树节点（compatible 为 "arm,sp804"）
 *
 * @return VMM_OK 表示成功，否则为 VMM_ERR_NODEV、VMM_ERR_FAIL 或映射/注册错误码
 *
 * @note 属代码现状，本批仅登记不改：base 已加 0x20，失败路径调用
 *       vmm_device_tree_regunmap(node, base, 0) 时传入的是偏移后的地址。
 */

static int __init sp804_clock_chip_init(vmm_device_tree_node_t *node)
{
    int                      rc;
    long                     hz;
    uint32_t                 hirq, freq_hz;
    virtual_addr_t           base;
    struct clk              *clk;
    struct sp804_clock_chip *cc;

    hirq = vmm_device_tree_irq_parse_map(node, 0);

    if (!hirq) {
        return VMM_ERR_NODEV;
    }

    rc = vmm_device_tree_regmap(node, &base, 0);

    if (rc) {
        return rc;
    }

    base += 0x20;

    clk = of_clock_get(node, 1);

    if (VMM_IS_ERR_OR_NULL(clk)) {
        clk = of_clock_get(node, 0);
    }

    if (VMM_IS_ERR_OR_NULL(clk)) {
        clk = clock_get_sys("sp804", "arm,sp804");
    }

    if (VMM_IS_ERR_OR_NULL(clk)) {
        vmm_device_tree_regunmap(node, base, 0);
        return VMM_PTR_ERR(clk);
    }

    hz = sp804_get_clock_rate(clk);

    if (hz < 0) {
        vmm_device_tree_regunmap(node, base, 0);
        return (int)hz;
    }

    freq_hz = (uint32_t)hz;

    DPRINTF("%s: name=%s base=0x%08x freq_hz=%d\n", __func__, node->name, base, freq_hz);

    cc = vmm_zalloc(sizeof(struct sp804_clock_chip));

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!cc) {
        vmm_device_tree_regunmap(node, base, 0);
        return VMM_ERR_FAIL;
    }

    cc->base                = base;
    cc->clock_chip.name     = node->name;
    cc->clock_chip.hirq     = hirq;
    cc->clock_chip.rating   = 300;
    cc->clock_chip.cpumask  = cpu_all_mask;
    cc->clock_chip.features = VMM_CLOCKCHIP_FEAT_PERIODIC | VMM_CLOCKCHIP_FEAT_ONESHOT;
    cc->clock_chip.freq     = freq_hz;
    vmm_clocks_calc_mult_shift(&cc->clock_chip.mult, &cc->clock_chip.shift, VMM_NSEC_PER_SEC, freq_hz, 10);
    cc->clock_chip.min_delta_ns   = vmm_clock_chip_delta2ns(0xF, &cc->clock_chip);
    cc->clock_chip.max_delta_ns   = vmm_clock_chip_delta2ns(0xFFFFFFFF, &cc->clock_chip);
    cc->clock_chip.set_mode       = &sp804_clock_chip_set_mode;
    cc->clock_chip.set_next_event = &sp804_clock_chip_set_next_event;
    cc->clock_chip.private        = cc;

    /* Register interrupt handler */
    rc                            = vmm_host_irq_register(hirq, node->name, &sp804_clock_chip_irq_handler, cc);

    if (rc) {
        vmm_free(cc);
        return rc;
    }

    /* Register clockchip */
    rc = vmm_clock_chip_register(&cc->clock_chip);

    if (rc) {
        vmm_host_irq_unregister(hirq, cc);
        vmm_free(cc);
        return rc;
    }

    return VMM_OK;
}

VMM_CLOCKCHIP_INIT_DECLARE(sp804clock_chip, "arm,sp804", sp804_clock_chip_init);
