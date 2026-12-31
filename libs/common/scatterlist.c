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
 * @file scatterlist.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 分散/聚集列表（scatterlist）辅助函数
 *
 * @details scatterlist 用“页地址 + 页内偏移 + 长度”描述一段物理不连续的
 *          缓冲区；page_link 低 2 位复用为“链式指针”和“最后一项”标记，
 *          因此多段 SG 数组可以首尾相连。struct sg_table 用 nents 记录
 *          有效表项数、orig_nents 记录整表原始表项数；映射迭代器
 *          sg_mapping_iter 则把 SG 表逐段映射成 CPU 可访问的连续区间，
 *          供拷贝、DMA 同步等场景使用。
 *
 * The source has been largely adapted from linux-xxx/lib/scatterlist.c
 *
 * Copyright (C) 2007 Jens Axboe <jens.axboe@oracle.com>
 *
 * The original code is licensed under the GPL.
 */

#include <arch_cpu_irq.h>
#include <libs/scatterlist.h>
#include <libs/stringlib.h>
#include <vmm_cache.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_stdio.h>

/**
 * @brief 返回 SG 表中的下一个表项
 *
 * @details 通常下一个表项就是 sg + 1；若下一项的 page_link 带链式标记
 *          （sg_is_chain），说明当前数组已结束，需跳到另一段 SG 数组的
 *          起始项。当前项带“最后一项”标记时返回 NULL。
 *
 * @param[in] sg 当前表项
 *
 * @return 下一个表项；当前已是最后一项时返回 NULL
 */
struct scatterlist *sg_next(struct scatterlist *sg)
{
#ifdef CONFIG_DEBUG_SG
    BUG_ON(sg->sg_magic != SG_MAGIC);
#endif

    if (sg_is_last(sg)) {
        return NULL;
    }

    sg++;

    if (unlikely(sg_is_chain(sg))) {
        sg = sg_chain_ptr(sg);
    }

    return sg;
}

/**
 * @brief 返回从 sgl 开始的 SG 表的最后一项
 *
 * @details 不定义 ARCH_HAS_SG_CHAIN 时直接按数组下标取 sgl[nents - 1]；
 *          否则用 for_each_sg 逐项遍历到末尾。开销为 O(nents)，只适合
 *          偶尔使用。
 *
 * @param[in] sgl   起始表项，不要求是整张表的第一项
 * @param[in] nents 从 sgl 起的表项个数，必须大于 0
 *
 * @return 最后一个表项
 */
struct scatterlist *sg_last(struct scatterlist *sgl, uint32_t nents)
{
#ifndef ARCH_HAS_SG_CHAIN
    struct scatterlist *ret = &sgl[nents - 1];
#else
    struct scatterlist *sg, *ret = NULL;
    uint32_t            i;

    for_each_sg(sgl, sg, nents, i) ret = sg;

#endif
#ifdef CONFIG_DEBUG_SG
    BUG_ON(sgl[0].sg_magic != SG_MAGIC);
    BUG_ON(!sg_is_last(ret));
#endif
    return ret;
}

/**
 * @brief 初始化一张 SG 表
 *
 * @details 把 nents 个表项全部清零，开启 CONFIG_DEBUG_SG 时逐项填写
 *          sg_magic 魔数，最后给最后一项打上“结束”标记。若表是多段
 *          链式结构的一部分，只能对整张表的最后一段调用本函数。
 *
 * @param[out] sgl   表项数组
 * @param[in]  nents 表项个数，必须大于 0
 *
 * @note nents 为 0 时会对 sgl[-1] 调用 sg_mark_end，越界写内存；
 *       __sg_alloc_table 在 nents 为 0 时也会走到这里。
 *       属代码现状，本批仅登记不改。
 */
void sg_init_table(struct scatterlist *sgl, uint32_t nents)
{
    memset(sgl, 0, sizeof(*sgl) * nents);
#ifdef CONFIG_DEBUG_SG
    {
        uint32_t i;

        for (i = 0; i < nents; i++) {
            sgl[i].sg_magic = SG_MAGIC;
        }
    }
#endif
    sg_mark_end(&sgl[nents - 1]);
}

/**
 * @brief 用一段缓冲区初始化只有一个表项的 SG 表
 *
 * @details 先把 sg 初始化为单表项表并打结束标记，再让该表项指向
 *          [buf, buf + buflen)。
 *
 * @param[out] sg     待初始化的表项
 * @param[in]  buf    数据缓冲区虚拟地址
 * @param[in]  buflen 数据字节数
 */
