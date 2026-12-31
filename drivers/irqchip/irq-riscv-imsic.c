/**
 * Copyright (c) 2022 Anup Patel.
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
 * @file irq-riscv-imsic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V Incoming Message Signaled Interrupt Controller (IMSIC) driver
 */

#include <cpu_hwcap.h>
#include <drv/irqchip/riscv-imsic.h>
#include <riscv_encoding.h>
#include <vmm_compiler.h>
#include <vmm_cpu_hotplug.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_msi.h>
#include <vmm_per_cpu.h>
#include <vmm_resource.h>
#include <vmm_smp.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#define IMSIC_DISABLE_EIDELIVERY  0
#define IMSIC_ENABLE_EIDELIVERY   1
#define IMSIC_DISABLE_EITHRESHOLD 1
#define IMSIC_ENABLE_EITHRESHOLD  0

#define imsic_csr_write(__c, __v)                                                                                                                    \
    do {                                                                                                                                             \
        csr_write(CSR_SISELECT, __c);                                                                                                                \
        csr_write(CSR_SIREG, __v);                                                                                                                   \
    } while (0)

#define imsic_csr_read(__c)                                                                                                                          \
    ({                                                                                                                                               \
        uint64_t __v;                                                                                                                                \
        csr_write(CSR_SISELECT, __c);                                                                                                                \
        __v = csr_read(CSR_SIREG);                                                                                                                   \
        __v;                                                                                                                                         \
    })

#define imsic_csr_set(__c, __v)                                                                                                                      \
    do {                                                                                                                                             \
        csr_write(CSR_SISELECT, __c);                                                                                                                \
        csr_set(CSR_SIREG, __v);                                                                                                                     \
    } while (0)

#define imsic_csr_clear(__c, __v)                                                                                                                    \
    do {                                                                                                                                             \
        csr_write(CSR_SISELECT, __c);                                                                                                                \
        csr_clear(CSR_SIREG, __v);                                                                                                                   \
    } while (0)

struct imsic_mmio {
    physical_addr_t pa;
    void           *va;
    physical_addr_t size;
};

struct imsic_priv {
    /* Global configuration common for all HARTs */
    struct imsic_global_config global;

    /* MMIO regions */
    uint32_t           num_mmios;
    struct imsic_mmio *mmios;

    /* Global state of interrupt identities */
    vmm_spinlock_t ids_lock;
    uint64_t      *ids_used_bimap;
    uint64_t      *ids_enabled_bimap;
    uint32_t      *ids_target_cpu;

    /* Mask for connected CPUs */
    vmm_cpumask_t lmask;

    /* IPI domain */
    bool                        slow_ipi;
    uint32_t                    ipi_id;
    uint32_t                    ipi_lsync_id;
    struct vmm_host_irq_domain *ipi_domain;

    /* IRQ domains */
    struct vmm_host_irq_domain *base_domain;
    vmm_msi_domain_t           *plat_domain;
};

struct imsic_handler {
    /* Local configuration for given HART */
    struct imsic_local_config local;

    /* Pointer to private context */
    struct imsic_priv *private;
};

static bool imsic_init_done;

static int imsic_parent_irq;
static DEFINE_PER_CPU(struct imsic_handler, imsic_handlers);

/**
 * @brief 取得 IMSIC 的全局配置
 * @details 返回当前 CPU 处理器对象中指向的私有数据的全局配置部分；
 *          当前 CPU 尚未初始化时返回 NULL。
 * @return 全局配置指针或 NULL
 */
const struct imsic_global_config *imsic_get_global_config(void)
{
    struct imsic_handler *handler = &this_cpu(imsic_handlers);

    if (!handler || !handler->private) {
        return NULL;
    }

    return &handler->private->global;
}

VMM_ERR_XPORT_SYMBOL_GPL(imsic_get_global_config);

/**
 * @brief 取得指定 CPU 的 IMSIC 本地配置
 * @details 返回该 CPU 处理器对象中记录的本地配置（MSI 页物理地址与虚拟
 *          地址）；该 CPU 尚未初始化时返回 NULL。
 * @param[in] cpu 目标 CPU 号
 * @return 本地配置指针或 NULL
 */
const struct imsic_local_config *imsic_get_local_config(uint32_t cpu)
{
    struct imsic_handler *handler = &per_cpu(imsic_handlers, cpu);

    if (!handler || !handler->private) {
        return NULL;
    }

    return &handler->local;
}

VMM_ERR_XPORT_SYMBOL_GPL(imsic_get_local_config);

/**
 * @brief 计算指定 CPU 的 MSI 页物理地址
 * @details 校验该 CPU 已完成初始化，并检查 guest_index 不超过
 *          guest_index_bits 能表示的范围；通过后以本地 MSI 页基址加上
 *          guest_index 个页大小得到目标物理地址。
 * @param[in] cpu 目标 CPU 号
 * @param[in] guest_index 客户机页索引
 * @param[out] out_msi_pa 非 NULL 时返回计算得到的物理地址
 * @return 0 表示成功，否则返回 VMM_ERR_NODEV 或 VMM_ERR_INVALID
 */
static int imsic_cpu_page_phys(uint32_t cpu, uint32_t guest_index, physical_addr_t *out_msi_pa)
{
    struct imsic_handler       *handler = &per_cpu(imsic_handlers, cpu);
    struct imsic_global_config *global;
    struct imsic_local_config  *local;

    if (!handler || !handler->private) {
        return VMM_ERR_NODEV;
    }

    local  = &handler->local;
    global = &handler->private->global;

    if (BIT(global->guest_index_bits) <= guest_index) {
        return VMM_ERR_INVALID;
    }

    if (out_msi_pa) {
        *out_msi_pa = local->msi_pa + (guest_index * IMSIC_MMIO_PAGE_SZ);
    }

    return 0;
}

/**
 * @brief 从候选掩码中选出一个可用的 IMSIC 目标 CPU
 * @details 先把 IMSIC 已连接的 CPU 掩码与调用者给出的掩码求交。force 为真
 *          时直接取交集中第一个 CPU，否则在交集与在线 CPU 掩码中取任一
 *          CPU。结果超过 CPU 总数时返回 VMM_ERR_INVALID，否则通过
 *          out_target_cpu 返回。
 * @param[in] private IMSIC 私有数据
 * @param[in] mask_val 候选 CPU 掩码
 * @param[in] force 是否强制在候选掩码内选择
 * @param[out] out_target_cpu 非 NULL 时返回选中的 CPU 号
 * @return 0 表示成功，否则返回 VMM_ERR_INVALID
 */
