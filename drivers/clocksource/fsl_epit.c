/**
 * Copyright (c) 2013 Jean-Christophe Dubois.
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
 * @file fsl_epit.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief source file for EPIT timer support.
 *
 *  Based on linux/arch/arm/plat-mxc/epit.c
 *
 *  Copyright (C) 2010 Sascha Hauer <s.hauer@pengutronix.de>
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 */

#include <vmm_clock_chip.h>
#include <vmm_clocksource.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#define EPITCR                   (0x00)
#define EPITSR                   (0x04)
#define EPITLR                   (0x08)
#define EPITCMPR                 (0x0c)
#define EPITCNR                  (0x10)

#define EPITCR_EN                (1 << 0)
#define EPITCR_ENMOD             (1 << 1)
#define EPITCR_OCIEN             (1 << 2)
#define EPITCR_RLD               (1 << 3)
#define EPITCR_PRESC(x)          (((x) & 0xfff) << 4)
#define EPITCR_PRESC_MASK        (0xfff << 4)
#define EPITCR_SWR               (1 << 16)
#define EPITCR_IOVW              (1 << 17)
#define EPITCR_DBGEN             (1 << 18)
#define EPITCR_WAITEN            (1 << 19)
#define EPITCR_RES               (1 << 20)
#define EPITCR_STOPEN            (1 << 21)
#define EPITCR_OM_DISCON         (0 << 22)
#define EPITCR_OM_TOGGLE         (1 << 22)
#define EPITCR_OM_CLEAR          (2 << 22)
#define EPITCR_OM_SET            (3 << 22)
#define EPITCR_CLKSRC_OFF        (0 << 24)
#define EPITCR_CLKSRC_PERIPHERAL (1 << 24)
#define EPITCR_CLKSRC_REF_HIGH   (2 << 24)
#define EPITCR_CLKSRC_REF_LOW    (3 << 24)
#define EPITCR_CLKSRC_REF_MASK   EPITCR_CLKSRC_REF_LOW

#define EPITSR_OCIF              (1 << 0)

#define MIN_REG_COMPARE          (0x800)
#define MAX_REG_COMPARE          (0xfffffffe)

struct epit_clocksource {
    uint32_t          cnt_high;
    uint32_t          cnt_low;
    virtual_addr_t    base;
    vmm_clocksource_t clock_src;
};

/**
 * @brief 读取 EPIT 计数并扩展为 64 位时钟源计数
 *
 * @details 硬件计数器递减，先读取 EPITCNR 并取反得到递增计数。
 *          由于硬件只有 32 位，若本次值小于上次值则认为发生了一次回绕，
 *          把软件维护的高 32 位计数加一，再拼成 64 位结果。
 *
 * @param[in] cs 时钟源描述符，private 指向 struct epit_clocksource
 *
 * @return 64 位递增计数值
 *
 * @note 依赖两次读取之间计数器至多回绕一次，读取间隔需远小于 2^32 个计数周期。
 */

static uint64_t epit_clock_src_read(vmm_clocksource_t *cs)
{
    uint32_t                 temp;
    struct epit_clocksource *ecs = cs->private;

    /*
     * Get the current count. As the timer is decrementing we
     * invert the result.
     */
    temp                         = ~vmm_readl((void *)(ecs->base + EPITCNR));

    /*
     * if the timer wrapped around we increase the high 32 bits part
     * Note: the clock source is read fairly often and therefore it
     *       should not be possible for the 32 bits counter to wrap
     *       arround several time between 2 reads.
     */
    if (temp < ecs->cnt_low) {
        ecs->cnt_high++;
    }

    ecs->cnt_low = temp;

    /*
     * We can combine the two 32 bits couters to make a 64 bits
     * counter.
     */
    return (((uint64_t)ecs->cnt_high) << 32) | ecs->cnt_low;
}

/**
 * @brief 初始化 Freescale EPIT 时钟源
 *
 * @details 实现要点：
 *          - 读取时钟频率，分配并清零私有结构，映射第 0 个寄存器区域；
 *          - 读 EPITCR，若未选择时钟源则改用 32KHz 参考时钟（清分频器）
 *            并把该频率回写到设备树 clock-frequency 属性；
 *          - 组装 32 位、rating 200 的时钟源，按 10 秒跨度换算 mult/shift；
 *          - 把装载寄存器置为 0xFFFFFFFF，再置使能与 WAIT 模式位启动递减计数；
 *          - 注册时钟源，失败时依次解除映射并释放内存。
 *
 * @param[in] node 设备树节点（compatible 为 "freescale,epit-timer"）
 *
 * @return VMM_OK 表示成功，否则为频率读取、映射、内存或注册失败的错误码
 *
 * @note 属代码现状，本批仅登记不改：关闭定时器与中断时使用了
 *       \c status &= ~(EPITCR_OCIEN & EPITCR_EN)，两个位相与结果为 0，
 *       实际没有清除任何位，定时器仍保持原有使能状态。
 */

