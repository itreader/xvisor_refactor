/**
 * Copyright (c) 2018 Oza Pawandeep.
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
 * @file irq-sifive-plic.c
 * @author Oza Pawandeep (oza.pawandeep@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief SiFive Platform Interrupt Controller (PLIC) driver
 */

#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_per_cpu.h>
#include <vmm_resource.h>
#include <vmm_smp.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

/*
 * From the RISC-V Privlidged Spec v1.10:
 *
 * Global interrupt sources are assigned small unsigned integer identifiers,
 * beginning at the value 1.  An interrupt ID of 0 is reserved to mean no
 * interrupt.  Interrupt identifiers are also used to break ties when two or
 * more interrupt sources have the same assigned priority. Smaller values of
 * interrupt ID take precedence over larger values of interrupt ID.
 *
 * While the RISC-V supervisor spec doesn't define the maximum number of
 * devices supported by the PLIC, the largest number supported by devices
 * marked as 'riscv,plic0' (which is the only device type this driver supports,
 * and is the only extant PLIC as of now) is 1024.  As mentioned above, device
 * 0 is defined to be non-existant so this device really only supports 1023
 * devices.
 */

#define MAX_DEVICES       1024
#define MAX_CONTEXTS      15872

/*
 * The PLIC consists of memory-mapped control registers, with a memory map as
 * follows:
 *
 * base + 0x000000: Reserved (interrupt source 0 does not exist)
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
 * ...              (higher context IDs would fit here, but wouldn't fit
 *                   inside the per-context priority vector)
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

/* Each interrupt source has a priority register associated with it. */
#define PRIORITY_BASE     0
#define PRIORITY_PER_ID   4

/*
 * Each hart context has a vector of interupt enable bits associated with it.
 * There's one bit for each interrupt source.
 */
#define ENABLE_BASE       0x2000
#define ENABLE_PER_HART   0x80

/*
 * Each hart context has a set of control registers associated with it.  Right
 * now there's only two: a source priority threshold over which the hart will
 * take an interrupt, and a register to claim interrupts.
 */
#define CONTEXT_BASE      0x200000
#define CONTEXT_PER_HART  0x1000
#define CONTEXT_THRESHOLD 0
#define CONTEXT_CLAIM     4

struct plic_context {
    struct plic_hw *hw;
    int             contextid;
    uint64_t        target_hart;
    void           *reg_base;
    vmm_spinlock_t  reg_enable_lock;
    void           *reg_enable_base;
};

struct plic_hw {
    uint32_t                    ndev;
    uint32_t                    ncontexts;
    uint32_t                    ncontexts_avail;
    struct vmm_host_irq_domain *domain;
    struct plic_context        *contexts;
    physical_addr_t             reg_phys;
    physical_size_t             reg_size;
    virtual_addr_t              reg_virt;
    vmm_cpumask_t               lmask;
    void                       *reg_base;
    void                       *reg_priority_base;
};

static bool     plic_cpu_hotplug_setup_done;
static uint32_t plic_parent_irq;
static DEFINE_PER_CPU(struct plic_context *, handlers);

/**
 * @brief 在单个 PLIC 上下文上关闭某中断源
 *
 * @details 上下文的使能位图每 32 个中断占一个字，用 hw_irq_num/32 选中
 *          字、hw_irq_num%32 选中位；在 reg_enable_lock 保护下读改写，
 *          清除该位。cntx 未绑定硬件（cntx->hw 为空）时直接返回。
 *
 * @param[in] cntx PLIC 上下文
 * @param[in] hw_irq_num 硬件中断源编号
 */
static void plic_context_disable_irq(struct plic_context *cntx, int hw_irq_num)
{
    uint32_t    mask, *reg;
    irq_flags_t flags;

    if (!cntx->hw) {
        return;
    }

    reg  = cntx->reg_enable_base + (hw_irq_num / 32) * sizeof(uint32_t);
    mask = ~(1 << (hw_irq_num % 32));

    vmm_spin_lock_irq_save_lite(&cntx->reg_enable_lock, flags);
    vmm_writel(vmm_readl(reg) & mask, reg);
    vmm_spin_unlock_irq_restore_lite(&cntx->reg_enable_lock, flags);
}

