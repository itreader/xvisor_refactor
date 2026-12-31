/**
 * Copyright (c) 2022 Ventana Micro Systems Inc.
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
 * @file cpu_vcpu_nested.c
 * @author Anup Patel (apatel@ventanamicro.com)
 * @brief 虚拟 CPU 嵌套虚拟化功能的实现
 *
 * @details 本文件实现 RISC-V H 扩展下运行虚拟 HS 模式所需的嵌套虚拟化支持，
 *          主要包含：
 *          - 客户机 G 阶段（第二阶段）页表的影子页表与嵌套软件 TLB 管理；
 *          - 虚拟 VS/VU 模式访问的两阶段地址翻译（GVA → GPA → HPA）与缺页处理；
 *          - 虚拟 HS 模式 CSR（hstatus、hgatp、vsatp 等）的陷入模拟；
 *          - 通过共享内存与虚拟 HS 模式软件同步 CSR、HFENCE 请求与自动交换；
 *          - 虚拟 VS 模式中断注入以及 virt 状态切换时的上下文切换。
 */

#include <generic_mmu.h>
#include <libs/list.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_stdio.h>
#include <vmm_timer.h>

#include <cpu_hwcap.h>
#include <cpu_tlb.h>
#include <cpu_vcpu_helper.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_timer.h>
#include <cpu_vcpu_trap.h>
#include <riscv_csr.h>
#include <riscv_sbi.h>

/*
 * 虚拟 HS/U 模式与虚拟 VS/VU 模式共用同一个宿主 VMID。
 * 为实现这一点，需要在以下情况刷新所有客户机 TLB 表项：
 * 1) 嵌套虚拟化状态发生变化（ON => OFF 或 OFF => ON）
 * 2) 客户机 hgatp.VMID 发生变化
 */

/** @brief 嵌套软件 TLB 中指令（取指）TLB 的最大表项数 */
#define NESTED_SWTLB_ITLB_MAX_ENTRY 1024
/** @brief 嵌套软件 TLB 中数据 TLB 的最大表项数 */
#define NESTED_SWTLB_DTLB_MAX_ENTRY 1024
/** @brief 嵌套软件 TLB 的总表项数（指令 TLB 与数据 TLB 之和） */
#define NESTED_SWTLB_MAX_ENTRY      (NESTED_SWTLB_ITLB_MAX_ENTRY + NESTED_SWTLB_DTLB_MAX_ENTRY)

/** @brief 嵌套软件 TLB 的单个表项 */
struct nested_software_tlb_entry {
    double_list_t   head;             /**< 链表节点，挂在活动链表或空闲链表上 */
    struct mmu_page page;             /**< 客户机 G 阶段翻译得到的页信息 */
    struct mmu_page shadow_page;      /**< 映射到影子页表的页信息 */
    uint32_t        shadow_reg_flags; /**< 影子页所在宿主内存区域的属性标志 */
};

/** @brief 一类嵌套软件 TLB（指令或数据）的表项链表集合 */
struct nested_software_tlb_xtlb {
    double_list_t active_list; /**< 活动表项链表，按最近使用顺序排列 */
    double_list_t free_list;   /**< 空闲表项链表 */
};

/** @brief 虚拟 CPU 的嵌套软件 TLB */
struct nested_software_tlb {
    struct nested_software_tlb_xtlb   intr_tlb; /**< 指令（取指）访问使用的软件 TLB */
    struct nested_software_tlb_xtlb   data_tlb; /**< 数据访问使用的软件 TLB */
    struct nested_software_tlb_entry *entries;  /**< 软件 TLB 表项数组 */
};

/**
 * @brief 在嵌套软件 TLB 中查找覆盖指定客户机物理地址的表项
 *
 * @param vcpu 目标虚拟 CPU
 * @param guest_gpa 客户机物理地址
 * @return 命中时返回对应表项（同时刷新其最近使用位置），未命中返回 NULL
 */
static const struct nested_software_tlb_entry *nested_software_tlb_lookup(vmm_vcpu_t *vcpu, physical_addr_t guest_gpa)
{
    struct riscv_priv_nested         *nprivate     = riscv_nested_private(vcpu);
    struct nested_software_tlb       *software_tlb = nprivate->software_tlb;
    struct nested_software_tlb_entry *software_table_entry;

    list_for_each_entry(software_table_entry, &software_tlb->intr_tlb.active_list, head)
    {
        if ((software_table_entry->shadow_page.ia <= guest_gpa) &&
            (guest_gpa < (software_table_entry->shadow_page.ia + software_table_entry->shadow_page.size))) {
            list_del(&software_table_entry->head);
            list_add(&software_table_entry->head, &software_tlb->intr_tlb.active_list);
            return software_table_entry;
        }
    }

    list_for_each_entry(software_table_entry, &software_tlb->data_tlb.active_list, head)
    {
        if ((software_table_entry->shadow_page.ia <= guest_gpa) &&
            (guest_gpa < (software_table_entry->shadow_page.ia + software_table_entry->shadow_page.size))) {
            list_del(&software_table_entry->head);
            list_add(&software_table_entry->head, &software_tlb->data_tlb.active_list);
            return software_table_entry;
        }
    }

    return NULL;
}

/**
 * @brief 新增或更新嵌套软件 TLB 表项，并同步映射影子页
 *
 * @param vcpu 目标虚拟 CPU
 * @param intr_tlb TRUE 表示更新指令 TLB，FALSE 表示更新数据 TLB
 * @param page 客户机 G 阶段翻译得到的页信息
 * @param shadow_page 待映射的影子页信息
 * @param shadow_reg_flags 影子页所在宿主内存区域的属性标志
 *
 * @details 优先使用空闲表项；空闲链表为空时回收最久未使用的表项并解除其
 *          影子页映射。随后建立新的影子页映射并把表项挂到活动链表头部。
 */
static void nested_software_tlb_update(
    vmm_vcpu_t *vcpu, bool intr_tlb, const struct mmu_page *page, const struct mmu_page *shadow_page, uint32_t shadow_reg_flags)
{
    struct riscv_priv_nested         *nprivate     = riscv_nested_private(vcpu);
    struct nested_software_tlb       *software_tlb = nprivate->software_tlb;
    struct nested_software_tlb_entry *software_table_entry;
    struct nested_software_tlb_xtlb  *xtlb;
    int                               rc;

    xtlb = (intr_tlb) ? &software_tlb->intr_tlb : &software_tlb->data_tlb;

    if (!list_empty(&xtlb->free_list)) {
        software_table_entry = list_entry(list_pop(&xtlb->free_list), struct nested_software_tlb_entry, head);
    } else if (!list_empty(&xtlb->active_list)) {
        software_table_entry = list_entry(list_pop_tail(&xtlb->active_list), struct nested_software_tlb_entry, head);
        rc                   = mmu_unmap_page(nprivate->page_table, &software_table_entry->shadow_page);

        if (rc != 0) {
            vmm_panic("%s: shadow page unmap @ 0x%" PRIPADDR " failed (error %d)\n", __func__, software_table_entry->shadow_page.ia, rc);
        }
    } else {
        BUG_ON(1);
    }

    memcpy(&software_table_entry->page, page, sizeof(software_table_entry->page));
    memcpy(&software_table_entry->shadow_page, shadow_page, sizeof(software_table_entry->shadow_page));
    software_table_entry->shadow_reg_flags = shadow_reg_flags;

    rc                                     = mmu_map_page(nprivate->page_table, &software_table_entry->shadow_page);

    if (rc != 0) {
        vmm_panic("%s: shadow page map @ 0x%" PRIPADDR " failed (error %d)\n", __func__, software_table_entry->shadow_page.ia, rc);
    }

    list_add(&software_table_entry->head, &xtlb->active_list);
}

/**
 * @brief 刷新嵌套软件 TLB 中与指定客户机地址范围重叠的表项
 *
 * @param vcpu 目标虚拟 CPU
 * @param guest_gpa 起始客户机物理地址
 * @param guest_gpa_size 地址范围长度（字节）；与 guest_gpa 同时为 0 时表示刷新全部
 *
 * @details 对命中的表项解除影子页映射，并把表项回收到对应 TLB 的空闲链表尾部。
 */
void cpu_vcpu_nested_software_tlb_flush(vmm_vcpu_t *vcpu, physical_addr_t guest_gpa, physical_size_t guest_gpa_size)
{
    struct riscv_priv_nested         *nprivate     = riscv_nested_private(vcpu);
    struct nested_software_tlb       *software_tlb = nprivate->software_tlb;
    physical_addr_t                   start, end, pstart, pend;
    struct nested_software_tlb_entry *software_table_entry, *nswte;
    int                               rc;

    if (!guest_gpa && !guest_gpa_size) {
        start = 0;
        end   = ~start;
    } else {
        start = guest_gpa;
        end   = guest_gpa + guest_gpa_size - 1;
    }

    list_for_each_entry_safe(software_table_entry, nswte, &software_tlb->intr_tlb.active_list, head)
    {
        pstart = software_table_entry->page.ia;
        pend   = software_table_entry->page.ia + software_table_entry->page.size - 1;

        if ((end < pstart) || (pend < start)) {
            continue;
        }

        list_del(&software_table_entry->head);

        rc = mmu_unmap_page(nprivate->page_table, &software_table_entry->shadow_page);

        if (rc != 0) {
            vmm_panic("%s: shadow page unmap @ 0x%" PRIPADDR " failed (error %d)\n", __func__, software_table_entry->shadow_page.ia, rc);
        }

        list_add_tail(&software_table_entry->head, &software_tlb->intr_tlb.free_list);
    }

    list_for_each_entry_safe(software_table_entry, nswte, &software_tlb->data_tlb.active_list, head)
    {
        pstart = software_table_entry->page.ia;
        pend   = software_table_entry->page.ia + software_table_entry->page.size - 1;

        if ((end < pstart) || (pend < start)) {
            continue;
        }

        list_del(&software_table_entry->head);

        rc = mmu_unmap_page(nprivate->page_table, &software_table_entry->shadow_page);

        if (rc != 0) {
            vmm_panic("%s: shadow page unmap @ 0x%" PRIPADDR " failed (error %d)\n", __func__, software_table_entry->shadow_page.ia, rc);
        }

        list_add_tail(&software_table_entry->head, &software_tlb->data_tlb.free_list);
    }
}

/**
 * @brief 初始化虚拟 CPU 的嵌套软件 TLB
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，内存不足返回 VMM_ERR_NOMEM
 *
 * @details 分配软件 TLB 描述结构与表项数组，并把所有表项按类别
 *          挂到指令 TLB 或数据 TLB 的空闲链表上。
 */
static int nested_software_tlb_init(vmm_vcpu_t *vcpu)
{
    int                               i;
    struct nested_software_tlb       *software_tlb;
    struct nested_software_tlb_entry *software_table_entry;
    struct riscv_priv_nested         *nprivate = riscv_nested_private(vcpu);

    software_tlb                               = vmm_zalloc(sizeof(*software_tlb));

    if (!software_tlb) {
        return VMM_ERR_NOMEM;
    }

    INIT_LIST_HEAD(&software_tlb->intr_tlb.active_list);
    INIT_LIST_HEAD(&software_tlb->intr_tlb.free_list);
    INIT_LIST_HEAD(&software_tlb->data_tlb.active_list);
    INIT_LIST_HEAD(&software_tlb->data_tlb.free_list);

    software_tlb->entries = vmm_zalloc(sizeof(*software_tlb->entries) * NESTED_SWTLB_MAX_ENTRY);

    if (!software_tlb->entries) {
        vmm_free(software_tlb);
        return VMM_ERR_NOMEM;
    }

    for (i = 0; i < NESTED_SWTLB_MAX_ENTRY; i++) {
        software_table_entry = &software_tlb->entries[i];
        INIT_LIST_HEAD(&software_table_entry->head);

        if (i < NESTED_SWTLB_ITLB_MAX_ENTRY) {
            list_add_tail(&software_table_entry->head, &software_tlb->intr_tlb.free_list);
        } else {
            list_add_tail(&software_table_entry->head, &software_tlb->data_tlb.free_list);
        }
    }

    nprivate->software_tlb = software_tlb;
    return VMM_OK;
}

