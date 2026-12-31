/**
 * Copyright (c) 2020 Anup Patel.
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
 * @file arch_mmu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V MMU 架构接口头文件
 *
 * @details 定义页表各层级的索引/块大小/映射掩码、页表项（PTE）位域，
 *          以及供通用 MMU 框架调用的页表操作接口。
 */

#ifndef __ARCH_MMU_H__
#define __ARCH_MMU_H__

#include <vmm_const.h>

/** @name 第一阶段（客户机页表）根页表与非根页表属性
 * @{
 */
#define ARCH_MMU_STAGE1_ROOT_SIZE_ORDER       12
#define ARCH_MMU_STAGE1_ROOT_ALIGN_ORDER      12

#define ARCH_MMU_STAGE1_NONROOT_INITIAL_COUNT 8

#define ARCH_MMU_STAGE1_NONROOT_SIZE_ORDER    12
#define ARCH_MMU_STAGE1_NONROOT_ALIGN_ORDER   12
/** @} */

#ifdef CONFIG_64BIT
/** @name RV64 页表各层级的索引掩码、块大小与映射掩码
 * @{
 */
/* L4 索引位 [56:48] */
#define PAGE_TABLE_L4_INDEX_MASK  0x01FF000000000000ULL
#define PAGE_TABLE_L4_INDEX_SHIFT 48
#define PAGE_TABLE_L4_BLOCK_SHIFT 48
#define PAGE_TABLE_L4_BLOCK_SIZE  0x0001000000000000ULL
#define PAGE_TABLE_L4_MAP_MASK    (~(PAGE_TABLE_L4_BLOCK_SIZE - 1))
/* L3 索引位 [47:39] */
#define PAGE_TABLE_L3_INDEX_MASK  0x0000FF8000000000ULL
#define PAGE_TABLE_L3_INDEX_SHIFT 39
#define PAGE_TABLE_L3_BLOCK_SHIFT 39
#define PAGE_TABLE_L3_BLOCK_SIZE  0x0000008000000000ULL
#define PAGE_TABLE_L3_MAP_MASK    (~(PAGE_TABLE_L3_BLOCK_SIZE - 1))
/* L2 索引位 [38:30] */
#define PAGE_TABLE_L2_INDEX_MASK  0x0000007FC0000000ULL
#define PAGE_TABLE_L2_INDEX_SHIFT 30
#define PAGE_TABLE_L2_BLOCK_SHIFT 30
#define PAGE_TABLE_L2_BLOCK_SIZE  0x0000000040000000ULL
#define PAGE_TABLE_L2_MAP_MASK    (~(PAGE_TABLE_L2_BLOCK_SIZE - 1))
/* L1 索引位 [29:21] */
#define PAGE_TABLE_L1_INDEX_MASK  0x000000003FE00000ULL
#define PAGE_TABLE_L1_INDEX_SHIFT 21
#define PAGE_TABLE_L1_BLOCK_SHIFT 21
#define PAGE_TABLE_L1_BLOCK_SIZE  0x0000000000200000ULL
#define PAGE_TABLE_L1_MAP_MASK    (~(PAGE_TABLE_L1_BLOCK_SIZE - 1))
/* L0 索引位 [20:12] */
#define PAGE_TABLE_L0_INDEX_MASK  0x00000000001FF000ULL
#define PAGE_TABLE_L0_INDEX_SHIFT 12
#define PAGE_TABLE_L0_BLOCK_SHIFT 12
#define PAGE_TABLE_L0_BLOCK_SIZE  0x0000000000001000ULL
#define PAGE_TABLE_L0_MAP_MASK    (~(PAGE_TABLE_L0_BLOCK_SIZE - 1))
/** @} */
#else
/** @name RV32 页表各层级的索引掩码、块大小与映射掩码
 * @{
 */
