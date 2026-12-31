/**
 * Copyright (c) 2010-20 Himanshu Chauhan.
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
 * @file cpu_main.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief x86_64 CPU 相关功能的 C 语言实现
 *
 * @details 提供设备树内存 bank 与保留区查询、骨架设备树填充、
 *          nascent/early/final 各阶段 CPU 初始化、代码段地址与
 *          大小查询、启动模块搬移以及 CPU 启动入口 cpu_init。
 */

#include <acpi.h>
#include <arch_cpu.h>
#include <arch_device_tree.h>
#include <arch_regs.h>
#include <cpu_features.h>
#include <cpu_vm.h>
#include <libs/libfdt.h>
#include <libs/stringlib.h>
#include <linux/screen_info.h>
#include <multiboot.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_main.h>
#include <vmm_params.h>
#include <vmm_stdio.h>

/* place where the boot modules will be moved */
#define BOOT_MODULES_MOVE_OFFSET 0x1000000ULL

struct multiboot_info boot_info;
uint8_t               boot_cmd_line[MAX_CMD_LINE];

extern uint32_t dt_blob_start;
volatile int    wait_for_gdb = 0;

/**
 * @brief 设备树内存 bank 的初始化设置
 *
 * @return 始终返回 VMM_OK（x86 平台当前无需处理）
 */
int __init arch_device_tree_ram_bank_setup(void)
{
    /* For now nothing to do here. */
    return VMM_OK;
}

/**
 * @brief 获取设备树内存 bank 数量
 *
 * @param bank_count 输出：内存 bank 数量（x86 固定为 1）
 * @return 始终返回 VMM_OK
 */
int __init arch_device_tree_ram_bank_count(uint32_t *bank_count)
{
    *bank_count = 1;
    return VMM_OK;
}

/**
 * @brief 获取指定内存 bank 的起始物理地址
 *
 * @param bank 内存 bank 索引（仅支持 0）
 * @param addr 输出：该 bank 的起始物理地址
 * @return bank 非法返回 VMM_ERR_INVALID，成功返回 VMM_OK
 *
 * @details 当前实现固定返回单一 bank，起始物理地址为 0x100000。
 */
int __init arch_device_tree_ram_bank_start(uint32_t bank, physical_addr_t *addr)
{
#if 0
    int rc = VMM_OK;
    struct fdt_fileinfo fdt;
    struct fdt_node_header *fdt_node;
    physical_addr_t data[2];

    rc = libfdt_parse_fileinfo((virtual_addr_t)&dt_blob_start, &fdt);

    if (rc) {
        return rc;
    }

    fdt_node = libfdt_find_node(&fdt,
                                VMM_DEVICE_TREE_PATH_SEPARATOR_STRING
                                VMM_DEVICE_TREE_MEMORY_NODE_NAME);

    if (!fdt_node) {
        return VMM_ERR_FAIL;
    }

    rc = libfdt_get_property(&fdt, fdt_node,
                             VMM_DEVICE_TREE_REG_ATTR_NAME, data);

    if (rc) {
        return rc;
    }

    *addr = data[0];
#else

    if (bank > 0) {
        return VMM_ERR_INVALID;
    }

    *addr = 0x100000UL;
#endif
    return VMM_OK;
}

/**
 * @brief 获取指定内存 bank 的大小
 *
 * @param bank 内存 bank 索引（仅支持 0）
 * @param size 输出：该 bank 的大小（字节）
 * @return bank 非法返回 VMM_ERR_INVALID，成功返回 VMM_OK
 *
 * @details 大小取自 Multiboot 信息的高端内存容量 mem_upper（单位 KB）。
 */
int __init arch_device_tree_ram_bank_size(uint32_t bank, physical_size_t *size)
{
    if (bank > 0) {
        return VMM_ERR_INVALID;
    }

    *size = boot_info.mem_upper * 1024;
    return VMM_OK;
}

/**
 * @brief 获取设备树内存保留区数量
 *
 * @param count 输出：保留区数量（x86 固定为 0）
 * @return 始终返回 VMM_OK
 */
