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
 * @brief AArch64 版 basic 测试固件引导 Linux 内核的架构相关收尾步骤
 *
 * @details 被 `tests/common/basic/basic_main.c` 的 `start_linux_fdt` 命令
 *          （`basic_cmd_start_linux_fdt()`）分两步调用：
 *          `arch_start_linux_prep()` 在内核尚未启动前，把内核入口所在的
 *          2 MB 区域从 D-Cache 清成无效，`arch_start_linux_jump()` 按
 *          ARM64 Linux 引导约定（`x0 = DTB 地址`、`x1 = x2 = x3 = 0`）
 *          跳入内核入口。
 *          两步之间调用者依次执行 `arch_board_timer_disable()`、
 *          `basic_irq_disable()`（本架构为 `msr daifset, #2`，只置 IRQ
 *          屏蔽位）与 `arch_mmu_cleanup()`；由于本架构的
 *          `arch_mmu_setup()/arch_mmu_cleanup()/arch_mmu_is_enabled()`
 *          （`arch_mmu.c`）全是 `TODO` 空实现，`arch_mmu_cleanup()` 什么
 *          都不做，跳转发生时地址翻译与缓存状态仍是 hypervisor 交付客户机
 *          时的样子，异常等级也由 hypervisor 决定（`arch_entry.S` 的 `_start`
 *          只读 `CurrentEL`，不做 EL 切换）。
 *          设备树侧的 fixup（`fdt_increase_size()`、
 *          `fdt_fixup_memory_banks()`、`fdt_chosen()`、`fdt_initrd()`、
 *          `arch_board_fdt_fixup()`）在 prep 之后、jump 之前由公共代码完成。
 */

#include <arch_cache.h>
#include <arch_linux.h>

/**
 * @brief Linux 内核入口的函数原型（仅用于把地址强转成可调用指针，内核入口不返回）
 *
 * @details 4 个形参在 AArch64 AAPCS 下依次落在 `x0`~`x3`，正好对应 ARM64
 *          Linux 引导文档要求的入口寄存器状态：`fdt_addr` -> `x0`（DTB
 *          物理地址）、`arg0`/`arg1`/`arg2` -> `x1`/`x2`/`x3`（必须为 0，
 *          保留给将来使用的物理内存布局信息）。
 * @note 与 arm32 版不同（那里的 64 位形参会占掉一对寄存器导致约定错位），
 *       本架构的 `uint64_t` 形参与内核约定是一致的。
 */
typedef void (*linux_entry_t)(uint64_t fdt_addr, uint64_t arg0, uint64_t arg1, uint64_t arg2);

/**
 * @brief 引导 Linux 前的准备：清掉内核入口所在 2 MB 区域的 D-Cache
 *
 * @details ARM64 Linux 内核要求从 `TEXT_OFFSET`（0x80000）对齐的地址启动，
 *          惯例是 RAM 起始 + 0x80000；内核入口之上那 0x80000 字节被它用于
 *          自建引导页表。若本固件是刚从上一次客户机 Linux 复位后重启的，
 *          I/D-Cache 里可能仍留着那份引导页表的陈旧内容，内核开启 MMU 后
 *          会读到错误的页表项。因此这里把 `kernel_addr` 向下对齐到 2 MB
 *          边界（`& ~(0x200000 - 1)`，同时也是 ARM64 的 block 粒度），
 *          再对整个 `[nuke_va, nuke_va + 0x200000)` 区间调用
 *          `arch_clean_invalidate_dcache_mva_range()`（`arch_cache.S`：
 *          按 cache line 逐行 `dc civac`，末尾 `dsb sy` + `isb`），
 *          一次覆盖内核入口与其上方的引导页表区。
 * @param[in] kernel_addr 内核入口地址（同时作为缓存清理的基准）
 * @param[in] fdt_addr    设备树 blob 地址，本函数未使用
 * @param[in] initrd_addr 初始 ramdisk 地址，本函数未使用
 * @param[in] initrd_size 初始 ramdisk 大小，本函数未使用
 * @note 只清理内核所在的这一个 2 MB 块，DTB、initrd 与其他页表区域不在
 *       处理范围内——它们由公共代码的 `fdt_*()` fixup 与
 *       `arch_clean_invalidate_dcache_mva_range()` 之外的路径负责，
 *       本架构的 DTB/initrd 区未做等价清理。属代码现状，本批仅登记不改。
 * @note 该助手按 MVA（当前 stage 1 翻译）操作缓存，而本架构的
 *       `arch_mmu_setup()` 是空实现，固件从未建立自己的页表；因此这里
 *       传入的地址实际按 hypervisor 给客户机的映射解释，只有在该映射
 *       对 RAM 是恒等映射时才等价于按物理地址清理。属代码现状，
 *       本批仅登记不改。
 */
void arch_start_linux_prep(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    virtual_addr_t nuke_va;

    /* Linux ARM64 kernel expects us to boot from 0x80000
     * aligned address, perferrably RAM start + 0x80000 address.
     * The 0x80000 bytes above kernel start address is used by
     * Linux ARM64 kernel to setup boot page tables.
     *
     * It might happen that we are running Basic firmware
     * after a reboot from Guest Linux in which case both
     * I-Cache and D-Cache will have stale contents. If we
     * don't cleanup these stale contents then Linux kernel
     * will not see correct contents boot page tables after
     * MMU ON.
     *
     * To take care of above described issue, we nuke the
     * 2MB area containing kernel start and boot page tables.
     */
    nuke_va = kernel_addr & ~(0x200000 - 1);
    arch_clean_invalidate_dcache_mva_range(nuke_va, nuke_va + 0x200000);
}

/**
 * @brief 按 ARM64 引导约定跳入 Linux 内核（永不返回）
 *
 * @details 把 `kernel_addr` 强转成 `linux_entry_t` 后以
 *          `(fdt_addr, 0, 0, 0)` 调用，于是 `x0` 指向 DTB、`x1`~`x3` 为 0，
 *          正是内核 `head.S` 期望的入口状态；initrd 与内核命令行不通过
 *          寄存器传递，而由调用者在跳转前写入 DTB 的 `/chosen`
 *          （`fdt_chosen()`、`fdt_initrd()`）。
 * @param[in] kernel_addr 内核入口地址（须 0x80000 对齐，见
 *                        `arch_start_linux_prep()`）
 * @param[in] fdt_addr    设备树 blob 地址，作为 `x0` 交给内核
 * @param[in] initrd_addr 初始 ramdisk 地址，本函数未使用
 * @param[in] initrd_size 初始 ramdisk 大小，本函数未使用
 * @note 注释只提到 `x0 -> dtb address`，未说明后三个参数也必须为 0；
 *       实际调用传了 `0x0` 因而符合要求。属代码现状，本批仅登记不改。
 * @note 跳转前未关闭 D-Cache、未无效化 TLB、未清 `SCTLR_EL1.M`
 *       （`arch_mmu_cleanup()` 为空实现），也未按内核镜像头
 *       （`Image header` 的 endianness 与 EL 标志）校验当前异常等级是否
 *       满足内核要求；调用者在此之后仍留有 `for (;;) { }` 兜底，
 *       正常情况下不会执行到。属代码现状，本批仅登记不改。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_start_linux_jump(uint64_t kernel_addr, uint64_t fdt_addr, uint64_t initrd_addr, uint64_t initrd_size)
{
    /* Jump to Linux Kernel
     * x0 -> dtb address
     */
    ((linux_entry_t)kernel_addr)(fdt_addr, 0x0, 0x0, 0x0);
}