/**
 * @brief 释放虚拟 CPU 的嵌套软件 TLB
 *
 * @param vcpu 目标虚拟 CPU
 */
static void nested_software_tlb_deinit(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_nested   *nprivate     = riscv_nested_private(vcpu);
    struct nested_software_tlb *software_tlb = nprivate->software_tlb;

    vmm_free(software_tlb->entries);
    vmm_free(software_tlb);
}

/** @brief G 阶段或 VS 阶段关闭分页时用于地址对齐的块大小（RV64 为 L2 块，RV32 为 L1 块） */
#ifdef CONFIG_64BIT
#define NESTED_MMU_OFF_BLOCK_SIZE PAGE_TABLE_L2_BLOCK_SIZE
#else
#define NESTED_MMU_OFF_BLOCK_SIZE PAGE_TABLE_L1_BLOCK_SIZE
#endif

/** @brief 嵌套地址翻译的访问类型 */
enum nested_xlate_access {
    NESTED_XLATE_LOAD = 0, /**< 取数（读）访问 */
    NESTED_XLATE_STORE,    /**< 存数（写）访问 */
    NESTED_XLATE_FETCH,    /**< 取指访问 */
};

/** @brief 嵌套地址翻译上下文，用于在翻译过程中传递输入并收集结果与缺页信息 */
struct nested_xlate_context {
    /* 正在执行地址翻译的虚拟 CPU */
    vmm_vcpu_t *vcpu;

    /* 生成缺页时使用的原始访问类型 */
    enum nested_xlate_access original_access;

    /* 来自 CSR 或指令的访问细节 */
    bool     smode;
    uint64_t sstatus;
    bool     hlvx;

    /* 最终得到的宿主内存区域信息 */
    physical_addr_t host_pa;
    physical_size_t host_sz;
    uint32_t        host_reg_flags;

    /* 缺页信息 */
    physical_size_t nostage_page_sz;
    physical_size_t gstage_page_sz;
    physical_size_t vsstage_page_sz;
    uint64_t        scause;
    uint64_t        stval;
    uint64_t        htval;
};

/**
 * @brief 初始化嵌套地址翻译上下文
 *
 * @param __x 待初始化的上下文指针
 * @param __v 发起访问的虚拟 CPU
 * @param __a 原始访问类型
 * @param __smode 陷入是否来自虚拟 S 模式（即访问由虚拟 HS 模式发起）
 * @param __sstatus 虚拟 VS 模式的 sstatus（取自 vsstatus CSR）
 * @param __hlvx 是否为 HLVX 隐含访问
 *
 * @details 先清零所有翻译结果与缺页字段，再写入入参。
 */
#define nested_xlate_context_init(__x, __v, __a, __smode, __sstatus, __hlvx)                                                                         \
    do {                                                                                                                                             \
        (__x)->vcpu            = (__v);                                                                                                              \
        (__x)->original_access = (__a);                                                                                                              \
        (__x)->smode           = (__smode);                                                                                                          \
        (__x)->sstatus         = (__sstatus);                                                                                                        \
        (__x)->hlvx            = (__hlvx);                                                                                                           \
        (__x)->host_pa         = 0;                                                                                                                  \
        (__x)->host_sz         = 0;                                                                                                                  \
        (__x)->host_reg_flags  = 0;                                                                                                                  \
        (__x)->nostage_page_sz = 0;                                                                                                                  \
        (__x)->gstage_page_sz  = 0;                                                                                                                  \
        (__x)->vsstage_page_sz = 0;                                                                                                                  \
        (__x)->scause          = 0;                                                                                                                  \
        (__x)->stval           = 0;                                                                                                                  \
        (__x)->htval           = 0;                                                                                                                  \
    } while (0)

/**
 * @brief 检查宿主内存区域属性是否允许指定的客户机访问
 *
 * @param guest_access 客户机访问类型
 * @param reg_flags 宿主内存区域属性标志
 * @return 允许访问返回 VMM_OK，否则返回 VMM_ERR_FAULT
 *
 * @details 取数与取指访问要求区域为 RAM 或 ROM，存数访问要求区域为 RAM。
 */
static int nested_nostage_perm_check(enum nested_xlate_access guest_access, uint32_t reg_flags)
{
    if ((guest_access == NESTED_XLATE_LOAD) || (guest_access == NESTED_XLATE_FETCH)) {
        if (!(reg_flags & (VMM_REGION_IS_RAM | VMM_REGION_IS_ROM))) {
            return VMM_ERR_FAULT;
        }
    } else if (guest_access == NESTED_XLATE_STORE) {
        if (!(reg_flags & VMM_REGION_IS_RAM)) {
            return VMM_ERR_FAULT;
        }
    } else {
        /* 其余访问类型无需额外权限检查 */
    }

    return VMM_OK;
}

/**
 * @brief 以指定块大小将客户机 HPA 翻译为宿主 PA
 *
 * @param guest 客户机描述符
 * @param guest_hpa 客户机物理地址
 * @param block_size 翻译使用的块大小
 * @param guest_access 客户机访问类型
 * @param out_host_pa 输出宿主物理地址，可为 NULL
 * @param out_host_sz 输出映射区域大小，可为 NULL
 * @param out_host_reg_flags 输出宿主区域属性标志，可为 NULL
 * @return 成功返回 VMM_OK；映射不存在、区域大小不足或权限不允许返回 VMM_ERR_FAULT
 */
static int nested_xlate_nostage_single(
    struct vmm_guest *guest, physical_addr_t guest_hpa, physical_size_t block_size, enum nested_xlate_access guest_access,
    physical_addr_t *out_host_pa, physical_size_t *out_host_sz, uint32_t *out_host_reg_flags)
{
    int             rc;
    uint32_t        reg_flags = 0x0;
    physical_size_t availsz   = 0;
    physical_addr_t inaddr, outaddr = 0;

    inaddr = guest_hpa & ~(block_size - 1);

    /* 查询宿主物理地址映射 */
    rc     = vmm_guest_physical_map(guest, inaddr, block_size, &outaddr, &availsz, &reg_flags);

    if ((rc != 0) || (availsz < block_size)) {
        return VMM_ERR_FAULT;
    }

    /* 检查内存区域权限 */
    rc = nested_nostage_perm_check(guest_access, reg_flags);

    if (rc != 0) {
        return rc;
    }

    /* 更新输出参数 */
    if (out_host_pa != NULL) {
        *out_host_pa = outaddr;
    }

    if (out_host_sz != NULL) {
        *out_host_sz = block_size;
    }

    if (out_host_reg_flags != NULL) {
        *out_host_reg_flags = reg_flags;
    }

    return VMM_OK;
}

/**
 * @brief 根据原始访问类型记录 G 阶段缺页信息
 *
 * @param xc 嵌套地址翻译上下文
 * @param guest_gpa 触发缺页的客户机物理地址
 *
 * @details 把 htval 记录为缺页客户机物理地址右移 2 位，并设置对应的 scause。
 */
static void nested_gstage_write_fault(struct nested_xlate_context *xc, physical_addr_t guest_gpa)
{
    /* 此处 scause 必须为 0，否则说明缺页信息被重复设置 */
    BUG_ON(xc->scause);

    switch (xc->original_access) {
        case NESTED_XLATE_LOAD:
            xc->scause = CAUSE_LOAD_GUEST_PAGE_FAULT;
            xc->htval  = guest_gpa >> 2;
            break;

        case NESTED_XLATE_STORE:
            xc->scause = CAUSE_STORE_GUEST_PAGE_FAULT;
            xc->htval  = guest_gpa >> 2;
            break;

        case NESTED_XLATE_FETCH:
            xc->scause = CAUSE_FETCH_GUEST_PAGE_FAULT;
            xc->htval  = guest_gpa >> 2;
            break;

        default:
            break;
    };
}

/**
 * @brief 按由小到大的块大小尝试将客户机 HPA 翻译为宿主 PA
 *
 * @param xc 嵌套地址翻译上下文
 * @param guest_hpa 客户机物理地址
 * @param guest_access 客户机访问类型
 * @return 始终返回 VMM_OK
 *
 * @details 依次尝试 L0、L1 块大小（RV64 还会尝试 L2），取能够覆盖的最大映射，
 *          结果保存在上下文的 host_pa、host_sz 与 host_reg_flags 字段中。
 */
static int nested_xlate_nostage(struct nested_xlate_context *xc, physical_addr_t guest_hpa, enum nested_xlate_access guest_access)
{
    int             rc;
    uint32_t        outflags = 0;
    physical_size_t outsz    = 0;
    physical_addr_t outaddr  = 0;

    /* 以 L0 块大小翻译宿主物理地址 */
    rc = nested_xlate_nostage_single(xc->vcpu->guest, guest_hpa, PAGE_TABLE_L0_BLOCK_SIZE, guest_access, &outaddr, &outsz, &outflags);

    if (rc != 0) {
        return rc;
    }

    /* 尝试以 L1 块大小翻译宿主物理地址 */
    rc = nested_xlate_nostage_single(xc->vcpu->guest, guest_hpa, PAGE_TABLE_L1_BLOCK_SIZE, guest_access, &outaddr, &outsz, &outflags);

    if (rc != 0) {
        goto done;
    }

#ifdef CONFIG_64BIT
    /* 尝试以 L2 块大小翻译宿主物理地址 */
    rc = nested_xlate_nostage_single(xc->vcpu->guest, guest_hpa, PAGE_TABLE_L2_BLOCK_SIZE, guest_access, &outaddr, &outsz, &outflags);

    if (rc != 0) {
        goto done;
    }

#endif

done:
    /* 更新输出参数 */
    xc->host_pa        = outaddr;
    xc->host_sz        = outsz;
    xc->host_reg_flags = outflags;

    return VMM_OK;
}

/**
 * @brief 来自 G 阶段页表遍历的缺页回调
 *
 * @param opaque 嵌套地址翻译上下文
 * @param stage 页表阶段（MMU_STAGE2）
 * @param level 触发缺页的页表级别
 * @param guest_gpa 触发缺页的客户机物理地址
 */
static void nested_gstage_setfault(void *opaque, int stage, int level, physical_addr_t guest_gpa)
{
    struct nested_xlate_context *xc = opaque;

    xc->gstage_page_sz              = arch_mmu_level_block_size(stage, level);
    nested_gstage_write_fault(xc, guest_gpa);
}

/**
 * @brief G 阶段页表遍历使用的 GPA → HPA 转换回调
 *
 * @param opaque 嵌套地址翻译上下文
 * @param stage 页表阶段（当前未使用）
 * @param level 页表级别（当前未使用）
 * @param guest_hpa 客户机物理地址
 * @param out_host_pa 输出宿主物理地址
 * @return 成功返回 VMM_OK，翻译失败返回错误码
 */
static int nested_gstage_gpa2hpa(void *opaque, int stage, int level, physical_addr_t guest_hpa, physical_addr_t *out_host_pa)
{
    int                          rc;
    physical_size_t              outsz   = 0;
    physical_addr_t              outaddr = 0;
    struct nested_xlate_context *xc      = opaque;

    rc = nested_xlate_nostage_single(xc->vcpu->guest, guest_hpa, PAGE_TABLE_L0_BLOCK_SIZE, NESTED_XLATE_LOAD, &outaddr, &outsz, NULL);

    if (rc != 0) {
        return rc;
    }

    *out_host_pa = outaddr | (guest_hpa & (outsz - 1));
    return VMM_OK;
}

/** @brief G 阶段页表遍历使用的回调集合 */
static struct mmu_get_guest_page_ops nested_xlate_gstage_ops = {
    .gpa2hpa  = nested_gstage_gpa2hpa,
    .setfault = nested_gstage_setfault,
};

/**
 * @brief 将客户机 GPA 翻译为宿主 PA（G 阶段翻译加宿主地址映射）
 *
 * @param xc 嵌套地址翻译上下文
 * @param guest_gpa 客户机物理地址
 * @param guest_access 客户机访问类型
 * @return 成功返回 VMM_OK；权限不足或映射缺失返回 VMM_ERR_FAULT，
 *         G 阶段模式非法返回 VMM_ERR_FAIL
 *
 * @details 先查询嵌套软件 TLB；未命中时遍历客户机 G 阶段页表，再通过宿主
 *          客户机地址空间得到宿主物理地址，并据此更新影子页与软件 TLB。
 */
