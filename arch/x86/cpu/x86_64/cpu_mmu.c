/**
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @file cpu_mmu.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Memory management code.
 */

#include <arch_cpu.h>
#include <arch_sections.h>
#include <cpu_mmu.h>
#include <cpu_page_table_helper.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

#define HOST_PAGE_TABLE_MAX_TABLE_COUNT (CONFIG_VIRTUAL_ADDR_POOL_SIZE_MB << (20 - 3 - PAGE_TABLE_SIZE_SHIFT))
#define HOST_PAGE_TABLE_MAX_TABLE_SIZE  (HOST_PAGE_TABLE_MAX_TABLE_COUNT * PAGE_TABLE_SIZE)

uint64_t __force_order;

struct page_table_ctrl host_page_table_ctl;

/* initial bootstrap page tables */
extern uint64_t __pml4[];
extern uint64_t __pgdp[];
extern uint64_t __pgdi[];
extern uint64_t __pgti[];
extern uint64_t __early_iodev_pages[];

static char      *early_iodev_pages      = (char *)__early_iodev_pages;
static int        early_iodev_pages_used = 0;
struct page_table host_page_table_array[HOST_PAGE_TABLE_MAX_TABLE_COUNT];

/**
 * @brief 从早期 IO 设备页池中顺序分配一页用作引导页表
 *
 * 引导阶段尚未建立宿主页表分配器，只能使用 __early_iodev_pages
 * 静态保留区，按 early_iodev_pages_used 递增方式分配。
 *
 * @return 成功返回该页的虚拟地址指针；池内 NR_IODEV_PAGES 页已用尽
 *         时返回 NULL
 */
static char *alloc_iodev_page(void)
{
    char *iodev_page = NULL;

    if (early_iodev_pages_used >= NR_IODEV_PAGES) {
        return NULL;
    }

    iodev_page = (early_iodev_pages + (early_iodev_pages_used * PAGE_SIZE));
    early_iodev_pages_used++;

    return iodev_page;
}

/**
 * @brief 预置引导阶段四级页表的中间层表项
 *
 * @details 用静态保留的 __pml4/__pgdp/__pgdi/__pgti 页搭建 PML4→PDPT→PD→PT
 *          骨架：__pml4 的每项指向 __pgdp 的一页、__pgdp 的每项指向 __pgdi 的
 *          一页、__pgdi 的每项指向 __pgti 的一页，表项属性固定为低两位 0x3
 *          （存在且可写），具体的地址映射再由后续映射函数填写。
 */
static void arch_preinit_pgtable_entries(void)
{
    int   i;
    char *pgdp_base, *pgdi_base, *pgti_base;

    pgdp_base = (char *)__pgdp;
    pgdi_base = (char *)__pgdi;
    pgti_base = (char *)__pgti;

    for (i = 0; i < NR_PGDP_PAGES; i++) {
        __pml4[i] = ((uint64_t)(pgdp_base + (PAGE_SIZE * i)) & PAGE_MASK) + 3;
    }

    for (i = 0; i < NR_PGDI_PAGES; i++) {
        __pgdp[i] = ((uint64_t)(pgdi_base + (PAGE_SIZE * i)) & PAGE_MASK) + 3;
    }

    for (i = 0; i < NR_PGTI_PAGES; i++) {
        __pgdi[i] = ((uint64_t)(pgti_base + (PAGE_SIZE * i)) & PAGE_MASK) + 3;
    }
}

