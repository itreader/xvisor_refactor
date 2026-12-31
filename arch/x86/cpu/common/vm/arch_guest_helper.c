/**
 * Copyright (c) 2014 Himanshu Chauhan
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
 * @file arch_guest_helper.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Guest management functions.
 */

#include <arch_guest_helper.h>
#include <cpu_features.h>
#include <cpu_mmu.h>
#include <cpu_vm.h>
#include <libs/stringlib.h>
#include <vm/svm.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_macros.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <x86_debug_log.h>

DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(arch_guest_helper, X86_DEBUG_LOG_LVL_INFO);

/**
 * @brief 初始化客户机的 x86 架构私有数据
 *
 * @param guest 待初始化的客户机
 * @return 成功返回 VMM_OK；私有数据分配失败返回 VMM_ERR_FAIL
 *
 * @details 分配一片清零的 struct x86_guest_priv（保存 PIC 链表、主 8259、
 *          CMOS RTC 状态与客户机 RAM 总量），并挂到 guest->arch_private 上，
 *          供 x86_guest_private() 后续访问。
 */
int arch_guest_init(struct vmm_guest *guest)
{
    struct x86_guest_priv *private = vmm_zalloc(sizeof(struct x86_guest_priv));

    if (private == NULL) {
        X86_DEBUG_LOG(arch_guest_helper, LVL_ERR, "ERROR: Failed to create guest private data.\n");
        return VMM_ERR_FAIL;
    }

    guest->arch_private = (void *)private;

    X86_DEBUG_LOG(arch_guest_helper, LVL_VERBOSE, "Guest init successful!\n");
    return VMM_OK;
}

/**
 * @brief 销毁客户机的 x86 架构私有数据
 *
 * @param guest 待反初始化的客户机
 * @return 恒返回 VMM_OK（即使私有数据为空）
 *
 * @details 释放 arch_guest_init() 分配的 struct x86_guest_priv。
 * @note 仅释放内存，未把 guest->arch_private 置空，重复调用或后续访问
 *       会用到悬空指针。
 */
int arch_guest_deinit(struct vmm_guest *guest)
{
    struct x86_guest_priv *private = x86_guest_private(guest);

    if (private) {
        vmm_free(private);
    }

    return VMM_OK;
}

/**
 * @brief 客户机新增内存区域或 IO 区域时的架构侧处理
 *
 * @param guest 新增区域的客户机
 * @param region 新增的内存区域或 IO 端口区域
 * @return 恒返回 VMM_OK（区域类型不属于处理范围时也返回成功）
 *
 * @details IO 区域（VMM_REGION_IO）：持有 vCPU 读锁逐个端口遍历区域的客户机
 *          物理起止范围，为客户机每个虚拟 CPU 的硬件上下文开启该 IO 端口拦截。
 *          真实的 RAM 内存区域：把区域物理大小累加到私有数据的 tot_ram_sz，
 *          供 CMOS 内存容量寄存器使用。其余类型不做任何处理。
 */
int arch_guest_add_region(struct vmm_guest *guest, struct vmm_region *region)
{
    vmm_vcpu_t *vcpu;
    uint32_t    flags;

    if (region->flags & VMM_REGION_IO) {
        physical_addr_t i;
        physical_addr_t start = VMM_REGION_GPHYS_START(region);
        physical_addr_t end   = VMM_REGION_GPHYS_END(region);

        for (i = start; i < end; i++) {
            vmm_read_lock_irq_save_lite(&guest->vcpu_lock, flags);

            list_for_each_entry(vcpu, &guest->vcpu_list, head)
            {
                enable_ioport_intercept(x86_vcpu_private(vcpu)->hw_context, i);
            }

            vmm_read_unlock_irq_restore_lite(&guest->vcpu_lock, flags);
        }
    } else if ((region->flags & VMM_REGION_MEMORY) && (region->flags & VMM_REGION_REAL) && (region->flags & VMM_REGION_IS_RAM)) {
        struct x86_guest_priv *private = x86_guest_private(guest);

        /* += ? Multiple memory regions may be */
        private->tot_ram_sz += region->phys_size;
    }

    return VMM_OK;
}

/**
 * @brief 客户机移除内存区域或 IO 区域时的架构侧处理
 *
 * @param guest 移除区域的客户机
 * @param region 被移除的内存区域或 IO 端口区域
 * @return 恒返回 VMM_OK（区域类型不属于处理范围时也返回成功）
 *
 * @details IO 区域：持有 vCPU 读锁逐个端口遍历区域的客户机物理起止范围，
 *          为客户机每个虚拟 CPU 的硬件上下文关闭该 IO 端口拦截。
 *          真实内存区域：仅当 tot_ram_sz 非零且不小于区域物理大小时才修改
 *          tot_ram_sz。
 * @note 删除分支的累加语句写的是 "+="（应为 "-="），当前实现会在移除区域时
 *       把 RAM 总量再加一次，与客户机语义相反。
 */