static int nested_xlate_gstage(struct nested_xlate_context *xc, physical_addr_t guest_gpa, enum nested_xlate_access guest_access)
{
    int                                     rc;
    uint64_t                                mode;
    bool                                    perm_fault = FALSE;
    physical_addr_t                         pgtlb, guest_hpa;
    struct mmu_page                         page, shadow_page;
    const struct nested_software_tlb_entry *software_table_entry = NULL;
    struct riscv_priv_nested               *nprivate             = riscv_nested_private(xc->vcpu);

    /* 查找客户机 G 阶段页 */
    mode                                                         = (nprivate->hgatp & HGATP_MODE) >> HGATP_MODE_SHIFT;
    software_table_entry                                         = nested_software_tlb_lookup(xc->vcpu, guest_gpa);

    if (software_table_entry != NULL) {
        memcpy(&page, &software_table_entry->page, sizeof(page));
    } else if (mode == HGATP_MODE_OFF) {
        memset(&page, 0, sizeof(page));
        page.size           = NESTED_MMU_OFF_BLOCK_SIZE;
        page.ia             = guest_gpa & ~(page.size - 1);
        page.oa             = guest_gpa & ~(page.size - 1);
        page.flags.dirty    = 1;
        page.flags.accessed = 1;
        page.flags.global   = 1;
        page.flags.user     = 1;
        page.flags.read     = 1;
        page.flags.write    = 1;
        page.flags.execute  = 1;
        page.flags.valid    = 1;
    } else {
        switch (mode) {
#ifdef CONFIG_64BIT

            case HGATP_MODE_SV57X4:
                rc = 4;
                break;

            case HGATP_MODE_SV48X4:
                rc = 3;
                break;

            case HGATP_MODE_SV39X4:
                rc = 2;
                break;
#else

            case HGATP_MODE_SV32X4:
                rc = 1;
                break;
#endif

            default:
                return VMM_ERR_FAIL;
        }

        pgtlb = (nprivate->hgatp & HGATP_PPN) << PAGE_TABLE_PAGE_SIZE_SHIFT;
        rc    = mmu_get_guest_page(pgtlb, MMU_STAGE2, rc, &nested_xlate_gstage_ops, xc, guest_gpa, &page);

        if (rc != 0) {
            return rc;
        }
    }

    /* 检查客户机 G 阶段页权限 */
    if (!page.flags.user) {
        perm_fault = TRUE;
    } else if ((guest_access == NESTED_XLATE_FETCH) || xc->hlvx) {
        perm_fault = !page.flags.execute;
    } else if (guest_access == NESTED_XLATE_LOAD) {
        perm_fault = !(page.flags.read || ((xc->sstatus & SSTATUS_MXR) && page.flags.execute)) || !page.flags.accessed;
    } else if (guest_access == NESTED_XLATE_STORE) {
        perm_fault = !page.flags.read || !page.flags.write || !page.flags.accessed || !page.flags.dirty;
    } else {
        /* 其余访问类型不会产生 G 阶段权限缺页 */
    }

    if (perm_fault) {
        xc->gstage_page_sz = page.size;
        nested_gstage_write_fault(xc, guest_gpa);
        return VMM_ERR_FAULT;
    }

    /* 更新宿主内存区域信息 */
    if (software_table_entry != NULL) {
        /* 从软件 TLB 表项获取宿主侧信息 */
        xc->host_pa        = software_table_entry->shadow_page.oa;
        xc->host_sz        = software_table_entry->shadow_page.size;
        xc->host_reg_flags = software_table_entry->shadow_reg_flags;

        /* 检查影子页权限 */
        rc                 = VMM_ERR_FAULT;

        switch (guest_access) {
            case NESTED_XLATE_LOAD:
                if (software_table_entry->shadow_page.flags.read) {
                    rc = VMM_OK;
                }

                break;

            case NESTED_XLATE_STORE:
                if (software_table_entry->shadow_page.flags.read && software_table_entry->shadow_page.flags.write) {
                    rc = VMM_OK;
                }

                break;

            case NESTED_XLATE_FETCH:
                if (software_table_entry->shadow_page.flags.execute) {
                    rc = VMM_OK;
                }

                break;

            default:
                break;
        }

        if (rc != 0) {
            if (rc == VMM_ERR_FAULT) {
                xc->nostage_page_sz = page.size;
                nested_gstage_write_fault(xc, guest_gpa);
            }

            return rc;
        }
    } else {
        /* 计算客户机 HPA */
        guest_hpa = page.oa | (guest_gpa & (page.size - 1));

        /* 将客户机 HPA 翻译为宿主 PA */
        rc        = nested_xlate_nostage(xc, guest_hpa, guest_access);

        if (rc != 0) {
            if (rc == VMM_ERR_FAULT) {
                xc->nostage_page_sz = page.size;
                nested_gstage_write_fault(xc, guest_gpa);
            }

            return rc;
        }

        /* 更新输出地址与大小 */
        if (page.size <= xc->host_sz) {
            xc->host_pa |= guest_hpa & (xc->host_sz - 1);
            xc->host_sz = page.size;
            xc->host_pa &= ~(xc->host_sz - 1);
        }

        /* 构造影子页 */
        memset(&shadow_page, 0, sizeof(shadow_page));
        shadow_page.ia             = (page.size <= xc->host_sz) ? page.ia : guest_gpa & ~(xc->host_sz - 1);
        shadow_page.oa             = xc->host_pa;
        shadow_page.size           = xc->host_sz;
        shadow_page.flags.dirty    = 1;
        shadow_page.flags.accessed = 1;
        shadow_page.flags.global   = 0;
        shadow_page.flags.user     = 1;
        shadow_page.flags.read     = 0;

        if ((xc->host_reg_flags & (VMM_REGION_IS_RAM | VMM_REGION_IS_ROM)) && page.flags.read) {
            shadow_page.flags.read = 1;
        }

        shadow_page.flags.write = 0;

        if ((xc->host_reg_flags & VMM_REGION_IS_RAM) && page.flags.write) {
            shadow_page.flags.write = 1;
        }

        shadow_page.flags.execute = page.flags.execute;
        shadow_page.flags.valid   = 1;

        /* 更新软件 TLB */
        nested_software_tlb_update(xc->vcpu, (guest_access == NESTED_XLATE_FETCH) ? TRUE : FALSE, &page, &shadow_page, xc->host_reg_flags);
    }

    return VMM_OK;
}

/**
 * @brief 根据原始访问类型记录 VS 阶段缺页信息
 *
 * @param xc 嵌套地址翻译上下文
 * @param guest_gva 触发缺页的客户机虚拟地址
 *
 * @details 仅在 scause 尚未设置时填入普通缺页原因，随后记录 stval；
 *          若 G 阶段已产生客户机缺页，则保留 G 阶段的缺页原因。
 */
static void nested_vsstage_write_fault(struct nested_xlate_context *xc, physical_addr_t guest_gva)
{
    switch (xc->original_access) {
        case NESTED_XLATE_LOAD:
            if (!xc->scause) {
                xc->scause = CAUSE_LOAD_PAGE_FAULT;
            }

            xc->stval = guest_gva;
            break;

        case NESTED_XLATE_STORE:
            if (!xc->scause) {
                xc->scause = CAUSE_STORE_PAGE_FAULT;
            }

            xc->stval = guest_gva;
            break;

        case NESTED_XLATE_FETCH:
            if (!xc->scause) {
                xc->scause = CAUSE_FETCH_PAGE_FAULT;
            }

            xc->stval = guest_gva;
            break;

        default:
            break;
    };
}

/**
 * @brief 来自 VS 阶段页表遍历的缺页回调
 *
 * @param opaque 嵌套地址翻译上下文
 * @param stage 页表阶段（MMU_STAGE1）
 * @param level 触发缺页的页表级别
 * @param guest_gva 触发缺页的客户机虚拟地址
 */
static void nested_vsstage_setfault(void *opaque, int stage, int level, physical_addr_t guest_gva)
{
    struct nested_xlate_context *xc = opaque;

    xc->vsstage_page_sz             = arch_mmu_level_block_size(stage, level);
    nested_vsstage_write_fault(xc, guest_gva);
}

/**
 * @brief VS 阶段页表遍历使用的 GPA → HPA 转换回调
 *
 * @param opaque 嵌套地址翻译上下文
 * @param stage 页表阶段（当前未使用）
 * @param level 页表级别（当前未使用）
 * @param guest_gpa 客户机物理地址
 * @param out_host_pa 输出宿主物理地址
 * @return 成功返回 VMM_OK，翻译失败返回错误码
 */
static int nested_vsstage_gpa2hpa(void *opaque, int stage, int level, physical_addr_t guest_gpa, physical_addr_t *out_host_pa)
{
    int                          rc;
    struct nested_xlate_context *xc = opaque;

    rc                              = nested_xlate_gstage(xc, guest_gpa, NESTED_XLATE_LOAD);

    if (rc != 0) {
        return rc;
    }

    *out_host_pa = xc->host_pa | (guest_gpa & (xc->host_sz - 1));
    return VMM_OK;
}

/** @brief VS 阶段页表遍历使用的回调集合 */
static struct mmu_get_guest_page_ops nested_xlate_vsstage_ops = {
    .setfault = nested_vsstage_setfault,
    .gpa2hpa  = nested_vsstage_gpa2hpa,
};

/**
 * @brief 将客户机 GVA 经 VS 阶段与 G 阶段翻译为宿主 PA
 *
 * @param xc 嵌套地址翻译上下文
 * @param guest_gva 客户机虚拟地址
 * @param guest_access 客户机访问类型
 * @return 成功返回 VMM_OK，权限不足或映射缺失返回 VMM_ERR_FAULT，
 *         VS 阶段模式非法返回 VMM_ERR_FAIL
 *
 * @details 先遍历客户机 VS 阶段页表得到 GPA，再调用 G 阶段翻译得到宿主 PA，
 *          并按最终可用的宿主映射大小裁剪页范围。
 */
static int nested_xlate_vsstage(struct nested_xlate_context *xc, physical_addr_t guest_gva, enum nested_xlate_access guest_access)
{
    int                       rc;
    uint64_t                  mode;
    struct mmu_page           page;
    bool                      perm_fault = FALSE;
    physical_addr_t           pgtlb, guest_gpa;
    struct riscv_priv_nested *nprivate = riscv_nested_private(xc->vcpu);

    /* 查找客户机 VS 阶段页 */
    mode                               = (nprivate->vsatp & SATP_MODE) >> SATP_MODE_SHIFT;

    if (mode == SATP_MODE_OFF) {
        memset(&page, 0, sizeof(page));
        page.size           = NESTED_MMU_OFF_BLOCK_SIZE;
        page.ia             = guest_gva & ~(page.size - 1);
        page.oa             = guest_gva & ~(page.size - 1);
        page.flags.dirty    = 1;
        page.flags.accessed = 1;
        page.flags.global   = 1;
        page.flags.user     = 1;
        page.flags.read     = 1;
        page.flags.write    = 1;
        page.flags.execute  = 1;
        page.flags.valid    = 1;
    } else {
        switch (mode) {
#ifdef CONFIG_64BIT

            case SATP_MODE_SV57:
                rc = 4;
                break;

            case SATP_MODE_SV48:
                rc = 3;
                break;

            case SATP_MODE_SV39:
                rc = 2;
                break;
#else

            case SATP_MODE_SV32:
                rc = 1;
                break;
#endif

            default:
                return VMM_ERR_FAIL;
        }

        pgtlb = (nprivate->vsatp & SATP_PPN) << PAGE_TABLE_PAGE_SIZE_SHIFT;
        rc    = mmu_get_guest_page(pgtlb, MMU_STAGE1, rc, &nested_xlate_vsstage_ops, xc, guest_gva, &page);

        if (rc != 0) {
            return rc;
        }
    }

    /* 检查客户机 VS 阶段页权限 */
    if (page.flags.user ? (xc->smode && ((guest_access == NESTED_XLATE_FETCH) || (xc->sstatus & SSTATUS_SUM))) : !xc->smode) {
        perm_fault = TRUE;
    } else if ((guest_access == NESTED_XLATE_FETCH) || xc->hlvx) {
        perm_fault = !page.flags.execute;
    } else if (guest_access == NESTED_XLATE_LOAD) {
        perm_fault = !(page.flags.read || ((xc->sstatus & SSTATUS_MXR) && page.flags.execute)) || !page.flags.accessed;
    } else if (guest_access == NESTED_XLATE_STORE) {
        perm_fault = !page.flags.read || !page.flags.write || !page.flags.accessed || !page.flags.dirty;
    } else {
        /* 其余访问类型不会产生 VS 阶段权限缺页 */
    }

    if (perm_fault) {
        xc->vsstage_page_sz = page.size;
        nested_vsstage_write_fault(xc, guest_gva);
        return VMM_ERR_FAULT;
    }

    /* 计算客户机 GPA */
    guest_gpa = page.oa | (guest_gva & (page.size - 1));

    /* 将客户机 GPA 翻译为宿主 PA */
    rc        = nested_xlate_gstage(xc, guest_gpa, guest_access);

    if (rc != 0) {
        if (rc == VMM_ERR_FAULT) {
            nested_vsstage_write_fault(xc, guest_gva);
        }

        return rc;
    }

    /* 更新输出地址与大小 */
    if (page.size <= xc->host_sz) {
        xc->host_pa |= guest_gpa & (xc->host_sz - 1);
        xc->host_sz = page.size;
        xc->host_pa &= ~(xc->host_sz - 1);
    } else {
        page.ia   = guest_gva & ~(xc->host_sz - 1);
        page.oa   = guest_gpa & ~(xc->host_sz - 1);
        page.size = xc->host_sz;
    }

    return VMM_OK;
}

