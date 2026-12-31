/**
 * Copyright (c) 2016 Anup Patel.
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
 * @file irq-gic-v3.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic Interrupt Controller version 3 implementation
 *
 * The source has been largely adapted from Linux
 * drivers/irqchip/irq-gic-v3.c
 *
 * Copyright (C) 2013, 2014 ARM Limited, All Rights Reserved.
 * Author: Marc Zyngier <marc.zyngier@arm.com>
 *
 * The original code is licensed under the GPL.
 */

#include <arch_gicv3.h>
#include <drv/irqchip/arm-gic-v3.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_cpumask.h>
#include <vmm_delay.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_macros.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

struct rdists {
    struct {
        void           *rd_base;
        void           *pend_page;
        physical_addr_t phys_base;
    } rdist[CONFIG_CPU_COUNT];

    void    *prop_page;
    int      id_bits;
    uint64_t flags;
};

struct redist_region {
    char            name[16];
    void           *redist_base;
    physical_addr_t phys_base;
    bool            single_redist;
};

struct gic_chip_data {
    vmm_device_tree_node_t     *node;
    uint32_t                    irq_nr;
    uint32_t                    domain_irq_nr;
    void                       *dist_base;
    struct redist_region       *redist_regions;
    uint32_t                    nr_redist_regions;
    uint64_t                    redist_stride;
    struct rdists               rdists;
    struct vmm_host_irq_domain *domain;
};

static struct gic_chip_data gic_data;
static bool                 supports_deactivate = TRUE;

#define gic_writel(val, addr)     vmm_writel_relaxed((val), (void *)(addr))
#define gic_readl(addr)           vmm_readl_relaxed((void *)(addr))

#define gic_data_rdist()          (&gic_data.rdists.rdist[vmm_smp_processor_id()])
#define gic_data_rdist_rd_base()  (gic_data_rdist()->rd_base)
#define gic_data_rdist_sgi_base() (gic_data_rdist_rd_base() + 0x10000)

/* Our default, arbitrary priority value. Linux only uses one anyway. */
#define DEFAULT_PMR_VALUE         0xf0

/**
 * @brief 微秒级延时
 * @details 定时器子系统已启动时直接调用 vmm_udelay；否则退化为按循环
 *          次数估算的空转延时，每微秒执行约 1000 次空循环。
 * @param[in] usecs 需要延时的微秒数
 * @return 无
 */
static void gic_udelay(uint64_t usecs)
{
    uint32_t i;

    if (vmm_timer_started()) {
        vmm_udelay(usecs);
    } else {
        while (usecs--) {
            for (i = 0; i < 1000; i++) {
            }
        }
    }
}

/**
 * @brief 使能系统寄存器接口（SRE）
 * @details 读取 ICC_SRE_EL2，若 SRE 位已置位则直接返回真。否则置位 SRE、
 *          清除 ENABLE 位后写回并重新读取，以确认 SRE 是否生效。
 * @return 真表示系统寄存器接口可用，假表示在 EL2 被禁用
 */
static inline bool gic_enable_sre(void)
{
    uint32_t val;

    val = arch_gic_read_sre();

    if (val & ICC_SRE_EL2_SRE) {
        return TRUE;
    }

    val |= ICC_SRE_EL2_SRE;
    val &= ~ICC_SRE_EL2_ENABLE;
    arch_gic_write_sre(val);
    val = arch_gic_read_sre();

    return !!(val & ICC_SRE_EL2_SRE);
}

/**
 * @brief 取得主机中断对应的硬件中断号
 * @details 直接返回中断描述中的 hw_irq_num 字段。
 * @param[in] d 主机中断描述
 * @return 硬件中断号
 */
static inline uint32_t gic_irq(vmm_host_irq_t *d)
{
    return d->hw_irq_num;
}

/**
 * @brief 判断硬件中断号是否落在重分发器范围内
 * @details GICv3 中 SGI（0 到 15）与 PPI（16 到 31）由各 CPU 的重分发器
 *          管理，中断号小于 32 即属于该范围。
 * @param[in] d 主机中断描述
 * @return 1 表示属于 SGI 或 PPI，0 表示属于 SPI
 */
static inline int gic_irq_in_rdist(vmm_host_irq_t *d)
{
    return gic_irq(d) < 32;
}

/**
 * @brief 取得硬件中断对应的寄存器基址
 * @details SGI 与 PPI 返回当前 CPU 的 SGI 基址；中断号不超过 1023 的 SPI
 *          返回分发器基址；更大的中断号（如 LPI）返回 NULL。
 * @param[in] d 主机中断描述
 * @return 寄存器基址，无法对应时返回 NULL
 */
static inline void *gic_dist_base(vmm_host_irq_t *d)
{
    if (gic_irq_in_rdist(d)) { /* SGI+PPI -> SGI_base for this CPU */
        return gic_data_rdist_sgi_base();
    }

    if (d->hw_irq_num <= 1023) { /* SPI -> dist_base */
        return gic_data.dist_base;
    }

    return NULL;
}

/**
 * @brief 等待某组 GIC 寄存器的挂起写操作完成
 * @details 轮询 GICD_CTLR 的 RWP 位，最多 1000000 次、每次间隔 1 us
 *          （约 1 秒），超时打印告警后返回。
 * @param[in] base 要等待的寄存器组基址，分发器或重分发器
 * @return 无
 */
static void gic_do_wait_for_rwp(void *base)
{
    uint32_t count = 1000000; /* 1s! */

    while (gic_readl(base + GICD_CTLR) & GICD_CTLR_RWP) {
        count--;

        if (!count) {
            vmm_printf("GICv3: RWP timeout, gone fishing\n");
            return;
        }

        gic_udelay(1);
    };
}

/**
 * @brief 等待分发器写操作完成
 * @details 以全局分发器基址调用 gic_do_wait_for_rwp。
 * @return 无
 */
static void gic_dist_wait_for_rwp(void)
{
    gic_do_wait_for_rwp(gic_data.dist_base);
}

/**
 * @brief 等待当前 CPU 重分发器写操作完成
 * @details 以当前 CPU 的重分发器基址调用 gic_do_wait_for_rwp。
 * @return 无
 */
static void gic_redist_wait_for_rwp(void)
{
    gic_do_wait_for_rwp(gic_data_rdist_rd_base());
}

#if 0 /* TODO: */
#ifdef CONFIG_ARM64
static bool is_cavium_thunderx = FALSE;

