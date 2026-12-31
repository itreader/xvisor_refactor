/**
 * Copyright (c) 2017 Bhargav Shah.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 *
 * @file arm-smmu.c
 * @author Bhargav Shah (bhargavshah1988@gmail.com)
 * @author Anup Patel (anup@brainfault.org)
 * @brief IOMMU driver for ARM SMMU v1/v2
 *
 * The source has been adapted from Linux
 * drivers/iommu/arm-smmu.c
 *
 * Copyright (C) 2013 ARM Limited
 *
 * The original code is licensed under the GPL.
 */

#include <arch_atomic.h>
#include <libs/bitmap.h>
#include <libs/list.h>
#include <libs/mathlib.h>
#include <vmm_delay.h>
#include <vmm_device_tree.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_iommu.h>
#include <vmm_macros.h>
#include <vmm_mutex.h>
#include <vmm_platform.h>
#include <vmm_spinlocks.h>

#include "arm-smmu-regs.h"
#include "io-page_table.h"

#define ARM_MMU500_ACTLR_CPRE       (1 << 1)

#define ARM_MMU500_ACR_CACHE_LOCK   (1 << 26)
#define ARM_MMU500_ACR_S2CRB_TLBEN  (1 << 10)
#define ARM_MMU500_ACR_SMTNMB_TLBEN (1 << 8)

#define TLB_LOOP_TIMEOUT            1000000 /* 1s! */
#define TLB_SPIN_COUNT              10

/* Maximum number of context banks per SMMU */
#define ARM_SMMU_MAX_CBS            128

/* SMMU global address space */
#define ARM_SMMU_GR0(smmu)          ((smmu)->base)
#define ARM_SMMU_GR1(smmu)          ((smmu)->base + (1 << (smmu)->pgshift))

/*
 * SMMU global address space with conditional offset to access secure
 * aliases of non-secure registers (e.g. nsCR0: 0x400, nsGFSR: 0x448,
 * nsGFSYNR0: 0x450)
 */
#define ARM_SMMU_GR0_NS(smmu)       ((smmu)->base + ((smmu->options & ARM_SMMU_OPT_SECURE_CFG_ACCESS) ? 0x400 : 0))

/*
 * Some 64-bit registers only make sense to write atomically, but in such
 * cases all the data relevant to AArch32 formats lies within the lower word,
 * therefore this actually makes more sense than it might first appear.
 */
#ifdef CONFIG_64BIT
#define smmu_write_atomic_lq vmm_writeq_relaxed
#else
#define smmu_write_atomic_lq vmm_writel_relaxed
#endif

/* Translation context bank */
#define ARM_SMMU_CB(smmu, n) ((smmu)->cb_base + ((n) << (smmu)->pgshift))

enum arm_smmu_arch_version {
    ARM_SMMU_V1,
    ARM_SMMU_V1_64K,
    ARM_SMMU_V2,
};

enum arm_smmu_implementation {
    GENERIC_SMMU,
    ARM_MMU500,
    CAVIUM_SMMUV2,
};

struct arm_smmu_smr {
    uint16_t mask;
    uint16_t id;
    bool     valid;
};

struct arm_smmu_s2cr {
    int                        count;
    enum arm_smmu_s2cr_type    type;
    enum arm_smmu_s2cr_privcfg privcfg;
    uint8_t                    cbndx;
};

#define s2cr_init_val                                                                                                                                \
    (struct arm_smmu_s2cr)                                                                                                                           \
    {                                                                                                                                                \
        .type = disable_bypass ? S2CR_TYPE_FAULT : S2CR_TYPE_BYPASS,                                                                                 \
    }

struct arm_smmu_cb {
    uint64_t             ttbr[2];
    uint32_t             tcr[2];
    uint32_t             mair[2];
    struct arm_smmu_cfg *cfg;
};

struct arm_smmu_device {
    list_head_t             list;
    vmm_device_tree_node_t *node;

#define ARM_SMMU_FEAT_COHERENT_WALK   (1 << 0)
#define ARM_SMMU_FEAT_STREAM_MATCH    (1 << 1)
#define ARM_SMMU_FEAT_TRANS_S1        (1 << 2)
#define ARM_SMMU_FEAT_TRANS_S2        (1 << 3)
#define ARM_SMMU_FEAT_TRANS_NESTED    (1 << 4)
#define ARM_SMMU_FEAT_TRANS_OPS       (1 << 5)
#define ARM_SMMU_FEAT_VMID16          (1 << 6)
#define ARM_SMMU_FEAT_FMT_AARCH64_4K  (1 << 7)
#define ARM_SMMU_FEAT_FMT_AARCH64_16K (1 << 8)
#define ARM_SMMU_FEAT_FMT_AARCH64_64K (1 << 9)
#define ARM_SMMU_FEAT_FMT_AARCH32_L   (1 << 10)
#define ARM_SMMU_FEAT_FMT_AARCH32_S   (1 << 11)
#define ARM_SMMU_FEAT_EXIDS           (1 << 12)
    uint32_t features;

#define ARM_SMMU_OPT_SECURE_CFG_ACCESS (1 << 0)
    uint32_t                     options;
    enum arm_smmu_arch_version   version;
    enum arm_smmu_implementation model;

    void           *base;
    physical_addr_t reg_pa;
    physical_size_t reg_size;
    void           *cb_base;

    uint32_t  num_global_irqs;
    uint32_t  num_context_irqs;
    uint32_t *irqs;

    uint16_t              num_mapping_groups;
    uint16_t              streamid_mask;
    uint16_t              smr_mask_mask;
    struct arm_smmu_smr  *smrs;
    struct arm_smmu_s2cr *s2crs;
    vmm_mutex_t           stream_map_mutex;

    uint32_t num_s2_context_banks;
    uint32_t num_context_banks;
    uint32_t pgshift;
    DECLARE_BITMAP(context_map, ARM_SMMU_MAX_CBS);
    struct arm_smmu_cb *cbs;
    atomic_t            irptndx;

    uint32_t cavium_id_base; /* Specific to Cavium */

    uint64_t ipa_size;
    uint64_t pa_size;
    uint64_t va_size;
    uint64_t pgsize_bitmap;

    vmm_spinlock_t global_sync_lock;

    vmm_iommu_controller_t controller;
};

enum arm_smmu_context_fmt {
    ARM_SMMU_CTX_FMT_NONE,
    ARM_SMMU_CTX_FMT_AARCH64,
    ARM_SMMU_CTX_FMT_AARCH32_L,
    ARM_SMMU_CTX_FMT_AARCH32_S,
};

struct arm_smmu_cfg {
    uint8_t cbndx;
    uint8_t irptndx;

    union {
        uint16_t asid;
        uint16_t vmid;
    };

    uint32_t                  cbar;
    enum arm_smmu_context_fmt fmt;
};

#define INVALID_IRPTNDX 0xff

enum arm_smmu_domain_stage {
    ARM_SMMU_DOMAIN_S1 = 0,
    ARM_SMMU_DOMAIN_S2,
    ARM_SMMU_DOMAIN_NESTED,
    ARM_SMMU_DOMAIN_BYPASS,
};

struct arm_smmu_domain {
    struct arm_smmu_device        *smmu;
    struct io_page_table_ops      *page_table_ops;
    const struct iommu_gather_ops *tlb_ops;
    struct arm_smmu_cfg            cfg;
    enum arm_smmu_domain_stage     stage;
    vmm_mutex_t                    init_mutex; /* Protects smmu pointer */
    vmm_spinlock_t                 cb_lock;    /* Serialises ATS1* ops and TLB syncs */
    vmm_iommu_domain_t             domain;
};

struct arm_smmu_sid {
    uint32_t sid;
    uint32_t mask;
    int      sme;
};

struct arm_smmu_archdata {
    struct arm_smmu_device *smmu;
    struct arm_smmu_sid    *sids;
    uint32_t                num_sid;

    /* io_xxx only updated at time of attaching device */
    vmm_device_t       *io_dev;
    vmm_iommu_domain_t *io_domain;
};

struct arm_smmu_option_prop {
    uint32_t    opt;
    const char *prop;
};

static atomic_t cavium_smmu_context_count = ARCH_ATOMIC_INITIALIZER(0);
static DEFINE_SPINLOCK(smmu_devices_lock);
static LIST_HEAD(smmu_devices);
static bool disable_bypass                            = FALSE;

static struct arm_smmu_option_prop arm_smmu_options[] = {
    {ARM_SMMU_OPT_SECURE_CFG_ACCESS, "calxeda,smmu-secure-config-access"},
    {0,                              NULL                               },
};

/**
 * @brief 由通用 IOMMU 域取得 SMMU 私有域
 *
 * @details 通过 container_of() 把内嵌的 vmm_iommu_domain_t 成员还原为
 *          所属的 arm_smmu_domain。
 *
 * @param[in] dom 通用 IOMMU 域指针
 *
 * @return 对应的 SMMU 私有域指针
 */

static struct arm_smmu_domain *to_smmu_domain(vmm_iommu_domain_t *dom)
{
    return container_of(dom, struct arm_smmu_domain, domain);
}

/**
 * @brief 由通用 IOMMU 控制器取得 SMMU 设备
 *
 * @details 通过 container_of() 把内嵌的 vmm_iommu_controller_t 成员还原为
 *          所属的 arm_smmu_device。
 *
 * @param[in] ct 通用 IOMMU 控制器指针
 *
 * @return 对应的 SMMU 设备指针
 */

static struct arm_smmu_device *to_smmu_device(vmm_iommu_controller_t *ct)
{
    return container_of(ct, struct arm_smmu_device, controller);
}

/**
 * @brief 解析设备树中的驱动选项
 *
 * @details 依次检查 arm_smmu_options 表中的每个属性名，若设备树节点存在
 *          该属性，则把对应的选项位加入 smmu->options 并打印日志；遇到
 *          选项值为 0 的表项结束遍历。
 *
 * @param[in,out] smmu SMMU 设备
 */

static void parse_driver_options(struct arm_smmu_device *smmu)
{
    int i = 0;

    do {
        if (vmm_device_tree_getattr(smmu->node, arm_smmu_options[i].prop)) {
            smmu->options |= arm_smmu_options[i].opt;
            vmm_linfo(smmu->node->name, "arm-smmu: option %s\n", arm_smmu_options[i].prop);
        }
    } while (arm_smmu_options[++i].opt);
}

/**
 * @brief 将第 idx 个流匹配寄存器写入硬件
 *
 * @details 用软件状态 smrs[idx] 的 id 与 mask 拼出寄存器值；当硬件不支持
 *          显式 ID 且该表项有效时置 SMR_VALID 位，然后写入全局寄存器区。
 *          ID 与 mask 的位宽由硬件探测得到。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] idx 流匹配表项索引
 */

static void arm_smmu_write_smr(struct arm_smmu_device *smmu, int idx)
{
    struct arm_smmu_smr *smr = smmu->smrs + idx;
    uint32_t             reg = smr->id << SMR_ID_SHIFT | smr->mask << SMR_MASK_SHIFT;

    if (!(smmu->features & ARM_SMMU_FEAT_EXIDS) && smr->valid) {
        reg |= SMR_VALID;
    }

    vmm_writel_relaxed(reg, ARM_SMMU_GR0(smmu) + ARM_SMMU_GR0_SMR(idx));
}

/**
 * @brief 将第 idx 个流到上下文寄存器写入硬件
 *
 * @details 由 s2crs[idx] 的 type、cbndx 与 privcfg 拼出寄存器值；当硬件支持
 *          显式 ID 且对应 SMR 有效时置 S2CR_EXIDVALID 位，然后写入全局
 *          寄存器区。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] idx 流到上下文表项索引
 */

static void arm_smmu_write_s2cr(struct arm_smmu_device *smmu, int idx)
{
    struct arm_smmu_s2cr *s2cr = smmu->s2crs + idx;
    uint32_t              reg  = (s2cr->type & S2CR_TYPE_MASK) << S2CR_TYPE_SHIFT | (s2cr->cbndx & S2CR_CBNDX_MASK) << S2CR_CBNDX_SHIFT |
                   (s2cr->privcfg & S2CR_PRIVCFG_MASK) << S2CR_PRIVCFG_SHIFT;

    if (smmu->features & ARM_SMMU_FEAT_EXIDS && smmu->smrs && smmu->smrs[idx].valid) {
        reg |= S2CR_EXIDVALID;
    }

    vmm_writel_relaxed(reg, ARM_SMMU_GR0(smmu) + ARM_SMMU_GR0_S2CR(idx));
}