/**
 * @brief 初始化虚拟 CPU 的嵌套虚拟化资源
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK，内存不足返回 VMM_ERR_NOMEM
 *
 * @details 分配 G 阶段影子页表（硬件支持时携带第二阶段 VMID 标签），
 *          并初始化嵌套软件 TLB。
 */
int cpu_vcpu_nested_init(vmm_vcpu_t *vcpu)
{
    int                       rc;
    uint32_t                  page_table_attr = 0, page_table_hw_tag = 0;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    if (riscv_stage2_vmid_available()) {
        page_table_hw_tag = riscv_stage2_vmid_nested + vcpu->guest->id;
        page_table_attr |= MMU_ATTR_HW_TAG_VALID;
    }

    nprivate->page_table = mmu_page_table_alloc(MMU_STAGE2, -1, page_table_attr, page_table_hw_tag);

    if (!nprivate->page_table) {
        return VMM_ERR_NOMEM;
    }

    rc = nested_software_tlb_init(vcpu);

    if (rc != 0) {
        mmu_page_table_free(nprivate->page_table);
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 复位虚拟 CPU 的嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 清空嵌套软件 TLB、解除共享内存映射，并把所有虚拟 HS/VS 模式
 *          CSR 恢复为复位值。
 */
void cpu_vcpu_nested_reset(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    cpu_vcpu_nested_software_tlb_flush(vcpu, 0, 0);
    nprivate->virt = FALSE;

    if (nprivate->shmem != NULL) {
        vmm_host_memory_unmap((virtual_addr_t)nprivate->shmem);
        nprivate->shmem = NULL;
    }
#ifdef CONFIG_64BIT
    nprivate->hstatus = HSTATUS_VSXL_RV64 << HSTATUS_VSXL_SHIFT;
#else
    nprivate->hstatus = 0;
#endif
    nprivate->hedeleg     = 0;
    nprivate->hideleg     = 0;
    nprivate->hvip        = 0;
    nprivate->hcounteren  = 0;
    nprivate->htimedelta  = 0;
    nprivate->htimedeltah = 0;
    nprivate->htval       = 0;
    nprivate->htinst      = 0;
    nprivate->henvcfg     = 0;
    nprivate->henvcfgh    = 0;
    nprivate->hgatp       = 0;
    nprivate->vsstatus    = 0;
    nprivate->vsie        = 0;
    nprivate->vstvec      = 0;
    nprivate->vsscratch   = 0;
    nprivate->vsepc       = 0;
    nprivate->vscause     = 0;
    nprivate->vstval      = 0;
    nprivate->vsatp       = 0;

    nprivate->hvictl      = 0;
}

/**
 * @brief 释放虚拟 CPU 的嵌套虚拟化资源
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 释放嵌套软件 TLB 与 G 阶段影子页表。
 */
void cpu_vcpu_nested_deinit(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    nested_software_tlb_deinit(vcpu);
    mmu_page_table_free(nprivate->page_table);
}

/**
 * @brief 打印虚拟 CPU 的嵌套虚拟化相关寄存器
 *
 * @param cdev 输出字符设备
 * @param vcpu 目标虚拟 CPU
 *
 * @details 仅当虚拟 CPU 支持 H 扩展时输出；打印内容为虚拟 HS 模式可见的
 *          H 扩展 CSR 与虚拟 S 模式 CSR。
 */
void cpu_vcpu_nested_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return;
    }

    vmm_cdev_printf(cdev, "\n");
    vmm_cdev_printf(cdev, "    %s=%s\n", "       virt", (nprivate->virt) ? "on" : "off");
    vmm_cdev_printf(cdev, "\n");
#ifdef CONFIG_64BIT
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR "\n", " htimedelta", nprivate->htimedelta);
#else
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", " htimedelta", nprivate->htimedelta, "htimedeltah", nprivate->htimedeltah);
#endif
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "    hstatus", nprivate->hstatus, "      hgatp", nprivate->hgatp);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "    hedeleg", nprivate->hedeleg, "    hideleg", nprivate->hideleg);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "       hvip", nprivate->hvip, " hcounteren", nprivate->hcounteren);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "      htval", nprivate->htval, "     htinst", nprivate->htinst);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "   vsstatus", nprivate->vsstatus, "       vsie", nprivate->vsie);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "      vsatp", nprivate->vsatp, "     vstvec", nprivate->vstvec);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "  vsscratch", nprivate->vsscratch, "      vsepc", nprivate->vsepc);
    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR " %s=0x%" PRIADDR "\n", "    vscause", nprivate->vscause, "     vstval", nprivate->vstval);

    vmm_cdev_printf(cdev, "(V) %s=0x%" PRIADDR "\n", "     hvictl", nprivate->hvictl);
}

/**
 * @brief 模拟虚拟 VS/VU 模式对 S 模式 CSR 的读写
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param csr_num 被访问的 CSR 编号
 * @param val 读写值指针；非 NULL 时输出读取结果
 * @param new_val 待写入的新值
 * @param wr_mask 写掩码，为 0 表示只读访问
 * @return 成功返回 VMM_OK，否则返回 TRAP_RETURN_* 形式的陷入返回值
 *
 * @details 仅对处于嵌套虚拟化状态的虚拟 CPU 生效：读取值由虚拟 CSR 与
 *          硬件状态组合而成，写入值按各 CSR 允许的位掩码更新。
 */