/**
 * @brief 读取中断确认寄存器（Cavium 变体）
 * @details 根据 is_cavium_thunderx 标志选择 Cavium ThunderX 专用的
 *          ICC_IAR1_EL1 读取方式或通用方式。该函数位于条件编译块中，
 *          当前未被编译。
 * @return 中断确认值
 */
static uint64_t gic_read_iar(void)
{
    if (unlikely(&is_cavium_thunderx))
        return arch_gic_read_iar_cavium_thunderx();
    else
        return arch_gic_read_iar();
}
#endif
#endif

/**
 * @brief 读取中断确认寄存器
 * @details 直接返回架构相关的 ICC_IAR1_EL1 读取结果，其中包含当前待处理
 *          的最高优先级中断号。
 * @return 中断确认值
 */
static uint64_t gic_read_iar(void)
{
    return arch_gic_read_iar();
}

/**
 * @brief 唤醒或挂起当前 CPU 的重分发器
 * @details 读改写 GICR_WAKER：使能时清除 ProcessorSleep 位，否则置位。
 *          挂起时若回读发现 ProcessorSleep 未被置位，说明该重分发器不
 *          支持电源管理，直接返回。随后最多轮询 1000000 次、每次 1 us，
 *          等待 ChildrenAsleep 位与目标状态一致。
 * @param[in] enable 非 0 表示唤醒，0 表示挂起
 * @return 无
 * @note 循环使用后置自减，超时退出后 count 已回绕为全 1，导致超时告警
 *       永远不会打印，属代码现状，本批仅登记不改。
 */
static void gic_enable_redist(bool enable)
{
    void    *rbase;
    uint32_t count = 1000000; /* 1s! */
    uint32_t val;

    rbase = gic_data_rdist_rd_base();

    val   = gic_readl(rbase + GICR_WAKER);

    if (enable) {
        /* Wake up this CPU redistributor */
        val &= ~GICR_WAKER_ProcessorSleep;
    } else {
        val |= GICR_WAKER_ProcessorSleep;
    }

    gic_writel(val, rbase + GICR_WAKER);

    if (!enable) { /* Check that GICR_WAKER is writeable */
        val = gic_readl(rbase + GICR_WAKER);

        if (!(val & GICR_WAKER_ProcessorSleep)) {
            return; /* No PM support in this redistributor */
        }
    }

    while (count--) {
        val = gic_readl(rbase + GICR_WAKER);

        if (enable ^ (bool)(val & GICR_WAKER_ChildrenAsleep)) {
            break;
        }

        gic_udelay(1);
    };

    if (!count) {
        vmm_printf("GICv3: redistributor failed to %s...\n", enable ? "wakeup" : "sleep");
    }
}

/**
 * @brief 读取某个中断在指定寄存器组中的状态位
 * @details 依据中断号选择当前 CPU 的 SGI 基址或分发器基址，按中断号
 *          计算寄存器偏移（每 32 个中断一个字）与位掩码，返回该位是否
 *          置位。offset 为 GICD_ISPENDR、GICD_ISACTIVER 等寄存器偏移。
 * @param[in] d 主机中断描述
 * @param[in] offset 寄存器组相对基址的偏移
 * @return 1 表示对应位为 1，0 表示对应位为 0
 */
static int gic_peek_irq(vmm_host_irq_t *d, uint32_t offset)
{
    uint32_t mask = 1 << (gic_irq(d) % 32);
    void    *base;

    if (gic_irq_in_rdist(d)) {
        base = gic_data_rdist_sgi_base();
    } else {
        base = gic_data.dist_base;
    }

    return !!(gic_readl(base + offset + (gic_irq(d) / 32) * 4) & mask);
}

/**
 * @brief 向某个中断在指定寄存器组中写 1
 * @details 依据中断号选择 SGI 基址或分发器基址，按中断号计算偏移与位
 *          掩码后写入，并调用对应的 RWP 等待函数确保写操作生效。适用于
 *          使能、禁用、置位挂起、激活等“写 1 生效”的寄存器。
 * @param[in] d 主机中断描述
 * @param[in] offset 寄存器组相对基址的偏移
 * @return 无
 */
static void gic_poke_irq(vmm_host_irq_t *d, uint32_t offset)
{
    uint32_t mask = 1 << (gic_irq(d) % 32);
    void (*rwp_wait)(void);
    void *base;

    if (gic_irq_in_rdist(d)) {
        base     = gic_data_rdist_sgi_base();
        rwp_wait = gic_redist_wait_for_rwp;
    } else {
        base     = gic_data.dist_base;
        rwp_wait = gic_dist_wait_for_rwp;
    }

    gic_writel(mask, base + offset + (gic_irq(d) / 32) * 4);
    rwp_wait();
}

/**
 * @brief 屏蔽一个主机中断
 * @details 向 GICD_ICENABLER 写 1 关闭该中断。若该中断已被路由给客户机，
 *          还向 GICD_ICACTIVER 写 1 将其去激活，避免客户机终止后中断
 *          停留在激活状态而无法再次触发。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void gic_mask_irq(vmm_host_irq_t *d)
{
    gic_poke_irq(d, GICD_ICENABLER);

    /*
     * When masking a forwarded interrupt, make sure it is
     * deactivated as well.
     *
     * This ensures that an interrupt that is getting
     * disabled/masked will not get "stuck", because there is
     * noone to deactivate it (guest is being terminated).
     */
    if (vmm_host_irq_is_routed(d)) {
        gic_poke_irq(d, GICD_ICACTIVER);
    }
}

/**
 * @brief 解除一个主机中断的屏蔽
 * @details 向 GICD_ISENABLER 写 1 使能该中断并等待 RWP 完成。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void gic_unmask_irq(vmm_host_irq_t *d)
{
    gic_poke_irq(d, GICD_ISENABLER);
}

/**
 * @brief 设置被路由中断的挂起、激活与屏蔽状态
 * @details 中断号不小于 8192 时（LPI）直接返回，仅处理 PPI 与 SPI。
 *          按 mask 逐项处理：挂起状态写 GICD_ISPENDR 或 GICD_ICPENDR；
 *          激活状态写 GICD_ISACTIVER 或 GICD_ICACTIVER；屏蔽状态写
 *          GICD_ICENABLER 或 GICD_ISENABLER。
 * @param[in] d 主机中断描述
 * @param[in] val 目标状态位集合，对应位为 1 表示置位
 * @param[in] mask 需要修改的状态位集合
 * @return 无
 */