/**
 * @brief 在引导（bootstrap）四级页表中建立一条映射表项
 *
 * 首次调用时通过 arch_preinit_pgtable_entries() 将 __pml4、__pgdp、
 * __pgdi、__pgti 逐级链接起来，缺失的下级页表由早期 IO 设备页池补齐。
 * page_size 为 PAGE_SIZE_2M 时在 PGDI 层直接写入大页表项（置 PS 位）
 * 并返回；为 PAGE_SIZE_4K 时继续下探到 PGTI 层，写入物理地址、存在位
 * 与可写位，最后刷新该虚拟地址的 TLB 表项。
 *
 * @param va 待映射的虚拟地址，用于逐级计算 PML4/PGDP/PGDI/PGTI 索引
 * @param pa 映射到的物理地址
 * @param page_size 页大小，仅接受 PAGE_SIZE_2M 或 PAGE_SIZE_4K
 * @param wt 非 0 时置写穿透（PWT，bit 3）缓存属性
 * @param cd 非 0 时置禁缓存（PCD，bit 4）缓存属性
 * @return 成功返回 VMM_OK；page_size 非法、上层表项缺失或无效、
 *         早期页池耗尽（分配返回 NULL）、PGTI 叶子表项已存在且有效
 *         时返回 VMM_ERR_FAIL
 */
int __create_bootstrap_page_table_entry(uint64_t va, uint64_t pa, uint32_t page_size, uint8_t wt, uint8_t cd)
{
    static int preinit_pgtables = 0;
    union page ent;

    ent._val = 0;

    if ((page_size != PAGE_SIZE_2M) && (page_size != PAGE_SIZE_4K)) {
        return VMM_ERR_FAIL;
    }

    if (!preinit_pgtables) {
        arch_preinit_pgtable_entries();
        preinit_pgtables = 1;
    }

    uint64_t pml4_index = ((va >> PML4_SHIFT) & 0x1ff);
    uint64_t pgdp_index = ((va >> PGDP_SHIFT) & 0x1ff);
    uint64_t pgdi_index = ((va >> PGDI_SHIFT) & 0x1ff);
    uint64_t pgti_index = ((va >> PGTI_SHIFT) & 0x1ff);

    if (!(__pml4[pml4_index] & 0x3)) {
        return VMM_ERR_FAIL;
    }

    uint64_t *pgdp_base = (uint64_t *)(((uint64_t)__pml4[pml4_index]) & ~0xff);

    if (pgdp_base[pgdp_index] == 0) {
        pgdp_base[pgdp_index] = (uint64_t)alloc_iodev_page();

        if ((void *)(pgdp_base[pgdp_index]) == NULL) {
            return VMM_ERR_FAIL;
        }

        pgdp_base[pgdp_index] |= 0x3;
    } else {
        if (!(pgdp_base[pgdp_index] & 0x3)) {
            return VMM_ERR_FAIL;
        }
    }

    uint64_t *pgdi_base = (uint64_t *)(((uint64_t)pgdp_base[pgdp_index]) & ~0xff);

    if (pgdi_base[pgdi_index] == 0) {
        if (page_size == PAGE_SIZE_2M) {
            pgdi_base[pgdi_index] |= ((pa >> 21) << 21);
            pgdi_base[pgdi_index] |= (0x1UL << 7);
            pgdi_base[pgdi_index] |= (wt ? (0x1UL << 3) : 0);
            pgdi_base[pgdi_index] |= (cd ? (0x1UL << 4) : 0);
            pgdi_base[pgdi_index] |= 0x3;
            return VMM_OK;
        } else {
            pgdi_base[pgdi_index] = (uint64_t)alloc_iodev_page();

            if ((void *)pgdi_base[pgdi_index] == NULL) {
                return VMM_ERR_FAIL;
            }

            pgdi_base[pgdi_index] |= 0x3;
        }
    } else {
        if (!(pgdi_base[pgdi_index] & 0x3)) {
            return VMM_ERR_FAIL;
        }
    }

    uint64_t *pgti_base = (uint64_t *)(((uint64_t)pgdi_base[pgdi_index]) & ~0xff);

    if (pgti_base[pgti_index] == 0) {
        pgti_base[pgti_index] = (uint64_t)alloc_iodev_page();

        if ((void *)pgti_base[pgti_index] == NULL) {
            return VMM_ERR_FAIL;
        }

        pgti_base[pgti_index] |= 0x3;
    } else {
        if (pgti_base[pgti_index] & 0x3) {
            return VMM_ERR_FAIL;
        }
    }

    ent.bits.paddr        = pa >> PAGE_SHIFT;
    ent.bits.present      = 1;
    ent.bits.rw           = 1;
    pgti_base[pgti_index] = ent._val;
    pgti_base[pgti_index] |= (wt ? (0x1UL << 3) : 0);
    pgti_base[pgti_index] |= (cd ? (0x1UL << 4) : 0);

    invalidate_vaddr_tlb(va);

    return VMM_OK;
}

