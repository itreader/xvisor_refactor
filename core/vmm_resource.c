/**
 * Copyright (c) 2014 Himanshu Chauhan.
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
 * @file vmm_resource.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @author Anup Patel (anup@brainfault.org)
 * @brief 任意资源（含I/O内存和I/O端口）管理
 * host IO space and host memory space.
 *
 * This source has been largely adapted from Linux sources:
 * commit 97bf6af1f928216fd6c5a66e8a57bfa95a659672
 * Linux 3.19-rc1
 *
 *  linux/kernel/resource.c
 *
 * Copyright (C) 1999   Linus Torvalds
 * Copyright (C) 1999   Martin Mares <mj@ucw.cz>
 *
 * Arbitrary resource management.
 */

#include <arch_config.h>
#include <vmm_completion.h>
#include <vmm_device_driver.h>
#include <vmm_device_resource.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_macros.h>
#include <vmm_params.h>
#include <vmm_resource.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#undef _DEBUG
#ifdef _DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

vmm_resource_t vmm_hostio_resource = {
    .name  = "Host IO",
    .start = 0,
    .end   = ARCH_IO_SPACE_LIMIT,
    .flags = VMM_IORESOURCE_IO,
};

vmm_resource_t vmm_hostmem_resource = {
    .name  = "Host Memory",
    .start = 0,
    .end   = -1,
    .flags = VMM_IORESOURCE_MEM,
};

/* constraints to be met while allocating resources */
/**
 * @brief 资源约束结构，定义资源分配的对齐和范围限制
 */
struct resource_constraint {
    resource_size_t min, max, align; /**< 对齐 */
    resource_size_t (*alignf)(void *, const vmm_resource_t *, resource_size_t, resource_size_t);
    void *alignf_data;
};

static DEFINE_RWLOCK(resource_lock);

/*
 * For memory hotplug, there is no way to free resource entries allocated
 * by boot mem after the system is up. So for reusing the resource entry
 * we need to remember the resource.
 */

/**
 * @brief 下一个 资源
 * @param p 数据指针
 * @param sibling_only 是否仅匹配兄弟节点
 * @return 成功返回目标指针，失败返回NULL
 */
static vmm_resource_t *next_resource(vmm_resource_t *p, bool sibling_only)
{
    /* Caller wants to traverse through siblings only */
    if (sibling_only) {
        return p->sibling;
    }

    if (p->child != NULL) {
        return p->child;
    }

    while (!p->sibling && p->parent) {
        p = p->parent;
    }

    return p->sibling;
}

/**
 * @brief r 下一个
 * @param v 通用值参数
 * @param pos 位置值
 * @return 下一个元素指针，遍历结束返回NULL
 */
static void *r_next(void *v, loff_t *pos)
{
    vmm_resource_t *p = v;
    (*pos)++;
    return (void *)next_resource(p, FALSE);
}

#define free_resource(res) vmm_free(res)
#define alloc_resource()   vmm_zalloc(sizeof(vmm_resource_t))

/* Return the conflict entry if you can't request it */
/**
 * @brief   请求 资源
 * @param root 根节点指针
 * @param new 新值
 * @return 成功返回目标指针，失败返回NULL
 */
static vmm_resource_t *__request_resource(vmm_resource_t *root, vmm_resource_t *new)
{
    resource_size_t  start = new->start;
    resource_size_t  end   = new->end;
    vmm_resource_t  *tmp   = NULL;
    vmm_resource_t **p     = NULL;

    if (end < start) {
        return root;
    }

    if (start < root->start) {
        return root;
    }

    if (end > root->end) {
        return root;
    }

    p = &root->child;

    for (;;) {
        tmp = *p;

        if (!tmp || tmp->start > end) {
            new->sibling = tmp;
            *p           = new;
            new->parent  = root;
            return NULL;
        }

        p = &tmp->sibling;

        if (tmp->end < start) {
            continue;
        }

        return tmp;
    }
}

/**
 * @brief 释放资源
 * @param old 旧值
 * @return 成功返回VMM_OK，失败返回错误码
 */
static int __release_resource(vmm_resource_t *old)
{
    vmm_resource_t  *tmp = NULL;
    vmm_resource_t **p   = NULL;

    p                    = &old->parent->child;

    for (;;) {
        tmp = *p;

        if (!tmp) {
            break;
        }

        if (tmp == old) {
            *p          = tmp->sibling;
            old->parent = NULL;
            return 0;
        }

        p = &tmp->sibling;
    }

    return VMM_ERR_INVALID;
}

/**
 * @brief 检查请求的资源是否与已有资源冲突
 * @param root 根节点指针
 * @param new 新值
 * @return 成功返回目标指针，失败返回NULL
 */
vmm_resource_t *vmm_request_resource_conflict(vmm_resource_t *root, vmm_resource_t *new)
{
    vmm_resource_t *conflict;

    vmm_write_lock(&resource_lock);
    conflict = __request_resource(root, new);
    vmm_write_unlock(&resource_lock);

    return conflict;
}

