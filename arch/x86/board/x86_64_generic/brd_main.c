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
 * @file brd_main.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief main source file for board specific code
 */

#include <arch_board.h>
#include <libs/bitops.h>
#include <libs/video_terminal_emulate.h>
#include <multiboot.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_ram.h>
#include <vmm_main.h>
#include <vmm_platform.h>
#include <vmm_stdio.h>

#include <timers/timer.h>

#ifdef CONFIG_PCI
extern int __init pci_arch_init(void);
extern int __init pci_subsys_init(void);
#endif

#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)
struct video_terminal_emulate *x86_vt;
#endif

#define KBRD_INTFREG   0x64
#define KBRD_BIT_KDATA 0    /* keyboard data is in buffer */
#define KBRD_BIT_UDATA 1    /* user data is in buffer */
#define KBRD_IO        0x60 /* IO Port */
#define KBRD_RESET     0xfe /* RESET CPU command */

/**
 * @brief 通过键盘控制器复位系统（CPU 软复位）
 *
 * @return 始终返回 VMM_ERR_FAIL；实际上写入复位命令后陷入无限
 *         等待中断循环，正常不会返回
 *
 * @details 先关闭中断并清空键盘控制器用户/键盘数据缓冲，再向 0x64
 *          接口寄存器写入 KBRD_RESET 命令拉动 CPU 复位引脚。
 */
static int generic_reset(void)
{
    volatile uint64_t good;

    arch_cpu_irq_disable();

    /* clear all keyboard buffer (user & keyboard) */
    do {
        good = vmm_inb(KBRD_INTFREG); /* empty user data */

        if (good & (1 << KBRD_BIT_KDATA)) {
            vmm_inb(KBRD_IO);         /* empty keyboard data */
        }

    } while (good & (1 << KBRD_BIT_UDATA));

    /* toggle the CPU reset pin */
    vmm_outb(KBRD_RESET, KBRD_INTFREG);

    for (;;) {
        arch_cpu_wait_for_irq();
    }

    return VMM_ERR_FAIL;
}

/**
 * @brief 关机处理（x86_64_generic 板级未实现）
 *
 * @return 始终返回 VMM_ERR_FAIL
 */
static int generic_shutdown(void)
{
    return VMM_ERR_FAIL;
}

/**
 * @brief 将 initrd 物理地址范围登记到设备树 /chosen 节点
 *
 * @param start initrd 物理起始地址，写入 linux,initrd-start 属性
 * @param end initrd 物理结束地址，写入 linux,initrd-end 属性
 *
 * @return 成功返回 VMM_OK；/chosen 节点不存在返回 VMM_ERR_NODEV；
 *         其余情况返回设备树属性写入的错误码
 *
 * @details 假定该地址范围已由 RBD 驱动标记为保留内存。
 */
static int __init boot_module_initrd(physical_addr_t start, physical_addr_t end)
{
    int                     rc;
    vmm_device_tree_node_t *node;

    node = vmm_device_tree_getnode(VMM_DEVICE_TREE_PATH_SEPARATOR_STRING VMM_DEVICE_TREE_CHOSEN_NODE_NAME);

    /* There should be a /chosen node */
    if (!node) {
        vmm_printf("%s: No chosen node\n", __func__);
        rc = VMM_ERR_NODEV;
        goto _done;
    }

    /*
     * Assumption here is that start and end physical addresses
     * will be marked as reserved by the RBD driver.
     */
    rc = vmm_device_tree_setattr(node, "linux,initrd-start", &start, VMM_DEVICE_TREE_ATTRTYPE_UINT64, sizeof(start), FALSE);

    if (rc != VMM_OK) {
        goto _done;
    }

    rc = vmm_device_tree_setattr(node, "linux,initrd-end", &end, VMM_DEVICE_TREE_ATTRTYPE_UINT64, sizeof(end), FALSE);

_done:
    return rc;
}

/**
 * @brief 解析 Multiboot 传递的引导模块列表并逐一初始化
 *
 * @return 无模块时返回 VMM_OK；模块列表映射失败返回 VMM_ERR_FAIL；
 *         否则返回最后一个模块的处理结果（首个模块按 initrd 处理）
 *
 * @details 临时映射模块列表区（每项预留 4KB）供访问，完成后统一解除
 *          映射；除首个模块外的未知模块打印其地址并置 VMM_ERR_NODEV。
 */