/**
 * @brief 删除引导（bootstrap）四级页表中的 4KiB 叶子映射表项
 *
 * 沿 PML4 → PGDP → PGDI → PGTI 逐级取出下级页表基址，任一层的表项
 * 不存在或不含存在/可写位（0x3）即认为映射无效；到达 PGTI 后清除叶子
 * 表项的物理地址、存在位与可写位，并刷新该虚拟地址的 TLB 表项。
 *
 * @param va 待解除映射的虚拟地址
 * @return 成功返回 VMM_OK；任一页表层级表项缺失或无效时返回 VMM_ERR_FAIL
 */
int __delete_bootstrap_page_table_entry(uint64_t va)
{
    union page ent;

    ent._val            = 0;

    uint64_t pml4_index = ((va >> PML4_SHIFT) & 0x1ff);
    uint64_t pgdp_index = ((va >> PGDP_SHIFT) & 0x1ff);
    uint64_t pgdi_index = ((va >> PGDI_SHIFT) & 0x1ff);
    uint64_t pgti_index = ((va >> PGTI_SHIFT) & 0x1ff);

    if (!(__pml4[pml4_index] & 0x3)) {
        return VMM_ERR_FAIL;
    }

    uint64_t *pgdp_base = (uint64_t *)(((uint64_t)__pml4[pml4_index]) & ~0xff);

    if (!(pgdp_base[pgdp_index] & 0x3)) {
        return VMM_ERR_FAIL;
    }

    uint64_t *pgdi_base = (uint64_t *)(((uint64_t)pgdp_base[pgdp_index]) & ~0xff);

    if (!(pgdi_base[pgdp_index] & 0x3)) {
        return VMM_ERR_FAIL;
    }

    uint64_t *pgti_base = (uint64_t *)(((uint64_t)pgdi_base[pgdi_index]) & ~0xff);

    if (!(pgti_base[pgti_index] & 0x3)) {
        return VMM_ERR_FAIL;
    }

    ent._val              = pgti_base[pgti_index];
    ent.bits.paddr        = 0;
    ent.bits.present      = 0;
    ent.bits.rw           = 0;
    pgti_base[pgti_index] = ent._val;

    invalidate_vaddr_tlb(va);

    return VMM_OK;
}

/**
 * @brief 打印宿主地址空间（页表）信息
 *
 * x86_64 当前未实现该回调，函数体为空，不做任何输出。
 *
 * @param cdev 输出目标字符设备（当前未使用）
 */
void arch_cpu_addr_space_print_info(vmm_char_device_t *cdev)
{
    /* Nothing to do here. */
}

/**
 * @brief 获取大页尺寸的 2 为底对数
 *
 * @return 大页大小的 log2 值；当前未实现大页支持，固定返回 PAGE_SHIFT
 *         （即 4KiB 普通页）
 */
uint32_t arch_cpu_addr_space_huge_page_log2size(void)
{
    /* FIXME: huge_page support will be added in-future */
    return PAGE_SHIFT;
}

/* mmu inline asm routines */
/**
 * @brief 在宿主地址空间建立一条 4KiB 页映射
 *
 * 依据 memory_flags 组装页表项：物理页帧号、存在位置 1，默认同时具备
 * 读/写权限；未置 VMM_MEMORY_CACHEABLE 时设置禁缓存位，未置
 * VMM_MEMORY_WRITEABLE 时清除可写位（转为只读）。
 *
 * @param page_va 待映射的宿主虚拟地址
 * @param page_sz 映射长度，必须等于 PAGE_SIZE（4KiB）
 * @param page_pa 映射到的宿主物理地址
 * @param memory_flags 内存属性标志（VMM_MEMORY_CACHEABLE、
 *                     VMM_MEMORY_WRITEABLE 等）
 * @return 成功返回 mmu_map_page 的结果（VMM_OK）；page_sz 不为 4KiB
 *         时返回 VMM_ERR_INVALID；页表建立失败时返回其错误码
 */