/* L1 索引位 [31:22] */
#define PAGE_TABLE_L1_INDEX_MASK  0xFFC00000UL
#define PAGE_TABLE_L1_INDEX_SHIFT 22
#define PAGE_TABLE_L1_BLOCK_SHIFT 22
#define PAGE_TABLE_L1_BLOCK_SIZE  0x00400000UL
#define PAGE_TABLE_L1_MAP_MASK    (~(PAGE_TABLE_L1_BLOCK_SIZE - 1))
/* L0 索引位 [21:12] */
#define PAGE_TABLE_L0_INDEX_MASK  0x003FF000UL
#define PAGE_TABLE_L0_INDEX_SHIFT 12
#define PAGE_TABLE_L0_BLOCK_SHIFT 12
#define PAGE_TABLE_L0_BLOCK_SIZE  0x00001000UL
#define PAGE_TABLE_L0_MAP_MASK    (~(PAGE_TABLE_L0_BLOCK_SIZE - 1))
/** @} */
#endif

/** @name 页表项（PTE）的位域定义
 * @{
 */
#define PAGE_TABLE_PTE_ADDR_MASK      0x003FFFFFFFFFFC00ULL
#define PAGE_TABLE_PTE_ADDR_SHIFT     10
#define PAGE_TABLE_PTE_RSW_MASK       0x0000000000000300ULL
#define PAGE_TABLE_PTE_RSW_SHIFT      8
#define PAGE_TABLE_PTE_DIRTY_MASK     0x0000000000000080ULL
#define PAGE_TABLE_PTE_DIRTY_SHIFT    7
#define PAGE_TABLE_PTE_ACCESSED_MASK  0x0000000000000040ULL
#define PAGE_TABLE_PTE_ACCESSED_SHIFT 6
#define PAGE_TABLE_PTE_GLOBAL_MASK    0x0000000000000020ULL
#define PAGE_TABLE_PTE_GLOBAL_SHIFT   5
#define PAGE_TABLE_PTE_USER_MASK      0x0000000000000010ULL
#define PAGE_TABLE_PTE_USER_SHIFT     4
#define PAGE_TABLE_PTE_EXECUTE_MASK   0x0000000000000008ULL
#define PAGE_TABLE_PTE_EXECUTE_SHIFT  3
#define PAGE_TABLE_PTE_WRITE_MASK     0x0000000000000004ULL
#define PAGE_TABLE_PTE_WRITE_SHIFT    2
#define PAGE_TABLE_PTE_READ_MASK      0x0000000000000002ULL
#define PAGE_TABLE_PTE_READ_SHIFT     1
#define PAGE_TABLE_PTE_PERM_MASK      (PAGE_TABLE_PTE_EXECUTE_MASK | PAGE_TABLE_PTE_WRITE_MASK | PAGE_TABLE_PTE_READ_MASK)
#define PAGE_TABLE_PTE_VALID_MASK     0x0000000000000001ULL
#define PAGE_TABLE_PTE_VALID_SHIFT    0
/** @} */

/** @brief 最小页大小（4KB）及其移位值 */
#define PAGE_TABLE_PAGE_SIZE          PAGE_TABLE_L0_BLOCK_SIZE
#define PAGE_TABLE_PAGE_SIZE_SHIFT    PAGE_TABLE_L0_BLOCK_SHIFT

#ifndef __ASSEMBLY__

#include <vmm_types.h>

/** @brief 当前第一阶段页表使用的分页模式（Sv32/Sv39/Sv48/Sv57） */
extern uint64_t riscv_stage1_mode;

#ifdef CONFIG_64BIT
/** @brief 页表项类型（RV64 下为 64 位） */
typedef uint64_t arch_pte_t;
#else
/** @brief 页表项类型（RV32 下为 32 位） */
typedef uint32_t arch_pte_t;
#endif

