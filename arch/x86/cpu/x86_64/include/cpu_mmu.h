/**
 * Copyright (c) 2010-2020 Himanshu Chauhan.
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
 * @file cpu_mmu.h
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief x86_64 MMU：四级页表布局常量、页表项与段选择子定义
 *
 * @details 给出启动代码（start.S）也要使用的页表层级移位与掩码、各根
 *          页表所占页数与代码/数据/TSS 段选择子；C 代码部分额外定义
 *          32 位与 64 位页表项联合、页表节点 struct page_table、段属性
 *          与段选择子结构，以及一批页表项属性的读写内联辅助函数。
 */

#ifndef __CPU_MMU_H_
#define __CPU_MMU_H_

/** @name 启动阶段静态页表与各保留区的页数
 * @{
 */
#define NR_PML4_PAGES    1    /**< PML4 根页表页数，CR3 指向此处 */
#define NR_PGDP_PAGES    4    /**< PDPT 级页表页数 */
#define NR_PGDI_PAGES    8    /**< PD 级页表页数 */
#define NR_PGTI_PAGES    32   /**< PT 级页表页数 */
#define NR_IODEV_PAGES   4    /**< 为 iODEV 映射保留的页数 */
/** @} */

/** @name 宿主 GDT 中固定使用的段选择子
 * @{
 */
#define VMM_CODE_SEG_SEL 0x08 /**< 64 位代码段选择子（GDT 第 1 项） */
#define VMM_DATA_SEG_SEL 0x10 /**< 数据段选择子（GDT 第 2 项） */
#define VMM_TSS_SEG_SEL  0x18 /**< TSS 段选择子（GDT 第 3 项） */
/** @} */

/*
 * Bit width and mask for 4 tree levels used in
 * virtual address mapping. 4 tree levels, 9 bit
 * each cover 36-bit of virtual address and reset
 * of the lower 12-bits out of total 48 bits are
 * used as is for page offset.
 *
 *   63-48   47-39  38-30  29-21  20-12   11-0
 * +---------------------------------------------+
 * | UNSED | PML4 | PGDP | PGDI | PGTI | PG OFSET|
 * +---------------------------------------------+
 */
/** @name 页表索引位宽与掩码
 * @{
 */
#define PGTREE_BIT_WIDTH 9     /**< 每级页表索引占 9 位（512 项） */
#if !defined(__ASSEMBLY__)
#define PGTREE_MASK ~((0x01UL << PGTREE_BIT_WIDTH) - 1) /**< 保留除低 9 位索引外的位 */
#else
#define PGTREE_MASK ~((0x01 << PGTREE_BIT_WIDTH) - 1) /**< 汇编版本：无 long 后缀，位宽相同 */
#endif
/** @} */

/** @name PML4（第 0 级，47:39 位）
 * @{
 */
#define PML4_SHIFT    39     /**< 取出 PML4 索引所需的右移位数 */
#define PML4_MASK     (PGTREE_MASK << PML4_SHIFT)     /**< 虚拟地址中的 PML4 索引字段掩码 */
#define PML4_MAP_MASK (~((1ULL << PML4_SHIFT) - 1))   /**< 按 PML4 表项覆盖区间（512GB）对齐的掩码 */
/** @} */

/** @name PDPT（第 1 级，38:30 位）
 * @{
 */
#define PGDP_SHIFT    30     /**< 取出 PDPT 索引所需的右移位数 */
#define PGDP_MASK     (PGTREE_MASK << PGDP_SHIFT)     /**< 虚拟地址中的 PDPT 索引字段掩码 */
#define PGDP_MAP_MASK (~((1ULL << PGDP_SHIFT) - 1))   /**< 按 PDPT 表项覆盖区间（1GB）对齐的掩码 */
/** @} */

/** @name PD（第 2 级，29:21 位）
 * @{
 */
#define PGDI_SHIFT    21     /**< 取出 PD 索引所需的右移位数 */
#define PGDI_MASK     (PGTREE_MASK << PGDI_SHIFT)     /**< 虚拟地址中的 PD 索引字段掩码 */
#define PGDI_MAP_MASK (~((1ULL << PGDI_SHIFT) - 1))   /**< 按 PD 表项覆盖区间（2MB）对齐的掩码 */
/** @} */

/** @name PT（第 3 级，20:12 位）
 * @{
 */
#define PGTI_SHIFT    12     /**< 取出 PT 索引所需的右移位数 */
#define PGTI_MASK     (PGTREE_MASK << PGTI_SHIFT)     /**< 虚拟地址中的 PT 索引字段掩码 */
#define PGTI_MAP_MASK (~((1ULL << PGTI_SHIFT) - 1))   /**< 按 PT 表项覆盖区间（4KB）对齐的掩码 */
/** @} */