int arch_guest_del_region(struct vmm_guest *guest, struct vmm_region *region)
{
    vmm_vcpu_t *vcpu;
    uint32_t    flags;

    if (region->flags & VMM_REGION_IO) {
        physical_addr_t i;
        physical_addr_t start = VMM_REGION_GPHYS_START(region);
        physical_addr_t end   = VMM_REGION_GPHYS_END(region);

        for (i = start; i < end; i++) {
            vmm_read_lock_irq_save_lite(&guest->vcpu_lock, flags);

            list_for_each_entry(vcpu, &guest->vcpu_list, head)
            {
                disable_ioport_intercept(x86_vcpu_private(vcpu)->hw_context, i);
            }

            vmm_read_unlock_irq_restore_lite(&guest->vcpu_lock, flags);
        }
    } else if (region->flags & (VMM_REGION_REAL | VMM_REGION_MEMORY)) {
        struct x86_guest_priv *private = x86_guest_private(guest);

        if (private->tot_ram_sz && private->tot_ram_sz >= region->phys_size) {
            /* += ? Multiple memory regions may be */
            private->tot_ram_sz += region->phys_size;
        }
    }

    return VMM_OK;
}

/**
 * @brief 用客户机 RAM 总量初始化 CMOS RTC 的容量寄存器
 *
 * @param guest 目标客户机，其私有数据提供 RAM 总量与 CMOS RTC 状态
 *
 * @details 从客户机私有数据取出 CMOS RTC 状态，按 tot_ram_sz 依次写入：
 *          基础内存（tot_ram_sz 折算成 KB 后与 640 取小，拆成高低字节）、
 *          扩展内存（超过 1MiB 的部分，以 1KB 为单位并截断到 65535，同时写入
 *          其备份寄存器）、16MiB 到 4GiB 之间的内存（以 64KB 为单位并截断到
 *          65535），最后把处理器数量写成固定值 1。
 * @note 未检查私有数据与 rtc_cmos 是否为空，也不检查写入是否失败；
 *       处理器数量不随客户机 vCPU 个数变化。
 */
static void guest_cmos_init(struct vmm_guest *guest)
{
    int val;
    struct x86_guest_priv *private = x86_guest_private(guest);
    struct cmos_rtc_state *s       = private->rtc_cmos;

    /* memory size */
    /* base memory (first MiB) */
    val                            = min((int)(private->tot_ram_sz / 1024), 640);

    s->rtc_cmos_write(s, RTC_REG_BASE_MEM_LO, val);
    s->rtc_cmos_write(s, RTC_REG_BASE_MEM_HI, val >> 8);

    /* extended memory (next 64MiB) */
    if (private->tot_ram_sz > 1024 * 1024) {
        val = (private->tot_ram_sz - 1024 * 1024) / 1024;
    } else {
        val = 0;
    }

    if (val > 65535) {
        val = 65535;
    }

    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_LO, val);
    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_HI, val >> 8);
    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_LO_COPY, val);
    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_HI_COPY, val >> 8);

    /* memory between 16MiB and 4GiB */
    if (private->tot_ram_sz > 16 * 1024 * 1024) {
        val = (private->tot_ram_sz - 16 * 1024 * 1024) / 65536;
    } else {
        val = 0;
    }

    if (val > 65535) {
        val = 65535;
    }

    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_64K_LO, val);
    s->rtc_cmos_write(s, RTC_REG_EXT_MEM_64K_HI, val >> 8);

    /* set the number of CPU */
    s->rtc_cmos_write(s, RTC_REG_NR_PROCESSORS, 1);
}

/**
 * @brief 为客户机绑定 CMOS RTC 状态并刷新容量寄存器
 *
 * @param guest 目标客户机
 * @param s 由 mc146818rtc 模拟器提供的 CMOS RTC 状态
 *
 * @details 把 s 记入客户机私有数据的 rtc_cmos 字段，随后调用 guest_cmos_init()
 *          按当前 RAM 总量填写 CMOS 中的内存容量与处理器数量寄存器。
 * @note 私有数据为空时不会保存 s，但仍无条件调用 guest_cmos_init()，
 *       后者会解引用空私有数据。
 */
void arch_guest_set_cmos(struct vmm_guest *guest, struct cmos_rtc_state *s)
{
    struct x86_guest_priv *private = x86_guest_private(guest);

    if (private) {
        private->rtc_cmos = s;
    }

    guest_cmos_init(guest);
}

/**
 * @brief 取得客户机的 PIC 链表
 *
 * @param guest 目标客户机
 * @return 私有数据中记录的 PIC 链表指针（实际为 struct guest_pic_list *），
 *         尚未由 i8259 模拟器登记时为 NULL
 *
 * @details 供 i8259 模拟器在首次探测时复用已有链表、以及按 parent_irq 查找
 *          从片时使用。
 * @note 未检查客户机私有数据是否为空。
 */
inline void *arch_get_guest_pic_list(struct vmm_guest *guest)
{
    return ((void *)x86_guest_private(guest)->pic_list);
}

/**
 * @brief 取得客户机的主 8259 PIC
 *
 * @param guest 目标客户机
 * @return 私有数据中记录的主片 i8259_state 指针，未登记时为 NULL
 *
 * @note 未检查客户机私有数据是否为空；当前代码库中没有调用者。
 */
inline struct i8259_state *arch_get_guest_master_pic(struct vmm_guest *guest)
{
    return x86_guest_private(guest)->master_pic;
}

/**
 * @brief 登记客户机的 PIC 链表
 *
 * @param guest 目标客户机
 * @param plist i8259 模拟器分配的客户机 PIC 链表（struct guest_pic_list *）
 *
 * @details 由 i8259 探测流程在把一个 PIC 实例挂入链表后调用，客户机代码本身
 *          不感知该字段。
 */