/**
 * @brief 请求 资源
 * @param root 根节点指针
 * @param new 新值
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_request_resource(vmm_resource_t *root, vmm_resource_t *new)
{
    vmm_resource_t *conflict;

    conflict = vmm_request_resource_conflict(root, new);
    return conflict ? VMM_ERR_BUSY : 0;
}

/**
 * @brief 释放资源
 * @param old 旧值
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_release_resource(vmm_resource_t *old)
{
    int retval;

    vmm_write_lock(&resource_lock);
    retval = __release_resource(old);
    vmm_write_unlock(&resource_lock);
    return retval;
}

/**
 * @brief 释放子资源
 * @param r 资源或数据指针
 */
static void __release_child_resources(vmm_resource_t *r)
{
    vmm_resource_t *tmp = NULL;
    vmm_resource_t *p   = NULL;
    resource_size_t size;

    p        = r->child;
    r->child = NULL;

    while (p != NULL) {
        tmp          = p;
        p            = p->sibling;

        tmp->parent  = NULL;
        tmp->sibling = NULL;
        __release_child_resources(tmp);

        DPRINTF("release child resource %pR\n", tmp);
        /* need to restore size, and keep flags */
        size       = vmm_resource_size(tmp);
        tmp->start = 0;
        tmp->end   = size - 1;
    }
}

/**
 * @brief 释放子资源
 * @param r 资源或数据指针
 */
void vmm_release_child_resources(vmm_resource_t *r)
{
    vmm_write_lock(&resource_lock);
    __release_child_resources(r);
    vmm_write_unlock(&resource_lock);
}

/*
 * Finds the lowest resource that exists with-in [res->start.res->end)
 * the caller must specify res->start, res->end, res->flags and "name".
 * If found, returns 0, res is overwritten, if not found, returns -1.
 * This walks through whole tree and not just first level children
 * until and unless first_level_children_only is true.
 */
/**
 * @brief 在资源树中查找下一个资源
 * @param root 根节点指针
 * @param res 资源结构体指针
 * @param res_level 资源层级指针
 * @param name 目标对象的名称
 * @param check_flags 是否检查标志位
 * @param first_level_children_only 是否仅搜索第一级子节点
 * @return 查找结果，失败返回错误码
 */
static int find_next_res(vmm_resource_t *root, vmm_resource_t *res, int *res_level, char *name, bool check_flags, bool first_level_children_only)
{
    resource_size_t start;
    resource_size_t end;
    vmm_resource_t *p;
    bool            sibling_only = FALSE;

    BUG_ON(!res);

    start = res->start;
    end   = res->end;
    BUG_ON(start >= end);

    if (first_level_children_only) {
        sibling_only = TRUE;
    }

    vmm_read_lock(&resource_lock);

    for (p = root->child; p; p = next_resource(p, sibling_only)) {
        if (check_flags && p->flags != res->flags) {
            continue;
        }

        if (name && strcmp(p->name, name)) {
            continue;
        }

        if (p->start > end) {
            p = NULL;
            break;
        }

        if ((p->end >= start) && (p->start < end)) {
            break;
        }
    }

    vmm_read_unlock(&resource_lock);

    if (!p) {
        return -1;
    }

    /* copy data */
    res->name = p->name;

    if (res->start < p->start) {
        res->start = p->start;
    }

    if (res->end > p->end) {
        res->end = p->end;
    }

    res->flags = p->flags;

    /* determine level */
    if (res_level != NULL) {
        *res_level = 0;

        while (p && p != root) {
            (*res_level)++;
            p = p->parent;
        }
    }

    return 0;
}

/**
 * @brief 遍历资源树中的资源节点
 * @param root 资源树的根节点，先以层级 0 调用其回调
 * @param arg 透传给 func 的用户参数
 * @param func 回调函数，参数依次为（名称、起始地址、结束地址、标志、层级、arg）
 * @return root 回调返回非 0 时直接返回该值；否则返回子资源回调的首个非 0 结果，参数无效或无子资源可遍历时返回 -1
 */
int vmm_walk_tree_res(
    vmm_resource_t *root, void *arg, int (*func)(const char *name, uint64_t start, uint64_t end, uint64_t flags, int level, void *arg))
{
    vmm_resource_t res;
    uint64_t       orig_end;
    int            ret   = -1;
    int            level = 0;

    if (!root || !func) {
        return -1;
    }

    ret = (*func)(root->name, root->start, root->end, root->flags, level, arg);

    if (ret != 0) {
        return ret;
    } else {
        ret = -1;
    }

    res.start = root->start;
    res.end   = root->end;
    res.flags = 0;
    orig_end  = res.end;

    while ((res.start < res.end) && (!find_next_res(root, &res, &level, NULL, FALSE, FALSE))) {
        ret = (*func)(res.name, res.start, res.end, res.flags, level, arg);

        if (ret != 0) {
            break;
        }

        res.start = res.end + 1;
        res.end   = orig_end;
    }

    return ret;
}

