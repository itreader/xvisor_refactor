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
 * @file cpu_page_table_helper.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief Generic Pagetable handling code. It is shared both by
 *        host MMU code and code that handles guest.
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

/**
 * @brief 在页表控制器管理的固定级页表与页表池中按物理地址查找页表
 *
 * 先将 table_pa 按页表大小对齐，再依次与 PML4、PGDP、PGDI 级固定页表比对；
 * 若 table_pa 不低于 PT 级固定页表物理地址则直接返回 PT 级页表；
 * 最后判断地址是否落在页表池区间内，按偏移换算池内索引查找。
 *
 * @param ctrl 页表控制器，提供各级固定页表与页表池数组
 * @param table_pa 待查找页表的物理地址，查找前先按 PAGE_TABLE_SIZE 对齐
 * @return 找到返回对应页表指针；地址不属于任何已管理页表时返回 NULL
 */
static struct page_table *mmu_page_table_find(struct page_table_ctrl *ctrl, physical_addr_t table_pa)
{
    int index;

    table_pa &= ~(PAGE_TABLE_SIZE - 1);

    if (table_pa == ctrl->page_table_pml4.table_phy_addr) {
        return &ctrl->page_table_pml4;
    } else if (table_pa == ctrl->page_table_pgdp.table_phy_addr) {
        return &ctrl->page_table_pgdp;
    } else if (table_pa == ctrl->page_table_pgdi.table_phy_addr) {
        return &ctrl->page_table_pgdi;
    } else if (table_pa >= ctrl->page_table_pgti.table_phy_addr) {
        return &ctrl->page_table_pgti;
    }

    if ((ctrl->page_table_base_pa <= table_pa) && (table_pa <= (ctrl->page_table_base_pa + ctrl->page_table_max_size))) {
        table_pa = table_pa - ctrl->page_table_base_pa;
        index    = table_pa >> PAGE_TABLE_SIZE_SHIFT;

        if (index < ctrl->page_table_max_count) {
            return &ctrl->page_table_array[index];
        }
    }

    return NULL;
}

/**
 * @brief 判断页表是否已挂载到父页表
 *
 * @param child 待检查的页表指针
 * @return child 非空且其 parent 字段非空（已挂载）返回 TRUE，否则返回 FALSE
 */
static inline bool mmu_page_table_isattached(struct page_table *child)
{
    return ((child != NULL) && (child->parent != NULL));
}

/**
 * @brief 将子页表挂载到父页表中 map_ia 对应的页表项上
 *
 * 在父页表中按 parent->level 取出 map_ia 对应的表项，写入子页表物理地址
 * 并置 present/rw 位，同时更新子页表的 parent、level、map_ia 以及父页表
 * 的 pte_count、child_count 和 child_list。全程持父页表自旋锁保护。
 *
 * @param parent 父页表指针（不能为末级页表）
 * @param map_ia 该子页表负责映射的地址区间基址，按父层级掩码对齐
 * @param child 待挂载的子页表指针，挂载前必须未attached且stage与父一致
 * @return 成功返回 VMM_OK；参数为空、子页表已挂载、层级/阶段不匹配
 *         或目标表项已 present 时返回 VMM_ERR_FAIL
 */
static int mmu_page_table_attach(struct page_table *parent, physical_addr_t map_ia, struct page_table *child)
{
    int         index;
    union page *pg;
    irq_flags_t flags;

    if (!parent || !child) {
        return VMM_ERR_FAIL;
    }

    if (mmu_page_table_isattached(child)) {
        return VMM_ERR_FAIL;
    }

    if ((parent->level == PAGE_TABLE_LAST_LEVEL) || (child->stage != parent->stage)) {
        return VMM_ERR_FAIL;
    }

    index = mmu_level_index(map_ia, parent->level);
    pg    = &((union page *)parent->table_va)[index];

    vmm_spin_lock_irq_save(&parent->table_lock, flags);

    if (pg->bits.present) {
        vmm_spin_unlock_irq_restore(&parent->table_lock, flags);
        return VMM_ERR_FAIL;
    }

    pg->bits.paddr   = (child->table_phy_addr & PAGE_MASK) >> PAGE_SHIFT;
    pg->bits.present = 1;
    pg->bits.rw      = 1;

    /* FIXME: flush cache */

    child->parent    = parent;
    child->level     = parent->level + 1;
    child->map_ia    = map_ia & mmu_level_map_mask(parent->level);
    parent->pte_count++;
    parent->child_count++;
    list_add(&child->head, &parent->child_list);

    vmm_spin_unlock_irq_restore(&parent->table_lock, flags);

    return VMM_OK;
}