int __init arch_device_tree_reserve_count(uint32_t *count)
{
    *count = 0;
    return VMM_OK;
}

/**
 * @brief 获取指定内存保留区的起始物理地址
 *
 * @param index 保留区索引（当前未使用）
 * @param addr 输出：保留区起始物理地址（固定为 0）
 * @return 始终返回 VMM_OK
 */
int __init arch_device_tree_reserve_addr(uint32_t index, physical_addr_t *addr)
{
    *addr = 0x0;
    return VMM_OK;
}

/**
 * @brief 获取指定内存保留区的大小
 *
 * @param index 保留区索引（当前未使用）
 * @param size 输出：保留区大小（固定为 0）
 * @return 始终返回 VMM_OK
 */
int __init arch_device_tree_reserve_size(uint32_t index, physical_size_t *size)
{
    *size = 0x0;
    return VMM_OK;
}

/**
 * @brief 解析骨架设备树并填充设备树
 *
 * @param root 输出：设备树根节点指针
 * @return 解析或填充失败返回对应错误码，成功返回 VMM_OK
 *
 * @details 解析 &dt_blob_start 处的骨架 FDT 并生成设备树；启用
 *          ACPI 配置时进一步初始化 ACPI 表以辅助设备初始化。
 */
int __init arch_device_tree_populate(vmm_device_tree_node_t **root)
{
    int                 rc = VMM_OK;
    struct fdt_fileinfo fdt;

    /* Parse skeletal FDT */
    rc = libfdt_parse_fileinfo((virtual_addr_t)&dt_blob_start, &fdt);

    if (rc) {
        return rc;
    }

    /* Populate skeletal FDT */
    rc = libfdt_parse_device_tree(&fdt, root, "\0", NULL);

    if (rc) {
        return rc;
    }

    /* FIXME: Populate device tree from ACPI table */
#if CONFIG_ACPI
    /*
     * Initialize the ACPI table to help initialize
     * other devices.
     */
    acpi_init();
#endif

    return VMM_OK;
}

/**
 * @brief CPU nascent 阶段初始化
 *
 * @return 始终返回 0（成功）
 *
 * @details 此时宿主地址空间、堆和设备树已可用，x86 平台无需额外处理。
 */
int __init arch_cpu_nascent_init(void)
{
    /* Host addr_space, Heap, and Device tree available. */

    /* Nothing to do here. */

    return 0;
}

/**
 * @brief CPU early 阶段初始化
 *
 * @return 返回 cpu_enable_vm_extensions() 的执行结果
 *
 * @details 此时宿主虚拟内存、设备树、堆和宿主中断已可用；在此启用
 *          并初始化 CPU 的虚拟机（VM）扩展。
 */
int __init arch_cpu_early_init(void)
{
    /*
     * Host virtual memory, device tree, heap, and host irq available.
     * Do necessary early stuff like iomapping devices
     * memory or boot time memory reservation here.
     */

    /* Enable and Initialize the VM specific things in CPU */
    return cpu_enable_vm_extensions(&cpu_info);
}

/**
 * @brief CPU final 阶段初始化
 *
 * @return 始终返回 0（成功）
 */
int __init arch_cpu_final_init(void)
{
    return 0;
}

/**
 * @brief 获取代码段的虚拟起始地址
 *
 * @return 代码段起始虚拟地址（CPU_TEXT_LMA << 20）
 */
virtual_addr_t arch_code_vaddr_start(void)
{
    return ((virtual_addr_t)(CPU_TEXT_LMA << 20));
}

/**
 * @brief 获取代码段的加载物理起始地址
 *
 * @return 代码段加载物理地址（CPU_TEXT_LMA << 20）
 */
physical_addr_t arch_code_paddr_start(void)
{
    return ((physical_addr_t)(CPU_TEXT_LMA << 20));
}

extern uint8_t _code_end;