/**
 * @brief 遍历主机内存资源树
 * @param name 目标对象的名称
 * @param flags 标志位
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param end 结束位置或结束地址
 * @param arg 参数值
 * @param func 指针参数
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_walk_hostmem_res(char *name, uint64_t flags, uint64_t start, uint64_t end, void *arg, int (*func)(uint64_t, uint64_t, void *))
{
    vmm_resource_t res;
    uint64_t       orig_end;
    int            ret = -1;

    res.start          = start;
    res.end            = end;
    res.flags          = flags;
    orig_end           = res.end;

    while ((res.start < res.end) && (!find_next_res(&vmm_hostmem_resource, &res, NULL, name, TRUE, FALSE))) {
        ret = (*func)(res.start, res.end, arg);

        if (ret != 0) {
            break;
        }

        res.start = res.end + 1;
        res.end   = orig_end;
    }

    return ret;
}

/**
 * @brief 遍历系统内存资源
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param end 结束位置或结束地址
 * @param arg 参数值
 * @param func 指针参数
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_walk_system_ram_res(uint64_t start, uint64_t end, void *arg, int (*func)(uint64_t, uint64_t, void *))
{
    vmm_resource_t res;
    uint64_t       orig_end;
    int            ret = -1;

    res.start          = start;
    res.end            = end;
    res.flags          = VMM_IORESOURCE_MEM | VMM_IORESOURCE_BUSY;
    orig_end           = res.end;

    while ((res.start < res.end) && (!find_next_res(&vmm_hostmem_resource, &res, NULL, "System RAM", TRUE, TRUE))) {
        ret = (*func)(res.start, res.end, arg);

        if (ret != 0) {
            break;
        }

        res.start = res.end + 1;
        res.end   = orig_end;
    }

    return ret;
}

#if !defined(CONFIG_ARCH_HAS_WALK_MEMORY)

/**
 * @brief 遍历系统内存区域
 * @param start_pfn 起始页帧号
 * @param nr_pages 页数量
 * @param arg 参数值
 * @param func 指针参数
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_walk_system_ram_range(uint64_t start_pfn, uint64_t nr_pages, void *arg, int (*func)(uint64_t, uint64_t, void *))
{
    vmm_resource_t res;
    uint64_t       pfn;
    uint64_t       end_pfn;
    uint64_t       orig_end;
    int            ret = -1;

    res.start          = (uint64_t)start_pfn << VMM_PAGE_SHIFT;
    res.end            = ((uint64_t)(start_pfn + nr_pages) << VMM_PAGE_SHIFT) - 1;
    res.flags          = VMM_IORESOURCE_MEM | VMM_IORESOURCE_BUSY;
    orig_end           = res.end;

    while ((res.start < res.end) && (find_next_res(&vmm_hostmem_resource, &res, NULL, "System RAM", TRUE, TRUE) >= 0)) {
        pfn     = (res.start + VMM_PAGE_SIZE - 1) >> VMM_PAGE_SHIFT;
        end_pfn = (res.end + 1) >> VMM_PAGE_SHIFT;

        if (end_pfn > pfn) {
            ret = (*func)(pfn, end_pfn - pfn, arg);
        }

        if (ret != 0) {
            break;
        }

        res.start = res.end + 1;
        res.end   = orig_end;
    }

    return ret;
}

#endif

/**
 * @brief 移除架构相关的内存预留
 * @param avail 可用量值
 * @return 内存操作结果
 */
void __weak arch_remove_reservations(vmm_resource_t *avail) {}

/**
 * @brief 简单对齐资源
 * @param data 用户自定义数据指针
 * @param avail 可用量值
 * @param size 数据大小（字节数）
 * @param align 对齐要求
 * @return 成功返回VMM_OK，失败返回错误码
 */
static resource_size_t simple_align_resource(void *data, const vmm_resource_t *avail, resource_size_t size, resource_size_t align)
{
    return avail->start;
}

/**
 * @brief 裁剪资源范围
 * @param res 资源结构体指针
 * @param min 最小值
 * @param max 最大值
 */
static void resource_clip(vmm_resource_t *res, resource_size_t min, resource_size_t max)
{
    if (res->start < min) {
        res->start = min;
    }

    if (res->end > max) {
        res->end = max;
    }
}

/*
 * Find empty slot in the resource tree with the given range and
 * alignment constraints
 */
/**
 * @brief 查找可用资源
 * @param root 资源树的根节点，其子资源之间的空隙作为候选区间
 * @param old 需要为其腾出位置的原资源（首次分配时为 NULL）
 * @param new 待定位的资源，其 flags 参与计算，成功时回填 start 与 end
 * @param size 需要分配的大小（字节数）
 * @param constraint 范围与对齐约束（min、max、align、alignf、alignf_data）
 * @return 成功返回VMM_OK，无满足约束的空闲区间返回VMM_ERR_BUSY
 */
static int __find_resource(
    vmm_resource_t *root, vmm_resource_t *old, vmm_resource_t *new, resource_size_t size, struct resource_constraint *constraint)
{
    vmm_resource_t *this = root->child;
    vmm_resource_t tmp   = *new;
    vmm_resource_t avail;
    vmm_resource_t alloc;

    tmp.start = root->start;

    /*
     * Skip past an allocated resource that starts at 0, since the assignment
     * of this->start - 1 to tmp->end below would cause an underflow.
     */
    if (this && this->start == root->start) {
        tmp.start = (this == old) ? old->start : this->end + 1;
        this      = this->sibling;
    }

    for (;;) {
        if (this != NULL) {
            tmp.end = (this == old) ? this->end : this->start - 1;
        } else {
            tmp.end = root->end;
        }

        if (tmp.end < tmp.start) {
            goto next;
        }

        resource_clip(&tmp, constraint->min, constraint->max);
        arch_remove_reservations(&tmp);

        /* Check for overflow after align() */
        avail.start = align(tmp.start, constraint->align);
        avail.end   = tmp.end;
        avail.flags = new->flags & ~VMM_IORESOURCE_UNSET;

        if (avail.start >= tmp.start) {
            alloc.flags = avail.flags;
            alloc.start = constraint->alignf(constraint->alignf_data, &avail, size, constraint->align);
            alloc.end   = alloc.start + size - 1;

            if (vmm_resource_contains(&avail, &alloc) != 0U) {
                new->start = alloc.start;
                new->end   = alloc.end;
                return 0;
            }
        }

    next:

        if (!this || this->end == root->end) {
            break;
        }

        if (this != old) {
            tmp.start = this->end + 1;
        }

        this = this->sibling;
    }

    return VMM_ERR_BUSY;
}

