/**
 * @file libs/include/libs/genalloc.h
 * @brief 中文简要说明
 */
/*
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
 * This source code is licensed under the GNU General Public License,
 * Version 2.  See the file COPYING for more details.
 *
 * @file genalloc.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief 专用内存池管理
 */

#ifndef __GENALLOC_H__
#define __GENALLOC_H__

struct vmm_device;
typedef struct vmm_device vmm_device_t;

struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;

#include <arch_atomic.h>
#include <libs/list.h>
#include <vmm_types.h>

/**
 * @brief 内存池空闲位查找回调的类型定义
 *
 * @param[in] map   位图指针，1 表示已占用
 * @param[in] size  位图大小（以位为单位）
 * @param[in] start 搜索起始位号
 * @param[in] nr    需要连续找到的空闲位数量
 * @param[in] data  由 gen_pool_set_algo 传入的可选附加数据
 *
 * @return 找到的空闲区起始位号，找不到时返回 size
 */
typedef uint64_t (*genpool_algo_t)(uint64_t *map, uint64_t size, uint64_t start, uint32_t nr, void *data);

/*
 *  General purpose special memory pool descriptor.
 */
struct gen_pool {
    vmm_spinlock_t lock;
    double_list_t  chunks;          /* list of chunks in this pool */
    int            min_alloc_order; /* minimum allocation order */

    genpool_algo_t algo;            /* allocation function */
    void          *data;
};

/*
 *  General purpose special memory pool chunk descriptor.
 */
struct gen_pool_chunk {
    list_head_t     next_chunk; /* next chunk in pool */
    atomic_t        avail;
    physical_addr_t phys_addr;  /* physical starting address of memory chunk */
    uint64_t        start_addr; /* starting address of memory chunk */
    uint64_t        end_addr;   /* ending address of memory chunk */
    uint64_t        bits[0];    /* bitmap for allocating memory chunk */
};

extern struct gen_pool *gen_pool_create(int);
extern physical_addr_t  gen_pool_virt_to_phys(struct gen_pool *pool, uint64_t);
extern int              gen_pool_add_virt(struct gen_pool *, uint64_t, physical_addr_t, size_t);

/**
 * @brief 向内存池追加一块线性地址内存
 *
 * @param[in] pool 目标内存池
 * @param[in] addr 内存块起始地址
 * @param[in] size 内存块字节数
 *
 * @return 0 表示成功，负值（VMM_ERR_xxx）表示失败
 *
 * @details 以物理地址 -1 调用 gen_pool_add_virt，表示该内存块没有可用的
 *          物理地址映射，之后 gen_pool_virt_to_phys 对其返回 -1。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int gen_pool_add(struct gen_pool *pool, uint64_t addr, size_t size)
{
    return gen_pool_add_virt(pool, addr, -1, size);
}

extern void     gen_pool_destroy(struct gen_pool *);
extern uint64_t gen_pool_alloc(struct gen_pool *, size_t);
extern void    *gen_pool_dma_alloc(struct gen_pool *pool, size_t size, dma_addr_t *dma);
extern void     gen_pool_free(struct gen_pool *, uint64_t, size_t);
extern void     gen_pool_for_each_chunk(struct gen_pool *, void (*)(struct gen_pool *, struct gen_pool_chunk *, void *), void *);
extern size_t   gen_pool_avail(struct gen_pool *);
extern size_t   gen_pool_size(struct gen_pool *);

extern void gen_pool_set_algo(struct gen_pool *pool, genpool_algo_t algo, void *data);

extern uint64_t gen_pool_first_fit(uint64_t *map, uint64_t size, uint64_t start, uint32_t nr, void *data);

extern uint64_t gen_pool_best_fit(uint64_t *map, uint64_t size, uint64_t start, uint32_t nr, void *data);

extern struct gen_pool *devm_gen_pool_create(vmm_device_t *dev, int min_alloc_order);
extern struct gen_pool *dev_get_gen_pool(vmm_device_t *dev);

extern struct gen_pool *of_get_named_gen_pool(vmm_device_tree_node_t *np, const char *propname, int index);
#endif /* __GENALLOC_H__ */