static int imsic_get_cpu(struct imsic_priv *private, const vmm_cpumask_t *mask_val, bool force, uint32_t *out_target_cpu)
{
    vmm_cpumask_t amask;
    uint32_t      cpu;

    vmm_cpumask_and(&amask, &private->lmask, mask_val);

    if (force) {
        cpu = vmm_cpumask_first(&amask);
    } else {
        cpu = vmm_cpumask_any_and(&amask, cpu_online_mask);
    }

    if (cpu >= vmm_cpu_count) {
        return VMM_ERR_INVALID;
    }

    if (out_target_cpu) {
        *out_target_cpu = cpu;
    }

    return 0;
}

/**
 * @brief 组装发往指定 CPU 的 MSI 消息
 * @details 取得该 CPU 第 0 个客户机页的物理地址，把高 32 位与低 32 位分别
 *          填入地址字段，中断标识填入数据字段。
 * @param[in] cpu 目标 CPU 号
 * @param[in] id 中断标识
 * @param[out] msg 待填充的 MSI 消息
 * @return 0 表示成功，否则返回地址计算错误
 */
static int imsic_get_cpu_msi_msg(uint32_t cpu, uint32_t id, struct vmm_msi_msg *msg)
{
    physical_addr_t msi_addr;
    int             err;

    err = imsic_cpu_page_phys(cpu, 0, &msi_addr);

    if (err) {
        return err;
    }

    msg->address_hi = ((uint64_t)msi_addr) >> 32;
    msg->address_lo = ((uint64_t)msi_addr) & 0xFFFFFFFF;
    msg->data       = id;

    return err;
}

/**
 * @brief 记录某个中断标识的目标 CPU
 * @details 在 ids_lock 自旋锁保护下写入 ids_target_cpu[id]。
 * @param[in] private IMSIC 私有数据
 * @param[in] id 中断标识
 * @param[in] target_cpu 目标 CPU 号
 * @return 无
 */
static void imsic_id_set_target(struct imsic_priv *private, uint32_t id, uint32_t target_cpu)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    private->ids_target_cpu[id] = target_cpu;
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);
}

/**
 * @brief 查询某个中断标识的目标 CPU
 * @details 在 ids_lock 自旋锁保护下读取 ids_target_cpu[id]。
 * @param[in] private IMSIC 私有数据
 * @param[in] id 中断标识
 * @return 目标 CPU 号，未设置时为 UINT_MAX
 */
static uint32_t imsic_id_get_target(struct imsic_priv *private, uint32_t id)
{
    uint32_t    ret;
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    ret = private->ids_target_cpu[id];
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);

    return ret;
}

/**
 * @brief 使能一个中断标识
 * @details 向 CSR_SSETEIENUM 写入标识号，请求置位对应 EIE 位。注意文件
 *          后续用同名宏重新定义了该名字，宏版本通过 __imsic_eix_update
 *          完成同样的操作，因此本函数实际不会被调用。
 * @param[in] id 中断标识
 * @return 无
 */
static inline void __imsic_id_enable(uint32_t id)
{
    csr_write(CSR_SSETEIENUM, id);
}

/**
 * @brief 禁用一个中断标识
 * @details 向 CSR_SCLREIENUM 写入标识号，请求清除对应 EIE 位。注意文件
 *          后续用同名宏重新定义了该名字，因此本函数实际不会被调用。
 * @param[in] id 中断标识
 * @return 无
 */
static inline void __imsic_id_disable(uint32_t id)
{
    csr_write(CSR_SCLREIENUM, id);
}

/**
 * @brief 批量更新一段中断标识的 EIP 或 EIE 位
 * @details 按寄存器位宽把 [base_id, base_id+num_id) 分段，每段选择
 *          IMSIC_EIP0 或 IMSIC_EIE0 作为间接寄存器号，拼出本段对应的
 *          位图，然后在关闭本地中断的情况下通过 ISELECT/IREG 置位或
 *          清除这些位，最后恢复本地中断状态。
 * @param[in] base_id 起始中断标识
 * @param[in] num_id 标识个数
 * @param[in] pend 非 0 表示操作 EIP（挂起）寄存器，0 表示操作 EIE（使能）
 * @param[in] val 非 0 表示置位，0 表示清除
 * @return 无
 */
static void __imsic_eix_update(uint64_t base_id, uint64_t num_id, bool pend, bool val)
{
    irq_flags_t flags;
    uint64_t    i, isel, ireg;
    uint64_t    id = base_id, last_id = base_id + num_id;

    while (id < last_id) {
        isel = id / BITS_PER_LONG;
        isel *= BITS_PER_LONG / IMSIC_EIPx_BITS;
        isel += (pend) ? IMSIC_EIP0 : IMSIC_EIE0;

        ireg = 0;

        for (i = id & (__riscv_xlen - 1); (id < last_id) && (i < __riscv_xlen); i++) {
            ireg |= BIT(i);
            id++;
        }

        /*
         * The IMSIC EIEx and EIPx registers are indirectly
         * accessed via using ISELECT and IREG CSRs so we
         * save/restore local IRQ to ensure that we don't
         * get preempted while accessing IMSIC registers.
         */
        arch_cpu_irq_save(flags);

        if (val) {
            imsic_csr_set(isel, ireg);
        } else {
            imsic_csr_clear(isel, ireg);
        }

        arch_cpu_irq_restore(flags);
    }
}

#define __imsic_id_enable(__id)  __imsic_eix_update((__id), 1, false, true)
#define __imsic_id_disable(__id) __imsic_eix_update((__id), 1, false, false)

#ifdef CONFIG_SMP
/**
 * @brief 通知其他 CPU 同步本地中断使能状态
 * @details 遍历已连接且在线的 CPU（跳过自身），检查其处理器对象是否
 *          已初始化，未初始化时打印告警并跳过；已初始化则向其 MSI 页
 *          写入本地同步中断标识，触发对端执行状态同步。多核配置关闭时
 *          该函数被替换为空宏。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void __imsic_id_smp_sync(struct imsic_priv *private)
{
    struct imsic_handler *handler;
    vmm_cpumask_t         amask;
    int                   cpu;

    vmm_cpumask_and(&amask, &private->lmask, cpu_online_mask);
    for_each_cpu(cpu, &amask)
    {
        if (cpu == vmm_smp_processor_id()) {
            continue;
        }

        handler = &per_cpu(imsic_handlers, cpu);

        if (!handler || !handler->private || !handler->local.msi_va) {
            vmm_lwarning("imsic", "CPU%d: handler not initialized\n", cpu);
            continue;
        }

        vmm_writel(handler->private->ipi_lsync_id, handler->local.msi_va);
    }
}
#else
#define __imsic_id_smp_sync(__private)
#endif

/**
 * @brief 使能一个中断标识并通知其他 CPU
 * @details 在 ids_lock 保护下把标识记录到已使能位图并置位对应 EIE 位，
 *          解锁后通过 __imsic_id_smp_sync 通知其他 CPU 同步。
 * @param[in] private IMSIC 私有数据
 * @param[in] id 中断标识
 * @return 无
 */