int cpu_vcpu_nested_smode_csr_rmw(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask)
{
    uint64_t                  tmp64;
    int                       csr_shift = 0;
    bool                      read_only = FALSE;
    uint64_t                 *csr, tmpcsr = 0, csr_rdor = 0;
    uint64_t                  zero = 0, writeable_mask = 0;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    riscv_stats_private(vcpu)->nested_smode_csr_rmw++;

    /*
     * 对虚拟 HS/U 模式而言这些 CSR 不应产生陷入，因为本函数只为
     * 虚拟 VS/VU 模式模拟这些 CSR。
     */
    if (!riscv_nested_virt(vcpu)) {
        return VMM_ERR_INVALID;
    }

    /*
     * 虚拟 VU 模式访问这些 CSR 时，应作为非法指令陷入转发给
     * 虚拟 HS 模式。
     */
    if (!(regs->hstatus & HSTATUS_SPVP)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    switch (csr_num) {
        case CSR_SIE:
            if (nprivate->hvictl & HVICTL_VTI) {
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            csr            = &nprivate->vsie;
            writeable_mask = VSIE_WRITEABLE & (nprivate->hideleg >> 1);
            break;

        case CSR_SIEH:
            if (nprivate->hvictl & HVICTL_VTI) {
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            csr = &zero;
            break;

        case CSR_SIP:
            if (nprivate->hvictl & HVICTL_VTI) {
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            csr            = &nprivate->hvip;
            csr_rdor       = cpu_vcpu_timer_vs_irq(vcpu) ? HVIP_VSTIP : 0;
            csr_shift      = 1;
            writeable_mask = HVIP_VSSIP & nprivate->hideleg;
            break;

        case CSR_SIPH:
            if (nprivate->hvictl & HVICTL_VTI) {
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            csr = &zero;
            break;

        case CSR_STIMECMP:
            if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                return TRAP_RETURN_ILLEGAL_INSN;
            }

#ifdef CONFIG_32BIT

            if (!(nprivate->henvcfgh & ENVCFGH_STCE)) {
#else

            if (!(nprivate->henvcfg & ENVCFG_STCE)) {
#endif
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            tmpcsr         = cpu_vcpu_timer_vs_cycle(vcpu);
            csr            = &tmpcsr;
            writeable_mask = -1UL;
            break;
#ifdef CONFIG_32BIT

        case CSR_STIMECMPH:
            if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                return TRAP_RETURN_ILLEGAL_INSN;
            }

            if (!(nprivate->henvcfgh & ENVCFGH_STCE)) {
                return TRAP_RETURN_VIRTUAL_INSN;
            }

            tmpcsr         = cpu_vcpu_timer_vs_cycle(vcpu) >> 32;
            csr            = &tmpcsr;
            writeable_mask = -1UL;
            break;
#endif

        default:
            return TRAP_RETURN_ILLEGAL_INSN;
    }

    if (val != NULL) {
        *val = (csr_shift < 0) ? (*csr | csr_rdor) << -csr_shift : (*csr | csr_rdor) >> csr_shift;
    }

    if (read_only) {
        return TRAP_RETURN_ILLEGAL_INSN;
    } else if (wr_mask != 0U) {
        writeable_mask = (csr_shift < 0) ? writeable_mask >> -csr_shift : writeable_mask << csr_shift;
        wr_mask        = (csr_shift < 0) ? wr_mask >> -csr_shift : wr_mask << csr_shift;
        new_val        = (csr_shift < 0) ? new_val >> -csr_shift : new_val << csr_shift;
        wr_mask &= writeable_mask;
        *csr = (*csr & ~wr_mask) | (new_val & wr_mask);

        switch (csr_num) {
            case CSR_STIMECMP:
#ifdef CONFIG_32BIT
                tmp64 = cpu_vcpu_timer_vs_cycle(vcpu);
                tmp64 &= ~0xffffffffULL;
                tmp64 |= tmpcsr;
#else
                tmp64 = tmpcsr;
#endif
                cpu_vcpu_timer_vs_start(vcpu, tmp64);
                break;
#ifdef CONFIG_32BIT

            case CSR_STIMECMPH:
                tmp64 = cpu_vcpu_timer_vs_cycle(vcpu);
                tmp64 &= ~0xffffffff00000000ULL;
                tmp64 |= ((uint64_t)tmpcsr) << 32;
                cpu_vcpu_timer_vs_start(vcpu, tmp64);
                break;
#endif

            default:
                break;
        }
    } else {
        /* 无写入掩码时无需更新 CSR 内容 */
    }

    return VMM_OK;
}

/**
 * @brief 模拟虚拟 HS 模式对 H 扩展 CSR 的读写（内部实现）
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param priv_check 是否检查当前特权级（虚拟 U 模式访问 H 扩展 CSR 视为非法）
 * @param csr_num 被访问的 CSR 编号
 * @param val 读写值指针；非 NULL 时输出读取结果
 * @param new_val 待写入的新值
 * @param wr_mask 写掩码，为 0 表示只读访问
 * @return 成功返回 VMM_OK，否则返回 TRAP_RETURN_* 形式的陷入返回值
 *
 * @details 根据 CSR 编号选择虚拟 CSR 或硬件快照，按允许的位掩码完成读写；
 *          hgatp、vsatp 的模式字段会被限制为宿主支持的模式，虚拟机 ID
 *          或模式变化时会使嵌套软件 TLB 失效。
 */
static int __cpu_vcpu_nested_hext_csr_rmw(
    vmm_vcpu_t *vcpu, arch_regs_t *regs, bool priv_check, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask)
{
    uint64_t                  tmp64;
    int                       csr_shift = 0;
    bool                      read_only = FALSE, nuke_software_tlb = FALSE;
    uint32_t                  csr_private = (csr_num >> 8) & 0x3;
    uint64_t                 *csr, tmpcsr = 0, csr_rdor = 0;
    uint64_t                  mode, zero = 0, writeable_mask = 0;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /*
     * 来自虚拟 VS 与虚拟 VU 模式的陷入应作为虚拟指令陷入
     * 转发给虚拟 HS 模式。
     */
    if (riscv_nested_virt(vcpu)) {
        return (csr_private == (PRV_S + 1)) ? TRAP_RETURN_VIRTUAL_INSN : TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * 若虚拟 CPU 不支持 H 扩展，则把陷入作为非法指令陷入
     * 转发给虚拟 HS 模式。
     */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    /*
     * H 扩展 CSR 不允许在虚拟 U 模式下访问，因此把陷入作为
     * 非法指令陷入转发给虚拟 HS 模式。
     */
    if (priv_check && !(regs->hstatus & HSTATUS_SPVP)) {
        return TRAP_RETURN_ILLEGAL_INSN;
    }

    switch (csr_num) {
        case CSR_HSTATUS:
            csr            = &nprivate->hstatus;
            writeable_mask = HSTATUS_VTSR | HSTATUS_VTW | HSTATUS_VTVM | HSTATUS_HU | HSTATUS_SPVP | HSTATUS_SPV | HSTATUS_GVA;

            if ((wr_mask & HSTATUS_SPV) != 0U) {
                /*
                 * 若 hstatus.SPV == 1，则为虚拟 HS 模式开启宿主 SRET
                 * 陷入，使宿主在虚拟 HS 模式执行下一条 SRET 指令时
                 * 可以进行嵌套世界切换。
                 *
                 * 若 hstatus.SPV == 0，则为虚拟 HS 模式关闭宿主 SRET
                 * 陷入，确保宿主不会因虚拟 HS 模式为处理一般中断/陷入
                 * 而执行的 SRET 指令进行嵌套世界切换。
                 */
                regs->hstatus &= ~HSTATUS_VTSR;
                regs->hstatus |= (new_val & HSTATUS_SPV) ? HSTATUS_VTSR : 0;
            }

            break;

        case CSR_HEDELEG:
            csr            = &nprivate->hedeleg;
            writeable_mask = HEDELEG_WRITEABLE;
            break;

        case CSR_HIDELEG:
            csr            = &nprivate->hideleg;
            writeable_mask = HIDELEG_WRITEABLE;
            break;

        case CSR_HVIP:
            csr            = &nprivate->hvip;
            writeable_mask = HVIP_WRITEABLE;
            break;

        case CSR_HIE:
            csr            = &nprivate->vsie;
            csr_shift      = -1;
            writeable_mask = HVIP_WRITEABLE;
            break;

        case CSR_HIP:
            csr            = &nprivate->hvip;
            csr_rdor       = cpu_vcpu_timer_vs_irq(vcpu) ? HVIP_VSTIP : 0;
            writeable_mask = HVIP_VSSIP;
            break;

        case CSR_HGEIP:
            csr       = &zero;
            read_only = TRUE;
            break;

        case CSR_HGEIE:
            csr = &zero;
            break;

        case CSR_HCOUNTEREN:
            csr            = &nprivate->hcounteren;
            writeable_mask = HCOUNTEREN_WRITEABLE;
            break;

        case CSR_HTIMEDELTA:
            csr            = &nprivate->htimedelta;
            writeable_mask = -1UL;
            break;
#ifndef CONFIG_64BIT

        case CSR_HTIMEDELTAH:
            csr            = &nprivate->htimedeltah;
            writeable_mask = -1UL;
            break;
#endif

        case CSR_HTVAL:
            csr            = &nprivate->htval;
            writeable_mask = -1UL;
            break;

        case CSR_HTINST:
            csr            = &nprivate->htinst;
            writeable_mask = -1UL;
            break;

        case CSR_HGATP:
            csr            = &nprivate->hgatp;
            writeable_mask = HGATP_MODE | HGATP_VMID | HGATP_PPN;

            if ((wr_mask & HGATP_MODE) != 0U) {
                mode = (new_val & HGATP_MODE) >> HGATP_MODE_SHIFT;

                switch (mode) {
                    /*
                     * 我们（有意）在 RV64 上只支持 Sv39x4、在 RV32 上
                     * 只支持 Sv32x4 作为客户机 G 阶段模式，以便加快
                     * 客户机 G 阶段的软件页表遍历。
                     */
#ifdef CONFIG_64BIT
                    case HGATP_MODE_SV39X4:
                        if ((riscv_stage2_mode != HGATP_MODE_SV57X4) && (riscv_stage2_mode != HGATP_MODE_SV48X4) &&
                            (riscv_stage2_mode != HGATP_MODE_SV39X4)) {
                            mode = HGATP_MODE_OFF;
                        }

                        break;
#else

                    case HGATP_MODE_SV32X4:
                        if (riscv_stage2_mode != HGATP_MODE_SV32X4) {
                            mode = HGATP_MODE_OFF;
                        }

                        break;
#endif

                    default:
                        mode = HGATP_MODE_OFF;
                        break;
                }

                new_val &= ~HGATP_MODE;
                new_val |= (mode << HGATP_MODE_SHIFT) & HGATP_MODE;

                if (((new_val ^ nprivate->hgatp) & HGATP_MODE) != 0U) {
                    nuke_software_tlb = TRUE;
                }
            }

            if ((wr_mask & HGATP_VMID) != 0U) {
                if (((new_val ^ nprivate->hgatp) & HGATP_VMID) != 0U) {
                    nuke_software_tlb = TRUE;
                }
            }

            break;

        case CSR_HENVCFG:
            csr = &nprivate->henvcfg;
#ifdef CONFIG_32BIT
            writeable_mask = 0;
#else
            writeable_mask = ENVCFG_STCE;
#endif
            break;
#ifdef CONFIG_32BIT

        case CSR_HENVCFGH:
            csr            = &nprivate->henvcfgh;
            writeable_mask = ENVCFGH_STCE;
            break;
#endif

        case CSR_VSSTATUS:
            csr = &nprivate->vsstatus;
            writeable_mask =
                SSTATUS_SIE | SSTATUS_SPIE | SSTATUS_UBE | SSTATUS_SPP | SSTATUS_SUM | SSTATUS_MXR | SSTATUS_FS | SSTATUS_VS | SSTATUS_UXL;
            break;

        case CSR_VSIP:
            csr            = &nprivate->hvip;
            csr_rdor       = cpu_vcpu_timer_vs_irq(vcpu) ? HVIP_VSTIP : 0;
            csr_shift      = 1;
            writeable_mask = HVIP_VSSIP & nprivate->hideleg;
            break;

        case CSR_VSIE:
            csr            = &nprivate->vsie;
            writeable_mask = VSIE_WRITEABLE & (nprivate->hideleg >> 1);
            break;

        case CSR_VSTVEC:
            csr            = &nprivate->vstvec;
            writeable_mask = -1UL;
            break;

        case CSR_VSSCRATCH:
            csr            = &nprivate->vsscratch;
            writeable_mask = -1UL;
            break;

        case CSR_VSEPC:
            csr            = &nprivate->vsepc;
            writeable_mask = -1UL;
            break;

        case CSR_VSCAUSE:
            csr            = &nprivate->vscause;
            writeable_mask = 0x1fUL;
            break;

        case CSR_VSTVAL:
            csr            = &nprivate->vstval;
            writeable_mask = -1UL;
            break;

        case CSR_VSATP:
            csr            = &nprivate->vsatp;
            writeable_mask = SATP_MODE | SATP_ASID | SATP_PPN;

            if ((wr_mask & SATP_MODE) != 0U) {
                mode = (new_val & SATP_MODE) >> SATP_MODE_SHIFT;

                switch (mode) {
#ifdef CONFIG_64BIT

                    case SATP_MODE_SV57:
                        if (riscv_stage1_mode != SATP_MODE_SV57) {
                            mode = SATP_MODE_OFF;
                        }

                        break;

                    case SATP_MODE_SV48:
                        if ((riscv_stage1_mode != SATP_MODE_SV57) && (riscv_stage1_mode != SATP_MODE_SV48)) {
                            mode = SATP_MODE_OFF;
                        }

                        break;

                    case SATP_MODE_SV39:
                        if ((riscv_stage1_mode != SATP_MODE_SV57) && (riscv_stage1_mode != SATP_MODE_SV48) && (riscv_stage1_mode != SATP_MODE_SV39)) {
                            mode = SATP_MODE_OFF;
                        }

                        break;
#else

                    case SATP_MODE_SV32:
                        if (riscv_stage1_mode != SATP_MODE_SV32) {
                            mode = SATP_MODE_OFF;
                        }

                        break;
#endif

                    default:
                        mode = SATP_MODE_OFF;
                        break;
                }

                new_val &= ~SATP_MODE;
                new_val |= (mode << SATP_MODE_SHIFT) & SATP_MODE;
            }

            break;

        case CSR_VSTIMECMP:
            if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                return TRAP_RETURN_ILLEGAL_INSN;
            }

            tmpcsr         = cpu_vcpu_timer_vs_cycle(vcpu);
            csr            = &tmpcsr;
            writeable_mask = -1UL;
            break;
#ifdef CONFIG_32BIT

        case CSR_VSTIMECMPH:
            if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                return TRAP_RETURN_ILLEGAL_INSN;
            }

            tmpcsr         = cpu_vcpu_timer_vs_cycle(vcpu) >> 32;
            csr            = &tmpcsr;
            writeable_mask = -1UL;
            break;
#endif

        case CSR_HVICTL:
            csr            = &nprivate->hvictl;
            writeable_mask = HVICTL_VTI | HVICTL_IID | HVICTL_IPRIOM | HVICTL_IPRIO;
            break;

        default:
            return TRAP_RETURN_ILLEGAL_INSN;
    }

    if (val != NULL) {
        *val = (csr_shift < 0) ? (*csr | csr_rdor) << -csr_shift : (*csr | csr_rdor) >> csr_shift;
    }

    if (read_only) {
        return TRAP_RETURN_ILLEGAL_INSN;
    } else if (wr_mask != 0U) {
        writeable_mask = (csr_shift < 0) ? writeable_mask >> -csr_shift : writeable_mask << csr_shift;
        wr_mask        = (csr_shift < 0) ? wr_mask >> -csr_shift : wr_mask << csr_shift;
        new_val        = (csr_shift < 0) ? new_val >> -csr_shift : new_val << csr_shift;
        wr_mask &= writeable_mask;
        *csr = (*csr & ~wr_mask) | (new_val & wr_mask);

        switch (csr_num) {
            case CSR_VSTIMECMP:
#ifdef CONFIG_32BIT
                tmp64 = cpu_vcpu_timer_vs_cycle(vcpu);
                tmp64 &= ~0xffffffffULL;
                tmp64 |= tmpcsr;
#else
                tmp64 = tmpcsr;
#endif
                cpu_vcpu_timer_vs_start(vcpu, tmp64);
                break;
#ifdef CONFIG_32BIT

            case CSR_VSTIMECMPH:
                tmp64 = cpu_vcpu_timer_vs_cycle(vcpu);
                tmp64 &= ~0xffffffff00000000ULL;
                tmp64 |= ((uint64_t)tmpcsr) << 32;
                cpu_vcpu_timer_vs_start(vcpu, tmp64);
                break;
#endif

            case CSR_HTIMEDELTA:
                if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                    cpu_vcpu_timer_vs_restart(vcpu);
                }

                break;
#ifdef CONFIG_32BIT

            case CSR_HTIMEDELTAH:
                if (riscv_isa_extension_available(riscv_private(vcpu)->isa, SSTC)) {
                    cpu_vcpu_timer_vs_restart(vcpu);
                }

                break;
#endif

            default:
                break;
        }
    } else {
        /* 无写入掩码时无需更新 CSR 内容 */
    }

    cpu_vcpu_nested_update_shmem(vcpu, csr_num, *csr);

    if (nuke_software_tlb) {
        cpu_vcpu_nested_software_tlb_flush(vcpu, 0, 0);
    }

    return VMM_OK;
}

/**
 * @brief 模拟虚拟 HS 模式对 H 扩展 CSR 的读写
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param csr_num 被访问的 CSR 编号
 * @param val 读写值指针；非 NULL 时输出读取结果
 * @param new_val 待写入的新值
 * @param wr_mask 写掩码，为 0 表示只读访问
 * @return 成功返回 VMM_OK，否则返回 TRAP_RETURN_* 形式的陷入返回值
 */
int cpu_vcpu_nested_hext_csr_rmw(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint32_t csr_num, uint64_t *val, uint64_t new_val, uint64_t wr_mask)
{
    riscv_stats_private(vcpu)->nested_hext_csr_rmw++;

    return __cpu_vcpu_nested_hext_csr_rmw(vcpu, regs, TRUE, csr_num, val, new_val, wr_mask);
}

/**
 * @brief 建立客户机与虚拟 HS 模式软件之间的共享内存
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param addr 共享内存的客户机物理地址；全 1 表示关闭共享内存
 * @return 成功返回 VMM_OK，地址非法返回 VMM_ERR_INVALID，
 *         内存区域不满足要求返回 VMM_ERR_RANGE，映射失败返回 VMM_ERR_IO
 *
 * @details 先解除旧的共享内存映射，再校验地址对齐与区域属性，
 *          最后把共享内存中的 CSR 状态同步到虚拟 CPU。
 */
int cpu_vcpu_nested_setup_shmem(vmm_vcpu_t *vcpu, arch_regs_t *regs, physical_addr_t addr)
{
    int                       rc;
    uint32_t                  reg_flags;
    physical_size_t           availsz;
    physical_addr_t           shmem_hpa;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 若共享内存已存在则先解除映射 */
    if (nprivate->shmem != NULL) {
        vmm_host_memory_unmap((virtual_addr_t)nprivate->shmem);
        nprivate->shmem = NULL;
    }

    /* 共享内存地址为全 1 时表示不启用共享内存 */
    if (addr == -1UL) {
        return VMM_OK;
    }

    if (addr & ((1UL << SBI_NACL_SHMEM_ADDR_SHIFT) - 1)) {
        return VMM_ERR_INVALID;
    }

    /* 获取共享内存的宿主物理地址与区域属性 */
    rc = vmm_guest_physical_map(vcpu->guest, addr, SBI_NACL_SHMEM_SIZE, &shmem_hpa, &availsz, &reg_flags);

    if (rc || (availsz < SBI_NACL_SHMEM_SIZE) || !(reg_flags & VMM_REGION_IS_RAM)) {
        return VMM_ERR_RANGE;
    }

    /* 映射共享内存 */
    nprivate->shmem = (void *)vmm_host_memory_map(shmem_hpa, SBI_NACL_SHMEM_SIZE, VMM_MEMORY_FLAGS_NORMAL);

    if (!nprivate->shmem) {
        return VMM_ERR_IO;
    }

    /* 最后同步新映射共享内存中的 CSR 状态 */
    cpu_vcpu_nested_sync_csr(vcpu, regs, -1UL);

    return VMM_OK;
}

/**
 * @brief 将 CSR 的新值写入共享内存并清除脏位
 *
 * @param vcpu 目标虚拟 CPU
 * @param csr_num CSR 编号
 * @param csr_val CSR 新值
 *
 * @details 共享内存不可用时直接返回；写入值按小端格式存放，
 *          同时清除脏位图中对应的位。
 */
void cpu_vcpu_nested_update_shmem(vmm_vcpu_t *vcpu, uint32_t csr_num, uint64_t csr_val)
{
    uint8_t                  *dbmap;
    uint32_t                  cidx;
    uint64_t                 *csrs;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 共享内存不可用时无需处理 */
    if (!nprivate->shmem) {
        return;
    }

    csrs       = nprivate->shmem + SBI_NACL_SHMEM_CSR_OFFSET;
    dbmap      = nprivate->shmem + SBI_NACL_SHMEM_DBITMAP_OFFSET;

    /* 把 csr_val 写入共享内存 */
    cidx       = SBI_NACL_SHMEM_CSR_INDEX(csr_num);
    csrs[cidx] = vmm_cpu_to_le_long(csr_val);

    /* 清除脏位图中的对应位 */
    dbmap[cidx >> 3] &= ~(((uint8_t)1) << (cidx & 0x7));
}

/** @brief 需要通过共享内存同步的 H 扩展与虚拟 S 模式 CSR 列表 */
static const uint32_t nested_sync_csrs[] = {
    CSR_HSTATUS,     CSR_HEDELEG,    CSR_HIDELEG, CSR_VSTIMECMP, CSR_VSTIMECMPH, CSR_HVIP,      CSR_HIE,   CSR_HIP,     CSR_HGEIP,  CSR_HGEIE,
    CSR_HCOUNTEREN,  CSR_HTIMEDELTA,
#ifndef CONFIG_64BIT
    CSR_HTIMEDELTAH,
#endif
    CSR_HTVAL,       CSR_HTINST,     CSR_HGATP,   CSR_HENVCFG,
#ifndef CONFIG_64BIT
    CSR_HENVCFGH,
#endif
    CSR_HVICTL,      CSR_VSSTATUS,   CSR_VSIP,    CSR_VSIE,      CSR_VSTVEC,     CSR_VSSCRATCH, CSR_VSEPC, CSR_VSCAUSE, CSR_VSTVAL, CSR_VSATP,
};

/**
 * @brief 查询共享内存中指定 CSR 的脏位
 *
 * @param vcpu 目标虚拟 CPU
 * @param csr_num CSR 编号
 * @return 共享内存可用且该 CSR 被标记为脏时返回 TRUE，否则返回 FALSE
 */
bool cpu_vcpu_nested_check_shmem(vmm_vcpu_t *vcpu, uint32_t csr_num)
{
    uint8_t                  *dbmap;
    uint32_t                  cidx;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 共享内存不可用时视为不脏 */
    if (!nprivate->shmem) {
        return FALSE;
    }

    dbmap = nprivate->shmem + SBI_NACL_SHMEM_DBITMAP_OFFSET;
    cidx  = SBI_NACL_SHMEM_CSR_INDEX(csr_num);
    return (dbmap[cidx >> 3] & (1U << (cidx & 0x7))) ? TRUE : FALSE;
}

/**
 * @brief 从共享内存同步 CSR 到虚拟 CPU 状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param csr_num 要同步的 CSR 编号；为 -1UL 时同步列表中的全部 CSR
 * @return 成功返回 VMM_OK，编号非法返回 VMM_ERR_INVALID，
 *         共享内存不可用返回 VMM_ERR_NOSYS
 *
 * @details 对每个待同步的 CSR，若共享内存中的脏位置位则取出对应值，
 *          以全写掩码调用内部 CSR 读写函数完成更新。
 */
int cpu_vcpu_nested_sync_csr(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t csr_num)
{
    uint32_t                  i, cidx, cnum;
    uint64_t                 *csrs, new_val, wr_mask;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 确保 CSR 编号是合法的 HS 模式 CSR 或 -1UL */
    if ((csr_num != -1UL) && (((1UL << 12) <= csr_num) || ((csr_num & 0x300) != 0x200))) {
        return VMM_ERR_INVALID;
    }

    /* 共享内存不可用时直接失败 */
    if (!nprivate->shmem) {
        return VMM_ERR_NOSYS;
    }

    csrs = nprivate->shmem + SBI_NACL_SHMEM_CSR_OFFSET;

    /* 逐个同步共享内存中的 CSR */
    for (i = 0; i < array_size(nested_sync_csrs); i++) {
        cnum = nested_sync_csrs[i];

        if ((csr_num != -1UL) && (csr_num != cnum)) {
            continue;
        }

        /* 从共享内存获取 CSR 的脏值 */
        new_val = 0;
        wr_mask = 0;

        if (cpu_vcpu_nested_check_shmem(vcpu, cnum)) {
            wr_mask = -1UL;
            cidx    = SBI_NACL_SHMEM_CSR_INDEX(cnum);
            new_val = vmm_le_long_to_cpu(csrs[cidx]);
        }

        /* 更新 CSR 与共享内存 */
        __cpu_vcpu_nested_hext_csr_rmw(vcpu, regs, FALSE, cnum, NULL, new_val, wr_mask);
    }

    return VMM_OK;
}

/**
 * @brief 处理共享内存中的 HFENCE 请求
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文（当前未使用）
 * @param entry_num 要处理的 HFENCE 表项编号；为 -1UL 时处理全部表项
 * @return 成功返回 VMM_OK，编号非法返回 VMM_ERR_INVALID，
 *         共享内存不可用返回 VMM_ERR_NOSYS
 *
 * @details 逐项解析虚拟 HS 模式软件提交的 GVMA/VVMA 刷新请求，分别刷新
 *          嵌套软件 TLB 或执行硬件 HFENCE 指令。
 */
int cpu_vcpu_nested_sync_hfence(vmm_vcpu_t *vcpu, arch_regs_t *regs, uint64_t entry_num)
{
    uint64_t                  i, p, *entry, hgatp;
    uint64_t                  ctrl, type, order, vmid, asid, pnum, pcount;
    struct riscv_priv_nested *nprivate     = riscv_nested_private(vcpu);
    uint64_t                  current_vmid = (nprivate->hgatp & HGATP_VMID) >> HGATP_VMID_SHIFT;
    uint64_t                  first = 0, last = SBI_NACL_SHMEM_HFENCE_ENTRY_MAX - 1;

    /* 确保表项编号合法 */
    if (entry_num != -1UL) {
        if (entry_num >= SBI_NACL_SHMEM_HFENCE_ENTRY_MAX) {
            return VMM_ERR_INVALID;
        }

        first = entry_num;
        last  = entry_num;
    }

    /* 共享内存不可用时直接失败 */
    if (!nprivate->shmem) {
        return VMM_ERR_NOSYS;
    }

    /* 逐个处理 HFENCE 表项 */
    for (i = first; i <= last; i++) {
        /* 读取控制字 */
        entry = nprivate->shmem + SBI_NACL_SHMEM_HFENCE_ENTRY_CTRL(i);
        ctrl  = vmm_le_long_to_cpu(*entry);

        /* 检查并清除待处理位 */
        if (!(ctrl & SBI_NACL_SHMEM_HFENCE_CTRL_PEND)) {
            continue;
        }

        ctrl &= ~SBI_NACL_SHMEM_HFENCE_CTRL_PEND;
        *entry = vmm_cpu_to_le_long(ctrl);

        /* 提取控制字中的其余字段 */
        type   = (ctrl >> SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_SHIFT) & SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_MASK;
        order  = (ctrl >> SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_SHIFT) & SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_MASK;
        order += SBI_NACL_SHMEM_HFENCE_ORDER_BASE;
        vmid   = (ctrl >> SBI_NACL_SHMEM_HFENCE_CTRL_VMID_SHIFT) & SBI_NACL_SHMEM_HFENCE_CTRL_VMID_MASK;
        asid   = ctrl & SBI_NACL_SHMEM_HFENCE_CTRL_ASID_MASK;

        /* 读取页地址与页数量 */
        entry  = nprivate->shmem + SBI_NACL_SHMEM_HFENCE_ENTRY_PNUM(i);
        pnum   = vmm_le_long_to_cpu(*entry);
        entry  = nprivate->shmem + SBI_NACL_SHMEM_HFENCE_ENTRY_PCOUNT(i);
        pcount = vmm_le_long_to_cpu(*entry);

        /* 处理该 HFENCE 表项 */
        switch (type) {
            case SBI_NACL_SHMEM_HFENCE_TYPE_GVMA:
                cpu_vcpu_nested_software_tlb_flush(vcpu, pnum << order, pcount << order);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_ALL:
                cpu_vcpu_nested_software_tlb_flush(vcpu, 0, 0);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_VMID:
                if (current_vmid != vmid) {
                    break;
                }

                cpu_vcpu_nested_software_tlb_flush(vcpu, pnum << order, pcount << order);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_VMID_ALL:
                if (current_vmid != vmid) {
                    break;
                }

                cpu_vcpu_nested_software_tlb_flush(vcpu, 0, 0);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_VVMA:
                hgatp = mmu_page_table_hw_tag(nprivate->page_table);
                hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);

                if ((PAGE_TABLE_PAGE_SIZE / sizeof(arch_pte_t)) < pcount) {
                    __hfence_vvma_all();
                } else {
                    for (p = pnum; p < (pnum + pcount); p++) {
                        __hfence_vvma_va(p << order);
                    }
                }

                csr_write(CSR_HGATP, hgatp);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ALL:
                hgatp = mmu_page_table_hw_tag(nprivate->page_table);
                hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);
                __hfence_vvma_all();
                csr_write(CSR_HGATP, hgatp);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ASID:
                hgatp = mmu_page_table_hw_tag(nprivate->page_table);
                hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);

                if ((PAGE_TABLE_PAGE_SIZE / sizeof(arch_pte_t)) < pcount) {
                    __hfence_vvma_asid(asid);
                } else {
                    for (p = pnum; p < (pnum + pcount); p++) {
                        __hfence_vvma_asid_va(p << order, asid);
                    }
                }

                csr_write(CSR_HGATP, hgatp);
                break;

            case SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ASID_ALL:
                hgatp = mmu_page_table_hw_tag(nprivate->page_table);
                hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);
                __hfence_vvma_asid(asid);
                csr_write(CSR_HGATP, hgatp);
                break;

            default:
                break;
        }
    }

    return VMM_OK;
}