int arch_cpu_addr_space_map(virtual_addr_t page_va, virtual_size_t page_sz, physical_addr_t page_pa, uint32_t memory_flags)
{
    union page pg;

    if (page_sz != PAGE_SIZE) {
        return VMM_ERR_INVALID;
    }

    /* FIXME: more specific page attributes */
    pg._val         = 0x0;
    pg.bits.paddr   = (page_pa >> PAGE_SHIFT);
    pg.bits.present = 1;
    pg.bits.rw      = 1;

    if (!(memory_flags & VMM_MEMORY_CACHEABLE)) {
        pg.bits.cache_disable = 1;
    }

    if (!(memory_flags & VMM_MEMORY_WRITEABLE)) {
        pg.bits.rw = 0;
    }

    return mmu_map_page(&host_page_table_ctl, host_page_table_ctl.base_page_table, page_va, &pg);
}

/**
 * @brief 解除宿主地址空间中某个虚拟地址页的映射
 *
 * @param page_va 待解除映射的宿主虚拟地址
 * @return 成功返回 VMM_OK；页表缺失或底层 mmu_unmap_page 失败时
 *         返回其错误码
 */
int arch_cpu_addr_space_unmap(virtual_addr_t page_va)
{
    return mmu_unmap_page(&host_page_table_ctl, host_page_table_ctl.base_page_table, page_va);
}

/**
 * @brief 将宿主虚拟地址转换为其映射的宿主物理地址
 *
 * 查询宿主页表得到页表项后，以页帧号左移 PAGE_SHIFT 作为页基址，
 * 再并入原虚拟地址的页内偏移。
 *
 * @param va 待转换的宿主虚拟地址
 * @param pa 输出：转换得到的物理地址，仅在查询成功时写入
 * @return 成功返回 VMM_OK；页表查询失败时返回 mmu_get_page 的错误码
 */
int arch_cpu_addr_space_virtualAddr_to_physicalAddr(virtual_addr_t va, physical_addr_t *pa)
{
    int        rc;
    union page pg;
    uint64_t   fpa;

    rc = mmu_get_page(&host_page_table_ctl, host_page_table_ctl.base_page_table, va, &pg);

    if (rc) {
        return rc;
    }

    fpa = (pg.bits.paddr << PAGE_SHIFT);
    fpa |= va & ~PAGE_MASK;

    *pa = fpa;

    return VMM_OK;
}

/**
 * @brief 获取宿主虚拟地址池的起始地址
 *
 * @return 虚拟地址池起始地址，即 hypervisor 代码的虚拟起始地址
 */
virtual_addr_t __init arch_cpu_addr_space_virtual_address_pool_start(void)
{
    return arch_code_vaddr_start();
}

/**
 * @brief 估算宿主虚拟地址池所需的大小
 *
 * @param total_ram 宿主可用物理内存总量（当前未使用，池大小不随内存
 *                  规模变化）
 * @return 固定的虚拟地址池大小 CONFIG_VIRTUAL_ADDR_POOL_SIZE_MB（MiB
 *         换算为字节）
 */
virtual_size_t __init arch_cpu_addr_space_virtual_address_pool_estimate_size(physical_size_t total_ram)
{
    return CONFIG_VIRTUAL_ADDR_POOL_SIZE_MB << 20;
}

