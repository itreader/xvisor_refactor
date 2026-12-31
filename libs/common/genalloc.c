/**
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 *
 * Basic general purpose allocator for managing special purpose
 * memory, for example, memory that is not managed by the regular
 * kmalloc/kfree interface.  Uses for this includes on-device special
 * memory, uncached memory etc.
 *
 * It is safe to use the allocator in NMI handlers and other special
 * unblockable contexts that could otherwise deadlock on locks.  This
 * is implemented by using atomic operations and retries on any
 * conflicts.  The disadvantage is that there may be livelocks in
 * extreme cases.  For better scalability, one allocator can be used
 * for each CPU.
 *
 * The lockless operation only works if there is enough memory
 * available.  If new memory is added to the pool a lock has to be
 * still taken.  So any user relying on locklessness has to ensure
 * that sufficient memory is preallocated.
 *
 * The basic atomic operation of this allocator is cmpxchg on long.
 * On architectures that don't have NMI-safe cmpxchg implementation,
 * the allocator can NOT be used in NMI handler.  So code uses the
 * allocator in NMI handler should depend on
 * CONFIG_ARCH_HAVE_NMI_SAFE_CMPXCHG.
 *
 * Copyright 2005 (C) Jes Sorensen <jes@trained-monkey.org>
 *
 * This source code is licensed under the GNU General Public License,
 * Version 2.  See the file COPYING for more details.
 *
 * @file genalloc.c
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief 专用内存池管理（genalloc）实现
 *
 * @details 每个池由若干 chunk（一段连续虚拟内存加一张位图）组成，位图
 *          每一位代表 2^min_alloc_order 字节，1 表示已占用。分配时按
 *          chunk 顺序在位图中寻找连续空闲位，并尽量用无锁方式置位，
 *          因此可在 NMI 等不可阻塞上下文中使用；但 chunk 的增删仍需要
 *          持池锁。注意本文中的 cmpxchg 为本地软件实现。
 */

#include <arch_barrier.h>
#include <asm/atomic.h>
#include <libs/bitmap.h>
#include <libs/genalloc.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_device_tree.h>
#include <vmm_heap.h>
#include <vmm_spinlocks.h>

/**
 * @brief 对不支持的 cmpxchg 宽度触发内核 BUG
 *
 * @details 在 __cmpxchg_mb 遇到非法 size 时被调用，用于在编译期或运行期
 *          尽早暴露宽度错误。
 *
 * @param[in] ptr 出错时被比较的地址，仅用于定位问题，函数内未使用
 */
void wrong_size_cmpxchg(volatile void *ptr)
{
    BUG();
}

/**
 * @brief 按指定宽度比较并交换内存中的值
 *
 * @details 按 size（1/2/4/8 字节）读出 ptr 当前值，与 old 相等时写回
 *          new，最后返回读取到的旧值。size 不合法时调用
 *          wrong_size_cmpxchg 触发 BUG。
 *
 * @param[in,out] ptr  目标地址
 * @param[in]     old  期望的旧值
 * @param[in]     new  需要写入的新值
 * @param[in]     size 操作宽度（字节数），仅支持 1、2、4、8
 *
 * @return ptr 在操作前的值
 *
 * @note 实现只是普通的读-比较-写，没有使用架构原子指令或内存屏障，
 *       多处理器并发时不具备原子性，与文件头描述的 lockless 语义不符。
 *       属代码现状，本批仅登记不改。
 */
static inline uint64_t __cmpxchg_mb(volatile void *ptr, uint64_t old, uint64_t new, int size)
{
    uint64_t prev;

    /*
     * Sanity checking, compile-time.
     */
    if (size == 8 && sizeof(uint64_t) != 8) {
        wrong_size_cmpxchg(ptr);
    }

    switch (size) {
        case 1:
            prev = *(uint8_t *)ptr;

            if (prev == old) {
                *(uint8_t *)ptr = (uint8_t) new;
            }

            break;

        case 2:
            prev = *(uint16_t *)ptr;

            if (prev == old) {
                *(uint16_t *)ptr = (uint16_t) new;
            }

            break;

        case 4:
            prev = *(uint32_t *)ptr;

            if (prev == old) {
                *(uint32_t *)ptr = (uint32_t) new;
            }

            break;

        case 8:
            prev = *(uint64_t *)ptr;

            if (prev == old) {
                *(uint64_t *)ptr = (uint64_t) new;
            }

            break;

        default:
            wrong_size_cmpxchg(ptr);
    }

    return prev;
}