static void gic_irq_set_routed_state(vmm_host_irq_t *d, uint32_t val, uint32_t mask)
{
    if (gic_irq(d) >= 8192) { /* PPI/SPI only */
        return;
    }

    if (mask & VMM_ROUTED_IRQ_STATE_PENDING) {
        gic_poke_irq(d, (val & VMM_ROUTED_IRQ_STATE_PENDING) ? GICD_ISPENDR : GICD_ICPENDR);
    }

    if (mask & VMM_ROUTED_IRQ_STATE_ACTIVE) {
        gic_poke_irq(d, (val & VMM_ROUTED_IRQ_STATE_ACTIVE) ? GICD_ISACTIVER : GICD_ICACTIVER);
    }

    if (mask & VMM_ROUTED_IRQ_STATE_MASKED) {
        gic_poke_irq(d, (val & VMM_ROUTED_IRQ_STATE_MASKED) ? GICD_ICENABLER : GICD_ISENABLER);
    }
}

/**
 * @brief 读取被路由中断的挂起、激活与屏蔽状态
 * @details 中断号不小于 8192 时返回 0。按 mask 查询：GICD_ISPENDR 对应
 *          挂起位、GICD_ISACTIVER 对应激活位、GICD_ISENABLER 取反对应
 *          屏蔽位，命中的状态位被置入返回值。
 * @param[in] d 主机中断描述
 * @param[in] mask 需要查询的状态位集合
 * @return 由 VMM_ROUTED_IRQ_STATE_* 位组合而成的状态值
 */
static uint32_t gic_irq_get_routed_state(vmm_host_irq_t *d, uint32_t mask)
{
    uint32_t val = 0;

    if (gic_irq(d) >= 8192) { /* PPI/SPI only */
        return 0x0;
    }

    if ((mask & VMM_ROUTED_IRQ_STATE_PENDING) && gic_peek_irq(d, GICD_ISPENDR)) {
        val |= VMM_ROUTED_IRQ_STATE_PENDING;
    }

    if ((mask & VMM_ROUTED_IRQ_STATE_ACTIVE) && gic_peek_irq(d, GICD_ISACTIVER)) {
        val |= VMM_ROUTED_IRQ_STATE_ACTIVE;
    }

    if ((mask & VMM_ROUTED_IRQ_STATE_MASKED) && !gic_peek_irq(d, GICD_ISENABLER)) {
        val |= VMM_ROUTED_IRQ_STATE_MASKED;
    }

    return val;
}

/**
 * @brief 取得当前待处理的硬件中断对应的主机中断号
 * @details 读取 ICC_IAR1_EL1；若为伪中断则返回 UINT_MAX。否则用硬件中断
 *          号在 GICv3 域中查找映射，得到主机中断号。
 * @param[in] cpu_irq_nr 每个 CPU 的中断数量，本实现未使用
 * @param[in] prev_irq 上一次处理的中断号，本实现未使用
 * @return 主机中断号，无中断时返回 UINT_MAX
 */
static uint32_t gic_active_irq(uint32_t cpu_irq_nr, uint32_t prev_irq)
{
    uint32_t irqnr = gic_read_iar();

    if (irqnr == ICC_IAR1_EL1_SPURIOUS) {
        return UINT_MAX;
    }

    return vmm_host_irq_domain_find_mapping(gic_data.domain, irqnr);
}

/**
 * @brief 结束一个主机中断
 * @details 先向 ICC_EOIR1_EL1 写入中断号完成优先级下降。对于 LPI 或已
 *          路由给客户机的中断直接返回，因为无需（或不能）由宿主再次
 *          去激活；其余情况再向 ICC_DIR_EL1 写入中断号完成去激活。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void gic_eoi_irq(vmm_host_irq_t *d)
{
    arch_gic_write_eoir(gic_irq(d));

    /*
     * No need to deactivate an LPI, or an interrupt that
     * is is getting forwarded to a vcpu.
     */
    if (gic_irq(d) >= 8192 || vmm_host_irq_is_routed(d)) {
        return;
    }

    arch_gic_write_dir(gic_irq(d));
}

/**
 * @brief 配置一个中断的触发类型
 * @details 每个中断在 GICD_ICFGR 中占 2 位，据此计算掩码与偏移。读取原值
 *          后：电平类型清除该位，双边沿类型置位该位。配置未变化时直接
 *          返回。写回后回读校验，不一致时对 SPI 告警并返回
 *          VMM_ERR_INVALID，对 PPI 仅打印提示。最后调用 sync_access
 *          等待写操作生效。
 * @param[in] irq 硬件中断号
 * @param[in] type 中断触发类型标志
 * @param[in] base 配置寄存器组基址
 * @param[in] sync_access 可选的同步回调，NULL 表示不调用
 * @return VMM_OK 表示成功，SPI 配置写入失败时返回 VMM_ERR_INVALID
 */
static int gic_configure_irq(uint32_t irq, uint32_t type, void *base, void (*sync_access)(void))
{
    uint32_t confmask = 0x2 << ((irq % 16) * 2);
    uint32_t confoff  = (irq / 16) * 4;
    uint32_t val, oldval;
    int      ret = 0;

    /*
     * Read current configuration register, and insert the config
     * for "irq", depending on "type".
     */
    val = oldval = gic_readl(base + GICD_ICFGR + confoff);

    if (type & VMM_IRQ_TYPE_LEVEL_MASK) {
        val &= ~confmask;
    } else if (type & VMM_IRQ_TYPE_EDGE_BOTH) {
        val |= confmask;
    }

    /* If the current configuration is the same, then we are done */
    if (val == oldval) {
        return 0;
    }

    /*
     * Write back the new configuration, and possibly re-enable
     * the interrupt. If we fail to write a new configuration for
     * an SPI then WARN and return an error. If we fail to write the
     * configuration for a PPI this is most likely because the GIC
     * does not allow us to set the configuration or we are in a
     * non-secure mode, and hence it may not be catastrophic.
     */
    gic_writel(val, base + GICD_ICFGR + confoff);

    if (gic_readl(base + GICD_ICFGR + confoff) != val) {
        if (WARN_ON(irq >= 32)) {
            ret = VMM_ERR_INVALID;
        } else {
            vmm_printf(
                "GICv3: PPI%d is secure or "
                "misconfigured\n",
                irq - 16);
        }
    }

    if (sync_access) {
        sync_access();
    }

    return ret;
}

