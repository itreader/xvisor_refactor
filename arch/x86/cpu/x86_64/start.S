/**
 * File: start.S
 * E-mail: hschauhan@nulltrace.org
 *
 * Copyright (c) Himanshu Chauhan 2012-13.
 * All rights reserved.
 *
 * This is released under GNU GPLv2.
 *
 * @file start.S
 * @brief x86_64 引导启动汇编（32 位保护模式到 64 位长模式）
 *
 * @details 提供 Multiboot 头、32 位入口 _start_32（复制引导信息与
 *          命令行、探测长模式支持）、引导页表建立例程、切换到 64 位
 *          长模式的 bootstrap32 流程，以及最终进入 cpu_init 的跳板。
 */
#include <cpu_mmu.h>
#include <multiboot.h>
#include <arch_config.h>

.section .mboot,"aw",@progbits
/*
 * Don't worry about this. This is a multi-boot signature for grub
 * to let it know that this binary is actually a kernel.
 */
.align 4
mboot:
	.extern _code_start, _code_end    /* These externs are coming from the linker script */

	.int MULTIBOOT_HEADER_MAGIC
	.int MULTIBOOT_HEADER_FLAGS
	.int MULTIBOOT_CHECKSUM

	.int mboot
	.int _code_start
        .int _code_end
        .int 0
	.int _start_32
	.int 0
	.int 1024, 768, 32 /* width, height, depth */

.code32 /* 32-bit code */
.section .bootstrap.text, "ax"
.globl _start_32
.extern _bss_bootstrap_end

/*
 * @brief 32 位引导入口（由 GRUB 等 Multiboot 兼容引导程序跳转至此）
 *
 * 屏蔽 PIC 中断后搭建引导栈，将 %ebx 指向的 Multiboot 信息区和命令行
 * 字符串复制到 _mboot_info / _cmd_line，再通过 CPUID 检查长模式支持，
 * 最终调用 bootstrap32；不支持时陷入死循环。
 */
_start_32:
        cli /* no interrupts please. */
	/*
	 * Mask the interrupts in PIC and re-enable the interrupts.
	 * This is required to boot in bochs because later when
	 * Interrupts are enabled, the latched interrupts are played
	 * before the LAPIC is setup. This timer interrupts comes
	 * at the vector configured by Grub which is 8. Xvisor treats
	 * this as a Double-fault and halts.
	 */
	mov $0xff, %al
	out %al, $0x21
	out %al, $0xa1
	sti
	cli
	leal	_bootstrap_stack_start, %esp	/* setup the stack (bss segment) */

	movl    %ebx, %esi
	leal    _mboot_info, %edi
	movl    $MAX_BOOTINFO_WORDS, %ecx /* 4k worth data */
_mboot_copy_loop:
	movl    (%esi), %eax
	movl    %eax, (%edi)
	addl    $4, %esi
	addl    $4, %edi
	subl    $1, %ecx
	cmp     $0, %ecx
	jne     _mboot_copy_loop

	movl    16(%ebx), %esi /* command line */
	leal    _cmd_line, %edi
	movl    $MAX_CMD_LINE_WORDS, %ecx
_cmdline_copy_loop:
	movl    (%esi), %eax
	movl    %eax, (%edi)
	addl    $4, %esi
	addl    $4, %edi
	subl    $1, %ecx
	cmp     $0, %ecx
	jne     _cmdline_copy_loop

        /* O.K. We have CPUID. Check if we can enter
         * long mode. */
        movl $0x80000000, %eax
        cpuid
        cmp  $0x80000001, %eax
        jb _no_longmode

        movl $0x80000001, %eax
        cpuid
        movl $(0x20000000), %ecx
        test %ecx, %edx
        jz _no_longmode

        /*
         * O.K. CPU Supports Long mode. Need to set up
         * Long mode page tables and move to long mode.
         */
        movl  %cr0, %eax
        movl $0x1, %ecx
        test %ecx, %eax
        jz   _pe_not_enabled

        call bootstrap32

