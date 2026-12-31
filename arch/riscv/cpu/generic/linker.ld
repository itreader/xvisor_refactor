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
 * @file linker.ld
 * @author Anup Patel (anup@brainfault.org)
 * @brief RISC-V 通用 CPU 的链接脚本
 * @details
 * 定义 Hypervisor 镜像的内存布局：代码段（.text）、初始化段（.init）、
 * CPU 初始化段（.cpuinit）、自旋锁段（.spinlock）、只读数据段
 * （.rodata）、每 CPU 数据段（.per_cpu）、可读写数据段（.data）、
 * BSS 段（.bss）以及 Hypervisor 栈段（.hvc_stack）。
 *
 * 各段之间按 4KB 页对齐，便于 MMU 建立页表并设置不同的访问权限。
 * 链接地址由 TEXT_START 指定（默认 0x10000000）。
 */

OUTPUT_ARCH(riscv)
ENTRY(_start)

SECTIONS 
{
	. = TEXT_START;

	. = ALIGN(0x1000); /* 需要按页对齐以生成正确的段边界 */
	
	PROVIDE(_code_start = .);

	/* 代码段起始 */

	.text :
 	{
		PROVIDE(_text_start = .);
		*(.entry)
		*(.text)
		. = ALIGN(8);
		PROVIDE(_text_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.init : 
	{
		PROVIDE(_init_start = .);

		PROVIDE(_init_text_start = .);

		*(.init.text)
		. = ALIGN(8);

		PROVIDE(__setup_start = .);
		*(.setup.init);
		. = ALIGN(8);
		PROVIDE(__setup_end = .);

		. = ALIGN(0x1000);

		PROVIDE(_init_text_end = .);

		PROVIDE(_initdata_start = .);
		*(.init.data)
		. = ALIGN(8);
		PROVIDE(_initdata_end = .);

		PROVIDE(_initconst_start = .);
		*(.init.rodata)
		. = ALIGN(8);
		PROVIDE(_initconst_end = .);

		PROVIDE(_init_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.cpuinit :
	{
		PROVIDE(_cpuinit_start = .);
		*(.cpuinit.*)
		. = ALIGN(8);
		PROVIDE(_cpuinit_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.spinlock :
	{
		PROVIDE(_spinlock_start = .);
		*(.spinlock.*)
		. = ALIGN(8);
		PROVIDE(_spinlock_end = .);
	}

	/* 代码段结束 */

	/* 只读数据段起始 */

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.rodata :
	{
		PROVIDE(_rodata_start = .);
		*(.rodata .rodata.*)
		. = ALIGN(8);
		PROVIDE(_rodata_end = .);
	}

	/* 只读数据段结束 */

	/* 可读写数据段起始 */

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.per_cpu :
	{
		PROVIDE(_per_cpu_start = .);
		*(.per_cpu)
		. = ALIGN(8);
		PROVIDE(_per_cpu_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.data :
	{
		PROVIDE(_data_start = .);

		*(.data)
		*(.data.*)
		*(.readmostly.data)
		*(*.data)
		. = ALIGN(8);

		PROVIDE(_modtable_start = .);
		*(.modtbl)
		. = ALIGN(8);
		PROVIDE(_modtable_end = .);

		PROVIDE(_nidtable_start = .);
		*(.nidtbl)
		. = ALIGN(8);
		PROVIDE(_nidtable_end = .);

		PROVIDE(_data_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.bss :
	{
		PROVIDE(_bss_start = .);
		*(.bss)
		*(.bss.*)
		*(.sbss)
		*(.sbss.*)
		. = ALIGN(8);
		PROVIDE(_bss_end = .);
	}

	. = ALIGN(0x1000); /* 确保下一段按页对齐 */

	.hvc_stack :
	{
		PROVIDE(_hvc_stack_start = .);
		. = . + (CONFIG_IRQ_STACK_SIZE * CONFIG_CPU_COUNT);
		. = ALIGN(8);
		PROVIDE(_hvc_stack_end = .);
	}

	/* 可读写数据段结束 */

	. = ALIGN(0x1000); /* 需要按页对齐以生成正确的页边界 */
	
	PROVIDE(_code_end = .);
}
