/**
 * Copyright (c) 2015 Anup Patel.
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
 * @file irq-bcm2836.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief BCM2836 local intc driver
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-bcm2836.c
 *
 * The original code is licensed under the GPL.
 *
 * Root interrupt controller for the BCM2836 (Raspberry Pi 2).
 *
 * Copyright 2015 Broadcom
 */

#include <libs/bitops.h>
#include <vmm_compiler.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

/*
 * The low 2 bits identify the CPU that the GPU IRQ goes to, and the
 * next 2 bits identify the CPU that the GPU FIQ goes to.
 */
#define LOCAL_GPU_ROUTING          0x00c
/* When setting bits 0-3, enables PMU interrupts on that CPU. */
#define LOCAL_PM_ROUTING_SET       0x010
/* When setting bits 0-3, disables PMU interrupts on that CPU. */
#define LOCAL_PM_ROUTING_CLR       0x014
/*
 * The low 4 bits of this are the CPU's timer IRQ enables, and the
 * next 4 bits are the CPU's timer FIQ enables (which override the IRQ
 * bits).
 */
#define LOCAL_TIMER_INT_CONTROL0   0x040
/*
 * The low 4 bits of this are the CPU's per-mailbox IRQ enables, and
 * the next 4 bits are the CPU's per-mailbox FIQ enables (which
 * override the IRQ bits).
 */
#define LOCAL_MAILBOX_INT_CONTROL0 0x050
/*
 * The CPU's interrupt status register.  Bits are defined by the the
 * LOCAL_IRQ_* bits below.
 */
#define LOCAL_IRQ_PENDING0         0x060
/* Same status bits as above, but for FIQ. */
#define LOCAL_FIQ_PENDING0         0x070
/*
 * Mailbox0 write-to-set bits.  There are 16 mailboxes, 4 per CPU, and
 * these bits are organized by mailbox number and then CPU number.  We
 * use mailbox 0 for IPIs.  The mailbox's interrupt is raised while
 * any bit is set.
 */
#define LOCAL_MAILBOX0_SET0        0x080
/* Mailbox0 write-to-clear bits. */
#define LOCAL_MAILBOX0_CLR0        0x0c0

#define LOCAL_IRQ_CNTPSIRQ         0
#define LOCAL_IRQ_CNTPNSIRQ        1
#define LOCAL_IRQ_CNTHPIRQ         2
#define LOCAL_IRQ_CNTVIRQ          3
#define LOCAL_IRQ_MAILBOX0         4
#define LOCAL_IRQ_MAILBOX1         5
#define LOCAL_IRQ_MAILBOX2         6
#define LOCAL_IRQ_MAILBOX3         7
#define LOCAL_IRQ_GPU_FAST         8
#define LOCAL_IRQ_PMU_FAST         9
#define LAST_IRQ                   LOCAL_IRQ_PMU_FAST
#define NR_IRQS                    (LAST_IRQ + 1)

struct bcm2836_arm_irqchip_intc {
    struct vmm_host_irq_domain *domain;
    virtual_addr_t              base_va;
    void                       *base;
};

static struct bcm2836_arm_irqchip_intc intc __read_mostly;

/**
 * @brief 清除某 CPU 的 per-CPU 中断使能位
 *
 * @details BCM2836 本地中断控制器的每个 CPU 占用一个 32 位寄存器，
 *          地址为基址 + reg_offset + 4*cpu；读回后清除 bit 位再写回，
 *          只影响该 CPU 的该中断。
 *
 * @param[in] reg_offset 寄存器组相对基址的偏移
 * @param[in] bit 寄存器内的位号
 * @param[in] cpu 目标 CPU 编号（0 起）
 */
static void bcm2836_arm_irqchip_mask_per_cpu_irq(uint32_t reg_offset, uint32_t bit, int cpu)
{
    void *reg = intc.base + reg_offset + 4 * cpu;

    vmm_writel(vmm_readl(reg) & ~BIT(bit), reg);
}

/**
 * @brief 置位某 CPU 的 per-CPU 中断使能位
 *
 * @details 与屏蔽对称，读改写对应 CPU 的寄存器，将 bit 位置 1。
 *
 * @param[in] reg_offset 寄存器组相对基址的偏移
 * @param[in] bit 寄存器内的位号
 * @param[in] cpu 目标 CPU 编号（0 起）
 */