/*
 * Find empty slot in the resource tree given range and alignment.
 */
/**
 * @brief 查找可用资源
 * @param root 根节点指针
 * @param new 新值
 * @param size 数据大小（字节数）
 * @param constraint 内存约束条件指针
 * @return 查找结果，失败返回错误码
 */
static int find_resource(vmm_resource_t *root, vmm_resource_t *new, resource_size_t size, struct resource_constraint *constraint)
{
    return __find_resource(root, NULL, new, size, constraint);
}

/**
 * @brief 重新分配资源
 * @param root 根节点指针
 * @param old 旧值
 * @param newsize 新大小值
 * @param constraint 内存约束条件指针
 * @return 查找结果，失败返回错误码
 */
static int reallocate_resource(vmm_resource_t *root, vmm_resource_t *old, resource_size_t newsize, struct resource_constraint *constraint)
{
    int err            = 0;
    vmm_resource_t new = *old;
    vmm_resource_t *conflict;

    vmm_write_lock(&resource_lock);

    if ((err = __find_resource(root, old, &new, newsize, constraint))) {
        goto out;
    }

    if (vmm_resource_contains(&new, old) != 0U) {
        old->start = new.start;
        old->end   = new.end;
        goto out;
    }

    if (old->child != NULL) {
        err = VMM_ERR_BUSY;
        goto out;
    }

    if (vmm_resource_contains(old, &new) != 0U) {
        old->start = new.start;
        old->end   = new.end;
    } else {
        __release_resource(old);
        *old     = new;
        conflict = __request_resource(root, old);
        BUG_ON(conflict);
    }

out:
    vmm_write_unlock(&resource_lock);
    return err;
}

/**
 * @brief 分配资源
 * @param root 资源树的根节点
 * @param new 待分配的资源，成功时其 start、end 被更新并挂到 root 下
 * @param size 需要分配的大小（字节数）
 * @param min 可用区间的最小起始地址
 * @param max 可用区间的最大结束地址
 * @param align 起始地址的对齐字节数
 * @param alignf 自定义对齐回调，为空时使用 simple_align_resource
 * @param alignf_data 透传给 alignf 的用户参数
 * @return 成功返回VMM_OK，无满足条件的空闲区间或请求冲突返回VMM_ERR_BUSY
 */
int vmm_allocate_resource(
    vmm_resource_t *root, vmm_resource_t *new, resource_size_t size, resource_size_t min, resource_size_t max, resource_size_t align,
    resource_size_t (*alignf)(void *, const vmm_resource_t *, resource_size_t, resource_size_t), void *alignf_data)
{
    int                        err;
    struct resource_constraint constraint;

    if (!alignf) {
        alignf = simple_align_resource;
    }

    constraint.min         = min;
    constraint.max         = max;
    constraint.align       = align;
    constraint.alignf      = alignf;
    constraint.alignf_data = alignf_data;

    if (new->parent != NULL) {
        /* resource is already allocated, try reallocating with
           the new constraints */
        return reallocate_resource(root, new, size, &constraint);
    }

    vmm_write_lock(&resource_lock);
    err = find_resource(root, new, size, &constraint);

    if (err >= 0 && __request_resource(root, new)) {
        err = VMM_ERR_BUSY;
    }

    vmm_write_unlock(&resource_lock);
    return err;
}

/**
 * @brief 查找 资源
 * @param root 根节点指针
 * @param start 遍历起始节点（NULL表示从头开始）
 * @return 成功返回匹配的对象指针，未找到返回NULL
 */
vmm_resource_t *vmm_lookup_resource(vmm_resource_t *root, resource_size_t start)
{
    vmm_resource_t *res;

    vmm_read_lock(&resource_lock);

    for (res = root->child; res; res = res->sibling) {
        if (res->start == start) {
            break;
        }
    }

    vmm_read_unlock(&resource_lock);

    return res;
}

/**
 * @brief 在资源树中为与父资源冲突的新资源寻找空闲区间并插入
 *
 * @param parent 父资源
 * @param new 待插入的资源
 * @return 发生冲突的资源指针，成功插入返回 NULL
 */
