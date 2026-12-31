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
 * @file s2_hugepage_nordwr.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief 嵌套 MMU 测试：仅 stage-2 大页的不可读写映射
 *
 * This tests the handling no-read-write huge_pages in stage2 page table.
 */

#include <vmm_error.h>
#include <vmm_modules.h>

#undef DEBUG

#include "nested_mmu_test.h"

#define MODULE_DESC      "s2_huge_page_nordwr test"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY (WBOXTEST_IPRIORITY + 1)
#define MODULE_INIT      s2_huge_page_nordwr_init
#define MODULE_EXIT      s2_huge_page_nordwr_exit

/**
 * @brief 执行 s2_huge_page_nordwr 嵌套 MMU 场景
 *
 * @details 不分配宿主内存，仅建立不可读写的 stage-2 映射，宿主物理地址填 0；创建 stage-2 页表，按宿主大页（vmm_host_huge_page_size()）粒度建立客户机物理到宿主物理的映射。在三个四分之一分片边界处按 8/16/32 位宽度做读、写探测，均应在 stage-2 产生对应方向的异常。任一探测返回错误或地址、故障标志与预期不符时跳转清理并返回。
 *
 * @param[in] test 当前白盒测试描述符，由框架传入（本测试未直接使用）
 * @param[in] cdev 用于输出测试过程与错误信息的字符设备
 * @param[in] test_hcpu 测试绑定的宿主 CPU 编号（本测试未使用）
 *
 * @return 全部探测符合预期返回 VMM_OK；内存分配、页表创建、地址查找、映射或探测失败时返回相应错误码
 */
static int s2_huge_page_nordwr_run(struct white_box_test *test, vmm_char_device_t *cdev, uint32_t test_hcpu)
{
    int                    rc = VMM_OK;
    struct mmu_page_table *s2_page_table;
    physical_addr_t        map_guest_pa;

    nested_mmu_test_alloc_page_table(cdev, test, rc, fail, MMU_STAGE2, &s2_page_table);

    nested_mmu_test_find_free_addr(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, nested_mmu_test_best_min_addr(s2_page_table), vmm_host_huge_page_shift(),
        &map_guest_pa);

    nested_mmu_test_map_page_table(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, map_guest_pa, 0, vmm_host_huge_page_size(), NESTED_MMU_TEST_NORDWR_REG_FLAGS);

#define chunk_start 0
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_start + sizeof(uint8_t), MMU_TEST_WIDTH_8BIT,
        map_guest_pa + chunk_start + sizeof(uint8_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_end - sizeof(uint8_t),
        MMU_TEST_WIDTH_8BIT | MMU_TEST_WRITE, map_guest_pa + chunk_end - sizeof(uint8_t), MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end

#define chunk_start (1 * (vmm_host_huge_page_size() / 4))
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_start + sizeof(uint16_t), MMU_TEST_WIDTH_16BIT,
        map_guest_pa + chunk_start + sizeof(uint16_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_end - sizeof(uint16_t),
        MMU_TEST_WIDTH_16BIT | MMU_TEST_WRITE, map_guest_pa + chunk_end - sizeof(uint16_t), MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end

#define chunk_start (2 * (vmm_host_huge_page_size() / 4))
#define chunk_end   (chunk_start + (vmm_host_huge_page_size() / 4))

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_start + sizeof(uint32_t), MMU_TEST_WIDTH_32BIT,
        map_guest_pa + chunk_start + sizeof(uint32_t), MMU_TEST_FAULT_READ);

    nested_mmu_test_execute(
        cdev, test, rc, fail_free_s2_page_table, s2_page_table, NULL, map_guest_pa + chunk_end - sizeof(uint32_t),
        MMU_TEST_WIDTH_32BIT | MMU_TEST_WRITE, map_guest_pa + chunk_end - sizeof(uint32_t), MMU_TEST_FAULT_WRITE);

#undef chunk_start
#undef chunk_end

fail_free_s2_page_table:
    nested_mmu_test_free_page_table(cdev, test, s2_page_table);
fail:
    return rc;
}

static struct white_box_test s2_huge_page_nordwr = {
    .name = "s2_huge_page_nordwr",
    .run  = s2_huge_page_nordwr_run,
};

/**
 * @brief 注册 s2_huge_page_nordwr 测试
 *
 * @details 模块初始化时把测试描述符加入 "nested_mmu" 测试组，供 wboxtest 框架按组、按名或全部执行。
 *
 * @return wboxtest_register() 的返回值，VMM_OK 表示注册成功
 */
static int __init s2_huge_page_nordwr_init(void)
{
    return wboxtest_register("nested_mmu", &s2_huge_page_nordwr);
}

/**
 * @brief 注销 s2_huge_page_nordwr 测试
 *
 * @details 模块退出时从 "nested_mmu" 测试组移除测试描述符，并释放已空的测试组。
 */
static void __exit s2_huge_page_nordwr_exit(void)
{
    wboxtest_unregister(&s2_huge_page_nordwr);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