/** @name 页大小与页对齐掩码
 * @{
 */
#define PAGE_SHIFT    12     /**< 页内偏移位数 */
#define PAGE_SIZE     (0x01 << PAGE_SHIFT) /**< 页大小（4KB） */
#define PAGE_MASK     ~(PAGE_SIZE - 1)     /**< 去掉页内偏移后的页对齐掩码 */
/** @} */

#if !defined(__ASSEMBLY__)

#include <libs/list.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

/** @brief 宿主页表控制器，管理宿主地址空间的四级页表池与映射操作 */
extern struct page_table_ctrl host_page_table_ctl;

/** @name 各尺寸页的字节数
 * @{
 */
#define PAGE_SIZE_1G (0x40000000UL) /**< 1GB 大页尺寸 */
#define PAGE_SIZE_2M (0x200000UL)    /**< 2MB 大页尺寸 */
#define PAGE_SIZE_4K (0x1000UL)      /**< 4KB 常规页尺寸 */
/** @} */

/**
 * @brief 使指定虚拟地址对应的 TLB 表项失效
 *
 * 通过 invlpg 指令刷新该虚拟地址所在页的 TLB 表项。
 *
 * @param vaddr 需要刷新 TLB 表项的虚拟地址
 */
static inline void invalidate_vaddr_tlb(virtual_addr_t vaddr)
{
    __asm__ __volatile__("invlpg (%0)\n\t" ::"r"(vaddr) : "memory");
}

/**
 * @brief 32 位（非 PAE）页表项
 *
 * @details 既可整体读写 _val，也可按位域访问属性与 20 位页框号；
 *          用于客户机影子页表以及 real-mode paging 的表项操作。
 *          位域名 priviledge 为历史拼写，实际含义是特权级（U/S）。
 */
union page32 {
    uint32_t _val; /**< 页表项整体 32 位值 */

    struct {
        uint32_t present       : 1; /**< 存在位 P */
        uint32_t rw            : 1; /**< 读写位 R/W，1 表示可写 */
        uint32_t priviledge    : 1; /**< 特权级位 U/S，1 表示用户态可用 */
        uint32_t write_through : 1; /**< 写穿透位 WT */
        uint32_t cache_disable : 1; /**< 禁缓存位 CD */
        uint32_t accessed      : 1; /**< 访问位 A */
        uint32_t dirty         : 1; /**< 脏位 D */
        uint32_t pat           : 1; /**< 页属性位 PAT */
        uint32_t global        : 1; /**< 全局位 G */
        uint32_t avl           : 3; /**< 供系统软件使用的可用位 */
        uint32_t paddr         : 20; /**< 页框物理地址（高 20 位） */
    };
};

/**
 * @brief 64 位（x86_64 四级页表）页表项
 *
 * @details 属性位与 union page32 布局一致，页框号扩展到 40 位，
 *          并在最高位提供 NX（禁止执行）控制。
 */
union page {
    uint64_t _val; /**< 页表项整体 64 位值 */

    struct {
        uint64_t present           : 1; /**< 存在位 P */
        uint64_t rw                : 1; /**< 读写位 R/W，1 表示可写 */
        uint64_t priviledge        : 1; /**< 特权级位 U/S，1 表示用户态可用 */
        uint64_t write_through     : 1; /**< 写穿透位 WT */
        uint64_t cache_disable     : 1; /**< 禁缓存位 CD */
        uint64_t accessed          : 1; /**< 访问位 A */
        uint64_t dirty             : 1; /**< 脏位 D */
        uint64_t pat               : 1; /**< 页属性位 PAT（大页时含义不同） */
        uint64_t global            : 1; /**< 全局位 G */
        uint64_t ignored           : 3; /**< 硬件忽略的可用位 */
        uint64_t paddr             : 40; /**< 页框物理地址（最高支持 52 位） */
        uint64_t reserved          : 11; /**< 保留位，必须为 0 */
        uint64_t execution_disable : 1; /**< NX 位，1 表示禁止取指执行 */
    } bits;
};

/** @brief 页表项低 12 位属性位的掩码（PAGE_MASK 取反） */
#define PGPROT_MASK (~PAGE_MASK)

/* Page Helpers */
/**
 * @brief 判断页表项是否为只读
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 可写权限位 rw 为 0（只读）时返回 TRUE，否则返回 FALSE
 */
static inline bool PageReadOnly(union page32 *pg)
{
    return (!pg->rw);
}

/**
 * @brief 判断页表项是否存在（有效）
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 存在位 present 为 1 时返回 TRUE，否则返回 FALSE
 */