#define cmpxchg(ptr, o, n) ((__typeof__(*(ptr)))__cmpxchg_mb((ptr), (uint64_t)(o), (uint64_t)(n), sizeof(*(ptr))))

/**
 * @brief 无锁地把一个字中的指定位置 1
 *
 * @details 循环用 cmpxchg 尝试把 *addr 从旧值改为“旧值 | mask”；若发现
 *          mask 覆盖的位已经置 1，立即返回 VMM_ERR_BUSY。每次尝试前插入
 *          arch_smp_mb() 内存屏障。
 *
 * @param[in,out] addr        待修改的字
 * @param[in]     mask_to_set 需要置 1 的位掩码
 *
 * @return 置位成功返回 0；目标位已被置 1 返回 VMM_ERR_BUSY
 */
static int set_bits_ll(uint64_t *addr, uint64_t mask_to_set)
{
    uint64_t val, nval;

    nval = *addr;

    do {
        val = nval;

        if (val & mask_to_set) {
            return VMM_ERR_BUSY;
        }

        arch_smp_mb();
    } while ((nval = cmpxchg(addr, val, val | mask_to_set)) != val);

    return 0;
}

/**
 * @brief 无锁地把一个字中的指定位清 0
 *
 * @details 循环用 cmpxchg 尝试把 *addr 改为“旧值 & ~mask”；若 mask
 *          覆盖的位并非全 1，说明该区域已被别人清过，返回 VMM_ERR_BUSY。
 *
 * @param[in,out] addr          待修改的字
 * @param[in]     mask_to_clear 需要清 0 的位掩码
 *
 * @return 清零成功返回 0；目标位并非全部置 1 时返回 VMM_ERR_BUSY
 */
static int clear_bits_ll(uint64_t *addr, uint64_t mask_to_clear)
{
    uint64_t val, nval;

    nval = *addr;

    do {
        val = nval;

        if ((val & mask_to_clear) != mask_to_clear) {
            return VMM_ERR_BUSY;
        }

        arch_smp_mb();
    } while ((nval = cmpxchg(addr, val, val & ~mask_to_clear)) != val);

    return 0;
}

/**
 * @brief 无锁地置位位图中从 start 开始的连续 nr 位
 *
 * @details 按整字推进：第一个字只处理 start 之后的部分，中间整字用全 1
 *          掩码，最后一个字用 BITMAP_LAST_WORD_MASK 截断到 end。任何一个
 *          字因目标位已被占用而失败时立即停止。
 *
 * @param[in,out] map   位图
 * @param[in]     start 起始位号
 * @param[in]     nr    需要置位的位数
 *
 * @return 全部置位成功返回 0；发生冲突时返回尚未置位的位数
 */
static int bitmap_set_ll(uint64_t *map, int start, int nr)
{
    uint64_t *p           = map + BIT_WORD(start);
    const int size        = start + nr;
    int       bits_to_set = BITS_PER_LONG - (start % BITS_PER_LONG);
    uint64_t  mask_to_set = BITMAP_FIRST_WORD_MASK(start);

    while (nr - bits_to_set >= 0) {
        if (set_bits_ll(p, mask_to_set)) {
            return nr;
        }

        nr -= bits_to_set;
        bits_to_set = BITS_PER_LONG;
        mask_to_set = ~0UL;
        p++;
    }

    if (nr) {
        mask_to_set &= BITMAP_LAST_WORD_MASK(size);

        if (set_bits_ll(p, mask_to_set)) {
            return nr;
        }
    }

    return 0;
}

