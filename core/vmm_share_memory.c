/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file vmm_share_memory.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 共享内存（Share Memory）子系统实现
 */

#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_ram.h>
#include <vmm_mutex.h>
#include <vmm_share_memory.h>
#include <vmm_stdio.h>

/**
 * @brief 共享内存控制结构，管理跨客户机的共享内存段
 */
struct vmm_share_memory_ctrl {
    vmm_mutex_t   lock;              /**< 保护共享内存链表的互斥锁 */
    double_list_t share_memory_list; /**< 已创建的共享内存段链表 */
};

static struct vmm_share_memory_ctrl shmctrl;

/**
 * @brief          从共享内存段读取数据
 *
 * @param[in]      share_memory 共享内存段指针
 * @param[in]      off          共享内存段内的字节偏移
 * @param[out]     dst          目标缓冲区指针
 * @param[in]      len          读取的字节数
 * @param[in]      cacheable    是否按可缓存方式访问
 *
 * @return         实际读取的字节数；参数无效或越界时返回 0
 */
uint32_t vmm_share_memory_read(vmm_share_memory_t *share_memory, physical_addr_t off, void *dst, uint32_t len, bool cacheable)
{
    if (!share_memory || !dst) {
        return 0;
    }

    if (share_memory->size < (off + len)) {
        return 0;
    }

    return vmm_host_memory_read(share_memory->addr + off, dst, len, cacheable);
}

/**
 * @brief          向共享内存段写入数据
 *
 * @param[in]      share_memory 共享内存段指针
 * @param[in]      off          共享内存段内的字节偏移
 * @param[in]      src          源缓冲区指针
 * @param[in]      len          写入的字节数
 * @param[in]      cacheable    是否按可缓存方式访问
 *
 * @return         实际写入的字节数；参数无效或越界时返回 0
 */
uint32_t vmm_share_memory_write(vmm_share_memory_t *share_memory, physical_addr_t off, void *src, uint32_t len, bool cacheable)
{
    if (!share_memory || !src) {
        return 0;
    }

    if (share_memory->size < (off + len)) {
        return 0;
    }

    return vmm_host_memory_write(share_memory->addr + off, src, len, cacheable);
}

/**
 * @brief          用指定字节填充共享内存段
 *
 * @param[in]      share_memory 共享内存段指针
 * @param[in]      off          共享内存段内的字节偏移
 * @param[in]      byte         填充字节值
 * @param[in]      len          填充的字节数
 * @param[in]      cacheable    是否按可缓存方式访问
 *
 * @return         实际填充的字节数；参数无效或越界时返回 0
 */
uint32_t vmm_share_memory_set(vmm_share_memory_t *share_memory, physical_addr_t off, uint8_t byte, uint32_t len, bool cacheable)
{
    if (!share_memory) {
        return 0;
    }

    if (share_memory->size < (off + len)) {
        return 0;
    }

    return vmm_host_memory_set(share_memory->addr + off, byte, len, cacheable);
}

/**
 * @brief          遍历所有共享内存段
 *
 * @param[in]      iter    迭代回调（返回非 0 时提前结束遍历）
 * @param[in]      private 传递给回调的私有数据
 *
 * @return         VMM_OK 表示遍历完成；VMM_ERR_INVALID 表示 iter 为空；
 *                 否则返回提前结束时的回调返回值
 */
int vmm_share_memory_iterate(int (*iter)(vmm_share_memory_t *, void *), void *private)
{
    int                 rc = VMM_OK;
    vmm_share_memory_t *share_memory;

    if (!iter) {
        return VMM_ERR_INVALID;
    }

    vmm_mutex_lock(&shmctrl.lock);

    list_for_each_entry(share_memory, &shmctrl.share_memory_list, head)
    {
        rc = iter(share_memory, private);

        if (rc != 0) {
            break;
        }
    }

    vmm_mutex_unlock(&shmctrl.lock);

    return rc;
}

/**
 * @brief          迭代回调：累计共享内存段数量
 *
 * @param[in]      share_memory 当前迭代到的共享内存段（未使用）
 * @param[in,out]  private       指向计数变量的指针
 *
 * @return         恒为 VMM_OK
 */
static int share_memory_count(vmm_share_memory_t *share_memory, void *private)
{
    uint32_t *cntp = private;

    if (cntp != NULL) {
        (*cntp)++;
    }

    return VMM_OK;
}

/**
 * @brief          获取已创建的共享内存段数量
 *
 * @return         共享内存段数量
 */
uint32_t vmm_share_memory_count(void)
{
    uint32_t count = 0;

    return (!vmm_share_memory_iterate(share_memory_count, &count)) ? count : 0;
}

/**
 * @brief 共享内存查找上下文，用于按名称搜索共享内存段
 */
struct share_memory_find_data {
    const char         *name;         /**< 待查找的共享内存段名称 */
    vmm_share_memory_t *share_memory; /**< 查找到的共享内存段（已持有引用） */
};