/**
 * @brief 虚拟 HS 模式执行 SRET 前的准备工作
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 *
 * @details 同步共享内存中的 CSR 与 HFENCE 请求，从共享内存暂存区恢复
 *          通用寄存器，并在 virt 状态可能由 OFF 变为 ON 时执行 CSR 自动交换。
 */
void cpu_vcpu_nested_prep_sret(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    int                       i;
    uint64_t                 *src_x, *dst_x;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 共享内存不可用时无需处理 */
    if (!nprivate->shmem) {
        return;
    }

    /* 同步共享内存中的全部 CSR */
    cpu_vcpu_nested_sync_csr(vcpu, regs, -1UL);

    /* 同步共享内存中的全部 HFENCE 请求 */
    cpu_vcpu_nested_sync_hfence(vcpu, regs, -1UL);

    /* 从共享内存暂存区恢复通用寄存器 */
    for (i = 1; i <= SBI_NACL_SHMEM_SRET_X_LAST; i++) {
        dst_x  = (void *)regs + SBI_NACL_SHMEM_SRET_X(i);
        src_x  = nprivate->shmem + SBI_NACL_SHMEM_SRET_OFFSET + SBI_NACL_SHMEM_SRET_X(i);
        *dst_x = vmm_le_long_to_cpu(*src_x);
    }

    /*
     * 嵌套虚拟化状态可能由 OFF 切换为 ON，因此需要执行嵌套
     * CSR 自动交换功能。
     */
    cpu_vcpu_nested_autoswap(vcpu, regs);
}