/**
 * @brief 无锁地清零位图中从 start 开始的连续 nr 位
 *
 * @details 按整字推进，掩码规则与 bitmap_set_ll 相同；任何一个字因目标位
 *          并非全 1 而失败时立即停止。
 *
 * @param[in,out] map   位图
 * @param[in]     start 起始位号
 * @param[in]     nr    需要清零的位数
 *
 * @return 全部清零成功返回 0；发生冲突时返回尚未清零的位数
 */
static int bitmap_clear_ll(uint64_t *map, int start, int nr)
{
    uint64_t *p             = map + BIT_WORD(start);
    const int size          = start + nr;
    int       bits_to_clear = BITS_PER_LONG - (start % BITS_PER_LONG);
    uint64_t  mask_to_clear = BITMAP_FIRST_WORD_MASK(start);

    while (nr - bits_to_clear >= 0) {
        if (clear_bits_ll(p, mask_to_clear)) {
            return nr;
        }

        nr -= bits_to_clear;
        bits_to_clear = BITS_PER_LONG;
        mask_to_clear = ~0UL;
        p++;
    }

    if (nr) {
        mask_to_clear &= BITMAP_LAST_WORD_MASK(size);

        if (clear_bits_ll(p, mask_to_clear)) {
            return nr;
        }
    }

    return 0;
}

/**
 * @brief 创建一个通用内存池
 *
 * @details 申请并初始化池描述符：初始化自旋锁与 chunk 链表，记录最小
 *          分配粒度，默认算法为 gen_pool_first_fit。新池没有任何内存块，
 *          需要再调用 gen_pool_add_virt 添加。
 *
 * @param[in] min_alloc_order 最小分配粒度的以 2 为底对数，即位图每一位
 *                            代表 2^min_alloc_order 字节
 *
 * @return 成功返回池指针；内存不足返回 NULL
 */
struct gen_pool *gen_pool_create(int min_alloc_order)
{
    struct gen_pool *pool;

    pool = vmm_malloc(sizeof(struct gen_pool));

    if (pool != NULL) {
        INIT_SPIN_LOCK(&pool->lock);
        INIT_LIST_HEAD(&pool->chunks);
        pool->min_alloc_order = min_alloc_order;
        pool->algo            = gen_pool_first_fit;
        pool->data            = NULL;
    }

    return pool;
}

/**
 * @brief 向内存池追加一块线性地址内存
 *
 * @details 按 size >> min_alloc_order 计算位图位数，申请 chunk 描述符加
 *          位图的空间（vmm_zalloc 会清零位图，表示全部空闲），记录虚拟
 *          起止地址与物理地址，用原子量 avail 记录可分配字节数，最后把
 *          chunk 头插到池链表。chunk 位图中 1 表示已分配。
 *
 * @param[in,out] pool 目标内存池
 * @param[in]     virt 内存块虚拟起始地址
 * @param[in]     phys 内存块物理起始地址，传 -1 表示无物理映射
 * @param[in]     size 内存块字节数
 *
 * @return 成功返回 0；内存不足返回 VMM_ERR_NOMEM
 *
 * @note 未检查 size 是否为 2^min_alloc_order 的整数倍，位图位数按向下
 *       取整计算，而 end_addr 按原始 size 计算，末尾不足一格的字节会
 *       使 end_bit 超出位图实际容量；另外位图元素是 uint64_t，而分配
 *       字节数用 BITS_TO_LONGS(nbits) * sizeof(long) 计算，32 位架构下
 *       只申请到所需空间的一半。属代码现状，本批仅登记不改。
 */
int gen_pool_add_virt(struct gen_pool *pool, uint64_t virt, physical_addr_t phys, size_t size)
{
    struct gen_pool_chunk *chunk;
    int                    nbits  = size >> pool->min_alloc_order;
    int                    nbytes = sizeof(struct gen_pool_chunk) + BITS_TO_LONGS(nbits) * sizeof(long);

    chunk                         = vmm_zalloc(nbytes);

    if (unlikely(chunk == NULL)) {
        return VMM_ERR_NOMEM;
    }

    chunk->phys_addr  = phys;
    chunk->start_addr = virt;
    chunk->end_addr   = virt + size;
    arch_atomic_write(&chunk->avail, size);

    vmm_spin_lock(&pool->lock);
    list_add(&chunk->next_chunk, &pool->chunks);
    vmm_spin_unlock(&pool->lock);

    return 0;
}