static void imsic_id_enable(struct imsic_priv *private, uint32_t id)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    bitmap_set(private->ids_enabled_bimap, id, 1);
    __imsic_id_enable(id);
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);

    __imsic_id_smp_sync(private);
}

/**
 * @brief 禁用一个中断标识并通知其他 CPU
 * @details 在 ids_lock 保护下更新已使能位图并清除对应 EIE 位，解锁后
 *          通知其他 CPU 同步。
 * @param[in] private IMSIC 私有数据
 * @param[in] id 中断标识
 * @return 无
 * @note 本应清除已使能位图中的对应位，却调用了 bitmap_set 置位，
 *       导致已使能记录无法反映实际状态，属代码现状，本批仅登记不改。
 */
static void imsic_id_disable(struct imsic_priv *private, uint32_t id)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    bitmap_set(private->ids_enabled_bimap, id, 1);
    __imsic_id_disable(id);
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);

    __imsic_id_smp_sync(private);
}

/**
 * @brief 把全局使能状态同步到当前 CPU
 * @details 在 ids_lock 保护下遍历全部中断标识（跳过 IPI 与同步标识），
 *          依据已使能位图逐个置位或清除本 CPU 的 EIE 位。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void imsic_ids_local_sync(struct imsic_priv *private)
{
    int         i;
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);

    for (i = 1; i <= private->global.nr_ids; i++) {
        if (private->ipi_id == i || private->ipi_lsync_id == i) {
            continue;
        }

        if (test_bit(i, private->ids_enabled_bimap)) {
            __imsic_id_enable(i);
        } else {
            __imsic_id_disable(i);
        }
    }

    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);
}

/**
 * @brief 打开或关闭当前 CPU 的中断投递
 * @details 使能时先把阈值设为 0，再把 EIDELIVERY 设为 1；关闭时先把
 *          EIDELIVERY 设为 0，再把阈值设为 1。
 * @param[in] private IMSIC 私有数据，本实现未使用
 * @param[in] enable 非 0 表示打开投递
 * @return 无
 */
static void imsic_ids_local_delivery(struct imsic_priv *private, bool enable)
{
    if (enable) {
        imsic_csr_write(IMSIC_EITHRESHOLD, IMSIC_ENABLE_EITHRESHOLD);
        imsic_csr_write(IMSIC_EIDELIVERY, IMSIC_ENABLE_EIDELIVERY);
    } else {
        imsic_csr_write(IMSIC_EIDELIVERY, IMSIC_DISABLE_EIDELIVERY);
        imsic_csr_write(IMSIC_EITHRESHOLD, IMSIC_DISABLE_EITHRESHOLD);
    }
}

/**
 * @brief 在中断标识空间中分配一段连续标识
 * @details 校验控制器标识总数不小于 max_id 且 max_id 不小于 2 的 order
 *          次方，然后在锁保护下用 bitmap_find_free_region 在
 *          ids_used_bimap 中查找空闲区域。
 * @param[in] private IMSIC 私有数据
 * @param[in] max_id 可搜索的最大标识号
 * @param[in] order 分配区域大小的以 2 为底的阶
 * @return 成功返回起始标识号，失败返回 VMM_ERR_INVALID 或底层错误码
 */
static int imsic_ids_alloc(struct imsic_priv *private, uint32_t max_id, uint32_t order)
{
    int         ret;
    irq_flags_t flags;

    if ((private->global.nr_ids < max_id) || (max_id < BIT(order))) {
        return VMM_ERR_INVALID;
    }

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    ret = bitmap_find_free_region(private->ids_used_bimap, max_id + 1, order);
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);

    return ret;
}

/**
 * @brief 释放一段中断标识
 * @details 在 ids_lock 保护下把 [base_id, base_id+2^order) 归还到
 *          ids_used_bimap。
 * @param[in] private IMSIC 私有数据
 * @param[in] base_id 起始标识号
 * @param[in] order 区域大小的以 2 为底的阶
 * @return 无
 */
static void imsic_ids_free(struct imsic_priv *private, uint32_t base_id, uint32_t order)
{
    irq_flags_t flags;

    vmm_spin_lock_irq_save_lite(&private->ids_lock, flags);
    bitmap_release_region(private->ids_used_bimap, base_id, order);
    vmm_spin_unlock_irq_restore_lite(&private->ids_lock, flags);
}

/**
 * @brief 初始化中断标识管理数据结构
 * @details 初始化 ids_lock，依次分配已用位图、已使能位图与目标 CPU 数组
 *          （长度为标识总数加 1），任一分配失败时释放已分配的内存并返回
 *          VMM_ERR_NOMEM。随后把目标 CPU 全部初始化为 UINT_MAX，并保留
 *          标识 0（该标识按规范不使用）。
 * @param[in,out] private IMSIC 私有数据
 * @return 0 表示成功，否则返回 VMM_ERR_NOMEM
 */
static int __init imsic_ids_init(struct imsic_priv *private)
{
    int                         i;
    struct imsic_global_config *global = &private->global;

    INIT_SPIN_LOCK(&private->ids_lock);

    /* Allocate used bitmap */
    private->ids_used_bimap = vmm_calloc(BITS_TO_LONGS(global->nr_ids + 1), sizeof(uint64_t));

    if (!private->ids_used_bimap) {
        return VMM_ERR_NOMEM;
    }

    /* Allocate enabled bitmap */
    private->ids_enabled_bimap = vmm_calloc(BITS_TO_LONGS(global->nr_ids + 1), sizeof(uint64_t));

    if (!private->ids_enabled_bimap) {
        vmm_free(private->ids_used_bimap);
        return VMM_ERR_NOMEM;
    }

    /* Allocate target CPU array */
    private->ids_target_cpu = vmm_calloc(global->nr_ids + 1, sizeof(uint32_t));

    if (!private->ids_target_cpu) {
        vmm_free(private->ids_enabled_bimap);
        vmm_free(private->ids_used_bimap);
        return VMM_ERR_NOMEM;
    }

    for (i = 0; i <= global->nr_ids; i++) {
        private->ids_target_cpu[i] = UINT_MAX;
    }

    /* Reserve ID#0 because it is special and never implemented */
    bitmap_set(private->ids_used_bimap, 0, 1);

    return 0;
}