/**
 * @brief 按共享内存中的标志执行 CSR 自动交换
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 *
 * @details 当前仅支持 hstatus 的自动交换：读出共享内存中保存的值写入
 *          虚拟 CSR，再把原值写回共享内存。
 */
void cpu_vcpu_nested_autoswap(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    uint64_t                  tmp, *autoswap;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    /* 共享内存不可用时无需处理 */
    if (!nprivate->shmem) {
        return;
    }

    /* 按标志交换 CSR */
    autoswap = nprivate->shmem + SBI_NACL_SHMEM_AUTOSWAP_OFFSET;

    if (vmm_le_long_to_cpu(*autoswap) & SBI_NACL_SHMEM_AUTOSWAP_FLAG_HSTATUS) {
        autoswap = nprivate->shmem + SBI_NACL_SHMEM_AUTOSWAP_OFFSET + SBI_NACL_SHMEM_AUTOSWAP_HSTATUS;
        __cpu_vcpu_nested_hext_csr_rmw(vcpu, regs, FALSE, CSR_HSTATUS, &tmp, vmm_le_long_to_cpu(*autoswap), -1UL);
        *autoswap = vmm_cpu_to_le_long(tmp);
    }
}

/**
 * @brief 处理来自虚拟 VS/VU 模式的客户机缺页
 *
 * @param vcpu 目标虚拟 CPU
 * @param trap_from_smode 陷入是否来自虚拟 S 模式（虚拟 HS 模式）
 * @param trap 描述本次缺页的陷入信息
 * @param out_trap 输出重定向后的陷入信息
 * @return 成功返回 VMM_OK，翻译过程出错时返回对应错误码
 *
 * @details 先用 htval 与 stval 还原缺页的客户机物理地址，再执行 G 阶段
 *          翻译以更新影子页表与嵌套软件 TLB；若翻译产生新的缺页，
 *          则改写 out_trap 以便把缺页注入客户机。
 */
int cpu_vcpu_nested_page_fault(vmm_vcpu_t *vcpu, bool trap_from_smode, const struct cpu_vcpu_trap *trap, struct cpu_vcpu_trap *out_trap)
{
    int                         rc = VMM_OK;
    physical_addr_t             guest_gpa;
    struct nested_xlate_context xc;
    enum nested_xlate_access    guest_access;

    /*
     * 本函数用于处理虚拟 VS/VU 模式产生的客户机缺页。
     *
     * 我们对触发缺页的客户机 GPA 执行一次客户机 GPA 到宿主 PA
     * 的翻译，以便更新嵌套软件 TLB 与影子页表。
     */

    guest_gpa = ((physical_addr_t)trap->htval << 2);
    guest_gpa |= ((physical_addr_t)trap->stval & 0x3);

    switch (trap->scause) {
        case CAUSE_LOAD_GUEST_PAGE_FAULT:
            riscv_stats_private(vcpu)->nested_load_guest_page_fault++;
            guest_access = NESTED_XLATE_LOAD;
            break;

        case CAUSE_STORE_GUEST_PAGE_FAULT:
            riscv_stats_private(vcpu)->nested_store_guest_page_fault++;
            guest_access = NESTED_XLATE_STORE;
            break;

        case CAUSE_FETCH_GUEST_PAGE_FAULT:
            riscv_stats_private(vcpu)->nested_fetch_guest_page_fault++;
            guest_access = NESTED_XLATE_FETCH;
            break;

        default:
            memcpy(out_trap, trap, sizeof(*out_trap));
            return VMM_OK;
    }

    nested_xlate_context_init(&xc, vcpu, guest_access, trap_from_smode, csr_read(CSR_VSSTATUS), FALSE);
    rc = nested_xlate_gstage(&xc, guest_gpa, guest_access);

    if (rc == VMM_ERR_FAULT) {
        switch (xc.scause) {
            case CAUSE_LOAD_GUEST_PAGE_FAULT:
                riscv_stats_private(vcpu)->nested_redir_load_guest_page_fault++;
                break;

            case CAUSE_STORE_GUEST_PAGE_FAULT:
                riscv_stats_private(vcpu)->nested_redir_store_guest_page_fault++;
                break;

            case CAUSE_FETCH_GUEST_PAGE_FAULT:
                riscv_stats_private(vcpu)->nested_redir_fetch_guest_page_fault++;
                break;

            default:
                break;
        }

        out_trap->sepc   = trap->sepc;
        out_trap->scause = xc.scause;
        out_trap->stval  = trap->stval;
        out_trap->htval  = xc.htval;
        out_trap->htinst = trap->htinst;
        rc               = VMM_OK;
    }

    return rc;
}

/**
 * @brief 处理虚拟 HS 模式的 HFENCE.VVMA 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 要刷新的客户机虚拟地址指针；NULL 表示全部地址
 * @param asid ASID 指针；NULL 表示不限定 ASID
 *
 * @details 通过临时把 hgatp 切换为当前客户机的 VMID，使 HFENCE.VVMA
 *          作用于正确的地址空间；宿主未启用 G 阶段 VMID 时该指令为空操作。
 */
void cpu_vcpu_nested_hfence_vvma(vmm_vcpu_t *vcpu, uint64_t *vaddr, uint32_t *asid)
{
    uint64_t                  hgatp;
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    riscv_stats_private(vcpu)->nested_hfence_vvma++;

    /*
     * HFENCE.VVMA 指令用于虚拟 HS 模式刷新虚拟 VS/VU 模式的
     * VS 阶段 TLB 表项。
     *
     * 宿主 G 阶段 VMID 不可用时，嵌套虚拟化状态切换会刷新全部
     * 客户机 TLB（G 阶段与 VS 阶段）表项，因此此时 HFENCE.VVMA
     * 退化为空操作。
     */

    if (!mmu_page_table_has_hw_tag(nprivate->page_table)) {
        return;
    }

    hgatp = mmu_page_table_hw_tag(nprivate->page_table);
    hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);

    if (!vaddr && !asid) {
        __hfence_vvma_all();
    } else if (!vaddr && asid) {
        __hfence_vvma_asid(*asid);
    } else if (vaddr && !asid) {
        __hfence_vvma_va(*vaddr);
    } else {
        __hfence_vvma_asid_va(*vaddr, *asid);
    }

    csr_write(CSR_HGATP, hgatp);
}

/**
 * @brief 处理虚拟 HS 模式的 HFENCE.GVMA 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param gaddr 要刷新的客户机物理地址指针；NULL 表示全部地址
 * @param vmid VMID 指针；NULL 表示不限定 VMID
 *
 * @details 仅刷新嵌套软件 TLB 中对应 G 阶段映射的表项。
 */
void cpu_vcpu_nested_hfence_gvma(vmm_vcpu_t *vcpu, physical_addr_t *gaddr, uint32_t *vmid)
{
    struct riscv_priv_nested *nprivate     = riscv_nested_private(vcpu);
    uint64_t                  current_vmid = (nprivate->hgatp & HGATP_VMID) >> HGATP_VMID_SHIFT;

    riscv_stats_private(vcpu)->nested_hfence_gvma++;

    /*
     * HFENCE.GVMA 指令用于虚拟 HS 模式刷新虚拟 VS/VU 模式的
     * G 阶段 TLB 表项。
     *
     * 无论宿主 G 阶段 VMID 是否可用，客户机 hgatp.VMID 变化时
     * 我们都会刷新全部软件 TLB（仅 G 阶段）表项；因此当当前
     * 客户机 hgatp.VMID 与 HFENCE.GVMA 指令指定的 VMID 不同时，
     * 该指令对虚拟 HS 模式即为空操作。
     */

    if ((vmid != NULL) && (current_vmid != *vmid)) {
        return;
    }

    if (gaddr != NULL) {
        cpu_vcpu_nested_software_tlb_flush(vcpu, *gaddr, 1);
    } else {
        cpu_vcpu_nested_software_tlb_flush(vcpu, 0, 0);
    }
}

/**
 * @brief 模拟虚拟 HS 模式的 HLV/HLVX 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 要读取的客户机虚拟地址
 * @param hlvx 是否为 HLVX（按取指权限检查）访问
 * @param data 输出缓冲区
 * @param len 读取长度（字节）
 * @param out_scause 输出缺页时的 scause
 * @param out_stval 输出缺页时的 stval
 * @param out_htval 输出缺页时的 htval
 * @return 成功返回 VMM_OK，翻译失败返回错误码，宿主内存读取失败返回 VMM_ERR_IO
 */