/**
 * @brief 写入第 idx 组流映射表项
 *
 * @details 先写 S2CR；若设备具有 SMR 表，再写对应的 SMR，使寄存器和软件
 *          状态保持一致。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] idx 表项索引
 */

static void arm_smmu_write_sme(struct arm_smmu_device *smmu, int idx)
{
    arm_smmu_write_s2cr(smmu, idx);

    if (smmu->smrs) {
        arm_smmu_write_smr(smmu, idx);
    }
}

/**
 * @brief 探测 SMR 中 ID 与 mask 字段的有效位宽
 *
 * @details 设备没有 SMR 表时直接返回。分别向 SMR0 写入全 1 的 ID 字段和
 *          mask 字段并回读，依据硬件保留的位得到 streamid_mask 与
 *          smr_mask_mask，供后续校验设备流 ID 是否越界。由于 mask 字段
 *          宽度依赖 sCR0_EXIDENABLE，本函数必须在写 sCR0 之后调用。
 *
 * @param[in,out] smmu SMMU 设备
 */
static void arm_smmu_test_smr_masks(struct arm_smmu_device *smmu)
{
    void    *gr0_base = ARM_SMMU_GR0(smmu);
    uint32_t smr;

    if (!smmu->smrs) {
        return;
    }

    /*
     * SMR.ID bits may not be preserved if the corresponding MASK
     * bits are set, so check each one separately. We can reject
     * masters later if they try to claim IDs outside these masks.
     */
    smr = smmu->streamid_mask << SMR_ID_SHIFT;
    vmm_writel_relaxed(smr, gr0_base + ARM_SMMU_GR0_SMR(0));
    smr                 = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_SMR(0));
    smmu->streamid_mask = smr >> SMR_ID_SHIFT;

    smr                 = smmu->streamid_mask << SMR_MASK_SHIFT;
    vmm_writel_relaxed(smr, gr0_base + ARM_SMMU_GR0_SMR(0));
    smr                 = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_SMR(0));
    smmu->smr_mask_mask = smr >> SMR_MASK_SHIFT;
}

/**
 * @brief 复位第 idx 组流映射表项
 *
 * @details 向 S2CR 写入类型 0x3（FAULT），向 SMR 写入 0，使该表项在设备
 *          复位后不匹配任何流且不转发到上下文。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] idx 表项索引
 */

static void arm_smmu_reset_sme(struct arm_smmu_device *smmu, int idx)
{
    uint32_t reg;
    reg = (0x3 << S2CR_TYPE_SHIFT);
    vmm_writel_relaxed(reg, ARM_SMMU_GR0(smmu) + ARM_SMMU_GR0_S2CR(idx));

    reg = 0x00;
    vmm_writel_relaxed(reg, ARM_SMMU_GR0(smmu) + ARM_SMMU_GR0_SMR(idx));
}

/**
 * @brief 为流 ID 查找可用的流映射表项
 *
 * @details 设备没有 SMR 表（流索引模式）时直接以 id 为索引返回。否则遍历
 *          全部表项：记录首个空闲项；若已有表项完全覆盖新请求则复用该项；
 *          若存在任何非完全覆盖的重叠则说明会与已有流冲突，返回
 *          VMM_ERR_INVALID。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] id 流 ID
 * @param[in] mask 流 ID 掩码
 *
 * @return 可复用的表项索引；无空闲项返回 -1；冲突返回 VMM_ERR_INVALID
 */

static int arm_smmu_find_sme(struct arm_smmu_device *smmu, uint16_t id, uint16_t mask)
{
    struct arm_smmu_smr *smrs = smmu->smrs;
    int                  i, free_idx = -1;

    /* Stream indexing is blissfully easy */
    if (!smrs) {
        return id;
    }

    /* Validating SMRs is... less so */
    for (i = 0; i < smmu->num_mapping_groups; ++i) {
        if (!smrs[i].valid) {
            /*
             * Note the first free entry we come across, which
             * we'll claim in the end if nothing else matches.
             */
            if (free_idx < 0) {
                free_idx = i;
            }

            continue;
        }

        /*
         * If the new entry is _entirely_ matched by an existing entry,
         * then reuse that, with the guarantee that there also cannot
         * be any subsequent conflicting entries. In normal use we'd
         * expect simply identical entries for this case, but there's
         * no harm in accommodating the generalisation.
         */
        if ((mask & smrs[i].mask) == mask && !((id ^ smrs[i].id) & ~smrs[i].mask)) {
            return i;
        }

        /*
         * If the new entry has any other overlap with an existing one,
         * though, then there always exists at least one stream ID
         * which would cause a conflict, and we can't allow that risk.
         */
        if (!((id ^ smrs[i].id) & ~(smrs[i].mask | mask))) {
            return VMM_ERR_INVALID;
        }
    }

    return free_idx;
}

/**
 * @brief 释放第 idx 个流映射表项的一次引用
 *
 * @details 递减 s2crs[idx].count；仍有其他使用者时返回 FALSE。计数归零后
 *          把 S2CR 恢复为初始值，并使对应 SMR 失效。
 *
 * @param[in,out] smmu SMMU 设备
 * @param[in] idx 表项索引
 *
 * @return 表项已完全释放返回 TRUE；仍被其他主设备共享返回 FALSE
 */

static bool arm_smmu_free_sme(struct arm_smmu_device *smmu, int idx)
{
    if (--smmu->s2crs[idx].count) {
        return FALSE;
    }

    smmu->s2crs[idx] = s2cr_init_val;

    if (smmu->smrs) {
        smmu->smrs[idx].valid = 0;
    }

    return TRUE;
}

/**
 * @brief 释放一个主设备占用的全部流映射表项
 *
 * @details 在 stream_map_mutex 保护下遍历该设备的所有流 ID，对已分配表项
 *          调用 arm_smmu_free_sme()；若该表项已无其他使用者则同步写入硬件
 *          并把软件记录置为 -1。
 *
 * @param[in,out] archdata 主设备的 SMMU 架构数据
 */

static void arm_smmu_master_free_smes(struct arm_smmu_archdata *archdata)
{
    struct arm_smmu_device *smmu = archdata->smmu;
    int                     i;

    vmm_mutex_lock(&smmu->stream_map_mutex);

    for (i = 0; i < archdata->num_sid; i++) {
        if ((archdata->sids[i].sme > -1) && arm_smmu_free_sme(smmu, archdata->sids[i].sme)) {
            arm_smmu_write_sme(smmu, archdata->sids[i].sme);
            archdata->sids[i].sme = -1;
        }
    }

    vmm_mutex_unlock(&smmu->stream_map_mutex);
}

/**
 * @brief 在位图中分配一个空闲位
 *
 * @details 从 start 开始查找 [start, end) 内第一个零位并原子置位；若在查找
 *          与置位之间被抢占导致置位失败则重新查找，直到成功或到达 end。
 *          调用者需自行保证互斥。
 *
 * @param[in,out] map 位图
 * @param[in] start 起始位
 * @param[in] end 结束位（不含）
 *
 * @return 分配到的位索引；无空闲位时返回 VMM_ERR_NOSPC
 */

static int __arm_smmu_alloc_bitmap(uint64_t *map, int start, int end)
{
    int idx;

    do {
        idx = find_next_zero_bit(map, end, start);

        if (idx == end) {
            return VMM_ERR_NOSPC;
        }
    } while (test_and_set_bit(idx, map));

    return idx;
}

/**
 * @brief 释放位图中的指定位
 *
 * @details 清除 map 中索引 idx 对应的位，调用者需自行保证互斥。
 *
 * @param[in,out] map 位图
 * @param[in] idx 待释放的位索引
 */

static void __arm_smmu_free_bitmap(uint64_t *map, int idx)
{
    clear_bit(idx, map);
}

/**
 * @brief 等待 TLB 失效操作完成
 *
 * @details 先向 sync 寄存器写 0 触发同步，然后轮询 status 的 GSACTIVE 位：
 *          每轮自旋 TLB_SPIN_COUNT 次并调用 arch_cpu_relax()，未完成则按
 *          指数增长的延时重试，总时长上限约 1 秒。超时后打印死锁告警。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] sync 同步命令寄存器地址
 * @param[in] status 同步状态寄存器地址
 */
static void __arm_smmu_tlb_sync(struct arm_smmu_device *smmu, void *sync, void *status)
{
    uint32_t spin_cnt, delay;

    vmm_writel_relaxed(0, sync);

    for (delay = 1; delay < TLB_LOOP_TIMEOUT; delay *= 2) {
        for (spin_cnt = TLB_SPIN_COUNT; spin_cnt > 0; spin_cnt--) {
            if (!(vmm_readl_relaxed(status) & sTLBGSTATUS_GSACTIVE)) {
                return;
            }

            arch_cpu_relax();
        }

        vmm_udelay(delay);
    }

    vmm_lerror(smmu->node->name, "TLB sync timed out -- SMMU may be deadlocked\n");
}

/**
 * @brief 执行全局 TLB 同步
 *
 * @details 在 global_sync_lock 保护并关中断的前提下，对全局 sTLBGSYNC 与
 *          sTLBGSTATUS 寄存器调用 __arm_smmu_tlb_sync()。
 *
 * @param[in] smmu SMMU 设备
 */

static void arm_smmu_tlb_sync_global(struct arm_smmu_device *smmu)
{
    void       *base = ARM_SMMU_GR0(smmu);
    irq_flags_t flags;

    vmm_spin_lock_irq_save(&smmu->global_sync_lock, flags);
    __arm_smmu_tlb_sync(smmu, base + ARM_SMMU_GR0_sTLBGSYNC, base + ARM_SMMU_GR0_sTLBGSTATUS);
    vmm_spin_unlock_irq_restore(&smmu->global_sync_lock, flags);
}

/**
 * @brief 执行指定域的上下文 TLB 同步
 *
 * @details cookie 为 arm_smmu_domain 指针；在其 cb_lock 保护并关中断的
 *          前提下，对上下文基址的 CB_TLBSYNC 与 CB_TLBSTATUS 调用
 *          __arm_smmu_tlb_sync()。
 *
 * @param[in] cookie SMMU 私有域指针
 */

static void arm_smmu_tlb_sync_context(void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;
    struct arm_smmu_device *smmu        = smmu_domain->smmu;
    void                   *base        = ARM_SMMU_CB(smmu, smmu_domain->cfg.cbndx);
    irq_flags_t             flags;

    vmm_spin_lock_irq_save(&smmu_domain->cb_lock, flags);
    __arm_smmu_tlb_sync(smmu, base + ARM_SMMU_CB_TLBSYNC, base + ARM_SMMU_CB_TLBSTATUS);
    vmm_spin_unlock_irq_restore(&smmu_domain->cb_lock, flags);
}

/**
 * @brief 以全局同步方式完成 VMID 相关 TLB 操作
 *
 * @details 从 cookie 取出 SMMU 私有域，对其所属 SMMU 调用
 *          arm_smmu_tlb_sync_global()。用于 v1 硬件的 stage-2 刷新。
 *
 * @param[in] cookie SMMU 私有域指针
 */

static void arm_smmu_tlb_sync_vmid(void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;

    arm_smmu_tlb_sync_global(smmu_domain->smmu);
}

/**
 * @brief 失效 stage-1 上下文的全部 TLB 项
 *
 * @details 向对应上下文基址的 CB_S1_TLBIASID 写入该上下文的 ASID，随后调用
 *          arm_smmu_tlb_sync_context() 等待刷新完成。
 *
 * @param[in] cookie SMMU 私有域指针
 */

static void arm_smmu_tlb_inv_context_s1(void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;
    struct arm_smmu_cfg    *cfg         = &smmu_domain->cfg;
    void                   *base        = ARM_SMMU_CB(smmu_domain->smmu, cfg->cbndx);

    vmm_writel_relaxed(cfg->asid, base + ARM_SMMU_CB_S1_TLBIASID);
    arm_smmu_tlb_sync_context(cookie);
}

/**
 * @brief 失效 stage-2 域的 TLB 项
 *
 * @details 向全局 GR0_TLBIVMID 写入该域的 VMID，然后执行全局 TLB 同步。
 *
 * @param[in] cookie SMMU 私有域指针
 */

