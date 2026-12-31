#/**
# Copyright (c) 2018 Anup Patel.
# All rights reserved.
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2, or (at your option)
# any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program; if not, write to the Free Software
# Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
#
# @file objects.mk
# @author Anup Patel (anup@brainfault.org)
# @brief RISC-V 通用 CPU 的目标文件列表与编译选项
# @details
# 根据 32/64 位配置选择 ABI、指令集与链接器模拟模式，并按配置
# 追加 A/C/V 扩展、代码模型、严格对齐等编译选项，最后列出需要
# 参与构建的 CPU 目标文件。
# */

# 选择所使用的指令集。
# 注意：GCC 并不以数值形式定义架构版本宏，而是定义一系列宏，
# 因此无法直接判断“某架构或更高版本”。

ifeq ($(CONFIG_64BIT),y)
arch-cflags-y += -mabi=lp64
march-y = rv64im
cpu-mergeflags += -melf64lriscv
else
arch-ldflags-y += -mabi=ilp32 -lgcc
arch-cflags-y += -mabi=ilp32
march-y = rv32im
cpu-mergeflags += -melf32lriscv
endif

ifeq ($(CONFIG_RISCV_ISA_A),y)
	arch-a-y = a
endif
ifeq ($(CONFIG_RISCV_ISA_C),y)
	arch-c-y = c
endif
ifeq ($(CONFIG_RISCV_ISA_V),y)
	arch-v-y = v
	# 向量上下文初始化之前编译器可能插入向量指令，
	# 因此禁用所有自动向量化，否则会触发非法指令异常
	arch-cflags-y += -fno-tree-vectorize -fno-tree-loop-vectorize -fno-tree-slp-vectorize
	arch-cflags-y += -DRVV_ENABLED
endif

arch-cflags-y += -fno-omit-frame-pointer -fno-optimize-sibling-calls
arch-cflags-y += -mno-save-restore -mstrict-align

ifeq ($(CONFIG_CMODEL_MEDLOW),y)
	arch-cflags-y += -mcmodel=medlow
endif
ifeq ($(CONFIG_CMODEL_MEDANY),y)
	arch-cflags-y += -mcmodel=medany
endif

# 检查汇编器与编译器是否支持 Zicsr 与 Zifencei 扩展
have_zicsr_zifenci := $(shell $(CC) -nostdlib -march=$(march-y)$(arch-a-y)$(arch-c-y)_zicsr_zifencei -x c /dev/null -o /dev/null 2>&1 | grep "zicsr\|zifencei" > /dev/null && echo n || echo y)
march-zicsr-zifenci-$(have_zicsr_zifenci) = _zicsr_zifencei

# 注意：'h' 扩展必须放在 ISA 字符串末尾，
# 以满足 GCC 的规范顺序检查（例如 rv64imafdcvh）。
march-nonld-isa-y = $(march-y)$(arch-a-y)fd$(arch-c-y)$(arch-v-y)h$(march-zicsr-zifenci-y)
march-ld-isa-y = $(march-y)$(arch-a-y)$(arch-c-y)$(arch-v-y)h

cpu-cppflags+=-DTEXT_START=0x10000000
cpu-cflags += $(arch-cflags-y) -march=$(march-nonld-isa-y)
cpu-cflags += -fno-strict-aliasing -O2
cpu-asflags += $(arch-cflags-y) -march=$(march-nonld-isa-y)
cpu-ldflags += $(arch-ldflags-y) -march=$(march-ld-isa-y)

cpu-cflags += -fno-pie
cpu-asflags += -fno-pie
cpu-ldflags += -static
cpu-mergeflags += -static

cpu-objs-y+= cpu_entry.o
cpu-objs-y+= cpu_proc.o
cpu-objs-y+= cpu_tlb.o
cpu-objs-y+= cpu_sbi.o
cpu-objs-y+= cpu_init.o
cpu-objs-y+= cpu_mmu_initial_pgtbl.o
cpu-objs-y+= cpu_mmu.o
cpu-objs-y+= cpu_delay.o
cpu-objs-$(CONFIG_MODULES)+= cpu_elf.o
cpu-objs-$(CONFIG_RISCV_STACKTRACE)+= cpu_stack_trace.o
cpu-objs-$(CONFIG_SMP)+= cpu_locks.o
cpu-objs-y+= cpu_atomic.o
cpu-objs-y+= cpu_atomic64.o
cpu-objs-y+= cpu_exception.o
cpu-objs-$(CONFIG_SMP)+=cpu_smp_ops.o
cpu-objs-$(CONFIG_SMP)+=cpu_smp_ops_default.o
cpu-objs-$(CONFIG_SMP)+=cpu_smp_ops_sbi.o
cpu-objs-$(CONFIG_SMP)+=cpu_sbi_ipi.o
cpu-objs-y+= cpu_vcpu_helper.o
cpu-objs-y+= cpu_vcpu_nested.o
cpu-objs-y+= cpu_vcpu_fp.o
cpu-objs-y+= cpu_vcpu_rvv.o
ifeq ($(CONFIG_RISCV_ISA_V),y)
	cpu-objs-y+= cpu_vcpu_switch_rvv.o
endif
cpu-objs-y+= cpu_vcpu_irq.o
cpu-objs-y+= cpu_vcpu_sbi.o
cpu-objs-y+= cpu_vcpu_sbi_base.o
cpu-objs-y+= cpu_vcpu_sbi_legacy.o
cpu-objs-y+= cpu_vcpu_sbi_replace.o
cpu-objs-y+= cpu_vcpu_sbi_hsm.o
cpu-objs-y+= cpu_vcpu_sbi_nacl.o
cpu-objs-y+= cpu_vcpu_sbi_xvisor.o
cpu-objs-y+= cpu_vcpu_switch.o
cpu-objs-y+= cpu_vcpu_timer.o
cpu-objs-y+= cpu_vcpu_trap.o
cpu-objs-y+= cpu_vcpu_unpriv.o