/**
 * @brief          迭代回调：按名称查找共享内存段
 *
 * @param[in]      share_memory 当前迭代到的共享内存段
 * @param[in,out]  private       查找上下文（名称与查找结果）
 *
 * @return         恒为 VMM_OK
 *
 * @note           命中时将增加该共享内存段的引用计数
 */
static int share_memory_find_byname(vmm_share_memory_t *share_memory, void *private)
{
    struct share_memory_find_data *data = private;

    if (!data->share_memory) {
        if (!strncmp(share_memory->name, data->name, sizeof(share_memory->name))) {
            vmm_share_memory_ref(share_memory);
            data->share_memory = share_memory;
        }
    }

    return VMM_OK;
}

/**
 * @brief          按名称查找共享内存段
 *
 * @param[in]      name 待查找的名称
 *
 * @return         共享内存段指针（已增加引用计数，调用者负责 dref）；
 *                 未找到返回 NULL
 */
vmm_share_memory_t *vmm_share_memory_find_byname(const char *name)
{
    struct share_memory_find_data data;

    if (!name) {
        return NULL;
    }

    data.name         = name;
    data.share_memory = NULL;

    return (!vmm_share_memory_iterate(share_memory_find_byname, &data)) ? data.share_memory : NULL;
}

/**
 * @brief          增加共享内存段的引用计数
 *
 * @param[in]      share_memory 共享内存段指针（为空时直接返回）
 */
void vmm_share_memory_ref(vmm_share_memory_t *share_memory)
{
    if (!share_memory) {
        return;
    }

    xref_get(&share_memory->ref_count);
}

/**
 * @brief          共享内存段引用计数归零后的释放回调
 *
 * @param[in]      ref 嵌入在共享内存段中的引用计数结构指针
 *
 * @note           从全局链表移除该段，归还物理内存并释放结构体
 */
static void __share_memory_free(struct xref *ref)
{
    vmm_share_memory_t *share_memory = container_of(ref, vmm_share_memory_t, ref_count);

    vmm_mutex_lock(&shmctrl.lock);

    list_del(&share_memory->head);
    vmm_host_ram_free(share_memory->addr, share_memory->size);
    vmm_free(share_memory);

    vmm_mutex_unlock(&shmctrl.lock);
}

/**
 * @brief          减少共享内存段的引用计数
 *
 * @param[in]      share_memory 共享内存段指针（为空时直接返回）
 *
 * @note           计数归零时释放该共享内存段
 */
void vmm_share_memory_dref(vmm_share_memory_t *share_memory)
{
    if (share_memory != NULL) {
        xref_put(&share_memory->ref_count, __share_memory_free);
    }
}

/**
 * @brief          创建共享内存段
 *
 * @param[in]      name        共享内存段名称
 * @param[in]      size        请求的大小（字节，向上取整到页）
 * @param[in]      align_order 物理内存对齐阶（2^align_order 字节）
 * @param[in]      private     调用者私有数据
 *
 * @return         成功返回共享内存段指针；失败返回错误指针（用 VMM_IS_ERR 判定）
 *
 * @note           名称重复时返回 VMM_ERR_EXIST
 */
vmm_share_memory_t *vmm_share_memory_create(const char *name, physical_size_t size, uint32_t align_order, void *private)
{
    bool                found = FALSE;
    vmm_share_memory_t *share_memory;

    if (!name || !size) {
        return VMM_ERR_RR_PTR(VMM_ERR_INVALID);
    }

    size = VMM_ROUNDUP2_PAGE_SIZE(size);

    vmm_mutex_lock(&shmctrl.lock);

    list_for_each_entry(share_memory, &shmctrl.share_memory_list, head)
    {
        if (!strncmp(share_memory->name, name, sizeof(share_memory->name))) {
            found = TRUE;
            break;
        }
    }

    if (found) {
        vmm_mutex_unlock(&shmctrl.lock);
        return VMM_ERR_RR_PTR(VMM_ERR_EXIST);
    };

    share_memory = vmm_zalloc(sizeof(*share_memory));

    if (!share_memory) {
        vmm_mutex_unlock(&shmctrl.lock);
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    INIT_LIST_HEAD(&share_memory->head);
    xref_init(&share_memory->ref_count);
    strncpy(share_memory->name, name, sizeof(share_memory->name));

    share_memory->size = vmm_host_ram_alloc(&share_memory->addr, size, align_order);

    if (!share_memory->size) {
        vmm_free(share_memory);
        vmm_mutex_unlock(&shmctrl.lock);
        return VMM_ERR_RR_PTR(VMM_ERR_NOMEM);
    }

    share_memory->align_order = align_order;
    share_memory->private     = private;

    list_add_tail(&share_memory->head, &shmctrl.share_memory_list);

    vmm_mutex_unlock(&shmctrl.lock);

    return share_memory;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










int __init vmm_share_memory_init(void)
{
    memset(&shmctrl, 0, sizeof(shmctrl));

    INIT_MUTEX(&shmctrl.lock);
    INIT_LIST_HEAD(&shmctrl.share_memory_list);

    return VMM_OK;
}