/**
 * @brief 在单个 PLIC 上下文上打开某中断源
 *
 * @details 与关闭操作对称，在锁保护下把使能位图中的对应位置 1。
 *          cntx 未绑定硬件时直接返回。
 *
 * @param[in] cntx PLIC 上下文
 * @param[in] hw_irq_num 硬件中断源编号
 */
static void plic_context_enable_irq(struct plic_context *cntx, int hw_irq_num)
{
    uint32_t    bit, *reg;
    irq_flags_t flags;

    if (!cntx->hw) {
        return;
    }

    reg = cntx->reg_enable_base + (hw_irq_num / 32) * sizeof(uint32_t);
    bit = 1 << (hw_irq_num % 32);

    vmm_spin_lock_irq_save_lite(&cntx->reg_enable_lock, flags);
    vmm_writel(vmm_readl(reg) | bit, reg);
    vmm_spin_unlock_irq_restore_lite(&cntx->reg_enable_lock, flags);
}

/**
 * @brief 按给定 CPU 掩码使能 PLIC 中断
 *
 * @details 先把 mask 与“本控制器可用 CPU 且在线”的交集求出，取其中
 *          任一个 CPU 对应的上下文，然后设置该中断源的优先级为 1 并在
 *          该上下文上打开它。PLIC 的中断只对选中上下文所在 HART 生效。
 *
 * @param[in] d 主机中断描述符，chip_data 指向 plic_hw
 * @param[in] mask 允许的目标 CPU 位图
 *
 * @return 恒返回 VMM_OK
 */
static int plic_irq_enable_with_mask(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    int                  cpu;
    vmm_cpumask_t        amask;
    struct plic_context *cntx;
    struct plic_hw      *hw = vmm_host_irq_get_chip_data(d);

    vmm_cpumask_and(&amask, &hw->lmask, cpu_online_mask);
    cpu  = vmm_cpumask_any_and(mask, &amask);
    cntx = per_cpu(handlers, cpu);

    vmm_writel(1, cntx->hw->reg_priority_base + d->hw_irq_num * PRIORITY_PER_ID);
    plic_context_enable_irq(cntx, d->hw_irq_num);

    return VMM_OK;
}

/**
 * @brief 以使能回调形式打开 PLIC 中断
 *
 * @details 取该中断当前的亲和性掩码作为目标 CPU 集合，转调
 *          plic_irq_enable_with_mask。
 *
 * @param[in] d 主机中断描述符
 */
static void plic_irq_enable(vmm_host_irq_t *d)
{
    plic_irq_enable_with_mask(d, vmm_host_irq_get_affinity(d));
}

/**
 * @brief 全局关闭 PLIC 中断源
 *
 * @details 先把中断源优先级写 0，使其在任何上下文上都不会被仲裁，
 *          然后遍历所有上下文清除该源的使能位。用于亲和性变更前的
 *          彻底关闭。
 *
 * @param[in] d 主机中断描述符，chip_data 指向 plic_hw
 */
static void plic_irq_disable(vmm_host_irq_t *d)
{
    int             i;
    struct plic_hw *hw = vmm_host_irq_get_chip_data(d);

    vmm_writel(0, hw->reg_priority_base + d->hw_irq_num * PRIORITY_PER_ID);

    for (i = 0; i < hw->ncontexts; ++i) {
        plic_context_disable_irq(&hw->contexts[i], d->hw_irq_num);
    }
}

/**
 * @brief 重新设置 PLIC 中断的目标 CPU
 *
 * @details PLIC 不提供原子迁移，因此先对所有上下文关闭该中断源，再按
 *          新掩码在选中的上下文上重新使能。force 参数被忽略。
 *
 * @param[in] d 主机中断描述符
 * @param[in] mask 新的目标 CPU 位图
 * @param[in] force 是否强制设置（本实现未使用）
 *
 * @return 恒返回 VMM_OK
 */
