/**
 * Copyright (c) 2012 Anup Patel.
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
 * @file mmu_lpae_entry_ttbl.c
 * @author Anup Patel (anup@brainfault.org)
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Initial translation table setup at reset time
 */

#include <arch_io.h>
#include <generic_device_tree.h>
#include <generic_mmu.h>
#include <libs/libfdt.h>
#include <vmm_types.h>

struct mmu_lpae_entry_ctrl {
    uint32_t       ttable_count;
    uint64_t      *next_ttbl;
    virtual_addr_t ttable_base;
};

#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
extern uint8_t default_terminal_early_base[];
#endif

#define PAGE_TABLE_ROOT_SIZE   (1UL << ARCH_MMU_STAGE1_ROOT_SIZE_ORDER)
#define PAGE_TABLE_ROOT_ENTCNT (PAGE_TABLE_ROOT_SIZE / sizeof(arch_pte_t))

#define PAGE_TABLE_COUNT       ARCH_MMU_STAGE1_NONROOT_INITIAL_COUNT
#define PAGE_TABLE_SIZE        (1UL << ARCH_MMU_STAGE1_NONROOT_SIZE_ORDER)
#define PAGE_TABLE_SIZE_SHIFT  ARCH_MMU_STAGE1_NONROOT_SIZE_ORDER
#define PAGE_TABLE_ENTCNT      (PAGE_TABLE_SIZE / sizeof(arch_pte_t))

/**
 * @brief 在早期启动阶段建立一段虚拟地址到物理地址的页表映射
 *
 * @details 把 map_start/map_end/pa_start 按 4KB 页对齐后逐页填写 LPAE 三级页表：
 *          L1 项有效时复用已有 L2 表，否则从非根页表池取一张清零后挂上；L2 到 L3
 *          同理；L3 项已有效则保持原映射不覆盖，否则按 aindex 属性、可写标志、
 *          内层可共享与 Non-secure 标志生成表项。页表池用尽（达到
 *          PAGE_TABLE_COUNT）时原地死循环。
 *
 * @param[in,out] lpae_entry 页表控制块，记录根表基址、下一张空闲表与已用表数
 * @param[in] map_start 映射虚拟地址区间起点（含）
 * @param[in] map_end 映射虚拟地址区间终点（不含）
 * @param[in] pa_start 区间起点对应的物理地址
 * @param[in] aindex 页表项内存属性索引（如 AINDEX_NORMAL_WB、AINDEX_DEVICE_nGnRE）
 * @param[in] writeable TRUE 表示映射为可读写，FALSE 表示只读
 *
 * @note 页表池耗尽时以空循环挂死且无任何输出，属代码现状，本批仅登记不改。
 */
