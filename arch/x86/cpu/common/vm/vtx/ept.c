/**
 * Copyright (c) 2018 Himanshu Chauhan.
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
 * @file ept.c
 * @author Himanshu Chauhan (hchauhan@xvisor-x86.org)
 * @brief VMX Extended Page Table handling functions
 */
#include <arch_guest_helper.h>
#include <cpu_features.h>
#include <cpu_inst_decode.h>
#include <cpu_mmu.h>
#include <cpu_page_table_helper.h>
#include <cpu_vm.h>
#include <vm/ept.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_main.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <x86_debug_log.h>

DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(ept, X86_DEBUG_LOG_LVL_INFO);

#define TRACE_EPT 1

#if TRACE_EPT
#define MAX_EPT_TRACE_ENTRIES 2048

typedef struct ept_trace_entry {
    uint64_t g_phys;
    uint64_t h_phys;
    uint64_t pml4_index : 10;
    uint64_t pdpt_index : 10;
    uint64_t pde_index  : 10;
    uint64_t pt_index   : 10;
    uint64_t pg_sz      : 24;
    uint32_t pg_prot;
} ept_trace_entry_t;

typedef struct ept_trace {
    uint64_t          trace_index;
    uint64_t          wraps;
    ept_trace_entry_t ept_trace_buf[MAX_EPT_TRACE_ENTRIES];
} ept_trace_t;

static ept_trace_t ept_trace;

/**
 * @brief 初始化 EPT 映射追踪环形缓冲区
 *
 * @details 全零清空 ept_trace（含环形缓冲、写索引与回绕计数），仅在 TRACE_EPT
 *          打开时编译。
 */
static void init_ept_trace(void)
{
    memset(&ept_trace, 0, sizeof(ept_trace));
}

/**
 * @brief 记录一次 EPT 映射建立过程的跟踪点
 *
 * @param[in] gphys   客户机物理地址
 * @param[in] hphys   宿主机物理地址
 * @param[in] pml4    PML4 层索引
 * @param[in] pdpt    PDPT 层索引
 * @param[in] pde     PD 层索引
 * @param[in] pt      PT 层索引
 * @param[in] size    本次映射的页大小
 * @param[in] pg_prot EPT 条目保护属性位
 *
 * @note 写入 ept_trace 环形缓冲区，索引到达 MAX_EPT_TRACE_ENTRIES 后
 *       回绕并累加 wraps 计数
 */
static void add_ept_trace_point(
    uint64_t gphys, uint64_t hphys, uint32_t pml4, uint32_t pdpt, uint32_t pde, uint32_t pt, uint32_t size, uint32_t pg_prot)
{
    ept_trace_entry_t *te = &ept_trace.ept_trace_buf[ept_trace.trace_index];

    te->g_phys            = gphys;
    te->h_phys            = hphys;
    te->pml4_index        = pml4;
    te->pdpt_index        = pdpt;
    te->pde_index         = pde;
    te->pt_index          = pt;
    te->pg_sz             = size;
    te->pg_prot           = pg_prot;

    ept_trace.trace_index++;
    ept_trace.trace_index %= MAX_EPT_TRACE_ENTRIES;

    if (ept_trace.trace_index == 0) {
        ept_trace.wraps++;
    }
}
#else

/**
 * @brief 初始化 EPT 映射追踪缓冲区（关闭 TRACE_EPT 时的空实现）
 */
static void init_ept_trace(void) {}

/**
 * @brief 记录 EPT 映射跟踪点（关闭 TRACE_EPT 时的空实现）
 *
 * @param[in] gphys 客户机物理地址（未使用）
 * @param[in] hphys 宿主机物理地址（未使用）
 * @param[in] pml4 PML4 层索引（未使用）
 * @param[in] pdpt PDPT 层索引（未使用）
 * @param[in] pde PD 层索引（未使用）
 * @param[in] pg_prot EPT 条目保护属性（未使用）
 */
static void add_ept_trace_point(uint64_t gphys, uint64_t hphys, uint32_t pml4, uint32_t pdpt, uint32_t pde, uint32_t pg_prot) {}
#endif /* EPT Trace */

/**
 * @brief 计算客户机物理地址在 EPT 页表中的 PML4 层索引
 *
 * @param[in] gphys 客户机物理地址
 *
 * @return 返回 gphys 的 bit39-47，即 PML4 表索引（0-511）
 */