static void arm_smmu_tlb_inv_context_s2(void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;
    struct arm_smmu_device *smmu        = smmu_domain->smmu;
    void                   *base        = ARM_SMMU_GR0(smmu);

    vmm_writel_relaxed(smmu_domain->cfg.vmid, base + ARM_SMMU_GR0_TLBIVMID);
    arm_smmu_tlb_sync_global(smmu);
}

/**
 * @brief 按地址区间失效 TLB，不等待完成
 *
 * @details 由 cbar 判断是否为 stage-1。stage-1 时根据上下文格式选择
 *          CB_S1_TLBIVA/TLBIVAL：AArch32 格式清除地址低位后合入 ASID 并
 *          逐 granule 写 32 位寄存器；AArch64 格式把地址右移 12 位、把
 *          ASID 放到高 16 位并逐 granule 写 64 位寄存器。stage-2 时把地址
 *          右移 12 位后逐 granule 原子写入 CB_S2_TLBIIPAS2/TLBIIPAS2L。
 *          leaf 决定使用失效单页还是失效表项的寄存器。
 *
 * @param[in] iova 起始地址
 * @param[in] size 失效长度
 * @param[in] granule 页粒度
 * @param[in] leaf 是否为叶子页表项
 * @param[in] cookie SMMU 私有域指针
 */

static void arm_smmu_tlb_inv_range_nosync(uint64_t iova, size_t size, size_t granule, bool leaf, void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;
    struct arm_smmu_cfg    *cfg         = &smmu_domain->cfg;
    bool                    stage1      = cfg->cbar != CBAR_TYPE_S2_TRANS;
    void                   *reg         = ARM_SMMU_CB(smmu_domain->smmu, cfg->cbndx);

    if (stage1) {
        reg += leaf ? ARM_SMMU_CB_S1_TLBIVAL : ARM_SMMU_CB_S1_TLBIVA;

        if (cfg->fmt != ARM_SMMU_CTX_FMT_AARCH64) {
            iova &= ~12UL;
            iova |= cfg->asid;

            do {
                vmm_writel_relaxed(iova, reg);
                iova += granule;
            } while (size -= granule);
        } else {
            iova >>= 12;
            iova |= (uint64_t)cfg->asid << 48;

            do {
                vmm_writeq_relaxed(iova, reg);
                iova += granule >> 12;
            } while (size -= granule);
        }
    } else {
        reg += leaf ? ARM_SMMU_CB_S2_TLBIIPAS2L : ARM_SMMU_CB_S2_TLBIIPAS2;
        iova >>= 12;

        do {
            smmu_write_atomic_lq(iova, reg);
            iova += granule >> 12;
        } while (size -= granule);
    }
}

/**
 * @brief 按 VMID 失效 TLB，不等待完成
 *
 * @details 从 cookie 取出域，向全局 GR0_TLBIVMID 写入其 VMID。v1 硬件的
 *          stage-2 刷新不区分地址区间，因此忽略 iova、size、granule 与
 *          leaf 参数，真正的同步由 arm_smmu_tlb_sync_vmid() 完成。
 *
 * @param[in] iova 起始地址（未使用）
 * @param[in] size 长度（未使用）
 * @param[in] granule 粒度（未使用）
 * @param[in] leaf 是否为叶子页表项（未使用）
 * @param[in] cookie SMMU 私有域指针
 */
static void arm_smmu_tlb_inv_vmid_nosync(uint64_t iova, size_t size, size_t granule, bool leaf, void *cookie)
{
    struct arm_smmu_domain *smmu_domain = cookie;
    void                   *base        = ARM_SMMU_GR0(smmu_domain->smmu);

    vmm_writel_relaxed(smmu_domain->cfg.vmid, base + ARM_SMMU_GR0_TLBIVMID);
}

static const struct iommu_gather_ops arm_smmu_s1_tlb_ops = {
    .tlb_flush_all = arm_smmu_tlb_inv_context_s1,
    .tlb_add_flush = arm_smmu_tlb_inv_range_nosync,
    .tlb_sync      = arm_smmu_tlb_sync_context,
};

static const struct iommu_gather_ops arm_smmu_s2_tlb_ops_v2 = {
    .tlb_flush_all = arm_smmu_tlb_inv_context_s2,
    .tlb_add_flush = arm_smmu_tlb_inv_range_nosync,
    .tlb_sync      = arm_smmu_tlb_sync_context,
};

static const struct iommu_gather_ops arm_smmu_s2_tlb_ops_v1 = {
    .tlb_flush_all = arm_smmu_tlb_inv_context_s2,
    .tlb_add_flush = arm_smmu_tlb_inv_vmid_nosync,
    .tlb_sync      = arm_smmu_tlb_sync_vmid,
};

/**
 * @brief 上下文故障中断处理
 *
 * @details dev 为发生故障的通用 IOMMU 域。读取上下文 FSR，无 FSR_FAULT
 *          标志时返回 VMM_IRQ_NONE；否则读取 FSYNR0 与 FAR，打印故障
 *          信息（FSR、IOVA、FSYNR、上下文号）并写回 FSR 清除故障，返回
 *          VMM_IRQ_HANDLED。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev 发生故障的 IOMMU 域
 *
 * @return 处理了故障返回 VMM_IRQ_HANDLED；非本设备故障返回 VMM_IRQ_NONE
 */

static vmm_irq_return_t arm_smmu_context_fault(int irq, void *dev)
{
    uint32_t                fsr, fsynr;
    uint64_t                iova;
    vmm_iommu_domain_t     *domain      = dev;
    struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
    struct arm_smmu_cfg    *cfg         = &smmu_domain->cfg;
    struct arm_smmu_device *smmu        = smmu_domain->smmu;
    void                   *cb_base;

    cb_base = ARM_SMMU_CB(smmu, cfg->cbndx);
    fsr     = vmm_readl_relaxed(cb_base + ARM_SMMU_CB_FSR);

    if (!(fsr & FSR_FAULT)) {
        return VMM_IRQ_NONE;
    }

    fsynr = vmm_readl_relaxed(cb_base + ARM_SMMU_CB_FSYNR0);
    iova  = vmm_readq_relaxed(cb_base + ARM_SMMU_CB_FAR);

    vmm_lerror(smmu->node->name, "Unhandled context fault: fsr=0x%x, iova=0x%08lx, fsynr=0x%x, cb=%d\n", fsr, iova, fsynr, cfg->cbndx);

    vmm_writel(fsr, cb_base + ARM_SMMU_CB_FSR);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 全局故障中断处理
 *
 * @details dev 为 SMMU 设备。从非安全别名读取 GFSR 及 GFSYNR0~2，GFSR 为 0
 *          时返回 VMM_IRQ_NONE；否则用 lerror_once 打印一次故障信息并写回
 *          GFSR 清除，返回 VMM_IRQ_HANDLED。
 *
 * @param[in] irq 中断号（未使用）
 * @param[in] dev SMMU 设备
 *
 * @return 处理了故障返回 VMM_IRQ_HANDLED；非本设备故障返回 VMM_IRQ_NONE
 */

static vmm_irq_return_t arm_smmu_global_fault(int irq, void *dev)
{
    uint32_t                gfsr, gfsynr0, gfsynr1, gfsynr2;
    struct arm_smmu_device *smmu     = dev;
    void                   *gr0_base = ARM_SMMU_GR0_NS(smmu);

    gfsr                             = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_sGFSR);
    gfsynr0                          = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_sGFSYNR0);
    gfsynr1                          = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_sGFSYNR1);
    gfsynr2                          = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_sGFSYNR2);

    if (!gfsr) {
        return VMM_IRQ_NONE;
    }

    vmm_lerror_once(smmu->node->name, "Unexpected global fault, this could be serious\n");
    vmm_lerror_once(smmu->node->name, "\tGFSR 0x%08x, GFSYNR0 0x%08x, GFSYNR1 0x%08x, GFSYNR2 0x%08x\n", gfsr, gfsynr0, gfsynr1, gfsynr2);

    vmm_writel(gfsr, gr0_base + ARM_SMMU_GR0_sGFSR);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 用页表配置填充上下文寄存器映像
 *
 * @details 把 cfg 记录到 cb->cfg，并按 stage 与上下文格式从
 *          page_table_cfg 复制 TTBCR、TTBR 与 MAIR：stage-1 的 AArch32 短
 *          描述符格式取 arm_v7s_cfg，其余 stage-1 格式取 arm_lpae_s1_cfg
 *          （v2 还设置 TTBCR2 的分离位与 ASID 位）；stage-2 取
 *          arm_lpae_s2_cfg。stage-1 的 TTBR 会合入 ASID。本函数只写软件
 *          映像，实际写寄存器由 arm_smmu_write_context_bank() 完成。
 *
 * @param[in,out] smmu_domain SMMU 私有域
 * @param[in] page_table_cfg 页表配置
 */

static void arm_smmu_init_context_bank(struct arm_smmu_domain *smmu_domain, struct io_page_table_cfg *page_table_cfg)
{
    struct arm_smmu_cfg *cfg    = &smmu_domain->cfg;
    struct arm_smmu_cb  *cb     = &smmu_domain->smmu->cbs[cfg->cbndx];
    bool                 stage1 = cfg->cbar != CBAR_TYPE_S2_TRANS;

    cb->cfg                     = cfg;

    /* TTBCR */
    if (stage1) {
        if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
            cb->tcr[0] = page_table_cfg->arm_v7s_cfg.tcr;
        } else {
            cb->tcr[0] = page_table_cfg->arm_lpae_s1_cfg.tcr;
            cb->tcr[1] = page_table_cfg->arm_lpae_s1_cfg.tcr >> 32;
            cb->tcr[1] |= TTBCR2_SEP_UPSTREAM;

            if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
                cb->tcr[1] |= TTBCR2_AS;
            }
        }
    } else {
        cb->tcr[0] = page_table_cfg->arm_lpae_s2_cfg.vtcr;
    }

    /* TTBRs */
    if (stage1) {
        if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
            cb->ttbr[0] = page_table_cfg->arm_v7s_cfg.ttbr[0];
            cb->ttbr[1] = page_table_cfg->arm_v7s_cfg.ttbr[1];
        } else {
            cb->ttbr[0] = page_table_cfg->arm_lpae_s1_cfg.ttbr[0];
            cb->ttbr[0] |= (uint64_t)cfg->asid << TTBRn_ASID_SHIFT;
            cb->ttbr[1] = page_table_cfg->arm_lpae_s1_cfg.ttbr[1];
            cb->ttbr[1] |= (uint64_t)cfg->asid << TTBRn_ASID_SHIFT;
        }
    } else {
        cb->ttbr[0] = page_table_cfg->arm_lpae_s2_cfg.vttbr;
    }

    /* MAIRs (stage-1 only) */
    if (stage1) {
        if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
            cb->mair[0] = page_table_cfg->arm_v7s_cfg.prrr;
            cb->mair[1] = page_table_cfg->arm_v7s_cfg.nmrr;
        } else {
            cb->mair[0] = page_table_cfg->arm_lpae_s1_cfg.mair[0];
            cb->mair[1] = page_table_cfg->arm_lpae_s1_cfg.mair[1];
        }
    }
}

/**
 * @brief 把上下文寄存器映像写入硬件
 *
 * @details cfg 为空表示该上下文未分配，只需写 SCTLR 将其关闭。否则在 v2
 *          及以上写 CBA2R（AArch64/AArch32 宽度、16 位 VMID），写 CBAR
 *          （v1 放中断索引、stage-1 放最弱的共享性与内存属性、非 16 位
 *          VMID 时放 8 位 VMID）；随后按顺序写 TTBCR2（stage-1 且 v2 以上）、
 *          TTBCR、TTBR0/TTBR1（AArch32 短格式还写 CONTEXTIDR）、stage-1 的
 *          MAIR，最后写使能故障中断、AF、地址翻译等位的 SCTLR。
 *
 * @param[in] smmu SMMU 设备
 * @param[in] idx 上下文 bank 索引
 */

