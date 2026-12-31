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
 * @file mmu_lpae.h
 * @author Anup Patel (anup@brainfault.org)
 * @author Sukanto Ghosh (sukantoghosh@gmail.com)
 * @brief 支持 LPAE 的 ARM 处理器 MMU 接口头文件
 *
 * @details 定义长描述符格式（LPAE）下页表各层级的索引掩码/块大小/映射
 *          掩码、第一阶段与第二阶段的表描述符及块描述符位域（缓存属性、
 *          权限位等），以及供通用 MMU 框架调用的页表操作接口。
 */

#ifndef __MMU_LPAE_H__
#define __MMU_LPAE_H__

#include <vmm_const.h>

/** @name 第一阶段根页表与非根页表的大小/对齐阶数
 * @{
 */
#define ARCH_MMU_STAGE1_ROOT_SIZE_ORDER       12
#define ARCH_MMU_STAGE1_ROOT_ALIGN_ORDER      12

#define ARCH_MMU_STAGE1_NONROOT_INITIAL_COUNT 8

#define ARCH_MMU_STAGE1_NONROOT_SIZE_ORDER    12
#define ARCH_MMU_STAGE1_NONROOT_ALIGN_ORDER   12
/** @} */

/** @name LPAE 页表各层级的索引掩码、块大小与映射掩码
 * @{
 */
/* L0 索引位 [47:39] */
#define TTBL_L0_INDEX_MASK                    0x0000FF8000000000ULL
#define TTBL_L0_INDEX_SHIFT                   39
#define TTBL_L0_BLOCK_SHIFT                   TTBL_L0_INDEX_SHIFT
#define TTBL_L0_BLOCK_SIZE                    0x0001000000000000ULL
#define TTBL_L0_MAP_MASK                      (~(TTBL_L0_BLOCK_SIZE - 1))
/* L1 索引位 [38:30] */
#define TTBL_L1_INDEX_MASK                    0x0000007FC0000000ULL
#define TTBL_L1_INDEX_SHIFT                   30
#define TTBL_L1_BLOCK_SHIFT                   TTBL_L1_INDEX_SHIFT
#define TTBL_L1_BLOCK_SIZE                    0x0000000040000000ULL
#define TTBL_L1_MAP_MASK                      (~(TTBL_L1_BLOCK_SIZE - 1))
/* L2 索引位 [29:21] */
#define TTBL_L2_INDEX_MASK                    0x000000003FE00000ULL
#define TTBL_L2_INDEX_SHIFT                   21
#define TTBL_L2_BLOCK_SHIFT                   TTBL_L2_INDEX_SHIFT
#define TTBL_L2_BLOCK_SIZE                    0x0000000000200000ULL
#define TTBL_L2_MAP_MASK                      (~(TTBL_L2_BLOCK_SIZE - 1))
/* L3 索引位 [20:12] */
#define TTBL_L3_INDEX_MASK                    0x00000000001FF000ULL
#define TTBL_L3_INDEX_SHIFT                   12
#define TTBL_L3_BLOCK_SHIFT                   TTBL_L3_INDEX_SHIFT
#define TTBL_L3_BLOCK_SIZE                    0x0000000000001000ULL
#define TTBL_L3_MAP_MASK                      (~(TTBL_L3_BLOCK_SIZE - 1))
/** @} */

/** @name 页表描述符的公共属性位域
 * @{
 */
#define TTBL_UPPER_MASK                       0xFFF0000000000000ULL
#define TTBL_UPPER_SHIFT                      52
#define TTBL_OUTADDR_MASK                     0x000000FFFFFFF000ULL
#define TTBL_OUTADDR_SHIFT                    12
#define TTBL_AP_SRW_U                         0x0
#define TTBL_AP_S_URW                         0x1
#define TTBL_AP_SR_U                          0x2
#define TTBL_AP_S_UR                          0x3
#define TTBL_HAP_NOACCESS                     0x0
#define TTBL_HAP_READONLY                     0x1
#define TTBL_HAP_WRITEONLY                    0x2
#define TTBL_HAP_READWRITE                    0x3
#define TTBL_SH_NON_SHAREABLE                 0x0
#define TTBL_SH_OUTER_SHAREABLE               0x2
#define TTBL_SH_INNER_SHAREABLE               0x3
#define TTBL_LOWER_MASK                       0x0000000000000FFCULL
#define TTBL_LOWER_SHIFT                      2
#define TTBL_TABLE_MASK                       0x0000000000000002ULL
#define TTBL_TABLE_SHIFT                      1
#define TTBL_VALID_MASK                       0x0000000000000001ULL
#define TTBL_VALID_SHIFT                      0
/** @} */