static void bcm2836_arm_irqchip_unmask_per_cpu_irq(uint32_t reg_offset, uint32_t bit, int cpu)
{
    void *reg = intc.base + reg_offset + 4 * cpu;

    vmm_writel(vmm_readl(reg) | BIT(bit), reg);
}

/**
 * @brief 屏蔽当前 CPU 的本地定时器中断
 *
 * @details 由硬件中断号相对 LOCAL_IRQ_CNTPSIRQ 的偏移得到
 *          LOCAL_TIMER_INT_CONTROL0 中的位号，作用于执行本函数的 CPU。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm2836_arm_irqchip_mask_timer_irq(vmm_host_irq_t *d)
{
    bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, d->hw_irq_num - LOCAL_IRQ_CNTPSIRQ, vmm_smp_processor_id());
}

/**
 * @brief 使能当前 CPU 的本地定时器中断
 *
 * @details 位号由 hw_irq_num 减 LOCAL_IRQ_CNTPSIRQ 得到，只对当前 CPU
 *          生效。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm2836_arm_irqchip_unmask_timer_irq(vmm_host_irq_t *d)
{
    bcm2836_arm_irqchip_unmask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, d->hw_irq_num - LOCAL_IRQ_CNTPSIRQ, vmm_smp_processor_id());
}

static vmm_host_irq_chip_t bcm2836_arm_irqchip_timer = {
    .name = "bcm2836-timer", .irq_mask = bcm2836_arm_irqchip_mask_timer_irq, .irq_unmask = bcm2836_arm_irqchip_unmask_timer_irq};

/**
 * @brief 屏蔽当前 CPU 的邮箱（mailbox）中断
 *
 * @details 位号为 hw_irq_num 相对 LOCAL_IRQ_MAILBOX0 的偏移，寄存器组
 *          为 LOCAL_MAILBOX_INT_CONTROL0，作用于当前 CPU。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm2836_arm_irqchip_mask_mbox_irq(vmm_host_irq_t *d)
{
    bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, d->hw_irq_num - LOCAL_IRQ_MAILBOX0, vmm_smp_processor_id());
}

/**
 * @brief 使能当前 CPU 的邮箱（mailbox）中断
 *
 * @details 与屏蔽操作对应，置位当前 CPU 的邮箱使能位。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num
 */
static void bcm2836_arm_irqchip_unmask_mbox_irq(vmm_host_irq_t *d)
{
    bcm2836_arm_irqchip_unmask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, d->hw_irq_num - LOCAL_IRQ_MAILBOX0, vmm_smp_processor_id());
}

#ifdef CONFIG_SMP
/**
 * @brief 向目标 CPU 集合发送邮箱中断（IPI）
 *
 * @details 每个 CPU 的 mailbox0 的 SET 寄存器组跨度为 0x10，每个邮箱
 *          占 4 字节；据此定位到目标 CPU 上与该中断对应的 SET 寄存器，
 *          写入 bit0 触发中断。仅在 CONFIG_SMP 下编译。
 *
 * @param[in] d 主机中断描述符，使用 hw_irq_num 选择邮箱
 * @param[in] mask 接收 IPI 的 CPU 位图
 */
static void bcm2836_arm_irqchip_raise(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    int   cpu;
    void *mbox;

    for_each_cpu(cpu, mask)
    {
        mbox = intc.base + LOCAL_MAILBOX0_SET0 + 0x10 * cpu;
        mbox += (d->hw_irq_num - LOCAL_IRQ_MAILBOX0) * 0x4;
        vmm_writel(1 << 0, mbox);
    }
}
#endif

static vmm_host_irq_chip_t bcm2836_arm_irqchip_mbox = {
    .name       = "bcm2836-mbox",
    .irq_mask   = bcm2836_arm_irqchip_mask_mbox_irq,
    .irq_unmask = bcm2836_arm_irqchip_unmask_mbox_irq,
#ifdef CONFIG_SMP
    .irq_raise = bcm2836_arm_irqchip_raise
#endif
};

/**
 * @brief GPU 快速中断的屏蔽回调
 *
 * @details 本地控制器的 GPU 快速中断没有可编程屏蔽位，因此为空操作。
 *
 * @param[in] d 主机中断描述符（未使用）
 */
static void bcm2836_arm_irqchip_mask_gpu_irq(vmm_host_irq_t *d)
{
    /* Nothing to do here. */
}