static vmm_resource_t *__insert_resource(vmm_resource_t *parent, vmm_resource_t *new)
{
    vmm_resource_t *first = NULL;
    vmm_resource_t *next  = NULL;

    for (;; parent = first) {
        first = __request_resource(parent, new);

        if (!first) {
            return first;
        }

        if (first == parent) {
            return first;
        }

        if (WARN_ON(first == new)) { /* duplicated insertion */
            return first;
        }

        if ((first->start > new->start) || (first->end < new->end)) {
            break;
        }

        if ((first->start == new->start) && (first->end == new->end)) {
            break;
        }
    }

    for (next = first;; next = next->sibling) {
        /* Partial overlap? Bad, and unfixable */
        if (next->start < new->start || next->end > new->end) {
            return next;
        }

        if (!next->sibling) {
            break;
        }

        if (next->sibling->start > new->end) {
            break;
        }
    }

    new->parent   = parent;
    new->sibling  = next->sibling;
    new->child    = first;

    next->sibling = NULL;

    for (next = first; next; next = next->sibling) {
        next->parent = new;
    }

    if (parent->child == first) {
        parent->child = new;
    } else {
        next = parent->child;

        while (next->sibling != first) {
            next = next->sibling;
        }

        next->sibling = new;
    }

    return NULL;
}

/**
 * @brief 检查资源插入是否与已有资源冲突
 * @param parent 父设备树节点
 * @param new 新值
 * @return 成功返回目标指针，失败返回NULL
 */
vmm_resource_t *vmm_insert_resource_conflict(vmm_resource_t *parent, vmm_resource_t *new)
{
    vmm_resource_t *conflict;

    vmm_write_lock(&resource_lock);
    conflict = __insert_resource(parent, new);
    vmm_write_unlock(&resource_lock);
    return conflict;
}

/**
 * @brief 插入 资源
 * @param parent 父设备树节点
 * @param new 新值
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_insert_resource(vmm_resource_t *parent, vmm_resource_t *new)
{
    vmm_resource_t *conflict;

    conflict = vmm_insert_resource_conflict(parent, new);
    return conflict ? VMM_ERR_BUSY : 0;
}

/**
 * @brief 扩展资源以容纳新插入的子资源
 * @param root 根节点指针
 * @param new 新值
 */
void vmm_insert_resource_expand_to_fit(vmm_resource_t *root, vmm_resource_t *new)
{
    if (new->parent != NULL) {
        return;
    }

    vmm_write_lock(&resource_lock);

    for (;;) {
        vmm_resource_t *conflict;

        conflict = __insert_resource(root, new);

        if (!conflict) {
            break;
        }

        if (conflict == root) {
            break;
        }

        /* Ok, expand resource to cover the conflict, then try again .. */
        if (conflict->start < new->start) {
            new->start = conflict->start;
        }

        if (conflict->end > new->end) {
            new->end = conflict->end;
        }

        vmm_printf("Expanded resource %s due to conflict with %s\n", new->name, conflict->name);
    }

    vmm_write_unlock(&resource_lock);
}

/**
 * @brief   调整资源范围
 * @param res 资源结构体指针
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param size 数据大小（字节数）
 * @return 成功返回VMM_OK，失败返回错误码
 */
static int __adjust_resource(vmm_resource_t *res, resource_size_t start, resource_size_t size)
{
    vmm_resource_t *tmp    = NULL;
    vmm_resource_t *parent = res->parent;
    resource_size_t end    = start + size - 1;
    int             result = VMM_ERR_BUSY;

    if (!parent) {
        goto skip;
    }

    if ((start < parent->start) || (end > parent->end)) {
        goto out;
    }

    if (res->sibling && (res->sibling->start <= end)) {
        goto out;
    }

    tmp = parent->child;

    if (tmp != res) {
        while (tmp->sibling != res) {
            tmp = tmp->sibling;
        }

        if (start <= tmp->end) {
            goto out;
        }
    }

skip:

    for (tmp = res->child; tmp; tmp = tmp->sibling) {
        if ((tmp->start < start) || (tmp->end > end)) {
            goto out;
        }
    }

    res->start = start;
    res->end   = end;
    result     = 0;

out:
    return result;
}

/**
 * @brief 调整资源范围
 * @param res 资源结构体指针
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param size 数据大小（字节数）
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_adjust_resource(vmm_resource_t *res, resource_size_t start, resource_size_t size)
{
    int result;

    vmm_write_lock(&resource_lock);
    result = __adjust_resource(res, start, size);
    vmm_write_unlock(&resource_lock);
    return result;
}

/**
 * @brief 获取资源对齐值
 * @param res 资源结构体指针
 * @return 成功返回VMM_OK，失败返回错误码
 */
resource_size_t vmm_resource_alignment(vmm_resource_t *res)
{
    switch (res->flags & (VMM_IORESOURCE_SIZEALIGN | VMM_IORESOURCE_STARTALIGN)) {
        case VMM_IORESOURCE_SIZEALIGN:
            return vmm_resource_size(res);

        case VMM_IORESOURCE_STARTALIGN:
            return res->start;

        default:
            return 0;
    }
}

DECLARE_COMPLETION(__req_reg_completion);

/**
 * @brief 预留并拆分资源区域
 * @param root 根节点指针
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param end 结束位置或结束地址
 * @param name 目标对象的名称
 * @return 成功返回VMM_OK，失败返回错误码
 */
