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
 * @file vmm_host_virtual_address_pool.c
 * @author Anup patel (anup@brainfault.org)
 * @brief 主机虚拟地址池（Host Virtual Address Pool）管理实现
 */

#include <libs/buddy.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_virtual_address_pool.h>
#include <vmm_spinlocks.h>
#include <vmm_stdio.h>

#define VIRTUAL_ADDR_POOL_MIN_BIN (VMM_PAGE_SHIFT)
#define VIRTUAL_ADDR_POOL_MAX_BIN (__builtin_ctz(CONFIG_VIRTUAL_ADDR_POOL_ALIGN_MB) + 20)

/**
 * @brief 主机虚拟地址池控制结构，管理虚拟地址区间的分配
 */
struct vmm_host_virtual_address_pool_ctrl {
    virtual_addr_t         virtual_address_pool_start;      /**< 虚拟地址池起始地址 */
    virtual_size_t         virtual_address_pool_size;       /**< 虚拟地址池总大小（字节） */
    uint32_t               virtual_address_pool_page_count; /**< 虚拟地址池总页数 */
    struct buddy_allocator ba;                              /**< 管理池内空闲区间的伙伴分配器 */
};

static struct vmm_host_virtual_address_pool_ctrl vpctrl;

/**
 * @brief          从虚拟地址池中分配指定大小的虚拟地址区间
 *
 * @param[out]     va   用于返回分配到的虚拟地址
 * @param[in]      size 需要分配的字节数
 *
 * @return         VMM_OK 表示成功；VMM_ERR_INVALID 表示 va 为空；其它为分配器错误码
 */
int vmm_host_virtual_address_pool_alloc(virtual_addr_t *va, virtual_size_t size)
{
    int      rc;
    uint64_t addr;

    if (!va) {
        return VMM_ERR_INVALID;
    }

    rc = buddy_mem_alloc(&vpctrl.ba, size, &addr);

    if (!rc) {
        *va = addr;
    }

    return rc;
}

/**
 * @brief          在虚拟地址池中预留指定范围的地址，防止被后续分配使用
 *
 * @param[in]      va   要预留的起始虚拟地址
 * @param[in]      size 要预留的字节数
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示范围超出池边界；其它为分配器错误码
 */
int vmm_host_virtual_address_pool_reserve(virtual_addr_t va, virtual_size_t size)
{
    if ((va < vpctrl.virtual_address_pool_start) || ((vpctrl.virtual_address_pool_start + vpctrl.virtual_address_pool_size) < (va + size))) {
        return VMM_ERR_FAIL;
    }

    return buddy_mem_reserve(&vpctrl.ba, va, size);
}

/**
 * @brief          在虚拟地址池中查找包含指定地址的分配块
 *
 * @param[in]      va       待查找的虚拟地址
 * @param[out]     alloc_va 用于返回所在分配块的起始地址（可为 NULL）
 * @param[out]     alloc_sz 用于返回所在分配块的大小（可为 NULL）
 *
 * @return         VMM_OK 表示成功；其它为分配器错误码
 */
int vmm_host_virtual_address_pool_find(virtual_addr_t va, virtual_addr_t *alloc_va, virtual_size_t *alloc_sz)
{
    int      rc;
    uint64_t ava;
    uint64_t asz;

    rc = buddy_mem_find(&vpctrl.ba, va, &ava, NULL, &asz);

    if (rc != 0) {
        return rc;
    }

    if (alloc_va != NULL) {
        *alloc_va = ava;
    }

    if (alloc_sz != NULL) {
        *alloc_sz = asz;
    }

    return VMM_OK;
}

/**
 * @brief          将虚拟地址池中指定范围的地址归还给分配器
 *
 * @param[in]      va   要释放的起始虚拟地址
 * @param[in]      size 要释放的字节数
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示范围超出池边界；其它为分配器错误码
 */
int vmm_host_virtual_address_pool_free(virtual_addr_t va, virtual_size_t size)
{
    if ((va < vpctrl.virtual_address_pool_start) || ((vpctrl.virtual_address_pool_start + vpctrl.virtual_address_pool_size) < (va + size))) {
        return VMM_ERR_FAIL;
    }

    return buddy_mem_partial_free(&vpctrl.ba, va, size);
}

/**
 * @brief          检查虚拟地址池中指定虚拟地址是否空闲（未被分配）
 *
 * @param[in]      va 待检查的虚拟地址
 *
 * @return         TRUE 表示地址在池内且未被分配；否则返回 FALSE
 */
bool vmm_host_virtual_address_pool_page_isfree(virtual_addr_t va)
{
    bool ret = FALSE;

    if ((va < vpctrl.virtual_address_pool_start) || ((vpctrl.virtual_address_pool_start + vpctrl.virtual_address_pool_size) <= va)) {
        return ret;
    }

    if (buddy_mem_find(&vpctrl.ba, va, NULL, NULL, NULL) != VMM_OK) {
        ret = TRUE;
    }

    return ret;
}

/**
 * @brief          获取虚拟地址池中当前空闲的页数
 *
 * @return         当前空闲页数
 */
uint32_t vmm_host_virtual_address_pool_free_page_count(void)
{
    return buddy_bins_free_space(&vpctrl.ba) >> VMM_PAGE_SHIFT;
}

/**
 * @brief          获取虚拟地址池的总页数
 *
 * @return         虚拟地址池的总页数
 */