/**
 * @brief 判断虚拟地址是否位于 Xvisor 代码段内
 *
 * @param addr 待判断的虚拟地址
 * @return 位于代码段范围内返回 1，否则返回 0
 */
uint8_t __x86_vmm_address(virtual_addr_t addr)
{
    if (addr >= (CPU_TEXT_LMA << 20) && addr <= (virtual_addr_t)&_code_end) {
        return 1;
    }

    return 0;
}

extern uint8_t _code_end;
extern uint8_t _code_start;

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
 * @brief 打印指定 CPU 的信息
 *
 * @param cdev 输出用的字符设备
 * @param cpu CPU 编号
 *
 * @details x86 平台尚未实现，当前为空操作。
 */
void arch_cpu_print(vmm_char_device_t *cdev, uint32_t cpu)
{
    /* FIXME: To be implemented. */
}

/**
 * @brief 打印当前 CPU 的信息摘要
 *
 * @param cdev 输出用的字符设备
 *
 * @details 依次输出 CPU 名称、厂商、家族、型号、步进、各级缓存
 *          大小以及硬件虚拟化支持情况。
 */
void arch_cpu_print_summary(vmm_char_device_t *cdev)
{
    vmm_cdev_printf(cdev, "%-25s: %s\n", "CPU Name", cpu_info.name_string);
    vmm_cdev_printf(cdev, "%-25s: %s\n", "CPU Model", cpu_info.vendor_string);
    vmm_cdev_printf(cdev, "%-25s: %u\n", "Family", cpu_info.family);
    vmm_cdev_printf(cdev, "%-25s: %u\n", "Model", cpu_info.model);
    vmm_cdev_printf(cdev, "%-25s: %u\n", "Stepping", cpu_info.stepping);
    vmm_cdev_printf(cdev, "%-25s: %u KB\n", "L1 I-Cache Size", cpu_info.l1_icache_size);
    vmm_cdev_printf(cdev, "%-25s: %u KB\n", "L1 D-Cache Size", cpu_info.l1_dcache_size);
    vmm_cdev_printf(cdev, "%-25s: %u KB\n", "L2 Cache Size", cpu_info.l2_cache_size);
    vmm_cdev_printf(cdev, "%-25s: %u KB\n", "L3 Cache Size", cpu_info.l3_cache_size);
    vmm_cdev_printf(cdev, "%-25s: %s\n", "Hardware Virtualization", (cpu_info.hw_virt_available ? "Supported" : "Unsupported"));
}

/**
 * @brief 在引导页表中为指定地址创建映射表项
 *
 * @param va 待映射的虚拟地址
 * @param pa 映射到的物理地址
 * @param page_size 页大小（4K 或 2M）
 * @param wt 非 0 时设置写直达（Write-Through）属性
 * @param cd 非 0 时设置禁缓存（Cache Disable）属性
 */
extern void __create_bootstrap_page_table_entry(uint64_t va, uint64_t pa, uint32_t page_size, uint8_t wt, uint8_t cd);

/**
 * @brief 删除引导页表中指定虚拟地址的映射表项
 *
 * @param va 待删除映射的虚拟地址
 */
extern void __delete_bootstrap_page_table_entry(uint64_t va);

/*
 * Bootload might load the modules just after Xvisor binary.
 * Since that is the area where Xvisor keeps its crucial
 * data structure, move the modules far.
 */
/**
 * @brief 将启动模块搬移到安全地址区域
 *
 * @param binfo Multiboot 启动信息，提供模块列表地址与模块数量
 *
 * @details 若模块已超出安全地址上限则不搬移；否则按页对齐将模块
 *          复制到 32MB 处（模块总大小超过 32MB 时复制到代码段结束
 *          之后），复制期间通过引导页表建立临时映射并同步更新模块
 *          的起止地址。
 */