/**
 * @brief 把池内虚拟地址转换为物理地址
 *
 * @details 遍历池中所有 chunk，找到包含 addr 的区间后按相同偏移换算。
 *
 * @param[in] pool 内存池
 * @param[in] addr 池内虚拟地址
 *
 * @return 成功返回对应物理地址；addr 不属于任何 chunk 时返回
 *         (physical_addr_t)-1
 */
physical_addr_t gen_pool_virt_to_phys(struct gen_pool *pool, uint64_t addr)
{
    struct gen_pool_chunk *chunk;
    physical_addr_t        paddr = -1;

    list_for_each_entry(chunk, &pool->chunks, next_chunk)
    {
        if (addr >= chunk->start_addr && addr < chunk->end_addr) {
            paddr = chunk->phys_addr + (addr - chunk->start_addr);
            break;
        }
    }

    return paddr;
}

/**
 * @brief 销毁内存池并释放所有 chunk
 *
 * @details 逐个摘下 chunk，用 find_next_bit 确认该 chunk 位图中没有仍被
 *          占用的位，然后释放 chunk 与池描述符本身。
 *
 * @param[in,out] pool 待销毁的内存池
 *
 * @note 若存在未释放的分配，BUG_ON 会直接触发内核异常，因此调用前必须
 *       保证所有分配都已归还。属代码现状，本批仅登记不改。
 */
void gen_pool_destroy(struct gen_pool *pool)
{
    list_head_t           *_chunk, *_next_chunk;
    struct gen_pool_chunk *chunk;
    int                    order = pool->min_alloc_order;
    int                    bit, end_bit;

    list_for_each_safe(_chunk, _next_chunk, &pool->chunks)
    {
        chunk = list_entry(_chunk, struct gen_pool_chunk, next_chunk);
        list_del(&chunk->next_chunk);

        end_bit = (chunk->end_addr - chunk->start_addr) >> order;
        bit     = find_next_bit(chunk->bits, end_bit, 0);
        BUG_ON(bit < end_bit);

        vmm_free(chunk);
    }
    vmm_free(pool);
    return;
}

/**
 * @brief 从内存池分配 size 字节
 *
 * @details 先把 size 向上取整成 nbits 个最小分配单位，然后遍历 chunk：
 *          跳过剩余空间不足的块，用池的分配算法（默认 first-fit）在
 *          位图中找空闲位，再通过无锁的 bitmap_set_ll 占位；占位冲突时
 *          回滚已置的位并从冲突位置重试。成功后退还 avail 中相应字节数。
 *
 * @param[in,out] pool 内存池
 * @param[in]     size 申请字节数
 *
 * @return 成功返回分配到的虚拟起始地址；size 为 0 或池中没有足够空间
 *         时返回 0（0 同时作为无效地址使用）
 *
 * @note start_bit 只在进入循环前初始化为 0，某个 chunk 搜索失败后其值
 *       会带到下一个 chunk，自定义算法若尊重 start 参数可能漏掉前面的
 *       空闲区。属代码现状，本批仅登记不改。
 */
uint64_t gen_pool_alloc(struct gen_pool *pool, size_t size)
{
    struct gen_pool_chunk *chunk;
    uint64_t               addr  = 0;
    int                    order = pool->min_alloc_order;
    int                    nbits, start_bit = 0, end_bit, remain;

    if (size == 0) {
        return 0;
    }

    nbits = (size + (1UL << order) - 1) >> order;
    list_for_each_entry(chunk, &pool->chunks, next_chunk)
    {
        if (size > arch_atomic_read(&chunk->avail)) {
            continue;
        }

        end_bit = (chunk->end_addr - chunk->start_addr) >> order;
    retry:
        start_bit = pool->algo(chunk->bits, end_bit, start_bit, nbits, pool->data);

        if (start_bit >= end_bit) {
            continue;
        }

        remain = bitmap_set_ll(chunk->bits, start_bit, nbits);

        if (remain) {
            remain = bitmap_clear_ll(chunk->bits, start_bit, nbits - remain);
            BUG_ON(remain);
            goto retry;
        }

        addr = chunk->start_addr + ((uint64_t)start_bit << order);
        size = nbits << order;
        arch_atomic_sub(&chunk->avail, size);
        break;
    }
    return addr;
}