void sg_init_one(struct scatterlist *sg, const void *buf, uint32_t buflen)
{
    sg_init_table(sg, 1);
    sg_set_buf(sg, buf, buflen);
}

/**
 * @brief SG 表的默认分配器
 *
 * @details 用 vmm_malloc 申请 nents 个表项，不负责清零。
 *
 * @param[in] nents 需要分配的表项个数
 *
 * @return 成功返回表项数组；内存不足返回 NULL
 */
static struct scatterlist *sg_kmalloc(uint32_t nents)
{
    return vmm_malloc(nents * sizeof(struct scatterlist));
}

/**
 * @brief SG 表的默认释放器
 *
 * @details 交还 vmm_malloc 分配的表项数组。
 *
 * @param[in] sg    待释放的表项数组
 * @param[in] nents 表项个数（本实现未使用）
 */
static void sg_kfree(struct scatterlist *sg, uint32_t nents)
{
    vmm_free(sg);
}

/**
 * @brief 释放链式 SG 表占用的所有分段
 *
 * @details 从 table->sgl 开始，每次按 max_ents 个表项为一段：段内最后一
 *          项若为链式指针则取出下一段地址，同时该末项不计入有效表项数，
 *          然后调用 free_fn 释放本段，直到 orig_nents 归零。最后把
 *          table->sgl 置 NULL。
 *
 * @param[in,out] table    待释放的 SG 表头
 * @param[in]     max_ents 分配时每段的最大表项数，必须与分配时一致
 * @param[in]     free_fn  分段释放函数
 */
void __sg_free_table(struct sg_table *table, uint32_t max_ents, sg_free_fn *free_fn)
{
    struct scatterlist *sgl, *next;

    if (unlikely(!table->sgl)) {
        return;
    }

    sgl = table->sgl;

    while (table->orig_nents) {
        uint32_t alloc_size = table->orig_nents;
        uint32_t sg_size;

        /*
         * If we have more than max_ents segments left,
         * then assign 'next' to the sg table after the current one.
         * sg_size is then one less than alloc size, since the last
         * element is the chain pointer.
         */
        if (alloc_size > max_ents) {
            next       = sg_chain_ptr(&sgl[max_ents - 1]);
            alloc_size = max_ents;
            sg_size    = alloc_size - 1;
        } else {
            sg_size = alloc_size;
            next    = NULL;
        }

        table->orig_nents -= sg_size;
        free_fn(sgl, alloc_size);
        sgl = next;
    }

    table->sgl = NULL;
}

/**
 * @brief 释放由 sg_alloc_table 分配的 SG 表
 *
 * @details 以 SG_MAX_SINGLE_ALLOC 和默认释放器 sg_kfree 转调
 *          __sg_free_table。
 *
 * @param[in,out] table 待释放的 SG 表头
 */
void sg_free_table(struct sg_table *table)
{
    __sg_free_table(table, SG_MAX_SINGLE_ALLOC, sg_kfree);
}

/**
 * @brief 用指定分配器创建链式 SG 表
 *
 * @details 每段最多 max_ents 个表项，段内最后一项留作指向下一段的链式
 *          指针（因此实际可存 max_ents - 1 个数据项），最后一段用
 *          sg_mark_end 标记结束。table->nents 与 orig_nents 记录已建立的
 *          数据项总数。任一段分配失败时，若已有前一段，则把其末项从
 *          计数中剔除（该末项没有用于链接），随后返回错误。
 *
 * @param[out] table    待填充的 SG 表头
 * @param[in]  nents    需要的数据项总数
 * @param[in]  max_ents 每段最大表项数
 * @param[in]  alloc_fn 分段分配函数
 *
 * @return 成功返回 0；分配失败返回 VMM_ERR_NOMEM，此时调用者需用
 *         __sg_free_table 清理已分配的分段
 */