static int __init epit_clocksource_init(vmm_device_tree_node_t *node)
{
    int                      rc;
    uint32_t                 clock;
    struct epit_clocksource *ecs;
    uint32_t                 status;

    /* Read clock frequency from node */
    rc = vmm_device_tree_clock_frequency(node, &clock);

    if (rc) {
        goto fail;
    }

    /* allocate our struct */
    ecs = vmm_zalloc(sizeof(struct epit_clocksource));

    if (!ecs) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    /* Map timer registers */
    rc = vmm_device_tree_request_regmap(node, &ecs->base, 0, "Freescale EPIT");

    if (rc) {
        goto regmap_fail;
    }

    /*
     * Read the status register
     */
    status = vmm_readl((uint32_t *)(ecs->base + EPITCR));

    /*
     * Disable the timer and the interrupts
     */
    status &= ~(EPITCR_OCIEN & EPITCR_EN);
    vmm_writel(status, (uint32_t *)(ecs->base + EPITCR));

    /*
     * If no clocksource is selected then we select the default
     * 32KHz clock
     * If a clock source is selected, we assume the value in the
     * device tree is he correct one.
     */
    if (!(status & EPITCR_CLKSRC_REF_MASK)) {
        /*
         * Change clock to 32KHz
         */
        clock = 32768;
        status |= EPITCR_CLKSRC_REF_LOW;
        status &= ~EPITCR_PRESC_MASK;
        status |= EPITCR_PRESC(0);

        /*
         * Change the value of frequency in the device tree in order
         * to match the value we are going to set.
         */
        vmm_device_tree_setattr(node, VMM_DEVICE_TREE_CLOCK_FREQ_ATTR_NAME, &clock, VMM_DEVICE_TREE_ATTRTYPE_UINT32, sizeof(clock), FALSE);
    }

    /* Setup clocksource */
    ecs->clock_src.name   = node->name;
    ecs->clock_src.rating = 200;
    ecs->clock_src.read   = epit_clock_src_read;
    ecs->clock_src.mask   = VMM_CLOCKSOURCE_MASK(32);
    ecs->clock_src.freq   = clock;
    vmm_clocks_calc_mult_shift(&ecs->clock_src.mult, &ecs->clock_src.shift, clock, VMM_NSEC_PER_SEC, 10);
    ecs->clock_src.private = ecs;

    /*
     * Initialize the load register to the max value to decrement.
     */
    vmm_writel(0xffffffff, (void *)(ecs->base + EPITLR));

    /*
     * Enable the timer and allow it to work in WAIT mode.
     */
    status |= EPITCR_EN | EPITCR_WAITEN;
    vmm_writel(status, (uint32_t *)(ecs->base + EPITCR));

    /* Register clocksource */
    rc = vmm_clocksource_register(&ecs->clock_src);

    if (rc) {
        goto register_fail;
    }

    return VMM_OK;

register_fail:
    vmm_device_tree_regunmap_release(node, ecs->base, 0);
regmap_fail:
    vmm_free(ecs);
fail:
    return rc;
}

VMM_CLOCKSOURCE_INIT_DECLARE(fepitclock_src, "freescale,epit-timer", epit_clocksource_init);

struct epit_clock_chip {
    uint32_t              match_mask;
    uint32_t              timer_num;
    vmm_clock_chip_mode_e clockevent_mode;
    virtual_addr_t        base;
    vmm_clock_chip_t      clock_chip;
};

/**
 * @brief 关闭 EPIT 比较中断
 *
 * @details 读 EPITCR，清除 OCIEN 位后写回，其他配置位保持不变。
 *
 * @param[in] ecc EPIT 时钟芯片描述符，提供寄存器基址
 */

static inline void epit_irq_disable(struct epit_clock_chip *ecc)
{
    uint32_t val;

    val = vmm_readl((void *)(ecc->base + EPITCR));
    val &= ~EPITCR_OCIEN;
    vmm_writel(val, (void *)(ecc->base + EPITCR));
}

/**
 * @brief 打开 EPIT 比较中断
 *
 * @details 读 EPITCR，置 OCIEN 位后写回。
 *
 * @param[in] ecc EPIT 时钟芯片描述符，提供寄存器基址
 */

static inline void epit_irq_enable(struct epit_clock_chip *ecc)
{
    uint32_t val;

    val = vmm_readl((void *)(ecc->base + EPITCR));
    val |= EPITCR_OCIEN;
    vmm_writel(val, (void *)(ecc->base + EPITCR));
}