/**
 * @brief GPU 快速中断的使能回调
 *
 * @details 本地控制器的 GPU 快速中断没有可编程使能位，因此为空操作。
 *
 * @param[in] d 主机中断描述符（未使用）
 */
static void bcm2836_arm_irqchip_unmask_gpu_irq(vmm_host_irq_t *d)
{
    /* Nothing to do here. */
}

static vmm_host_irq_chip_t bcm2836_arm_irqchip_gpu = {
    .name = "bcm2836-gpu", .irq_mask = bcm2836_arm_irqchip_mask_gpu_irq, .irq_unmask = bcm2836_arm_irqchip_unmask_gpu_irq};

/**
 * @brief 关闭当前 CPU 的 PMU 中断路由
 *
 * @details 向 LOCAL_PM_ROUTING_CLR 写入当前 CPU 对应的位，硬件据此
 *          关闭该 CPU 的 PMU 中断。
 *
 * @param[in] d 主机中断描述符（未使用）
 */
static void bcm2836_arm_irqchip_mask_pmu_irq(vmm_host_irq_t *d)
{
    vmm_writel(1 << vmm_smp_processor_id(), intc.base + LOCAL_PM_ROUTING_CLR);
}

/**
 * @brief 打开当前 CPU 的 PMU 中断路由
 *
 * @details 向 LOCAL_PM_ROUTING_SET 写入当前 CPU 对应的位。
 *
 * @param[in] d 主机中断描述符（未使用）
 */
static void bcm2836_arm_irqchip_unmask_pmu_irq(vmm_host_irq_t *d)
{
    vmm_writel(1 << vmm_smp_processor_id(), intc.base + LOCAL_PM_ROUTING_SET);
}

static vmm_host_irq_chip_t bcm2836_arm_irqchip_pmu = {
    .name = "bcm2836-pmu", .irq_mask = bcm2836_arm_irqchip_mask_pmu_irq, .irq_unmask = bcm2836_arm_irqchip_unmask_pmu_irq};

/**
 * @brief 注册一个 BCM2836 本地中断
 *
 * @details 为硬件中断号建立域映射（失败视为致命错误直接 BUG），标记
 *          为 per-CPU 中断，is_ipi 为真时额外标记为 IPI，然后绑定给定
 *          chip 与 per-CPU 中断处理方式。
 *
 * @param[in] hw_irq_num 硬件中断号
 * @param[in] is_ipi 是否作为 IPI 使用
 * @param[in] chip 该中断所属的中断控制器回调
 */
static void bcm2836_arm_irqchip_register_irq(uint32_t hw_irq_num, bool is_ipi, vmm_host_irq_chip_t *chip)
{
    int irq = vmm_host_irq_domain_create_mapping(intc.domain, hw_irq_num);

    BUG_ON(irq < 0);

    vmm_host_irq_mark_per_cpu(irq);

    if (is_ipi) {
        vmm_host_irq_mark_ipi(irq);
    }

    vmm_host_irq_set_chip(irq, chip);
    vmm_host_irq_set_handler(irq, vmm_handle_per_cpu_irq);
}

/**
 * @brief 获取当前 CPU 上待处理的本地中断
 *
 * @details 读当前 CPU 的 LOCAL_IRQ_PENDING0 寄存器，取最低置位作为
 *          硬件中断号；若该中断属于 mailbox0..3，则向对应的
 *          LOCAL_MAILBOX0_CLR0 寄存器回写读到的值以清除邮箱挂起状态
 *          （写 1 清零）。最后换算为主机中断号。
 *
 * @param[in] cpu_irq_no 平台给出的 CPU 中断号（本实现未使用）
 * @param[in] prev_irq 上一次处理的中断号（本实现未使用）
 *
 * @return 主机中断号；无挂起中断时返回 UINT_MAX
 */
static uint32_t bcm2836_intc_active_irq(uint32_t cpu_irq_no, uint32_t prev_irq)
{
    uint32_t ret = UINT_MAX;
    uint32_t cpu, stat, hw_irq_num;
    void    *mbox;

    cpu  = vmm_smp_processor_id();
    stat = vmm_readl(intc.base + LOCAL_IRQ_PENDING0 + 0x4 * cpu);

    if (stat) {
        hw_irq_num = ffs(stat) - 1;

        if (LOCAL_IRQ_MAILBOX0 <= hw_irq_num && hw_irq_num <= LOCAL_IRQ_MAILBOX3) {
            mbox = intc.base + LOCAL_MAILBOX0_CLR0 + 0x10 * cpu;
            mbox += (hw_irq_num - LOCAL_IRQ_MAILBOX0) * 0x4;
            vmm_writel(vmm_readl(mbox), mbox);
        }

        ret = vmm_host_irq_domain_find_mapping(intc.domain, hw_irq_num);
    }

    return ret;
}

