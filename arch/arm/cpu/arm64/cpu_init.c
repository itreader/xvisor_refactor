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
 * @file cpu_init.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief ARM64（AArch64）CPU 的初始化函数
 *
 * @details 提供代码段地址与大小查询，以及 nascent/early/final
 *          各阶段的 CPU 初始化流程与 CPU 启动入口。
 */

#include <arch_cpu.h>
#include <arm_psci.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_main.h>
#include <vmm_params.h>

extern uint8_t         _code_start;
extern uint8_t         _code_end;
extern physical_addr_t _load_start;
extern physical_addr_t _load_end;

/**
 * @brief 获取代码段的虚拟起始地址
 *
 * @return 代码段起始虚拟地址（链接符号 _code_start）
 */
virtual_addr_t arch_code_vaddr_start(void)
{
    return (virtual_addr_t)&_code_start;
}

/**
 * @brief 获取代码段的加载物理起始地址
 *
 * @return 代码段加载物理地址（链接符号 _load_start）
 */
physical_addr_t arch_code_paddr_start(void)
{
    return (physical_addr_t)_load_start;
}

/**
 * @brief 获取代码段大小
 *
 * @return 代码段大小（字节），即 _code_end 与 _code_start 之差
 */
virtual_size_t arch_code_size(void)
{
    return (virtual_size_t)(&_code_end - &_code_start);
}

/**
 * @brief CPU nascent 阶段初始化
 *
 * @return 始终返回 0（成功）
 *
 * @details 此时宿主地址空间、堆和设备树已可用；在此完成 PSCI 初始化。
 */
int __init arch_cpu_nascent_init(void)
{
    /* 此时宿主地址空间、堆和设备树已可用。 */

    /* 执行 PSCI 初始化 */
    psci_init();

    return 0;
}

/**
 * @brief CPU early 阶段初始化
 *
 * @return chosen 节点不存在返回 VMM_ERR_NODEV，否则返回 VMM_OK
 *
 * @details 此时宿主虚拟内存、设备树、堆和宿主中断已可用；在此从
 *          chosen 节点读取 bootargs 并解析早期启动参数。
 */
int __init arch_cpu_early_init(void)
{
    const char             *options;
    vmm_device_tree_node_t *node;

    /*
     * 此时宿主虚拟内存、设备树、堆和宿主中断已可用。
     * 可在此完成必要的早期工作，例如 IO 设备内存映射
     * 或启动阶段内存预留。
     */

    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    if (!node) {
        return VMM_ERR_NODEV;
    }

    if (vmm_device_tree_read_string(node, VMM_DEVICE_TREE_BOOTARGS_ATTR_NAME, &options) == VMM_OK) {
        vmm_parse_early_options(options);
    }

    vmm_device_tree_dref_node(node);

    return VMM_OK;
}

/**
 * @brief 打印指定 CPU 的信息
 *
 * @param cdev 输出字符设备（当前未使用）
 * @param cpu CPU 编号（当前未使用）
 *
 * @details 当前尚未实现，保留为空函数。
 */
void arch_cpu_print(vmm_char_device_t *cdev, uint32_t cpu)
{
    /* FIXME: 待实现。 */
}

/**
 * @brief 打印 CPU 概要信息
 *
 * @param cdev 输出字符设备（当前未使用）
 *
 * @details 当前尚未实现，保留为空函数。
 */
void arch_cpu_print_summary(vmm_char_device_t *cdev)
{
    /* FIXME: 待实现。 */
}

/**
 * @brief CPU final 阶段初始化
 *
 * @return 始终返回 VMM_OK
 *
 * @details 此时全部 VMM API 均可用，可在此注册 CPU 相关资源。
 */
int __init arch_cpu_final_init(void)
{
    /* 此时所有 VMM API 均可用 */
    /* 可在此注册 CPU 相关资源 */
    return VMM_OK;
}

/**
 * @brief CPU 初始化入口
 *
 * @details 初始化 VMM（此后 VMM API 才可用），随后进入挂死状态；
 *          该函数不会返回。
 */
void __init cpu_init(void)
{
    /* 初始化 VMM（此后 API 才可用） */
    vmm_init();

    /* 不会从这里返回 */
    vmm_hang();
}
