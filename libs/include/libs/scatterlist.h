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
 * @file scatterlist.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief 分散/聚集列表（scatterlist）处理接口
 *
 * This header file is largely adapted from linux-xxx/include/linux/scatterlist.h
 *
 * The original code is licensed under the GPL.
 */

#ifndef __SCATTERLIST_H
#define __SCATTERLIST_H

#include <vmm_host_address_space.h>
#include <vmm_stdio.h>
#include <vmm_types.h>

struct scatterlist {
#ifdef CONFIG_DEBUG_SG
    uint64_t sg_magic;
#endif
    uint64_t        page_link;
    uint32_t        offset;
    uint32_t        length;
    physical_addr_t dma_address;
#ifdef CONFIG_NEED_SG_DMA_LENGTH
    uint32_t dma_length;
#endif
};

/*
 * These macros should be used after a dma_map_sg call has been done
 * to get bus addresses of each of the SG entries and their lengths.
 * You should only work with the number of sg entries pci_map_sg
 * returns, or alternatively stop on the first sg_dma_len(sg) which
 * is 0.
 */
#define sg_dma_address(sg) ((sg)->dma_address)

#ifdef CONFIG_NEED_SG_DMA_LENGTH
#define sg_dma_len(sg) ((sg)->dma_length)
#else
#define sg_dma_len(sg) ((sg)->length)
#endif

struct sg_table {
    struct scatterlist *sgl;        /* the list */
    uint32_t            nents;      /* number of mapped entries */
    uint32_t            orig_nents; /* original size of list */
};

/*
 * Notes on SG table design.
 *
 * Architectures must provide an uint64_t page_link field in the
 * scatterlist struct. We use that to place the page pointer AND encode
 * information about the sg table as well. The two lower bits are reserved
 * for this information.
 *
 * If bit 0 is set, then the page_link contains a pointer to the next sg
 * table list. Otherwise the next entry is at sg + 1.
 *
 * If bit 1 is set, then this sg entry is the last element in a list.
 *
 * See sg_next().
 *
 */

#define SG_MAGIC         0x87654321

/*
 * We overload the LSB of the page pointer to indicate whether it's
 * a valid sg entry, or whether it points to the start of a new scatterlist.
 * Those low bits are there for everyone! (thanks mason :-)
 */
#define sg_is_chain(sg)  ((sg)->page_link & 0x01)
#define sg_is_last(sg)   ((sg)->page_link & 0x02)
#define sg_chain_ptr(sg) ((struct scatterlist *)((sg)->page_link & ~0x03))

/**
 * @brief 给 SG 表项指定页地址
 *
 * @param[out] sg   SG 表项
 * @param[in]  page 页的虚拟基地址
 *
 * @details page_link 低 2 位用于存放链表/结束标记，这里保留原标记位后
 *          再与页地址合并；因此页地址必须至少 4 字节对齐，否则 BUG_ON。
 *          开启 CONFIG_DEBUG_SG 时还会校验魔数与“非链式表项”。
 *          一般应改用 sg_set_page。
 */
static inline void sg_assign_page(struct scatterlist *sg, virtual_addr_t page)
{
    uint64_t page_link = sg->page_link & 0x3;

    /*
     * In order for the low bit stealing approach to work, pages
     * must be aligned at a 32-bit boundary as a minimum.
     */
    BUG_ON((uint64_t)page & 0x03);
#ifdef CONFIG_DEBUG_SG
    BUG_ON(sg->sg_magic != SG_MAGIC);
    BUG_ON(sg_is_chain(sg));
#endif
    sg->page_link = page_link | (uint64_t)page;
}

/**
 * @brief 让 SG 表项指向指定页中的一段数据
 *
 * @param[out] sg     SG 表项
 * @param[in]  page   页的虚拟基地址（需 4 字节对齐）
 * @param[in]  len    数据长度
 * @param[in]  offset 页内偏移
 *
 * @details 组合调用 sg_assign_page 并填写 offset/length；不要在外部直接
 *          赋值 page_link 字段。
 */
static inline void sg_set_page(struct scatterlist *sg, virtual_addr_t page, uint32_t len, uint32_t offset)
{
    sg_assign_page(sg, page);
    sg->offset = offset;
    sg->length = len;
}

/**
 * @brief 取 SG 表项所指页的基地址
 *
 * @param[in] sg SG 表项
 *
 * @return 去掉低 2 位标记后的页虚拟基地址
 *
 * @details 开启 CONFIG_DEBUG_SG 时校验魔数并禁止对链式表项调用。
 */

static inline virtual_addr_t sg_page(struct scatterlist *sg)
{
#ifdef CONFIG_DEBUG_SG
    BUG_ON(sg->sg_magic != SG_MAGIC);
    BUG_ON(sg_is_chain(sg));
#endif
    return (virtual_addr_t)((sg)->page_link & ~0x3);
}

/**
 * @brief 让 SG 表项指向一段缓冲区
 *
 * @param[out] sg     SG 表项
 * @param[in]  buf    缓冲区起始地址
 * @param[in]  buflen 缓冲区长度
 *
 * @details 由 VMM_PAGE_ADDR/VMM_PAGE_OFFSET 拆出页基址与页内偏移后
 *          调用 sg_set_page。
 */
static inline void sg_set_buf(struct scatterlist *sg, const void *buf, uint32_t buflen)
{
    sg_set_page(sg, VMM_PAGE_ADDR(buf), buflen, VMM_PAGE_OFFSET(buf));
}

/*
 * Loop over each sg element, following the pointer to a new list if necessary
 */
#define for_each_sg(sglist, sg, nr, __i) for (__i = 0, sg = (sglist); __i < (nr); __i++, sg = sg_next(sg))