static inline uint32_t ept_pml4_index(physical_addr_t gphys)
{
    gphys &= PHYS_ADDR_BIT_MASK;
    return ((gphys >> 39) & 0x1fful);
}

/**
 * @brief 计算客户机物理地址在 EPT 页表中的 PDPT 层索引
 *
 * @param[in] gphys 客户机物理地址
 *
 * @return 返回 gphys 的 bit30-38，即 PDPT 表索引（0-511）
 */
static inline uint32_t ept_pdpt_index(physical_addr_t gphys)
{
    gphys &= PHYS_ADDR_BIT_MASK;
    return ((gphys >> 30) & 0x1fful);
}

/**
 * @brief 计算客户机物理地址在 EPT 页表中的 PD 层索引
 *
 * @param[in] gphys 客户机物理地址
 *
 * @return 返回 gphys 的 bit21-29，即 PD 表索引（0-511）
 */
static inline uint32_t ept_pd_index(physical_addr_t gphys)
{
    gphys &= PHYS_ADDR_BIT_MASK;
    return ((gphys >> 21) & 0x1fful);
}

/**
 * @brief 计算客户机物理地址在 EPT 页表中的 PT 层索引
 *
 * @param[in] gphys 客户机物理地址
 *
 * @return 返回 gphys 的 bit12-20，即 PT 表索引（0-511）
 */
static inline uint32_t ept_pt_index(physical_addr_t gphys)
{
    gphys &= PHYS_ADDR_BIT_MASK;
    return ((gphys >> 12) & 0x1fful);
}

/**
 * @brief 执行 INVEPT 指令使扩展页表（EPT）缓存失效
 *
 * @param[in] type 失效类型，INVEPT_SINGLE_CONTEXT 或 INVEPT_ALL_CONTEXT
 * @param[in] desc INVEPT 描述符，携带 EPTP 等上下文信息
 *
 * @note CPU 不支持 INVEPT，或所请求的失效类型不被硬件支持时，
 *       仅打印调试日志，不做软件回退
 */
static inline void invalidate_ept(int type, struct invept_desc *desc)
{
    /* Specifically not using exception table here.
     * if feature is not present, it will unnecessary
     * cause context switch. More expensive */
    if (likely(cpu_has_vmx_invept)) {
        /* most modern CPUs will have this */
        if (unlikely(type == INVEPT_ALL_CONTEXT && !cpu_has_vmx_ept_invept_all_context)) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "EPT all context flush not supported\n");
            return;
        }

        if (unlikely(type == INVEPT_SINGLE_CONTEXT && !cpu_has_vmx_ept_invept_single_context)) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "EPT single context flush not supported\n");
            return;
        }

        asm volatile("invept (%0), %1\n\t" ::"D"(type), "S"(desc) : "memory", "cc");
    } else {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "INVEPT instruction is not supported by CPU\n");
    }
}

enum ept_level {
    EPT_LEVEL_PTE,
    EPT_LEVEL_PDE,
    EPT_LEVEL_PDPTE,
    EPT_LEVEL_PML4E,
};

/**
 * @brief 解码指定层级的 EPT 条目，取出下级表物理基址与属性位
 *
 * @param[in]  level   EPT 条目所处层级（PML4E/PDPTE/PDE/PTE）
 * @param[in]  entry   指向待解码 EPT 条目的指针
 * @param[out] paddr   输出下级页表或页面的物理地址（基址字段已左移 12 位）
 * @param[out] pg_prot 输出条目中 EPT_PROT_MASK 之外的属性位
 */
static void decode_ept_entry(enum ept_level level, void *entry, physical_addr_t *paddr, uint32_t *pg_prot)
{
    ept_pml4e_t *pml4e;
    ept_pdpte_t *pdpte;
    ept_pde_t   *pde;
    ept_pte_t   *pte;

    switch (level) {
        case EPT_LEVEL_PML4E:
            pml4e    = (ept_pml4e_t *)entry;
            *paddr   = (pml4e->bits.pdpt_base << 12);
            *pg_prot = (pml4e->val & ~EPT_PROT_MASK);
            break;

        case EPT_LEVEL_PDPTE:
            pdpte    = (ept_pdpte_t *)entry;
            *paddr   = (pdpte->te.pd_base << 12);
            *pg_prot = (pdpte->val & ~EPT_PROT_MASK);
            break;

        case EPT_LEVEL_PDE:
            pde      = (ept_pde_t *)entry;
            *paddr   = (pde->te.pt_base << 12);
            *pg_prot = (pde->val & ~EPT_PROT_MASK);
            break;

        case EPT_LEVEL_PTE:
            pte      = (ept_pte_t *)entry;
            *paddr   = (pte->pe.phys << 12);
            *pg_prot = (pte->val & ~EPT_PROT_MASK);
            break;
        default:
            break;
    }
}