/**
 * @brief 将子页表从其父页表中摘除
 *
 * 依据 child->map_ia 在父页表中定位对应表项并清零，同时清除 child 的
 * parent 指针、递减父页表的 pte_count/child_count 并将其移出 child_list。
 * 全程持父页表自旋锁保护。
 *
 * @param child 待摘除的子页表指针，必须已挂载到父页表
 * @return 成功返回 VMM_OK；child 为空、未挂载或父表项不 present
 *         时返回 VMM_ERR_FAIL
 */
static int mmu_page_table_deattach(struct page_table *child)
{
    int                index;
    union page        *pg;
    irq_flags_t        flags;
    struct page_table *parent;

    if (!child || !mmu_page_table_isattached(child)) {
        return VMM_ERR_FAIL;
    }

    parent = child->parent;
    index  = mmu_level_index(child->map_ia, parent->level);
    pg     = &((union page *)parent->table_va)[index];

    vmm_spin_lock_irq_save(&parent->table_lock, flags);

    if (!pg->bits.present) {
        vmm_spin_unlock_irq_restore(&parent->table_lock, flags);
        return VMM_ERR_FAIL;
    }

    pg->_val      = 0x0;

    /* FIXME: flush cache */

    child->parent = NULL;
    parent->pte_count--;
    parent->child_count--;
    list_del(&child->head);

    vmm_spin_unlock_irq_restore(&parent->table_lock, flags);

    return VMM_OK;
}

/**
 * @brief 从页表控制器的空闲链表中分配一个页表并初始化
 *
 * 从 free_page_table_list 弹出首个空闲页表，递增分配计数，随后设置其
 * stage、初始层级、映射地址清零、重初始化自旋锁与子页表链表。分配的
 * 页表默认未挂载（parent 为 NULL）。
 *
 * @param ctrl 页表控制器，提供空闲页表链表与分配计数
 * @param stage 页表所属 MMU 阶段（PAGE_TABLE_STAGE_1 或 PAGE_TABLE_STAGE_2）
 * @return 成功返回页表指针；空闲链表为空（页表池耗尽）时返回 NULL
 */
struct page_table *mmu_page_table_alloc(struct page_table_ctrl *ctrl, int stage)
{
    irq_flags_t        flags;
    double_list_t     *l;
    struct page_table *page_table;

    vmm_spin_lock_irq_save(&ctrl->alloc_lock, flags);

    if (list_empty(&ctrl->free_page_table_list)) {
        vmm_spin_unlock_irq_restore(&ctrl->alloc_lock, flags);
        return NULL;
    }

    l          = list_pop(&ctrl->free_page_table_list);
    page_table = list_entry(l, struct page_table, head);
    ctrl->page_table_alloc_count++;

    vmm_spin_unlock_irq_restore(&ctrl->alloc_lock, flags);

    page_table->parent = NULL;
    page_table->stage  = stage;
    page_table->level  = PAGE_TABLE_FIRST_LEVEL;
    page_table->map_ia = 0;
    INIT_SPIN_LOCK(&page_table->table_lock);
    page_table->pte_count   = 0;
    page_table->child_count = 0;
    INIT_LIST_HEAD(&page_table->child_list);

    return page_table;
}

/**
 * @brief 释放页表：先摘除并递归释放其全部子页表，再回收到空闲链表
 *
 * 若页表已挂载则先从父表摘除；循环摘除并递归释放 child_list 中的每个
 * 子页表；然后清零表项内容、重置层级与映射地址，最后挂回控制器的
 * free_page_table_list 并递减分配计数。
 *
 * @param ctrl 页表控制器，回收时用于更新空闲链表与分配计数
 * @param page_table 待释放的页表指针
 * @return 成功返回 VMM_OK；page_table 为空或任一摘除/递归释放失败
 *         时返回对应错误码（VMM_ERR_FAIL 等）
 */
int mmu_page_table_free(struct page_table_ctrl *ctrl, struct page_table *page_table)
{
    int                rc = VMM_OK;
    irq_flags_t        flags;
    double_list_t     *l;
    struct page_table *child;

    if (!page_table) {
        return VMM_ERR_FAIL;
    }

    if (mmu_page_table_isattached(page_table)) {
        if ((rc = mmu_page_table_deattach(page_table))) {
            return rc;
        }
    }

    while (!list_empty(&page_table->child_list)) {
        l     = list_first(&page_table->child_list);
        child = list_entry(l, struct page_table, head);

        if ((rc = mmu_page_table_deattach(child))) {
            return rc;
        }

        if ((rc = mmu_page_table_free(ctrl, child))) {
            return rc;
        }
    }

    vmm_spin_lock_irq_save(&page_table->table_lock, flags);
    page_table->pte_count = 0;
    memset((void *)page_table->table_va, 0, PAGE_TABLE_SIZE);
    vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);

    page_table->level  = PAGE_TABLE_FIRST_LEVEL;
    page_table->map_ia = 0;

    vmm_spin_lock_irq_save(&ctrl->alloc_lock, flags);
    list_add_tail(&page_table->head, &ctrl->free_page_table_list);
    ctrl->page_table_alloc_count--;
    vmm_spin_unlock_irq_restore(&ctrl->alloc_lock, flags);

    return VMM_OK;
}