/**
 * @brief 把两个 scatterlist 首尾串接
 *
 * @param[in,out] prv       前一个 scatterlist
 * @param[in]     prv_nents 前一个 scatterlist 的表项数（必须 >= 1）
 * @param[in]     sgl       后一个 scatterlist
 *
 * @details 把 prv 的最后一项改造成链式表项：清空 offset/length，page_link
 *          置位 bit0 指向 sgl，并清除 bit1 的结束标记。
 *
 * @note 未定义 ARCH_HAS_SG_CHAIN 时直接 BUG()。属代码现状，本批仅登记不改。
 */
static inline void sg_chain(struct scatterlist *prv, uint32_t prv_nents, struct scatterlist *sgl)
{
#ifndef ARCH_HAS_SG_CHAIN
    BUG();
#endif

    /*
     * offset and length are unused for chain entry.  Clear them.
     */
    prv[prv_nents - 1].offset    = 0;
    prv[prv_nents - 1].length    = 0;

    /*
     * Set lowest bit to indicate a link pointer, and make sure to clear
     * the termination bit if it happens to be set.
     */
    prv[prv_nents - 1].page_link = ((uint64_t)sgl | 0x01) & ~0x02;
}

/**
 * @brief 把 SG 表项标记为表的最后一项
 *
 * @param[in,out] sg 末尾 SG 表项
 *
 * @details 置位 bit1（结束标记）并清除 bit0（链式标记），此后对该项调用
 *          sg_next 会返回 NULL。开启 CONFIG_DEBUG_SG 时校验魔数。
 */
static inline void sg_mark_end(struct scatterlist *sg)
{
#ifdef CONFIG_DEBUG_SG
    BUG_ON(sg->sg_magic != SG_MAGIC);
#endif
    /*
     * Set termination bit, clear potential chain bit
     */
    sg->page_link |= 0x02;
    sg->page_link &= ~0x01;
}

/**
 * @brief 求 SG 表项数据对应的物理地址
 *
 * @param[in] sg SG 表项
 *
 * @return 页物理基地址加上 offset
 *
 * @note 假定该页存在合法的物理映射；地址转换失败时直接 BUG()。
 *       属代码现状，本批仅登记不改。
 */
static inline physical_addr_t sg_phys(struct scatterlist *sg)
{
    physical_addr_t pa;

    if (vmm_host_virtualAddr_to_physicalAddr(sg_page(sg), &pa)) {
        BUG();
    }

    return pa + sg->offset;
}

/**
 * @brief 求 SG 表项数据对应的虚拟地址
 *
 * @param[in] sg SG 表项
 *
 * @return 页虚拟基地址加上 offset
 *
 * @details 假定该页已有有效的虚拟映射。
 */
static inline void *sg_virt(struct scatterlist *sg)
{
    return (void *)(VMM_PAGE_ADDR(sg_page(sg)) + sg->offset);
}

struct scatterlist *sg_next(struct scatterlist *);
struct scatterlist *sg_last(struct scatterlist *s, uint32_t);
void                sg_init_table(struct scatterlist *, uint32_t);
void                sg_init_one(struct scatterlist *, const void *, uint32_t);

typedef struct scatterlist *(sg_alloc_fn)(uint32_t);
typedef void(sg_free_fn)(struct scatterlist *, uint32_t);

void __sg_free_table(struct sg_table *, uint32_t, sg_free_fn *);
void sg_free_table(struct sg_table *);
int  __sg_alloc_table(struct sg_table *, uint32_t, uint32_t, sg_alloc_fn *);
int  sg_alloc_table(struct sg_table *, uint32_t);

size_t sg_copy_from_buffer(struct scatterlist *sgl, uint32_t nents, void *buf, size_t buflen);
size_t sg_copy_to_buffer(struct scatterlist *sgl, uint32_t nents, void *buf, size_t buflen);

/*
 * Maximum number of entries that will be allocated in one piece, if
 * a list larger than this is required then chaining will be utilized.
 */
#define SG_MAX_SINGLE_ALLOC (VMM_PAGE_SIZE / sizeof(struct scatterlist))

/*
 * Mapping sg iterator
 *
 * Iterates over sg entries mapping page-by-page.  On each successful
 * iteration, @miter->page points to the mapped page and
 * @miter->length bytes of data can be accessed at @miter->addr.  As
 * long as an interation is enclosed between start and stop, the user
 * is free to choose control structure and when to stop.
 *
 * @miter->consumed is set to @miter->length on each iteration.  It
 * can be adjusted if the user can't consume all the bytes in one go.
 * Also, a stopped iteration can be resumed by calling next on it.
 * This is useful when iteration needs to release all resources and
 * continue later (e.g. at the next interrupt).
 */

#define SG_MITER_ATOMIC     (1 << 0) /* use atomic context */
#define SG_MITER_TO_SG      (1 << 1) /* flush back to phys on unmap */
#define SG_MITER_FROM_SG    (1 << 2) /* nop */

struct sg_mapping_iter {
    /* the following three fields can be accessed directly */
    virtual_addr_t page;     /* currently mapped page */
    void          *addr;     /* pointer to the mapped area */
    size_t         length;   /* length of the mapped area */
    size_t         consumed; /* number of consumed bytes */

    /* these are internal states, keep away */
    struct scatterlist *__sg;     /* current entry */
    uint32_t            __nents;  /* nr of remaining entries */
    uint32_t            __offset; /* offset within sg */
    uint32_t            __flags;
};

void sg_miter_start(struct sg_mapping_iter *miter, struct scatterlist *sgl, uint32_t nents, uint32_t flags);
bool sg_miter_next(struct sg_mapping_iter *miter);
void sg_miter_stop(struct sg_mapping_iter *miter);

#endif /* __SCATTERLIST_H */