static void arm_smmu_write_context_bank(struct arm_smmu_device *smmu, int idx)
{
    uint32_t             reg;
    bool                 stage1;
    struct arm_smmu_cb  *cb  = &smmu->cbs[idx];
    struct arm_smmu_cfg *cfg = cb->cfg;
    void                *cb_base, *gr1_base;

    cb_base = ARM_SMMU_CB(smmu, idx);

    /* Unassigned context banks only need disabling */
    if (!cfg) {
        vmm_writel_relaxed(0, cb_base + ARM_SMMU_CB_SCTLR);
        return;
    }

    gr1_base = ARM_SMMU_GR1(smmu);
    stage1   = cfg->cbar != CBAR_TYPE_S2_TRANS;

    /* CBA2R */
    if (smmu->version > ARM_SMMU_V1) {
        if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
            reg = CBA2R_RW64_64BIT;
        } else {
            reg = CBA2R_RW64_32BIT;
        }

        /* 16-bit VMIDs live in CBA2R */
        if (smmu->features & ARM_SMMU_FEAT_VMID16) {
            reg |= cfg->vmid << CBA2R_VMID_SHIFT;
        }

        vmm_writel_relaxed(reg, gr1_base + ARM_SMMU_GR1_CBA2R(idx));
    }

    /* CBAR */
    reg = cfg->cbar;

    if (smmu->version < ARM_SMMU_V2) {
        reg |= cfg->irptndx << CBAR_IRPTNDX_SHIFT;
    }

    /*
     * Use the weakest shareability/memory types, so they are
     * overridden by the ttbcr/pte.
     */
    if (stage1) {
        reg |= (CBAR_S1_BPSHCFG_NSH << CBAR_S1_BPSHCFG_SHIFT) | (CBAR_S1_MEMATTR_WB << CBAR_S1_MEMATTR_SHIFT);
    } else if (!(smmu->features & ARM_SMMU_FEAT_VMID16)) {
        /* 8-bit VMIDs live in CBAR */
        reg |= cfg->vmid << CBAR_VMID_SHIFT;
    }

    vmm_writel_relaxed(reg, gr1_base + ARM_SMMU_GR1_CBAR(idx));

    /*
     * TTBCR
     * We must write this before the TTBRs, since it determines the
     * access behaviour of some fields (in particular, ASID[15:8]).
     */
    if (stage1 && smmu->version > ARM_SMMU_V1) {
        vmm_writel_relaxed(cb->tcr[1], cb_base + ARM_SMMU_CB_TTBCR2);
    }

    vmm_writel_relaxed(cb->tcr[0], cb_base + ARM_SMMU_CB_TTBCR);

    /* TTBRs */
    if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_S) {
        vmm_writel_relaxed(cfg->asid, cb_base + ARM_SMMU_CB_CONTEXTIDR);
        vmm_writel_relaxed(cb->ttbr[0], cb_base + ARM_SMMU_CB_TTBR0);
        vmm_writel_relaxed(cb->ttbr[1], cb_base + ARM_SMMU_CB_TTBR1);
    } else {
        vmm_writeq_relaxed(cb->ttbr[0], cb_base + ARM_SMMU_CB_TTBR0);

        if (stage1) {
            vmm_writeq_relaxed(cb->ttbr[1], cb_base + ARM_SMMU_CB_TTBR1);
        }
    }

    /* MAIRs (stage-1 only) */
    if (stage1) {
        vmm_writel_relaxed(cb->mair[0], cb_base + ARM_SMMU_CB_S1_MAIR0);
        vmm_writel_relaxed(cb->mair[1], cb_base + ARM_SMMU_CB_S1_MAIR1);
    }

    /* SCTLR */
    reg = SCTLR_CFIE | SCTLR_CFRE | SCTLR_AFE | SCTLR_TRE | SCTLR_M;

    if (stage1) {
        reg |= SCTLR_S1_ASIDPNE;
    }

    if (IS_ENABLED(CONFIG_CPU_BE)) {
        reg |= SCTLR_E;
    }

    vmm_writel_relaxed(reg, cb_base + ARM_SMMU_CB_SCTLR);
}

/**
 * @brief 为 IOMMU 域初始化 SMMU 上下文
 *
 * @details 在 init_mutex 保护下完成一次性初始化：已初始化则直接返回。
 *          IDENTITY 域置为 BYPASS；否则依据 SMMU 支持的翻译阶段修正
 *          stage，并选择 AArch64、AArch32 长/短描述符中可用的上下文格式。
 *          随后按 stage 设置 CBAR 类型、上下文 bank 起始索引、IAS/OAS、
 *          页表格式与 TLB 操作集；在 context_map 中分配上下文 bank，计算
 *          中断索引与 VMID/ASID；构造含页大小位图、IAS/OAS、TLB 回调的
 *          页表配置（一致性表遍历时置 NO_DMA quirk）；分配页表操作集，
 *          设置域的可映射范围，初始化并写入上下文 bank，最后注册上下文
 *          故障中断并把页表操作集发布到域。
 *
 * @param[in,out] domain 通用 IOMMU 域
 * @param[in] smmu SMMU 设备
 *
 * @return 成功返回 0；格式不支持、无空闲上下文或分配失败时返回负错误码
 *
 * @note 属代码现状，本批仅登记不改。页表操作集分配失败走
 *       out_clear_smmu 时未释放已分配的上下文 bank 位图。
 */

static int arm_smmu_init_domain_context(vmm_iommu_domain_t *domain, struct arm_smmu_device *smmu)
{
    uint32_t                  irq;
    int                       start, ret = 0;
    uint64_t                  ias, oas;
    struct io_page_table_ops *page_table_ops;
    struct io_page_table_cfg  page_table_cfg;
    enum io_page_table_fmt    fmt;
    struct arm_smmu_domain   *smmu_domain = to_smmu_domain(domain);
    struct arm_smmu_cfg      *cfg         = &smmu_domain->cfg;

    vmm_mutex_lock(&smmu_domain->init_mutex);

    if (smmu_domain->smmu) {
        goto out_unlock;
    }

    if (domain->type == VMM_IOMMU_DOMAIN_IDENTITY) {
        smmu_domain->stage = ARM_SMMU_DOMAIN_BYPASS;
        smmu_domain->smmu  = smmu;
        goto out_unlock;
    }

    /*
     * Mapping the requested stage onto what we support is surprisingly
     * complicated, mainly because the spec allows S1+S2 SMMUs without
     * support for nested translation. That means we end up with the
     * following table:
     *
     * Requested        Supported        Actual
     *     S1               N              S1
     *     S1             S1+S2            S1
     *     S1               S2             S2
     *     S1               S1             S1
     *     N                N              N
     *     N              S1+S2            S2
     *     N                S2             S2
     *     N                S1             S1
     *
     * Note that you can't actually request stage-2 mappings.
     */
    if (!(smmu->features & ARM_SMMU_FEAT_TRANS_S1)) {
        smmu_domain->stage = ARM_SMMU_DOMAIN_S2;
    }

    if (!(smmu->features & ARM_SMMU_FEAT_TRANS_S2)) {
        smmu_domain->stage = ARM_SMMU_DOMAIN_S1;
    }

    /*
     * Choosing a suitable context format is even more fiddly. Until we
     * grow some way for the caller to express a preference, and/or move
     * the decision into the io-page_table code where it arguably belongs,
     * just aim for the closest thing to the rest of the system, and hope
     * that the hardware isn't esoteric enough that we can't assume AArch64
     * support to be a superset of AArch32 support...
     */
    if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_L) {
        cfg->fmt = ARM_SMMU_CTX_FMT_AARCH32_L;
    }

    if (IS_ENABLED(CONFIG_IOMMU_IO_PGTABLE_ARMV7S) && !IS_ENABLED(CONFIG_64BIT) && !IS_ENABLED(CONFIG_ARM_LPAE) &&
        (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_S) && (smmu_domain->stage == ARM_SMMU_DOMAIN_S1)) {
        cfg->fmt = ARM_SMMU_CTX_FMT_AARCH32_S;
    }

    if ((IS_ENABLED(CONFIG_64BIT) || cfg->fmt == ARM_SMMU_CTX_FMT_NONE) &&
        (smmu->features & (ARM_SMMU_FEAT_FMT_AARCH64_64K | ARM_SMMU_FEAT_FMT_AARCH64_16K | ARM_SMMU_FEAT_FMT_AARCH64_4K))) {
        cfg->fmt = ARM_SMMU_CTX_FMT_AARCH64;
    }

    if (cfg->fmt == ARM_SMMU_CTX_FMT_NONE) {
        ret = VMM_ERR_INVALID;
        goto out_unlock;
    }

    switch (smmu_domain->stage) {
        case ARM_SMMU_DOMAIN_S1:
            cfg->cbar = CBAR_TYPE_S1_TRANS_S2_BYPASS;
            start     = smmu->num_s2_context_banks;
            ias       = smmu->va_size;
            oas       = smmu->ipa_size;

            if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
                fmt = ARM_64_LPAE_S1;
            } else if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH32_L) {
                fmt = ARM_32_LPAE_S1;
                ias = min(ias, 32UL);
                oas = min(oas, 40UL);
            } else {
                fmt = ARM_V7S;
                ias = min(ias, 32UL);
                oas = min(oas, 32UL);
            }

            smmu_domain->tlb_ops = &arm_smmu_s1_tlb_ops;
            break;

        case ARM_SMMU_DOMAIN_NESTED:

        /*
         * We will likely want to change this if/when KVM gets
         * involved.
         */
        case ARM_SMMU_DOMAIN_S2:
            cfg->cbar = CBAR_TYPE_S2_TRANS;
            start     = 0;
            ias       = smmu->ipa_size;
            oas       = smmu->pa_size;

            if (cfg->fmt == ARM_SMMU_CTX_FMT_AARCH64) {
                fmt = ARM_64_LPAE_S2;
            } else {
                fmt = ARM_32_LPAE_S2;
                ias = min(ias, 40UL);
                oas = min(oas, 40UL);
            }

            if (smmu->version == ARM_SMMU_V2) {
                smmu_domain->tlb_ops = &arm_smmu_s2_tlb_ops_v2;
            } else {
                smmu_domain->tlb_ops = &arm_smmu_s2_tlb_ops_v1;
            }

            break;

        default:
            ret = VMM_ERR_INVALID;
            goto out_unlock;
    }

    ret = __arm_smmu_alloc_bitmap(smmu->context_map, start, smmu->num_context_banks);

    if (ret < 0) {
        goto out_unlock;
    }

    cfg->cbndx = ret;

    if (smmu->version < ARM_SMMU_V2) {
        cfg->irptndx = arch_atomic_add_return(&smmu->irptndx, 1);
        cfg->irptndx = umod32(cfg->irptndx, smmu->num_context_irqs);
    } else {
        cfg->irptndx = cfg->cbndx;
    }

    if (smmu_domain->stage == ARM_SMMU_DOMAIN_S2) {
        cfg->vmid = cfg->cbndx + 1 + smmu->cavium_id_base;
    } else {
        cfg->asid = cfg->cbndx + smmu->cavium_id_base;
    }

    page_table_cfg = (struct io_page_table_cfg){
        .pgsize_bitmap = smmu->pgsize_bitmap,
        .ias           = ias,
        .oas           = oas,
        .tlb           = smmu_domain->tlb_ops,
    };

    if (smmu->features & ARM_SMMU_FEAT_COHERENT_WALK) {
        page_table_cfg.quirks = IO_PGTABLE_QUIRK_NO_DMA;
    }

    smmu_domain->smmu = smmu;
    page_table_ops    = alloc_io_page_table_ops(fmt, &page_table_cfg, smmu_domain);

    if (!page_table_ops) {
        ret = VMM_ERR_NOMEM;
        goto out_clear_smmu;
    }

    /* Update the domain's page sizes to reflect the page table format */
    domain->geometry.aperture_end   = (1UL << ias) - 1;
    domain->geometry.force_aperture = true;

    /* Initialise the context bank with our page table cfg */
    arm_smmu_init_context_bank(smmu_domain, &page_table_cfg);
    arm_smmu_write_context_bank(smmu, cfg->cbndx);

    /*
     * Request context fault interrupt. Do this last to avoid the
     * handler seeing a half-initialised domain state.
     */
    irq = smmu->irqs[smmu->num_global_irqs + cfg->irptndx];
    ret = vmm_host_irq_register(irq, "arm-smmu-context-fault", arm_smmu_context_fault, domain);

    if (ret < 0) {
        vmm_lerror(smmu->node->name, "failed to request context IRQ %d (%u)\n", cfg->irptndx, irq);
        cfg->irptndx = INVALID_IRPTNDX;
    }

    vmm_mutex_unlock(&smmu_domain->init_mutex);

    /* Publish page table ops for map/unmap */
    smmu_domain->page_table_ops = page_table_ops;
    return 0;