/**
 * @brief 设置主机中断的触发类型
 * @details 中断号小于 16 的 SGI 配置不可修改，返回 VMM_ERR_INVALID；中断号
 *          不小于 32 的 SPI 只接受高电平触发或上升沿触发。其余情况按
 *          中断归属选择 SGI 基址或分发器基址及相应 RWP 回调，交由
 *          gic_configure_irq 完成写入。
 * @param[in] d 主机中断描述
 * @param[in] type 目标触发类型
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_INVALID
 */
static int gic_set_type(vmm_host_irq_t *d, uint32_t type)
{
    uint32_t irq = gic_irq(d);
    void (*rwp_wait)(void);
    void *base;

    /* Interrupt configuration for SGIs can't be changed */
    if (irq < 16) {
        return VMM_ERR_INVALID;
    }

    if (irq >= 32 && type != VMM_IRQ_TYPE_LEVEL_HIGH && type != VMM_IRQ_TYPE_EDGE_RISING) {
        return VMM_ERR_INVALID;
    }

    if (gic_irq_in_rdist(d)) {
        base     = gic_data_rdist_sgi_base();
        rwp_wait = gic_redist_wait_for_rwp;
    } else {
        base     = gic_data.dist_base;
        rwp_wait = gic_dist_wait_for_rwp;
    }

    return gic_configure_irq(irq, type, base, rwp_wait);
}

/**
 * @brief 把 MPIDR 转换为 GIC 路由使用的亲和性格式
 * @details 取出 MPIDR 的四个亲和性层级，按 Aff3 位于 bit39:32、Aff2 位于
 *          bit23:16、Aff1 位于 bit15:8、Aff0 位于 bit7:0 的位置拼接。
 * @param[in] mpidr 目标 CPU 的 MPIDR 值
 * @return GIC 亲和性格式的路由值
 */
static uint64_t gic_mpidr_to_affinity(uint64_t mpidr)
{
    uint64_t aff;

    aff =
        ((uint64_t)MPIDR_AFFINITY_LEVEL(mpidr, 3) << 32 | MPIDR_AFFINITY_LEVEL(mpidr, 2) << 16 | MPIDR_AFFINITY_LEVEL(mpidr, 1) << 8 |
         MPIDR_AFFINITY_LEVEL(mpidr, 0));

    return aff;
}

#ifdef CONFIG_SMP

/**
 * @brief 计算同一簇内可接收 SGI 的 CPU 位图
 * @details 从 base_cpu 开始，在 mask 中顺序遍历 CPU：把每个 CPU 的 Aff0
 *          （低 4 位）置入目标位图；若 Aff0 超过 15 则告警并结束；遇到
 *          不同簇的 CPU 时把遍历位置回退一并将该 CPU 作为下一次调用的
 *          起点。结束时通过 base_cpu 返回遍历停止位置。
 * @param[in,out] base_cpu 起始 CPU 号，返回时更新为停止位置
 * @param[in] mask 允许接收中断的 CPU 掩码
 * @param[in] cluster_id 目标簇标识（MPIDR 去掉低 8 位）
 * @return 簇内目标 CPU 的 16 位位图
 */
static uint16_t gic_compute_target_list(int *base_cpu, const vmm_cpumask_t *mask, uint64_t cluster_id)
{
    int      rc, cpu = *base_cpu;
    uint64_t mpidr;
    uint16_t tlist = 0;

    rc             = vmm_smp_map_hwid(cpu, &mpidr);
    BUG_ON(rc);

    while (cpu < vmm_cpu_count) {
        /*
         * If we ever get a cluster of more than 16 CPUs, just
         * scream and skip that CPU.
         */
        if (WARN_ON((mpidr & 0xff) >= 16)) {
            goto out;
        }

        tlist |= 1 << (mpidr & 0xf);

        cpu = vmm_cpumask_next(cpu, mask);

        if (cpu >= vmm_cpu_count) {
            goto out;
        }

        rc = vmm_smp_map_hwid(cpu, &mpidr);
        BUG_ON(rc);

        if (cluster_id != (mpidr & ~0xffUL)) {
            cpu--;
            goto out;
        }
    }

out:
    *base_cpu = cpu;
    return tlist;
}

#define MPIDR_TO_SGI_AFFINITY(cluster_id, level) (MPIDR_AFFINITY_LEVEL(cluster_id, level) << ICC_SGI1R_AFFINITY_##level##_SHIFT)

/**
 * @brief 向指定簇与目标列表发送 SGI
 * @details 按 ICC_SGI1R 的字段布局组装路由值：三个高层亲和性字段、SGI
 *          编号与 16 位目标列表，然后写入 ICC_SGI1R_EL1。
 * @param[in] cluster_id 目标簇标识
 * @param[in] tlist 簇内目标 CPU 位图
 * @param[in] irq SGI 编号，取值 0 到 15
 * @return 无
 */
static void gic_send_sgi(uint64_t cluster_id, uint16_t tlist, uint32_t irq)
{
    uint64_t val;

    val =
        (MPIDR_TO_SGI_AFFINITY(cluster_id, 3) | MPIDR_TO_SGI_AFFINITY(cluster_id, 2) | irq << ICC_SGI1R_SGI_ID_SHIFT |
         MPIDR_TO_SGI_AFFINITY(cluster_id, 1) | tlist << ICC_SGI1R_TARGET_LIST_SHIFT);

    arch_gic_write_sgi1r(val);
}

/**
 * @brief 向一组 CPU 发送核间中断
 * @details 中断号不小于 16 时告警并返回（只有 SGI 可用于 IPI）。发送前
 *          执行写内存屏障，保证此前的普通内存写入对其他 CPU 可见。随后
 *          按 CPU 掩码遍历：取得各 CPU 的 MPIDR 与簇标识，调用
 *          gic_compute_target_list 归并同簇 CPU，再逐簇调用 gic_send_sgi。
 * @param[in] d 主机中断描述，hw_irq_num 即 SGI 编号
 * @param[in] mask 目标 CPU 掩码
 * @return 无
 */
static void gic_raise(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    int      rc, cpu;
    uint64_t mpidr;
    uint32_t irq = d->hw_irq_num;

    if (WARN_ON(irq >= 16)) {
        return;
    }

    /*
     * Ensure that stores to Normal memory are visible to the
     * other CPUs before issuing the IPI.
     */
    arch_smp_wmb();

    for_each_cpu(cpu, mask)
    {
        uint64_t cluster_id;
        uint16_t tlist;

        rc = vmm_smp_map_hwid(cpu, &mpidr);
        BUG_ON(rc);

        cluster_id = mpidr & ~0xffUL;
        tlist      = gic_compute_target_list(&cpu, mask, cluster_id);
        gic_send_sgi(cluster_id, tlist, irq);
    }
}