/**
 * @brief 获取父页表中 map_ia 对应表项所指向的子页表，必要时新建
 *
 * 按 parent->level 取出 map_ia 对应的表项快照：若已 present，则用其物理
 * 地址查找子页表并校验其 parent 是否确为父表；若未 present 且 create 为
 * 真，则分配同 stage 的新页表并挂载，挂载失败时回收该页表。
 *
 * @param ctrl 页表控制器，用于查找与分配子页表
 * @param parent 父页表指针
 * @param map_ia 决定父表项索引的映射地址
 * @param create 表项不存在时是否允许新建并挂载子页表
 * @return 成功返回子页表指针；parent 为空、表项不存在且未请求创建、
 *         查找结果与父表不匹配或分配失败时返回 NULL
 */
struct page_table *mmu_page_table_get_child(struct page_table_ctrl *ctrl, struct page_table *parent, physical_addr_t map_ia, bool create)
{
    int                rc, index;
    union page        *pg, pgt;
    irq_flags_t        flags;
    physical_addr_t    table_pa;
    struct page_table *child;

    if (!parent) {
        return NULL;
    }

    index = mmu_level_index(map_ia, parent->level);
    pg    = &((union page *)parent->table_va)[index];

    vmm_spin_lock_irq_save(&parent->table_lock, flags);
    pgt._val = pg->_val;
    vmm_spin_unlock_irq_restore(&parent->table_lock, flags);

    if (pgt.bits.present) {
        table_pa = pgt._val & PAGE_MASK;
        child    = mmu_page_table_find(ctrl, table_pa);

        if (child->parent == parent) {
            return child;
        }

        return NULL;
    }

    if (!create) {
        return NULL;
    }

    child = mmu_page_table_alloc(ctrl, parent->stage);

    if (!child) {
        return NULL;
    }

    if ((rc = mmu_page_table_attach(parent, map_ia, child))) {
        mmu_page_table_free(ctrl, child);
    }

    return child;
}

/**
 * @brief 沿页表树逐级下钻，读取地址 ia 对应的末级页表项
 *
 * 在当前页表中按 level 计算表项索引（末级页表需借助上一级索引换算表项
 * 虚拟地址）；若未到末级则通过 get_child（不创建）递归进入子页表；到达
 * 末级后在持锁状态下将页表项原值复制到 pg。
 *
 * @param ctrl 页表控制器，供查找子页表使用
 * @param page_table 当前层页表指针（递归入口通常为根页表）
 * @param ia 要查询的地址
 * @param pg 输出参数，成功时写入 ia 对应的末级页表项内容
 * @return 成功返回 VMM_OK；参数为空、表项不存在或未到末级但子页表缺失
 *         时返回 VMM_ERR_FAIL
 */
int mmu_get_page(struct page_table_ctrl *ctrl, struct page_table *page_table, physical_addr_t ia, union page *pg)
{
    int                index, pre_index;
    irq_flags_t        flags;
    union page        *pgt;
    struct page_table *child;
    virtual_addr_t     pgt_va;

    if (!page_table || !pg) {
        return VMM_ERR_FAIL;
    }

    index = mmu_level_index(ia, page_table->level);

    if (page_table->level == PAGE_TABLE_LAST_LEVEL) {
        pre_index = mmu_level_index(ia, (page_table->level - 1));
        pgt_va    = page_table->table_va + (pre_index * PAGE_SIZE);
    } else {
        pgt_va = page_table->table_va;
    }

    pgt = &((union page *)pgt_va)[index];

    vmm_spin_lock_irq_save(&page_table->table_lock, flags);

    if (!pgt->bits.present) {
        vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);
        return VMM_ERR_FAIL;
    }

    if (page_table->level < PAGE_TABLE_LAST_LEVEL) {
        vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);
        child = mmu_page_table_get_child(ctrl, page_table, ia, FALSE);

        if (!child) {
            return VMM_ERR_FAIL;
        }

        return mmu_get_page(ctrl, child, ia, pg);
    }

    pg->_val = pgt->_val;

    vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);

    return VMM_OK;
}