/**
 * @brief 主核初始化宿主地址空间（页表控制块与保留区映射）
 *
 * @param core_resv_pa 输出：核心保留区物理地址，由代码段物理结束地址推导
 *                     并页对齐（入参原值被覆盖）
 * @param core_resv_va 输出：核心保留区虚拟地址，由代码段虚拟结束地址推导
 *                     并页对齐（入参原值被覆盖）
 * @param core_resv_sz 输入/输出：核心保留区大小，按页向上取整后回写
 * @param arch_resv_pa 输出：架构保留区（页表池）物理地址，紧跟核心保留区
 * @param arch_resv_va 输出：架构保留区虚拟地址
 * @param arch_resv_sz 输出：架构保留区大小，即页表池
 *                     HOST_PAGE_TABLE_MAX_TABLE_SIZE 的字节数
 * @return 成功返回 VMM_OK；映射保留区过程中 mmu_map_page 失败时
 *         返回其错误码
 *
 * @details 依次完成：补齐引导页表各级链接；将核心保留区、架构保留区的
 *          地址与大小按页对齐并回传给宿主地址空间管理者；清零并初始化
 *          host_page_table_ctl 的页表池（预分配 HOST_PAGE_TABLE_MAX_TABLE_COUNT
 *          张页表并入空闲链表）；手工登记 __pml4/__pgdp/__pgdi/__pgti
 *          四级引导页表为控制块的根表与各级子表，统计其中已存在的表项；
 *          最后以可读可写、可缓存属性逐页映射全部保留区，映射成功后
 *          再清零尚未使用的翻译表。
 */
