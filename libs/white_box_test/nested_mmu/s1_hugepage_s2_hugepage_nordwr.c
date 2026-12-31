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
 * @file s1_hugepage_s2_hugepage_nordwr.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 嵌套 MMU 测试：stage-1 大页与 stage-2 大页的不可读写映射
 *
 * This tests the handling of no-read-write huge_pages in stage1 and
 * stage2 page tables.
 */

#include <vmm_error.h>
#include <vmm_modules.h>

#undef DEBUG

#include "nested_mmu_test.h"

#define MODULE_DESC      "s1_huge_page_s2_huge_page_nordwr test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      s1_huge_page_s2_huge_page_nordwr_init
#define MODULE_EXIT      s1_huge_page_s2_huge_page_nordwr_exit

/**
 * @brief 执行 s1_huge_page_s2_huge_page_nordwr 嵌套 MMU 场景
 *
 * @details 先分配 2 个宿主大页（可读写普通内存）作为映射目标；创建 stage-1 与 stage-2 页表，stage-1 按宿主大页（vmm_host_huge_page_size()）粒度、stage-2 按宿主大页（vmm_host_huge_page_size()）粒度建立映射。stage-1 设置三块区域：第一、三块不可读不可写，第二块可读写；stage-2 对第一、二块使用不可读写映射，对第三块使用可读写映射。随后在每块区域的三个四分之一分片边界处，按 8/16/32 位宽度分别做读、写探测：第一、三块应在 stage-1 产生读/写异常，第二块应通过 stage-1 但在 stage-2 产生读/写异常（输出的中间地址为客户机物理地址），三块均不允许成功访问。任一探测返回错误或地址、故障标志与预期不符时跳转清理并返回。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号（本测试未使用）
 *
 * @return 全部探测符合预期返回 VMM_OK；内存分配、页表创建、地址查找、映射或探测失败时返回相应错误码
 */
static int s1_huge_page_s2_huge_page_nordwr_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                    rc = VMM_OK;
    struct mmu_page_table *s1_page_table;
    struct mmu_page_table *s2_page_table;
    virtual_addr_t         map_host_va;
    physical_addr_t        map_host_pa;
    physical_addr_t        map_rdwr_s1_host_pa;
    physical_addr_t        map_rdwr_s2_host_pa;
    physical_addr_t        map_guest_va;
    physical_addr_t        map_guest_pa;
    physical_addr_t        map_rdwr_s1_guest_va;
    physical_addr_t        map_rdwr_s1_guest_pa;
    physical_addr_t        map_rdwr_s2_guest_va;
    physical_addr_t        map_rdwr_s2_guest_pa;

    nested_mmu_test_alloc_huge_pages(cdev, test, rc, fail, 2, NESTED_MMU_TEST_RDWR_MEM_FLAGS, &map_host_va, &map_host_pa);

    map_rdwr_s1_host_pa = map_host_pa;
    map_rdwr_s2_host_pa = map_host_pa + vmm_host_huge_page_size();

    nested_mmu_test_alloc_page_table(cdev, test, rc, fail_free_host_huge_page, MMU_STAGE1, &s1_page_table);

    nested_mmu_test_alloc_page_table(cdev, test, rc, fail_free_s1_page_table, MMU_STAGE2, &s2_page_table);

    nested_mmu_test_find_free_addr(
        cdev, test, rc, fail_free_s2_page_table, s1_page_table, nested_mmu_test_best_min_addr(s1_page_table), vmm_host_huge_page_shift(),
        &map_guest_va);

    nested_mmu_test_find_free_addr(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, nested_mmu_test_best_min_addr(s2_page_table), vmm_host_huge_page_shift(),
        &map_guest_pa);

    map_rdwr_s1_guest_va = map_guest_va + vmm_host_huge_page_size();
    map_rdwr_s1_guest_pa = map_guest_pa + vmm_host_huge_page_size();
    map_rdwr_s2_guest_va = map_guest_va + (2 * vmm_host_huge_page_size());
    map_rdwr_s2_guest_pa = map_guest_pa + (2 * vmm_host_huge_page_size());

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s1_page_table, map_guest_va, map_guest_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_NORDWR_MEM_FLAGS);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s1_page_table, map_rdwr_s1_guest_va, map_rdwr_s1_guest_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_RDWR_MEM_FLAGS);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s1_page_table, map_rdwr_s2_guest_va, map_rdwr_s2_guest_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_NORDWR_MEM_FLAGS);

    nested_mmu_test_idmap_stage1(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, vmm_host_huge_page_size(), NESTED_MMU_TEST_RDWR_REG_FLAGS);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, map_guest_pa, map_host_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_NORDWR_REG_FLAGS);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, map_rdwr_s1_guest_pa, map_rdwr_s1_host_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_NORDWR_REG_FLAGS);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, map_rdwr_s2_guest_pa, map_rdwr_s2_host_pa, vmm_host_huge_page_size(),
        NESTED_MMU_TEST_RDWR_REG_FLAGS);