/** @name 第一阶段表描述符属性位域
 * @{
 */
#define TTBL_STAGE1_TABLE_NS_MASK             0x8000000000000000ULL
#define TTBL_STAGE1_TABLE_NS_SHIFT            63
#define TTBL_STAGE1_TABLE_AP_MASK             0x6000000000000000ULL
#define TTBL_STAGE1_TABLE_AP_SHIFT            61
#define TTBL_STAGE1_TABLE_XN_MASK             0x1000000000000000ULL
#define TTBL_STAGE1_TABLE_XN_SHIFT            60
#define TTBL_STAGE1_TABLE_PXN_MASK            0x0800000000000000ULL
#define TTBL_STAGE1_TABLE_PXN_SHIFT           59
/** @} */

/** @name 第一阶段块描述符高位属性位域
 * @{
 */
#define TTBL_STAGE1_UPPER_XN_MASK             0x0040000000000000ULL
#define TTBL_STAGE1_UPPER_XN_SHIFT            54
#define TTBL_STAGE1_UPPER_PXN_MASK            0x0020000000000000ULL
#define TTBL_STAGE1_UPPER_PXN_SHIFT           53
#define TTBL_STAGE1_UPPER_CONT_MASK           0x0010000000000000ULL
#define TTBL_STAGE1_UPPER_CONT_SHIFT          52
/** @} */

/** @name 第一阶段块描述符低位属性位域
 * @{
 */
#define TTBL_STAGE1_LOWER_NG_MASK             0x0000000000000800ULL
#define TTBL_STAGE1_LOWER_NG_SHIFT            11
#define TTBL_STAGE1_LOWER_AF_MASK             0x0000000000000400ULL
#define TTBL_STAGE1_LOWER_AF_SHIFT            10
#define TTBL_STAGE1_LOWER_SH_MASK             0x0000000000000300ULL
#define TTBL_STAGE1_LOWER_SH_SHIFT            8
#define TTBL_STAGE1_LOWER_AP_MASK             0x00000000000000C0ULL
#define TTBL_STAGE1_LOWER_AP_SHIFT            6
#define TTBL_STAGE1_LOWER_NS_MASK             0x0000000000000020ULL
#define TTBL_STAGE1_LOWER_NS_SHIFT            5
#define TTBL_STAGE1_LOWER_AINDEX_MASK         0x000000000000001CULL
#define TTBL_STAGE1_LOWER_AINDEX_SHIFT        2
/** @} */

/** @name 第二阶段块描述符高位属性位域
 * @{
 */
#define TTBL_STAGE2_UPPER_MASK                0xFFF0000000000000ULL
#define TTBL_STAGE2_UPPER_SHIFT               52
#define TTBL_STAGE2_UPPER_XN_MASK             0x0040000000000000ULL
#define TTBL_STAGE2_UPPER_XN_SHIFT            54
#define TTBL_STAGE2_UPPER_CONT_MASK           0x0010000000000000ULL
#define TTBL_STAGE2_UPPER_CONT_SHIFT          52
/** @} */

/** @name 第二阶段块描述符低位属性位域
 * @{
 */
#define TTBL_STAGE2_LOWER_MASK                0x0000000000000FFCULL
#define TTBL_STAGE2_LOWER_SHIFT               2
#define TTBL_STAGE2_LOWER_AF_MASK             0x0000000000000400ULL
#define TTBL_STAGE2_LOWER_AF_SHIFT            10
#define TTBL_STAGE2_LOWER_SH_MASK             0x0000000000000300ULL
#define TTBL_STAGE2_LOWER_SH_SHIFT            8
#define TTBL_STAGE2_LOWER_HAP_MASK            0x00000000000000C0ULL
#define TTBL_STAGE2_LOWER_HAP_SHIFT           6
#define TTBL_STAGE2_LOWER_MEMATTR_MASK        0x000000000000003CULL
#define TTBL_STAGE2_LOWER_MEMATTR_SHIFT       2
/** @} */

/** @name 第一阶段内存属性索引（MAIR 索引）
 * @{
 */
#define AINDEX_DEVICE_nGnRnE                  0
#define AINDEX_DEVICE_nGnRE                   1
#define AINDEX_DEVICE_nGRE                    2
#define AINDEX_DEVICE_GRE                     3
#define AINDEX_NORMAL_WT                      4
#define AINDEX_NORMAL_WB                      5
#define AINDEX_NORMAL_NC                      6
/** @} */

