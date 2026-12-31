/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file arch_linux.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V basic 测试固件跳转引导 Linux 内核的架构侧实现
 *
 * @details 供 `basic_main.c` 的 `start_linux_fdt` 命令使用：调用方先
 *          完成关中断、关定时器、MMU 清理与 DTB（chosen/bootargs/
 *          initrd/内存块）填充，再依次调用 `arch_start_linux_prep()`
 *          与 `arch_start_linux_jump()`。跳转遵循 RISC-V Boot 约定：
 *          `a0` = hart ID、`a1` = DTB 物理地址；主核以 C 函数调用方式
 *          进入内核入口，其余 hart 由 `arch_entry.S` 的
 *          `_secondary_wait` 自旋观察 `jump_linux_addr`，被写入非零值
 *          后直接 `jr` 跳到内核入口（携带各自原始 `a0`/`a1`）。
 */

#include <arch_asm.h>
#include <arch_barrier.h>
#include <arch_linux.h>

/** @name 引导期保存的参数与从核释放变量（实体定义在 `arch_entry.S`）
 *  @{
 */
extern uint64_t boot_arg0;       /**< 主核被固件加载时收到的原始 `a0`，即 boot hart ID */
extern uint64_t boot_arg1;       /**< 主核收到的原始 `a1`，通常为上一级固件传入的 DTB 地址（命令行未给 DTB 时回退使用） */
extern uint64_t jump_linux_addr; /**< 内核入口地址发布变量；0 表示从核继续自旋，非 0 即释放全部从核跳向内核 */
/**@}*/

/** @brief Linux 内核入口的函数原型：`a0` = hart ID，`a1` = DTB 物理地址 */
typedef void (*linux_entry_t)(uint64_t arg0, uint64_t fdt_addr);

/**
 * @brief 跳转 Linux 前的架构级准备（RISC-V 当前为空操作）
 *
 * @details 调用方 `basic_main.c` 在填充/修正完 DTB 之前先调用本函数，
 *          架构侧可在此做内核镜像校验、入口对齐检查等；RISC-V 版
 *          尚未实现任何准备工作。
 * @param[in] kernel_addr  内核镜像（入口）地址；当前未使用
 * @param[in] fdt_addr     DTB blob 物理地址；当前未使用
 * @param[in] initrd_addr  initrd 起始地址；当前未使用
 * @param[in] initrd_size  initrd 字节数；当前未使用
 */
void arch_start_linux_prep(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    /* For now nothing to do here. */
}

/**
 * @brief 释放从核并以主核身份跳入 Linux 内核
 *
 * @details 步骤：`csr_write(sip, 0)` 清掉监督者挂起中断；把内核入口
 *          写入 `jump_linux_addr`，随后 `arch_smp_mb()`（`fence rw,rw`）
 *          保证在途轮询该变量的从核尽早看到发布值；最后按
 *          `linux_entry_t` 约定调用内核入口，`a0` 取 boot hart ID
 *          （`boot_arg0`），`a1` 优先用命令行给出的 `fdt_addr`，为 0
 *          时回退到原始引导参数 `boot_arg1`。
 * @note 本函数预期永不返回，调用方在其后以死循环兜底；`initrd_*`
 *       参数在本路径未使用（initrd 信息由调用方经 `fdt_initrd()`
 *       写进 DTB）。另外从核走的是 `arch_entry.S` 的 `jr` 直跳路径，
 *       只带原始 `a0`/`a1`，并不经过本函数。属代码现状，本批仅登记不改。
 * @param[in] kernel_addr  内核镜像入口地址（同时作为从核的跳转目标）
 * @param[in] fdt_addr     DTB blob 物理地址；为 0 时回退 `boot_arg1`
 * @param[in] initrd_addr  initrd 起始地址；当前未使用
 * @param[in] initrd_size  initrd 字节数；当前未使用
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_start_linux_jump(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    csr_write(sip, 0);

    /* Release all other harts */
    jump_linux_addr = kernel_addr;
    arch_smp_mb();
    /* Jump to Linux Kernel
     * a0 -> hart ID
     * a1 -> dtb address
     */
    ((linux_entry_t)kernel_addr)(boot_arg0, (fdt_addr) ? fdt_addr : boot_arg1);
}
