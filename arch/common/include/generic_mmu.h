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
 * @file generic_mmu.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic MMU interface header
 */

#ifndef __GENERIC_MMU_H__
#define __GENERIC_MMU_H__

#include <arch_mmu.h>
#include <libs/list.h>
#include <vmm_spinlocks.h>

/** MMU page/block */
struct mmu_page {
    physical_addr_t   ia;
    physical_addr_t   oa;
    physical_size_t   size;
    arch_page_flags_t flags;
};

/** MMU stages */
enum mmu_stage {
    MMU_STAGE_UNKNOWN = 0,
    MMU_STAGE1,
    MMU_STAGE2,
    MMU_STAGE_MAX
};

/** MMU page table attributes */
#define MMU_ATTR_REMOTE_TLB_FLUSH (1 << 0)
#define MMU_ATTR_HW_TAG_VALID     (1 << 1)

/** MMU page table */
struct mmu_page_table {
    double_list_t          head;
    struct mmu_page_table *parent;
    enum mmu_stage         stage;
    int                    level;
    uint32_t               attr;
    uint32_t               hw_tag;
    physical_addr_t        map_ia;
    physical_addr_t        table_phy_addr; /* 页表起始地址 */
    vmm_spinlock_t         table_lock;     /*< Lock to protect table contents,
                                  pte_count, child_count, and child_list
                              */
    virtual_addr_t         table_va;
    virtual_size_t         table_size;
    uint32_t               pte_count;
    uint32_t               child_count;
    double_list_t          child_list;
};

/* MMU stage1 page table symbols
 *
 * Note: Architecture specific initial page table setup can use this symbols
 * as hypervisor (i.e. stage1) page table.
 */
extern uint8_t stage1_page_table_root[];
extern uint8_t stage1_page_table_nonroot[];

/**
 * @brief 统计指定阶段、指定层级的页表数量
 *
 * @param stage MMU 阶段（MMU_STAGE1 / MMU_STAGE2）
 * @param level 页表层级
 * @return 页表数量；第一阶段包含根页表时额外计入根页表（层级为起始层级时加 1）
 */
uint64_t mmu_page_table_count(int stage, int level);

/**
 * @brief 按页表物理地址查找页表结构
 *
 * @param stage MMU 阶段（第一阶段从页表池查找，其余阶段从非池基数树查找）
 * @param table_phy_addr 页表的物理起始地址
 * @return 找到的页表指针；未找到时返回 NULL
 */
struct mmu_page_table *mmu_page_table_find(int stage, physical_addr_t table_phy_addr);

/**
 * @brief 分配并初始化一个页表
 *
 * @param stage MMU 阶段
 * @param level 页表层级；传入负值时使用该阶段的起始层级
 * @param attr 页表属性标志（MMU_ATTR_REMOTE_TLB_FLUSH / MMU_ATTR_HW_TAG_VALID）
 * @param hw_tag 硬件标签（如 ASID/VMID），供 TLB 刷新使用
 * @return 成功返回内容已清零的页表指针；阶段非法或分配失败时返回 NULL
 */
struct mmu_page_table *mmu_page_table_alloc(int stage, int level, uint32_t attr, uint32_t hw_tag);

/**
 * @brief 释放页表，并递归解除挂接、释放其所有子页表
 *
 * @param page_table 待释放的页表指针
 * @return 成功返回 VMM_OK；页表为空或解除挂接失败返回 VMM_ERR_FAIL（或底层的其它错误码）
 */
int mmu_page_table_free(struct mmu_page_table *page_table);

/**
 * @brief 获取页表所属的 MMU 阶段
 *
 * @param page_table 页表指针
 * @return 页表的阶段；页表为空时返回 MMU_STAGE_UNKNOWN
 */
static inline enum mmu_stage mmu_page_table_stage(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->stage : MMU_STAGE_UNKNOWN;
}

/**
 * @brief 获取页表所处层级（0 表示叶子层）
 *
 * @param page_table 页表指针
 * @return 页表层级；页表为空时返回 -1
 */
static inline int mmu_page_table_level(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->level : -1;
}

/**
 * @brief 判断页表的 TLB 刷新是否需要发送到远端处理器
 *
 * @param page_table 页表指针
 * @return 设置了 MMU_ATTR_REMOTE_TLB_FLUSH 标志时返回 TRUE，否则返回 FALSE
 */
static inline bool mmu_page_table_need_remote_tlbflush(struct mmu_page_table *page_table)
{
    return (page_table && (page_table->attr & MMU_ATTR_REMOTE_TLB_FLUSH)) ? TRUE : FALSE;
}