#ifndef __ASSEMBLY__

#include <vmm_types.h>

/** @brief 页表项类型（LPAE 长描述符为 64 位） */
typedef uint64_t arch_pte_t;

/** @brief 与阶段无关的页表项属性（缓存属性与权限位） */
struct arch_pgflags {
    /* upper */
    /** 执行禁用位（Execute-Never） */
    uint8_t xn;
    /** 特权执行禁用位（Privileged Execute-Never） */
    uint8_t pxn;
    /** 连续映射位（Contiguous） */
    uint8_t cont;
    /* lower */
    /** 非全局位（Non-Global） */
    uint8_t ng;
    /** 访问标志位（Access Flag） */
    uint8_t af;
    /** 共享属性（Shareability） */
    uint8_t sh;
    /** 访问权限位（第一阶段为 AP，第二阶段为 HAP） */
    uint8_t ap;
    /** 非安全位（Non-Secure） */
    uint8_t ns;
    /** 第一阶段内存属性索引（对应 MAIR） */
    uint8_t aindex;
    /** 第二阶段内存属性 */
    uint8_t memattr;
};
/** @brief arch_pgflags 的类型别名 */
typedef struct arch_pgflags arch_page_flags_t;

/**
 * @brief 获取页表的最小对齐阶数
 *
 * @param stage MMU 阶段（当前未使用，两个阶段均按页对齐）
 * @return 页表最小对齐阶数（固定为 12，即 4KiB 页对齐）
 */
int arch_mmu_page_table_min_align_order(int stage);

/**
 * @brief 获取指定阶段、指定层级页表的对齐阶数
 *
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表对齐阶数（固定为 12，即 4KiB 对齐）
 */
int arch_mmu_page_table_align_order(int stage, int level);

/**
 * @brief 获取指定阶段、指定层级页表的大小阶数
 *
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表大小阶数（固定为 12，即 4KiB 页表）
 */
int arch_mmu_page_table_size_order(int stage, int level);

/**
 * @brief 刷新第二阶段（客户机）的 TLB 表项
 *
 * @param remote 是否在远端核上执行刷新（当前未使用）
 * @param use_vmid 是否按 VMID 过滤（当前未使用）
 * @param vmid 虚拟机标识（当前未使用）
 * @param gpa 需要失效的客户机物理地址（中间物理地址 IPA）
 * @param gsz 需要刷新的地址范围大小（当前未使用）
 */
void arch_mmu_stage2_tlbflush(bool remote, bool use_vmid, uint32_t vmid, physical_addr_t gpa, physical_size_t gsz);

/**
 * @brief 刷新第一阶段（管理程序）的 TLB 表项
 *
 * @param remote 是否在远端核上执行刷新（当前未使用）
 * @param use_asid 是否按 ASID 过滤（当前未使用）
 * @param asid 地址空间标识（当前未使用）
 * @param va 需要失效的虚拟地址
 * @param size 需要刷新的地址范围大小（当前未使用）
 */
void arch_mmu_stage1_tlbflush(bool remote, bool use_asid, uint32_t asid, virtual_addr_t va, virtual_size_t size);

/**
 * @brief 判断给定大小是否为合法的块映射大小
 *
 * @param size 待检查的映射大小
 * @return 大小等于某一层级块大小时返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_valid_block_size(physical_size_t size);

/**
 * @brief 获取指定阶段页表的起始（最高）层级
 *
 * @param stage MMU 阶段（当前未使用）
 * @return 起始层级（固定为 2，即从 L1 表开始遍历）
 */
int arch_mmu_start_level(int stage);

/**
 * @brief 获取指定层级块映射的大小
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（0 为末级页，依次向上）
 * @return 该层级块的大小（字节）；层级非法时按 L3（4KiB）返回
 */
physical_size_t arch_mmu_level_block_size(int stage, int level);

/**
 * @brief 获取指定层级块映射大小的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（0 为末级页，依次向上）
 * @return 该层级块大小的位移（以 2 为底字节数的对数）；层级非法时按 L3 返回
 */
int arch_mmu_level_block_shift(int stage, int level);

/**
 * @brief 获取指定层级块映射的地址掩码
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（0 为末级页，依次向上）
 * @return 该层级块起始地址的对齐掩码；层级非法时按 L3 返回
 */
physical_addr_t arch_mmu_level_map_mask(int stage, int level);