/**
 * @brief 设置中断的目标 CPU
 * @details 从 mask_val 与在线 CPU 掩码的交集中任取一个 CPU，取得其 MPIDR；
 *          SGI 与 PPI 由重分发器固定归属，返回 VMM_ERR_INVALID。若中断
 *          当前处于使能状态则先屏蔽，随后向 GICD_IROUTER 对应项写入由
 *          MPIDR 转换得到的亲和性值；原本使能的中断再重新使能，否则
 *          等待分发器写操作完成。
 * @param[in] d 主机中断描述
 * @param[in] mask_val 允许的目标 CPU 掩码
 * @param[in] force 是否强制迁移，本实现未使用
 * @return VMM_OK 表示成功，否则返回错误码
 */
static int gic_set_affinity(vmm_host_irq_t *d, const vmm_cpumask_t *mask_val, bool force)
{
    uint64_t val;
    void    *reg;
    int      rc, enabled;
    uint64_t mpidr;
    uint32_t cpu = vmm_cpumask_any_and(mask_val, cpu_online_mask);

    rc           = vmm_smp_map_hwid(cpu, &mpidr);

    if (rc) {
        return rc;
    }

    if (gic_irq_in_rdist(d)) {
        return VMM_ERR_INVALID;
    }

    /* If interrupt was enabled, disable it first */
    enabled = gic_peek_irq(d, GICD_ISENABLER);

    if (enabled) {
        gic_mask_irq(d);
    }

    reg = gic_dist_base(d) + GICD_IROUTER + (gic_irq(d) * 8);
    val = gic_mpidr_to_affinity(mpidr);

    arch_gic_write_irouter(val, reg);

    /*
     * If the interrupt was enabled, enabled it again. Otherwise,
     * just wait for the distributor to have digested our changes.
     */
    if (enabled) {
        gic_unmask_irq(d);
    } else {
        gic_dist_wait_for_rwp();
    }

    return 0;
}

#endif

static vmm_host_irq_chip_t gic_chip = {
    .name         = "GICv3",
    .irq_mask     = gic_mask_irq,
    .irq_unmask   = gic_unmask_irq,
    .irq_eoi      = gic_eoi_irq,
    .irq_set_type = gic_set_type,
#ifdef CONFIG_SMP
    .irq_set_affinity = gic_set_affinity,
    .irq_raise        = gic_raise,
#endif
    .irq_get_routed_state = gic_irq_get_routed_state,
    .irq_set_routed_state = gic_irq_set_routed_state,
};

/**
 * @brief 配置分发器中所有 SPI 的默认属性
 * @details 对中断号 32 到 gic_irqs 的每个 SPI：把 GICD_ICFGR 中对应项设为
 *          低电平触发，把 GICD_IPRIORITYR 中的优先级设为默认值，并向
 *          GICD_ICACTIVER 与 GICD_ICENABLER 写 1 完成去激活与禁用。
 *          SGI 与 PPI 位于重分发器，此处不处理。最后调用 sync_access。
 * @param[in] base 分发器基址
 * @param[in] gic_irqs 控制器支持的中断总数
 * @param[in] sync_access 可选的同步回调，NULL 表示不调用
 * @return 无
 */
static void gic_dist_config(void *base, int gic_irqs, void (*sync_access)(void))
{
    uint32_t i;

    /*
     * Set all global interrupts to be level triggered, active low.
     */
    for (i = 32; i < gic_irqs; i += 16) {
        gic_writel(GICD_INT_ACTLOW_LVLTRIG, base + GICD_ICFGR + i / 4);
    }

    /*
     * Set priority on all global interrupts.
     */
    for (i = 32; i < gic_irqs; i += 4) {
        gic_writel(GICD_INT_DEF_PRI_X4, base + GICD_IPRIORITYR + i);
    }

    /*
     * Deactivate and disable all SPIs. Leave the PPI and SGIs
     * alone as they are in the redistributor registers on GICv3.
     */
    for (i = 32; i < gic_irqs; i += 32) {
        gic_writel(GICD_INT_EN_CLR_X32, base + GICD_ICACTIVER + i / 8);
        gic_writel(GICD_INT_EN_CLR_X32, base + GICD_ICENABLER + i / 8);
    }

    if (sync_access) {
        sync_access();
    }
}

/**
 * @brief 初始化 GICv3 分发器与主机中断子系统
 * @details 先关闭分发器并等待 RWP；把全部 SPI 设为非安全 Group-1，调用
 *          gic_dist_config 配置默认属性。随后为域内每个中断创建映射、
 *          绑定 gic_chip 与芯片数据：SGI 与 PPI 使用每 CPU 中断处理流程，
 *          其中 SGI 还被标记为 IPI，二者均标记为每 CPU 中断；SPI 使用
 *          fast EOI 处理流程。接着以 ARE 与 Group-1 使能分发器，并把
 *          所有 SPI 路由到启动 CPU。
 * @return 无
 */
static void __init gic_dist_init(void)
{
    int      rc, hirq;
    uint64_t affinity;
    uint32_t i;
    uint64_t mpidr;
    void    *base = gic_data.dist_base;

    /* Disable the distributor */
    gic_writel(0, base + GICD_CTLR);
    gic_dist_wait_for_rwp();

    /*
     * Configure SPIs as non-secure Group-1. This will only matter
     * if the GIC only has a single security state. This will not
     * do the right thing if the kernel is running in secure mode,
     * but that's not the intended use case anyway.
     */
    for (i = 32; i < gic_data.irq_nr; i += 32) {
        gic_writel(~0, base + GICD_IGROUPR + i / 8);
    }

    gic_dist_config(base, gic_data.irq_nr, gic_dist_wait_for_rwp);

    /*
     * Setup the Host IRQ subsystem.
     * Note: We handle all interrupts including SGIs and PPIs via C code.
     */
    for (i = 0; i < gic_data.domain_irq_nr; i++) {
        hirq = vmm_host_irq_domain_create_mapping(gic_data.domain, i);
        BUG_ON(hirq < 0);
        vmm_host_irq_set_chip(hirq, &gic_chip);
        vmm_host_irq_set_chip_data(hirq, &gic_data);

        if (hirq < 32) {
            vmm_host_irq_set_handler(hirq, vmm_handle_per_cpu_irq);

            if (hirq < 16) {
                /* Mark SGIs as IPIs */
                vmm_host_irq_mark_ipi(hirq);
            }

            /* Mark SGIs and PPIs as per-CPU IRQs */
            vmm_host_irq_mark_per_cpu(hirq);
        } else {
            vmm_host_irq_set_handler(hirq, vmm_handle_fast_eoi);
        }
    }

    /* Enable distributor with ARE, Group1 */
    gic_writel(GICD_CTLR_ARE_NS | GICD_CTLR_ENABLE_G1A | GICD_CTLR_ENABLE_G1, base + GICD_CTLR);

    /* Get MPIDR */
    rc = vmm_smp_map_hwid(vmm_smp_processor_id(), &mpidr);
    BUG_ON(rc);

    /*
     * Set all global interrupts to the boot CPU only. ARE must be
     * enabled.
     */
    affinity = mpidr;
    affinity = gic_mpidr_to_affinity(affinity);

    for (i = 32; i < gic_data.irq_nr; i++) {
        arch_gic_write_irouter(affinity, base + GICD_IROUTER + i * 8);
    }
}