/**
 * @brief 判断页表是否携带有效的硬件标签（ASID/VMID）
 *
 * @param page_table 页表指针
 * @return 设置了 MMU_ATTR_HW_TAG_VALID 标志时返回 TRUE，否则返回 FALSE
 */
static inline bool mmu_page_table_has_hw_tag(struct mmu_page_table *page_table)
{
    return (page_table && (page_table->attr & MMU_ATTR_HW_TAG_VALID)) ? TRUE : FALSE;
}

/**
 * @brief 获取页表的硬件标签
 *
 * @param page_table 页表指针
 * @return 页表的硬件标签值；页表为空时返回 0
 */
static inline uint32_t mmu_page_table_hw_tag(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->hw_tag : 0;
}

/**
 * @brief 获取页表映射范围（输入地址空间）的起始地址
 *
 * @param page_table 页表指针
 * @return 页表所覆盖映射区间的起始输入地址；页表为空时返回 0
 */
static inline physical_addr_t mmu_page_table_map_addr(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->map_ia : 0;
}

/**
 * @brief 获取页表映射范围（输入地址空间）的结束地址
 *
 * @param page_table 页表指针
 * @return 映射区间末地址（起始地址 + 表项数 × 本层块大小 - 1）；页表为空时返回 0
 */
static inline physical_addr_t mmu_page_table_map_addr_end(struct mmu_page_table *page_table)
{
    if (!page_table) {
        return 0;
    }

    return (page_table->map_ia + ((page_table->table_size / sizeof(arch_pte_t)) * arch_mmu_level_block_size(page_table->stage, page_table->level))) -
           1;
}

/**
 * @brief 获取页表自身的物理起始地址
 *
 * @param page_table 页表指针
 * @return 页表的物理地址；页表为空时返回 0
 */
static inline physical_addr_t mmu_page_table_physical_addr(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->table_phy_addr : 0;
}

/**
 * @brief 获取页表占用的字节大小
 *
 * @param page_table 页表指针
 * @return 页表大小（字节）；页表为空时返回 0
 */
static inline virtual_size_t mmu_page_table_size(struct mmu_page_table *page_table)
{
    return (page_table) ? page_table->table_size : 0;
}

/**
 * @brief 获取（并按需创建）父页表中映射指定地址的子页表
 *
 * @param parent 父页表指针
 * @param map_ia 需要在子页表中继续映射的输入地址
 * @param create 表项无效时是否分配并挂接新的子页表
 * @return 子页表指针；父页表为空或处于叶子层、表项非页表、
 *         创建失败时返回 NULL
 */
struct mmu_page_table *mmu_page_table_get_child(struct mmu_page_table *parent, physical_addr_t map_ia, bool create);

/**
 * @brief 在页表中查找输入地址对应的叶子映射项并填入页/块结构
 *
 * @param page_table 起始查找的页表指针
 * @param ia 待查找的输入地址（虚拟地址或客户机物理地址）
 * @param pg 输出：查找到的页/块信息（输入地址、输出地址、大小、权限）
 * @return 成功返回 VMM_OK；参数为空、表项无效或子页表缺失时返回 VMM_ERR_FAIL
 */
int mmu_get_page(struct mmu_page_table *page_table, physical_addr_t ia, struct mmu_page *pg);

/**
 * @brief 取消页/块结构指定区间的映射并刷新相应 TLB
 *
 * @param page_table 起始查找的页表指针
 * @param pg 待取消映射的页/块信息（ia、size 决定层级与表项索引）
 * @return 成功返回 VMM_OK；参数为空、块大小非法、区间超出本层或
 *         表项无效时返回 VMM_ERR_FAIL（下层递归返回的错误码原样返回）
 *
 * @note 若取消后页表已无有效表项且不是根页表，则释放该页表
 */
int mmu_unmap_page(struct mmu_page_table *page_table, struct mmu_page *pg);

/**
 * @brief 建立页/块结构指定的映射并刷新相应 TLB
 *
 * @param page_table 起始查找的页表指针
 * @param pg 待映射的页/块信息（size 决定所在层级）
 * @return 成功返回 VMM_OK；块大小非法返回 VMM_ERR_INVALID；参数为空、
 *         区间超出本层、表项已被占用或子页表创建失败时返回 VMM_ERR_FAIL
 */
int mmu_map_page(struct mmu_page_table *page_table, struct mmu_page *pg);