/**
 * @brief 从内存池分配可直接用于 DMA 的内存
 *
 * @details 转调 gen_pool_alloc 取得虚拟地址，再用 gen_pool_virt_to_phys
 *          换算出物理（DMA）地址写入 dma。
 *
 * @param[in,out] pool 内存池
 * @param[in]     size 申请字节数
 * @param[out]    dma  成功时写入对应的 DMA 物理地址
 *
 * @return 成功返回分配到的虚拟地址；pool 为 NULL 或分配失败返回 NULL
 *
 * @note 未检查 dma 是否为空，也未检查 gen_pool_virt_to_phys 返回的 -1，
 *       失败时会把 -1 当作 DMA 地址交给调用者。属代码现状，本批仅登记不改。
 */
void *gen_pool_dma_alloc(struct gen_pool *pool, size_t size, dma_addr_t *dma)
{
    uint64_t vaddr;

    if (!pool) {
        return NULL;
    }

    vaddr = gen_pool_alloc(pool, size);

    if (!vaddr) {
        return NULL;
    }

    *dma = gen_pool_virt_to_phys(pool, vaddr);

    return (void *)vaddr;
}

/**
 * @brief 把一段池内内存归还给内存池
 *
 * @details 找到包含 addr 的 chunk，确认 addr + size 不越界后把对应位清 0，
 *          并把取整后的字节数加回 avail。地址必须与分配时一致、大小也
 *          必须一致，否则位图状态会与实际情况不符。
 *
 * @param[in,out] pool 内存池
 * @param[in]     addr 待释放内存的起始地址
 * @param[in]     size 待释放字节数
 *
 * @note 地址不属于任何 chunk 时直接 BUG()，越界或重复释放同样以 BUG_ON
 *       终止。属代码现状，本批仅登记不改。
 */
void gen_pool_free(struct gen_pool *pool, uint64_t addr, size_t size)
{
    struct gen_pool_chunk *chunk;
    int                    order = pool->min_alloc_order;
    int                    start_bit, nbits, remain;

    nbits = (size + (1UL << order) - 1) >> order;
    list_for_each_entry(chunk, &pool->chunks, next_chunk)
    {
        if (addr >= chunk->start_addr && addr < chunk->end_addr) {
            BUG_ON(addr + size > chunk->end_addr);
            start_bit = (addr - chunk->start_addr) >> order;
            remain    = bitmap_clear_ll(chunk->bits, start_bit, nbits);
            BUG_ON(remain);
            size = nbits << order;
            arch_atomic_add(&chunk->avail, size);
            return;
        }
    }
    BUG();
}

/**
 * @brief 对内存池中的每个 chunk 调用一次回调
 *
 * @param[in] pool 内存池
 * @param[in] func 回调函数，参数依次为池、当前 chunk、用户数据
 * @param[in] data 透传给回调的用户数据
 *
 * @note 实现中并未持有任何锁（旧注释所述 rcu_read_lock 并不存在），
 *       遍历期间若有 chunk 增加或删除，回调可能访问到失效节点。
 *       属代码现状，本批仅登记不改。
 */
void gen_pool_for_each_chunk(struct gen_pool *pool, void (*func)(struct gen_pool *pool, struct gen_pool_chunk *chunk, void *data), void *data)
{
    struct gen_pool_chunk *chunk;

    list_for_each_entry(chunk, &(pool)->chunks, next_chunk) func(pool, chunk, data);
}