static int __init boot_modules_init(void)
{
    extern struct multiboot_info boot_info;
    int                          i, rc;
    struct multiboot_mod_list   *modlist = NULL;

    if (!boot_info.mods_count) {
        return VMM_OK;
    }

    modlist = (struct multiboot_mod_list *)vmm_host_memory_map(boot_info.mods_addr, (boot_info.mods_count * (4 * 1024)), VMM_MEMORY_FLAGS_NORMAL);

    if (modlist == NULL) {
        vmm_printf("Boot info module address mapping failed!\n");
        return VMM_ERR_FAIL;
    }

    for (i = 0; i < boot_info.mods_count; i++) {
        switch (i) {
            case 0:
                rc = boot_module_initrd(modlist->mod_start, modlist->mod_end);

                if (rc != VMM_OK) {
                    goto _done;
                }

                break;

            default:
                rc = VMM_ERR_NODEV;
                vmm_printf("Unknown Mod Start: 0x%" PRIx32 " Mod End: 0x%" PRIx32 "\n", modlist->mod_start, modlist->mod_end);
        }
    }

_done:

    if (modlist) {
        vmm_host_memory_unmap((virtual_addr_t)modlist);
    }

    return rc;
}

/**
 * @brief 板级 nascent 阶段初始化
 *
 * @return 始终返回 0（成功）
 *
 * @details 此时宿主地址空间、堆和设备树已可用，x86_64_generic 板级
 *          无需额外操作。
 */
int __init arch_board_nascent_init(void)
{
    /* Host addr_space, Heap, and Device tree available. */

    /* Nothing to do here. */

    return 0;
}

/**
 * @brief 板级 early 阶段初始化
 *
 * @return 始终返回 VMM_OK；x86 定时器全部初始化失败时直接触发 BUG_ON
 *
 * @details 依次初始化 x86 定时器、注册键盘控制器复位回调与未实现的
 *          关机回调，最后初始化 Multiboot 引导模块（失败仅打印错误，
 *          不影响返回值）。
 */
int __init arch_board_early_init(void)
{
    int rv;

    rv = x86_timer_init();

    /* One of the several timers must succeed */
    BUG_ON(rv != VMM_OK);

    /* Register reset & shutdown callbacks */
    vmm_register_system_reset(generic_reset);
    vmm_register_system_shutdown(generic_shutdown);

    if ((rv = boot_modules_init()) != VMM_OK) {
        vmm_printf("Initializing boot modules failed!\n");
    }

    return VMM_OK;
}

/**
 * @brief 板级 final 阶段初始化
 *
 * @return 成功返回 VMM_OK；设备树中找不到 "simple-bus" 节点返回
 *         VMM_ERR_NODEV；平台设备探测失败返回其错误码
 *
 * @details 此时全部 VMM API 均可用。对 "simple-bus" 节点执行 platform
 *          驱动框架的设备探测；随后在启用 CONFIG_VIDEO_TERMINAL_EMULATE
 *          时，用首个可用帧缓冲 "fb0" 创建视频终端模拟实例并将其设为
 *          stdio 输出设备。
 */
int __init arch_board_final_init(void)
{
    int                     rc;
    vmm_device_tree_node_t *node;
#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)
    struct frame_buffer_info *info;
#endif

    /* All VMM API's are available here */
    /* We can register a Board specific resource here */

    /* Find simple bus node */
    node = vmm_device_tree_find_compatible(NULL, NULL, "simple-bus");

    if (!node) {
        return VMM_ERR_NODEV;
    }

    /* Do platform device probing using device driver framework */
    rc = vmm_platform_probe(node);
    vmm_device_tree_dref_node(node);

    if (rc) {
        return rc;
    }

    /* Create VIDEO_TERMINAL_EMULATE instace from first available frame buffer
     * and make it our stdio device.
     */
#if defined(CONFIG_VIDEO_TERMINAL_EMULATE)
    info = fb_find("fb0");

    if (info) {
        x86_vt = video_terminal_emulate_create(info->dev.name, info, NULL);

        if (x86_vt) {
            vmm_stdio_change_device(&x86_vt->cdev);
        }
    }

#endif

    return VMM_OK;
}

/**
 * @brief 打印板级信息（x86_64_generic 板级未实现，空函数）
 *
 * @param cdev 用于输出板级信息的字符设备（未使用）
 */
void arch_board_print_info(vmm_char_device_t *cdev) {}
