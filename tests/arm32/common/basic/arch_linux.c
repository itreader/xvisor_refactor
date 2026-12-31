/**
 * Copyright (c) 2018 Anup Patel.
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
 * @brief ARM32 basic 固件引导 Linux 内核的架构相关收尾步骤
 *
 * @details 被 `tests/common/basic/basic_main.c` 的 `start_linux_fdt` 命令调用，
 *          分两步：`arch_start_linux_prep()` 在内核尚未启动前将内核镜像所在的
 *          1 MB 区域从 D-Cache 中清干净，`arch_start_linux_jump()` 按 ARM32
 *          Linux 引导约定（`r0 = 0`、`r1 = -1` 表示只用设备树不带 ATAGs、
 *          `r2 = DTB 物理地址`、`r3 = 0`）跳入内核入口。
 *          两步之间调用者已经完成设备树 fixup（`fdt_increase_size()`、
 *          `fdt_fixup_memory_banks()`、`fdt_chosen()`、`fdt_initrd()`），
 *          并依次执行 `arch_board_timer_disable()`、`basic_irq_disable()`
 *          （arm32 为 `cpsid if`）和 `arch_mmu_cleanup()`（只清 SCTLR.M，
 *          不关 I/D-Cache 使能位，也不无效化 TLB）。因此跳转发生时 CPU 仍处于
 *          `_reset` 建立的 SVC 模式、IRQ/FIQ 屏蔽、MMU 关闭，内核入口必须能
 *          自行处理缓存状态。
 */

#include <arch_cache.h>
#include <arch_linux.h>

/**
 * @brief Linux 内核入口的函数原型（仅用于把地址强转成可调用指针，内核入口不返回）
 *
 * @details 4 个形参按 ARM32 引导文档对应内核入口的寄存器约定：
 *          `zero` -> `r0`（保留 0）、`machine_type` -> `r1`（机器号，
 *          仅用设备树时传 `-1`/0xffffffff）、`kernel_args` -> `r2`（DTB 物理地址）、
 *          `zero2` -> `r3`（保留 0）。
 * @note 形参被声明成 `uint64_t`：在 ARM32 AAPCS 下每个 64 位参数占用一对
 *       偶数对齐的寄存器（`r0-r1`、`r2-r3`），第 3、4 个参数会改走栈，
 *       与本文件原注释声称的 `r2 -> dtb address` 并不吻合。属代码现状，
 *       本批仅登记不改，需按实际反汇编确认。
 */
typedef void (*linux_entry_t)(uint64_t zero, uint64_t machine_type, uint64_t kernel_args, uint64_t zero2);

/**
 * @brief 引导 Linux 前的准备：清掉内核所在 1 MB 区域的 D-Cache 脏内容
 *
 * @details ARM32 Linux 内核要求从 0x8000 对齐的地址启动（惯例是 RAM 起始
 *          + 0x8000），内核入口上方那 0x8000 字节被它用来自建引导页表。
 *          若本固件是刚从上一次客户机 Linux 复位后重启的，I/D-Cache 里可能还
 *          留着那份引导页表的陈旧内容，内核开 MMU 后就会读到错误的页表项；
 *          因此把 `kernel_addr` 向下对齐到 1 MB，再对这 1 MB 区间做
 *          clean & invalidate。
 *          实际工作交给 `arch_clean_invalidate_dcache_mva_range()`：
 *          `arch_cache_v7.S`（v7/v7ve 板型）按缓存行大小向下取整起点，逐行执行
 *          `mcr p15, 0, r0, c7, c14, 1`（clean & invalidate D/U line by MVA），
 *          收尾 `dsb` + `isb`。
 * @param[in] kernel_addr  内核起始（入口）地址，向下对齐到 1 MB 后作为清理起点
 * @param[in] fdt_addr     DTB 地址；本函数未使用（仅与 `arch_start_linux_jump()`
 *                         保持同一接口）
 * @param[in] initrd_addr  initrd 起始地址；本函数未使用
 * @param[in] initrd_size  initrd 大小；本函数未使用
 * @note armv5 的 `arch_cache_v5.S` 里同名例程只是带 `FIXME` 的桩（一条 CP15
 *       操作后即 `bx lr`，区间参数完全没用上），因此 v5 板型上本函数的清理
 *       实际不生效。属代码现状，本批仅登记不改。
 * @note 形参是 `uint64_t` 而 `virtual_addr_t` 在 ARM32 是 `uint32_t`，赋值给
 *       `nuke_va` 时只保留低 32 位，即默认内核位于 4 GB 以下；
 *       `nuke_va + 0x100000` 在 `nuke_va >= 0xFFF00000` 时回绕成一个不大于起点的
 *       地址，而汇编的缓存行循环是先做后测（`mcr`/`add`/`cmp`/`blo`），
 *       于是只清理一个缓存行就退出。属代码现状，本批仅登记不改。
 * @note 函数调用时 MMU 仍然开着（清理完才由调用者执行 `arch_mmu_cleanup()`），
 *       清理走的是 MVA，依赖 basic 固件把 RAM 恒等映射；原注释提到 I-Cache，
 *       但实现只做 D-Cache 的 clean & invalidate，未调用
 *       `arch_invalidate_icache()`。属代码现状，本批仅登记不改。
 */