int __sg_alloc_table(struct sg_table *table, uint32_t nents, uint32_t max_ents, sg_alloc_fn *alloc_fn)
{
    struct scatterlist *sg, *prv;
    uint32_t            left;

#ifndef ARCH_HAS_SG_CHAIN
    BUG_ON(nents > max_ents);
#endif

    memset(table, 0, sizeof(*table));

    left = nents;
    prv  = NULL;

    do {
        uint32_t sg_size, alloc_size = left;

        if (alloc_size > max_ents) {
            alloc_size = max_ents;
            sg_size    = alloc_size - 1;
        } else {
            sg_size = alloc_size;
        }

        left -= sg_size;

        sg = alloc_fn(alloc_size);

        if (unlikely(!sg)) {
            /*
             * Adjust entry count to reflect that the last
             * entry of the previous table won't be used for
             * linkage.  Without this, sg_kfree() may get
             * confused.
             */
            if (prv) {
                table->nents = ++table->orig_nents;
            }

            return VMM_ERR_NOMEM;
        }

        sg_init_table(sg, alloc_size);
        table->nents = table->orig_nents += sg_size;

        /*
         * If this is the first mapping, assign the sg table header.
         * If this is not the first mapping, chain previous part.
         */
        if (prv) {
            sg_chain(prv, max_ents, sg);
        } else {
            table->sgl = sg;
        }

        /*
         * If no more entries after this one, mark the end
         */
        if (!left) {
            sg_mark_end(&sg[sg_size - 1]);
        }

        prv = sg;
    } while (left);

    return 0;
}

/**
 * @brief 分配并初始化 SG 表
 *
 * @details 数据项超过 SG_MAX_SINGLE_ALLOC 时自动建立链式多段表；失败
 *          时会顺手调用 __sg_free_table 回收已分配的分段。
 *
 * @param[out] table 待填充的 SG 表头
 * @param[in]  nents 需要的数据项个数
 *
 * @return 成功返回 0；内存不足返回 VMM_ERR_NOMEM
 */
int sg_alloc_table(struct sg_table *table, uint32_t nents)
{
    int ret;

    ret = __sg_alloc_table(table, nents, SG_MAX_SINGLE_ALLOC, sg_kmalloc);

    if (unlikely(ret)) {
        __sg_free_table(table, SG_MAX_SINGLE_ALLOC, sg_kfree);
    }

    return ret;
}

/**
 * @brief 初始化 SG 映射迭代器
 *
 * @details 清零迭代器，记录起始表项与表项数，并保存方向标志；flags 必须
 *          至少包含 SG_MITER_TO_SG 或 SG_MITER_FROM_SG 之一，否则触发
 *          告警。迭代器每次把表项中的一段映射为一段连续的虚拟地址。
 *
 * @param[out] miter 迭代器
 * @param[in]  sgl   SG 表起始项
 * @param[in]  nents 表项个数
 * @param[in]  flags SG_MITER_* 标志组合
 */
void sg_miter_start(struct sg_mapping_iter *miter, struct scatterlist *sgl, uint32_t nents, uint32_t flags)
{
    memset(miter, 0, sizeof(struct sg_mapping_iter));

    miter->__sg     = sgl;
    miter->__nents  = nents;
    miter->__offset = 0;
    WARN_ON(!(flags & (SG_MITER_TO_SG | SG_MITER_FROM_SG)));
    miter->__flags = flags;
}

/**
 * @brief 让迭代器前进到下一段可访问的连续区间
 *
 * @details 先结束上一次映射（回写已消费字节与 cache 刷新），若当前表项
 *          剩余长度为 0 则沿 sg_next 找到下一个非空表项。然后计算该表项
 *          在当前页内的偏移，返回长度为“表项剩余长度”与“到页尾的距离”
 *          中的较小值，并给出段起始虚拟地址与所属页。
 *
 * @param[in,out] miter 迭代器
 *
 * @return 还有可映射区间返回 true；已遍历完所有表项返回 false
 */
bool sg_miter_next(struct sg_mapping_iter *miter)
{
    uint32_t off, len;

    /* check for end and drop resources from the last iteration */
    if (!miter->__nents) {
        return false;
    }

    sg_miter_stop(miter);

    /* get to the next sg if necessary.  __offset is adjusted by stop */
    while (miter->__offset == miter->__sg->length) {
        if (--miter->__nents) {
            miter->__sg     = sg_next(miter->__sg);
            miter->__offset = 0;
        } else {
            return false;
        }
    }

    /* map the next page */
    off         = miter->__sg->offset + miter->__offset;
    len         = miter->__sg->length - miter->__offset;

    miter->page = VMM_PAGE_NTH(sg_page(miter->__sg), off >> VMM_PAGE_SHIFT);
    off &= ~VMM_PAGE_MASK;
    miter->length   = min_t(uint32_t, len, VMM_PAGE_SIZE - off);
    miter->consumed = miter->length;

    miter->addr     = (void *)(miter->page + off);

    return true;
}