/**
 * @brief 释放中断标识管理数据结构
 * @details 依次释放目标 CPU 数组、已使能位图与已用位图。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void __init imsic_ids_cleanup(struct imsic_priv *private)
{
    vmm_free(private->ids_target_cpu);
    vmm_free(private->ids_enabled_bimap);
    vmm_free(private->ids_used_bimap);
}

#ifdef CONFIG_SMP
/**
 * @brief 屏蔽 IMSIC 的核间中断
 * @details 从芯片数据取得私有数据并清除 IPI 标识对应的 EIE 位。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void imsic_ipi_mask(vmm_host_irq_t *d)
{
    struct imsic_priv *private = vmm_host_irq_get_chip_data(d);

    __imsic_id_disable(private->ipi_id);
}

/**
 * @brief 解除 IMSIC 核间中断的屏蔽
 * @details 从芯片数据取得私有数据并置位 IPI 标识对应的 EIE 位。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void imsic_ipi_unmask(vmm_host_irq_t *d)
{
    struct imsic_priv *private = vmm_host_irq_get_chip_data(d);

    __imsic_id_enable(private->ipi_id);
}

/**
 * @brief 向一组 CPU 发送 IMSIC 核间中断
 * @details 遍历目标 CPU 掩码，检查其处理器对象是否已初始化，未初始化时
 *          打印告警并跳过；已初始化则向其 MSI 页地址写入 IPI 标识。
 * @param[in] d 主机中断描述，本实现未使用
 * @param[in] mask 目标 CPU 掩码
 * @return 无
 */
static void imsic_ipi_send_mask(vmm_host_irq_t *d, const vmm_cpumask_t *mask)
{
    int                   cpu;
    struct imsic_handler *handler;

    for_each_cpu(cpu, mask)
    {
        handler = &per_cpu(imsic_handlers, cpu);

        if (!handler || !handler->private || !handler->local.msi_va) {
            vmm_lwarning("imsic", "CPU%d: handler not initialized\n", cpu);
            continue;
        }

        vmm_writel(handler->private->ipi_id, handler->local.msi_va);
    }
}

static vmm_host_irq_chip_t imsic_ipi_chip = {
    .name       = "riscv-imsic-ipi",
    .irq_mask   = imsic_ipi_mask,
    .irq_unmask = imsic_ipi_unmask,
    .irq_raise  = imsic_ipi_send_mask,
};

/**
 * @brief 把 IPI 域的硬件中断映射到主机中断
 * @details 把主机中断标记为每 CPU 中断与 IPI，绑定 imsic_ipi_chip 芯片、
 *          私有芯片数据与每 CPU 中断处理流程。
 * @param[in] dom IPI 域
 * @param[in] hirq 主机中断号
 * @param[in] hw_irq_num 域内硬件中断号，本实现未使用
 * @return 始终返回 VMM_OK
 */
static int imsic_ipi_domain_map(struct vmm_host_irq_domain *dom, uint32_t hirq, uint32_t hw_irq_num)
{
    struct imsic_priv *private = dom->host_data;

    vmm_host_irq_mark_per_cpu(hirq);
    vmm_host_irq_mark_ipi(hirq);
    vmm_host_irq_set_chip(hirq, &imsic_ipi_chip);
    vmm_host_irq_set_chip_data(hirq, private);
    vmm_host_irq_set_handler(hirq, vmm_handle_per_cpu_irq);

    return VMM_OK;
}

static const struct vmm_host_irq_domain_ops imsic_ipi_domain_ops = {
    .map = imsic_ipi_domain_map,
};

/**
 * @brief 使能 IPI 标识与本地同步标识
 * @details 依次置位 ipi_id 与 ipi_lsync_id 对应的 EIE 位。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void imsic_ipi_enable(struct imsic_priv *private)
{
    __imsic_id_enable(private->ipi_id);
    __imsic_id_enable(private->ipi_lsync_id);
}

/**
 * @brief 禁用本地同步标识与 IPI 标识
 * @details 依次清除 ipi_lsync_id 与 ipi_id 对应的 EIE 位。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void imsic_ipi_disable(struct imsic_priv *private)
{
    __imsic_id_disable(private->ipi_lsync_id);
    __imsic_id_disable(private->ipi_id);
}

/**
 * @brief 初始化 IMSIC 的 IPI 域
 * @details 配置为慢速 IPI 时跳过 IPI 域的创建。否则先分配一个中断标识
 *          作为 IPI 标识并保留，创建只含 1 个硬件中断的 IPI 域，再预建
 *          第 0 号映射；随后另行分配一个标识用于本地使能/禁用的跨 CPU
 *          同步。任一失败路径会回滚已创建的域与已分配的标识。
 * @param[in,out] private IMSIC 私有数据
 * @return VMM_OK 表示成功，否则返回分配或建域错误码
 * @note 慢速 IPI 分支在同步标识分配失败时会尝试移除尚未创建的域并
 *       释放标识 0，属代码现状，本批仅登记不改。
 */
static int __init imsic_ipi_domain_init(struct imsic_priv *private)
{
    int virq;

    /* Skip IPI setup if IPIs are slow */
    if (private->slow_ipi) {
        goto skip_ipi;
    }

    /* Allocate interrupt identity for IPIs */
    virq = imsic_ids_alloc(private, private->global.nr_ids, get_count_order(1));

    if (virq < 0) {
        return virq;
    }

    private->ipi_id = virq;

    /* Reserve interrupt identity for IPI */
    bitmap_set(private->ids_used_bimap, private->ipi_id, 1);

    /* Create IMSIC IPI domain */
    private->ipi_domain = vmm_host_irq_domain_add(NULL, BITS_PER_LONG * 2, 1, &imsic_ipi_domain_ops, private);

    if (!private->ipi_domain) {
        imsic_ids_free(private, private->ipi_id, get_count_order(1));
        return VMM_ERR_NOMEM;
    }

    /* Pre-create IPI mappings */
    virq = vmm_host_irq_domain_create_mapping(private->ipi_domain, 0);

    if (virq < 0) {
        vmm_lerror("imsic", "failed to create IPI mapping\n");
        vmm_host_irq_domain_remove(private->ipi_domain);
        imsic_ids_free(private, private->ipi_id, get_count_order(1));
        return virq;
    }

skip_ipi:
    /* Allocate interrupt identity for local enable/disable sync */
    virq = imsic_ids_alloc(private, private->global.nr_ids, get_count_order(1));

    if (virq < 0) {
        vmm_host_irq_domain_remove(private->ipi_domain);
        imsic_ids_free(private, private->ipi_id, get_count_order(1));
        return virq;
    }

    private->ipi_lsync_id = virq;

    return VMM_OK;
}

/**
 * @brief 清理 IMSIC 的 IPI 域
 * @details 依次释放同步标识、移除 IPI 域、释放 IPI 标识。
 * @param[in] private IMSIC 私有数据
 * @return 无
 */