static void __init __reserve_region_with_split(vmm_resource_t *root, resource_size_t start, resource_size_t end, const char *name)
{
    vmm_resource_t *parent = root;
    vmm_resource_t *conflict;
    vmm_resource_t *res      = alloc_resource();
    vmm_resource_t *next_res = NULL;

    if (!res) {
        return;
    }

    res->name  = name;
    res->start = start;
    res->end   = end;
    res->flags = VMM_IORESOURCE_BUSY;

    for (;;) {

        conflict = __request_resource(parent, res);

        if (!conflict) {
            if (!next_res) {
                break;
            }

            res      = next_res;
            next_res = NULL;
            continue;
        }

        /* conflict covered whole area */
        if (conflict->start <= res->start && conflict->end >= res->end) {
            free_resource(res);
            WARN_ON(next_res);
            break;
        }

        /* failed, split and try again */
        if (conflict->start > res->start) {
            end      = res->end;
            res->end = conflict->start - 1;

            if (conflict->end < end) {
                next_res = alloc_resource();

                if (!next_res) {
                    free_resource(res);
                    break;
                }

                next_res->name  = name;
                next_res->start = conflict->end + 1;
                next_res->end   = end;
                next_res->flags = VMM_IORESOURCE_BUSY;
            }
        } else {
            res->start = conflict->end + 1;
        }
    }
}

/**
 * @brief 预留并拆分资源区域
 * @param root 根节点指针
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param end 结束位置或结束地址
 * @param name 目标对象的名称
 * @return 成功返回VMM_OK，失败返回错误码
 */
void __init vmm_reserve_region_with_split(vmm_resource_t *root, resource_size_t start, resource_size_t end, const char *name)
{
    int abort = 0;

    vmm_write_lock(&resource_lock);

    if (root->start > start || root->end < end) {
        vmm_printf("requested range [0x%llx-0x%llx] not in root %pr\n", (uint64_t)start, (uint64_t)end, root);

        if (start > root->end || end < root->start) {
            abort = 1;
        } else {
            if (end > root->end) {
                end = root->end;
            }

            if (start < root->start) {
                start = root->start;
            }

            vmm_printf("fixing request to [0x%llx-0x%llx]\n", (uint64_t)start, (uint64_t)end);
        }
    }

    if (!abort) {
        __reserve_region_with_split(root, start, end, name);
    }

    vmm_write_unlock(&resource_lock);
}

/**
 * @brief   请求 区域
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param n 起始位置编号
 * @param name 目标对象的名称
 * @param flags 标志位
 * @return 成功返回目标指针，失败返回NULL
 */
vmm_resource_t *__vmm_request_region(vmm_resource_t *parent, resource_size_t start, resource_size_t n, const char *name, int flags)
{
    vmm_resource_t *res = alloc_resource();

    if (!res) {
        return NULL;
    }

    res->name  = name;
    res->start = start;
    res->end   = start + n - 1;
    res->flags = vmm_resource_type(parent);
    res->flags |= VMM_IORESOURCE_BUSY | flags;

    vmm_write_lock(&resource_lock);

    for (;;) {
        vmm_resource_t *conflict;

        conflict = __request_resource(parent, res);

        if (!conflict) {
            break;
        }

        if (conflict != parent) {
            parent = conflict;

            if (!(conflict->flags & VMM_IORESOURCE_BUSY)) {
                continue;
            }
        }

        if (conflict->flags & flags & VMM_IORESOURCE_MUXED) {
            vmm_write_unlock(&resource_lock);
            vmm_completion_wait(&__req_reg_completion);
            vmm_write_lock(&resource_lock);
            continue;
        }

        /* Uhhuh, that didn't work out.. */
        free_resource(res);
        res = NULL;
        break;
    }

    vmm_write_unlock(&resource_lock);
    return res;
}

/**
 * @brief   检查 区域
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param n 起始位置编号
 * @return 成功返回VMM_OK，失败返回错误码
 */
int __vmm_check_region(vmm_resource_t *parent, resource_size_t start, resource_size_t n)
{
    vmm_resource_t *res;

    res = __vmm_request_region(parent, start, n, "check-region", 0);

    if (!res) {
        return VMM_ERR_BUSY;
    }

    vmm_release_resource(res);
    free_resource(res);
    return 0;
}

/**
 * @brief   释放IO内存区域
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param n 起始位置编号
 */
void __vmm_release_region(vmm_resource_t *parent, resource_size_t start, resource_size_t n)
{
    vmm_resource_t **p;
    resource_size_t  end;

    p   = &parent->child;
    end = start + n - 1;

    vmm_write_lock(&resource_lock);

    for (;;) {
        vmm_resource_t *res = *p;

        if (!res) {
            break;
        }

        if (res->start <= start && res->end >= end) {
            if (!(res->flags & VMM_IORESOURCE_BUSY)) {
                p = &res->child;
                continue;
            }

            if (res->start != start || res->end != end) {
                break;
            }

            *p = res->sibling;
            vmm_write_unlock(&resource_lock);

            if (res->flags & VMM_IORESOURCE_MUXED) {
                vmm_completion_complete(&__req_reg_completion);
            }

            free_resource(res);
            return;
        }

        p = &res->sibling;
    }

    vmm_write_unlock(&resource_lock);

    vmm_printf(
        "Trying to free nonexistent resource "
        "<%016llx-%016llx>\n",
        (uint64_t)start, (uint64_t)end);
}