int cpu_vcpu_nested_hlv(
    vmm_vcpu_t *vcpu, uint64_t vaddr, bool hlvx, void *data, uint64_t len, uint64_t *out_scause, uint64_t *out_stval, uint64_t *out_htval)
{
    int                         rc;
    physical_addr_t             hpa;
    struct nested_xlate_context xc;
    struct riscv_priv_nested   *nprivate = riscv_nested_private(vcpu);

    riscv_stats_private(vcpu)->nested_hlv++;

    /* 不处理非对齐的 HLV 访问 */
    if (vaddr & (len - 1)) {
        *out_scause = CAUSE_MISALIGNED_LOAD;
        *out_stval  = vaddr;
        *out_htval  = 0;
        return VMM_OK;
    }

    nested_xlate_context_init(&xc, vcpu, NESTED_XLATE_LOAD, (nprivate->hstatus & HSTATUS_SPVP) ? TRUE : FALSE, csr_read(CSR_VSSTATUS), hlvx);
    rc = nested_xlate_vsstage(&xc, vaddr, NESTED_XLATE_LOAD);

    if (rc != 0) {
        if (rc == VMM_ERR_FAULT) {
            *out_scause = xc.scause;
            *out_stval  = xc.stval;
            *out_htval  = xc.htval;
            return 0;
        }

        return rc;
    }

    hpa = xc.host_pa | (vaddr & (xc.host_sz - 1));

    if (vmm_host_memory_read(hpa, data, len, TRUE) != len) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 模拟虚拟 HS 模式的 HSV 指令
 *
 * @param vcpu 目标虚拟 CPU
 * @param vaddr 要写入的客户机虚拟地址
 * @param data 待写入数据缓冲区
 * @param len 写入长度（字节）
 * @param out_scause 输出缺页时的 scause
 * @param out_stval 输出缺页时的 stval
 * @param out_htval 输出缺页时的 htval
 * @return 成功返回 VMM_OK，翻译失败返回错误码，宿主内存写入失败返回 VMM_ERR_IO
 */
int cpu_vcpu_nested_hsv(
    vmm_vcpu_t *vcpu, uint64_t vaddr, const void *data, uint64_t len, uint64_t *out_scause, uint64_t *out_stval, uint64_t *out_htval)
{
    int                         rc;
    physical_addr_t             hpa;
    struct nested_xlate_context xc;
    struct riscv_priv_nested   *nprivate = riscv_nested_private(vcpu);

    riscv_stats_private(vcpu)->nested_hsv++;

    /* 不处理非对齐的 HSV 访问 */
    if (vaddr & (len - 1)) {
        *out_scause = CAUSE_MISALIGNED_STORE;
        *out_stval  = vaddr;
        *out_htval  = 0;
        return VMM_OK;
    }

    nested_xlate_context_init(&xc, vcpu, NESTED_XLATE_STORE, (nprivate->hstatus & HSTATUS_SPVP) ? TRUE : FALSE, csr_read(CSR_VSSTATUS), FALSE);
    rc = nested_xlate_vsstage(&xc, vaddr, NESTED_XLATE_STORE);

    if (rc != 0) {
        if (rc == VMM_ERR_FAULT) {
            *out_scause = xc.scause;
            *out_stval  = xc.stval;
            *out_htval  = xc.htval;
            return 0;
        }

        return rc;
    }

    hpa = xc.host_pa | (vaddr & (xc.host_sz - 1));

    if (vmm_host_memory_write(hpa, (void *)data, len, TRUE) != len) {
        return VMM_ERR_IO;
    }

    return VMM_OK;
}

/**
 * @brief 切换虚拟 CPU 的嵌套虚拟化状态
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 * @param event 触发状态切换的事件类型
 * @param virt 新的嵌套虚拟化状态，TRUE 表示进入 virt 状态
 * @param spvp 进入 virt 状态时 hstatus.SPVP 的取值
 * @param gva 陷入时为 hstatus.GVA 位指定的取值
 *
 * @details 交换宿主与虚拟 HS 模式使用的 CSR，更新 stateen、环境配置、
 *          中断委派、时间偏移与 G 阶段页表，并处理 virt 状态变化带来的
 *          SRET/虚拟内存陷入设置与共享内存同步。
 */
void cpu_vcpu_nested_set_virt(vmm_vcpu_t *vcpu, struct arch_regs *regs, enum nested_set_virt_event event, bool virt, bool spvp, bool gva)
{
    uint64_t                  tmp;
    uint64_t                  status      = SSTATUS_FS | SSTATUS_VS;
    bool                      virt_on2off = FALSE;
    struct riscv_priv_nested *nprivate    = riscv_nested_private(vcpu);

    /* 若虚拟 CPU 不支持 H 扩展则无需处理 */
    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, h)) {
        return;
    }

    /* virt 状态未变化时跳过硬件 CSR 更新 */
    if (virt == nprivate->virt) {
        goto skip_csr_update;
    }

    /* 交换 hcounteren 与 hedeleg CSR */
    nprivate->hcounteren = csr_swap(CSR_HCOUNTEREN, nprivate->hcounteren);
    nprivate->hedeleg    = csr_swap(CSR_HEDELEG, nprivate->hedeleg);

    /* 更新 stateen 配置 */
    cpu_vcpu_stateen_update(vcpu, virt);

    /* 更新环境配置 */
    cpu_vcpu_envcfg_update(vcpu, virt);

    /* 更新中断委派 */
    cpu_vcpu_irq_deleg_update(vcpu, virt);

    /* 更新时间偏移 */
    cpu_vcpu_timer_delta_update(vcpu, virt);

    /* 更新 G 阶段页表 */
    cpu_vcpu_gstage_update(vcpu, virt);

    /* 交换除 vsie 与 vsstatus 之外的 vs<xyz> 硬件 CSR */
    nprivate->vstvec    = csr_swap(CSR_VSTVEC, nprivate->vstvec);
    nprivate->vsscratch = csr_swap(CSR_VSSCRATCH, nprivate->vsscratch);
    nprivate->vsepc     = csr_swap(CSR_VSEPC, nprivate->vsepc);
    nprivate->vscause   = csr_swap(CSR_VSCAUSE, nprivate->vscause);
    nprivate->vstval    = csr_swap(CSR_VSTVAL, nprivate->vstval);
    nprivate->vsatp     = csr_swap(CSR_VSATP, nprivate->vsatp);

    /* 更新 vsstatus CSR */
    if (virt) {
        /* 嵌套虚拟化状态由 OFF 切换为 ON */
        riscv_stats_private(vcpu)->nested_enter++;

        /*
         * 按以下方式更新 vsstatus：
         * 1) 把硬件 vsstatus（即虚拟 HS 模式的 sstatus）与嵌套虚拟化
         *    上下文中保存的 vsstatus（即虚拟 VS 模式的 sstatus）交换
         * 2) 把宿主 sstatus.FS（即 HS 模式的 sstatus.FS）与嵌套虚拟化
         *    上下文中保存的 vsstatus.FS（即虚拟 HS 模式的 sstatus.FS）交换
         */
        nprivate->vsstatus = csr_swap(CSR_VSSTATUS, nprivate->vsstatus);
        tmp                = regs->sstatus & status;
        regs->sstatus &= ~status;
        regs->sstatus |= (nprivate->vsstatus & status);
        nprivate->vsstatus &= ~status;
        nprivate->vsstatus |= tmp;
    } else {
        /* 嵌套虚拟化状态由 ON 切换为 OFF */
        riscv_stats_private(vcpu)->nested_exit++;

        /*
         * 按以下方式更新 vsstatus：
         * 1) 把宿主 sstatus.FS（即虚拟 HS 模式的 sstatus.FS）与嵌套
         *    虚拟化上下文中保存的 vsstatus.FS（即 HS 模式的 sstatus.FS）交换
         * 2) 把硬件 vsstatus（即虚拟 VS 模式的 sstatus）与嵌套虚拟化
         *    上下文中保存的 vsstatus（即虚拟 HS 模式的 sstatus）交换
         */
        tmp = regs->sstatus & status;
        regs->sstatus &= ~status;
        regs->sstatus |= (nprivate->vsstatus & status);
        nprivate->vsstatus &= ~status;
        nprivate->vsstatus |= tmp;
        nprivate->vsstatus = csr_swap(CSR_VSSTATUS, nprivate->vsstatus);

        /* 标记当前正由 virt ON 切换到 OFF */
        virt_on2off        = TRUE;
    }

skip_csr_update:

    if (event != NESTED_SET_VIRT_EVENT_SRET) {
        /* 更新客户机 hstatus.SPV 位 */
        nprivate->hstatus &= ~HSTATUS_SPV;
        nprivate->hstatus |= (nprivate->virt) ? HSTATUS_SPV : 0;

        /* 更新客户机 hstatus.SPVP 位 */
        if (nprivate->virt) {
            nprivate->hstatus &= ~HSTATUS_SPVP;

            if (spvp) {
                nprivate->hstatus |= HSTATUS_SPVP;
            }
        }

        /* 更新客户机 hstatus.GVA 位 */
        if (event == NESTED_SET_VIRT_EVENT_TRAP) {
            nprivate->hstatus &= ~HSTATUS_GVA;
            nprivate->hstatus |= (gva) ? HSTATUS_GVA : 0;
        }
    }

    /* 更新宿主 SRET 陷入设置 */
    regs->hstatus &= ~HSTATUS_VTSR;

    if (virt) {
        if ((nprivate->hstatus & HSTATUS_VTSR) != 0U) {
            regs->hstatus |= HSTATUS_VTSR;
        }
    } else {
        if ((nprivate->hstatus & HSTATUS_SPV) != 0U) {
            regs->hstatus |= HSTATUS_VTSR;
        }
    }

    /* 更新宿主虚拟内存（VTVM）陷入设置 */
    regs->hstatus &= ~HSTATUS_VTVM;

    if (virt && (nprivate->hstatus & HSTATUS_VTVM)) {
        regs->hstatus |= HSTATUS_VTVM;
    }

    /* 更新 virt 标志 */
    nprivate->virt = virt;

    /* virt 由 ON 切换到 OFF 后的额外处理 */
    if (virt_on2off) {
        /*
         * 虚拟化状态已由 ON 切换为 OFF，因此执行嵌套 CSR
         * 自动交换功能。
         */
        cpu_vcpu_nested_autoswap(vcpu, regs);

        /* 同步共享内存中的 CSR */
        cpu_vcpu_nested_sync_csr(vcpu, regs, -1UL);
    }
}

/**
 * @brief 在返回虚拟 VS/VU 模式前注入虚拟中断
 *
 * @param vcpu 目标虚拟 CPU
 * @param regs 虚拟 CPU 寄存器上下文
 *
 * @details 根据 hvip、vsie 与 hideleg 计算待注入的虚拟 S 模式中断；
 *          若即将进入虚拟 VS 模式且虚拟中断使能，则把陷入重定向到
 *          虚拟 VS 模式的中断处理入口。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void cpu_vcpu_nested_take_vsirq(vmm_vcpu_t *vcpu, struct arch_regs *regs)
{
    int                       vsirq;
    bool                      next_spp;
    uint64_t                  irqs;
    struct cpu_vcpu_trap      trap;
    struct riscv_priv_nested *nprivate;

    /* 孤立虚拟 CPU 无需处理 */
    if (!vcpu->is_normal) {
        return;
    }

    /* virt 状态为 OFF 时无需处理 */
    nprivate = riscv_nested_private(vcpu);

    if (!nprivate->virt) {
        return;
    }

    /* 确定虚拟 VS 模式的中断号 */
    vsirq = 0;
    irqs  = nprivate->hvip | (cpu_vcpu_timer_vs_irq(vcpu) ? HVIP_VSTIP : 0);
    irqs &= nprivate->vsie << 1;
    irqs &= nprivate->hideleg;

    if ((irqs & MIP_VSEIP) != 0U) {
        vsirq = IRQ_S_EXT;
    } else if ((irqs & MIP_VSTIP) != 0U) {
        vsirq = IRQ_S_TIMER;
    } else if ((irqs & MIP_VSSIP) != 0U) {
        vsirq = IRQ_S_SOFT;
    } else {
        /* 没有待注入的虚拟中断 */
    }

    if (vsirq <= 0) {
        return;
    }

    /*
     * 判断返回目标是虚拟 VS 模式还是虚拟 VU 模式
     */
    next_spp = (regs->sstatus & SSTATUS_SPP) ? TRUE : FALSE;

    /*
     * 若即将进入虚拟 VS 模式且中断被禁止，则不作注入。
     */
    if (next_spp && !(csr_read(CSR_VSSTATUS) & SSTATUS_SIE)) {
        return;
    }

    riscv_stats_private(vcpu)->nested_vsirq++;

    /* 注入虚拟 VS 模式中断 */
    trap.scause = SCAUSE_INTERRUPT_MASK | vsirq;
    trap.sepc   = regs->sepc;
    trap.stval  = 0;
    trap.htval  = 0;
    trap.htinst = 0;
    cpu_vcpu_redirect_smode_trap(regs, &trap, next_spp);

    return;
}