out_clear_smmu:
    smmu_domain->smmu = NULL;
out_unlock:
    vmm_mutex_unlock(&smmu_domain->init_mutex);
    return ret;
}

/**
 * @brief 销毁 IOMMU 域对应的 SMMU 上下文
 *
 * @details 域未绑定 SMMU 或为 IDENTITY 域时直接返回；否则清空上下文寄存器
 *          映像并写 SCTLR 关闭该 bank，注销上下文故障中断（若中断索引
 *          有效），释放页表操作集并归还上下文 bank 位图。
 *
 * @param[in,out] domain 通用 IOMMU 域
 */

static void arm_smmu_destroy_domain_context(vmm_iommu_domain_t *domain)
{
    struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);
    struct arm_smmu_device *smmu        = smmu_domain->smmu;
    struct arm_smmu_cfg    *cfg         = &smmu_domain->cfg;
    uint32_t                irq;

    if (!smmu || domain->type == VMM_IOMMU_DOMAIN_IDENTITY) {
        return;
    }

    /*
     * Disable the context bank and free the page tables before freeing
     * it.
     */
    smmu->cbs[cfg->cbndx].cfg = NULL;
    arm_smmu_write_context_bank(smmu, cfg->cbndx);

    if (cfg->irptndx != INVALID_IRPTNDX) {
        irq = smmu->irqs[smmu->num_global_irqs + cfg->irptndx];
        vmm_host_irq_unregister(irq, domain);
    }

    free_io_page_table_ops(smmu_domain->page_table_ops);
    __arm_smmu_free_bitmap(smmu->context_map, cfg->cbndx);
}

/**
 * @brief 解析设备树中属于指定 SMMU 的流 ID
 *
 * @details 依次解析设备 \#iommus 属性中第 i 个 phandle 及其
 *          \#iommu-cells 参数，释放临时节点引用后要求该 phandle 指向
 *          mmu->node 且参数个数为 1；成功则记录流 ID，初始化 sme 为 -1。
 *
 * @param[in] mmu SMMU 设备
 * @param[in] dev 待解析的设备
 * @param[out] sids 流 ID 数组
 * @param[in] num_sid 需要解析的条目数
 *
 * @return 成功返回 0；解析失败返回设备树错误码；phandle 不匹配返回
 *         VMM_ERR_INVALID
 */

static int arm_smmu_find_sids(struct arm_smmu_device *mmu, vmm_device_t *dev, struct arm_smmu_sid *sids, uint32_t num_sid)
{
    uint32_t i;

    for (i = 0; i < num_sid; ++i) {
        struct vmm_device_tree_phandle_args args;
        int                                 ret;

        ret = vmm_device_tree_parse_phandle_with_args(dev->of_node, "iommus", "#iommu-cells", i, &args);

        if (ret < 0) {
            return ret;
        }

        vmm_device_tree_dref_node(args.np);

        if (args.np != mmu->node || args.args_count != 1) {
            return VMM_ERR_INVALID;
        }

        sids[i].sid = args.args[0];

        if (args.args_count == 2) {
            sids[i].mask = args.args[1];
        }

        sids[i].sme = -1;
    }

    return 0;
}

/**
 * @brief 使用硬件地址翻译寄存器做 IOVA 到物理地址转换
 *
 * @details 在 cb_lock 保护并关中断的前提下，把页对齐的 IOVA 写入 ATS1PR
 *          （v2 为 64 位原子写，v1 只支持 32 位），随后最多轮询 100 次、
 *          每次间隔 5 微秒等待 ATSR 的 ACTIVE 位清零。超时则打印告警并
 *          退回软件页表遍历。完成后读取 PAR：若带故障标志则打印信息并
 *          返回 0，否则把 PAR 的物理页基址与 IOVA 的页内偏移拼接返回。
 *
 * @param[in] domain 通用 IOMMU 域
 * @param[in] iova 待转换的 IOVA
 *
 * @return 转换得到的物理地址；翻译故障或超时退回软件遍历的结果
 *
 * @note 属代码现状，本批仅登记不改。超时退回软件遍历时直接返回，未释放
 *       已获取的 cb_lock。
 */

static physical_addr_t arm_smmu_iova_to_phys_hard(vmm_iommu_domain_t *domain, physical_addr_t iova)
{
    struct arm_smmu_domain   *smmu_domain = to_smmu_domain(domain);
    struct arm_smmu_device   *smmu        = smmu_domain->smmu;
    struct arm_smmu_cfg      *cfg         = &smmu_domain->cfg;
    struct io_page_table_ops *ops         = smmu_domain->page_table_ops;
    void                     *cb_base;

    uint32_t tmp, try;

    physical_addr_t phys;
    irq_flags_t     flags;
    uint64_t        va;

    cb_base = ARM_SMMU_CB(smmu, cfg->cbndx);

    vmm_spin_lock_irq_save(&smmu_domain->cb_lock, flags);
    /* ATS1 registers can only be written atomically */
    va = iova & ~0xfffUL;

    if (smmu->version == ARM_SMMU_V2) {
        smmu_write_atomic_lq(va, cb_base + ARM_SMMU_CB_ATS1PR);
    } else { /* Register is only 32-bit in v1 */
        vmm_writel_relaxed(va, cb_base + ARM_SMMU_CB_ATS1PR);
    }

    try = 100;

    tmp = vmm_readl_relaxed(cb_base + ARM_SMMU_CB_ATSR);

    while ((tmp & ATSR_ACTIVE) && try) {
        vmm_udelay(5);
        tmp = vmm_readl_relaxed(cb_base + ARM_SMMU_CB_ATSR);

        try--;
    }

    if ((tmp & ATSR_ACTIVE) && !try) {
        vmm_lerror(smmu->node->name, "iova to phys timed out. Falling back to software table walk.\n");
        return ops->iova_to_phys(ops, iova);
    }

    phys = vmm_readq_relaxed(cb_base + ARM_SMMU_CB_PAR);
    vmm_spin_unlock_irq_restore(&smmu_domain->cb_lock, flags);

    if (phys & CB_PAR_F) {
        vmm_lerror(smmu->node->name, "translation fault!\n");
        vmm_lerror(smmu->node->name, "PAR = 0x%" PRIPADDR "\n", phys);
        return 0;
    }

    return (phys & GENMASK_ULL(39, 12)) | (iova & 0xfff);
}

/**
 * @brief 将 IOVA 转换为物理地址
 *
 * @details IDENTITY 域直接返回 iova；域尚未绑定页表操作集时返回 0。当
 *          SMMU 支持地址翻译操作且域为 stage-1 时走硬件翻译，否则调用
 *          页表操作集的 iova_to_phys 做软件遍历。
 *
 * @param[in] domain 通用 IOMMU 域
 * @param[in] iova 待转换的 IOVA
 *
 * @return 对应的物理地址；无法转换时返回 0
 */

static physical_addr_t arm_smmu_iova_to_phys(vmm_iommu_domain_t *domain, physical_addr_t iova)
{
    struct arm_smmu_domain   *smmu_domain = to_smmu_domain(domain);
    struct io_page_table_ops *ops         = smmu_domain->page_table_ops;

    if (domain->type == VMM_IOMMU_DOMAIN_IDENTITY) {
        return iova;
    }

    if (!ops) {
        return 0;
    }

    if ((smmu_domain->smmu->features & ARM_SMMU_FEAT_TRANS_OPS) && (smmu_domain->stage == ARM_SMMU_DOMAIN_S1)) {
        return arm_smmu_iova_to_phys_hard(domain, iova);
    }

    return ops->iova_to_phys(ops, iova);
}

/**
 * @brief 在 IOMMU 域中建立映射
 *
 * @details 域未绑定页表操作集时返回 VMM_ERR_NODEV，否则把映射请求转交
 *          页表操作集的 map 回调。
 *
 * @param[in,out] domain 通用 IOMMU 域
 * @param[in] iova 目标 IOVA
 * @param[in] paddr 物理地址
 * @param[in] size 映射长度
 * @param[in] prot 映射属性
 *
 * @return 成功返回 0；无页表操作集返回 VMM_ERR_NODEV；否则返回 map 回调的
 *         错误码
 */

static int arm_smmu_map(vmm_iommu_domain_t *domain, physical_addr_t iova, physical_addr_t paddr, size_t size, int prot)
{
    int                       ret;
    struct arm_smmu_domain   *smmu_domain = to_smmu_domain(domain);
    struct io_page_table_ops *ops         = smmu_domain->page_table_ops;

    if (!ops) {
        return VMM_ERR_NODEV;
    }

    ret = ops->map(ops, iova, paddr, size, prot);
    return ret;
}

/**
 * @brief 拆除 IOMMU 域中的映射
 *
 * @details 域未绑定页表操作集时返回 0，否则转交页表操作集的 unmap 回调。
 *
 * @param[in,out] domain 通用 IOMMU 域
 * @param[in] iova 起始 IOVA
 * @param[in] size 长度
 *
 * @return 实际拆除的字节数；无页表操作集时返回 0
 */

static size_t arm_smmu_unmap(vmm_iommu_domain_t *domain, physical_addr_t iova, size_t size)
{
    size_t                    ret;
    struct arm_smmu_domain   *smmu_domain = to_smmu_domain(domain);
    struct io_page_table_ops *ops         = smmu_domain->page_table_ops;

    if (!ops) {
        return 0;
    }

    ret = ops->unmap(ops, iova, size);
    return ret;
}

/**
 * @brief 释放 SMMU 私有域
 *
 * @details 先销毁上下文（包含页表与中断等资源），再释放 arm_smmu_domain
 *          自身。调用前应确保所有设备已从该域分离。
 *
 * @param[in] domain 通用 IOMMU 域
 */

static void arm_smmu_domain_free(vmm_iommu_domain_t *domain)
{
    struct arm_smmu_domain *smmu_domain = to_smmu_domain(domain);

    /*
     * Free the domain resources. We assume that all devices
     * have already been detached.
     */
    arm_smmu_destroy_domain_context(domain);
    vmm_free(smmu_domain);
}

/**
 * @brief 为 SMMU 控制器分配一个 IOMMU 域
 *
 * @details 仅接受 UNMANAGED 与 IDENTITY 两种域类型；用 vmm_zalloc() 分配
 *          arm_smmu_domain，初始化 init_mutex 与 cb_lock，随后调用
 *          arm_smmu_init_domain_context() 建立上下文。失败时打印错误并释放
 *          已分配内存。
 *
 * @param[in] type 域类型
 * @param[in] ctrl SMMU 控制器（内嵌于 arm_smmu_device）
 *
 * @return 成功返回内嵌的通用 IOMMU 域指针；类型不支持、内存不足或上下文
 *         初始化失败时返回 NULL
 *
 * @note 属代码现状，本批仅登记不改。type 参数没有写入内嵌 domain 的 type
 *       字段，而上下文初始化在核心 vmm_iommu_domain_alloc() 赋值 type 之前
 *       执行，此时 domain->type 恒为 0（VMM_IOMMU_DOMAIN_BLOCKED），
 *       IDENTITY 分支不会生效；之后销毁上下文时又能看到正确的 type，会对
 *       IDENTITY 域提前返回，导致页表操作集与上下文 bank 位图泄漏。
 */

static vmm_iommu_domain_t *arm_smmu_domain_alloc(uint32_t type, vmm_iommu_controller_t *ctrl)
{
    int                     ret;
    struct arm_smmu_domain *smmu_domain;
    struct arm_smmu_device *smmu = to_smmu_device(ctrl);

    if (type != VMM_IOMMU_DOMAIN_UNMANAGED && type != VMM_IOMMU_DOMAIN_IDENTITY) {
        return NULL;
    }

    /* Allocate SMMU domain */
    smmu_domain = vmm_zalloc(sizeof(*smmu_domain));

    if (!smmu_domain) {
        return NULL;
    }

    INIT_MUTEX(&smmu_domain->init_mutex);
    INIT_SPIN_LOCK(&smmu_domain->cb_lock);

    /* Allocate and initialize context bank */
    ret = arm_smmu_init_domain_context(&smmu_domain->domain, smmu);

    if (ret) {
        vmm_lerror(smmu->node->name, "Failed to init SMMU context bank (error %d)\n", ret);
        vmm_free(smmu_domain);
        return NULL;
    }

    return &smmu_domain->domain;
}