/**
 * @brief 为当前 CPU 找到并记录其重分发器
 * @details 读取当前 CPU 的 MPIDR 并压缩为 32 位亲和性值；遍历各重分发器
 *          区域，先用 GICR_PIDR2 校验架构版本，再按区域是否单重分发器、
 *          是否配置步长或按 VLPIS 情况跳转页面，逐个读取 GICR_TYPER 与
 *          亲和性比对。匹配后记录虚拟基址与物理基址并返回成功；遍历完
 *          仍未找到则打印错误并返回 VMM_ERR_NODEV。
 * @return VMM_OK 表示找到重分发器，否则返回错误码
 */
static int gic_populate_rdist(void)
{
    int      i, rc;
    uint32_t aff, cpu;
    uint64_t typer;
    uint64_t mpidr;

    cpu = vmm_smp_processor_id();
    rc  = vmm_smp_map_hwid(cpu, &mpidr);

    if (rc) {
        return rc;
    }

    /*
     * Convert affinity to a 32bit value that can be matched to
     * GICR_TYPER bits [63:32].
     */
    aff =
        (MPIDR_AFFINITY_LEVEL(mpidr, 3) << 24 | MPIDR_AFFINITY_LEVEL(mpidr, 2) << 16 | MPIDR_AFFINITY_LEVEL(mpidr, 1) << 8 |
         MPIDR_AFFINITY_LEVEL(mpidr, 0));

    for (i = 0; i < gic_data.nr_redist_regions; i++) {
        void    *ptr = gic_data.redist_regions[i].redist_base;
        uint32_t reg;

        reg = gic_readl(ptr + GICR_PIDR2) & GIC_PIDR2_ARCH_MASK;

        if (reg != GIC_PIDR2_ARCH_GICv3 && reg != GIC_PIDR2_ARCH_GICv4) { /* We're in trouble... */
            vmm_printf(
                "CPU%d: GICv3: No redistributor "
                "present @%p\n",
                cpu, ptr);
            break;
        }

        do {
            typer = arch_gic_read_typer(ptr + GICR_TYPER);

            if ((typer >> 32) == aff) {
                uint64_t offset             = ptr - gic_data.redist_regions[i].redist_base;
                gic_data_rdist_rd_base()    = ptr;
                gic_data_rdist()->phys_base = gic_data.redist_regions[i].phys_base + offset;
                vmm_printf(
                    "CPU%d: GICv3: found redistributor"
                    " %lx region %d:0x%" PRIPADDR "\n",
                    cpu, mpidr, i, gic_data_rdist()->phys_base);
                return 0;
            }

            if (gic_data.redist_regions[i].single_redist) {
                break;
            }

            if (gic_data.redist_stride) {
                ptr += gic_data.redist_stride;
            } else {
                /* Skip RD_base + SGI_base */
                ptr += 0x10000 * 2;

                if (typer & GICR_TYPER_VLPIS) {
                    /* Skip VLPI_base + reserved page */
                    ptr += 0x10000 * 2;
                }
            }
        } while (!(typer & GICR_TYPER_LAST));
    }

    /* We couldn't even deal with ourselves... */
    vmm_printf("CPU%d: GICv3: mpidr %lx has no re-distributor!\n", cpu, mpidr);

    return VMM_ERR_NODEV;
}

/**
 * @brief 初始化当前 CPU 的 GICv3 系统寄存器
 * @details 检查系统寄存器接口是否可用，不可用时打印严重告警；随后把
 *          优先级掩码设为 DEFAULT_PMR_VALUE，按 supports_deactivate 选择
 *          EOI 模式（仅降优先级或同时去激活），最后写 ICC_GRPEN1_EL1
 *          使能 Group-1 中断。
 * @return 无
 */
static void gic_cpu_sys_reg_init(void)
{
    /*
     * Need to check that the SRE bit has actually been set. If
     * not, it means that SRE is disabled at EL2. We're going to
     * die painfully, and there is nothing we can do about it.
     *
     * Kindly inform the luser.
     */
    if (!gic_enable_sre()) {
        vmm_printf("GICv3: unable to set SRE "
                   "(disabled at EL2), panic ahead\n");
    }

    /* Set priority mask register */
    arch_gic_write_pmr(DEFAULT_PMR_VALUE);

    if (supports_deactivate) {
        /* EOI drops priority only (mode 1) */
        arch_gic_write_ctlr(ICC_CTLR_EL1_EOImode_drop);
    } else {
        /* EOI deactivates interrupt too (mode 0) */
        arch_gic_write_ctlr(ICC_CTLR_EL1_EOImode_drop_dir);
    }

    /* ... and let's hit the road... */
    arch_gic_write_grpen1(1);
}

#if 0 /* TODO: */
/**
 * @brief 查询分发器是否支持 LPI
 * @details 读取 GICD_TYPER 的 LPIS 位。该函数位于条件编译块中，当前
 *          未被编译。
 * @return 非 0 表示支持 LPI
 */
static int gic_dist_supports_lpis(void)
{
    return !!(gic_readl(gic_data.dist_base + GICD_TYPER) & GICD_TYPER_LPIS);
}
#endif