void __attribute__((section(".entry"))) __setup_initial_ttbl(
    struct mmu_lpae_entry_ctrl *lpae_entry, virtual_addr_t map_start, virtual_addr_t map_end, virtual_addr_t pa_start, uint32_t aindex,
    bool writeable)
{
    uint32_t       i, index;
    uint64_t      *ttbl;
    virtual_addr_t page_addr;

    /* align start addresses */
    map_start &= TTBL_L3_MAP_MASK;
    pa_start &= TTBL_L3_MAP_MASK;

    page_addr = map_start;

    while (page_addr < map_end) {
        /* Setup level1 table */
        ttbl  = (uint64_t *)lpae_entry->ttable_base;
        index = (page_addr & TTBL_L1_INDEX_MASK) >> TTBL_L1_INDEX_SHIFT;

        if (ttbl[index] & TTBL_VALID_MASK) {
            /* Find level2 table */
            ttbl = (uint64_t *)(uint64_t)(ttbl[index] & TTBL_OUTADDR_MASK);
        } else {
            /* Allocate new level2 table */
            if (lpae_entry->ttable_count == PAGE_TABLE_COUNT) {
                for (;;) {
                    /* No initial table available */
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                lpae_entry->next_ttbl[i] = 0x0ULL;
            }

            lpae_entry->ttable_count++;
            ttbl[index] |= (((virtual_addr_t)lpae_entry->next_ttbl) & TTBL_OUTADDR_MASK);
            ttbl[index] |= (TTBL_TABLE_MASK | TTBL_VALID_MASK);
            ttbl = lpae_entry->next_ttbl;
            lpae_entry->next_ttbl += PAGE_TABLE_ENTCNT;
        }

        /* Setup level2 table */
        index = (page_addr & TTBL_L2_INDEX_MASK) >> TTBL_L2_INDEX_SHIFT;

        if (ttbl[index] & TTBL_VALID_MASK) {
            /* Find level3 table */
            ttbl = (uint64_t *)(uint64_t)(ttbl[index] & TTBL_OUTADDR_MASK);
        } else {
            /* Allocate new level3 table */
            if (lpae_entry->ttable_count == PAGE_TABLE_COUNT) {
                for (;;) {
                    /* No initial table available */
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                lpae_entry->next_ttbl[i] = 0x0ULL;
            }

            lpae_entry->ttable_count++;
            ttbl[index] |= (((virtual_addr_t)lpae_entry->next_ttbl) & TTBL_OUTADDR_MASK);
            ttbl[index] |= (TTBL_TABLE_MASK | TTBL_VALID_MASK);
            ttbl = lpae_entry->next_ttbl;
            lpae_entry->next_ttbl += PAGE_TABLE_ENTCNT;
        }

        /* Setup level3 table */
        index = (page_addr & TTBL_L3_INDEX_MASK) >> TTBL_L3_INDEX_SHIFT;

        if (!(ttbl[index] & TTBL_VALID_MASK)) {
            /* Update level3 table */
            ttbl[index] = (((page_addr - map_start) + pa_start) & TTBL_OUTADDR_MASK);
            ttbl[index] |= TTBL_STAGE1_LOWER_AF_MASK;
            ttbl[index] |= (writeable) ? (TTBL_AP_SRW_U << TTBL_STAGE1_LOWER_AP_SHIFT) : (TTBL_AP_SR_U << TTBL_STAGE1_LOWER_AP_SHIFT);
            ttbl[index] |= (aindex << TTBL_STAGE1_LOWER_AINDEX_SHIFT) & TTBL_STAGE1_LOWER_AINDEX_MASK;
            ttbl[index] |= TTBL_STAGE1_LOWER_NS_MASK;
            ttbl[index] |= (TTBL_SH_INNER_SHAREABLE << TTBL_STAGE1_LOWER_SH_SHIFT);
            ttbl[index] |= (TTBL_TABLE_MASK | TTBL_VALID_MASK);
        }

        /* Point to next page */
        page_addr += TTBL_L3_BLOCK_SIZE;
    }
}

/* Note: This functions must be called with MMU disabled from
 * primary CPU only.
 * Note: This functions cannot refer to any global variable &
 * functions to ensure that it can execute from anywhere.
 */
#define to_load_pa(va)                                                                                                                               \
    ({                                                                                                                                               \
        virtual_addr_t _tva = (va);                                                                                                                  \
        if (exec_start <= _tva && _tva < exec_end) {                                                                                                 \
            _tva = _tva - exec_start + load_start;                                                                                                   \
        }                                                                                                                                            \
        _tva;                                                                                                                                        \
    })
#define to_exec_va(va)                                                                                                                               \
    ({                                                                                                                                               \
        virtual_addr_t _tva = (va);                                                                                                                  \
        if (load_start <= _tva && _tva < load_end) {                                                                                                 \
            _tva = _tva - load_start + exec_start;                                                                                                   \
        }                                                                                                                                            \
        _tva;                                                                                                                                        \
    })

#define SECTION_START(SECTION)      _##SECTION##_start
#define SECTION_END(SECTION)        _##SECTION##_end

#define SECTION_ADDR_START(SECTION) (virtual_addr_t) & SECTION_START(SECTION)
#define SECTION_ADDR_END(SECTION)   (virtual_addr_t) & SECTION_END(SECTION)

#define DECLARE_SECTION(SECTION)                                                                                                                     \
    extern virtual_addr_t SECTION_START(SECTION);                                                                                                    \
    extern virtual_addr_t SECTION_END(SECTION)

DECLARE_SECTION(text);
DECLARE_SECTION(init_text);
DECLARE_SECTION(cpuinit);
DECLARE_SECTION(spinlock);
DECLARE_SECTION(rodata);

#define SETUP_RO_SECTION(ENTRY, SECTION)                                                                                                             \
    __setup_initial_ttbl(                                                                                                                            \
        &(ENTRY), to_exec_va(SECTION_ADDR_START(SECTION)), to_exec_va(SECTION_ADDR_END(SECTION)), to_load_pa(SECTION_ADDR_START(SECTION)),           \
        AINDEX_NORMAL_WB, FALSE)

/**
 * @brief 读取设备树 Blob 的总长度
 *
 * @details 先检查首字的 FDT magic，不匹配时原地死循环（此时尚无可用控制台）；
 *          校验通过后返回头部第二个 32 位字段（totalsize）。
 *
 * @param[in] dtb_start 设备树 Blob 的物理起始地址
 *
 * @return 设备树 Blob 的总字节数
 *
 * @note magic 校验失败即以空循环挂死，属代码现状，本批仅登记不改。
 */
virtual_size_t __attribute__((section(".entry"))) _fdt_size(virtual_addr_t dtb_start)
{
    uint32_t *src = (uint32_t *)dtb_start;

    if (rev32(src[0]) != FDT_MAGIC) {
        for (;;) {
            /* Hang !!! */
        }
    }

    return rev32(src[1]);
}

/**
 * @brief 复位时建立最初的恒等/重定位页表并保存设备树地址
 *
 * @details 以物理地址访问根页表与页表池：先失效对应 cache 范围并清零根表；随后
 *          按需映射早期调试串口（CONFIG_ARCH_GENERIC_DEFTERM_EARLY）、text、
 *          init_text、cpuinit、spinlock、rodata 等只读段，再映射镜像其余部分，
 *          最后定位 DTB：由 exec_start 减去 FDT 总长度算出设备树虚拟基址，把
 *          device_tree_phys_base、device_tree_virt_base、device_tree_virt_size、
 *          device_tree_virt 写入全局变量（以物理地址访问），并为 DTB 建立映射。
 *
 * @param[in] load_start 镜像加载（物理）地址起点
 * @param[in] load_end 镜像加载（物理）地址终点
 * @param[in] exec_start 镜像执行的虚拟地址起点
 * @param[in] dtb_start 设备树 Blob 的物理起始地址
 *
 * @note 必须在 MMU 关闭时由主 CPU 调用，且实现中不能依赖普通全局变量与函数，
 *       属代码现状，本批仅登记不改。
 */
void __attribute__((section(".entry"))) /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









_setup_initial_ttbl(
    virtual_addr_t load_start, virtual_addr_t load_end, virtual_addr_t exec_start, virtual_addr_t dtb_start)
{
    uint32_t       i;
    uint64_t      *root_ttbl;
    virtual_addr_t exec_end = exec_start + (load_end - load_start);
#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
    virtual_addr_t default_terminal_early_va;
#endif
    virtual_addr_t            *dt_virt      = (virtual_addr_t *)to_load_pa((virtual_addr_t)&device_tree_virt);
    virtual_addr_t            *dt_virt_base = (virtual_addr_t *)to_load_pa((virtual_addr_t)&device_tree_virt_base);
    virtual_size_t            *dt_virt_size = (virtual_size_t *)to_load_pa((virtual_addr_t)&device_tree_virt_size);
    physical_addr_t           *dt_phys_base = (physical_addr_t *)to_load_pa((virtual_addr_t)&device_tree_phys_base);
    struct mmu_lpae_entry_ctrl lpae_entry   = {0, NULL, 0};

    /* Init ttable_base and next_ttbl */
    lpae_entry.ttable_base                  = to_load_pa((virtual_addr_t)&stage1_page_table_root);
    lpae_entry.next_ttbl                    = (uint64_t *)to_load_pa((virtual_addr_t)&stage1_page_table_nonroot);

    /* Invalidate stale contents of page tables in cache */
    cpu_mmu_invalidate_range(lpae_entry.ttable_base, PAGE_TABLE_ROOT_SIZE);
    cpu_mmu_invalidate_range((virtual_addr_t)lpae_entry.next_ttbl, PAGE_TABLE_COUNT * PAGE_TABLE_SIZE);

    /* Init first ttbl */
    root_ttbl = (uint64_t *)lpae_entry.ttable_base;

    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        root_ttbl[i] = 0x0ULL;
    }

#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
    /* Map UART for early default_terminal
     * Note: This is for early debug purpose
     */
    default_terminal_early_va = to_exec_va((virtual_addr_t)&default_terminal_early_base);
    __setup_initial_ttbl(
        &lpae_entry, default_terminal_early_va, default_terminal_early_va + TTBL_L3_BLOCK_SIZE,
        (virtual_addr_t)CONFIG_ARCH_GENERIC_DEFTERM_EARLY_BASE_PA, AINDEX_DEVICE_nGnRE, TRUE);
#endif

    /* Map to logical addresses which are
     * covered by read-only linker sections
     * Note: This mapping is used at runtime
     */
    SETUP_RO_SECTION(lpae_entry, text);
    SETUP_RO_SECTION(lpae_entry, init_text);
    SETUP_RO_SECTION(lpae_entry, cpuinit);
    SETUP_RO_SECTION(lpae_entry, spinlock);
    SETUP_RO_SECTION(lpae_entry, rodata);

    /* Map rest of logical addresses which are
     * not covered by read-only linker sections
     * Note: This mapping is used at runtime
     */
    __setup_initial_ttbl(&lpae_entry, exec_start, exec_end, load_start, AINDEX_NORMAL_WB, TRUE);

    /* Compute and save device_tree addresses */
    *dt_phys_base = dtb_start & TTBL_L3_MAP_MASK;
    *dt_virt_base = exec_start - _fdt_size(dtb_start);
    *dt_virt_base &= TTBL_L3_MAP_MASK;
    *dt_virt_size = exec_start - *dt_virt_base;
    *dt_virt      = *dt_virt_base + (dtb_start & (TTBL_L3_BLOCK_SIZE - 1));

    /* Map device tree */
    __setup_initial_ttbl(&lpae_entry, *dt_virt_base, *dt_virt_base + *dt_virt_size, *dt_phys_base, AINDEX_NORMAL_WB, TRUE);
}