/**
 * @brief 把设备绑定到 IOMMU 域
 *
 * @details 从设备私有数据取出 SMMU 架构数据；未关联 SMMU 时返回
 *          VMM_ERR_NXIO。随后在 stream_map_mutex 保护下为设备的每个流 ID
 *          查找流映射表项：出错则解锁并释放本次已占用的表项；表项首次使用
 *          时写入 SMR 的 id、mask 与有效位，递增 S2CR 引用计数，记录表项
 *          索引并写回硬件。全部成功后解锁并记录绑定的设备与域。
 *
 * @param[in] domain 目标 IOMMU 域
 * @param[in,out] dev 待绑定的设备
 *
 * @return 成功返回 VMM_OK；设备未关联 SMMU 返回 VMM_ERR_NXIO；否则返回
 *         查找表项的错误码
 */

static int arm_smmu_attach_device(vmm_iommu_domain_t *domain, vmm_device_t *dev)
{
    struct arm_smmu_archdata *archdata = dev->iommu_private;
    struct arm_smmu_device   *smmu     = archdata->smmu;
    int                       i, ret = VMM_OK;

    if (!smmu) {
        vmm_lerror(dev->name, "Cannot attach to SMMU\n");
        return VMM_ERR_NXIO;
    }

    /* Allocate and update stream matching entries */
    vmm_mutex_lock(&smmu->stream_map_mutex);

    for (i = 0; i < archdata->num_sid; ++i) {
        ret = arm_smmu_find_sme(smmu, archdata->sids[i].sid, archdata->sids[i].mask);

        if (ret < 0) {
            goto free_archdata_smes;
        }

        if (smmu->smrs && smmu->s2crs[ret].count == 0) {
            smmu->smrs[ret].id    = archdata->sids[i].sid;
            smmu->smrs[ret].mask  = archdata->sids[i].mask;
            smmu->smrs[ret].valid = 1;
        }

        smmu->s2crs[ret].count++;

        archdata->sids[i].sme = ret;

        arm_smmu_write_sme(smmu, archdata->sids[i].sme);
    }

    vmm_mutex_unlock(&smmu->stream_map_mutex);

    archdata->io_dev    = dev;
    archdata->io_domain = domain;

    vmm_linfo(
        smmu->node->name,
        "arm-smmu: attached %s device "
        "to domain=0x%p\n",
        dev->name, domain);

    return VMM_OK;

free_archdata_smes:
    vmm_mutex_unlock(&smmu->stream_map_mutex);
    arm_smmu_master_free_smes(archdata);
    return ret;
}

/**
 * @brief 把设备从 IOMMU 域解绑
 *
 * @details 打印解绑日志后，释放该设备占用的全部流映射表项。
 *
 * @param[in] domain 原 IOMMU 域
 * @param[in,out] dev 待解绑的设备
 */

static void arm_smmu_detach_device(vmm_iommu_domain_t *domain, vmm_device_t *dev)
{
    struct arm_smmu_archdata *archdata = dev->iommu_private;
    struct arm_smmu_device   *smmu     = archdata->smmu;

    vmm_linfo(
        smmu->node->name,
        "arm-smmu: detached %s device "
        "from domain=0x%p\n",
        dev->name, domain);

    arm_smmu_master_free_smes(archdata);
}

/**
 * @brief 将设备加入 SMMU 管理
 *
 * @details 统计设备树 \#iommus 条目数，为 0 则返回 VMM_ERR_NODEV；设备已
 *          绑定其他 IOMMU 驱动时返回 VMM_ERR_INVALID。随后分配架构数据与
 *          流 ID 数组，在 smmu_devices 链表（自旋锁保护）中寻找 phandle
 *          匹配的 SMMU，并校验每个流 ID 与掩码未超出硬件位宽、把掩码限制
 *          在 streamid_mask 内。最后分配 IOMMU 组、把设备加入组并提前释放
 *          组引用，使组在设备全部移除后自动回收，并记录私有数据。
 *
 * @param[in,out] dev 待加入的设备
 *
 * @return 成功返回 0；无 \#iommus、无匹配 SMMU 或资源分配失败时返回负
 *         错误码
 */

static int arm_smmu_add_device(vmm_device_t *dev)
{
    struct arm_smmu_archdata *archdata = NULL;
    struct arm_smmu_device   *smmu;
    vmm_iommu_group_t        *group = NULL;
    struct arm_smmu_sid      *sids  = NULL;
    uint32_t                  i;
    int                       num_sid;
    int                       ret = VMM_ERR_NODEV;

    num_sid                       = vmm_device_tree_count_phandle_with_args(dev->of_node, "iommus", "#iommu-cells");

    if (num_sid <= 0) {
        return VMM_ERR_NODEV;
    }

    if (dev->iommu_private) {
        vmm_lerror(dev->name, "%s: IOMMU driver already assigned to device\n", __func__);
        return VMM_ERR_INVALID;
    }

    archdata = vmm_zalloc(sizeof(*archdata));

    if (!archdata) {
        return VMM_ERR_NOMEM;
    }

    sids = vmm_zalloc(num_sid * sizeof(*sids));

    if (!sids) {
        ret = VMM_ERR_NOMEM;
        goto fail_free_archdata;
    }

    for (i = 0; i < num_sid; i++) {
        sids[i].sme = -1;
    }

    archdata->sids    = sids;
    archdata->num_sid = num_sid;

    vmm_spin_lock(&smmu_devices_lock);
    list_for_each_entry(smmu, &smmu_devices, list)
    {
        ret = arm_smmu_find_sids(smmu, dev, sids, num_sid);

        if (!ret) {
            /*
             * TODO Take a reference to the MMU to protect
             * against device removal.
             */
            break;
        }
    }
    vmm_spin_unlock(&smmu_devices_lock);

    if (ret < 0) {
        goto fail_free_archdata_sids;
    }

    archdata->smmu = smmu;

    /* Sanity check number of bits in stream ID */
    for (i = 0; i < num_sid; ++i) {
        if (sids[i].sid & ~smmu->streamid_mask) {
            ret = VMM_ERR_INVALID;
            goto fail_free_archdata_sids;
        }

        if (sids[i].mask & ~smmu->smr_mask_mask) {
            ret = VMM_ERR_INVALID;
            goto fail_free_archdata_sids;
        }

        sids[i].mask &= smmu->streamid_mask;
    }

    archdata->io_dev    = NULL;
    archdata->io_domain = NULL;

    group               = vmm_iommu_group_alloc(dev->name, &smmu->controller);

    if (VMM_IS_ERR(group)) {
        vmm_lerror(dev->name, "Failed to allocate IOMMU group\n");
        ret = VMM_PTR_ERR(group);
        goto fail_free_archdata_sids;
    }

    ret = vmm_iommu_group_add_device(group, dev);

    if (ret < 0) {
        vmm_lerror(dev->name, "Failed to add device to IOMMU group\n");
        goto fail_free_group;
    }

    /*
     * We put group in-advance so that group is free'ed
     * automatically when all device are removed from it.
     */
    vmm_iommu_group_put(group);

    dev->iommu_private = archdata;

    vmm_linfo(smmu->node->name, "arm-smmu: added %s device\n", dev->name);

    return 0;

fail_free_group:
    vmm_iommu_group_put(group);
fail_free_archdata_sids:
    vmm_free(archdata->sids);
fail_free_archdata:
    vmm_free(archdata);

    return ret;
}

/**
 * @brief 将设备移出 SMMU 管理
 *
 * @details 打印日志后清除设备的 IOMMU 私有数据，释放其占用的流映射表项，
 *          把设备从 IOMMU 组移除，最后释放流 ID 数组与架构数据。
 *
 * @param[in,out] dev 待移除的设备
 */

static void arm_smmu_remove_device(vmm_device_t *dev)
{
    struct arm_smmu_archdata *archdata = dev->iommu_private;
    struct arm_smmu_device   *smmu     = archdata->smmu;

    vmm_linfo(smmu->node->name, "arm-smmu: removed %s device\n", dev->name);

    dev->iommu_private = NULL;

    arm_smmu_master_free_smes(archdata);

    vmm_iommu_group_remove_device(dev);

    vmm_free(archdata->sids);
    vmm_free(archdata);
}

static vmm_iommu_ops_t arm_smmu_ops = {
    .domain_alloc  = arm_smmu_domain_alloc,
    .domain_free   = arm_smmu_domain_free,
    .attach_dev    = arm_smmu_attach_device,
    .detach_dev    = arm_smmu_detach_device,
    .map           = arm_smmu_map,
    .unmap         = arm_smmu_unmap,
    .iova_to_phys  = arm_smmu_iova_to_phys,
    .add_device    = arm_smmu_add_device,
    .remove_device = arm_smmu_remove_device,
    .pgsize_bitmap = -1UL,
};

/**
 * @brief 把 ID 寄存器中的位宽编码转换为位数
 *
 * @details 编码 0~5 依次对应 32、36、40、42、44、48 位；大于 5 的取值按
 *          48 位处理。
 *
 * @param[in] size 位宽编码
 *
 * @return 对应的地址位数
 */

static int arm_smmu_id_size_to_bits(int size)
{
    switch (size) {
        case 0:
            return 32;

        case 1:
            return 36;

        case 2:
            return 40;

        case 3:
            return 42;

        case 4:
            return 44;

        case 5:
        default:
            return 48;
    }
}

/**
 * @brief 探测 SMMU 硬件能力并填写设备参数
 *
 * @details 读取 ID0：记录 stage-1/stage-2/嵌套翻译支持，两者皆无则返回
 *          VMM_ERR_NODEV；判断地址翻译操作支持与表遍历一致性；按显式 ID
 *          或 NUMSIDB 计算流 ID 位宽与掩码；要求支持流匹配且 SMR 数量
 *          非零，否则返回错误；记录 AArch32 长/短描述符格式支持。读取 ID1
 *          得到页移位（4KB 或 64KB）、上下文 bank 数量与仅 stage-2 的
 *          bank 数量，并对寄存器区大小与映射区不一致的情况告警；Cavium
 *          型号分配全局唯一的 ASID/VMID 基址。读取 ID2 得到 IPA/PA 位宽、
 *          16 位 VMID 支持、VA 位宽与 AArch64 4K/16K/64K 页格式支持。最后
 *          按格式能力组装页大小位图并合并到全局 arm_smmu_ops。
 *
 * @param[in,out] smmu SMMU 设备
 *
 * @return 成功返回 VMM_OK；缺少翻译能力、流匹配能力或参数非法时返回负
 *         错误码
 */