void arch_start_linux_prep(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    virtual_addr_t nuke_va;

    /* Linux ARM32 kernel expects us to boot from 0x8000
     * aligned address, perferrably RAM start + 0x8000 address.
     * The 0x8000 bytes above kernel start address is used by
     * Linux ARM32 kernel to setup boot page tables.
     *
     * It might happen that we are running Basic firmware
     * after a reboot from Guest Linux in which case both
     * I-Cache and D-Cache will have stale contents. If we
     * don't cleanup these stale contents then Linux kernel
     * will not see correct contents boot page tables after
     * MMU ON.
     *
     * To take care of above described issue, we nuke the
     * 1MB area containing kernel start and boot page tables.
     */
    nuke_va = kernel_addr & ~(0x100000 - 1);
    arch_clean_invalidate_dcache_mva_range(nuke_va, nuke_va + 0x100000);
}

/**
 * @brief 按 ARM32 Linux 引导约定跳入内核入口（正常情况不返回）
 *
 * @details 把 `kernel_addr` 强转成 `linux_entry_t` 后直接调用，实参依次是
 *          `0`（保留）、`-1`（机器号，表示只使用设备树、不再传 ATAGs）、
 *          `fdt_addr`（DTB 物理地址）、`0`（保留），对应内核入口的
 *          r0/r1/r2/r3。initrd 的位置和大小不经寄存器传递，调用者已用
 *          `fdt_initrd()` 写进设备树的 `chosen` 节点，故 `initrd_addr` 与
 *          `initrd_size` 在本函数中未被使用。
 *          因为是 C 语言函数调用，跳转同时会把返回地址写进 lr；内核不使用 lr，
 *          固件的栈与异常向量在内核看来是无意义的内存，需由内核自身重建。
 *          CPU 状态沿用调用者清理后的结果：SVC 模式、IRQ/FIQ 已屏蔽（`cpsid if`）、
 *          MMU 已关闭。
 * @param[in] kernel_addr  内核入口地址（zImage 解压入口或 Image 首地址），
 *                         须为 4 字节对齐的 ARM（非 THUMB）指令地址
 * @param[in] fdt_addr     设备树 blob 的物理地址，作为 r2 传给内核
 * @param[in] initrd_addr  initrd 起始地址；本函数未使用（经设备树传递）
 * @param[in] initrd_size  initrd 大小；本函数未使用（经设备树传递）
 * @note 本函数不返回：`start_linux_fdt` 的调用者在其后留有 `for (;;)` 死循环，
 *       只有内核异常返回时才会执行到那里。
 * @note ARM Linux 引导文档要求进入内核时 MMU、D-Cache、I-Cache 均关闭；
 *       `arch_mmu_cleanup()` 只清 SCTLR.M，未清 SCTLR.C/SCTLR.I，也未无效化
 *       TLB（ARMv7 规定 M=0 时 C 应为 0）。这部分依赖内核入口代码自行处理。
 *       属其它文件的代码现状，本批仅登记不改。
 * @note 原注释写的是 `r2 -> dtb address`，但入口原型用 `uint64_t` 形参，
 *       ARM32 AAPCS 下 64 位实参按寄存器对分配，DTB 地址未必真的落在 r2；
 *       详见 `linux_entry_t` 的说明。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_start_linux_jump(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    /* Jump to Linux Kernel
     * r2 -> dtb address
     */
    ((linux_entry_t)kernel_addr)(0, -1, fdt_addr, 0);
}