_no_longmode:
        jmp _no_longmode

/*
 * If not loaded by multiboot compliant
 * bootloader.
 */
_pe_not_enabled:
        jmp _pe_not_enabled

/*
 * @brief 在引导四级页表中为一段地址建立恒等映射表项
 *
 * cdecl 风格调用，栈帧参数依次为：
 *   8(%ebp)  VA 起始地址（恒等映射时与 PA 相同）
 *   12(%ebp) PA 起始地址（按 PAGE_MASK 对齐后写入）
 *   16(%ebp) 要映射的页数 NR_PAGES
 * 循环内依次填充 __pgti（叶子项，置 present+rw 即 0x3）、__pgdi、
 * __pgdp、__pml4 各级表项，每轮将 VA/PA 各推进 4096 字节。
 * 注意：本例程假定 VA 落在单一 PGDI 页区间内（PGTI 基址按 PGDI
 * 索引偏移计算），且仅写 __pml4 索引 0 的表项。
 */
        .type create_page_table_entry, @function
create_page_table_entry:
        pushl   %ebp
        movl    %esp, %ebp
        subl    $20, %esp
        movl    8(%ebp), %eax
        movl    %eax, -4(%ebp)  /* VA Start */
        movl    12(%ebp), %eax
        movl    %eax, -8(%ebp)  /* PA Start */
        movl    16(%ebp), %eax
        movl    %eax, -12(%ebp) /* NR_PAGES to MAP */

__fill_IMP_table:
        /* Populate pgti */
	/* Get the base of the page of PTEs */
	movl    -4(%ebp), %edx
	shrl    $PGDI_SHIFT, %edx
	andl    $(~PGTREE_MASK), %edx /* ebx now has pgdi index */
	movl    $PAGE_SIZE, %eax
	mull    %edx /* PAGE SIZE * page index in edx */
	movl    %eax, %edx
	shrl	$3, %edx

        movl    -4(%ebp), %ebx
        shrl    $PGTI_SHIFT, %ebx
        andl    $(~PGTREE_MASK), %ebx /* ebx now has pgti index. */
	movl	%ebx, %eax
	addl	%edx, %eax
        movl    -8(%ebp), %ecx
        andl    $PAGE_MASK, %ecx
        or      $0x3, %ecx /* page table entry present and its r/w */
        movl    %ecx, __pgti(,%eax,8)
        xor     %ecx, %ecx
        movl    %ecx, __pgti+4(,%eax,8)

        /* Populate pgdi */
        movl    -4(%ebp), %ebx
        shrl    $PGDI_SHIFT, %ebx
        andl    $(~PGTREE_MASK), %ebx /* ebx now has pgdi index. */
        movl    $__pgti, %ecx
        movl    $8, %edx
        mull    %edx
        addl    %ecx, %eax
        andl    $PAGE_MASK, %eax
        or      $0x3, %eax
        movl    %eax, __pgdi(,%ebx,8)
        xorl    %eax, %eax

        /* populate pgdp */
        movl    -4(%ebp), %eax
        shrl    $PGDP_SHIFT, %eax
        andl    $(~PGTREE_MASK), %eax /* eax now has pgdp index. */
        movl    $__pgdi, %ecx
        andl    $PAGE_MASK, %ecx
        or      $0x3, %ecx
        movl    %ecx, __pgdp(,%eax,8)
        xorl    %ecx, %ecx

        /* populate PML4 */
        andl    $0, %eax
        movl    $__pgdp, %ecx
        andl    $PAGE_MASK, %ecx
        or      $0x3, %ecx
        movl    %ecx, __pml4(,%eax,8)
        xorl    %ecx, %ecx

        addl     $4096, -4(%ebp)
        addl     $4096, -8(%ebp)
        subl     $1, -12(%ebp)
        cmpl     $0, -12(%ebp)
        ja      __fill_IMP_table
        leave
        ret