/**
 * @brief 查找输入地址对应的叶子页表项及其所属页表
 *
 * @param page_table 起始查找的页表指针
 * @param ia 待查找的输入地址
 * @param ptep 输出：指向叶子页表项的指针
 * @param page_tablep 输出：该页表项所在页表的指针
 * @return 成功返回 VMM_OK；参数为空、地址超出页表覆盖范围、
 *         表项无效或子页表缺失时返回 VMM_ERR_FAIL
 */
int mmu_find_pte(struct mmu_page_table *page_table, physical_addr_t ia, arch_pte_t **ptep, struct mmu_page_table **page_tablep);

struct mmu_get_guest_page_ops {
    void (*setfault)(void *opaque, int stage, int level, physical_addr_t guest_ia);
    int (*gpa2hpa)(void *opaque, int stage, int level, physical_addr_t guest_pa, physical_addr_t *out_host_pa);
};

/**
 * @brief 遍历客户机页表获取指定客户机地址的页表项
 *
 * @param page_table_guest_ia 当前层级页表所在的客户机物理地址（首次调用传入页表根）
 * @param stage MMU 阶段
 * @param level 页表层级；传入负值时使用该阶段的起始层级，递归时逐层递减
 * @param ops 客户机地址转换与异常记录回调集合
 * @param opaque 传递给回调函数的私有上下文
 * @param guest_ia 待翻译的客户机地址
 * @param pg 输出：翻译得到的页/块信息
 * @return 成功返回 VMM_OK；参数或层级非法返回 VMM_ERR_INVALID；
 *         读写页表或表项无效时通过 ops->setfault 记录异常并返回 VMM_ERR_FAULT
 */
int mmu_get_guest_page(
    physical_addr_t page_table_guest_ia, int stage, int level, const struct mmu_get_guest_page_ops *ops, void *opaque, physical_addr_t guest_ia,
    struct mmu_page *pg);

/**
 * @brief 沿地址翻译路径自顶向下遍历，对每一级页表的对应表项调用回调
 *
 * @param page_table 起始查找的页表指针
 * @param ia 待遍历的输入地址
 * @param fn 回调函数，参数依次为当前页表、对应页表项和私有上下文
 * @param opaque 传递给回调函数的私有上下文
 *
 * @note 页表为空、回调为空、地址超出覆盖范围或表项无效时停止遍历
 */
void mmu_walk_address(struct mmu_page_table *page_table, physical_addr_t ia, void (*fn)(struct mmu_page_table *, arch_pte_t *, void *), void *opaque);

/**
 * @brief 深度优先遍历页表及其所有子页表
 *
 * @param page_table 起始遍历的页表指针
 * @param fn 对每个页表调用的回调函数，参数依次为页表和私有上下文
 * @param opaque 传递给回调函数的私有上下文
 *
 * @note 回调在持有页表锁之外调用，遍历过程中不应修改子页表链表
 */
void mmu_walk_tables(struct mmu_page_table *page_table, void (*fn)(struct mmu_page_table *page_table, void *), void *opaque);

/**
 * @brief 在页表中查找一段未被占用的空闲输入地址
 *
 * @param page_table 起始查找的页表指针
 * @param min_addr 候选地址的下限
 * @param page_order 所需空间的页数阶数（以 2 为底字节数的对数）
 * @param addr 输出：找到的空闲地址
 * @return 成功返回 VMM_OK；页表或 addr 为空、所需层级超出页表根层级
 *         返回 VMM_ERR_INVALID；未找到空闲地址返回 VMM_ERR_NOTAVAIL
 */
int mmu_find_free_address(struct mmu_page_table *page_table, physical_addr_t min_addr, int page_order, physical_addr_t *addr);

/**
 * @brief 在第二阶段页表中为第一阶段页表建立恒等映射
 *
 * @param s2_page_table 第二阶段（客户机物理地址 → 主机物理地址）页表指针
 * @param s1_page_table 第一阶段页表指针，其各级页表物理地址将被恒等映射
 * @param map_size 恒等映射使用的块大小，必须与第二阶段的某一层级匹配
 * @param reg_flags 内存区域标志，用于生成第二阶段页表项属性
 * @return 成功返回 VMM_OK；页表为空、阶段不匹配或块大小无对应层级
 *         返回 VMM_ERR_INVALID；映射过程失败时返回相应错误码
 *
 * @note 已存在且一致的映射会被跳过，不一致则返回 VMM_ERR_FAIL
 */
int mmu_idmap_nested_page_table(
    struct mmu_page_table *s2_page_table, struct mmu_page_table *s1_page_table, physical_size_t map_size, uint32_t reg_flags);