/**
 * @brief 清除 EPIT 比较中断挂起标志
 *
 * @details 向 EPITSR 写 OCIF 位（写 1 清零）以确认中断。
 *
 * @param[in] ecc EPIT 时钟芯片描述符，提供寄存器基址
 */

static void epit_irq_acknowledge(struct epit_clock_chip *ecc)
{
    vmm_writel(EPITSR_OCIF, (void *)(ecc->base + EPITSR));
}

/**
 * @brief 设置 EPIT 下一次单次事件
 *
 * @details 读取当前计数 EPITCNR，减去延迟 cycles 后写入比较寄存器 EPITCMPR；
 *          递减计数器计到该比较值时触发中断。
 *
 * @param[in] cycles 距当前时刻的延迟（定时器计数单位）
 * @param[in] evt 时钟芯片描述符，private 指向 struct epit_clock_chip
 *
 * @return 始终返回 VMM_OK
 */

static int epit_set_next_event(uint64_t cycles, vmm_clock_chip_t *evt)
{
    struct epit_clock_chip *ecc = evt->private;
    uint64_t                tcmp;

    tcmp = vmm_readl((void *)(ecc->base + EPITCNR));

    vmm_writel(tcmp - cycles, (void *)(ecc->base + EPITCMPR));

    return VMM_OK;
}

/**
 * @brief 设置 EPIT 工作模式
 *
 * @details 实现要点：
 *          - 关中断保护下先关闭比较中断；
 *          - 模式发生变化时把比较值写成“当前计数 + 1”：计数器递减，
 *            相当于把事件推到计数器回绕之后的最远处，并清除挂起中断；
 *          - 记录新模式后：周期模式仅打印不支持提示（EPIT 只做单次）；
 *            单次模式重新打开比较中断；关闭/空闲/恢复模式保持中断关闭。
 *
 * @param[in] mode 目标时钟芯片模式
 * @param[in] evt 时钟芯片描述符，private 指向 struct epit_clock_chip
 */

static void epit_set_mode(vmm_clock_chip_mode_e mode, vmm_clock_chip_t *evt)
{
    struct epit_clock_chip *ecc = evt->private;
    uint64_t                flags;

    /*
     * The timer interrupt generation is disabled at least
     * for enough time to call epit_set_next_event()
     */
    arch_cpu_irq_save(flags);

    /* Disable interrupt */
    epit_irq_disable(ecc);

    if (mode != ecc->clockevent_mode) {
        /*
         * Set event time into far-far future.
         * The further we can go is to let the timer wrap arround
         * once.
         */

        /* read the actual counter */
        uint64_t tcmp = vmm_readl((void *)(ecc->base + EPITCNR));

        /*
         * add 1 (as the counter is decrementing) and write the
         * value.
         */
        vmm_writel(tcmp + 1, (void *)(ecc->base + EPITCMPR));

        /* Clear pending interrupt */
        epit_irq_acknowledge(ecc);
    }

    /* Remember timer mode */
    ecc->clockevent_mode = mode;
    arch_cpu_irq_restore(flags);

    switch (mode) {
        case VMM_CLOCKCHIP_MODE_PERIODIC:
            vmm_printf("epit_set_mode: Periodic mode is not "
                       "supported for i.MX EPIT\n");
            break;

        case VMM_CLOCKCHIP_MODE_ONESHOT:
            /*
             * Do not put overhead of interrupt enable/disable into
             * epit_set_next_event(), the core has about 4 minutes
             * to call epit_set_next_event() or shutdown clock after
             * mode switching
             */
            arch_cpu_irq_save(flags);
            epit_irq_enable(ecc);
            arch_cpu_irq_restore(flags);
            break;

        case VMM_CLOCKCHIP_MODE_SHUTDOWN:
        case VMM_CLOCKCHIP_MODE_UNUSED:
        case VMM_CLOCKCHIP_MODE_RESUME:
            /* Left event sources disabled, no more interrupts appear */
            break;
        default:
            break;
    }
}

/**
 * @brief EPIT 比较中断处理
 *
 * @details 先写 EPITSR 清除 OCIF 标志，再调用 clockchip 的 event_handler
 *          上报事件；不做中断来源判断。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev 注册时传入的 struct epit_clock_chip 指针
 *
 * @return 始终返回 VMM_IRQ_HANDLED
 */