/*
 * @brief 为内核代码段（_code_start 到 _code_end）建立恒等映射
 *
 * 以 PAGE_SIZE 为除数计算代码段所占页数，将 CPU_TEXT_LMA 左移 20 位
 * 得到的 VA/PA 一并压栈调用 create_page_table_entry 完成映射。
 */
.extern _code_end
        .type __do_IMP, @function
__do_IMP:
        pushl   %ebp
        movl    %esp, %ebp
        movl    $_code_end, %eax
        subl    $_code_start, %eax
        xor     %edx, %edx
        movl    $PAGE_SIZE, %ecx
        divl    %ecx
        pushl   %eax
        pushl   $CPU_TEXT_LMA << 20
        pushl   $CPU_TEXT_LMA << 20/* identical map */
        call    create_page_table_entry
        leave
        ret

/*
 * @brief 恒等映射 VGA 文本缓冲区（基址 0xb8000，共 4 页 16KB）
 */
	.type __map_vga_base, @function
__map_vga_base:
	pushl   %ebp
	movl    %esp, %ebp
	pushl   $4 /* vga buffer is 16K */
	pushl   $0xb8000 /* vga base */
	pushl   $0xb8000 /* identical map */
	call    create_page_table_entry
	leave
	ret

#if 0
        .type __test_pagetables, @function
__test_pagetables:
        pushl   %ebp
        movl    %esp, %ebp
        pushl   $2 /* vga buffer is 16K */
        pushl   $0x300000 /* vga base */
        pushl   $0x300000 /* identical map */
        call    create_page_table_entry
        leave
        ret
#endif

/*
 * @brief 32 位环境下完成长模式切换的准备流程
 *
 * 依次调用 __do_IMP 与 __map_vga_base 建立恒等映射页表，开启 PAE
 * （CR4.PSE-PAE 位 5）、将 __pml4 装入 CR3、经 MSR 0xc0000080 置
 * EFER.LME 位进入 IA32e 模式、开启 CR0.PG 与 PE，再加载 64 位 GDT
 * 与各数据段选择子，最后通过远跳转进入 __64_bit_entry_trampoline。
 */
        .type	bootstrap32, @function
bootstrap32:
        pushl   %ebp
        movl    %esp, %ebp

#if 0
        call    __test_pagetables
#endif
        /*
         * Create identity map page table entries
         * because we will execute a few
         * more 32-bit bootstrap instructions
         * before jumping to 64-code.
         */
        call    __do_IMP

	call    __map_vga_base

        /* Enable PAE */
        movl    %cr4, %eax
        or      $(1 << 5), %eax
        movl    %eax, %cr4

        /* Load the page table in cr3 */
        movl    $__pml4, %eax
        movl    %eax, %cr3

        /* Set the IA32-e mode */
        movl    $0xc0000080, %ecx
        rdmsr
        or      $0x100, %eax
        wrmsr

        /* Enable Paging */
        movl    %cr0, %eax
        orl    $(1 << 31 | 1 << 0), %eax
        movl    %eax, %cr0

        /* Load the new 64-bit GDT */
        movl   $.GDT_POINTER, %eax
        lgdt   (%eax)
        movl   $VMM_DATA_SEG_SEL, %eax
        movl   %eax, %ds
        movl   %eax, %es
        movl   %eax, %fs
        movl   %eax, %ss
        movl   %eax, %gs

        /*
         * Do a far call to 64-bit trampoline
         * Bootstrapping is almost done!
         */
        ljmp   $VMM_CODE_SEG_SEL, $(__64_bit_entry_trampoline)

/*
 * 1 page for PML4, 1 page for PGPT, 1 page
 * for PGTI, 4 pages for Page tables.
 */
/*
 * !!!!! ATTENTION !!!!!
 *
 * Contrary to the original design, Xvisor uses these
 * same set of page tables rather than starting afresh.
 * So essentially when ever the VIRTUAL_ADDR_POOL changes, this
 * has to be changed accordingly. - Himanshu 13/10/2013
 */
