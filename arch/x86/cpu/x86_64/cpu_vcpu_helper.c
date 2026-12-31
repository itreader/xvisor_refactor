/**
 * Copyright (c) 2011 Himanshu Chauhan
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
 * @file cpu_vcpu_helper.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief source of VCPU helper functions
 */

#include <arch_cpu.h>
#include <arch_guest_helper.h>
#include <arch_regs.h>
#include <cpu_features.h>
#include <cpu_mmu.h>
#include <cpu_vm.h>
#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_address_space.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <x86_debug_log.h>

DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(x86_vcpu, X86_DEBUG_LOG_LVL_INFO);

void arch_vcpu_emergency_shutdown(struct vcpu_hw_context *context);

/**
 * @brief 初始化虚拟 CPU 对客户机暴露的 CPUID 能力
 *
 * @param vcpu 目标虚拟 CPU
 *
 * @details 逐个查询基础与扩展 CPUID 叶子，把结果写入 VCPU 私有数据的
 *          standard_funcs/extended_funcs 响应表：基础叶子范围（resp_eax）
 *          限制为 CPUID_BASE_CACHE_CONF，扩展叶子范围限制为可读地址位数；
 *          未列出的基础叶子响应清零，未列出的扩展叶子沿用物理 CPU 的原值。
 *
 *          CPUID 0x1 用 VCPU 的 subid（APIC ID）与 guest 的 VCPU 总数重写
 *          EBX 的高 16 位，并清掉客户机不应看到的能力位：Intel 厂商下的
 *          VMX 与 x2APIC、各家的 MONITOR，以及 EDX 中的 PAE、MTRR、PGE、
 *          ACPI、HTT、PSE、MSR；扩展特性叶子（0x80000001）另清除 NX。
 *          AMD 特有的 L1 缓存/TLB 标识叶子仅在 AMD 厂商上取值，否则清零。
 */
static void init_vcpu_capabilities(vmm_vcpu_t *vcpu)
{
    uint32_t funcs, b, c, d;
    struct x86_vcpu_priv *private = x86_vcpu_private(vcpu);
    struct cpuid_response    *func_response;
    extern struct cpuinfo_x86 cpu_info;

    for (funcs = CPUID_BASE_LFUNCSTD; funcs < CPUID_BASE_FUNC_LIMIT; funcs++) {
        func_response = (struct cpuid_response *)&private->standard_funcs[funcs];

        switch (funcs) {
            case CPUID_BASE_LFUNCSTD:
                cpuid(CPUID_BASE_LFUNCSTD, &func_response->resp_eax, &func_response->resp_ebx, &func_response->resp_ecx, &func_response->resp_edx);

                /* TODO: CPUID 7 as more features. Limiting to 4 right now. */
                func_response->resp_eax = CPUID_BASE_CACHE_CONF;
                X86_DEBUG_LOG(x86_vcpu, LVL_INFO, "Guest base CPUID Limited to 0x%" PRIx32 "\n", func_response->resp_eax);
                break;

            case CPUID_BASE_FEATURES:
                cpuid(CPUID_BASE_FEATURES, &func_response->resp_eax, &b, &c, &d);

                /* NR cpus and apic id */
                clear_bits(16, 31, (volatile uint64_t *)&b);
                b |= ((vcpu->subid << 24) | (vcpu->guest->vcpu_count << 16));
                func_response->resp_ebx = b;

                /* No VMX or x2APIC */
                if (cpu_info.vendor == x86_VENDOR_INTEL) {
                    clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, ECX, X2APIC), (volatile uint64_t *)&c);
                    clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, ECX, VMX), (volatile uint64_t *)&c);
                }

                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, ECX, MONITOR), (volatile uint64_t *)&c);
                func_response->resp_ecx = c;

                /* No PAE, MTRR, PGE, ACPI, PSE & MSR */
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, PAE), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, MTRR), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, PGE), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, ACPI), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, HTT), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, PSE), (volatile uint64_t *)&d);
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, MSR), (volatile uint64_t *)&d);

                func_response->resp_edx = d;
                break;

            default:
                X86_DEBUG_LOG(x86_vcpu, LVL_INFO, "CPUID: 0x%" PRIx32 " defaulting to CPU reported values\n", funcs);
                func_response->resp_eax = 0;
                func_response->resp_ebx = 0;
                func_response->resp_ecx = 0;
                func_response->resp_edx = 0;
                break;
        }
    }

    for (funcs = CPUID_EXTENDED_LFUNCEXTD; funcs < CPUID_EXTENDED_FUNC_LIMIT; funcs++) {
        func_response = (struct cpuid_response *)&private->extended_funcs[funcs - CPUID_EXTENDED_LFUNCEXTD];

        switch (funcs) {
            case CPUID_EXTENDED_LFUNCEXTD:
                cpuid(
                    CPUID_EXTENDED_FEATURES, &func_response->resp_eax, &func_response->resp_ebx, &func_response->resp_ecx, &func_response->resp_edx);

                func_response->resp_eax = CPUID_EXTENDED_ADDR_BITS;
                X86_DEBUG_LOG(x86_vcpu, LVL_INFO, "Guest extended CPUID Limited to 0x%" PRIx32 "\n", func_response->resp_eax);
                break;

            case CPUID_EXTENDED_FEATURES: /* replica of base features */
                cpuid(CPUID_EXTENDED_FEATURES, &func_response->resp_eax, &b, &c, &d);

                func_response->resp_ebx = b;
                func_response->resp_ecx = c;
                clear_bit(CPUID_BASE_FEAT_BIT(FEATURES, EDX, NX), (volatile uint64_t *)&d);
                func_response->resp_edx = d;
                break;

            case AMD_CPUID_EXTENDED_L1_CACHE_TLB_IDENTIFIER:
                if (cpu_info.vendor == x86_VENDOR_AMD) {
                    cpuid(
                        AMD_CPUID_EXTENDED_L1_CACHE_TLB_IDENTIFIER, &func_response->resp_eax, &func_response->resp_ebx, &func_response->resp_ecx,
                        &func_response->resp_edx);
                } else {
                    func_response->resp_eax = 0;
                    func_response->resp_ebx = 0;
                    func_response->resp_ecx = 0;
                    func_response->resp_edx = 0;
                }

                break;

            default:
                X86_DEBUG_LOG(x86_vcpu, LVL_INFO, "CPUID: 0x%" PRIx32 " defaulting to CPU reported values\n", funcs);
                cpuid(funcs, &func_response->resp_eax, &func_response->resp_ebx, &func_response->resp_ecx, &func_response->resp_edx);
                break;
        }
    }
}