/**
 * @brief 配置当前 CPU 的 SGI 与 PPI
 * @details 先向 GICD_ICACTIVER 写 1 去激活全部 SGI 与 PPI，向
 *          GICD_ICENABLER 写入 PPI 掩码禁用 PPI，向 GICD_ISENABLER 写入
 *          SGI 掩码使能全部 SGI；再把 32 个 SGI 与 PPI 的优先级设为默认值，
 *          最后调用 sync_access 等待写操作生效。
 * @param[in] base 重分发器的 SGI 基址
 * @param[in] sync_access 可选的同步回调，NULL 表示不调用
 * @return 无
 */
static void gic_cpu_config(void *base, void (*sync_access)(void))
{
    int i;

    /*
     * Deal with the banked PPI and SGI interrupts - disable all
     * PPI interrupts, ensure all SGI interrupts are enabled.
     * Make sure everything is deactivated.
     */
    gic_writel(GICD_INT_EN_CLR_X32, base + GICD_ICACTIVER);
    gic_writel(GICD_INT_EN_CLR_PPI, base + GICD_ICENABLER);
    gic_writel(GICD_INT_EN_SET_SGI, base + GICD_ISENABLER);

    /*
     * Set priority on PPI and SGI interrupts
     */
    for (i = 0; i < 32; i += 4) {
        gic_writel(GICD_INT_DEF_PRI_X4, base + GICD_IPRIORITYR + i * 4 / 4);
    }

    if (sync_access) {
        sync_access();
    }
}

/**
 * @brief 初始化当前 CPU 的 GICv3 接口
 * @details 先调用 gic_populate_rdist 定位重分发器，失败则直接返回；随后
 *          唤醒重分发器，把 SGI 与 PPI 设为非安全 Group-1，调用
 *          gic_cpu_config 配置 SGI 与 PPI，最后初始化系统寄存器。
 * @return 无
 */
static void gic_cpu_init(void)
{
    void *rbase;

    /* Register ourselves with the rest of the world */
    if (gic_populate_rdist()) {
        return;
    }

    gic_enable_redist(TRUE);

    rbase = gic_data_rdist_sgi_base();

    /* Configure SGIs/PPIs as non-secure Group-1 */
    gic_writel(~0, rbase + GICR_IGROUPR0);

    gic_cpu_config(rbase, gic_redist_wait_for_rwp);

#if 0 /* TODO: */

    /* Give LPIs a spin */
    if (IS_ENABLED(CONFIG_ARM_GIC_V3_ITS) && gic_dist_supports_lpis())
        its_cpu_init();

#endif

    /* initialise system registers */
    gic_cpu_sys_reg_init();
}

/**
 * @brief 把设备树中断描述符翻译为硬件中断号
 * @details 校验域节点与控制器节点一致、描述符至少包含 3 个单元。第 0 个
 *          单元为中断类型，第 1 个为中断号，第 2 个为触发类型。中断号先
 *          加 16 跳过 SGI；类型为 0（SPI）时再加 16 得到 GIC 的 SPI 编号。
 *          触发类型按 VMM_IRQ_TYPE_SENSE_MASK 截取。
 * @param[in] d 主机中断域
 * @param[in] controller 中断控制器节点
 * @param[in] intspec 设备树中断描述符单元数组
 * @param[in] intsize 描述符单元个数
 * @param[out] out_hw_irq 返回硬件中断号
 * @param[out] out_type 返回触发类型
 * @return VMM_OK 表示成功，参数不匹配时返回 VMM_ERR_INVALID
 */
static int gic_of_xlate(
    struct vmm_host_irq_domain *d, vmm_device_tree_node_t *controller, const uint32_t *intspec, uint32_t intsize, uint64_t *out_hw_irq,
    uint32_t *out_type)
{
    if (d->of_node != controller) {
        return VMM_ERR_INVALID;
    }

    if (intsize < 3) {
        return VMM_ERR_INVALID;
    }

    /* Get the interrupt number and add 16 to skip over SGIs */
    *out_hw_irq = intspec[1] + 16;

    /* For SPIs, we need to add 16 more to get the GIC irq ID number */
    if (!intspec[0]) {
        *out_hw_irq += 16;
    }

    *out_type = intspec[2] & VMM_IRQ_TYPE_SENSE_MASK;

    return VMM_OK;
}

static struct vmm_host_irq_domain_ops gic_ops = {
    .xlate = gic_of_xlate,
};

/**
 * @brief 使能 GICv3 的平台怪癖
 * @details 原本用于在 Cavium ThunderX 平台上启用专用 IAR 读取分支，相关
 *          代码全部位于条件编译块中，当前函数体为空。
 * @return 无
 */
static void gicv3_enable_quirks(void)
{
#if 0 /* TODO: */
#ifdef CONFIG_ARM64

    if (cpus_have_cap(ARM64_WORKAROUND_CAVIUM_23154))
        static_branch_enable(&is_cavium_thunderx);

#endif
#endif
}

static int __init
/**
 * @brief 初始化 GICv3 全局数据结构与中断域
 * @details 记录分发器基址、重分发器区域数组、区域数量与步长，并使能平台
 *          怪癖。读取 GICD_TYPER 得到 ID 位宽与中断总数，中断总数上限
 *          截断为 1020；域中断数取中断总数与 CONFIG_HOST_IRQ_COUNT 的
 *          较小值。随后创建主机中断域，注册活动中断查询回调，并依次
 *          初始化分发器与当前 CPU 接口。
 * @param[in] dist_base 分发器虚拟基址
 * @param[in] rdist_regs 重分发器区域数组
 * @param[in] nr_redist_regions 重分发器区域个数
 * @param[in] redist_stride 重分发器之间的步长，0 表示按页面推算
 * @param[in] node 设备树节点
 * @return VMM_OK 表示成功，创建中断域失败时返回 VMM_ERR_FAIL
 */