static void __init boot_modules_move(struct multiboot_info *binfo)
{
    physical_addr_t            mod_dest_base  = 0;
    struct multiboot_mod_list *modlist        = NULL;
    uint32_t                   total_mod_size = 0, mod_size, all_mod_end;
    uint64_t                   daddr, saddr;
    int                        i;

    __create_bootstrap_page_table_entry(binfo->mods_addr, binfo->mods_addr, 4096, 0, 0);

    modlist = (struct multiboot_mod_list *)((uint64_t)binfo->mods_addr);

    /*
     * If we are already beyond safe limit, we don't need
     * to move the modules.
     */
    if ((modlist->mod_start >> 20) > CONFIG_VIRTUAL_ADDR_POOL_SIZE_MB) {
        return;
    }

    /* Calculate total size of modules to be moved. */
    for (i = 0; i < binfo->mods_count; i++) {
        total_mod_size += (modlist->mod_end - modlist->mod_start);
        modlist++;
    }

    modlist     = (struct multiboot_mod_list *)((uint64_t)binfo->mods_addr);

    all_mod_end = total_mod_size + modlist->mod_start;

    /* New home of modules @32MB if size of all modules is less
     * than 32MB otherwise modules are shifted @ code end + total
     * module size
     */
    if (all_mod_end > BOOT_MODULES_MOVE_OFFSET) {
        mod_dest_base = (uint64_t)&_code_end + VMM_ROUNDUP2_PAGE_SIZE(total_mod_size);
    } else {
        mod_dest_base = BOOT_MODULES_MOVE_OFFSET;
    }

    daddr = VMM_PAGE_ALIGN(mod_dest_base);

    for (i = 0; i < binfo->mods_count; i++) {
        mod_size = modlist->mod_end - modlist->mod_start;
        saddr    = modlist->mod_start;
        saddr    = VMM_PAGE_ALIGN(saddr);

        /* new home is always farther than the current one */
        BUG_ON(saddr > daddr);

        /*
         * We will copy on page boundaries so adjust the byte offset.
         * Update the new address accordingly.
         */
        modlist->mod_start = (daddr + (modlist->mod_start & VMM_PAGE_MASK));
        modlist->mod_end   = daddr + mod_size;

        mod_size           = VMM_ROUNDUP2_PAGE_SIZE(mod_size);

        while (mod_size) {
            __create_bootstrap_page_table_entry(saddr, saddr, 4096, 0, 0);
            __create_bootstrap_page_table_entry(daddr, daddr, 4096, 0, 0);
            memcpy((void *)daddr, (void *)saddr, VMM_PAGE_SIZE);
            __delete_bootstrap_page_table_entry(daddr);
            __delete_bootstrap_page_table_entry(saddr);

            daddr += VMM_PAGE_SIZE;
            saddr += VMM_PAGE_SIZE;
            mod_size -= VMM_PAGE_SIZE;
        }

        /* move next module */
        modlist++;

        /* headroom between two modules */
        daddr += VMM_PAGE_SIZE;
    }

    __delete_bootstrap_page_table_entry(binfo->mods_addr);
}

/**
 * @brief CPU 启动入口（C 语言部分）
 *
 * @param binfo Multiboot 启动信息（须包含内存信息）
 * @param cmdline 内核命令行字符串
 *
 * @details 保存启动信息与命令行，必要时搬移启动模块，解析早期启动
 *          参数，识别 CPU 特性，随后初始化 VMM；vmm_init() 之后调用
 *          vmm_hang()，正常情况下不再返回。
 */
void __init cpu_init(struct multiboot_info *binfo, char *cmdline)
{
    memcpy(&boot_info, binfo, sizeof(struct multiboot_info));
    memcpy(boot_cmd_line, cmdline, sizeof(boot_cmd_line));

    BUG_ON(!(binfo->flags & MULTIBOOT_INFO_MEMORY));

    while (wait_for_gdb) {
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (binfo->flags & MULTIBOOT_INFO_MODS) {
        boot_modules_move(&boot_info);
    }

    vmm_parse_early_options((char *)boot_cmd_line);

    indentify_cpu();

    /* Initialize VMM (APIs only available after this) */
    vmm_init();

    /* We should never come back here. */
    vmm_hang();
}