static inline bool PagePresent(union page32 *pg)
{
    return (pg->present);
}

/**
 * @brief 判断页表项是否为全局页表项
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 全局位 global 为 1 时返回 TRUE，否则返回 FALSE
 */
static inline bool PageGlobal(union page32 *pg)
{
    return (pg->global);
}

/**
 * @brief 判断页表项对应的页是否可缓存
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 禁缓存位 cache_disable 为 0（可缓存）时返回 TRUE，否则返回 FALSE
 */
static inline bool PageCacheable(union page32 *pg)
{
    return (!pg->cache_disable);
}

/**
 * @brief 判断页表项是否被标记为脏
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 脏位 dirty 为 1 时返回 TRUE，否则返回 FALSE
 */
static inline bool PageDirty(union page32 *pg)
{
    return (pg->dirty);
}

/**
 * @brief 判断页表项是否已被访问
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 访问位 accessed 为 1 时返回 TRUE，否则返回 FALSE
 */
static inline bool PageAccessed(union page32 *pg)
{
    return (pg->accessed);
}

/**
 * @brief 判断页表项是否使用写穿透缓存属性
 *
 * @param pg 待检查的 32 位页表项指针
 * @return 写穿透位 write_through 为 1 时返回 TRUE，否则返回 FALSE
 */
static inline bool PageWriteThrough(union page32 *pg)
{
    return (pg->write_through);
}

/**
 * @brief 将页表项设为只读
 *
 * @param pg 待修改的 32 位页表项指针；清除可写权限位 rw
 */
static inline void SetPageReadOnly(union page32 *pg)
{
    pg->rw = 0;
}

/**
 * @brief 将页表项设为可读写
 *
 * @param pg 待修改的 32 位页表项指针；置位可写权限位 rw
 */
static inline void SetPageReadWrite(union page32 *pg)
{
    pg->rw = 1;
}

/**
 * @brief 置位页表项的存在位，使页表项有效
 *
 * @param pg 待修改的 32 位页表项指针；置位存在位 present
 */
static inline void SetPagePresent(union page32 *pg)
{
    pg->present = 1;
}

/**
 * @brief 清除页表项的存在位，使页表项无效
 *
 * @param pg 待修改的 32 位页表项指针；清除存在位 present
 */
static inline void SetPageAbsent(union page32 *pg)
{
    pg->present = 0;
}

/**
 * @brief 将页表项设为全局页表项
 *
 * @param pg 待修改的 32 位页表项指针；置位全局位 global
 */
static inline void SetPageGlobal(union page32 *pg)
{
    pg->global = 1;
}

/**
 * @brief 将页表项设为进程局部（非全局）页表项
 *
 * @param pg 待修改的 32 位页表项指针；清除全局位 global
 */
static inline void SetPageLocal(union page32 *pg)
{
    pg->global = 0;
}

/**
 * @brief 将页表项对应页的缓存属性设为可缓存
 *
 * @param pg 待修改的 32 位页表项指针；清除禁缓存位 cache_disable
 */
static inline void SetPageCacheable(union page32 *pg)
{
    pg->cache_disable = 0;
}

/**
 * @brief 将页表项对应页的缓存属性设为不可缓存
 *
 * @param pg 待修改的 32 位页表项指针；置位禁缓存位 cache_disable
 */
static inline void SetPageUncacheable(union page32 *pg)
{
    pg->cache_disable = 1;
}

/**
 * @brief 将页表项标记为脏
 *
 * @param pg 待修改的 32 位页表项指针；置位脏位 dirty
 */
static inline void SetPageDirty(union page32 *pg)
{
    pg->dirty = 1;
}

/**
 * @brief 清除页表项的脏标记（标记为干净）
 *
 * @param pg 待修改的 32 位页表项指针；清除脏位 dirty
 */
static inline void SetPageWashed(union page32 *pg)
{
    pg->dirty = 0;
}

/**
 * @brief 置位页表项的访问位
 *
 * @param pg 待修改的 32 位页表项指针；置位访问位 accessed
 */
static inline void SetPageAccessed(union page32 *pg)
{
    pg->accessed = 1;
}

/**
 * @brief 清除页表项的访问位
 *
 * @param pg 待修改的 32 位页表项指针；清除访问位 accessed
 */
static inline void SetPageUnaccessed(union page32 *pg)
{
    pg->accessed = 0;
}

/**
 * @brief 将页表项的缓存属性设为写穿透
 *
 * @param pg 待修改的 32 位页表项指针；置位写穿透位 write_through
 */
static inline void SetPageWriteThrough(union page32 *pg)
{
    pg->write_through = 1;
}