gic_init_bases(void *dist_base, struct redist_region *rdist_regs, uint32_t nr_redist_regions, uint64_t redist_stride, vmm_device_tree_node_t *node)
{
    uint32_t typer;
    int      gic_irqs;

    /* Hyp-mode always available */
    supports_deactivate = TRUE;

    if (supports_deactivate) {
        vmm_printf("GICv3: Using split EOI/Deactivate mode\n");
    }

    gic_data.node              = node;
    gic_data.dist_base         = dist_base;
    gic_data.redist_regions    = rdist_regs;
    gic_data.nr_redist_regions = nr_redist_regions;
    gic_data.redist_stride     = redist_stride;

    gicv3_enable_quirks();

    /*
     * Find out how many interrupts are supported.
     * The GIC only supports up to 1020 interrupt sources (SGI+PPI+SPI)
     */
    typer                   = gic_readl(gic_data.dist_base + GICD_TYPER);
    gic_data.rdists.id_bits = GICD_TYPER_ID_BITS(typer);
    gic_irqs                = GICD_TYPER_IRQS(typer);

    if (gic_irqs > 1020) {
        gic_irqs = 1020;
    }

    gic_data.irq_nr        = gic_irqs;
    gic_data.domain_irq_nr = (gic_data.irq_nr < CONFIG_HOST_IRQ_COUNT) ? gic_data.irq_nr : CONFIG_HOST_IRQ_COUNT;

    gic_data.domain        = vmm_host_irq_domain_add(node, 0x0, gic_data.domain_irq_nr, &gic_ops, &gic_data);

    if (!gic_data.domain) {
        return VMM_ERR_FAIL;
    }

#if 0 /* TODO: */

    if (IS_ENABLED(CONFIG_ARM_GIC_V3_ITS) && gic_dist_supports_lpis() &&
            node) /* Temp hack to prevent ITS init for ACPI */
        its_init(node, &gic_data.rdists, gic_data.domain);

#endif

    vmm_host_irq_set_active_callback(gic_active_irq);

    gic_dist_init();
    gic_cpu_init();

    return VMM_OK;
}

/**
 * @brief CPU 热插拔启动回调
 * @details 在新 CPU 上线时调用 gic_cpu_init 完成其重分发器与系统寄存器
 *          初始化。
 * @param[in] cpu_hotplug 热插拔通知对象，本实现未使用
 * @param[in] cpu 上线的 CPU 号，本实现未使用（使用当前执行 CPU）
 * @return 始终返回 VMM_OK
 */
static int gic_startup(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    gic_cpu_init();

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t gic_cpu_hotplug = {
    .name    = "GICv3",
    .state   = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup = gic_startup,
};

/**
 * @brief 校验分发器的 GIC 架构版本
 * @details 读取 GICD_PIDR2 的架构字段，仅接受 GICv3 与 GICv4。
 * @param[in] dist_base 分发器虚拟基址
 * @return 0 表示版本合法，否则返回 VMM_ERR_NODEV
 */
static int __init gic_validate_dist_version(void *dist_base)
{
    uint32_t reg = gic_readl(dist_base + GICD_PIDR2) & GIC_PIDR2_ARCH_MASK;

    if (reg != GIC_PIDR2_ARCH_GICv3 && reg != GIC_PIDR2_ARCH_GICv4) {
        return VMM_ERR_NODEV;
    }

    return 0;
}

/**
 * @brief GICv3 中断控制器的设备树初始化入口
 * @details 映射第 0 个寄存器区域作为分发器并校验架构版本；读取
 *          “\#redistributor-regions” 属性（缺省为 1）并分配重分发器区域
 *          数组，逐个读取物理地址、建立映射并记录。读取
 *          “redistributor-stride” 属性（缺省为 0）后调用 gic_init_bases
 *          完成初始化，成功则注册 CPU 热插拔通知。任一失败路径按已映射
 *          的区域逆序解除映射并释放分发器映射。
 * @param[in] node GICv3 设备树节点
 * @return 成功时返回热插拔注册结果，失败时返回相应错误码
 * @note 失败路径未释放为 rdist_regs 分配的内存，存在内存泄漏，
 *       属代码现状，本批仅登记不改。
 */
static int __init gic_of_init(vmm_device_tree_node_t *node)
{
    virtual_addr_t        va;
    void                 *dist_base;
    struct redist_region *rdist_regs;
    uint64_t              redist_stride;
    uint32_t              nr_redist_regions;
    int                   err, i;

    if (WARN_ON(!node)) {
        return VMM_ERR_NODEV;
    }

    err = vmm_device_tree_request_regmap(node, &va, 0, "GICv3 Dist");

    if (err) {
        vmm_printf("GICv3: %s: unable to map gic dist regs\n", node->name);
        return err;
    }

    dist_base = (void *)va;

    err       = gic_validate_dist_version(dist_base);

    if (err) {
        vmm_printf("GICv3: %s: no distributor detected\n", node->name);
        goto out_unmap_dist;
    }

    if (vmm_device_tree_read_u32(node, "#redistributor-regions", &nr_redist_regions)) {
        nr_redist_regions = 1;
    }

    rdist_regs = vmm_zalloc(sizeof(*rdist_regs) * nr_redist_regions);

    if (!rdist_regs) {
        err = VMM_ERR_NOMEM;
        goto out_unmap_dist;
    }

    for (i = 0; i < nr_redist_regions; i++) {
        physical_addr_t pa;

        vmm_snprintf(rdist_regs[i].name, sizeof(rdist_regs[i].name), "GICv3 Redist%d", i);

        err = vmm_device_tree_regaddr(node, &pa, 1 + i);

        if (err) {
            vmm_printf(
                "GICv3: %s: unable to get address of %s "
                "regs\n",
                node->name, rdist_regs[i].name);
            goto out_unmap_rdist;
        }

        err = vmm_device_tree_request_regmap(node, &va, 1 + i, rdist_regs[i].name);

        if (err) {
            vmm_printf("GICv3: %s: unable to map %s regs\n", node->name, rdist_regs[i].name);
            goto out_unmap_rdist;
        }

        rdist_regs[i].redist_base = (void *)va;
        rdist_regs[i].phys_base   = pa;
    }

    if (vmm_device_tree_read_u64(node, "redistributor-stride", &redist_stride)) {
        redist_stride = 0;
    }

    err = gic_init_bases(dist_base, rdist_regs, nr_redist_regions, redist_stride, node);

    if (err) {
        goto out_unmap_rdist;
    }

    return vmm_cpu_hotplug_register(&gic_cpu_hotplug, FALSE);

out_unmap_rdist:

    for (i = 0; i < nr_redist_regions; i++) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!rdist_regs[i].redist_base) {
            continue;
        }

        vmm_device_tree_regunmap_release(node, (virtual_addr_t)rdist_regs[i].redist_base, 1 + i);
        rdist_regs[i].redist_base = NULL;
    }

out_unmap_dist:
    vmm_device_tree_regunmap_release(node, (virtual_addr_t)dist_base, 0);
    return err;
}

VMM_HOST_IRQ_INIT_DECLARE(gic_v3, "arm,gic-v3", gic_of_init);