/**
 * @brief 统计内存池当前可分配的空闲字节数
 *
 * @details 累加每个 chunk 的原子计数 avail；avail 记录的是尚未分配的
 *          字节数（已按分配粒度取整）。
 *
 * @param[in] pool 内存池
 *
 * @return 空闲字节总数，池为空时返回 0
 */
size_t gen_pool_avail(struct gen_pool *pool)
{
    struct gen_pool_chunk *chunk;
    size_t                 avail = 0;

    list_for_each_entry(chunk, &pool->chunks, next_chunk) avail += arch_atomic_read(&chunk->avail);
    return avail;
}

/**
 * @brief 统计内存池管理的总字节数
 *
 * @details 累加每个 chunk 的 end_addr - start_addr，与当前是否已分配无关。
 *
 * @param[in] pool 内存池
 *
 * @return 池管理的总字节数，池为空时返回 0
 */
size_t gen_pool_size(struct gen_pool *pool)
{
    struct gen_pool_chunk *chunk;
    size_t                 size = 0;

    list_for_each_entry(chunk, &pool->chunks, next_chunk) size += chunk->end_addr - chunk->start_addr;
    return size;
}

/**
 * @brief 设置内存池的空闲区查找算法
 *
 * @details 保存算法函数与附加数据；algo 为 NULL 时恢复默认的
 *          gen_pool_first_fit。
 *
 * @param[in,out] pool 内存池
 * @param[in]     algo 分配算法，NULL 表示使用默认算法
 * @param[in]     data 传给算法的附加数据，可为 NULL
 */
void gen_pool_set_algo(struct gen_pool *pool, genpool_algo_t algo, void *data)
{
    pool->algo = algo;

    if (!pool->algo) {
        pool->algo = gen_pool_first_fit;
    }

    pool->data = data;
}

/**
 * @brief 默认的空闲区查找算法（首次适配）
 *
 * @details 按约定应返回“位图中第一个能容纳 nr 个连续空闲位的位置”，
 *          找不到返回 size；实现直接调用 bitmap_find_free_region。
 *
 * @param[in] map   位图，1 表示已占用
 * @param[in] size  位图总位数
 * @param[in] start 搜索起始位号（本实现忽略）
 * @param[in] nr    需要的连续空闲位数
 * @param[in] data  附加数据（本实现忽略）
 *
 * @return 分配到的区域起始位；失败时 bitmap_find_free_region 返回负的
 *         VMM_ERR_NOMEM，被转换为 uint64_t 后是一个很大的值
 *
 * @note 实参顺序与 bitmap_find_free_region(bitmap, bits, order) 的形参
 *       含义不匹配：本函数把 nr（位数）当成 bits，把 size（位图总位数）
 *       当成 order，且忽略 start；order 很大时 1 << order 属未定义行为，
 *       会导致分配失败或越界访问位图。属代码现状，本批仅登记不改。
 */
uint64_t gen_pool_first_fit(uint64_t *map, uint64_t size, uint64_t start, uint32_t nr, void *data)
{
    return bitmap_find_free_region(map, nr, size);
}

#if 0
/**
 * gen_pool_best_fit - find the best fitting region of memory
 * macthing the size requirement (no alignment constraint)
 * @map: The address to base the search on
 * @size: The bitmap size in bits
 * @start: The bitnumber to start searching at
 * @nr: The number of zeroed bits we're looking for
 * @data: additional data - unused
 *
 * Iterate over the bitmap to find the smallest free region
 * which we can allocate the memory.
 */
uint64_t gen_pool_best_fit(uint64_t *map, uint64_t size,
                           uint64_t start, uint32_t nr, void *data)
{
    uint64_t start_bit = size;
    uint64_t len = size + 1;
    uint64_t index;

    index = bitmap_find_next_zero_area(map, size, start, nr, 0);

    while (index < size) {
        int next_bit = find_next_bit(map, size, index + nr);

        if ((next_bit - index) < len) {
            len = next_bit - index;
            start_bit = index;

            if (len == nr)
                return start_bit;
        }

        index = bitmap_find_next_zero_area(map, size,
                                           next_bit + 1, nr, 0);
    }

    return start_bit;
}
#endif /* 0 */