static void __init imsic_ipi_domain_cleanup(struct imsic_priv *private)
{
    imsic_ids_free(private, private->ipi_lsync_id, get_count_order(1));
    vmm_host_irq_domain_remove(private->ipi_domain);
    imsic_ids_free(private, private->ipi_id, get_count_order(1));
}
#else
/**
 * @brief 非多核配置下的 IPI 使能空实现
 * @details 未启用多核支持时没有 IPI，本函数不做任何事。
 * @param[in] private IMSIC 私有数据，本实现未使用
 * @return 无
 */
static void imsic_ipi_enable(struct imsic_priv *private) {}

/**
 * @brief 非多核配置下的 IPI 禁用空实现
 * @details 未启用多核支持时没有 IPI，本函数不做任何事。
 * @param[in] private IMSIC 私有数据，本实现未使用
 * @return 无
 */
static void imsic_ipi_disable(struct imsic_priv *private) {}

/**
 * @brief 非多核配置下的 IPI 域初始化
 * @details 不使用 IPI，因此把 ipi_id 与 ipi_lsync_id 都清零后直接返回
 *          成功。
 * @param[in,out] private IMSIC 私有数据
 * @return 始终返回 VMM_OK
 */
static int __init imsic_ipi_domain_init(struct imsic_priv *private)
{
    /* Clear the IPI ids because we are not using IPIs */
    private->ipi_id       = 0;
    private->ipi_lsync_id = 0;
    return VMM_OK;
}

/**
 * @brief 非多核配置下的 IPI 域清理空实现
 * @details 由于没有创建 IPI 域，本函数不做任何事。
 * @param[in] private IMSIC 私有数据，本实现未使用
 * @return 无
 */
static void __init imsic_ipi_domain_cleanup(struct imsic_priv *private) {}
#endif

/**
 * @brief 屏蔽一个 IMSIC 主机中断
 * @details 以中断的硬件中断号作为标识调用 imsic_id_disable。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void imsic_irq_mask(vmm_host_irq_t *d)
{
    imsic_id_disable(vmm_host_irq_get_chip_data(d), d->hw_irq_num);
}

/**
 * @brief 解除一个 IMSIC 主机中断的屏蔽
 * @details 以中断的硬件中断号作为标识调用 imsic_id_enable。
 * @param[in] d 主机中断描述
 * @return 无
 */
static void imsic_irq_unmask(vmm_host_irq_t *d)
{
    imsic_id_enable(vmm_host_irq_get_chip_data(d), d->hw_irq_num);
}

/**
 * @brief 为某个主机中断组装 MSI 消息
 * @details 查询该中断标识记录的目标 CPU，未设置时告警；随后按该 CPU 与
 *          标识组装消息，失败时告警。函数没有返回值，错误仅以告警体现。
 * @param[in] d 主机中断描述
 * @param[out] msg 待填充的 MSI 消息
 * @return 无
 */
static void imsic_irq_compose_msi_msg(vmm_host_irq_t *d, struct vmm_msi_msg *msg)
{
    struct imsic_priv *private = vmm_host_irq_get_chip_data(d);
    uint32_t cpu;
    int      err;

    cpu = imsic_id_get_target(private, d->hw_irq_num);
    WARN_ON(cpu == UINT_MAX);

    err = imsic_get_cpu_msi_msg(cpu, d->hw_irq_num, msg);
    WARN_ON(err);
}

#ifdef CONFIG_SMP
/**
 * @brief 设置 IMSIC 中断的目标 CPU
 * @details 按掩码与 force 选出目标 CPU，记录到该标识的目标 CPU 表中，并
 *          调用 vmm_msi_domain_write_msg 让上层重新下发 MSI 消息。
 * @param[in] d 主机中断描述
 * @param[in] mask_val 候选 CPU 掩码
 * @param[in] force 是否强制在候选掩码内选择
 * @return VMM_OK 表示成功，否则返回选 CPU 的错误码
 */
static int imsic_irq_set_affinity(vmm_host_irq_t *d, const vmm_cpumask_t *mask_val, bool force)
{
    struct imsic_priv *private = vmm_host_irq_get_chip_data(d);
    uint32_t target_cpu;
    int      rc;

    rc = imsic_get_cpu(private, mask_val, force, &target_cpu);

    if (rc) {
        return rc;
    }

    imsic_id_set_target(private, d->hw_irq_num, target_cpu);

    vmm_msi_domain_write_msg(d);

    return VMM_OK;
}
#endif

static vmm_host_irq_chip_t imsic_irq_base_chip = {
    .name       = "riscv-imsic",
    .irq_mask   = imsic_irq_mask,
    .irq_unmask = imsic_irq_unmask,
#ifdef CONFIG_SMP
    .irq_set_affinity = imsic_irq_set_affinity,
#endif
    .irq_compose_msi_msg = imsic_irq_compose_msi_msg,
};

/**
 * @brief 把基础域的硬件中断映射到主机中断
 * @details 为主机中断绑定 imsic_irq_base_chip、私有芯片数据以及简单中断
 *          处理流程。
 * @param[in] dom 基础中断域
 * @param[in] hirq 主机中断号
 * @param[in] hw_irq_num 域内硬件中断号，本实现未使用
 * @return 始终返回 VMM_OK
 */
static int imsic_irq_domain_map(struct vmm_host_irq_domain *dom, uint32_t hirq, uint32_t hw_irq_num)
{
    struct imsic_priv *private = dom->host_data;

    vmm_host_irq_set_chip(hirq, &imsic_irq_base_chip);
    vmm_host_irq_set_chip_data(hirq, private);
    vmm_host_irq_set_handler(hirq, vmm_handle_simple_irq);

    return VMM_OK;
}

/**
 * @brief 为中断域分配一段中断标识
 * @details 先选出目标 CPU 并计算其 MSI 页物理地址，再按 nr_irqs 的阶在
 *          标识空间中分配连续标识，最后把这段标识的每个目标 CPU 都记为
 *          该 CPU。分配失败时直接返回错误码。
 * @param[in] dom 基础中断域
 * @param[in] nr_irqs 需要的中断个数
 * @param[in] arg 分配参数，本实现未使用
 * @return 成功返回起始硬件中断号，否则返回错误码
 * @note 计算出的 MSI 页物理地址未被使用，属代码现状，本批仅登记不改。
 */