inline void arch_set_guest_pic_list(struct vmm_guest *guest, void *plist)
{
    x86_guest_private(guest)->pic_list = plist;
}

/**
 * @brief 登记客户机的主 8259 PIC
 *
 * @param guest 目标客户机
 * @param pic 设备树中标记为 master 的 i8259 状态
 *
 * @details 由 i8259 探测流程在 PIC 状态的设备树节点带 master 属性时调用，
 *          把主片记入客户机私有数据。
 * @note 该字段目前只写不读，arch_get_guest_master_pic() 没有调用者。
 */
void arch_set_guest_master_pic(struct vmm_guest *guest, struct i8259_state *pic)
{
    x86_guest_private(guest)->master_pic = pic;
}

/*---------------------------------*
 * Guest's vCPU's helper funstions *
 *---------------------------------*/
/**
 * @brief 把客户机虚拟地址转换为客户机物理地址
 *
 * @param context 发生陷入的虚拟 CPU 硬件上下文
 * @param vaddr 待转换的客户机虚拟地址
 * @param gpa 输出参数，写入转换得到的客户机物理地址
 * @return 转换成功返回 VMM_OK；已开启分页但客户机页表中无有效表项时返回
 *         lookup_guest_pagetable() 的 VMM_ERR_FAIL
 *
 * @details 客户机未开启分页（CR0.PG 为 0）时虚拟地址即物理地址；若仍处于实模式
 *          （CR0.PE 为 0）则用 VMCB 中的 CS 段选择子算出段基址（sel << 4），
 *          再与 vaddr 按位相或得到结果。已开启分页时交由 lookup_guest_pagetable()
 *          遍历客户机自己的两级页表，页表项不存在则转换失败。
 * @note 原注释中的函数名与返回类型（gva_to_gp、physical_addr_t）与实现不符，
 *       本注释按实际 int 返回签名修正；实模式地址用 "段基址 | 偏移" 而非
 *       常规的 "段基址 + 偏移"，偏移与基址重叠时结果会偏小；*gpa 直接写入，
 *       未校验指针是否为空。
 */
int gva_to_gpa(struct vcpu_hw_context *context, virtual_addr_t vaddr, physical_addr_t *gpa)
{
    physical_addr_t rva = 0;

    /* If guest hasn't enabled paging, va = pa */
    if (!(context->g_cr0 & X86_CR0_PG)) {
        rva = vaddr;

        /* If still in real mode, apply segmentation */
        if (!(context->g_cr0 & X86_CR0_PE)) {
            rva = (context->vmcb->cs.sel << 4) | vaddr;
        }

        *gpa = rva;
        return VMM_OK;
    }

    return lookup_guest_pagetable(context, vaddr, gpa, NULL, NULL);
}

/**
 * @brief 把客户机物理地址转换（经影子页表）为宿主物理地址
 *
 * @param context 发生陷入的虚拟 CPU 硬件上下文
 * @param vaddr 待转换的客户机地址（用于索引影子页表）
 * @param hpa 输出参数，写入对应的宿主物理地址
 * @return 转换成功返回 VMM_OK；宿主内存读写失败或页目录项、页表项不存在时
 *         返回 VMM_ERR_FAIL
 *
 * @details 以 VMCB 的 CR3 为影子页表基址，按 32 位两级页表格式依次取出页目录项
 *          和页表项，两者最低有效位（Present）都必须为 1，最后用页表项的物理页号
 *          加上 vaddr 的页内偏移得到宿主物理地址。
 * @note 原注释声称返回客户机物理地址或 NULL，与 int 返回签名不符，已按实现修正。
 *       实现只支持 32 位非 PAE、非 PSE 的页表（代码中的 FIXME 也说明未处理
 *       long mode、PAE 与页大小扩展），且 CR3 与表项都被截断为 32 位；
 *       hpa 指针未校验是否为空。
 */