/**
 * @brief 提取输入地址在指定层级的页表索引
 *
 * @param ia 待转换的地址（虚拟地址或客户机物理地址）
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（0 为末级页，依次向上）
 * @return 该层级对应的页表索引；层级非法时按 L3 计算
 */
int arch_mmu_level_index(physical_addr_t ia, int stage, int level);

/**
 * @brief 获取指定层级页表索引的位移
 *
 * @param stage MMU 阶段（当前未使用，两个阶段层级定义相同）
 * @param level 页表层级（0 为末级页，依次向上）
 * @return 该层级页表索引的位移（bit 数）；层级非法时按 L3 返回
 */
int arch_mmu_level_index_shift(int stage, int level);

/**
 * @brief 根据内存区域标志填充页表项属性
 *
 * @param flags 输出：待填充的页表项属性
 * @param stage MMU 阶段（区分第一阶段 AP/MAIR 索引与第二阶段 HAP/memattr）
 * @param mflags VMM 内存区域标志（VMM_REGION_* 与 VMM_MEMORY_*）
 */
void arch_mmu_pgflags_set(arch_page_flags_t *flags, int stage, uint32_t mflags);

/**
 * @brief 页表项更新后将其同步回内存
 *
 * @param pte 待同步的页表项指针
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
 * @param level 页表层级（0 为末级：校验有效位与表位；非末级：任一置位即有效）
 * @return 页表项有效返回 TRUE，否则返回 FALSE
 */
bool arch_mmu_pte_is_valid(arch_pte_t *pte, int stage, int level);

/**
 * @brief 从页表项中提取所指向的物理地址
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（当前未使用）
 * @return 页表项输出地址字段对应的物理地址
 */
physical_addr_t arch_mmu_pte_addr(arch_pte_t *pte, int stage, int level);

/**
 * @brief 从页表项中解析出页表项属性
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（决定解析第一阶段还是第二阶段的位域）
 * @param level 页表层级（当前未使用）
 * @param out_flags 输出：解析得到的页表项属性
 */
void arch_mmu_pte_flags(arch_pte_t *pte, int stage, int level, arch_page_flags_t *out_flags);

/**
 * @brief 根据物理地址和属性构造叶子（块/页）页表项
 *
 * @param pte 输出：页表项指针
 * @param stage MMU 阶段（决定写入第一阶段还是第二阶段属性位）
 * @param level 页表层级（0 为末级时额外置表位）
 * @param pa 映射到的物理地址
 * @param flags 页表项属性（缓存属性与权限位）
 */
void arch_mmu_pte_set(arch_pte_t *pte, int stage, int level, physical_addr_t pa, arch_page_flags_t *flags);

/**
 * @brief 判断页表项是否指向下一级页表
 *
 * @param pte 页表项指针
 * @param stage MMU 阶段（当前未使用）
 * @param level 页表层级（0 为末级时恒返回 FALSE）
 * @return 非末级且有效位与表位同时置位时返回 TRUE，否则返回 FALSE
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
 * @brief 构造指向下一级页表的表描述符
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
 * @param flags 测试标志（MMU_TEST_WRITE 等）
 * @param addr 待测试的虚拟地址
 * @param out_addr 输出：转换后的物理地址，或触发异常时的故障地址
 * @param out_fault_flags 输出：异常类型标志（MMU_TEST_FAULT_*）
 * @return 成功返回 0；页表查找失败返回 VMM_ERR_FAIL
 */
int arch_mmu_test_nested_page_table(
    physical_addr_t s2_table_pa, bool s1_avail, physical_addr_t s1_table_pa, uint32_t flags, virtual_addr_t addr, physical_addr_t *out_addr,
    uint32_t *out_fault_flags);

/**
 * @brief 获取当前第二阶段页表的物理地址
 *
 * @return 当前正在使用的第二阶段页表物理地址
 */
physical_addr_t arch_mmu_stage2_current_page_table_addr(void);

/**
 * @brief 获取当前第二阶段使用的 VMID
 *
 * @return 当前第二阶段页表关联的 VMID
 */
uint32_t arch_mmu_stage2_current_vmid(void);

/**
 * @brief 切换第二阶段页表
 *
 * @param have_vmid 是否使用硬件 VMID（当前未使用，VMID 始终写入）
 * @param vmid 虚拟机标识（VMID）
 * @param table_phys 新页表的物理地址
 * @return 成功返回 VMM_OK
 */
int arch_mmu_stage2_change_page_table(bool have_vmid, uint32_t vmid, physical_addr_t table_phys);

#endif /* !__ASSEMBLY__ */

#endif