/** @brief 与架构无关的页表项权限标志 */
struct arch_pgflags {
    /** 保留给软件使用的位 */
    uint16_t rsw      : 2;
    /** 脏位：页已被写过 */
    uint16_t dirty    : 1;
    /** 访问位：页已被访问过 */
    uint16_t accessed : 1;
    /** 全局映射位 */
    uint16_t global   : 1;
    /** 用户态可访问位 */
    uint16_t user     : 1;
    /** 可执行权限 */
    uint16_t execute  : 1;
    /** 可写权限 */
    uint16_t write    : 1;
    /** 可读权限 */
    uint16_t read     : 1;
    /** 页表项有效位 */
    uint16_t valid    : 1;
};
typedef struct arch_pgflags arch_page_flags_t;

/**
 * @brief 获取页表的最小对齐阶数
 *
 * @param stage MMU 阶段（当前未使用，所有阶段均按页对齐）
 * @return 页表最小对齐阶数（以 2 为底字节数的对数）
 */
int arch_mmu_page_table_min_align_order(int stage);

/**
 * @brief 获取指定阶段、指定层级页表的对齐阶数
 *
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 页表对齐阶数；第二阶段根页表按 4 倍页大小（16 KiB）对齐
 */
int arch_mmu_page_table_align_order(int stage, int level);

/**
 * @brief 获取指定阶段、指定层级页表的大小阶数
 *
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 页表大小阶数；第二阶段根页表为 4 倍页大小（16 KiB）
 */
int arch_mmu_page_table_size_order(int stage, int level);

/**
 * @brief 刷新第二阶段（G 阶段）的 TLB 表项
 *
 * @param remote 是否通过 SBI 在远端 HART 上执行刷新
 * @param use_vmid 是否按 VMID 过滤
 * @param vmid 虚拟机标识（VMID）
 * @param gpa 客户机物理地址起始
 * @param gsz 需要刷新的地址范围大小
 */
void arch_mmu_stage2_tlbflush(bool remote, bool use_vmid, uint32_t vmid, physical_addr_t gpa, physical_size_t gsz);

/**
 * @brief 刷新第一阶段（VS 阶段）的 TLB 表项
 *
 * @param remote 是否通过 SBI 在远端 HART 上执行刷新
 * @param use_asid 是否按 ASID 过滤
 * @param asid 地址空间标识（ASID）
 * @param va 虚拟地址起始
 * @param size 需要刷新的地址范围大小
 */
void arch_mmu_stage1_tlbflush(bool remote, bool use_asid, uint32_t asid, virtual_addr_t va, virtual_size_t size);

/**
 * @brief 判断给定大小是否为合法的块映射大小
 *
 * @param size 待检查的映射大小
 * @return 是合法块大小时返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_valid_block_size(physical_size_t size);

/**
 * @brief 获取指定阶段页表的起始（最高）层级
 *
 * @param stage MMU 阶段
 * @return 起始层级；模式未知时返回 0
 */
int arch_mmu_start_level(int stage);

/**
 * @brief 获取指定层级块映射的大小
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块的大小（字节）；层级非法时按 L0 块大小返回
 */
physical_size_t arch_mmu_level_block_size(int stage, int level);

/**
 * @brief 获取指定层级块映射大小的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块大小的位移（以 2 为底字节数的对数）；层级非法时按 L0 返回
 */
int arch_mmu_level_block_shift(int stage, int level);

/**
 * @brief 获取指定层级块映射的地址掩码
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级块起始地址的对齐掩码；层级非法时按 L0 返回
 */
physical_addr_t arch_mmu_level_map_mask(int stage, int level);

/**
 * @brief 提取输入地址在指定层级的页表索引
 *
 * @param ia 待转换的虚拟地址或客户机物理地址
 * @param stage MMU 阶段
 * @param level 页表层级
 * @return 该层级对应的页表索引
 */
int arch_mmu_level_index(physical_addr_t ia, int stage, int level);

/**
 * @brief 获取指定层级页表索引的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级
 * @return 该层级页表索引的位移（bit 数）；层级非法时按 L0 返回
 */
int arch_mmu_level_index_shift(int stage, int level);

/**
 * @brief 根据内存区域标志填充页表项属性
 *
 * @param flags 输出：待填充的页表项属性
 * @param stage MMU 阶段
 * @param mflags VMM 内存区域标志（VMM_REGION_* 与 VMM_MEMORY_*）
 */