static int arm_smmu_device_cfg_probe(struct arm_smmu_device *smmu)
{
    uint64_t                size;
    vmm_device_tree_node_t *node     = smmu->node;
    void                   *gr0_base = ARM_SMMU_GR0(smmu);
    uint32_t                id;
    bool                    cttw_reg, cttw_fw = smmu->features & ARM_SMMU_FEAT_COHERENT_WALK;

    /* ID0 */
    id = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_ID0);

    if (id & ID0_S1TS) {
        smmu->features |= ARM_SMMU_FEAT_TRANS_S1;
        vmm_linfo(node->name, "arm-smmu: stage 1 translation\n");
    }

    if (id & ID0_S2TS) {
        smmu->features |= ARM_SMMU_FEAT_TRANS_S2;
        vmm_linfo(node->name, "arm-smmu: stage 2 translation\n");
    }

    if (id & ID0_NTS) {
        smmu->features |= ARM_SMMU_FEAT_TRANS_NESTED;
        vmm_linfo(node->name, "arm-smmu: nested translation\n");
    }

    if (!(smmu->features & (ARM_SMMU_FEAT_TRANS_S1 | ARM_SMMU_FEAT_TRANS_S2))) {
        vmm_lerror(node->name, "%s: no translation support!\n", __func__);
        return VMM_ERR_NODEV;
    }

    if ((id & ID0_S1TS) && ((smmu->version < ARM_SMMU_V2) || !(id & ID0_ATOSNS))) {
        smmu->features |= ARM_SMMU_FEAT_TRANS_OPS;
        vmm_linfo(node->name, "arm-smmu: address translation ops\n");
    }

    /*
     * In order for DMA API calls to work properly, we must defer to what
     * the FW says about coherency, regardless of what the hardware claims.
     * Fortunately, this also opens up a workaround for systems where the
     * ID register value has ended up configured incorrectly.
     */
    cttw_reg = !!(id & ID0_CTTW);

    if (cttw_fw || cttw_reg) {
        vmm_linfo(node->name, "arm-smmu: %scoherent table walk\n", cttw_fw ? "" : "non-");
    }

    if (cttw_fw != cttw_reg) {
        vmm_linfo(
            node->name, "arm-smmu: (IDR0.CTTW overridden by "
                        "FW configuration)\n");
    }

    /* Max. number of entries we have for stream matching/indexing */
    if (smmu->version == ARM_SMMU_V2 && id & ID0_EXIDS) {
        smmu->features |= ARM_SMMU_FEAT_EXIDS;
        size = 1 << 16;
    } else {
        size = 1 << ((id >> ID0_NUMSIDB_SHIFT) & ID0_NUMSIDB_MASK);
    }

    smmu->streamid_mask = size - 1;

    if (id & ID0_SMS) {
        size                     = (id >> ID0_NUMSMRG_SHIFT) & ID0_NUMSMRG_MASK;
        smmu->num_mapping_groups = size;

        if (size == 0) {
            vmm_lerror(
                node->name,
                "%s: stream-matching supported, "
                "but no SMRs present!\n",
                __func__);
            return VMM_ERR_NODEV;
        }
    } else {
        return VMM_ERR_INVALID;
    }

    vmm_linfo(node->name, "arm-smmu: num_groups=%d streamid_mask=0x%x\n", smmu->num_mapping_groups, smmu->streamid_mask);

    if (smmu->version < ARM_SMMU_V2 || !(id & ID0_PTFS_NO_AARCH32)) {
        smmu->features |= ARM_SMMU_FEAT_FMT_AARCH32_L;

        if (!(id & ID0_PTFS_NO_AARCH32S)) {
            smmu->features |= ARM_SMMU_FEAT_FMT_AARCH32_S;
        }
    }

    /* ID1 */
    id            = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_ID1);
    smmu->pgshift = (id & ID1_PAGESIZE) ? 16 : 12;

    /* Check for size mismatch of SMMU address space from mapped region */
    size          = 1 << (((id >> ID1_NUMPAGENDXB_SHIFT) & ID1_NUMPAGENDXB_MASK) + 1);
    size <<= smmu->pgshift;

    if (smmu->cb_base != gr0_base + size) {
        vmm_lwarning(
            node->name,
            "%s: SMMU address space size (0x%lx)"
            " differs from mapped region size (0x%tx)!\n",
            __func__, size * 2, (smmu->cb_base - gr0_base) * 2);
    }

    smmu->num_s2_context_banks = (id >> ID1_NUMS2CB_SHIFT) & ID1_NUMS2CB_MASK;
    smmu->num_context_banks    = (id >> ID1_NUMCB_SHIFT) & ID1_NUMCB_MASK;

    if (smmu->num_s2_context_banks > smmu->num_context_banks) {
        vmm_lerror(
            node->name,
            "%s: impossible number of S2 "
            "context banks!\n",
            __func__);
        return VMM_ERR_NODEV;
    }

    vmm_linfo(node->name, "arm-smmu: %u context banks (%u stage-2 only)\n", smmu->num_context_banks, smmu->num_s2_context_banks);

    /*
     * Cavium CN88xx erratum #27704.
     * Ensure ASID and VMID allocation is unique across all SMMUs in
     * the system.
     */
    if (smmu->model == CAVIUM_SMMUV2) {
        smmu->cavium_id_base = arch_atomic_add_return(&cavium_smmu_context_count, smmu->num_context_banks);
        smmu->cavium_id_base -= smmu->num_context_banks;
        vmm_linfo(
            node->name, "arm-smmu: enabling workaround for "
                        "Cavium erratum 27704\n");
    }

    /* ID2 */
    id             = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_ID2);
    size           = arm_smmu_id_size_to_bits((id >> ID2_IAS_SHIFT) & ID2_IAS_MASK);
    smmu->ipa_size = size;

    /* The output mask is also applied for bypass */
    size           = arm_smmu_id_size_to_bits((id >> ID2_OAS_SHIFT) & ID2_OAS_MASK);
    smmu->pa_size  = size;

    if (id & ID2_VMID16) {
        smmu->features |= ARM_SMMU_FEAT_VMID16;
    }

    if (smmu->version < ARM_SMMU_V2) {
        smmu->va_size = smmu->ipa_size;

        if (smmu->version == ARM_SMMU_V1_64K) {
            smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_64K;
        }
    } else {
        size          = (id >> ID2_UBS_SHIFT) & ID2_UBS_MASK;
        smmu->va_size = arm_smmu_id_size_to_bits(size);

        if (id & ID2_PTFS_4K) {
            smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_4K;
        }

        if (id & ID2_PTFS_16K) {
            smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_16K;
        }

        if (id & ID2_PTFS_64K) {
            smmu->features |= ARM_SMMU_FEAT_FMT_AARCH64_64K;
        }
    }

    /* Now we've corralled the various formats, what'll it do? */
    if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH32_S) {
        smmu->pgsize_bitmap |= SZ_4K | SZ_64K | SZ_1M | SZ_16M;
    }

    if (smmu->features & (ARM_SMMU_FEAT_FMT_AARCH32_L | ARM_SMMU_FEAT_FMT_AARCH64_4K)) {
        smmu->pgsize_bitmap |= SZ_4K | SZ_2M | SZ_1G;
    }

    if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH64_16K) {
        smmu->pgsize_bitmap |= SZ_16K | SZ_32M;
    }

    if (smmu->features & ARM_SMMU_FEAT_FMT_AARCH64_64K) {
        smmu->pgsize_bitmap |= SZ_64K | SZ_512M;
    }

    if (arm_smmu_ops.pgsize_bitmap == -1UL) {
        arm_smmu_ops.pgsize_bitmap = smmu->pgsize_bitmap;
    } else {
        arm_smmu_ops.pgsize_bitmap |= smmu->pgsize_bitmap;
    }

    vmm_linfo(node->name, "arm-smmu: Supported page sizes: 0x%08lx\n", smmu->pgsize_bitmap);

    if (smmu->features & ARM_SMMU_FEAT_TRANS_S1) {
        vmm_linfo(node->name, "arm-smmu: Stage-1: %lu-bit VA -> %lu-bit IPA\n", smmu->va_size, smmu->ipa_size);
    }

    if (smmu->features & ARM_SMMU_FEAT_TRANS_S2) {
        vmm_linfo(node->name, "arm-smmu: Stage-2: %lu-bit IPA -> %lu-bit PA\n", smmu->ipa_size, smmu->pa_size);
    }

    return VMM_OK;
}

/**
 * @brief 复位并初始化 SMMU 全局状态
 *
 * @details 清除全局 FSR；把所有流映射表项复位为 SMR 无效、S2CR 故障；对
 *          MMU-500 在 r2 及以上版本先清除 ACR 的 CACHE_LOCK 位，并开启
 *          未匹配流的 bypass TLB 缓存；逐个关闭上下文 bank 并清除其 FSR，
 *          MMU-500 还关闭预取器。随后失效全局 TLB，配置 sCR0 的故障上报、
 *          禁止 TLB 广播与强制广播、允许客户端访问、不升级屏障，最后先做
 *          全局同步再写回 sCR0。
 *
 * @param[in] smmu SMMU 设备
 */

static void arm_smmu_device_reset(struct arm_smmu_device *smmu)
{
    void           *gr0_base = ARM_SMMU_GR0(smmu);
    virtual_addr_t *cb_base;
    int             i;
    uint32_t        reg, major;

    /* clear global FSR */
    reg = vmm_readl_relaxed(ARM_SMMU_GR0_NS(smmu) + ARM_SMMU_GR0_sGFSR);
    vmm_writel(reg, ARM_SMMU_GR0_NS(smmu) + ARM_SMMU_GR0_sGFSR);

    /*
     * Reset stream mapping groups: Initial values mark all SMRn as
     * invalid and all S2CRn as bypass unless overridden.
     */
    for (i = 0; i < smmu->num_mapping_groups; ++i) {
        arm_smmu_reset_sme(smmu, i);
    }

    if (smmu->model == ARM_MMU500) {
        /*
         * Before clearing ARM_MMU500_ACTLR_CPRE, need to
         * clear CACHE_LOCK bit of ACR first. And, CACHE_LOCK
         * bit is only present in MMU-500r2 onwards.
         */
        reg   = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_ID7);
        major = (reg >> ID7_MAJOR_SHIFT) & ID7_MAJOR_MASK;
        reg   = vmm_readl_relaxed(gr0_base + ARM_SMMU_GR0_sACR);

        if (major >= 2) {
            reg &= ~ARM_MMU500_ACR_CACHE_LOCK;
        }

        /*
         * Allow unmatched Stream IDs to allocate bypass
         * TLB entries for reduced latency.
         */
        reg |= ARM_MMU500_ACR_SMTNMB_TLBEN | ARM_MMU500_ACR_S2CRB_TLBEN;
        vmm_writel_relaxed(reg, gr0_base + ARM_SMMU_GR0_sACR);
    }

    /* Make sure all context banks are disabled and clear CB_FSR  */
    for (i = 0; i < smmu->num_context_banks; ++i) {
        cb_base = ARM_SMMU_CB(smmu, i);

        arm_smmu_write_context_bank(smmu, i);
        vmm_writel_relaxed(FSR_FAULT, cb_base + ARM_SMMU_CB_FSR);

        /*
         * Disable MMU-500's not-particularly-beneficial next-page
         * prefetcher for the sake of errata #841119 and #826419.
         */
        if (smmu->model == ARM_MMU500) {
            reg = vmm_readl_relaxed(cb_base + ARM_SMMU_CB_ACTLR);
            reg &= ~ARM_MMU500_ACTLR_CPRE;
            vmm_writel_relaxed(reg, cb_base + ARM_SMMU_CB_ACTLR);
        }
    }

    /* Invalidate the TLB, just in case */
    vmm_writel_relaxed(0, gr0_base + ARM_SMMU_GR0_TLBIALLH);
    vmm_writel_relaxed(0, gr0_base + ARM_SMMU_GR0_TLBIALLNSNH);

    reg = vmm_readl_relaxed(ARM_SMMU_GR0_NS(smmu) + ARM_SMMU_GR0_sCR0);

    /* Enable fault reporting */
    reg |= (sCR0_GFRE | sCR0_GFIE | sCR0_GCFGFRE | sCR0_GCFGFIE);

    /* Disable TLB broadcasting. */
    reg |= (sCR0_VMIDPNE | sCR0_PTM);

    /* Enable client access, handling unmatched streams as appropriate */
    reg &= ~sCR0_CLIENTPD;
    reg &= ~sCR0_USFCFG; /* HINT: Set sCR0_USFCFG to disable bypass */

    /* Disable forced broadcasting */
    reg &= ~sCR0_FB;

    /* Don't upgrade barriers */
    reg &= ~(sCR0_BSU_MASK << sCR0_BSU_SHIFT);

    /* Push the button */
    arm_smmu_tlb_sync_global(smmu);
    vmm_writel(reg, ARM_SMMU_GR0_NS(smmu) + ARM_SMMU_GR0_sCR0);
}