int __init arch_cpu_addr_space_primary_init(
    physical_addr_t *core_resv_pa, virtual_addr_t *core_resv_va, virtual_size_t *core_resv_sz, physical_addr_t *arch_resv_pa,
    virtual_addr_t *arch_resv_va, virtual_size_t *arch_resv_sz)
{
    int                i;
    int                t;
    int                rc = VMM_ERR_FAIL;
    virtual_addr_t     va;
    virtual_addr_t     resv_va = *core_resv_va;
    virtual_size_t     size;
    virtual_size_t     resv_sz = *core_resv_sz;
    physical_addr_t    pa;
    physical_addr_t    resv_pa = *core_resv_pa;
    union page        *pg;
    union page         hyppg;
    struct page_table *page_table;

    /*
     * Boot code didn't populate all the entries in the
     * page tables. Initialize all of them now so that
     * later we only have to handle PTE mappings. This
     * means that the code can map uptil PTEs for all
     * code and virtual_address_pool addresses.
     */
    arch_preinit_pgtable_entries();

    /* Check & setup core reserved space and update the
     * core_resv_pa, core_resv_va, and core_resv_sz parameters
     * to inform host addr_space about correct placement of the
     * core reserved space.
     */
    pa      = arch_code_paddr_start();
    va      = arch_code_vaddr_start();
    size    = arch_code_size();
    resv_va = va + size;
    resv_pa = pa + size;

    if (resv_va & (PAGE_SIZE - 1)) {
        resv_va += PAGE_SIZE - (resv_va & (PAGE_SIZE - 1));
    }

    if (resv_pa & (PAGE_SIZE - 1)) {
        resv_pa += PAGE_SIZE - (resv_pa & (PAGE_SIZE - 1));
    }

    if (resv_sz & (PAGE_SIZE - 1)) {
        resv_sz += PAGE_SIZE - (resv_sz & (PAGE_SIZE - 1));
    }

    *core_resv_pa = resv_pa;
    *core_resv_va = resv_va;
    *core_resv_sz = resv_sz;

    /* Initialize MMU control and allocate arch reserved space and
     * update the *arch_resv_pa, *arch_resv_va, and *arch_resv_sz
     * parameters to inform host addr_space about the arch reserved space.
     */
    memset(&host_page_table_ctl, 0, sizeof(host_page_table_ctl));
    memset(host_page_table_array, 0, sizeof(host_page_table_array));
    host_page_table_ctl.page_table_array     = &host_page_table_array[0];
    host_page_table_ctl.page_table_max_size  = HOST_PAGE_TABLE_MAX_TABLE_SIZE;
    host_page_table_ctl.page_table_max_count = HOST_PAGE_TABLE_MAX_TABLE_COUNT;
    *arch_resv_va                            = (resv_va + resv_sz);
    *arch_resv_pa                            = (resv_pa + resv_sz);
    *arch_resv_sz                            = resv_sz;
    host_page_table_ctl.page_table_base_va   = resv_va + resv_sz;
    host_page_table_ctl.page_table_base_pa   = resv_pa + resv_sz;
    resv_sz += PAGE_TABLE_SIZE * HOST_PAGE_TABLE_MAX_TABLE_COUNT;
    *arch_resv_sz = resv_sz - *arch_resv_sz;
    INIT_SPIN_LOCK(&host_page_table_ctl.alloc_lock);
    host_page_table_ctl.page_table_alloc_count = 0x0;
    INIT_LIST_HEAD(&host_page_table_ctl.free_page_table_list);

    for (i = 0; i < HOST_PAGE_TABLE_MAX_TABLE_COUNT; i++) {
        page_table = &host_page_table_ctl.page_table_array[i];
        memset(page_table, 0, sizeof(struct page_table));
        page_table->table_phy_addr = host_page_table_ctl.page_table_base_pa + i * PAGE_TABLE_SIZE;
        INIT_SPIN_LOCK(&page_table->table_lock);
        page_table->table_va = host_page_table_ctl.page_table_base_va + i * PAGE_TABLE_SIZE;
        INIT_LIST_HEAD(&page_table->head);
        INIT_LIST_HEAD(&page_table->child_list);
        list_add_tail(&page_table->head, &host_page_table_ctl.free_page_table_list);
    }

    /* Handcraft bootstrap pml4 */
    page_table = &host_page_table_ctl.page_table_pml4;
    memset(page_table, 0, sizeof(struct page_table));
    page_table->level          = 0;
    page_table->stage          = 0;
    page_table->parent         = NULL;
    page_table->map_ia         = 0;
    page_table->table_phy_addr = (virtual_addr_t)__pml4 - arch_code_vaddr_start() + arch_code_paddr_start();
    INIT_SPIN_LOCK(&page_table->table_lock);
    page_table->table_va = (virtual_addr_t)__pml4;
    INIT_LIST_HEAD(&page_table->head);
    INIT_LIST_HEAD(&page_table->child_list);
    host_page_table_ctl.page_table_alloc_count++;

    for (t = 0; t < PAGE_TABLE_ENTCNT; t++) {
        pg = &((union page *)page_table->table_va)[t];

        if (pg->bits.present) {
            page_table->pte_count++;
        }
    }

    /* Handcraft bootstrap pgdp */
    page_table = &host_page_table_ctl.page_table_pgdp;
    memset(page_table, 0, sizeof(struct page_table));
    page_table->level          = 1;
    page_table->stage          = 0;
    page_table->parent         = &host_page_table_ctl.page_table_pml4;
    page_table->map_ia         = arch_code_vaddr_start() & mmu_level_map_mask(0);
    page_table->table_phy_addr = (virtual_addr_t)__pgdp - arch_code_vaddr_start() + arch_code_paddr_start();
    INIT_SPIN_LOCK(&page_table->table_lock);
    page_table->table_va = (virtual_addr_t)__pgdp;
    INIT_LIST_HEAD(&page_table->head);
    INIT_LIST_HEAD(&page_table->child_list);
    host_page_table_ctl.page_table_alloc_count++;

    for (t = 0; t < PAGE_TABLE_ENTCNT; t++) {
        pg = &((union page *)page_table->table_va)[t];

        if (pg->bits.present) {
            page_table->pte_count++;
        }
    }

    list_add_tail(&page_table->head, &host_page_table_ctl.page_table_pml4.child_list);
    host_page_table_ctl.page_table_pml4.child_count++;

    /* Handcraft bootstrap pgdi */
    page_table = &host_page_table_ctl.page_table_pgdi;
    memset(page_table, 0, sizeof(struct page_table));
    page_table->level          = 2;
    page_table->stage          = 0;
    page_table->parent         = &host_page_table_ctl.page_table_pgdp;
    page_table->map_ia         = arch_code_vaddr_start() & mmu_level_map_mask(1);
    page_table->table_phy_addr = (virtual_addr_t)__pgdi - arch_code_vaddr_start() + arch_code_paddr_start();
    INIT_SPIN_LOCK(&page_table->table_lock);
    page_table->table_va = (virtual_addr_t)__pgdi;
    INIT_LIST_HEAD(&page_table->head);
    INIT_LIST_HEAD(&page_table->child_list);
    host_page_table_ctl.page_table_alloc_count++;

    for (t = 0; t < PAGE_TABLE_ENTCNT; t++) {
        pg = &((union page *)page_table->table_va)[t];

        if (pg->bits.present) {
            page_table->pte_count++;
        }
    }

    list_add_tail(&page_table->head, &host_page_table_ctl.page_table_pgdp.child_list);
    host_page_table_ctl.page_table_pgdp.child_count++;

    /* Handcraft bootstrap pgti */
    page_table = &host_page_table_ctl.page_table_pgti;
    memset(page_table, 0, sizeof(struct page_table));
    page_table->level          = 3;
    page_table->stage          = 0;
    page_table->parent         = &host_page_table_ctl.page_table_pgdi;
    page_table->map_ia         = arch_code_vaddr_start() & mmu_level_map_mask(2);
    page_table->table_phy_addr = (virtual_addr_t)__pgti - arch_code_vaddr_start() + arch_code_paddr_start();
    INIT_SPIN_LOCK(&page_table->table_lock);
    page_table->table_va = (virtual_addr_t)__pgti;
    INIT_LIST_HEAD(&page_table->head);
    INIT_LIST_HEAD(&page_table->child_list);
    host_page_table_ctl.page_table_alloc_count++;

    for (t = 0; t < PAGE_TABLE_ENTCNT; t++) {
        pg = &((union page *)page_table->table_va)[t];

        if (pg->bits.present) {
            page_table->pte_count++;
        }
    }

    list_add_tail(&page_table->head, &host_page_table_ctl.page_table_pgdi.child_list);
    host_page_table_ctl.page_table_pgdi.child_count++;

    /* Point hypervisor table to bootstrap pml4 */
    host_page_table_ctl.base_page_table = &host_page_table_ctl.page_table_pml4;

    /* Map reserved space (core reserved + arch reserved)
     * We have kept our page table pool in reserved area pages
     * as cacheable and write-back. We will clean data cache every
     * time we modify a page table (or translation table) entry.
     */
    pa                                  = resv_pa;
    va                                  = resv_va;
    size                                = resv_sz;

    while (size) {
        /* FIXME: more specific page attributes */
        hyppg._val         = 0x0;
        hyppg.bits.paddr   = (pa >> PAGE_SHIFT);
        hyppg.bits.present = 1;
        hyppg.bits.rw      = 1;

        if ((rc = mmu_map_page(&host_page_table_ctl, host_page_table_ctl.base_page_table, va, &hyppg))) {
            goto mmu_init_error;
        }

        size -= PAGE_SIZE;
        pa += PAGE_SIZE;
        va += PAGE_SIZE;
    }

    /* Clear memory of free translation tables. This cannot be done before
     * we map reserved space (core reserved + arch reserved).
     */
    list_for_each_entry(page_table, &host_page_table_ctl.free_page_table_list, head)
    {
        memset((void *)page_table->table_va, 0, PAGE_TABLE_SIZE);
    }

    return VMM_OK;

mmu_init_error:
    return rc;
}

/**
 * @brief 从核初始化宿主地址空间
 *
 * 从核复用主核建立的页表控制块，当前无需额外操作。
 *
 * @return 固定返回 VMM_OK
 */
int __cpuinit arch_cpu_addr_space_secondary_init(void)
{
    /* FIXME: For now nothing to do here. */
    return VMM_OK;
}