#define chunk_start 0
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))
#define chunk_mid   (chunk_start + ((chunk_end - chunk_start) / 2))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint8_t), MMU_TEST_WIDTH_8BIT,
        map_guest_va + chunk_start + sizeof(uint8_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT | MMU_TEST_WRITE, map_guest_va + chunk_start + sizeof(uint8_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint8_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT | MMU_TEST_WRITE, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint8_t), MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT, map_rdwr_s2_guest_va + chunk_end - sizeof(uint8_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT | MMU_TEST_WRITE, map_rdwr_s2_guest_va + chunk_end - sizeof(uint8_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end
#undef chunk_mid

#define chunk_start (1 * (vmm_host_huge_page_size() / 4))
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))
#define chunk_mid   (chunk_start + ((chunk_end - chunk_start) / 2))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint16_t), MMU_TEST_WIDTH_16BIT,
        map_guest_va + chunk_start + sizeof(uint16_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT | MMU_TEST_WRITE, map_guest_va + chunk_start + sizeof(uint16_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint16_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT | MMU_TEST_WRITE, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint16_t), MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT, map_rdwr_s2_guest_va + chunk_end - sizeof(uint16_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT | MMU_TEST_WRITE, map_rdwr_s2_guest_va + chunk_end - sizeof(uint16_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end
#undef chunk_mid

#define chunk_start (2 * (vmm_host_huge_page_size() / 4))
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))
#define chunk_mid   (chunk_start + ((chunk_end - chunk_start) / 2))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint32_t), MMU_TEST_WIDTH_32BIT,
        map_guest_va + chunk_start + sizeof(uint32_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_guest_va + chunk_start + sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT | MMU_TEST_WRITE, map_guest_va + chunk_start + sizeof(uint32_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint32_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s1_guest_va + chunk_mid + sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT | MMU_TEST_WRITE, map_rdwr_s1_guest_pa + chunk_mid + sizeof(uint32_t), MMU_TEST_FAULT_WRITE);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT, map_rdwr_s2_guest_va + chunk_end - sizeof(uint32_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, s1_page_table, map_rdwr_s2_guest_va + chunk_end - sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT | MMU_TEST_WRITE, map_rdwr_s2_guest_va + chunk_end - sizeof(uint32_t), MMU_TEST_FAULT_S1 | MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end
#undef chunk_mid

fail_free_s2_page_table:
    nested_mmu_test_free_page_table(cdev, test, s2_page_table);
fail_free_s1_page_table:
    nested_mmu_test_free_page_table(cdev, test, s1_page_table);
fail_free_host_huge_page:
    nested_mmu_test_free_huge_pages(cdev, test, &map_host_va, &map_host_pa, 2);
fail:
    return rc;
}

static struct white_box_test s1_huge_page_s2_huge_page_nordwr = {
    .name = "s1_huge_page_s2_huge_page_nordwr",
    .run  = s1_huge_page_s2_huge_page_nordwr_run,
};

/**
 * @brief 注册 s1_huge_page_s2_huge_page_nordwr 测试
 *
 * @details 模块初始化时把测试描述符加入 "nested_mmu" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init s1_huge_page_s2_huge_page_nordwr_init(void)
{
    return wboxtest_register("nested_mmu", &s1_huge_page_s2_huge_page_nordwr);
}

/**
 * @brief 注销 s1_huge_page_s2_huge_page_nordwr 测试
 *
 * @details 模块退出时从 "nested_mmu" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit s1_huge_page_s2_huge_page_nordwr_exit(void)
{
    wboxtest_unregister(&s1_huge_page_s2_huge_page_nordwr);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