/**
 * @brief 客户机虚拟 CPU 的 C 语言跳板入口
 *
 * @param vcpu 待启动的虚拟 CPU
 *
 * @details 普通 VCPU 初始化时把 regs.rip 指向本函数，因此它是 VCPU 线程
 *          在宿主侧执行的第一个 C 函数：打印调试日志后，以 VCPU 私有的
 *          硬件上下文调用 cpu_boot_vcpu() 进入客户机运行循环。该调用正常
 *          情况下永不返回，一旦返回说明 VCPU 意外退出运行循环，记录错误
 *          后陷入死循环。
 */
static void arch_guest_vcpu_trampoline(vmm_vcpu_t *vcpu)
{
    X86_DEBUG_LOG(x86_vcpu, LVL_DEBUG, "Running VCPU %s\n", vcpu->name);
    cpu_boot_vcpu(x86_vcpu_private(vcpu)->hw_context);
    X86_DEBUG_LOG(x86_vcpu, LVL_ERR, "ERROR: Guest VCPU exited from run loop!\n");

    for (;;) {
        /* Should never come here! */
    }
}

/**
 * @brief 初始化虚拟 CPU 的架构私有数据与初始寄存器
 *
 * @param vcpu 目标虚拟 CPU
 * @return 成功返回 VMM_OK；架构私有数据分配失败返回 VMM_ERR_FAIL
 *
 * @details 孤儿 VCPU（is_normal 为假）只需在栈顶设置 rsp，并把 rip 指向
 *          start_pc，配好 VMM 代码段/数据段选择子与初始 rflags（IF|PF|CF）。
 *
 *          普通 VCPU 仅在首次初始化（reset_count 为 0）时准备宿主侧运行
 *          环境：分配 x86_vcpu_priv 并初始化其自旋锁，调用
 *          init_vcpu_capabilities() 建立 CPUID 能力表，分配 vcpu_hw_context
 *          （登记关联 VCPU、设置校验标志 0xdeadbeef、挂上
 *          arch_vcpu_emergency_shutdown 回调）后交给
 *          cpu_init_vcpu_hw_context() 填充；最后把入口设为
 *          arch_guest_vcpu_trampoline，rdi 传入 VCPU 自身作为参数。复位
 *          之后再次调用时不重复分配，直接返回成功。
 */