static int imsic_irq_domain_alloc(struct vmm_host_irq_domain *dom, uint32_t nr_irqs, void *arg)
{
    struct imsic_priv *private = dom->host_data;
    physical_addr_t msi_addr;
    int             i, hw_irq_num, err = 0;
    uint32_t        cpu;

    err = imsic_get_cpu(private, &private->lmask, FALSE, &cpu);

    if (err) {
        return err;
    }

    err = imsic_cpu_page_phys(cpu, 0, &msi_addr);

    if (err) {
        return err;
    }

    hw_irq_num = imsic_ids_alloc(private, private->global.nr_ids, get_count_order(nr_irqs));

    if (hw_irq_num < 0) {
        return hw_irq_num;
    }

    /* TODO: Notify IOMMU ?? */

    for (i = 0; i < nr_irqs; i++) {
        imsic_id_set_target(private, hw_irq_num + i, cpu);
    }

    return hw_irq_num;
}

/**
 * @brief 释放中断域分配的中断标识
 * @details 按 nr_irqs 的阶把从 hw_irq_num 开始的标识归还到标识空间。
 * @param[in] dom 基础中断域
 * @param[in] hw_irq_num 起始硬件中断号
 * @param[in] nr_irqs 中断个数
 * @return 无
 */
static void imsic_irq_domain_free(struct vmm_host_irq_domain *dom, uint32_t hw_irq_num, uint32_t nr_irqs)
{
    struct imsic_priv *private = dom->host_data;

    imsic_ids_free(private, hw_irq_num, get_count_order(nr_irqs));
}

static const struct vmm_host_irq_domain_ops imsic_base_domain_ops = {
    .map   = imsic_irq_domain_map,
    .alloc = imsic_irq_domain_alloc,
    .free  = imsic_irq_domain_free,
};

static struct vmm_msi_domain_ops imsic_plat_domain_ops = {};

/**
 * @brief 创建 IMSIC 的基础中断域与平台 MSI 域
 * @details 先以标识总数加 1 为规模创建基础域，失败返回 VMM_ERR_NOMEM；
 *          再基于基础域创建平台 MSI 域，失败时移除基础域并返回错误。
 * @param[in,out] private IMSIC 私有数据
 * @param[in] node 设备树节点
 * @return VMM_OK 表示成功，否则返回 VMM_ERR_NOMEM
 */
static int __init imsic_irq_domains_init(struct imsic_priv *private, vmm_device_tree_node_t *node)
{
    /* Create Base IRQ domain */
    private->base_domain = vmm_host_irq_domain_add(node, -1, private->global.nr_ids + 1, &imsic_base_domain_ops, private);

    if (!private->base_domain) {
        vmm_lerror("imsic", "Failed to create IMSIC base domain\n");
        return VMM_ERR_NOMEM;
    }

    private->plat_domain = vmm_platform_msi_create_domain(node, &imsic_plat_domain_ops, private->base_domain, VMM_MSI_FLAG_USE_DEF_DOM_OPS, private);

    if (!private->plat_domain) {
        vmm_lerror("imsic", "Failed to create IMSIC platform MSI domain\n");
        vmm_host_irq_domain_remove(private->base_domain);
        return VMM_ERR_NOMEM;
    }

    /* TODO: Create PCI MSI domain */

    return VMM_OK;
}

/**
 * @brief IMSIC 父中断处理函数
 * @details 循环用 CSR_STOPEI 读清零取出最高优先级的中断标识：若为 IPI 标识
 *          则改用 IPI 域查找映射，若为本地同步标识则执行本 CPU 的状态
 *          同步后继续，其余情况在基础域中按标识查找主机中断并交给通用
 *          中断执行流程。处理过任一中断则返回已处理。
 * @param[in] irq 父中断号，本实现未使用
 * @param[in] dev 注册父中断时传入的设备指针，即当前 CPU 的处理器对象
 * @return VMM_IRQ_HANDLED 或 VMM_IRQ_NONE
 */
static vmm_irq_return_t imsic_handle_irq(int irq, void *dev)
{
    struct imsic_handler *handler = dev;
    struct imsic_priv *private    = handler->private;
    struct vmm_host_irq_domain *domain;
    uint32_t                    hw_irq_num, base_hw_irq, hirq;
    bool                        have_irq = FALSE;

    WARN_ON(!handler->private);

    while ((hw_irq_num = csr_swap(CSR_STOPEI, 0))) {
        hw_irq_num  = hw_irq_num >> TOPEI_ID_SHIFT;
        domain      = private->base_domain;
        base_hw_irq = 0;

        if (hw_irq_num == private->ipi_id) {
            domain      = private->ipi_domain;
            base_hw_irq = hw_irq_num;
        } else if (hw_irq_num == private->ipi_lsync_id) {
            imsic_ids_local_sync(private);
            continue;
        }

        hirq = vmm_host_irq_domain_find_mapping(domain, hw_irq_num - base_hw_irq);
        vmm_host_generic_irq_exec(hirq);
        have_irq = TRUE;
    }

    return (have_irq) ? VMM_IRQ_HANDLED : VMM_IRQ_NONE;
}

/**
 * @brief CPU 下线回调
 * @details 无需关闭每 CPU 的父中断，仅关闭本 CPU 的中断投递并禁用 IPI。
 * @param[in] cpu_hotplug 热插拔通知对象，本实现未使用
 * @param[in] cpu 下线的 CPU 号，本实现未使用（使用当前执行 CPU）
 * @return 始终返回 VMM_OK
 */
static int imsic_dying_cpu(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    struct imsic_handler *handler = &this_cpu(imsic_handlers);
    struct imsic_priv *private    = handler->private;

    /* No need to disable per-CPU parent interrupt */

    /* Locally disable interrupt delivery */
    imsic_ids_local_delivery(private, false);

    /* Disable IPIs */
    imsic_ipi_disable(private);

    return VMM_OK;
}

/**
 * @brief CPU 上线回调
 * @details 若已有父中断号则为本 CPU 注册父中断处理函数，否则打印告警；
 *          随后使能 IPI、把全局使能状态同步到本 CPU，最后打开本 CPU 的
 *          中断投递。
 * @param[in] cpu_hotplug 热插拔通知对象，本实现未使用
 * @param[in] cpu 上线的 CPU 号
 * @return 始终返回 VMM_OK
 * @note 直接使用当前 CPU 处理器对象中的 private 指针而未判空，未配置
 *       处理器的 CPU 上线时会解引用空指针，属代码现状，本批仅登记不改。
 */
static int imsic_starting_cpu(vmm_cpu_hotplug_notify_t *cpu_hotplug, uint32_t cpu)
{
    struct imsic_handler *handler = &this_cpu(imsic_handlers);
    struct imsic_priv *private    = handler->private;

    /* Enable per-CPU parent interrupt */
    if (imsic_parent_irq) {
        vmm_host_irq_register(imsic_parent_irq, "riscv-imsic", imsic_handle_irq, handler);
    } else {
        vmm_lwarning("imsic", "CPU%d: parent irq not available\n", cpu);
    }

    /* Enable IPIs */
    imsic_ipi_enable(private);

    /*
     * Interrupts identities might have been enabled/disabled while
     * this CPU was not running so sync-up local enable/disable state.
     */
    imsic_ids_local_sync(private);

    /* Locally enable interrupt delivery */
    imsic_ids_local_delivery(private, true);

    return VMM_OK;
}