/**
 * @brief 结束当前映射，释放本次迭代占用的资源
 *
 * @details 把已消费字节数累加到表项内偏移；方向为 SG_MITER_TO_SG 时
 *          刷新数据所在页的 cache；原子模式下检查中断确实处于关闭状态。
 *          之后清空 page/addr/length/consumed，迭代器可以再次调用
 *          sg_miter_next 继续。
 *
 * @param[in,out] miter 迭代器
 */
void sg_miter_stop(struct sg_mapping_iter *miter)
{
    WARN_ON(miter->consumed > miter->length);

    /* drop resources from the last iteration */
    if (miter->addr) {
        miter->__offset += miter->consumed;

        if (miter->__flags & SG_MITER_TO_SG) {
            vmm_flush_dcache_page(miter->page);
        }

        if (miter->__flags & SG_MITER_ATOMIC) {
            WARN_ON(!arch_cpu_irq_disabled());
        }

        miter->page     = (virtual_addr_t)NULL;
        miter->addr     = NULL;
        miter->length   = 0;
        miter->consumed = 0;
    }
}

/**
 * @brief 在线性缓冲区与 SG 表之间拷贝数据
 *
 * @details 以原子模式启动映射迭代器，逐段调用 sg_miter_next，每段拷贝
 *          “段长度”与“剩余待拷字节数”的较小值，直到缓冲区写满或 SG 表
 *          遍历完；整个拷贝过程关闭中断。
 *
 * @param[in]  sgl       SG 表起始项
 * @param[in]  nents     表项个数
 * @param[in,out] buf    线性缓冲区
 * @param[in]  buflen    缓冲区字节数，即最多拷贝的字节数
 * @param[in]  to_buffer 非 0 表示从 SG 表拷到 buf，0 表示从 buf 拷到 SG 表
 *
 * @return 实际拷贝的字节数
 *
 * @note 偏移量 offset 用 uint32_t 记录，而 buflen 是 size_t：单次拷贝
 *       超过 4GB 时 offset 会回绕并重复写入错误位置。属代码现状，本批仅登记不改。
 */
static size_t sg_copy_buffer(struct scatterlist *sgl, uint32_t nents, void *buf, size_t buflen, int to_buffer)
{
    uint32_t               offset = 0;
    struct sg_mapping_iter miter;
    uint64_t               flags;
    uint32_t               sg_flags = SG_MITER_ATOMIC;

    if (to_buffer) {
        sg_flags |= SG_MITER_FROM_SG;
    } else {
        sg_flags |= SG_MITER_TO_SG;
    }

    sg_miter_start(&miter, sgl, nents, sg_flags);

    arch_cpu_irq_save(flags);

    while (sg_miter_next(&miter) && offset < buflen) {
        uint32_t len;

        len = min(miter.length, buflen - offset);

        if (to_buffer) {
            memcpy(buf + offset, miter.addr, len);
        } else {
            memcpy(miter.addr, buf + offset, len);
        }

        offset += len;
    }

    sg_miter_stop(&miter);

    arch_cpu_irq_restore(flags);
    return offset;
}

/**
 * @brief 把线性缓冲区的数据拷贝到 SG 表
 *
 * @details 以 to_buffer = 0 调用 sg_copy_buffer，数据从 buf 流向 SG 表
 *          各表项。
 *
 * @param[in] sgl    SG 表起始项
 * @param[in] nents  表项个数
 * @param[in] buf    源缓冲区
 * @param[in] buflen 最多拷贝的字节数
 *
 * @return 实际拷贝的字节数
 */
size_t sg_copy_from_buffer(struct scatterlist *sgl, uint32_t nents, void *buf, size_t buflen)
{
    return sg_copy_buffer(sgl, nents, buf, buflen, 0);
}

/**
 * @brief 把 SG 表中的数据拷贝到线性缓冲区
 *
 * @details 以 to_buffer = 1 调用 sg_copy_buffer，数据从 SG 表各表项流向
 *          buf。
 *
 * @param[in]  sgl    SG 表起始项
 * @param[in]  nents  表项个数
 * @param[out] buf    目标缓冲区
 * @param[in]  buflen 最多拷贝的字节数
 *
 * @return 实际拷贝的字节数
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









size_t sg_copy_to_buffer(struct scatterlist *sgl, uint32_t nents, void *buf, size_t buflen)
{
    return sg_copy_buffer(sgl, nents, buf, buflen, 1);
}