/**
 * @brief 设备托管资源的释放回调，用于销毁托管的内存池
 *
 * @details 由设备资源框架在设备销毁时调用，res 指向保存池指针的资源，
 *          取出池指针后交给 gen_pool_destroy 销毁。
 *
 * @param[in] dev 资源所属设备（本函数未使用）
 * @param[in] res 资源数据，内容为 struct gen_pool *
 */
static void devm_gen_pool_release(vmm_device_t *dev, void *res)
{
    gen_pool_destroy(*(struct gen_pool **)res);
}

/**
 * @brief 创建由设备生命周期托管的内存池
 *
 * @details 先申请一块设备资源用于保存池指针，再创建内存池；成功时把池
 *          指针写入资源并登记到设备，设备销毁时自动调用
 *          devm_gen_pool_release 销毁池；创建失败时释放资源。
 *
 * @param[in] dev             托管资源的所属设备
 * @param[in] min_alloc_order 最小分配粒度的以 2 为底对数
 *
 * @return 成功返回池指针；内存不足时返回 NULL
 *
 * @note 未检查 vmm_device_resource_alloc 的返回值，资源申请失败时会对
 *       NULL 指针写入 *ptr。属代码现状，本批仅登记不改。
 */
struct gen_pool *devm_gen_pool_create(vmm_device_t *dev, int min_alloc_order)
{
    struct gen_pool **ptr, *pool;

    ptr  = vmm_device_resource_alloc(devm_gen_pool_release, sizeof(*ptr));

    pool = gen_pool_create(min_alloc_order);

    if (pool) {
        *ptr = pool;
        vmm_device_resource_add(dev, ptr);
    } else {
        vmm_device_resource_free(ptr);
    }

    return pool;
}

/**
 * @brief 获取设备托管的内存池
 *
 * @details 以 devm_gen_pool_release 作为资源标识查找设备资源，找到后
 *          取出其中保存的池指针。
 *
 * @param[in] dev 目标设备
 *
 * @return 设备存在托管内存池时返回池指针，否则返回 NULL
 */
struct gen_pool *dev_get_gen_pool(vmm_device_t *dev)
{
    struct gen_pool **p = vmm_device_resource_find(dev, devm_gen_pool_release, NULL, NULL);

    if (!p) {
        return NULL;
    }

    return *p;
}

/**
 * @brief 通过设备树的 phandle 属性查找对应设备的内存池
 *
 * @details 先解析 np 的 propname 属性中第 index 个 phandle 得到池设备
 *          节点，再在 platform 总线上查找 of_node 与之相同的设备，
 *          最后返回该设备托管的内存池。解析得到的节点引用会在返回前
 *          释放。
 *
 * @param[in] np       起始设备树节点
 * @param[in] propname 含 phandle 列表的属性名
 * @param[in] index    phandle 在属性中的下标
 *
 * @return 找到时返回内存池指针；属性缺失、platform 总线不存在或对应
 *         设备未托管内存池时返回 NULL
 */
struct gen_pool *of_get_named_gen_pool(vmm_device_tree_node_t *np, const char *propname, int index)
{
    int                     found        = 0;
    vmm_bus_t              *platform_bus = NULL;
    vmm_device_t           *dev;
    vmm_device_tree_node_t *np_pool;

    np_pool = vmm_device_tree_parse_phandle(np, propname, index);

    if (!np_pool) {
        return NULL;
    }

    platform_bus = vmm_device_driver_find_bus("platform");

    if (!platform_bus) {
        vmm_device_tree_dref_node(np_pool);
        return NULL;
    }

    list_for_each_entry(dev, &platform_bus->device_list, bus_head)
    {
        if (dev->of_node == np_pool) {
            found = 1;
            break;
        }
    }

    vmm_device_tree_dref_node(np_pool);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!found) {
        return NULL;
    }

    return dev_get_gen_pool(dev);
}