#ifdef CONFIG_MEMORY_HOTREMOVE
/**
 * @brief 释放可调整内存区域
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param size 数据大小（字节数）
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_release_mem_region_adjustable(vmm_resource_t *parent, resource_size_t start, resource_size_t size)
{
    vmm_resource_t **p;
    vmm_resource_t  *res;
    vmm_resource_t  *new_res;
    resource_size_t  end;
    int              ret = VMM_ERR_INVALID;

    end                  = start + size - 1;

    if ((start < parent->start) || (end > parent->end)) {
        return ret;
    }

    /* The alloc_resource() result gets checked later */
    new_res = alloc_resource();

    p       = &parent->child;
    vmm_write_lock(&resource_lock);

    while ((res = *p)) {
        if (res->start >= end) {
            break;
        }

        /* look for the next resource if it does not fit into */
        if (res->start > start || res->end < end) {
            p = &res->sibling;
            continue;
        }

        if (!(res->flags & VMM_IORESOURCE_MEM)) {
            break;
        }

        if (!(res->flags & VMM_IORESOURCE_BUSY)) {
            p = &res->child;
            continue;
        }

        /* found the target resource; let's adjust accordingly */
        if (res->start == start && res->end == end) {
            /* free the whole entry */
            *p = res->sibling;
            free_resource(res);
            ret = 0;
        } else if (res->start == start && res->end != end) {
            /* adjust the start */
            ret = __adjust_resource(res, end + 1, res->end - end);
        } else if (res->start != start && res->end == end) {
            /* adjust the end */
            ret = __adjust_resource(res, res->start, start - res->start);
        } else {
            /* split into two entries */
            if (!new_res) {
                ret = VMM_ERR_NOMEM;
                break;
            }

            new_res->name    = res->name;
            new_res->start   = end + 1;
            new_res->end     = res->end;
            new_res->flags   = res->flags;
            new_res->parent  = res->parent;
            new_res->sibling = res->sibling;
            new_res->child   = NULL;

            ret              = __adjust_resource(res, res->start, start - res->start);

            if (ret) {
                break;
            }

            res->sibling = new_res;
            new_res      = NULL;
        }

        break;
    }

    vmm_write_unlock(&resource_lock);
    free_resource(new_res);
    return ret;
}
#endif /* CONFIG_MEMORY_HOTREMOVE */

/**
 * @brief 释放托管设备资源
 * @param dev 设备结构体指针
 * @param ptr 通用指针
 */
static void devm_resource_release(vmm_device_t *dev, void *ptr)
{
    vmm_resource_t **r = ptr;

    vmm_release_resource(*r);
}

/**
 * @brief 使用托管方式请求设备资源
 * @param dev 设备结构体指针
 * @param root 根节点指针
 * @param new 新值
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_devm_request_resource(vmm_device_t *dev, vmm_resource_t *root, vmm_resource_t *new)
{
    vmm_resource_t  *conflict = NULL;
    vmm_resource_t **ptr      = NULL;

    ptr                       = vmm_device_resource_alloc(devm_resource_release, sizeof(*ptr));

    if (!ptr) {
        return VMM_ERR_NOMEM;
    }

    *ptr     = new;

    conflict = vmm_request_resource_conflict(root, new);

    if (conflict != NULL) {
        vmm_printf("%s: resource collision: %pR conflicts with %s %pR\n", dev->name, new, conflict->name, conflict);
        vmm_device_resource_free(ptr);
        return VMM_ERR_BUSY;
    }

    vmm_device_resource_add(dev, ptr);
    return 0;
}

/**
 * @brief 检查托管资源是否匹配指定地址
 * @param dev 设备结构体指针
 * @param res 资源结构体指针
 * @param data 用户自定义数据指针
 * @return 检查结果
 */
static int devm_resource_match(vmm_device_t *dev, void *res, void *data)
{
    vmm_resource_t **ptr = res;

    return *ptr == data;
}

/**
 * @brief 释放托管设备资源
 * @param dev 设备结构体指针
 * @param new 新值
 */
void vmm_devm_release_resource(vmm_device_t *dev, vmm_resource_t *new)
{
    WARN_ON(vmm_device_resource_release(dev, devm_resource_release, devm_resource_match, new));
}

/**
 * @brief 区域设备资源结构，将I/O资源绑定到设备区域
 */
struct region_device_resource {
    vmm_resource_t *parent; /**< 父节点 */
    resource_size_t start;  /**< 起始 */
    resource_size_t n;
};

/**
 * @brief 释放托管设备内存区域
 * @param dev 设备结构体指针
 * @param res 资源结构体指针
 */
static void devm_region_release(vmm_device_t *dev, void *res)
{
    struct region_device_resource *this = res;

    __vmm_release_region(this->parent, this->start, this->n);
}

/**
 * @brief 检查托管设备区域是否匹配
 * @param dev 设备结构体指针
 * @param res 资源结构体指针
 * @param match_data 匹配数据指针
 * @return 检查结果
 */
static int devm_region_match(vmm_device_t *dev, void *res, void *match_data)
{
    struct region_device_resource *this  = res;
    struct region_device_resource *match = match_data;

    return this->parent == match->parent && this->start == match->start && this->n == match->n;
}

/**
 * @brief 使用托管方式请求I/O或内存区域
 * @param dev 设备结构体指针
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param n 起始位置编号
 * @param name 目标对象的名称
 * @return 成功返回目标指针，失败返回NULL
 */