static int plic_irq_set_affinity(vmm_host_irq_t *d, const vmm_cpumask_t *mask, bool force)
{
    /* Disable IRQ for all HARTs */
    plic_irq_disable(d);

    /* Re-enable IRQ using new affinity */
    return plic_irq_enable_with_mask(d, mask);
}

static vmm_host_irq_chip_t plic_chip = {
    .name             = "riscv-plic",
    .irq_enable       = plic_irq_enable,
    .irq_disable      = plic_irq_disable,
    .irq_set_affinity = plic_irq_set_affinity,
};

/**
 * @brief PLIC 级联中断处理函数
 *
 * @details PLIC 采用 claim/complete 协议：读 CONTEXT_CLAIM 得到中断源
 *          编号（0 表示无中断），换算为主机中断号后分发执行，再把同一
 *          编号写回该寄存器完成应答。循环处理直到 claim 读到 0，从而在
 *          一次中断中处理完所有挂起源。
 *
 * @param[in] irq 父控制器中断号（本实现未使用）
 * @param[in] dev 注册时传入的 plic_context 指针
 *
 * @return 至少处理过一个中断返回 VMM_IRQ_HANDLED，否则 VMM_IRQ_NONE
 */
static vmm_irq_return_t plic_chained_handle_irq(int irq, void *dev)
{
    int                  hw_irq_num, hirq;
    bool                 have_irq = FALSE;
    struct plic_context *cntx     = dev;

    /*
     * Handling an interrupt is a two-step process: first you claim
     * the interrupt by reading the claim register, then you complete
     * the interrupt by writing that source ID back to the same claim
     * register.  This automatically enables and disables the interrupt,
     * so there's nothing else to do.
     */
    while ((hw_irq_num = vmm_readl(cntx->reg_base + CONTEXT_CLAIM))) {
        hirq = vmm_host_irq_domain_find_mapping(cntx->hw->domain, hw_irq_num);
        vmm_host_generic_irq_exec(hirq);
        vmm_writel(hw_irq_num, cntx->reg_base + CONTEXT_CLAIM);
        have_irq = TRUE;
    }

    return (have_irq) ? VMM_IRQ_HANDLED : VMM_IRQ_NONE;
}

/**
 * @brief PLIC 中断域映射回调
 *
 * @details 为新建的主机中断绑定 plic_chip、以 plic_hw 作为 chip_data，
 *          并选择 simple 中断处理方式（该控制器自行完成 claim/complete，
 *          无需屏蔽语义）。
 *
 * @param[in] dom IRQ 域，host_data 指向 plic_hw
 * @param[in] hirq 主机中断号
 * @param[in] hw_irq_num 硬件中断源编号
 *
 * @return 恒返回 VMM_OK
 */
static int plic_irq_domain_map(struct vmm_host_irq_domain *dom, uint32_t hirq, uint32_t hw_irq_num)
{
    struct plic_hw *hw = dom->host_data;

    vmm_host_irq_set_chip(hirq, &plic_chip);
    vmm_host_irq_set_chip_data(hirq, hw);
    vmm_host_irq_set_handler(hirq, vmm_handle_simple_irq);

    return VMM_OK;
}

static struct vmm_host_irq_domain_ops plic_ops = {
    .xlate = vmm_host_irq_domain_xlate_onecell,
    .map   = plic_irq_domain_map,
};

/**
 * @brief 为单个上下文注册父中断并打开优先级门限
 *
 * @details 仅当存在父中断且上下文已绑定硬件时继续：在 plic_parent_irq
 *          上以该上下文为私有数据注册级联处理函数，注册成功后把
 *          CONTEXT_THRESHOLD 置 0，使优先级大于 0 的中断源都能触发。
 *
 * @param[in] cntx PLIC 上下文
 */
static void plic_context_init(struct plic_context *cntx)
{
    /* Check if context has parent IRQ or parent HW device */
    if (!plic_parent_irq || !cntx->hw) {
        return;
    }

    /* Register parent IRQ for this context */
    if (vmm_host_irq_register(plic_parent_irq, "riscv-plic", plic_chained_handle_irq, cntx)) {
        return;
    }

    /* HWIRQ prio must be > this to trigger an interrupt */
    vmm_writel(0, cntx->reg_base + CONTEXT_THRESHOLD);
}