void arch_mmu_pgflags_set(arch_page_flags_t *flags, int stage, uint32_t mflags);

/**
 * @brief 页表项更新后的同步屏障
 *
 * @param pte 页表项指针（当前未使用）
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 */
void arch_mmu_pte_sync(arch_pte_t *pte, int stage, int level);

/**
 * @brief 清除页表项
 *
 * @param pte 待清除的页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 */
void arch_mmu_pte_clear(arch_pte_t *pte, int stage, int level);

/**
 * @brief 判断页表项是否有效
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项有效（V 位为 1）返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_pte_is_valid(arch_pte_t *pte, int stage, int level);

/**
 * @brief 从页表项中提取物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项指向的物理地址
 */
physical_addr_t arch_mmu_pte_addr(arch_pte_t *pte, int stage, int level);

/**
 * @brief 从页表项中解析出页表项属性
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @param out_flags 输出：解析得到的页表项属性
 */
void arch_mmu_pte_flags(arch_pte_t *pte, int stage, int level, arch_page_flags_t *out_flags);

/**
 * @brief 根据物理地址和属性构造叶子页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段
 * @param level 页表层级
 * @param pa 映射到的物理地址
 * @param flags 页表项属性
 */
void arch_mmu_pte_set(arch_pte_t *pte, int stage, int level, physical_addr_t pa, arch_page_flags_t *flags);

/**
 * @brief 判断页表项是否指向下一级页表
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项未设置 R/W/X 权限位（即指向下一级页表）返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_pte_is_table(arch_pte_t *pte, int stage, int level);

/**
 * @brief 从页表项中提取下一级页表的物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 下一级页表的物理地址
 */
physical_addr_t arch_mmu_pte_table_addr(arch_pte_t *pte, int stage, int level);

/**
 * @brief 构造指向下一级页表的页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @param table_phy_addr 下一级页表的物理地址
 */
void arch_mmu_pte_set_table(arch_pte_t *pte, int stage, int level, physical_addr_t table_phy_addr);

/**
 * @brief 测试嵌套页表（第一阶段 + 第二阶段）下的地址转换结果
 *
 * @param s2_table_pa 第二阶段页表物理地址
 * @param s1_avail 是否存在第一阶段页表
 * @param s1_table_pa 第一阶段页表物理地址
 * @param flags 测试标志（MMU_TEST_WIDTH_* 与 MMU_TEST_WRITE）
 * @param addr 待测试的虚拟地址
 * @param out_addr 输出：转换后的物理地址，或触发异常时的故障地址
 * @param out_fault_flags 输出：异常类型标志（MMU_TEST_FAULT_*）
 * @return 成功返回 VMM_OK；测试宽度非法返回 VMM_ERR_INVALID；
 *         页表查找失败或异常信息不完整返回 VMM_ERR_FAIL
 */
int arch_mmu_test_nested_page_table(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, uint32_t flags, virtual_addr_t addr, physical_addr_t *out_addr,
    uint32_t *out_fault_flags);

/**
 * @brief 获取当前第二阶段页表的物理地址
 *
 * @return hgatp.PPN 对应的页表物理地址
 */
physical_addr_t arch_mmu_stage2_current_page_table_addr(void);

/**
 * @brief 获取当前第二阶段使用的 VMID
 *
 * @return hgatp.VMID 字段的值
 */
uint32_t arch_mmu_stage2_current_vmid(void);

/**
 * @brief 切换第二阶段页表
 *
 * @param have_vmid 是否使用硬件 VMID（当前未使用，VMID 始终写入 hgatp）
 * @param vmid 虚拟机标识（VMID）
 * @param table_phys 新页表的物理地址
 * @return 成功返回 VMM_OK
 */
int arch_mmu_stage2_change_page_table(bool have_vmid, uint32_t vmid, physical_addr_t table_phys);

#endif

#endif