int arch_vcpu_init(vmm_vcpu_t *vcpu)
{
    uint64_t                  stack_start;
    extern struct cpuinfo_x86 cpu_info;

    if (!vcpu->is_normal) {
        /* For orphan vcpu */
        stack_start       = vcpu->stack_virtual_address + vcpu->stack_size - sizeof(uint64_t);
        vcpu->regs.rip    = vcpu->start_pc;
        vcpu->regs.rip    = vcpu->start_pc;
        vcpu->regs.rsp    = stack_start;
        vcpu->regs.cs     = VMM_CODE_SEG_SEL;
        vcpu->regs.ss     = VMM_DATA_SEG_SEL;
        vcpu->regs.rflags = (X86_EFLAGS_IF | X86_EFLAGS_PF | X86_EFLAGS_CF);
    } else {
        if (!vcpu->reset_count) {
            vcpu->arch_private = vmm_zalloc(sizeof(struct x86_vcpu_priv));

            if (!vcpu->arch_private) {
                return VMM_ERR_FAIL;
            }

            INIT_SPIN_LOCK(&x86_vcpu_private(vcpu)->lock);

            init_vcpu_capabilities(vcpu);

            x86_vcpu_private(vcpu)->hw_context                          = vmm_zalloc(sizeof(struct vcpu_hw_context));
            x86_vcpu_private(vcpu)->hw_context->assoc_vcpu              = vcpu;
            x86_vcpu_private(vcpu)->hw_context->sign                    = 0xdeadbeef;

            x86_vcpu_private(vcpu)->hw_context->vcpu_emergency_shutdown = arch_vcpu_emergency_shutdown;
            cpu_init_vcpu_hw_context(&cpu_info, x86_vcpu_private(vcpu)->hw_context);

            /*
             * This vcpu has to run VMM code before and after guest mode
             * switch. Prepare for the same.
             */
            stack_start       = vcpu->stack_virtual_address + vcpu->stack_size - sizeof(uint64_t);
            vcpu->regs.rip    = (uint64_t)arch_guest_vcpu_trampoline;
            vcpu->regs.rsp    = stack_start;
            vcpu->regs.cs     = VMM_CODE_SEG_SEL;
            vcpu->regs.ss     = VMM_DATA_SEG_SEL;
            vcpu->regs.rdi    = (uint64_t)vcpu; /* this VCPU as parameter */
            vcpu->regs.rflags = (X86_EFLAGS_IF | X86_EFLAGS_PF | X86_EFLAGS_CF);
        }
    }

    return VMM_OK;
}

/**
 * @brief 反初始化虚拟 CPU 的架构资源
 *
 * @param vcpu 目标虚拟 CPU（当前未使用）
 * @return 始终返回 VMM_OK
 *
 * @details x86 的架构私有数据（x86_vcpu_priv 与其硬件上下文）由通用 VCPU
 *          管理框架统一释放，本函数不做任何处理。
 */
int arch_vcpu_deinit(vmm_vcpu_t *vcpu)
{
    return VMM_OK;
}

/**
 * @brief 切换虚拟 CPU 的架构寄存器上下文
 *
 * @param vcpu_on_thread 被换下的虚拟 CPU，为 NULL 表示本线程首次参与调度
 * @param vcpu 即将运行的虚拟 CPU
 * @param regs 当前线程正在使用的架构寄存器集合
 *
 * @details 首次调度（vcpu_on_thread 为 NULL）没有旧现场需要保存，只把新
 *          VCPU 的 regs 复制到当前寄存器；否则先把当前寄存器保存回旧 VCPU，
 *          再载入新 VCPU 的寄存器，使后续返回路径直接落在新 VCPU 上。
 */
void arch_vcpu_switch(vmm_vcpu_t *vcpu_on_thread, vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (!vcpu_on_thread) {
        /* first time rescheduling */
        memcpy(regs, &vcpu->regs, sizeof(arch_regs_t));
    } else {
        memcpy(&vcpu_on_thread->regs, regs, sizeof(arch_regs_t));
        memcpy(regs, &vcpu->regs, sizeof(arch_regs_t));
    }
}

/**
 * @brief 虚拟 CPU 上下文切换完成后的收尾处理
 *
 * @param vcpu 已切换到的虚拟 CPU（当前未使用）
 * @param regs 当前的架构寄存器集合（当前未使用）
 *
 * @details x86 架构在 arch_vcpu_switch() 中已把寄存器准备好，切换后没有
 *          额外动作需要执行，函数体为空。
 */
void arch_vcpu_post_switch(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    /* Nothing to do here. */
}

/**
 * @brief 触发一次系统调用以抢占孤儿 VCPU
 *
 * @details 在 hypervisor 模式下执行 int $0x80 人为制造异常/系统调用，
 *          do_generic_int_handler() 随后会调用 vmm_scheduler_preempt_orphan()，
 *          把当前 CPU 从孤儿 VCPU 上切回调度器。
 */
void arch_vcpu_preempt_orphan(void)
{
    /* Trigger system call from hypervisor. This will
     * cause do_generic_int_handler() function to call
     * vmm_scheduler_preempt_orphan()
     */
    asm volatile("int $0x80\t\n");
}