static vmm_cpu_hotplug_notify_t imsic_cpu_hotplug = {
    .name     = "IMSIC",
    .state    = VMM_CPU_HOTPLUG_STATE_HOST_IRQ,
    .startup  = imsic_starting_cpu,
    .teardown = imsic_dying_cpu,
};

/**
 * @brief RISC-V IMSIC 的设备树初始化入口
 * @details 校验是否重复初始化以及是否具备 SxAIA 扩展，随后分配私有数据并
 *          从设备树读取父中断数量、客户机/HART/组索引位宽及其偏移、
 *          中断标识数量与起始地址，并对各字段做范围校验；其中
 *          group-index-shift 不得小于两页大小。接着统计并映射全部 MMIO
 *          寄存器组，校验各组基址与大小是否一致，初始化标识管理，解析
 *          每个父中断以确定其所属 CPU、MSI 页位置并登记处理器对象；最后
 *          初始化 IPI 域、中断域与 MSI 域并注册 CPU 热插拔通知，打印
 *          配置摘要。失败路径按已完成步骤回滚。
 * @param[in] node IMSIC 设备树节点
 * @return VMM_OK 表示成功，否则返回相应错误码
 * @note 查找 MSI 页的循环条件写作 num_mmios 而非 j 小于 num_mmios，
 *       且多处早期错误返回未释放已分配的私有数据，属代码现状，
 *       本批仅登记不改。
 */