int gpa_to_hpa(struct vcpu_hw_context *context, physical_addr_t vaddr, physical_addr_t *hpa)
{
    uint32_t tcr3 = (uint32_t)context->vmcb->cr3;

    /*
     * FIXME: Check if guest has moved to long mode, in which case
     * This page walk won't apply. This is only for 32-bit systems.
     *
     * FIXME: Here physical address extension and page size extention
     * is not accounted.
     */
    uint32_t        pde, pte;
    physical_addr_t pte_addr, pde_addr;

    /* page directory entry */
    pde_addr = (tcr3 & ~0xfff) + (4 * ((vaddr >> 22) & 0x3ff));

    /* FIXME: Should we always do cacheable memory access here ?? */
    if (vmm_host_memory_read(pde_addr, &pde, sizeof(pde), TRUE) < sizeof(pde)) {
        return VMM_ERR_FAIL;
    }

    if (!(pde & 0x1)) {
        return VMM_ERR_FAIL;
    }

    /* page directory entry */
    pte_addr = (((uint32_t)(pde & ~0xfff)) + (4 * ((vaddr >> 12) & 0x3ff)));

    /* FIXME: Should we always do cacheable memory access here ?? */
    if (vmm_host_memory_read(pte_addr, &pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return VMM_ERR_FAIL;
    }

    if (!(pte & 0x1)) {
        return VMM_ERR_FAIL;
    }

    *hpa = ((pte & PAGE_MASK) + (vaddr & ~PAGE_MASK));

    return VMM_OK;
}

/**
 * @brief 清空 32 位客户机的影子页表页池
 *
 * @param context 目标虚拟 CPU 的硬件上下文
 * @return 恒返回 VMM_OK
 *
 * @details 把影子页表页池的分配位图全部置为空闲、清零整块
 *          NR_32BIT_PGLIST_PAGES 大小的页池并复位空闲索引缓存，
 *          在客户机开启分页或改写 CR3 时由拦截代码调用。
 * @note 页池清零同时抹掉了位于页池内的影子页目录 shadow32_pgt，但位图把
 *       页目录所占的页也标成了空闲，后续分配可能重复使用页目录所在的页。
 */
int purge_guest_shadow_pagetable(struct vcpu_hw_context *context)
{
    bitmap_zero(context->shadow32_pg_map, NR_32BIT_PGLIST_PAGES);
    memset(context->shadow32_pg_list, 0, NR_32BIT_PGLIST_PAGES * VMM_PAGE_SIZE);
    context->pgmap_free_cache = 0;

    return VMM_OK;
}

/**
 * @brief 在影子页表页池中取一个空闲页的索引
 *
 * @param context 虚拟 CPU 的硬件上下文，提供页池位图与索引缓存
 * @return 空闲页在页池中的索引；位图中已无空闲区域时打印错误并返回 VMM_ERR_FAIL
 *
 * @details 若 pgmap_free_cache 非零则直接返回它记录的索引并清空缓存；否则用
 *          bitmap_find_free_region() 按 order 1（2 页对齐）申请一段，把相邻的
 *          后一个索引记入缓存后返回前一个索引，即每次申请占用两个页位、
 *          分两次发放。
 * @note 缓存命中时返回的索引未经位图校验；cpu_init_vcpu_hw_context() 以
 *       order 0 占用索引 0 后把索引 1 写入缓存，而索引 1 在位图中仍是空闲，
 *       可能被后续申请重复分配。
 */
static inline int free_page_index_in_pglist(struct vcpu_hw_context *context)
{
    int boffs;

    if (context->pgmap_free_cache) {
        boffs                     = context->pgmap_free_cache;
        context->pgmap_free_cache = 0;
        return boffs;
    }

    if ((boffs = bitmap_find_free_region(context->shadow32_pg_map, NR_32BIT_PGLIST_PAGES, 1)) == VMM_ERR_NOMEM) {
        vmm_printf("%s: No free pages to alloc for shadow table.\n", __func__);
        return VMM_ERR_FAIL;
    }

    context->pgmap_free_cache = boffs + 1;

    return boffs;
}

/**
 * @brief 从页池取一个专用于客户机页表的空闲页
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pg_list 页池
 * @param page_phys 输出参数，非空时写入该页对应的宿主物理地址
 * @return 该页在宿主的虚拟地址；页池已无空闲页或虚实地址转换失败时返回 0
 *
 * @details 页池中的页只用于客户机页表（影子页表或 EPT）：按
 *          free_page_index_in_pglist() 返回的索引定位页池内的页，先整页清零，
 *          再在 page_phys 非空时换算出它的宿主物理地址。
 */
virtual_addr_t get_free_page_for_pagemap(struct vcpu_hw_context *context, physical_addr_t *page_phys)
{
    int            index = free_page_index_in_pglist(context);
    virtual_addr_t tvaddr;

    if (index < 0) {
        return 0;
    }

    tvaddr = (virtual_addr_t)(((virtual_addr_t)context->shadow32_pg_list) + (index * PAGE_SIZE));

    memset((void *)tvaddr, 0, PAGE_SIZE);

    if (page_phys) {
        if (vmm_host_virtualAddr_to_physicalAddr(tvaddr, page_phys) != VMM_OK) {
            return 0;
        }
    }

    return tvaddr;
}

/**
 * @brief 在 32 位影子页表中建立一条客户机地址到宿主物理地址的映射
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt 与页池
 * @param vaddr 作为影子页表索引的客户机地址
 * @param paddr 要映射到的宿主物理地址
 * @param size 映射长度；当前实现未使用，固定建立一页（4KB）映射
 * @param pdprot 影子页目录项缺失、新建页表页时写入的保护位
 * @param pgprot 写入影子页表项的保护位
 * @return 建立成功返回 VMM_OK；页池无空闲页、目标页表项已存在
 *         或宿主内存读写失败时返回 VMM_ERR_FAIL
 *
 * @details 先按 vaddr 的高 10 位定位 shadow32_pgt 中的页目录项；该项不存在时从
 *          页池取一页清零作为页表页，把它的物理页号填入目录项并应用 pdprot。
 *          随后用宿主内存接口读出该目录项对应的页表项：若已存在则直接失败（不覆盖
 *          既有映射），否则清零后写入 paddr 的页号与 pgprot 并回写，最后调用
 *          invalidate_vaddr_tlb() 对客户机地址执行 invlpg。
 * @note size 参数被忽略，pdprot 只在新建页表页时应用，目录项已存在时不会被更新；
 *       定位页表项时把目录项的物理页号还原成 union page32 指针再做加法，
 *       依赖 sizeof(union page32) 恰为 4 字节才能算对偏移；收尾的 invlpg 作用于
 *       宿主 TLB，并未用 invalidate_guest_tlb() 失效客户机 ASID 下的表项。
 */
int create_guest_shadow_map(
    struct vcpu_hw_context *context, virtual_addr_t vaddr, physical_addr_t paddr, size_t size, uint32_t pdprot, uint32_t pgprot)
{
    union page32    pde, pte;
    union page32   *pde_addr, *temp;
    physical_addr_t tpaddr, pte_addr;
    virtual_addr_t  tvaddr;
    int             index;

    pde_addr = &context->shadow32_pgt[((vaddr >> 22) & 0x3ff)];
    pde      = *pde_addr;

    if (!pde.present) {
        index = free_page_index_in_pglist(context);

        if (index == VMM_ERR_FAIL) {
            return VMM_ERR_FAIL;
        }

        tvaddr = (virtual_addr_t)(((virtual_addr_t)context->shadow32_pg_list) + (index * PAGE_SIZE));

        memset((void *)tvaddr, 0, PAGE_SIZE);

        if (vmm_host_virtualAddr_to_physicalAddr(tvaddr, &tpaddr) != VMM_OK) {
            vmm_panic("%s: Failed to map vaddr to paddr for pde.\n", __func__);
        }

        pde_addr->paddr = (tpaddr >> PAGE_SHIFT);
        SetPageProt(pde_addr, pdprot);
    }

    temp     = (union page32 *)((uint64_t)(pde_addr->paddr << PAGE_SHIFT));
    pte_addr = (physical_addr_t)(temp + ((vaddr >> 12) & 0x3ff));

    /* FIXME: Should this be cacheable memory access ? */
    if (vmm_host_memory_read(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return VMM_ERR_FAIL;
    }

    if (pte.present) {
        return VMM_ERR_FAIL;
    }

    memset(&pte, 0, sizeof(pte));

    pte.paddr = (paddr >> PAGE_SHIFT);
    SetPageProt(&pte, pgprot);

    /* FIXME: Should this be cacheable memory access ? */
    if (vmm_host_memory_write(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return VMM_ERR_FAIL;
    }

    invalidate_vaddr_tlb(vaddr);

    return VMM_OK;
}

/**
 * @brief 更新 32 位影子页表中某一级的保护位
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt
 * @param vaddr 作为影子页表索引的客户机地址
 * @param level 页表级别：GUEST_PG_LVL_1 表示页目录一级，GUEST_PG_LVL_2 表示页表一级
 * @param pgprot 要写入的保护位
 * @return 更新成功返回 VMM_OK；页目录项不存在、页表项不存在
 *         或宿主内存读写失败时返回 VMM_ERR_FAIL
 *
 * @details 先按 vaddr 高 10 位找到页目录项，未存在则直接失败；level 为
 *          GUEST_PG_LVL_1 时只对该目录项设置保护位即可。否则定位并读出对应页表项，
 *          确认存在后用 SetPageProt() 改写保护位再写回宿主内存。
 * @note GUEST_PG_LVL_1 名字对应的是页目录级（调用方传入的是客户机目录项保护位），
 *       与常见"级别 1 = 页表"的约定相反；本函数不会失效 TLB。
 */
int update_guest_shadow_pgprot(struct vcpu_hw_context *context, virtual_addr_t vaddr, uint32_t level, uint32_t pgprot)
{
    union page32    pte;
    union page32   *pde_addr, *temp;
    physical_addr_t pte_addr;

    pde_addr = &context->shadow32_pgt[((vaddr >> 22) & 0x3ff)];

    if (unlikely(!PagePresent(pde_addr))) {
        return VMM_ERR_FAIL;
    }

    if (level == GUEST_PG_LVL_1) {
        SetPageProt(pde_addr, pgprot);
        return VMM_OK;
    }

    temp     = (union page32 *)((uint64_t)(pde_addr->paddr << PAGE_SHIFT));
    pte_addr = (physical_addr_t)(temp + ((vaddr >> 12) & 0x3ff));

    if (vmm_host_memory_read(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return VMM_ERR_FAIL;
    }

    if (unlikely(!PagePresent(&pte))) {
        return VMM_ERR_FAIL;
    }

    /* Update the protection bits */
    SetPageProt(&pte, pgprot);

    /* FIXME: Should this be cacheable memory access ? */
    if (vmm_host_memory_write(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}

/**
 * @brief 清除影子页表中指定地址范围的映射
 *
 * @param context 虚拟 CPU 的硬件上下文（当前实现未使用）
 * @param vaddr 待清除映射的客户机地址（当前实现未使用）
 * @param size 待清除的映射长度（当前实现未使用）
 * @return 恒返回 VMM_OK
 *
 * @details 函数体为空实现，只做参数占位：既不回收页表项，也不释放页池中的页。
 * @note 需要撤销映射的调用方目前只能依赖 purge_guest_shadow_pagetable() 整池清理，
 *       单独清除某段影子映射尚无任何效果。
 */
int purge_guest_shadow_map(struct vcpu_hw_context *context, virtual_addr_t vaddr, size_t size)
{
    return VMM_OK;
}

/**
 * @brief 遍历客户机自己的 32 位两级页表
 *
 * @param context 虚拟 CPU 的硬件上下文，其 g_cr3 为客户机页目录基址
 * @param fault_addr 待翻译的陷入地址（按 32 位分页格式解析）
 * @param lookedup_addr 输出参数，写入页表项对应的客户机物理地址，不允许为空
 * @param pde 输出参数，非空时拷贝命中的页目录项
 * @param pte 输出参数，非空时拷贝命中的页表项
 * @return 翻译成功返回 VMM_OK；g_cr3 为空、lookedup_addr 为空、
 *         客户机内存读取失败或任一级表项不存在时返回 VMM_ERR_FAIL
 *
 * @details 用 fault_addr 的位 31-22 和位 21-12 分别作为目录索引和页表索引，
 *          通过 vmm_guest_memory_read() 依次读出目录项和页表项，两者都必须置
 *          Present 位，最终用页表项的物理页号加 fault_addr 的页内偏移得到结果。
 * @note 地址被截断为 32 位，不支持 PAE、PSE 大页与 long mode；失败时不写任何
 *       输出参数。这里得到的是客户机物理地址，还需再经影子页表换算宿主物理地址。
 */
int lookup_guest_pagetable(
    struct vcpu_hw_context *context, physical_addr_t fault_addr, physical_addr_t *lookedup_addr, union page32 *pde, union page32 *pte)
{
    union page32 pd, pt;
    uint32_t     pdindex, ptindex, pd_addr, pt_addr;

    if (unlikely(!context->g_cr3)) {
        return VMM_ERR_FAIL;
    }

    if (unlikely(!lookedup_addr)) {
        return VMM_ERR_FAIL;
    }

    pdindex = ((uint32_t)fault_addr) >> 22;
    ptindex = (((uint32_t)fault_addr) >> 12) & 0x3ff;

    pd_addr = context->g_cr3 + (pdindex * sizeof(uint32_t));

    if (vmm_guest_memory_read(context->assoc_vcpu->guest, pd_addr, &pd, sizeof(pd), 0) != sizeof(pd)) {
        return VMM_ERR_FAIL;
    }

    if (!PagePresent(&pd)) {
        return VMM_ERR_FAIL;
    }

    if (pde) {
        memcpy(pde, &pd, sizeof(union page32));
    }

    pt_addr = ((pd.paddr << PAGE_SHIFT) + (ptindex * sizeof(uint32_t)));

    if (vmm_guest_memory_read(context->assoc_vcpu->guest, pt_addr, &pt, sizeof(pt), 0) != sizeof(pt)) {
        return VMM_ERR_FAIL;
    }

    if (!PagePresent(&pt)) {
        return VMM_ERR_FAIL;
    }

    if (lookedup_addr) {
        *lookedup_addr = ((pt.paddr << PAGE_SHIFT) | (fault_addr & (~PAGE_MASK)));
    }

    if (pte) {
        memcpy(pte, &pt, sizeof(union page32));
    }

    return VMM_OK;
}

/**
 * @brief 遍历虚拟 CPU 的影子页表
 *
 * @param context 虚拟 CPU 的硬件上下文，其 VMCB.cr3 为影子页目录基址
 * @param fault_addr 待翻译的陷入地址（按 32 位分页格式解析）
 * @param lookedup_addr 输出参数，写入影子页表项对应的宿主物理地址，不允许为空
 * @param pde 输出参数，非空时拷贝命中的影子页目录项
 * @param pte 输出参数，非空时拷贝命中的影子页表项
 * @return 翻译成功返回 VMM_OK；影子页目录基址为空、lookedup_addr 为空、
 *         宿主内存读取失败或任一级表项不存在时返回 VMM_ERR_FAIL
 *
 * @details 与 lookup_guest_pagetable() 的两级索引和存在性检查完全相同，差别在于
 *          页表基址取自 VMCB 的 cr3（宿主维护的影子页表），并用
 *          vmm_host_memory_read() 以不缓存方式访问宿主内存，因此翻译结果是宿主
 *          物理地址。
 * @note 地址与表项基址都被截断为 32 位，同样不支持 PAE、PSE 与 long mode。
 */
int lookup_shadow_pagetable(
    struct vcpu_hw_context *context, physical_addr_t fault_addr, physical_addr_t *lookedup_addr, union page32 *pde, union page32 *pte)
{
    union page32 pd, pt;
    uint32_t     pdindex, ptindex, pd_addr, pt_addr;

    if (unlikely(!context->vmcb->cr3)) {
        return VMM_ERR_FAIL;
    }

    if (unlikely(!lookedup_addr)) {
        return VMM_ERR_FAIL;
    }

    pdindex = ((uint32_t)fault_addr) >> 22;
    ptindex = (((uint32_t)fault_addr) >> 12) & 0x3ff;

    pd_addr = context->vmcb->cr3 + (pdindex * sizeof(uint32_t));

    if (vmm_host_memory_read(pd_addr, &pd, sizeof(pd), 0) != sizeof(pd)) {
        return VMM_ERR_FAIL;
    }

    if (!PagePresent(&pd)) {
        return VMM_ERR_FAIL;
    }

    if (pde) {
        memcpy(pde, &pd, sizeof(union page32));
    }

    pt_addr = ((pd.paddr << PAGE_SHIFT) + (ptindex * sizeof(uint32_t)));

    if (vmm_host_memory_read(pt_addr, &pt, sizeof(pt), 0) != sizeof(pt)) {
        return VMM_ERR_FAIL;
    }

    if (!PagePresent(&pt)) {
        return VMM_ERR_FAIL;
    }

    if (lookedup_addr) {
        *lookedup_addr = ((pt.paddr << PAGE_SHIFT) | (fault_addr & (~PAGE_MASK)));
    }

    if (pte) {
        memcpy(pte, &pt, sizeof(union page32));
    }

    return VMM_OK;
}

/**
 * @brief 作废影子页表中的一条页表项
 *
 * @param context 虚拟 CPU 的硬件上下文，提供 shadow32_pgt
 * @param invl_va 需要作废映射的客户机地址
 *
 * @details 按 invl_va 的高 10 位找到影子页目录项，目录项不存在时直接返回；
 *          否则定位并读出对应页表项，读失败或该项本就无效时也返回。最后把页表项的
 *          Present、R/W 和物理页号清零并写回宿主内存。
 * @note 只作废页表项，不清理上层目录项，也不把页池中的页归还给
 *       shadow32_pg_map 位图；函数本身不失效 TLB，需由调用者另行处理。
 */
void invalidate_shadow_entry(struct vcpu_hw_context *context, virtual_addr_t invl_va)
{
    union page32    pde, pte;
    union page32   *pde_addr, *temp;
    physical_addr_t pte_addr;

    pde_addr = &context->shadow32_pgt[((invl_va >> 22) & 0x3ff)];
    pde      = *pde_addr;

    if (unlikely(!pde.present)) {
        return;
    }

    temp     = (union page32 *)((uint64_t)(pde_addr->paddr << PAGE_SHIFT));
    pte_addr = (physical_addr_t)(temp + ((invl_va >> 12) & 0x3ff));

    if (vmm_host_memory_read(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return;
    }

    if (!pte.present) {
        return;
    }

    pte.present = 0;
    pte.rw      = 0;
    pte.paddr   = 0;

    /* FIXME: Should this be cacheable memory access ? */
    if (vmm_host_memory_write(pte_addr, (void *)&pte, sizeof(pte), TRUE) < sizeof(pte)) {
        return;
    }
}

/**
 * @brief 标记客户机有中断待处理
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 VINTR 控制块
 * @param intno 待通知的中断号；当前实现未使用
 *
 * @details 在虚拟 CPU 私有锁的保护下写 VMCB 的 VINTR 字段：irq 置 1 表示中断
 *          已挂起，tpr、prio、ign_tpr 清零，intr_masking 置 1 由客户机自己决定
 *          是否接受，vector 填 48。
 * @note 形参 intno 被忽略，中断向量硬编码为 48，因此无论哪个中断到来都只通知
 *       客户机去查询同一向量；SVM 的 VMEXIT_VINTR 处理同样以固定向量 48 调用
 *       inject_guest_interrupt() 完成事件注入。
 */
void mark_guest_interrupt_pending(struct vcpu_hw_context *context, uint32_t intno)
{
    struct x86_vcpu_priv *vcpu_private = NULL;
    irq_flags_t           flags;

    vcpu_private = x86_vcpu_private(context->assoc_vcpu);

    vmm_spin_lock_irq_save(&vcpu_private->lock, flags);
    context->vmcb->vintr.fields.irq          = 1; /* pending */
    context->vmcb->vintr.fields.tpr          = 0;
    context->vmcb->vintr.fields.prio         = 0;
    context->vmcb->vintr.fields.ign_tpr      = 0;
    context->vmcb->vintr.fields.intr_masking = 1;
    context->vmcb->vintr.fields.vector       = 48;
    vmm_spin_unlock_irq_restore(&vcpu_private->lock, flags);
}

/**
 * @brief 向客户机注入一个外部中断
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 EVENTINJ 与 VINTR
 * @param intno 注入给客户机的中断向量号
 *
 * @details 在虚拟 CPU 私有锁的保护下先检查 VMCB 的 EVENTINJ：若已有事件待注入
 *          （v 位为 1）则直接返回，不做任何注入。否则用 intno 作为向量、
 *          EVENT_TYPE_INTR 作为类型写入 EVENTINJ，置 ev 表示有效错误码并把
 *          errorcode 清零，最后复位 VINTR：irq 置 0 取消挂起标记、向量清零、
 *          tpr/prio/ign_tpr 清零且 intr_masking 置 1。
 * @note EVENTINJ 已有事件时本次注入会被静默丢弃，只能等 VINTR 再次触发；
 *       外部中断本身不携带错误码，此处却把 ev 置 1 并写入全 0 的 errorcode。
 */
void inject_guest_interrupt(struct vcpu_hw_context *context, uint32_t intno)
{
    struct x86_vcpu_priv *vcpu_private = NULL;
    irq_flags_t           flags;

    vcpu_private = x86_vcpu_private(context->assoc_vcpu);

    vmm_spin_lock_irq_save(&vcpu_private->lock, flags);

    if (context->vmcb->eventinj.fields.v) {
        vmm_spin_unlock_irq_restore(&vcpu_private->lock, flags);
        return;
    }

    context->vmcb->eventinj.fields.vector    = intno;
    context->vmcb->eventinj.fields.type      = EVENT_TYPE_INTR;
    context->vmcb->eventinj.fields.v         = 1;
    context->vmcb->eventinj.fields.ev        = 1;
    context->vmcb->eventinj.fields.errorcode = 0;

    context->vmcb->vintr.fields.irq          = 0; /* no longer pending */
    context->vmcb->vintr.fields.tpr          = 0;
    context->vmcb->vintr.fields.prio         = 0;
    context->vmcb->vintr.fields.ign_tpr      = 0;
    context->vmcb->vintr.fields.intr_masking = 1;
    context->vmcb->vintr.fields.vector       = 0;

    vmm_spin_unlock_irq_restore(&vcpu_private->lock, flags);
}

/**
 * @brief 向客户机注入一个异常
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 承载 EVENTINJ
 * @param exception 异常向量号（VM_EXCEPTION_xxx）
 *
 * @details 在虚拟 CPU 私有锁的保护下，若 EVENTINJ 的 v 位已置起表示已有事件待注入，
 *          则直接返回。对页故障异常先把 VMCB 的 exitinfo2（缺页地址）存入客户机
 *          视角的 CR2，再以 exception 为向量、EVENT_TYPE_EXCEPTION 为类型注入，
 *          ev 置 1 且把 exitinfo1 作为错误码；对调试异常同样注入但 ev 清 0，
 *          即不携带错误码。
 * @note 除页故障和调试异常外的其它异常向量走 default 分支，不写入 EVENTINJ，
 *       因而不会被注入给客户机。
 */
void inject_guest_exception(struct vcpu_hw_context *context, uint32_t exception)
{
    struct x86_vcpu_priv *vcpu_private = NULL;
    irq_flags_t           flags;

    vcpu_private = x86_vcpu_private(context->assoc_vcpu);

    vmm_spin_lock_irq_save(&vcpu_private->lock, flags);

    if (context->vmcb->eventinj.fields.v) {
        vmm_spin_unlock_irq_restore(&vcpu_private->lock, flags);
        return;
    }

    switch (exception) {
        case VM_EXCEPTION_PAGE_FAULT:
            context->g_cr2                           = context->vmcb->exitinfo2;
            context->vmcb->eventinj.fields.vector    = exception;
            context->vmcb->eventinj.fields.type      = EVENT_TYPE_EXCEPTION;
            context->vmcb->eventinj.fields.ev        = 1;
            context->vmcb->eventinj.fields.errorcode = context->vmcb->exitinfo1;
            context->vmcb->eventinj.fields.v         = 1;
            break;

        case VM_EXCEPTION_DEBUG:
            context->vmcb->eventinj.fields.vector = exception;
            context->vmcb->eventinj.fields.type   = EVENT_TYPE_EXCEPTION;
            context->vmcb->eventinj.fields.ev     = 0;
            context->vmcb->eventinj.fields.v      = 1;
            break;
        default:
            break;
    }

    vmm_spin_unlock_irq_restore(&vcpu_private->lock, flags);
}

/**
 * @brief 失效客户机 TLB 中指定地址的表项
 *
 * @param context 目标虚拟 CPU 的硬件上下文，其 VMCB 提供客户机 ASID
 * @param inval_va 需要失效 TLB 表项的地址
 *
 * @details 用内联汇编执行 AMD SVM 的 invlpga：把 VMCB 的 guest_asid 送入 ecx、
 *          inval_va 送入 eax，仅失效该 ASID 下对应地址的影子 TLB 表项，
 *          不影响宿主自身的 TLB。
 * @note 形参是 32 位，64 位地址的高位会被截断；invlpga 需要的是客户机虚拟地址，
 *       而部分调用点（缺页处理）传入的变量被客户机物理地址命名，需按调用点确认。
 */
void invalidate_guest_tlb(struct vcpu_hw_context *context, uint32_t inval_va)
{
    __asm__ volatile("movl %[guest_asid], %%ecx\n"
                     "movl %[flush_va], %%eax\n"
                     "invlpga\n" ::[guest_asid] "g"(context->vmcb->guest_asid),
                     [flush_va] "g"(inval_va)
                     : "eax", "ecx", "memory");
}

/**
 * @brief 以异常方式转入 VM EXIT 处理
 *
 * @param context 触发本次 VM EXIT 的虚拟 CPU 硬件上下文
 *
 * @details Xvisor 按设计把 VM EXIT 视为一次异常来处理。为融入该模型，这里用软件
 *          中断诱发一个伪异常：把 GUEST_VM_EXIT_SW_CODE 放入 rdi、context 放入
 *          rsi 后执行 int $0x80，完整的 VM EXIT 处理在该异常处理程序中完成。
 */
void arch_guest_handle_vm_exit(struct vcpu_hw_context *context)
{
    __asm__ __volatile__("movq %0,  %%rdi\n"
                         "movq %1,  %%rsi\n"
                         "int $0x80\n" ::"ri"(GUEST_VM_EXIT_SW_CODE),
                         "r"(context)
                         : "rdi", "rsi");
}

/**
 * @brief 请求关闭（停机）指定的客户机
 *
 * @details 当前 vCPU 无法自行销毁自身及其客户机，故把 GUEST_HALT_SW_CODE 放入
 *          rdi、guest 指针放入 rsi，再执行 int $0x80 进入 VMM 异常/系统调用
 *          处理程序，由后者完成客户机销毁流程。
 *
 * @param[in] guest 需要紧急关闭的客户机
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_guest_halt(struct vmm_guest *guest)
{
    __asm__ __volatile__("movq %0, %%rdi\n"
                         "movq %1, %%rsi\n"
                         "int $0x80\n" ::"ri"(GUEST_HALT_SW_CODE),
                         "r"(guest)
                         : "rdi", "rsi");
}