static struct vmm_host_irq_domain_ops bcm2836_intc_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
};

/**
 * @brief 初始化 BCM2836 本地中断控制器
 *
 * @details 读取可选 "irq_start" 作为域起始号，创建 10 路（NR_IRQS）
 *          中断域并映射寄存器；随后逐个注册四路本地定时器、四个
 *          mailbox（其中 mailbox1..3 标记为 IPI，mailbox0 留给 SMP
 *          自旋等待）、GPU 快速中断与 PMU 快速中断；最后在 4 个 CPU
 *          上屏蔽全部定时器与邮箱中断，并注册 active IRQ 回调。
 *
 * @param[in] node "brcm,bcm2836-l1-intc" 节点
 *
 * @return 0 表示成功；域创建失败返回 VMM_ERR_FAIL，寄存器映射失败
 *         返回该错误码并回滚已创建的域
 */
static int __init bcm2836_intc_init(vmm_device_tree_node_t *node)
{
    int      rc, i;
    uint32_t irq_start = 0;

    if (vmm_device_tree_read_u32(node, "irq_start", &irq_start)) {
        irq_start = 0;
    }

    intc.domain = vmm_host_irq_domain_add(node, (int)irq_start, NR_IRQS, &bcm2836_intc_ops, NULL);

    if (!intc.domain) {
        return VMM_ERR_FAIL;
    }

    rc = vmm_device_tree_request_regmap(node, &intc.base_va, 0, "BCM2836 LOCAL INTC");

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc) {
        vmm_host_irq_domain_remove(intc.domain);
        return rc;
    }

    intc.base = (void *)intc.base_va;

    /* Setup up per-CPU interrupts */
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_CNTPSIRQ, FALSE, &bcm2836_arm_irqchip_timer);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_CNTPNSIRQ, FALSE, &bcm2836_arm_irqchip_timer);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_CNTHPIRQ, FALSE, &bcm2836_arm_irqchip_timer);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_CNTVIRQ, FALSE, &bcm2836_arm_irqchip_timer);
    /* Mailbox0 used for SMP spin loop so we don't use it for IPIs */
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_MAILBOX0, FALSE, &bcm2836_arm_irqchip_mbox);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_MAILBOX1, TRUE, &bcm2836_arm_irqchip_mbox);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_MAILBOX2, TRUE, &bcm2836_arm_irqchip_mbox);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_MAILBOX3, TRUE, &bcm2836_arm_irqchip_mbox);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_GPU_FAST, FALSE, &bcm2836_arm_irqchip_gpu);
    bcm2836_arm_irqchip_register_irq(LOCAL_IRQ_PMU_FAST, FALSE, &bcm2836_arm_irqchip_pmu);

    /* Mask timer and mailbox interrupts */
    for (i = 0; i < 4; i++) {
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, LOCAL_IRQ_CNTPSIRQ - LOCAL_IRQ_CNTPSIRQ, i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, LOCAL_IRQ_CNTPNSIRQ - LOCAL_IRQ_CNTPSIRQ, i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, LOCAL_IRQ_CNTHPIRQ - LOCAL_IRQ_CNTPSIRQ, i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_TIMER_INT_CONTROL0, LOCAL_IRQ_CNTVIRQ - LOCAL_IRQ_CNTPSIRQ, i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, (LOCAL_IRQ_MAILBOX0 - LOCAL_IRQ_MAILBOX0), i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, (LOCAL_IRQ_MAILBOX1 - LOCAL_IRQ_MAILBOX0), i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, (LOCAL_IRQ_MAILBOX2 - LOCAL_IRQ_MAILBOX0), i);
        bcm2836_arm_irqchip_mask_per_cpu_irq(LOCAL_MAILBOX_INT_CONTROL0, (LOCAL_IRQ_MAILBOX3 - LOCAL_IRQ_MAILBOX0), i);
    }

    vmm_host_irq_set_active_callback(bcm2836_intc_active_irq);

    return 0;
}

VMM_HOST_IRQ_INIT_DECLARE(bcm2836l1intc, "brcm,bcm2836-l1-intc", bcm2836_intc_init);
