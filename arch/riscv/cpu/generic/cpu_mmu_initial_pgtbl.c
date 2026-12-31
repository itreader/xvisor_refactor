/**
 * Copyright (c) 2018 Anup Patel.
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
 * @file cpu_mmu_initial_pgtbl.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 启动阶段的初始页表建立
 *
 * @details 在 MMU 尚未开启、仅主 CPU 运行的早期环境中，根据加载地址与
 *          运行地址的关系构建第一阶段页表，映射只读链接段、其余代码段
 *          以及设备树，并探测硬件支持的最佳页表模式（Sv32/Sv39/Sv48/Sv57）。
 */

#include <arch_io.h>
#include <generic_device_tree.h>
#include <generic_mmu.h>
#include <libs/libfdt.h>
#include <vmm_types.h>

#include <cpu_tlb.h>
#include <riscv_csr.h>

/**
 * @brief 早期启动阶段页表构建的上下文
 */
struct cpu_mmu_entry_ctrl {
    uint64_t       num_levels;       /**< 页表层级数 */
    uint32_t       page_table_count; /**< 已分配的页表数量 */
    arch_pte_t    *next_page_table;  /**< 下一个可分配的页表位置 */
    virtual_addr_t page_table_base;  /**< 根页表基地址 */
};

#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
extern uint8_t default_terminal_early_base[];
#endif

/** @brief 根页表大小（字节） */
#define PAGE_TABLE_ROOT_SIZE     (1UL << ARCH_MMU_STAGE1_ROOT_SIZE_ORDER)
/** @brief 根页表可容纳的页表项数量 */
#define PAGE_TABLE_ROOT_ENTCNT   (PAGE_TABLE_ROOT_SIZE / sizeof(arch_pte_t))

/** @brief 非根页表的初始数量 */
#define PAGE_TABLE_INITIAL_COUNT ARCH_MMU_STAGE1_NONROOT_INITIAL_COUNT
/** @brief 单个非根页表的大小（字节） */
#define PAGE_TABLE_SIZE          (1UL << ARCH_MMU_STAGE1_NONROOT_SIZE_ORDER)
/** @brief 单个非根页表可容纳的页表项数量 */
#define PAGE_TABLE_ENTCNT        (PAGE_TABLE_SIZE / sizeof(arch_pte_t))

/**
 * @brief 在初始页表池中建立一段地址映射
 *
 * @param entry 页表构建上下文
 * @param map_start 映射的虚拟地址起始（按页对齐）
 * @param map_end 映射的虚拟地址结束（不含）
 * @param pa_start 映射对应的物理地址起始（按页对齐）
 * @param writeable 是否建立可写映射
 *
 * @details 从上下文指定的页表池中按需分配中间层级页表，并逐页填充
 *          L0 叶子页表项；页表池耗尽时永久挂起。
 */
void __attribute__((section(".entry"))) __setup_initial_page_table(
    struct cpu_mmu_entry_ctrl *entry, virtual_addr_t map_start, virtual_addr_t map_end, virtual_addr_t pa_start, bool writeable)
{
    uint32_t       i;
    uint32_t       index;
    arch_pte_t    *page_table;
    virtual_addr_t page_addr;

    /* 对齐起始地址 */
    map_start &= PAGE_TABLE_L0_MAP_MASK;
    pa_start &= PAGE_TABLE_L0_MAP_MASK;

    page_addr = map_start;