.section .bootstrap.bss,"aw",@progbits
	/* PML4 级根页表占 NR_PML4_PAGES 页，CR3 指向此处 */
        .globl __pml4
        .align 32
	.type	__pml4, @object
	.size	__pml4, (PAGE_SIZE * NR_PML4_PAGES)
__pml4:
	.zero   (PAGE_SIZE * NR_PML4_PAGES)

	.align 32
	/* PDPT 级页表（表项指向 PDT），引导期固定使用 */
        .globl __pgdp
	.type	__pgdp, @object
	.size	__pgdp, (PAGE_SIZE * NR_PGDP_PAGES)
__pgdp:
	.zero	(PAGE_SIZE * NR_PGDP_PAGES)

	/* PDT 级页表（表项指向 PT），引导期固定使用 */
        .globl __pgdi
	.align 32
	.type	__pgdi, @object
	.size	__pgdi, (PAGE_SIZE * NR_PGDI_PAGES)
__pgdi:
	.zero	(PAGE_SIZE * NR_PGDI_PAGES)

	/* PT 级末级页表（叶子表项指向物理页框） */
        .globl __pgti
	.align 32
	.type	__pgti, @object
	.size	__pgti, (PAGE_SIZE * NR_PGTI_PAGES)
__pgti:
	.zero	(PAGE_SIZE * NR_PGTI_PAGES)

__early_iodev_pages:
	.globl __early_iodev_pages
	.align 32
	.type __early_iodev_pages, @object
	.zero (PAGE_SIZE * NR_IODEV_PAGES)

.align 4
	.type   _mboot_info, @object
        .size   _mboot_info, MAX_BOOTINFO_SIZE
_mboot_info:
	.zero MAX_BOOTINFO_SIZE

.align 4
	.type   _cmd_line, @object
	.size   _cmd_line, MAX_CMD_LINE
_cmd_line:
	.zero   MAX_CMD_LINE

.align 4
_gdt64:
        .NULL:
        .quad 0 /* Null segment */

        .xvisor_code_64:
        /* Segment limit: Shouldn't matter in long mode but still.. */
        .word 0xFFFF
        /* Segment base: Again shouln't matter */
        .word 0
        .long 0xBF9A00 /* AVL:L:Execute/Access */

        .xvisor_data_64:
        .word 0xFFFF
        .word 0
        .long 0x9F9200

	.type __xvisor_tss_64_desc, @object
	.globl __xvisor_tss_64_desc
	.size __xvisor_tss_64_desc, 16 /* 16 bytes */
	__xvisor_tss_64_desc: /* TSS descriptor */
	.zero 16 /* To be filled later */

        .GDT_POINTER:
        .word .-_gdt64 -1
        .long _gdt64

	/*
	 * The calling convention of the System V AMD64 ABI
	 * is followed on Solaris, GNU/Linux, FreeBSD, and
	 * other non-Microsoft operating systems. The first
	 * six integer or pointer arguments are passed in
	 * registers RDI, RSI, RDX, RCX, R8, and R9.
	 */
/*
 * @brief 64 位长模式入口跳板
 *
 * 设置 64 位栈指针后，按 System V AMD64 ABI 用 %rdi 传递 _mboot_info、
 * %rsi 传递 _cmd_line 调用 cpu_init 开始 hypervisor 初始化；正常情况
 * 不应返回，返回则执行 hlt 停机。
 */
.code64
.section .bootstrap.text
__64_bit_entry_trampoline:
        movabsq $_stack_start, %rsp
        movq    $_mboot_info, %rdi
        movq    $_cmd_line, %rsi

        /*
         * Hell yes. We are done bootstrapping!
         * Time for hypervisor initialization now.
         *
         * This was all *dirty* and I hope I got it
         * right. Well atleast I tried my best! :)
         */
        call cpu_init

        /*
         * Any case: Shouldn't be here. Kill yourself!!
         */
        hlt