vmm_resource_t *__vmm_devm_request_region(vmm_device_t *dev, vmm_resource_t *parent, resource_size_t start, resource_size_t n, const char *name)
{
    struct region_device_resource *dr = NULL;
    vmm_resource_t                *res;

    dr = vmm_device_resource_alloc(devm_region_release, sizeof(struct region_device_resource));

    if (!dr) {
        return NULL;
    }

    dr->parent = parent;
    dr->start  = start;
    dr->n      = n;

    res        = __vmm_request_region(parent, start, n, name, 0);

    if (res != NULL) {
        vmm_device_resource_add(dev, dr);
    } else {
        vmm_device_resource_free(dr);
    }

    return res;
}

/**
 * @brief 释放托管的I/O或内存区域
 * @param dev 设备结构体指针
 * @param parent 父设备树节点
 * @param start 遍历起始节点（NULL表示从头开始）
 * @param n 起始位置编号
 */
void __vmm_devm_release_region(vmm_device_t *dev, vmm_resource_t *parent, resource_size_t start, resource_size_t n)
{
    struct region_device_resource match_data = {parent, start, n};

    __vmm_release_region(parent, start, n);
    WARN_ON(vmm_device_resource_destroy(dev, devm_region_release, devm_region_match, &match_data));
}

/*
 * Called from init/main.c to reserve IO ports.
 */
#define MAXRESERVE 4

/**
 * @brief 预留资源设置
 * @param str 待处理的字符串
 * @return 成功返回VMM_OK，失败返回错误码
 */
static int __init reserve_setup(char *str)
{
    static int            reserved;
    static vmm_resource_t reserve[MAXRESERVE];

    for (;;) {
        uint32_t io_start;
        uint32_t io_num;
        int      x = reserved;

        if (vmm_get_option(&str, (int *)&io_start) != 2) {
            break;
        }

        if (vmm_get_option(&str, (int *)&io_num) == 0) {
            break;
        }

        if (x < MAXRESERVE) {
            vmm_resource_t *res = reserve + x;
            res->name           = "reserved";
            res->start          = io_start;
            res->end            = io_start + io_num - 1;
            res->flags          = VMM_IORESOURCE_BUSY;
            res->child          = NULL;

            if (vmm_request_resource(res->start >= 0x10000 ? &vmm_hostmem_resource : &vmm_hostio_resource, res) == 0) {
                reserved = x + 1;
            }
        }
    }

    return 1;
}

vmm_early_param("reserve=", reserve_setup);

/**
 * @brief 主机内存映射完整性检查
 * @param addr 地址值
 * @param size 数据大小（字节数）
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_hostmem_map_sanity_check(resource_size_t addr, uint64_t size)
{
    vmm_resource_t *p   = &vmm_hostmem_resource;
    int             err = 0;
    loff_t          l;

    vmm_read_lock(&resource_lock);

    for (p = p->child; p; p = r_next(p, &l)) {
        /*
         * We can probably skip the resources without
         * VMM_IORESOURCE_IO attribute?
         */
        if (p->start >= addr + size) {
            continue;
        }

        if (p->end < addr) {
            continue;
        }

        if (VMM_PFN_DOWN(p->start) <= VMM_PFN_DOWN(addr) && VMM_PFN_DOWN(p->end) >= VMM_PFN_DOWN(addr + size - 1)) {
            continue;
        }

        /*
         * if a resource is "BUSY", it's not a hardware resource
         * but a driver mapping of such a resource; we don't want
         * to warn for those; some drivers legitimately map only
         * partial hardware resources. (example: vesafb)
         */
        if (p->flags & VMM_IORESOURCE_BUSY) {
            continue;
        }

        vmm_printf(
            "resource sanity check: requesting "
            "[mem %#010llx-%#010llx], which spans "
            "more than %s %pR\n",
            (uint64_t)addr, (uint64_t)(addr + size - 1), p->name, p);
        err = -1;
        break;
    }

    vmm_read_unlock(&resource_lock);

    return err;
}

#ifdef CONFIG_STRICT_DEVMEM
static int strict_hostmem_checks = 1;
#else
static int strict_hostmem_checks;
#endif

/**
 * @brief 检查主机内存资源是否为独占类型
 * @param addr 地址值
 * @return 成功返回VMM_OK，失败返回错误码
 */
int vmm_hostmem_is_exclusive(uint64_t addr)
{
    vmm_resource_t *p   = &vmm_hostmem_resource;
    int             err = 0;
    loff_t          l;
    int             size = VMM_PAGE_SIZE;

    if (!strict_hostmem_checks) {
        return 0;
    }

    addr = addr & VMM_PAGE_MASK;

    vmm_read_lock(&resource_lock);

    for (p = p->child; p; p = r_next(p, &l)) {
        /*
         * We can probably skip the resources without
         * VMM_IORESOURCE_IO attribute?
         */
        if (p->start >= addr + size) {
            break;
        }

        if (p->end < addr) {
            continue;
        }

        if (p->flags & VMM_IORESOURCE_BUSY && p->flags & VMM_IORESOURCE_EXCLUSIVE) {
            err = 1;
            break;
        }
    }

    vmm_read_unlock(&resource_lock);

    return err;
}

/**
 * @brief 严格主机内存分配
 * @param str 待处理的字符串
 * @return 成功返回VMM_OK，失败返回错误码
 */
static int __init strict_hostmem(char *str)
{
    if (strstr(str, "relaxed") != NULL) {
        strict_hostmem_checks = 0;
    }

    if (strstr(str, "strict") != NULL) {
        strict_hostmem_checks = 1;
    }

    return 1;
}

vmm_early_param("hostmem=", strict_hostmem);