/**
 * @brief 初始化一个 SMMU 设备
 *
 * @details 分配并清零 arm_smmu_device，记录节点引用、版本与型号，初始化
 *          链表与自旋锁，解析驱动选项并依据设备树判断表遍历一致性。映射
 *          寄存器区并读取其物理地址与大小，以大小的一半定位上下文寄存器
 *          基址；解析 \#global-interrupts 并校验中断总数与上下文中断数，
 *          逐个解析映射中断号。调用能力探测后校验 v2 的上下文 bank 与
 *          中断数量匹配，分配 SMR、S2CR、上下文 bank 数组并初始化信号量
 *          与中断索引。注册全部全局故障中断后复位设备、探测 SMR 字段宽度，
 *          复制控制器名称并注册 IOMMU 控制器，把设备加入 smmu_devices，
 *          若平台总线尚未设置 IOMMU 操作集则注册 arm_smmu_ops。
 *
 * @param[in] node SMMU 设备树节点
 * @param[in] version SMMU 架构版本
 * @param[in] model 具体实现型号
 *
 * @return 成功返回 VMM_OK；任一阶段失败返回负错误码
 *
 * @note 属代码现状，本批仅登记不改。读取寄存器物理地址时误用
 *       vmm_device_tree_regsize() 填充 pa，随后又把尚未初始化的 size 赋给
 *       reg_pa；应改用 vmm_device_tree_regaddr() 并赋值 pa。
 *
 * @note 属代码现状，本批仅登记不改。全局故障中断注册失败时的回滚循环在
 *       i 减到 1 时停止，既注销了刚注册失败的那一项，又漏掉索引 0 的中断。
 *
 * @note 属代码现状，本批仅登记不改。控制器名称溢出或控制器注册失败走
 *       fail_free_cbs 时，未注销此前已成功注册的全局故障中断，中断处理
 *       函数会保留指向已释放 smmu 的指针。
 */

static int arm_smmu_init(vmm_device_tree_node_t *node, enum arm_smmu_arch_version version, enum arm_smmu_implementation model)
{
    int                     ret = VMM_OK, i;
    irq_flags_t             flags;
    virtual_addr_t          va;
    physical_addr_t         pa;
    physical_size_t         size;
    uint32_t                num_irqs, global_irqs;
    struct arm_smmu_device *smmu;

    smmu = vmm_zalloc(sizeof(*smmu));

    if (!smmu) {
        vmm_lerror(node->name, "%s: can't allocate device data\n", __func__);
        ret = VMM_ERR_NOMEM;
        goto fail;
    }

    INIT_LIST_HEAD(&smmu->list);
    vmm_device_tree_ref_node(node);
    smmu->node    = node;
    smmu->version = version;
    smmu->model   = model;
    INIT_SPIN_LOCK(&smmu->global_sync_lock);

    parse_driver_options(smmu);

    if (vmm_device_tree_is_dma_coherent(node)) {
        smmu->features |= ARM_SMMU_FEAT_COHERENT_WALK;
    }

    ret = vmm_device_tree_request_regmap(node, &va, 0, "SMMU");

    if (ret) {
        vmm_lerror(node->name, "%s: can't map device regs\n", __func__);
        goto fail_free_smmu;
    }

    smmu->base = (void *)va;

    ret        = vmm_device_tree_regsize(node, &pa, 0);

    if (ret) {
        vmm_lerror(node->name, "%s: can't find reg physical address\n", __func__);
        goto fail_unmap_regs;
    }

    smmu->reg_pa = size;

    ret          = vmm_device_tree_regsize(node, &size, 0);

    if (ret) {
        vmm_lerror(node->name, "%s: can't find reg size\n", __func__);
        goto fail_unmap_regs;
    }

    smmu->reg_size = size;

    smmu->cb_base  = smmu->base + smmu->reg_size / 2;

    vmm_linfo(node->name, "arm-smmu: phys=0x%" PRIPADDR " size=%" PRIPSIZE "\n", pa, size);

    if (vmm_device_tree_read_u32(node, "#global-interrupts", &global_irqs)) {
        vmm_lerror(
            node->name,
            "%s: can't find #global-intretupts "
            "DT prop\n",
            __func__);
        ret = VMM_ERR_NODEV;
        goto fail_unmap_regs;
    }

    num_irqs = vmm_device_tree_irq_count(node);

    if (num_irqs < global_irqs) {
        vmm_lerror(
            node->name,
            "%s: number of global-intretupts "
            "cannot be larger than total interrupts\n",
            __func__);
        ret = VMM_ERR_NODEV;
        goto fail_unmap_regs;
    }

    smmu->num_global_irqs  = global_irqs;
    smmu->num_context_irqs = num_irqs - global_irqs;

    vmm_linfo(node->name, "arm-smmu: num_irqs=%d num_global_irqs=%d\n", num_irqs, global_irqs);

    if (!smmu->num_context_irqs) {
        vmm_lerror(node->name, "%s: need atleast one context irqs\n", __func__);
        ret = VMM_ERR_NODEV;
        goto fail_unmap_regs;
    }

    smmu->irqs = vmm_zalloc(sizeof(*smmu->irqs) * num_irqs);

    if (!smmu->irqs) {
        vmm_lerror(node->name, "%s: failed to allocate irqs\n", __func__);
        ret = VMM_ERR_NOMEM;
        goto fail_unmap_regs;
    }

    for (i = 0; i < num_irqs; ++i) {
        int irq = vmm_device_tree_irq_parse_map(node, i);

        if (irq < 0) {
            vmm_lerror(node->name, "%s: failed to parse irq%d\n", __func__, i);
            ret = VMM_ERR_NODEV;
            goto fail_free_irqs;
        }

        smmu->irqs[i] = irq;
    }

    ret = arm_smmu_device_cfg_probe(smmu);

    if (ret) {
        vmm_lerror(node->name, "%s: cfg_probe() failed\n", __func__);
        goto fail_free_irqs;
    }

    if (smmu->version == ARM_SMMU_V2 && smmu->num_context_banks != smmu->num_context_irqs) {
        vmm_lerror(
            node->name,
            "%s: found only %d context "
            "interrupt(s) but %d required\n",
            __func__, smmu->num_context_irqs, smmu->num_context_banks);
        ret = VMM_ERR_NODEV;
        goto fail_free_irqs;
    }

    smmu->smrs = vmm_zalloc(smmu->num_mapping_groups * sizeof(*smmu->smrs));

    if (!smmu->smrs) {
        vmm_lerror(node->name, "%s: failed to alloc SMRs\n", __func__);
        ret = VMM_ERR_NOMEM;
        goto fail_free_irqs;
    }

    smmu->s2crs = vmm_zalloc(smmu->num_mapping_groups * sizeof(*smmu->s2crs));

    if (!smmu->s2crs) {
        vmm_lerror(node->name, "%s: failed to alloc S2CRs\n", __func__);
        ret = VMM_ERR_NOMEM;
        goto fail_free_smrs;
    }

    for (i = 0; i < smmu->num_mapping_groups; i++) {
        smmu->s2crs[i] = s2cr_init_val;
    }

    INIT_MUTEX(&smmu->stream_map_mutex);

    smmu->cbs = vmm_zalloc(smmu->num_context_banks * sizeof(*smmu->cbs));

    if (!smmu->cbs) {
        vmm_lerror(node->name, "%s: failed to alloc CBs\n", __func__);
        ret = VMM_ERR_NOMEM;
        goto fail_free_s2crs;
    }

    ARCH_ATOMIC_INIT(&smmu->irptndx, 0);

    for (i = 0; i < smmu->num_global_irqs; ++i) {
        ret = vmm_host_irq_register(smmu->irqs[i], "arm-smmu-global-fault", arm_smmu_global_fault, smmu);

        if (ret) {
            vmm_lerror(
                node->name,
                "%s: failed to register global "
                "irq%d (%u)\n",
                __func__, i, smmu->irqs[i]);

            while (i > 0) {
                vmm_host_irq_unregister(smmu->irqs[i], smmu);
                i--;
            }

            goto fail_free_cbs;
        }
    }

    arm_smmu_device_reset(smmu);
    arm_smmu_test_smr_masks(smmu);

    /* Register IOMMU controller */
    if (strlcpy(smmu->controller.name, smmu->node->name, sizeof(smmu->controller.name)) >= sizeof(smmu->controller.name)) {
        vmm_lerror(node->name, "%s: failed to copy controller name\n", __func__);
        ret = VMM_ERR_OVERFLOW;
        goto fail_free_cbs;
    }

    ret = vmm_iommu_controller_register(&smmu->controller);

    if (ret) {
        vmm_lerror(node->name, "%s: failed to register controller\n", __func__);
        goto fail_free_cbs;
    }

    vmm_spin_lock_irq_save(&smmu_devices_lock, flags);
    list_add_tail(&smmu->list, &smmu_devices);
    vmm_spin_unlock_irq_restore(&smmu_devices_lock, flags);

    ///* Oh, for a proper bus abstraction */
    if (!vmm_iommu_present(&platform_bus)) {
        vmm_bus_set_iommu(&platform_bus, &arm_smmu_ops);
    }

    vmm_linfo(node->name, "arm-smmu: ready!\n");

    return VMM_OK;

fail_free_cbs:
    vmm_free(smmu->cbs);
fail_free_s2crs:
    vmm_free(smmu->s2crs);
fail_free_smrs:
    vmm_free(smmu->smrs);
fail_free_irqs:
    vmm_free(smmu->irqs);
fail_unmap_regs:
    vmm_device_tree_regunmap_release(node, (virtual_addr_t)smmu->base, 0);
fail_free_smmu:
    vmm_device_tree_dref_node(smmu->node);
    vmm_free(smmu);
fail:
    return ret;
}

/**
 * @brief 初始化 ARM SMMU v1 设备
 *
 * @details 以 ARM_SMMU_V1 版本和 GENERIC_SMMU 型号调用 arm_smmu_init()。
 *
 * @param[in] node SMMU 设备树节点
 *
 * @return arm_smmu_init() 的返回值
 */

static int arm_smmu_v1_init(vmm_device_tree_node_t *node)
{
    return arm_smmu_init(node, ARM_SMMU_V1, GENERIC_SMMU);
}

/**
 * @brief 初始化 ARM SMMU v2 设备
 *
 * @details 以 ARM_SMMU_V2 版本和 GENERIC_SMMU 型号调用 arm_smmu_init()。
 *
 * @param[in] node SMMU 设备树节点
 *
 * @return arm_smmu_init() 的返回值
 */

static int arm_smmu_v2_init(vmm_device_tree_node_t *node)
{
    return arm_smmu_init(node, ARM_SMMU_V2, GENERIC_SMMU);
}

/**
 * @brief 初始化 ARM MMU-401 设备
 *
 * @details 以 ARM_SMMU_V1_64K 版本和 GENERIC_SMMU 型号调用
 *          arm_smmu_init()，表示该实现支持 64KB 页。
 *
 * @param[in] node SMMU 设备树节点
 *
 * @return arm_smmu_init() 的返回值
 */

static int arm_smmu_401_init(vmm_device_tree_node_t *node)
{
    return arm_smmu_init(node, ARM_SMMU_V1_64K, GENERIC_SMMU);
}

/**
 * @brief 初始化 ARM MMU-500 设备
 *
 * @details 以 ARM_SMMU_V2 版本和 ARM_MMU500 型号调用 arm_smmu_init()，
 *          使复位流程启用该型号专用的 ACR 与预取器处理。
 *
 * @param[in] node SMMU 设备树节点
 *
 * @return arm_smmu_init() 的返回值
 */

static int arm_smmu_500_init(vmm_device_tree_node_t *node)
{
    return arm_smmu_init(node, ARM_SMMU_V2, ARM_MMU500);
}

/**
 * @brief 初始化 Cavium SMMU v2 设备
 *
 * @details 以 ARM_SMMU_V2 版本和 CAVIUM_SMMUV2 型号调用 arm_smmu_init()，
 *          使能力探测为 erratum 27704 分配全局唯一的 ASID/VMID 基址。
 *
 * @param[in] node SMMU 设备树节点
 *
 * @return arm_smmu_init() 的返回值
 */

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









static int cavium_smmu_v2_init(vmm_device_tree_node_t *node)
{
    return arm_smmu_init(node, ARM_SMMU_V2, CAVIUM_SMMUV2);
}

VMM_IOMMU_INIT_DECLARE(smmu_v1, "arm,smmu-v1", arm_smmu_v1_init);
VMM_IOMMU_INIT_DECLARE(smmu_v2, "arm,smmu-v2", arm_smmu_v2_init);
VMM_IOMMU_INIT_DECLARE(smmu_400, "arm,mmu-400", arm_smmu_v1_init);
VMM_IOMMU_INIT_DECLARE(smmu_401, "arm,mmu-401", arm_smmu_401_init);
VMM_IOMMU_INIT_DECLARE(smmu_500, "arm,mmu-500", arm_smmu_500_init);
VMM_IOMMU_INIT_DECLARE(cavium_smmu_v2, "cavium,smmu-v2", cavium_smmu_v2_init);