/**
 * @brief 输出架构寄存器集合中的通用寄存器与关键字段
 *
 * @param cdev 目标字符设备；为 NULL 时使用当前标准输出设备
 * @param regs 待转储的架构寄存器集合
 *
 * @details 供异常现场与 VCPU 调试路径复用，按每行四项打印 RAX-RDX、
 *          RDI/RSI/RBP/R8、R9-R12、R13-R15 与 RIP、RSP/RFLAGS/硬件错误码，
 *          最后打印 CS 与 SS 段选择子。
 */
static void __dump_vcpu_regs(vmm_char_device_t *cdev, arch_regs_t *regs)
{
    vmm_cdev_printf(cdev, "RAX: 0x%08lx RBX: 0x%08lx RCX: 0x%08lx RDX: 0x%08lx\n", regs->rax, regs->rbx, regs->rcx, regs->rdx);
    vmm_cdev_printf(cdev, "RDI: 0x%08lx RSI: 0x%08lx RBP: 0x%08lx R08: 0x%08lx\n", regs->rdi, regs->rsi, regs->rbp, regs->r8);
    vmm_cdev_printf(cdev, "R09: 0x%08lx R10: 0x%08lx R11: 0x%08lx R12: 0x%08lx\n", regs->r9, regs->r10, regs->r11, regs->r12);
    vmm_cdev_printf(cdev, "R13: 0x%08lx R14: 0x%08lx R15: 0x%08lx RIP: 0x%08lx\n", regs->r13, regs->r14, regs->r15, regs->rip);
    vmm_cdev_printf(cdev, "RSP: 0x%08lx RFLAGS: 0x%08lx HW-ERR: 0x%08lx\n", regs->rsp, regs->rflags, regs->hw_err_code);
    vmm_cdev_printf(cdev, "SS: 0x%08lx CS: 0x%08lx\n", regs->ss, regs->cs);
}

/**
 * @brief 在当前标准输出上转储架构寄存器集合
 *
 * @param regs 待转储的架构寄存器集合
 *
 * @details 以 cdev 为 NULL 调用 __dump_vcpu_regs()，故输出落在当前标准
 *          输出设备。
 */
void dump_vcpu_regs(arch_regs_t *regs)
{
    __dump_vcpu_regs(NULL, regs);
}

/**
 * @brief 输出虚拟 CPU 的架构相关统计信息
 *
 * @param cdev 目标字符设备（当前未使用）
 * @param vcpu 目标虚拟 CPU（当前未使用）
 *
 * @details x86 架构目前没有需要单独转储的统计项，函数体为空。
 */
void arch_vcpu_stat_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    /* For now no arch specific stats */
}

/**
 * @brief 转储客户机虚拟 CPU 的硬件虚拟化状态
 *
 * @param context 目标虚拟 CPU 的硬件上下文
 *
 * @details 先以关联 VCPU 的名字打印 GUEST 状态标题，再按 CPU 厂商选择
 *          转储路径：AMD 调用 svm_dump_guest_state() 输出 VMCB 内容，
 *          其它（Intel）调用 vmcs_dump() 输出 VMCS 内容，最后打印一个 ']'
 *          字符结束输出。
 */
static void dump_guest_vcpu_state(struct vcpu_hw_context *context)
{
    vmm_printf("\nGUEST %s dump state:\n\n", context->assoc_vcpu->name);

    if (context->cpuinfo->vendor == x86_VENDOR_AMD) {
        svm_dump_guest_state(context);
    } else {
        vmcs_dump(context);
    }

    vmm_printf("]\n");
}

/**
 * @brief 转储虚拟 CPU 的客户机硬件状态
 *
 * @param cdev 目标字符设备（当前未使用，状态输出走标准输出）
 * @param vcpu 目标虚拟 CPU
 *
 * @details 通过 x86_vcpu_hw_context() 从 VCPU 的架构私有数据中取出硬件
 *          上下文，非空时调用 dump_guest_vcpu_state() 转储 VMCB/VMCS。
 */
void arch_vcpu_regs_dump(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    struct vcpu_hw_context *context = x86_vcpu_hw_context(vcpu);

    if (context) {
        dump_guest_vcpu_state(context);
    }
}

/**
 * @brief 虚拟 CPU 遇到不可恢复错误时的紧急关闭处理
 *
 * @param context 出现异常的虚拟 CPU 硬件上下文
 *
 * @details 初始化阶段被登记为 vcpu_hw_context 的 vcpu_emergency_shutdown
 *          回调：先调用 dump_guest_vcpu_state() 转储 VMCB/VMCS 便于定位
 *          问题，再用 vmm_manager_guest_halt() 让该硬件上下文所属的整个
 *          guest 停机。
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void arch_vcpu_emergency_shutdown(struct vcpu_hw_context *context)
{
    dump_guest_vcpu_state(context);
    vmm_manager_guest_halt(context->assoc_vcpu->guest);
}
