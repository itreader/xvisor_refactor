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
 * @file arch_mmu.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V basic 测试固件的 MMU 测试钩子（当前均为空实现）
 *
 * @details 为 `basic_main.c` 的 `mmu_setup`/`mmu_state`/`mmu_test`/
 *          `mmu_cleanup` 命令提供架构侧实现。RISC-V 版尚未搭建任何
 *          页表：固件始终运行在 `satp` 翻译关闭（Bare 模式，裸机监督者
 *          状态）下，没有安装 SV39 多级页表，也就没有 section（超级页）
 *          与 page（4KiB 页）两级映射可供验证；ARM 版对应文件同样是
 *          占位实现，因此五个函数都只按调用方契约回填计数或直接返回。
 */

#include <arch_board.h>
#include <basic_stdio.h>

/**
 * @brief 执行"段（超级页）映射"测试套件（RISC-V 未实现）
 *
 * @details 设计契约：在测试页表中建立 1MiB 量级的大页映射，随后经
 *          `load/store` 验证地址转换正确、越权访问能触发预期的
 *          load/store 页故障异常，并把每条用例计入 `total`、成功计入
 *          `pass`、失败计入 `fail`（调用方 `basic_cmd_mmu_test()` 先
 *          清零三个出参再打印）。当前 RISC-V 版为 TODO 占位：仅把
 *          `total`/`pass`/`fail` 全部写 0 后立即返回，即 MMU 段测试
 *          套件报 "Total: 0"，恒表现为全部通过（无用例可失败）。
 * @param[out] total 用例总数，当前固定为 0
 * @param[out] pass  通过数，当前固定为 0
 * @param[out] fail  失败数，当前固定为 0
 */
void arch_mmu_section_test(uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    /* TODO: For now nothing to do here. */
    *total = 0;
    *pass  = 0;
    *fail  = 0;
    return;
}

/**
 * @brief 执行"4KiB 页映射"测试套件（RISC-V 未实现）
 *
 * @details 契约与 `arch_mmu_section_test()` 相同，但面向 4KiB 基本页
 *          粒度：搭建页表、访问映射内外地址、检查转换结果与页故障
 *          异常，并向 `total`/`pass`/`fail` 回填计数。当前为 TODO
 *          占位，三项固定写 0 后返回。
 * @param[out] total 用例总数，当前固定为 0
 * @param[out] pass  通过数，当前固定为 0
 * @param[out] fail  失败数，当前固定为 0
 */
void arch_mmu_page_test(uint32_t *total, uint32_t *pass, uint32_t *fail)
{
    /* TODO: For now nothing to do here. */
    *total = 0;
    *pass  = 0;
    *fail  = 0;
    return;
}

/**
 * @brief 查询 MMU（地址翻译）当前是否已开启
 *
 * @details `basic_cmd_mmu_state()` 据此打印 "MMU Enabled/Disabled"。
 *          RISC-V 版固件从不写 `satp` 开启 SV39/SV32 翻译，故恒报
 *          关闭。
 * @return 恒为 `FALSE`（0），表示翻译未启用
 */
bool arch_mmu_is_enabled(void)
{
    /* TODO: For now nothing to do here. */
    return FALSE;
}

/**
 * @brief 建立测试页表并开启地址翻译（RISC-V 未实现）
 *
 * @details 供 `basic_cmd_mmu_setup()` 调用，预期动作是构造 SV39 三级
 *          页表、写入 `satp` 并 `sfence.vma`。当前为 TODO 空操作，
 *          调用后 `arch_mmu_is_enabled()` 仍返回 `FALSE`。
 */
void arch_mmu_setup(void)
{
    /* TODO: For now nothing to do here. */
    return;
}

/**
 * @brief 关闭地址翻译并释放测试页表（RISC-V 未实现）
 *
 * @details 供 `basic_cmd_mmu_cleanup()` 与 Linux 引导路径
 *          （`basic_main.c` 的 start_linux_fdt 流程，跳转内核前必须
 *          回到裸机状态）调用。预期动作是 `satp` 清零加 `sfence.vma`；
 *          当前为 TODO 空操作——由于翻译从未开启，空实现也是自洽的。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_mmu_cleanup(void)
{
    /* TODO: For now nothing to do here. */
    return;
}