    while (page_addr < map_end) {
        page_table = (arch_pte_t *)entry->page_table_base;

        /* 建立 level4 页表 */
        if (entry->num_levels < 5) {
            goto skip_level4;
        }

#if CONFIG_64BIT
        index = (page_addr & PAGE_TABLE_L4_INDEX_MASK) >> PAGE_TABLE_L4_INDEX_SHIFT;

        if ((page_table[index] & PAGE_TABLE_PTE_VALID_MASK) != 0) {
            /* 查找 level3 页表 */
            page_table =
                (arch_pte_t *)(uint64_t)(((page_table[index] & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT);
        } else {
            /* 分配新的 level3 页表 */
            if (entry->page_table_count == PAGE_TABLE_INITIAL_COUNT) {
                /* 没有可用的初始页表，永久挂起 */
                for (;;) {
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                entry->next_page_table[i] = 0x0ULL;
            }

            entry->page_table_count++;
            page_table[index] = (virtual_addr_t)entry->next_page_table;
            page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
            page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
            page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
            page_table = entry->next_page_table;
            entry->next_page_table += PAGE_TABLE_ENTCNT;
        }

#endif
    skip_level4:

        /* 建立 level3 页表 */
        if (entry->num_levels < 4) {
            goto skip_level3;
        }

#if CONFIG_64BIT
        index = (page_addr & PAGE_TABLE_L3_INDEX_MASK) >> PAGE_TABLE_L3_INDEX_SHIFT;

        if ((page_table[index] & PAGE_TABLE_PTE_VALID_MASK) != 0) {
            /* 查找 level2 页表 */
            page_table =
                (arch_pte_t *)(uint64_t)(((page_table[index] & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT);
        } else {
            /* 分配新的 level2 页表 */
            if (entry->page_table_count == PAGE_TABLE_INITIAL_COUNT) {
                /* 没有可用的初始页表，永久挂起 */
                for (;;) {
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                entry->next_page_table[i] = 0x0ULL;
            }

            entry->page_table_count++;
            page_table[index] = (virtual_addr_t)entry->next_page_table;
            page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
            page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
            page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
            page_table = entry->next_page_table;
            entry->next_page_table += PAGE_TABLE_ENTCNT;
        }

#endif
    skip_level3:

        /* 建立 level2 页表 */
        if (entry->num_levels < 3) {
            goto skip_level2;
        }

#if CONFIG_64BIT
        index = (page_addr & PAGE_TABLE_L2_INDEX_MASK) >> PAGE_TABLE_L2_INDEX_SHIFT;

        if ((page_table[index] & PAGE_TABLE_PTE_VALID_MASK) != 0) {
            /* 查找 level1 页表 */
            page_table =
                (arch_pte_t *)(uint64_t)(((page_table[index] & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT);
        } else {
            /* 分配新的 level1 页表 */
            if (entry->page_table_count == PAGE_TABLE_INITIAL_COUNT) {
                /* 没有可用的初始页表，永久挂起 */
                for (;;) {
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                entry->next_page_table[i] = 0x0ULL;
            }

            entry->page_table_count++;
            page_table[index] = (virtual_addr_t)entry->next_page_table;
            page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
            page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
            page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
            page_table = entry->next_page_table;
            entry->next_page_table += PAGE_TABLE_ENTCNT;
        }

#endif
    skip_level2:

        /* 建立 level1 页表 */
        if (entry->num_levels < 2) {
            goto skip_level1;
        }

        index = (page_addr & PAGE_TABLE_L1_INDEX_MASK) >> PAGE_TABLE_L1_INDEX_SHIFT;

        if ((page_table[index] & PAGE_TABLE_PTE_VALID_MASK) != 0) {
            /* 查找 level0 页表 */
            page_table =
                (arch_pte_t *)(uint64_t)(((page_table[index] & PAGE_TABLE_PTE_ADDR_MASK) >> PAGE_TABLE_PTE_ADDR_SHIFT) << PAGE_TABLE_PAGE_SIZE_SHIFT);
        } else {
            /* 分配新的 level0 页表 */
            if (entry->page_table_count == PAGE_TABLE_INITIAL_COUNT) {
                /* 没有可用的初始页表，永久挂起 */
                for (;;) {
                }
            }

            for (i = 0; i < PAGE_TABLE_ENTCNT; i++) {
                entry->next_page_table[i] = 0x0ULL;
            }

            entry->page_table_count++;
            page_table[index] = (virtual_addr_t)entry->next_page_table;
            page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
            page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
            page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
            page_table = entry->next_page_table;
            entry->next_page_table += PAGE_TABLE_ENTCNT;
        }

    skip_level1:

        /* 建立 level0 页表 */
        index = (page_addr & PAGE_TABLE_L0_INDEX_MASK) >> PAGE_TABLE_L0_INDEX_SHIFT;

        if (!(page_table[index] & PAGE_TABLE_PTE_VALID_MASK)) {
            /* 更新 level0 页表 */
            page_table[index] = (page_addr - map_start) + pa_start;
            page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
            page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
            page_table[index] |= PAGE_TABLE_PTE_ACCESSED_MASK;
            page_table[index] |= PAGE_TABLE_PTE_DIRTY_MASK;
            page_table[index] |= PAGE_TABLE_PTE_EXECUTE_MASK;
            page_table[index] |= (writeable) ? PAGE_TABLE_PTE_WRITE_MASK : 0;
            page_table[index] |= PAGE_TABLE_PTE_READ_MASK;
            page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
        }

        /* 指向下一页 */
        page_addr += PAGE_TABLE_L0_BLOCK_SIZE;
    }
}

/* 注意：这些函数必须在 MMU 关闭时仅由主 CPU 调用。
 * 注意：这些函数不能引用任何全局变量和函数，
 *       以保证可以在任意位置执行。
 */
/**
 * @brief 将执行地址转换为加载地址
 *
 * @param va 待转换的地址
 * @return 若地址位于执行区间则返回对应的加载地址，否则原样返回
 */
#define to_load_pa(va)                                                                                                                               \
    ({                                                                                                                                               \
        virtual_addr_t _tva = (va);                                                                                                                  \
        if (exec_start <= _tva && _tva < exec_end) {                                                                                                 \
            _tva = _tva - exec_start + load_start;                                                                                                   \
        }                                                                                                                                            \
        _tva;                                                                                                                                        \
    })
/**
 * @brief 将加载地址转换为执行地址
 *
 * @param va 待转换的地址
 * @return 若地址位于加载区间则返回对应的执行地址，否则原样返回
 */
#define to_exec_va(va)                                                                                                                               \
    ({                                                                                                                                               \
        virtual_addr_t _tva = (va);                                                                                                                  \
        if (load_start <= _tva && _tva < load_end) {                                                                                                 \
            _tva = _tva - load_start + exec_start;                                                                                                   \
        }                                                                                                                                            \
        _tva;                                                                                                                                        \
    })

/** @brief 拼接段起始符号名 */
#define SECTION_START(SECTION)      _##SECTION##_start
/** @brief 拼接段结束符号名 */
#define SECTION_END(SECTION)        _##SECTION##_end

/** @brief 获取段起始地址 */
#define SECTION_ADDR_START(SECTION) (virtual_addr_t) & SECTION_START(SECTION)
/** @brief 获取段结束地址 */
#define SECTION_ADDR_END(SECTION)   (virtual_addr_t) & SECTION_END(SECTION)

/** @brief 声明指定段的起始与结束符号 */
#define DECLARE_SECTION(SECTION)                                                                                                                     \
    extern virtual_addr_t SECTION_START(SECTION);                                                                                                    \
    extern virtual_addr_t SECTION_END(SECTION)

DECLARE_SECTION(text);
DECLARE_SECTION(init_text);
DECLARE_SECTION(cpuinit);
DECLARE_SECTION(spinlock);
DECLARE_SECTION(rodata);

/** @brief 为指定只读段建立初始映射 */
#define SETUP_RO_SECTION(ENTRY, SECTION)                                                                                                             \
    __setup_initial_page_table(                                                                                                                      \
        &(ENTRY), to_exec_va(SECTION_ADDR_START(SECTION)), to_exec_va(SECTION_ADDR_END(SECTION)), to_load_pa(SECTION_ADDR_START(SECTION)), FALSE)

/**
 * @brief 探测硬件支持的最佳第一阶段页表模式
 *
 * @param load_start 加载地址起始（用于建立临时映射）
 * @param load_end 加载地址结束（当前未使用）
 * @param exec_start 执行地址起始（当前未使用）
 * @param exec_end 执行地址结束（当前未使用）
 *
 * @details 依次尝试以 Sv57、Sv48 模式建立临时根页表并写入 satp，
 *          通过回读 satp 判断硬件是否接受该模式，据此选择可用的
 *          最高模式，最后清理临时页表并关闭 MMU；32 位构建为空实现。
 */
void __attribute__((section(".entry"))) __detect_page_table_mode(
    virtual_addr_t load_start, virtual_addr_t load_end, virtual_addr_t exec_start, virtual_addr_t exec_end)
{
#ifdef CONFIG_64BIT
    uint32_t    i;
    uint32_t    index;
    uint64_t    satp;
    arch_pte_t *page_table = (arch_pte_t *)to_load_pa((virtual_addr_t)&stage1_page_table_root);

    /* 清空页表内存 */
    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        page_table[i] = 0x0ULL;
    }

    /* 尝试 Sv57 模式 */
    index             = (load_start & PAGE_TABLE_L4_INDEX_MASK) >> PAGE_TABLE_L4_INDEX_SHIFT;
    page_table[index] = load_start & PAGE_TABLE_L4_MAP_MASK;
    page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
    page_table[index] |= PAGE_TABLE_PTE_ACCESSED_MASK;
    page_table[index] |= PAGE_TABLE_PTE_DIRTY_MASK;
    page_table[index] |= PAGE_TABLE_PTE_EXECUTE_MASK;
    page_table[index] |= PAGE_TABLE_PTE_WRITE_MASK;
    page_table[index] |= PAGE_TABLE_PTE_READ_MASK;
    page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
    satp = (uint64_t)page_table >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    satp |= SATP_MODE_SV57 << SATP_MODE_SHIFT;
    __sfence_vma_all();
    csr_write(CSR_SATP, satp);

    if ((csr_read(CSR_SATP) >> SATP_MODE_SHIFT) == SATP_MODE_SV57) {
        riscv_stage1_mode = SATP_MODE_SV57;
        goto skip_sv48_test;
    }

    /* 清理并关闭 MMU */
    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        page_table[i] = 0x0ULL;
    }

    csr_write(CSR_SATP, 0);
    __sfence_vma_all();

    /* 清空页表内存 */
    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        page_table[i] = 0x0ULL;
    }

    /* 尝试 Sv48 模式 */
    index             = (load_start & PAGE_TABLE_L3_INDEX_MASK) >> PAGE_TABLE_L3_INDEX_SHIFT;
    page_table[index] = load_start & PAGE_TABLE_L3_MAP_MASK;
    page_table[index] = page_table[index] >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    page_table[index] = page_table[index] << PAGE_TABLE_PTE_ADDR_SHIFT;
    page_table[index] |= PAGE_TABLE_PTE_ACCESSED_MASK;
    page_table[index] |= PAGE_TABLE_PTE_DIRTY_MASK;
    page_table[index] |= PAGE_TABLE_PTE_EXECUTE_MASK;
    page_table[index] |= PAGE_TABLE_PTE_WRITE_MASK;
    page_table[index] |= PAGE_TABLE_PTE_READ_MASK;
    page_table[index] |= PAGE_TABLE_PTE_VALID_MASK;
    satp = (uint64_t)page_table >> PAGE_TABLE_PAGE_SIZE_SHIFT;
    satp |= SATP_MODE_SV48 << SATP_MODE_SHIFT;
    __sfence_vma_all();
    csr_write(CSR_SATP, satp);

    if ((csr_read(CSR_SATP) >> SATP_MODE_SHIFT) == SATP_MODE_SV48) {
        riscv_stage1_mode = SATP_MODE_SV48;
    }

skip_sv48_test:

    /* 关闭 MMU 并清理 */
    csr_write(CSR_SATP, 0);
    __sfence_vma_all();
    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        page_table[i] = 0x0ULL;
    }
#endif
}

/**
 * @brief 获取设备树二进制（DTB）的总长度
 *
 * @param dtb_start 设备树起始地址
 * @return 设备树总长度（字节）
 *
 * @details 若设备树魔数非法则永久挂起。
 */
virtual_size_t __attribute__((section(".entry"))) _fdt_size(virtual_addr_t dtb_start)
{
    uint32_t *src = (uint32_t *)dtb_start;

    if (rev32(src[0]) != FDT_MAGIC) {
        /* 设备树魔数非法，永久挂起 */
        for (;;) {
        }
    }

    return rev32(src[1]);
}

/**
 * @brief 建立启动阶段使用的初始页表
 *
 * @param load_start 镜像加载地址起始
 * @param load_end 镜像加载地址结束
 * @param exec_start 镜像执行地址起始
 * @param dtb_start 设备树二进制起始地址
 *
 * @details 先探测页表模式并清空根页表，然后依次映射早期调试终端（可选）、
 *          只读链接段、其余代码段以及设备树，并计算设备树的虚拟地址
 *          与物理地址信息供后续使用。
 */
void __attribute__((section(".entry"))) /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









_setup_initial_page_table(
    virtual_addr_t load_start, virtual_addr_t load_end, virtual_addr_t exec_start, virtual_addr_t dtb_start)
{
    uint32_t       i;
    arch_pte_t    *root_page_table;
    virtual_addr_t exec_end = exec_start + (load_end - load_start);
#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
    virtual_addr_t default_terminal_early_va;
#endif
    virtual_addr_t           *dt_virt      = (virtual_addr_t *)to_load_pa((virtual_addr_t)&device_tree_virt);
    virtual_addr_t           *dt_virt_base = (virtual_addr_t *)to_load_pa((virtual_addr_t)&device_tree_virt_base);
    virtual_size_t           *dt_virt_size = (virtual_size_t *)to_load_pa((virtual_addr_t)&device_tree_virt_size);
    physical_addr_t          *dt_phys_base = (physical_addr_t *)to_load_pa((virtual_addr_t)&device_tree_phys_base);
    struct cpu_mmu_entry_ctrl entry        = {0, 0, NULL, 0};

    /* 探测最佳页表模式 */
    __detect_page_table_mode(load_start, load_end, exec_start, exec_end);

    /* 页表层级数 */
    switch (riscv_stage1_mode) {
        case SATP_MODE_SV32:
            entry.num_levels = 2;
            break;

        case SATP_MODE_SV39:
            entry.num_levels = 3;
            break;

        case SATP_MODE_SV48:
            entry.num_levels = 4;
            break;

        case SATP_MODE_SV57:
            entry.num_levels = 5;
            break;

        default:
            /* 无法确定页表模式，永久挂起 */
            for (;;) {
            }
    }

    /* 初始化 page_table_base 与 next_page_table */
    entry.page_table_base = to_load_pa((virtual_addr_t)&stage1_page_table_root);
    entry.next_page_table = (arch_pte_t *)to_load_pa((virtual_addr_t)&stage1_page_table_nonroot);

    /* 初始化根页表 */
    root_page_table       = (arch_pte_t *)entry.page_table_base;

    for (i = 0; i < PAGE_TABLE_ROOT_ENTCNT; i++) {
        root_page_table[i] = 0x0ULL;
    }

#ifdef CONFIG_ARCH_GENERIC_DEFTERM_EARLY
    /* 为早期 default_terminal 映射 UART
     * 注意：仅用于早期调试目的
     */
    default_terminal_early_va = to_exec_va((virtual_addr_t)&default_terminal_early_base);
    __setup_initial_page_table(
        &entry, default_terminal_early_va, default_terminal_early_va + PAGE_TABLE_L0_BLOCK_SIZE, CONFIG_ARCH_GENERIC_DEFTERM_EARLY_BASE_PA, TRUE);
#endif

    /* 映射只读链接段覆盖的逻辑地址
     * 注意：该映射在运行时使用
     */
    SETUP_RO_SECTION(entry, text);
    SETUP_RO_SECTION(entry, init_text);
    SETUP_RO_SECTION(entry, cpuinit);
    SETUP_RO_SECTION(entry, spinlock);
    SETUP_RO_SECTION(entry, rodata);

    /* 映射未被只读链接段覆盖的其余逻辑地址
     * 注意：该映射在运行时使用
     */
    __setup_initial_page_table(&entry, exec_start, exec_end, load_start, TRUE);

    /* 计算并保存设备树地址 */
    *dt_phys_base = dtb_start & PAGE_TABLE_L0_MAP_MASK;
    *dt_virt_base = exec_start - _fdt_size(dtb_start);
    *dt_virt_base &= PAGE_TABLE_L0_MAP_MASK;
    *dt_virt_size = exec_start - *dt_virt_base;
    *dt_virt      = *dt_virt_base + (dtb_start & (PAGE_TABLE_L0_BLOCK_SIZE - 1));

    /* 映射设备树 */
    __setup_initial_page_table(&entry, *dt_virt_base, *dt_virt_base + *dt_virt_size, *dt_phys_base, TRUE);
}