/**
 * @brief 取消页表项的写穿透缓存属性
 *
 * @param pg 待修改的 32 位页表项指针；清除写穿透位 write_through
 */
static inline void SetPageNoWriteThrough(union page32 *pg)
{
    pg->write_through = 0;
}

/**
 * @brief 设置页表项的权限位与缓存属性位
 *
 * 先按 PGPROT_MASK 清除低 12 位属性位（保留页帧地址），再并入新的属性值。
 *
 * @param pg 待修改的 32 位页表项指针
 * @param pgprot 写入低 12 位的新属性值（权限位与缓存属性）
 */
static inline void SetPageProt(union page32 *pg, uint32_t pgprot)
{
    pg->_val &= ~PGPROT_MASK;
    pg->_val |= pgprot;
}

/**
 * @brief 页表节点（一张页表的元数据）
 *
 * @details 描述页表树中的一个节点：所属层级与 MMU 阶段、父节点、表体
 *          的虚实地址、已用表项计数与子页表链表。节点本身从
 *          struct page_table_ctrl 的空闲链表分配，表体（table_va）另占
 *          一页。
 */
struct page_table {
    double_list_t      head;            /**< 挂入空闲/在用链表的双链表节点 */
    struct page_table *parent;          /**< 上一级页表节点，根节点为空 */
    int                level;           /**< 页表层级（0 为 PML4，3 为末级 PT） */
    int                stage;           /**< MMU 阶段（PAGE_TABLE_STAGE_1/2） */
    physical_addr_t    map_ia;          /**< 该页表所覆盖区间的起始地址 */
    physical_addr_t    table_phy_addr;  /**< 表体的宿主物理地址（写入上级表项） */
    vmm_spinlock_t     table_lock; /*< Lock to protect table contents,
                          entry_cnt, child_count, and child_list
                      */
    virtual_addr_t     table_va;        /**< 表体的宿主虚拟地址 */
    uint32_t           pte_count;       /**< 已使用的表项数量 */
    uint32_t           child_count;     /**< 已挂载的子页表数量 */
    double_list_t      child_list;      /**< 子页表节点链表头 */
};

/**
 * @brief 段描述符的 16 位属性字段（VMCB/VMCS 中的 access rights 格式）
 *
 * @details 与 x86 段描述符低 16 位属性一致，供段选择子缓存与
 *          VM 控制块直接使用。
 */
union seg_attrs {
    uint16_t bytes; /**< 属性整体 16 位值 */

    struct {
        uint16_t type : 4; /**< 段类型（代码/数据/系统段的 4 位编码） */
        uint16_t s    : 1; /**< 描述符类型：0 为系统段，1 为代码/数据段 */
        uint16_t dpl  : 2; /**< 描述符特权级 0~3 */
        uint16_t p    : 1; /**< 存在位 */
        uint16_t avl  : 1; /**< 供系统软件使用的可用位 */
        uint16_t l    : 1; /**< 64 位代码段标志（长模式） */
        uint16_t db   : 1; /**< 默认操作大小：0 为 16 位，1 为 32 位 */
        uint16_t g    : 1; /**< 粒度：0 为字节，1 为 4KB */
    } fields;
} __packed;

/**
 * @brief 段选择子及其缓存属性
 *
 * @details VMCB 的段保存区按此布局存放各段，SVM 进入/退出客户机时由
 *          硬件自动装载与保存。
 */
struct seg_selector {
    uint16_t        sel;   /**< 段选择子（16 位） */
    union seg_attrs attrs; /**< 段属性（access rights） */
    uint32_t        limit; /**< 段界限 */
    uint64_t        base;  /**< 段基址 */
} __packed;

/**
 * @brief 打印段选择子及其属性字段
 *
 * 输出段选择子的选择符、段界限、基地址和各项属性
 * （G/DB/L/AVL/P/DPL/S/Type）。
 *
 * @param seg_name 打印时使用的段名称前缀（如 "CS"、"SS"）
 * @param ss 待打印的段选择子结构指针
 */
static inline void dump_seg_selector(const char *seg_name, struct seg_selector *ss)
{
    vmm_printf(
        "%-6s: Sel: 0x%08x Limit: 0x%08x Base: 0x%08lx (G: %2u DB: %2u L: %2u AVL: %2u P: %2u DPL: %2u S: %2u Type: %2d)\n", seg_name, ss->sel,
        ss->limit, ss->base, ss->attrs.fields.g, ss->attrs.fields.db, ss->attrs.fields.l, ss->attrs.fields.avl, ss->attrs.fields.p,
        ss->attrs.fields.dpl, ss->attrs.fields.s, ss->attrs.fields.type);
}

#endif

#endif /* __CPU_MMU_H_ */