static int __init imsic_init(vmm_device_tree_node_t *node)
{
    int                rc;
    struct imsic_mmio *mmio;
    struct imsic_priv *private;
    virtual_addr_t              base_virt;
    physical_addr_t             base_addr;
    struct imsic_handler       *handler;
    struct imsic_global_config *global;
    uint32_t                    i, tmp, nr_parent_irqs, nr_handlers = 0;

    if (imsic_init_done) {
        vmm_lerror(node->name, "already initialized hence ignoring\n");
        return VMM_ERR_NODEV;
    }

    if (!riscv_isa_extension_available(NULL, SxAIA)) {
        vmm_lerror(node->name, "AIA support not available\n");
        return VMM_ERR_NODEV;
    }

    private = vmm_zalloc(sizeof(*private));

    if (!private) {
        return VMM_ERR_NOMEM;
    }

    global         = &private->global;

    /* Find number of parent interrupts */
    nr_parent_irqs = vmm_device_tree_irq_count(node);

    if (!nr_parent_irqs) {
        vmm_lerror(node->name, "no parent irqs available\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of guest index bits in MSI address */
    rc = vmm_device_tree_read_u32(node, "riscv,guest-index-bits", &global->guest_index_bits);

    if (rc) {
        global->guest_index_bits = 0;
    }

    tmp = BITS_PER_LONG - IMSIC_MMIO_PAGE_SHIFT;

    if (tmp < global->guest_index_bits) {
        vmm_lerror(node->name, "guest index bits too big\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of HART index bits */
    rc = vmm_device_tree_read_u32(node, "riscv,hart-index-bits", &global->hart_index_bits);

    if (rc) {
        /* Assume default value */
        global->hart_index_bits = __fls(nr_parent_irqs);

        if (BIT(global->hart_index_bits) < nr_parent_irqs) {
            global->hart_index_bits++;
        }
    }

    tmp = BITS_PER_LONG - IMSIC_MMIO_PAGE_SHIFT - global->guest_index_bits;

    if (tmp < global->hart_index_bits) {
        vmm_lerror(node->name, "HART index bits too big\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of group index bits */
    rc = vmm_device_tree_read_u32(node, "riscv,group-index-bits", &global->group_index_bits);

    if (rc) {
        global->group_index_bits = 0;
    }

    tmp = BITS_PER_LONG - IMSIC_MMIO_PAGE_SHIFT - global->guest_index_bits - global->hart_index_bits;

    if (tmp < global->group_index_bits) {
        vmm_lerror(node->name, "group index bits too big\n");
        return VMM_ERR_INVALID;
    }

    /* Find first bit position of group index */
    tmp = IMSIC_MMIO_PAGE_SHIFT * 2;
    rc  = vmm_device_tree_read_u32(node, "riscv,group-index-shift", &global->group_index_shift);

    if (rc) {
        global->group_index_shift = tmp;
    }

    if (global->group_index_shift < tmp) {
        vmm_lerror(node->name, "group index shift too small\n");
        return VMM_ERR_INVALID;
    }

    tmp = global->group_index_bits + global->group_index_shift - 1;

    if (tmp >= BITS_PER_LONG) {
        vmm_lerror(node->name, "group index shift too big\n");
        return VMM_ERR_INVALID;
    }

    /* Find number of interrupt identities */
    rc = vmm_device_tree_read_u32(node, "riscv,num-ids", &global->nr_ids);

    if (rc) {
        vmm_lerror(node->name, "number of interrupt identities not found\n");
        return rc;
    }

    if ((global->nr_ids < IMSIC_MIN_ID) || (global->nr_ids >= IMSIC_MAX_ID) || ((global->nr_ids & IMSIC_MIN_ID) != IMSIC_MIN_ID)) {
        vmm_lerror(node->name, "invalid number of interrupt identities\n");
        return VMM_ERR_INVALID;
    }

    /* Check if IPIs are slow */
    private->slow_ipi = vmm_device_tree_getattr(node, "riscv,slow-ipi") ? TRUE : FALSE;

    /* Compute base address */
    rc                = vmm_device_tree_regaddr(node, &global->base_addr, 0);

    if (rc) {
        vmm_lerror(node->name, "first MMIO resource not found\n");
        return rc;
    }

    global->base_addr &= ~(BIT(global->guest_index_bits + global->hart_index_bits + IMSIC_MMIO_PAGE_SHIFT) - 1);
    global->base_addr &= ~((BIT(global->group_index_bits) - 1) << global->group_index_shift);

    /* Find number of MMIO register sets */
    while (!vmm_device_tree_regaddr(node, &base_addr, private->num_mmios)) {
        private->num_mmios++;
    }

    /* Allocate MMIO register sets */
    private->mmios = vmm_calloc(private->num_mmios, sizeof(*mmio));

    if (!private->mmios) {
        rc = VMM_ERR_NOMEM;
        goto out_free_priv;
    }

    /* Parse and map MMIO register sets */
    for (i = 0; i < private->num_mmios; i++) {
        mmio = &private->mmios[i];

        rc   = vmm_device_tree_regaddr(node, &mmio->pa, i);

        if (rc) {
            vmm_lerror(node->name, "unable to parse MMIO addr of regset %d\n", i);
            goto out_iounmap;
        }

        rc = vmm_device_tree_regsize(node, &mmio->size, i);

        if (rc) {
            vmm_lerror(node->name, "unable to parse MMIO size of regset %d\n", i);
            goto out_iounmap;
        }

        base_addr = mmio->pa;
        base_addr &= ~(BIT(global->guest_index_bits + global->hart_index_bits + IMSIC_MMIO_PAGE_SHIFT) - 1);
        base_addr &= ~((BIT(global->group_index_bits) - 1) << global->group_index_shift);

        if (base_addr != global->base_addr) {
            rc = VMM_ERR_INVALID;
            vmm_lerror(node->name, "address mismatch for regset %d\n", i);
            goto out_iounmap;
        }

        tmp = BIT(global->guest_index_bits) - 1;

        if ((mmio->size / IMSIC_MMIO_PAGE_SZ) & tmp) {
            rc = VMM_ERR_INVALID;
            vmm_lerror(node->name, "size mismatch for regset %d\n", i);
            goto out_iounmap;
        }

        rc = vmm_device_tree_request_regmap(node, &base_virt, i, "RISC-V IMSIC");

        if (rc) {
            vmm_lerror(node->name, "unable to map MMIO regset %d\n", i);
            goto out_iounmap;
        }

        mmio->va = (void *)base_virt;
    }

    /* Initialize interrupt identity management */
    rc = imsic_ids_init(private);

    if (rc) {
        vmm_lerror(node->name, "failed to initialize interrupt management\n");
        goto out_iounmap;
    }

    /* Configure handlers for target CPUs */
    for (i = 0; i < nr_parent_irqs; i++) {
        struct vmm_device_tree_phandle_args parent;
        uint64_t                            reloff;
        uint32_t                            j, cpu, hartid;

        if (vmm_device_tree_irq_parse_one(node, i, &parent)) {
            vmm_lwarning(node->name, "failed to parse parent irq%d\n", i);
            continue;
        }

        /*
         * Skip interrupt pages other than external interrupts for
         * out privilege level.
         */
        if (parent.args[0] != IRQ_S_EXT) {
            vmm_lwarning(node->name, "invalid hw_irq_num for parent irq%d\n", i);
            continue;
        }

        rc = riscv_node_to_hartid(parent.np->parent, &hartid);

        if (rc) {
            vmm_lwarning(node->name, "hart ID for parent irq%d not found\n", i);
            continue;
        }

        rc = vmm_smp_map_cpuid(hartid, &cpu);

        if (rc) {
            vmm_lwarning(node->name, "invalid cpuid for parent irq%d\n", i);
            continue;
        }

        /* Find parent domain and map interrupt */
        if (!imsic_parent_irq && vmm_device_tree_irq_domain_find(parent.np)) {
            imsic_parent_irq = vmm_device_tree_irq_parse_map(node, i);
        }

        /* Find MMIO location of MSI page */
        mmio   = NULL;
        reloff = i * BIT(global->guest_index_bits) * IMSIC_MMIO_PAGE_SZ;

        for (j = 0; private->num_mmios; j++) {
            if (reloff < private->mmios[j].size) {
                mmio = &private->mmios[j];
                break;
            }

            reloff -= private->mmios[j].size;
        }

        if (!mmio) {
            vmm_lwarning(node->name, "MMIO not found for parent irq%d\n", i);
            continue;
        }

        handler = &per_cpu(imsic_handlers, cpu);

        if (handler->private) {
            vmm_lwarning(node->name, "CPU%d handler already configured.\n", cpu);
            goto done;
        }

        vmm_cpumask_set_cpu(cpu, &private->lmask);
        handler->local.msi_pa = mmio->pa + reloff;
        handler->local.msi_va = mmio->va + reloff;
        handler->private      = private;

    done:
        nr_handlers++;
    }

    if (nr_handlers == 0) {
        vmm_lerror(node->name, "Found no suitable handler\n");
        rc = VMM_ERR_NODEV;
        goto out_ids_cleanup;
    }

    /* Initialize IPI domain */
    rc = imsic_ipi_domain_init(private);

    if (rc) {
        vmm_lerror(node->name, "Failed to initialize IPI domain\n");
        goto out_ids_cleanup;
    }

    /* Initialize IRQ and MSI domains */
    rc = imsic_irq_domains_init(private, node);

    if (rc) {
        vmm_lerror(node->name, "Failed to initialize IRQ and MSI domains\n");
        goto out_ipi_domain_cleanup;
    }

    /* Setup cpu_hotplug state */
    vmm_cpu_hotplug_register(&imsic_cpu_hotplug, TRUE);

    /*
     * Only one IMSIC instance allowed in a platform for clean
     * implementation of SMP IRQ affinity and per-CPU IPIs.
     *
     * This means on a multi-socket (or multi-die) platform we
     * will have multiple MMIO regions for one IMSIC instance.
     */
    imsic_init_done = true;

    vmm_init_printf("%s:  hart-index-bits: %d,  guest-index-bits: %d\n", node->name, global->hart_index_bits, global->guest_index_bits);
    vmm_init_printf("%s: group-index-bits: %d, group-index-shift: %d\n", node->name, global->group_index_bits, global->group_index_shift);
    vmm_init_printf("%s: mapped %d interrupts for %d CPUs at 0x%" PRIPADDR "\n", node->name, global->nr_ids, nr_handlers, global->base_addr);

    if (private->ipi_lsync_id) {
        vmm_init_printf("%s: enable/disable sync using interrupt %d\n", node->name, private->ipi_lsync_id);
    }

    if (private->ipi_id) {
        vmm_init_printf("%s: providing IPIs using interrupt %d\n", node->name, private->ipi_id);
    }

    return VMM_OK;

out_ipi_domain_cleanup:
    imsic_ipi_domain_cleanup(private);
out_ids_cleanup:
    imsic_ids_cleanup(private);
out_iounmap:

    for (i = 0; i < private->num_mmios; i++) {
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (private->mmios[i].va) {
            vmm_device_tree_regunmap_release(node, (virtual_addr_t) private->mmios[i].va, i);
        }
    }

    vmm_free(private->mmios);
out_free_priv:
    vmm_free(private);
    return rc;
}

VMM_HOST_IRQ_INIT_DECLARE(riscvimsic, "riscv,imsics", imsic_init);