uint32_t vmm_host_virtual_address_pool_total_page_count(void)
{
    return vpctrl.virtual_address_pool_page_count;
}

/**
 * @brief          获取虚拟地址池的起始地址
 *
 * @return         虚拟地址池的起始虚拟地址
 */
virtual_addr_t vmm_host_virtual_address_pool_base(void)
{
    return vpctrl.virtual_address_pool_start;
}

/**
 * @brief          获取虚拟地址池的总大小
 *
 * @return         虚拟地址池的总大小（字节）
 */
virtual_size_t vmm_host_virtual_address_pool_size(void)
{
    return vpctrl.virtual_address_pool_size;
}

/**
 * @brief          检查给定虚拟地址是否位于虚拟地址池范围内
 *
 * @param[in]      addr 待检查的虚拟地址
 *
 * @return         地址在池内返回 TRUE，否则返回 FALSE
 */
bool vmm_host_virtual_address_pool_isvalid(virtual_addr_t addr)
{
    if ((vpctrl.virtual_address_pool_start <= addr) && (addr < (vpctrl.virtual_address_pool_start + vpctrl.virtual_address_pool_size))) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief          估算管理指定大小虚拟地址池所需的内部管理（House-Keeping）内存
 *
 * @param[in]      size 虚拟地址池的总大小（字节）
 *
 * @return         所需管理内存的字节数（池大小的 1/256）
 */
virtual_size_t __init vmm_host_virtual_address_pool_estimate_hksize(virtual_size_t size)
{
    /*
     * 虚拟地址池内部管理内存 = 池总大小 / 256：
     * 12MB   池 => 48KB   管理内存
     * 16MB   池 => 64KB   管理内存
     * 32MB   池 => 128KB  管理内存
     * 64MB   池 => 256KB  管理内存
     * 128MB  池 => 512KB  管理内存
     * 256MB  池 => 1024KB 管理内存
     * 512MB  池 => 2048KB 管理内存
     * 1024MB 池 => 4096KB 管理内存
     * 依此类推……
     */
    return size >> 8;
}

/**
 * @brief          将虚拟地址池的分配状态输出到字符设备
 *
 * @param[in]      cdev 输出目标字符设备
 *
 * @return         VMM_OK 表示成功
 */
int vmm_host_virtual_address_pool_print_state(vmm_char_device_t *cdev)
{
    uint64_t idx;

    vmm_cdev_printf(cdev, "VIRTUAL_ADDR_POOL State\n");

    for (idx = VIRTUAL_ADDR_POOL_MIN_BIN; idx <= VIRTUAL_ADDR_POOL_MAX_BIN; idx++) {
        if (idx < 10) {
            vmm_cdev_printf(cdev, "  [BLOCK %4dB]: ", 1 << idx);
        } else if (idx < 20) {
            vmm_cdev_printf(cdev, "  [BLOCK %4dK]: ", 1 << (idx - 10));
        } else {
            vmm_cdev_printf(cdev, "  [BLOCK %4dM]: ", 1 << (idx - 20));
        }

        vmm_cdev_printf(cdev, "%5lu area(s), %5lu free block(s)\n", buddy_bins_area_count(&vpctrl.ba, idx), buddy_bins_block_count(&vpctrl.ba, idx));
    }

    vmm_cdev_printf(cdev, "VIRTUAL_ADDR_POOL House-Keeping State\n");
    vmm_cdev_printf(cdev, "  Buddy Areas: %lu free out of %lu\n", buddy_hk_area_free(&vpctrl.ba), buddy_hk_area_total(&vpctrl.ba));

    return VMM_OK;
}

/**
 * @brief          初始化虚拟地址池，配置伙伴分配器的管理区域和地址范围
 *
 * @param[in]      base   虚拟地址池的起始地址
 * @param[in]      size   虚拟地址池的总大小（字节）
 * @param[in]      hkbase 内部管理内存区起始地址（须位于池范围内）
 *
 * @return         VMM_OK 表示成功；VMM_ERR_FAIL 表示 hkbase 越界；其它为分配器错误码
 */
int __init vmm_host_virtual_address_pool_init(virtual_addr_t base, virtual_size_t size, virtual_addr_t hkbase)
{
    int            rc;
    virtual_size_t hksize;

    vmm_init_printf("virtual_address_pool: base=0x%" PRIADDR " size=%" PRISIZE "\n", base, size);

    if ((hkbase < base) || ((base + size) <= hkbase)) {
        return VMM_ERR_FAIL;
    }

    hksize = vmm_host_virtual_address_pool_estimate_hksize(size);

    vmm_init_printf("virtual_address_pool: hkbase=0x%" PRIADDR " hksize=%" PRISIZE "\n", hkbase, hksize);

    vpctrl.virtual_address_pool_start = base;
    vpctrl.virtual_address_pool_size  = size;
    vpctrl.virtual_address_pool_start &= ~VMM_PAGE_MASK;
    vpctrl.virtual_address_pool_size &= ~VMM_PAGE_MASK;
    vpctrl.virtual_address_pool_page_count = vpctrl.virtual_address_pool_size >> VMM_PAGE_SHIFT;

    rc = buddy_allocator_init(&vpctrl.ba, (void *)hkbase, hksize, base, size, VIRTUAL_ADDR_POOL_MIN_BIN, VIRTUAL_ADDR_POOL_MAX_BIN);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (rc != 0) {
        return rc;
    }

    return VMM_OK;
}