/**
 * @brief CPU 上线时的 PLIC 上下文初始化
 *
 * @details 取该 CPU 的 per-CPU 上下文，若不存在或未绑定硬件则报错；
 *          否则调用 plic_context_init 完成父中断注册。
 *
 * @param[in] cpu_hotplug 热插拔通知对象（未使用）
 * @param[in] cpu 上线的 CPU 编号
 *
 * @return VMM_OK 表示成功，VMM_ERR_INVALID 表示该 CPU 无有效上下文
 */
static int plic_cpu_init(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    struct plic_context *cntx = per_cpu(handlers, cpu);

    if (!cntx || !cntx->hw) {
        vmm_lerror("plic", "No context for CPU%d\n", cpu);
        return VMM_ERR_INVALID;
    }

    plic_context_init(cntx);
    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t plic_cpu_hotplug = {
    .name    = "PLIC",
    .state   = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup = plic_cpu_init,
};

/**
 * @brief 探测并注册 SiFive PLIC 控制器
 *
 * @details 读取 "riscv,ndev" 得到中断源数量（缺省 MAX_DEVICES，并加 1
 *          以包含 0 号保留项），以节点中断条数作为上下文数量；映射
 *          寄存器后逐个上下文解析其目标 HART 与 CPU，只保留父中断为
 *          IRQ_S_EXT 的上下文，将其挂到 per-CPU handlers 并计入
 *          lmask，同时关闭该上下文上的全部中断源。随后创建以 hw 为
 *          host_data 的 IRQ 域；若当前 CPU 已有上下文则注册 CPU 热插拔
 *          通知（全局只注册一次）。
 *
 * @param[in] node "riscv,plic0" 节点
 *
 * @return VMM_OK 表示成功；内存不足、寄存器地址解析或映射失败、域
 *         创建失败、热插拔注册失败时返回相应错误码
 *
 * @note 未检查 vmm_request_mem_region 的返回值；属代码现状，本批仅
 *       登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int __init plic_init(vmm_device_tree_node_t *node)
{
    uint32_t                            cpu;
    int                                 i, rc, hw_irq_num;
    struct plic_hw                     *hw = NULL;
    struct plic_context                *cntx;
    physical_addr_t                     hart_id;
    struct vmm_device_tree_phandle_args oirq;

    /* Allocate PLIC HW */
    hw = vmm_zalloc(sizeof(*hw));

    if (!hw) {
        vmm_lerror("plic", "%s: failed to HW instance memory\n", node->name);
        return VMM_ERR_NOMEM;
    }

    /* Find number of devices */
    if (vmm_device_tree_read_u32(node, "riscv,ndev", &hw->ndev)) {
        hw->ndev = MAX_DEVICES;
    }

    hw->ndev            = hw->ndev + 1;

    /* Find number of contexts */
    hw->ncontexts       = vmm_device_tree_irq_count(node);
    hw->ncontexts_avail = 0;

    /* Allocate contexts */
    hw->contexts        = vmm_zalloc(sizeof(*hw->contexts) * hw->ncontexts);

    if (!hw->contexts) {
        vmm_lerror("plic", "%s: failed to allocate contexts memory\n", node->name);
        vmm_free(hw);
        return VMM_ERR_NOMEM;
    }

    /* Find register base and size */
    rc = vmm_device_tree_regaddr(node, &hw->reg_phys, 0);

    if (rc) {
        vmm_lerror("plic", "%s: failed to get register base\n", node->name);
        vmm_free(hw->contexts);
        vmm_free(hw);
        return rc;
    }

    hw->reg_size = CONTEXT_BASE + hw->ncontexts * CONTEXT_PER_HART;

    /* Map registers */
    vmm_request_mem_region(hw->reg_phys, hw->reg_size, "RISCV PLIC");
    hw->reg_virt = vmm_host_iomap(hw->reg_phys, hw->reg_size);

    if (!hw->reg_virt) {
        vmm_lerror("plic", "%s: failed to map registers\n", node->name);
        vmm_free(hw->contexts);
        vmm_free(hw);
        return VMM_ERR_IO;
    }

    hw->reg_base          = (void *)hw->reg_virt;
    hw->reg_priority_base = hw->reg_base + PRIORITY_BASE;

    /* Setup contexts */
    for (i = 0; i < hw->ncontexts; ++i) {
        cntx            = &hw->contexts[i];
        cntx->hw        = NULL;
        cntx->contextid = i;
        INIT_SPIN_LOCK(&cntx->reg_enable_lock);
        cntx->reg_base        = hw->reg_base + CONTEXT_BASE + CONTEXT_PER_HART * cntx->contextid;
        cntx->reg_enable_base = hw->reg_base + ENABLE_BASE + ENABLE_PER_HART * cntx->contextid;

        /* Parse interrupt entry */
        rc                    = vmm_device_tree_irq_parse_one(node, i, &oirq);

        if (rc || !oirq.np || !oirq.np->parent || !oirq.args_count) {
            vmm_lerror("plic", "%s: failed to parse irq for context=%d\n", node->name, i);
            continue;
        }

        /* Find target HART id */
        rc = vmm_device_tree_regaddr(oirq.np->parent, &hart_id, 0);
        vmm_device_tree_dref_node(oirq.np);

        if (rc) {
            vmm_lerror(
                "plic",
                "%s: failed to get target hart "
                "for context=%d\n",
                node->name, i);
            continue;
        }

        cntx->target_hart = hart_id;

        /* Find target CPU id */
        rc                = vmm_smp_map_cpuid(hart_id, &cpu);

        if (rc) {
            vmm_lerror(
                "plic",
                "%s: failed to get target CPU "
                "for context=%d\n",
                node->name, i);
            continue;
        }

        /* Check parent Hardware IRQ number */
        if (oirq.args[0] != IRQ_S_EXT) {
            continue;
        }

        cntx->hw = hw;

        /* Map parent IRQ if not available */
        if (!plic_parent_irq) {
            plic_parent_irq = vmm_device_tree_irq_parse_map(node, i);
        }

        /* Update per-CPU handler pointer */
        per_cpu(handlers, cpu) = cntx;
        vmm_cpumask_set_cpu(cpu, &hw->lmask);

        /* Disable all interrupts */
        for (hw_irq_num = 1; hw_irq_num <= cntx->hw->ndev; ++hw_irq_num) {
            plic_context_disable_irq(cntx, hw_irq_num);
        }

        hw->ncontexts_avail++;
    }

    /* Create IRQ domain */
    hw->domain = vmm_host_irq_domain_add(node, -1, hw->ndev, &plic_ops, hw);

    if (!hw->domain) {
        vmm_lerror("plic", "%s: failed to add irq_domain\n", node->name);
        vmm_host_iounmap(hw->reg_virt);
        vmm_free(hw->contexts);
        vmm_free(hw);
        return VMM_ERR_FAIL;
    }

    /* Setup CPU hotplug notifier */
    if (this_cpu(handlers) && !plic_cpu_hotplug_setup_done) {
        rc = vmm_cpu_hotplug_register(&plic_cpu_hotplug, TRUE);

        if (rc) {
            vmm_lerror("plic", "%s: failed to setup cpu_hotplug\n", node->name);
            vmm_host_irq_domain_remove(hw->domain);
            vmm_host_iounmap(hw->reg_virt);
            vmm_free(hw->contexts);
            vmm_free(hw);
            return rc;
        }

        plic_cpu_hotplug_setup_done = TRUE;
    }

    /* Print details */
    vmm_init_printf("plic: %s: devices=%d contexts=%d/%d\n", node->name, hw->ndev, hw->ncontexts_avail, hw->ncontexts);

    return VMM_OK;
}

VMM_HOST_IRQ_INIT_DECLARE(riscvplic, "riscv,plic0", plic_init);