static vmm_irq_return_t epit_timer_interrupt(int irq, void *dev)
{
    struct epit_clock_chip *ecc = dev;

    epit_irq_acknowledge(ecc);

    ecc->clock_chip.event_handler(&ecc->clock_chip);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 初始化 Freescale EPIT 时钟事件芯片
 *
 * @details 实现要点：
 *          - 读取时钟频率、timer_num 属性与第 0 个中断映射，分配并映射寄存器；
 *          - 时钟源与分频器已在时钟源初始化中确认（时钟源先于时钟芯片初始化）；
 *          - 组装 clockchip：rating 300、仅单次能力、SMP 下绑定当前 CPU，
 *            最小/最大延迟按 0x800 与 0xFFFFFFFE 换算；
 *          - 注册中断处理，SMP 下把中断亲和性设为当前 CPU；
 *          - 最后注册 clockchip，失败时注销中断、解除映射并释放内存。
 *
 * @param[in] node 设备树节点（compatible 为 "freescale,epit-timer"）
 *
 * @return VMM_OK 表示成功，否则为 VMM_ERR_NODEV、VMM_ERR_NOMEM 或映射/注册错误码
 *
 * @note 属代码现状，本批仅登记不改：SMP 下设置中断亲和性失败时直接跳到
 *       irq_fail，跳过了 vmm_host_irq_unregister，已注册的中断处理未注销。
 */

static int __init epit_clock_chip_init(vmm_device_tree_node_t *node)
{
    int                     rc;
    uint32_t                clock, hirq, timer_num;
    struct epit_clock_chip *ecc;

    /* Read clock frequency */
    rc = vmm_device_tree_clock_frequency(node, &clock);

    if (rc) {
        goto fail;
    }

    /* Read timer_num attribute */
    rc = vmm_device_tree_read_u32(node, "timer_num", &timer_num);

    if (rc) {
        goto fail;
    }

    /* Read irq attribute */
    hirq = vmm_device_tree_irq_parse_map(node, 0);

    if (!hirq) {
        rc = VMM_ERR_NODEV;
        goto fail;
    }

    /* allocate our struct */
    ecc = vmm_zalloc(sizeof(struct epit_clock_chip));

    if (!ecc) {
        rc = VMM_ERR_NOMEM;
        goto fail;
    }

    /* Map timer registers */
    rc = vmm_device_tree_regmap(node, &ecc->base, 0);

    if (rc) {
        goto regmap_fail;
    }

    /*
     * The clock source and the prescaler have been verified in the
     * clocksource init function (the clocksourse is always initialized
     * before the clockchip).
     */

    ecc->match_mask        = 1 << timer_num;
    ecc->timer_num         = timer_num;

    /* Setup clockchip */
    ecc->clock_chip.name   = node->name;
    ecc->clock_chip.hirq   = hirq;
    ecc->clock_chip.rating = 300;
#ifdef CONFIG_SMP
    ecc->clock_chip.cpumask = vmm_cpumask_of(vmm_smp_processor_id());
#else
    ecc->clock_chip.cpumask = cpu_all_mask;
#endif
    ecc->clock_chip.features = VMM_CLOCKCHIP_FEAT_ONESHOT;
    ecc->clock_chip.freq     = clock;
    vmm_clocks_calc_mult_shift(&ecc->clock_chip.mult, &ecc->clock_chip.shift, VMM_NSEC_PER_SEC, clock, 10);
    ecc->clock_chip.min_delta_ns   = vmm_clock_chip_delta2ns(MIN_REG_COMPARE, &ecc->clock_chip);
    ecc->clock_chip.max_delta_ns   = vmm_clock_chip_delta2ns(MAX_REG_COMPARE, &ecc->clock_chip);
    ecc->clock_chip.set_mode       = epit_set_mode;
    ecc->clock_chip.set_next_event = epit_set_next_event;
    ecc->clock_chip.private        = ecc;

    /* Register interrupt handler */
    rc                             = vmm_host_irq_register(hirq, ecc->clock_chip.name, &epit_timer_interrupt, ecc);

    if (rc) {
        goto irq_fail;
    }

#ifdef CONFIG_SMP
    rc = vmm_host_irq_set_affinity(hirq, vmm_cpumask_of(vmm_smp_processor_id()), true);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
        goto irq_fail;
    }

#endif

    /* Register clockchip */
    rc = vmm_clock_chip_register(&ecc->clock_chip);

    if (rc) {
        goto register_fail;
    }

    return VMM_OK;

register_fail:
    vmm_host_irq_unregister(hirq, ecc);
irq_fail:
    vmm_device_tree_regunmap(node, ecc->base, 0);
regmap_fail:
    vmm_free(ecc);
fail:
    return rc;
}

VMM_CLOCKCHIP_INIT_DECLARE(fepitclock_chip, "freescale,epit-timer", epit_clock_chip_init);