/**
 * @brief 在客户机扩展页表（EPT）中建立或更新 gphys 到 hphys 的映射
 *
 * @param[in] context vCPU 硬件上下文，提供 EPT 根表（n_cr3）与页表内存池
 * @param[in] gphys   客户机物理地址（映射起始）
 * @param[in] hphys   宿主机物理地址（映射目标）
 * @param[in] pg_size 映射页大小（4KB/2MB/1GB）
 * @param[in] pg_prot EPT 条目保护属性位
 *
 * @return 成功或映射无需变化返回 VMM_OK（0）；页表内存耗尽返回
 *         VMM_ERR_NOMEM；下级表物理地址无法映射返回 VMM_ERR_NOENT；
 *         同一路径已存在不同目标或不同大小的驻留映射返回 VMM_ERR_BUSY
 *
 * @note 逐级译码 PML4E/PDPTE/PDE/PTE，缺失的表页按需分配；1G 映射
 *       写入 PDPTE 并置大页标志；映射新建或保护位变化后以单上下文
 *       方式执行 INVEPT 使 EPT 失效
 */
int ept_create_pte_map(struct vcpu_hw_context *context, physical_addr_t gphys, physical_addr_t hphys, size_t pg_size, uint32_t pg_prot)
{
    uint32_t           pml4_index = ept_pml4_index(gphys);
    uint32_t           pdpt_index = ept_pdpt_index(gphys);
    uint32_t           pd_index   = ept_pd_index(gphys);
    uint32_t           pt_index   = ept_pt_index(gphys);
    ept_pml4e_t       *pml4e;
    ept_pdpte_t       *pdpte;
    ept_pde_t         *pde;
    ept_pte_t         *pte;
    uint64_t          *pml4 = (uint64_t *)context->n_cr3;
    physical_addr_t    phys;
    virtual_addr_t     virt;
    uint32_t           e_pg_prot;
    physical_addr_t    e_phys;
    int                rc = 0;
    struct invept_desc id;

    X86_DEBUG_LOG(
        ept, LVL_DEBUG, "pml4: 0x%" PRIx32 " pdpt: 0x%" PRIx32 " pd: 0x%" PRIx32 " pt: 0x%" PRIx32 "\n", pml4_index, pdpt_index, pd_index, pt_index);

    add_ept_trace_point(gphys, hphys, pml4_index, pdpt_index, pd_index, pt_index, pg_size, pg_prot);

    pml4e = (ept_pml4e_t *)(&pml4[pml4_index]);
    decode_ept_entry(EPT_LEVEL_PML4E, (void *)pml4e, &e_phys, &e_pg_prot);

    if (!e_pg_prot) {
        pml4e->val = 0;
        pml4e->val &= EPT_PROT_MASK;
        pml4e->val |= pg_prot;
        virt = get_free_page_for_pagemap(context, &phys);

        if (!virt) {
            X86_DEBUG_LOG(ept, LVL_ERR, "System is out of guest page table memory\n");
            rc = VMM_ERR_NOMEM;
            goto _done;
        }

        X86_DEBUG_LOG(ept, LVL_DEBUG, "New PDPT Page at 0x%" PRIx64 " (Phys: 0x%" PRIx64 ") for PML4 Index %d.\n", virt, phys, pml4_index);
        memset((void *)virt, 0, PAGE_SIZE);
        pml4e->bits.pdpt_base = EPT_PHYS_4KB_PFN(phys);
    } else {
        if (vmm_host_physicalAddr_to_virtualAddr(e_phys, &virt) != VMM_OK) {
            X86_DEBUG_LOG(ept, LVL_ERR, "Couldn't map PDPTE physical 0x%" PRIx64 " to virtual\n", e_phys);
            rc = VMM_ERR_NOENT;
            goto _done;
        }

        X86_DEBUG_LOG(ept, LVL_DEBUG, "Found PDPT Page at 0x%" PRIx64 " (phys: 0x%" PRIx64 ") for PML4 Index: %d\n", virt, e_phys, pml4_index);
    }

    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PML4E: 0x%" PRIx64 "\n", __func__, pml4e->val);

    phys = e_phys = e_pg_prot = 0;
    pdpte                     = (ept_pdpte_t *)(&((uint64_t *)virt)[pdpt_index]);
    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PDPTE: 0x%" PRIx64 " (PDPT Index: %d)\n", __func__, pdpte->val, pdpt_index);
    decode_ept_entry(EPT_LEVEL_PDPTE, (void *)pdpte, &e_phys, &e_pg_prot);

    /*
     * if page protection bits are set and this is marked as a resident
     * page, its an error. Caller is trying to set a map without freeing
     * up the other one.
     */
    if (pdpte->pe.is_page) {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "PDPTE is page\n");

        /* this is marked as 1GB page and new mapping wants otherwise
         * then its a problem. Caller didn't free this mapping prior
         * to calling this function */
        if (pg_size != EPT_PAGE_SIZE_1G) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "New page size is not 1G (0x%" PRIx64 "). Delete existing entry first.\n", pg_size);
            rc = VMM_ERR_BUSY;
            goto _done;
        }

        /* caller is trying to create same mapping? */
        if (e_phys == hphys) {
            if (pg_prot != e_pg_prot) {
                pdpte->val |= pg_prot;
                /* need to invalidate ept as prot bits changed */
                goto _invalidate_ept;
            } else {
                /* no change, same as existing mapping */
                rc = VMM_OK;
                goto _done;
            }
        } else {
            /* existing physical is not same as new one. flag as error.
             * caller should have unmapped this mapping first */
            rc = VMM_ERR_BUSY;
            goto _done;
        }
    }

    if (pg_size == EPT_PAGE_SIZE_1G) {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "Creating map of 1G page at pdpt index: %d\n", pdpt_index);
        pdpte->val = 0;
        pdpte->val &= EPT_PROT_MASK;
        pdpte->val |= pg_prot;
        pdpte->pe.phys    = EPT_PHYS_1GB_PFN(hphys);
        pdpte->pe.mt      = 6; /* write-back memory type */
        pdpte->pe.ign_pat = 1; /* ignore PAT type */
        pdpte->pe.is_page = 1;
        X86_DEBUG_LOG(ept, LVL_DEBUG, "New PDPT Entry: 0x%" PRIx64 "\n", pdpte->val);
        rc = VMM_OK;
        /* new entry. Invalidate EPT */
        goto _invalidate_ept;
    } else {              /* not a 1G page */
        X86_DEBUG_LOG(ept, LVL_DEBUG, "PDPTE doesn't point to 1G page. Looking for PDE\n");

        if (!e_pg_prot) { /* if the page is not currently set */
            X86_DEBUG_LOG(ept, LVL_DEBUG, "PDE page protection not set. Creating new one\n");
            virt = get_free_page_for_pagemap(context, &phys);

            /* allocate a new PDPTE page */
            if (!virt) {
                X86_DEBUG_LOG(ept, LVL_ERR, "System is out of guest page table memory\n");
                rc = VMM_ERR_NOMEM;
                goto _done;
            }

            memset((void *)virt, 0, PAGE_SIZE);
            pdpte->val        = 0;
            pdpte->te.pd_base = EPT_PHYS_4KB_PFN(phys);
            pdpte->val &= EPT_PROT_MASK;
            pdpte->val |= pg_prot;
            X86_DEBUG_LOG(ept, LVL_DEBUG, "New PD Page at 0x%" PRIx64 " (Phys: 0x%" PRIx64 ")\n", virt, phys);
        } else { /* page is already allocated, a mapping in locality exists */
            if (vmm_host_physicalAddr_to_virtualAddr(e_phys, &virt) != VMM_OK) {
                X86_DEBUG_LOG(ept, LVL_ERR, "Couldn't map PDE physical 0x%" PRIx64 " to virtual\n", e_phys);
                rc = VMM_ERR_NOENT;
                goto _done;
            }

            X86_DEBUG_LOG(ept, LVL_DEBUG, "Found PDE at virtual address 0x%" PRIx64 "\n", virt);
        }
    }

    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PDPTE: 0x%" PRIx64 "\n", __func__, pdpte->val);

    phys = e_phys = e_pg_prot = 0;
    pde                       = (ept_pde_t *)(&((uint64_t *)virt)[pd_index]);
    X86_DEBUG_LOG(ept, LVL_DEBUG, "PDPTE Entry at index %d = 0x%" PRIx64 "\n", pd_index, pde->val);
    decode_ept_entry(EPT_LEVEL_PDE, (void *)pde, &e_phys, &e_pg_prot);

    if (pde->pe.is_page) {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "PDE is a 2MB Page!\n");

        /* this is marked as 1GB page and new mapping wants otherwise
         * then its a problem. Caller didn't free this mapping prior
         * to calling this function */
        if (pg_size != EPT_PAGE_SIZE_2M) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "New page is not 2M. Delete previous entry first.\n");
            rc = VMM_ERR_BUSY;
            goto _done;
        }

        /* caller is trying to create same mapping? */
        if (e_phys == hphys) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "Found same physical addres at pd index: %d\n", pd_index);

            if (pg_prot != e_pg_prot) {
                X86_DEBUG_LOG(ept, LVL_DEBUG, "PG prot are not same. Old: 0x%" PRIx32 " New: 0x%" PRIx32 "\n", e_pg_prot, pg_prot);
                pde->val |= pg_prot;
                rc = VMM_OK;
                /* pgprot changed, invalidate ept */
                goto _invalidate_ept;
            } else {
                X86_DEBUG_LOG(ept, LVL_DEBUG, "No change in page table entry.\n");
                /* no change, same as existing mapping */
                rc = VMM_OK;
                goto _done;
            }
        } else {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "pd index %d is busy. Val: 0x%" PRIx64 "\n", pd_index, pde->val);
            /* existing physical is not same as new one. flag as error.
             * caller should have unmapped this mapping first */
            rc = VMM_ERR_BUSY;
            goto _done;
        }
    }

    /* not a 2MB page, is caller trying to create a 2MB page? */
    if (pg_size == EPT_PAGE_SIZE_2M) {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "Ask is to create 2MB page\n");
        pdpte->val = 0;
        pdpte->val &= EPT_PROT_MASK;
        pdpte->val |= pg_prot;
        pdpte->pe.phys    = EPT_PHYS_2MB_PFN(hphys);
        pdpte->pe.mt      = 6; /* write-back memory type */
        pdpte->pe.ign_pat = 1; /* ignore PAT type */
        pdpte->pe.is_page = 1;
        X86_DEBUG_LOG(ept, LVL_DEBUG, "New 2MB page. PDE Value: 0x%" PRIx64 " at index: %d.\n", pdpte->val, pd_index);
        rc = VMM_OK;
        goto _invalidate_ept;
    } else {
        /* Ok. So this is PDE. Lets find PTE now. */
        if (!e_pg_prot) { /* page for PTE is not currently set */
            X86_DEBUG_LOG(ept, LVL_DEBUG, "Page protection bits not set in PTE page. Creating new one.\n");
            virt = get_free_page_for_pagemap(context, &phys);

            /* allocate a new PTE page */
            if (!virt) {
                X86_DEBUG_LOG(ept, LVL_ERR, "System is out of guest page table memory\n");
                rc = VMM_ERR_NOMEM;
                goto _done;
            }

            memset((void *)virt, 0, PAGE_SIZE);
            pde->val        = 0;
            pde->te.pt_base = EPT_PHYS_4KB_PFN(phys);
            pde->val &= EPT_PROT_MASK;
            pde->val |= pg_prot;
            X86_DEBUG_LOG(ept, LVL_DEBUG, "New PT page at 0x%" PRIx64 " (Phys: 0x%" PRIx64 ")\n", virt, phys);
        } else { /* page is already allocated, a mapping in locality exists */
            if (vmm_host_physicalAddr_to_virtualAddr(e_phys, &virt) != VMM_OK) {
                X86_DEBUG_LOG(ept, LVL_ERR, "Couldn't map PDE physical 0x%" PRIx64 " to virtual\n", e_phys);
                rc = VMM_ERR_NOENT;
                goto _done;
            }

            X86_DEBUG_LOG(ept, LVL_DEBUG, "Found PT at virt 0x%" PRIx64 "\n", virt);
        }
    }

    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PDE: 0x%" PRIx64 "\n", __func__, pde->val);

    e_phys = e_pg_prot = 0;
    pte                = (ept_pte_t *)(&((uint64_t *)virt)[pt_index]);
    X86_DEBUG_LOG(ept, LVL_DEBUG, "PT Entry 0x%" PRIx64 " at index: %d\n", pte->val, pt_index);
    decode_ept_entry(EPT_LEVEL_PTE, (void *)pte, &e_phys, &e_pg_prot);

    if (e_pg_prot) { /* mapping exists */
        X86_DEBUG_LOG(ept, LVL_DEBUG, "Page mapping exists: current pgprot: 0x%" PRIx32 "\n", e_pg_prot);

        if (e_phys == hphys) {
            X86_DEBUG_LOG(ept, LVL_DEBUG, "Existing physical and asked are same. (e_phys: 0x%" PRIx64 " h_phys: 0x%" PRIx64 ")\n", e_phys, hphys);

            if (e_pg_prot == pg_prot) { /* same mapping */
                X86_DEBUG_LOG(ept, LVL_DEBUG, "Same PG prot: old: 0x%" PRIx32 " new: 0x%" PRIx32 "\n", e_pg_prot, pg_prot);
                rc = VMM_OK;
                goto _done;             /* no change */
            }

            pte->val = 0;
            rc       = VMM_OK;
            pte->val |= pg_prot;
            goto _invalidate_ept;
        } else {
            X86_DEBUG_LOG(
                ept, LVL_DEBUG, "Existing PTE entry found at index: %d but with phys: 0x%" PRIx64 " (new: 0x%" PRIx64 ")\n", pt_index, e_phys, hphys);
            rc = VMM_ERR_BUSY;
            goto _done;
        }
    } else {
        X86_DEBUG_LOG(ept, LVL_DEBUG, "No page protection bits set in PTE. Creating new one\n");
        pte->val = 0;
        pte->val &= EPT_PROT_MASK;
        pte->val |= pg_prot;
        pte->pe.mt   = 6;
        pte->pe.phys = EPT_PHYS_4KB_PFN(hphys);
        rc           = VMM_OK;
        X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PTE: 0x%" PRIx64 " at index %d\n", __func__, pte->val, pt_index);
        goto _invalidate_ept;
    }