#define MMU_TEST_WIDTH_8BIT    (1UL << 0)
#define MMU_TEST_WIDTH_16BIT   (1UL << 1)
#define MMU_TEST_WIDTH_32BIT   (1UL << 2)
#define MMU_TEST_WRITE         (1UL << 3)
#define MMU_TEST_VALID_MASK    0xfUL

#define MMU_TEST_FAULT_S1      (1UL << 0)
#define MMU_TEST_FAULT_NOMAP   (1UL << 1)
#define MMU_TEST_FAULT_READ    (1UL << 2)
#define MMU_TEST_FAULT_WRITE   (1UL << 3)
#define MMU_TEST_FAULT_UNKNOWN (1UL << 4)

/**
 * @brief 测试嵌套页表（第一阶段 + 第二阶段）下的地址转换结果是否符合预期
 *
 * @param s2_page_table 第二阶段页表指针（必须为 MMU_STAGE2）
 * @param s1_page_table 第一阶段页表指针，可为 NULL 表示无第一阶段翻译
 * @param flags 测试标志（访问宽度 MMU_TEST_WIDTH_* 与 MMU_TEST_WRITE）
 * @param addr 待测试的虚拟地址，需按访问宽度对齐
 * @param expected_output_addr 期望转换得到的物理地址
 * @param expected_fault_flags 期望的异常标志（MMU_TEST_FAULT_*）
 * @return 转换结果与预期完全一致返回 VMM_OK；页表阶段不匹配、
 *         标志非法或地址未对齐返回 VMM_ERR_INVALID；物理地址、
 *         异常标志不匹配或底层测试失败返回 VMM_ERR_FAIL 或底层错误码
 */
int mmu_test_nested_page_table(
    struct mmu_page_table *s2_page_table, struct mmu_page_table *s1_page_table, uint32_t flags, virtual_addr_t addr,
    physical_addr_t expected_output_addr, uint32_t expected_fault_flags);

/**
 * @brief 在 Hypervisor（第一阶段）页表中查找虚拟地址对应的映射
 *
 * @param va 待查找的 Hypervisor 虚拟地址
 * @param pg 输出：查找到的页/块信息
 * @return 成功返回 VMM_OK，未找到映射时返回 VMM_ERR_FAIL
 */
int mmu_get_hypervisor_page(virtual_addr_t va, struct mmu_page *pg);

/**
 * @brief 取消 Hypervisor 页表中指定的映射
 *
 * @param pg 待取消映射的页/块信息
 * @return 成功返回 VMM_OK，失败时返回 VMM_ERR_FAIL
 */
int mmu_unmap_hypervisor_page(struct mmu_page *pg);

/**
 * @brief 在 Hypervisor 页表中建立指定的映射
 *
 * @param pg 待映射的页/块信息
 * @return 成功返回 VMM_OK；块大小非法返回 VMM_ERR_INVALID；其余失败返回 VMM_ERR_FAIL
 */
int mmu_map_hypervisor_page(struct mmu_page *pg);

/**
 * @brief 获取 Hypervisor（第一阶段）根页表
 *
 * @return 静态的 Hypervisor 页表指针
 */
struct mmu_page_table *mmu_hypervisor_page_table(void);

/**
 * @brief 获取硬件当前正在使用的第二阶段页表
 *
 * @return 与硬件页表物理地址对应的页表指针；未找到时返回 NULL
 */
static inline struct mmu_page_table *mmu_stage2_current_page_table(void)
{
    physical_addr_t table_phy_addr = arch_mmu_stage2_current_page_table_addr();
    return mmu_page_table_find(MMU_STAGE2, table_phy_addr);
}

/**
 * @brief 获取硬件当前第二阶段使用的 VMID
 *
 * @return 架构寄存器中记录的 VMID
 */
static inline uint32_t mmu_stage2_current_vmid(void)
{
    return arch_mmu_stage2_current_vmid();
}

/**
 * @brief 将硬件的第二阶段页表切换为指定页表
 *
 * @param page_table 新的第二阶段页表指针，提供硬件标签与页表物理地址
 * @return 切换成功返回 VMM_OK，否则返回架构层实现的错误码
 */
static inline int mmu_stage2_change_page_table(struct mmu_page_table *page_table)
{
    return arch_mmu_stage2_change_page_table(mmu_page_table_has_hw_tag(page_table), mmu_page_table_hw_tag(page_table), page_table->table_phy_addr);
}

#endif