/**
 * @brief 取消地址 ia 的映射：清零末级页表项并回收变空的页表
 *
 * 未到末级时通过 get_child（不创建）递归进入子页表解除映射，返回后若
 * 当前页表已无表项且非根级则顺带释放；到达末级后在持锁状态下清零表项、
 * 失效对应 TLB 项并递减 pte_count，页表变空且非根级时将其释放回收。
 *
 * @param ctrl 页表控制器，供查找子页表与释放空页表使用
 * @param page_table 当前层页表指针（递归入口通常为根页表）
 * @param ia 要取消映射的地址
 * @return 成功返回 VMM_OK；页表为空、子页表缺失或末级表项原本
 *         不 present 时返回 VMM_ERR_FAIL
 */
int mmu_unmap_page(struct page_table_ctrl *ctrl, struct page_table *page_table, physical_addr_t ia)
{
    int                index, rc, pre_index;
    bool               free_page_table;
    union page        *pgt;
    irq_flags_t        flags;
    struct page_table *child;
    virtual_addr_t     pgt_va;

    if (!page_table) {
        return VMM_ERR_FAIL;
    }

    if (page_table->level < PAGE_TABLE_LAST_LEVEL) {
        child = mmu_page_table_get_child(ctrl, page_table, ia, FALSE);

        if (!child) {
            return VMM_ERR_FAIL;
        }

        rc = mmu_unmap_page(ctrl, child, ia);

        if ((page_table->pte_count == 0) && (page_table->level > PAGE_TABLE_FIRST_LEVEL)) {
            mmu_page_table_free(ctrl, page_table);
        }

        return rc;
    }

    index     = mmu_level_index(ia, page_table->level);
    pre_index = mmu_level_index(ia, (page_table->level - 1));
    pgt_va    = page_table->table_va + (pre_index * PAGE_SIZE);
    pgt       = &((union page *)pgt_va)[index];

    vmm_spin_lock_irq_save(&page_table->table_lock, flags);

    if (!pgt->bits.present) {
        vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);
        return VMM_ERR_FAIL;
    }

    pgt->_val = 0x0;

    invalidate_vaddr_tlb(ia);

    page_table->pte_count--;
    free_page_table = FALSE;

    if ((page_table->pte_count == 0) && (page_table->level > PAGE_TABLE_FIRST_LEVEL)) {
        free_page_table = TRUE;
    }

    vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);

    if (free_page_table) {
        mmu_page_table_free(ctrl, page_table);
    }

    return VMM_OK;
}

/**
 * @brief 建立地址 ia 到页表项 pg 的映射，逐级创建所需子页表
 *
 * 未到末级时通过 get_child（允许创建）获取或新建子页表并递归下钻；
 * 到达末级后在持锁状态下先清零表项再写入 pg 原值，并递增 pte_count。
 * 不覆盖已存在的映射。
 *
 * @param ctrl 页表控制器，供创建子页表使用
 * @param page_table 当前层页表指针（递归入口通常为根页表）
 * @param ia 要建立映射的地址
 * @param pg 待写入末级表项的页表项内容
 * @return 成功返回 VMM_OK；参数为空、子页表创建失败或末级表项已
 *         present 时返回 VMM_ERR_FAIL
 */
int mmu_map_page(struct page_table_ctrl *ctrl, struct page_table *page_table, physical_addr_t ia, union page *pg)
{
    int                index, pre_index;
    union page        *pgt;
    irq_flags_t        flags;
    struct page_table *child;
    virtual_addr_t     pgt_va;

    if (!page_table || !pg) {
        return VMM_ERR_FAIL;
    }

    if (page_table->level < PAGE_TABLE_LAST_LEVEL) {
        child = mmu_page_table_get_child(ctrl, page_table, ia, TRUE);

        if (!child) {
            return VMM_ERR_FAIL;
        }

        return mmu_map_page(ctrl, child, ia, pg);
    }

    index     = mmu_level_index(ia, page_table->level);
    pre_index = mmu_level_index(ia, (page_table->level - 1));
    pgt_va    = page_table->table_va + (pre_index * PAGE_SIZE);
    pgt       = &((union page *)pgt_va)[index];

    vmm_spin_lock_irq_save(&page_table->table_lock, flags);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (pgt->bits.present) {
        vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);
        return VMM_ERR_FAIL;
    }

    pgt->_val = 0x0;
    pgt->_val = pg->_val;

    /* FIXME: flush cache */

    page_table->pte_count++;

    vmm_spin_unlock_irq_restore(&page_table->table_lock, flags);

    return VMM_OK;
}