_invalidate_ept:
    X86_DEBUG_LOG(ept, LVL_DEBUG, "Invalidating EPT\n");

    id.eptp = context->eptp;
    invalidate_ept(INVEPT_SINGLE_CONTEXT, &id);
_done:
    return rc;
}

/**
 * @brief 为 vCPU 分配 EPT 根表（PML4）并初始化 EPTP
 *
 * @param[in] context vCPU 硬件上下文，成功后写入 eptp 与 n_cr3
 *
 * @return 成功返回 VMM_OK；根表页分配失败返回 VMM_ERR_NOMEM
 *
 * @note EPTP 内存类型按 vmx_ept_vpid_cap 在 UC/WB 间选择（默认 WB），
 *       页表层级固定为 4 级；随后将复位向量 0xF000 建为无读写执行
 *       权限的映射，使客户机首次执行即缺页，以便按需映射 BIOS
 */
int setup_ept(struct vcpu_hw_context *context)
{
    physical_addr_t pml4_phys;
    eptp_t         *eptp = (eptp_t *)&context->eptp;
    virtual_addr_t  pml4 = get_free_page_for_pagemap(context, &pml4_phys);

    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: PML4 vaddr: 0x%016lx paddr: 0x%016lx\n", __func__, pml4, pml4_phys);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!pml4) {
        X86_DEBUG_LOG(ept, LVL_ERR, "%s: Failed to allocate EPT page\n", __func__);
        return VMM_ERR_NOMEM;
    }

    /* initialize tracing of EPT programming */
    init_ept_trace();

    /* most of the reserved bits want zeros */
    memset((void *)pml4, 0, PAGE_SIZE);

    eptp->val = 0;
    eptp->bits.mt =
        (vmx_ept_vpid_cap & (0x01UL << 8)     ? 0 /* UC */
         : (vmx_ept_vpid_cap & (0x1UL << 14)) ? 6 /* WB */
                                              : 6);

    eptp->bits.pgwl  = 3;                         /* 4 page levels */
    eptp->bits.en_ad = 0;
    eptp->bits.pml4  = EPT_PHYS_4KB_PFN(pml4_phys);

    X86_DEBUG_LOG(ept, LVL_DEBUG, "%s: EPTP: 0x%16lx (0x%16lx)\n", __func__, eptp->val, context->eptp);

    context->n_cr3 = pml4;

    /* Mark the reset vector as no r/w/e so that guest faults at first execution.
     * This is required because the bios hasn't been mapped into guest. Only when
     * it will fault at reset, we will map the bios on the fly. */
    ept_create_pte_map(context, 0xF000ULL, 0, PAGE_SIZE, 0);

    return VMM_OK;
}
