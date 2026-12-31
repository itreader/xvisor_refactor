/**
 * vmx.c: handling VMX architecture-related operations
 * Copyright (c) 2004, Intel Corporation.
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program; if not, write to the Free Software Foundation, Inc., 59 Temple
 * Place - Suite 330, Boston, MA 02111-1307 USA.
 *
 * Largely modified for Xvisor.
 *
 * @file vmx.c
 * @brief Intel VMX（VT-x）架构层初始化、VMXON 进入与 vCPU 运行控制
 *
 * @details 本文件实现 Xvisor 在 Intel VT-x 上的宿主侧控制流程：
 *          enable_vmx() 校验 VMX/EPT/VPID 能力、按 MSR_IA32_VMX_CRx_FIXED0/1
 *          修正宿主 CR0 与 CR4、检查 IA32_FEATURE_CONTROL 锁定状态，分配并
 *          初始化 VMXON 区域后执行 VMXON，并把区域地址保存到每 CPU 变量；
 *          __vmcs_run() 用内联汇编写入宿主返回地址与 RSP、装载与回存 Guest
 *          通用寄存器，再执行 vmlaunch 或 vmresume 进入客户机；
 *          vmx_vcpu_run() 负责 VMCS 的 VMPTRLD 与 ACTIVE/CURRENT/LAUNCHED
 *          状态位维护；intel_setup_vm_control() 为 vCPU 创建、清空并装载
 *          VMCS，设置控制参数、绑定运行与退出回调并开启调试端口拦截；
 *          intel_init() 是启动阶段的 Intel 硬件虚拟化使能入口。
 *
 * 源自 Linux 内核 KVM 的 VMX 代码（arch/x86/kvm/vmx.c），为 Xvisor 大幅改写。
 */

#include <arch_guest_helper.h>
#include <control_reg_access.h>
#include <cpu_features.h>
#include <cpu_interrupts.h>
#include <cpu_vm.h>
#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <vm/vmcs.h>
#include <vm/vmcs_auditor.h>
#include <vm/vmx.h>
#include <vm/vmx_intercept.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_per_cpu.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <x86_debug_log.h>

/** @brief 定义本文件所属 vmx 调试日志子系统的默认输出级别 */
DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(vmx, X86_DEBUG_LOG_LVL_INFO);

/**
 * @brief VMX vCPU 退出统一处理入口（前置声明，实现在 intercept.c）
 *
 * @param context vmlaunch/vmresume 返回后待处理的 vCPU 硬件上下文
 */
extern void vmx_vcpu_exit(struct vcpu_hw_context *context);

/**
 * @brief 分配一页清零后的 VMCS（前置声明，实现在 vmcs.c）
 *
 * @return 返回新 VMCS 的宿主虚拟地址；页分配失败返回 NULL
 *         （实现未校验即清零，调用方须自行判空）
 */
extern struct vmcs *alloc_vmcs(void);
/** @brief VMXON 区域所需页数，由 vmcs.c 依据 MSR_IA32_VMX_BASIC 的区域大小换算 */
extern uint32_t     vmxon_region_nr_pages;
/** @brief VMCS 修订标识，由 vmcs.c 的 vmx_detect_capability() 保存 MSR_IA32_VMX_BASIC 低 32 位 */
extern uint32_t     vmcs_revision_id;

/**
 * @name VMX 操作下 CR0/CR4 的固定位约束
 * @details 由 enable_vmx() 从 MSR_IA32_VMX_CR0_FIXED0/1、MSR_IA32_VMX_CR4_FIXED0/1
 *          读出；FIXED0 置 1 的位必须为 1，FIXED1 清 0 的位必须为 0，
 *          intercept.c 也据此校验 Guest 对控制寄存器的写入。
 * @{
 */
uint64_t vmx_cr0_fixed0;
uint64_t vmx_cr0_fixed1;
uint64_t vmx_cr4_fixed0;
uint64_t vmx_cr4_fixed1;
/** @} */

/** @brief 每 CPU 变量：本 CPU VMXON 区域的物理地址，供 VMCS 审计（audit_vmcs）使用 */
DEFINE_PER_CPU(physical_addr_t, vmxon_region_pa);
/** @brief 每 CPU 变量：本 CPU VMXON 区域的宿主虚拟地址，enable_vmx() 成功后记录 */
DEFINE_PER_CPU(virtual_addr_t, vmxon_region);

/*
 * VMM Setup
 * Intel IA-32 Manual 3B 27.5 p. 221
 */
/**
 * @brief 在当前 CPU 上启用 VMX 操作并进入 VMXON 状态
 *
 * @param cpuinfo 当前 CPU 特性信息，用于检查 hw_virt_available 标志
 * @return 成功进入 VMX 操作返回 VMM_OK；CPU 无 VMX/EPT/VPID 支持、
 *         宿主 CR0/CR4 不满足固定位要求或被 BIOS 锁定时返回 VMM_ERR_FAIL；
 *         VMXON 区域分配失败返回 VMM_ERR_NOMEM；虚拟地址转物理地址失败
 *         返回 VMM_ERR_INVALID；VMXON 指令失败返回 VMM_ERR_ACCESS
 *
 * @details 依次校验 VMX 与 EPT/VPID 能力，按 CR0/CR4 固定位
 *          （MSR_IA32_VMX_CRx_FIXED0/1）修正并写回控制寄存器，置位
 *          CR4.VMXE 后检查 IA32_FEATURE_CONTROL 锁定状态；随后分配
 *          VMXON 区域、写入 VMCS 修订标识并执行 VMXON，成功后把区域
 *          地址保存到每 CPU 变量。
 */
static int enable_vmx(struct cpuinfo_x86 *cpuinfo)
{
    uint32_t        eax, edx;
    int             bios_locked;
    uint64_t        cr0, cr4;
    uint32_t       *vmxon_rev = NULL;
    int             ret       = VMM_OK;
    void           *vmx_on_region;
    physical_addr_t vmx_on_region_pa;

    /* FIXME: Detect VMX support */
    if (!cpuinfo->hw_virt_available) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "No VMX feature!\n");
        return VMM_ERR_FAIL;
    }

    /* Determine the VMX capabilities */
    vmx_detect_capability();

    /* EPT and VPID support is required */
    if (!cpu_has_vmx_ept) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "No EPT support!\n");
        return VMM_ERR_FAIL;
    }

    if (!cpu_has_vmx_vpid) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "No VPID support!\n");
        return VMM_ERR_FAIL;
    }

    /*
     * Ensure the current processor operating mode meets
     * the requred CRO fixed bits in VMX operation.
     */
    cr0            = read_cr0();
    cr4            = read_cr4();

    vmx_cr0_fixed0 = cpu_read_msr(MSR_IA32_VMX_CR0_FIXED0);
    vmx_cr0_fixed1 = cpu_read_msr(MSR_IA32_VMX_CR0_FIXED1);
    vmx_cr4_fixed0 = cpu_read_msr(MSR_IA32_VMX_CR4_FIXED0);
    vmx_cr4_fixed1 = cpu_read_msr(MSR_IA32_VMX_CR4_FIXED1);

    /*
     * Appendix A.7 Intel Manual
     * If bit is 1 in CR0_FIXED0, then that bit of CR0 is fixed to 1.
     * if bit is 0 in CR0_FIXED1, then that bit of CR0 is fixed to 0.
     */
    cr0 &= vmx_cr0_fixed1;
    cr0 |= vmx_cr0_fixed0;
    cr4 &= vmx_cr4_fixed1;
    cr4 |= vmx_cr4_fixed0;

    barrier();

    write_cr0(cr0);
    write_cr4(cr4);

    barrier();

    /* Enable VMX operation */
    set_in_cr4(X86_CR4_VMXE);

    cr0 = read_cr0();
    cr4 = read_cr4();

    X86_DEBUG_LOG(vmx, LVL_VERBOSE, "CR0: 0x%lx CR4: 0x%lx\n", cr0, cr4);

    if ((~cr0 & vmx_cr0_fixed0) || (cr0 & ~vmx_cr0_fixed1)) {
        X86_DEBUG_LOG(
            vmx, LVL_ERR,
            "Some settings of host CR0 are not allowed in VMX"
            " operation. (Host CR0: 0x%lx CR0 Fixed0: 0x%lx CR0 Fixed1: 0x%lx)\n",
            cr0, vmx_cr0_fixed0, vmx_cr0_fixed1);
        return VMM_ERR_FAIL;
    }

    if ((~cr4 & vmx_cr4_fixed0) || (cr4 & ~vmx_cr4_fixed1)) {
        X86_DEBUG_LOG(
            vmx, LVL_ERR,
            "Some settings of host CR4 are not allowed in VMX"
            " operation. (Host CR4: 0x%lx CR4 Fixed0: 0x%lx CR4 Fixed1: 0x%lx)\n",
            cr4, vmx_cr4_fixed0, vmx_cr4_fixed1);
        return VMM_ERR_FAIL;
    }

    cpu_read_msr32(IA32_FEATURE_CONTROL_MSR, &edx, &eax);

    /*
     * Ensure that the IA32_FEATURE_CONTROL MSR has been
     * properly programmed.
     */
    bios_locked = !!(eax & IA32_FEATURE_CONTROL_MSR_LOCK);

    if (bios_locked) {
        if (!(eax & IA32_FEATURE_CONTROL_MSR_ENABLE_VMXON_OUTSIDE_SMX)) {
            X86_DEBUG_LOG(vmx, LVL_ERR, "VMX disabled by BIOS.\n");
            return VMM_ERR_FAIL;
        }
    }

    vmx_on_region = alloc_vmx_on_region();

    if (vmx_on_region == NULL) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "Failed to create vmx on region.\n");
        ret = VMM_ERR_NOMEM;
        goto _fail;
    }

    if (vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)vmx_on_region, &vmx_on_region_pa) != VMM_OK) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "Critical conversion of vmx on regsion VA=>PA failed!\n");
        ret = VMM_ERR_INVALID;
        goto _fail;
    }

    X86_DEBUG_LOG(vmx, LVL_VERBOSE, "%s: VMCS Revision Identifier: 0x%x\n", __func__, vmcs_revision_id);

    vmxon_rev  = (uint32_t *)vmx_on_region;
    *vmxon_rev = vmcs_revision_id;
    *vmxon_rev &= ~(0x1UL << 31);

    X86_DEBUG_LOG(vmx, LVL_VERBOSE, "%s: VMXON PTR: 0x%lx\n", __func__, (uint64_t)vmx_on_region_pa);

    /* get in VMX ON  state */
    if ((ret = __vmxon(vmx_on_region_pa)) != VMM_OK) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "VMXON returned with error: %d\n", ret);
        ret = VMM_ERR_ACCESS;
        goto _fail;
    }

    X86_DEBUG_LOG(vmx, LVL_INFO, "%s: Entered VMX operations successfully!\n", __func__);

    this_cpu(vmxon_region)    = (virtual_addr_t)vmx_on_region;
    this_cpu(vmxon_region_pa) = vmx_on_region_pa;

    return VMM_OK;

_fail:
    return ret;
}

/**
 * @brief 通过内联汇编执行 vmlaunch/vmresume 进入客户机并处理 VM-Exit 返回
 *
 * @param context vCPU 硬件上下文，包含 Guest 通用寄存器区、VMCS 物理地址、
 *                校验签名 sign 及指令错误码 instruction_error
 * @param resume 为 true 时执行 vmresume（VMCS 已启动过），
 *               为 false 时执行 vmlaunch 首次启动
 * @return 正常从 VM-Exit 返回并完成退出处理后返回 VMM_OK
 *
 * @details 进入前把宿主返回地址与 RSP 写入 VMCS 宿主状态区并保存全部
 *          寄存器；Guest 寄存器从 context->g_regs 装载。vmwrite 失败或
 *          fixup 分支会向 context 首字段（instruction_error）写入错误码，
 *          返回后若 sign 被破坏或 instruction_error 非零则触发 BUG()；
 *          VM-Exit 成功返回时保存 Guest 寄存器、恢复宿主状态、重载宿主
 *          TSS，最后调用 arch_guest_handle_vm_exit() 分发处理本次退出。
 */
static int __vmcs_run(struct vcpu_hw_context *context, bool resume)
{
    context->instruction_error = 0;

    if (context->sign != 0xdeadbeef) {
        vmm_printf("Context: 0x%p Sign: 0x%x\n", context, context->sign);
        BUG();
    }

    __asm__ __volatile__(
        "pushfq\n\t" /* Save flags */
        /* save return address in host space area */
        "movq $vmx_return, %%rax\n\t"
        "vmwrite %%rax, %%rbx\n\t"
        "jz 8f\n\t"
        "jc 8f\n\t"
        "pushq %%rbp\n\t"
        "pushq %%rdi\n\t"
        "pushq %%rsi\n\t"
        "pushq %%r8\n\t"
        "pushq %%r9\n\t"
        "pushq %%r10\n\t"
        "pushq %%r11\n\t"
        "pushq %%r12\n\t"
        "pushq %%r13\n\t"
        "pushq %%r14\n\t"
        "pushq %%r15\n\t"
        /* save the hardware context pointer */
        "pushq %%rcx\n\t"
        /* save host RSP in host state area */
        "movq %%rsp, %%rax\n\t"
        "vmwrite %%rax, %%rdx\n\t"
        "jz 9f\n\t"
        "jc 9f\n\t"
        /*
         * Check if vmlaunch or vmresume is needed, set the condition code
         * appropriately for use below.
         */
        /* Load guest general purpose registers from the trap frame.
         * Don't clobber flags.
         */
        "cmpl $1, %[resume]\n\t"
        "movq %c[rax](%[context]), %%rax \n\t"
        "movq %c[rbx](%[context]), %%rbx \n\t"
        "movq %c[rdx](%[context]), %%rdx \n\t"
        "movq %c[rbp](%[context]), %%rbp \n\t"
        "movq %c[rdi](%[context]), %%rdi \n\t"
        "movq %c[rsi](%[context]), %%rsi \n\t"
        "movq %c[r8](%[context]),  %%r8  \n\t"
        "movq %c[r9](%[context]),  %%r9  \n\t"
        "movq %c[r10](%[context]), %%r10 \n\t"
        "movq %c[r11](%[context]), %%r11 \n\t"
        "movq %c[r12](%[context]), %%r12 \n\t"
        "movq %c[r13](%[context]), %%r13 \n\t"
        "movq %c[r14](%[context]), %%r14 \n\t"
        "movq %c[r15](%[context]), %%r15 \n\t"
        "movq %c[rcx](%[context]), %%rcx \n\t"
        /* Check if above comparison holds if yes vmlaunch else vmresume */
        "je 3f                 \n\t"
        "1:vmlaunch               \n\t"
        "jz 5f \n\t"
        "jc 6f \n\t"
        /*
         * We can't come here, if we do there is serious problem
         * so we want an unfixed #UD
         */
        "ud2\n\t"
        ".section .fixup,\"ax\"\n"
        "2:movq $3, (%[context]) ; jmp 7f\n" /* Return -3 if #UD or #GF */
        ".previous\n"
        ".section __ex_table,\"a\"\n"
        "   " __FIXUP_ALIGN "\n"
        "   " __FIXUP_WORD " 1b,2b\n"
        ".previous\n"
        "3: vmresume         \n\t"
        "jz 5f \n\t"
        "jc 6f \n\t"
        /*
         * We can't come here, if we do there is serious problem
         * so we want an unfixed #UD
         */
        "ud2\n\t"
        ".section .fixup,\"ax\"\n"
        "4:movq $4, (%[context]) ; jmp 7f\n" /* Return -4 if #UD or #GF */
        ".previous\n"
        ".section __ex_table,\"a\"\n"
        "   " __FIXUP_ALIGN "\n"
        "   " __FIXUP_WORD " 3b,4b\n"
        ".previous\n"
        "8: movq $8, (%[context]); jmp 10f\n" /* vmwrite failure */
        "9: movq $9, (%[context]); jmp 11f\n" /* rsp vmwrite fail */
        /* We shall come here only on successful VMEXIT */
        "vmx_return: \n\t"
        /*
         * VM EXIT
         * Save general purpose guest registers.
         */
        "pushq %%rcx\n\t"                      /* save guest rcx */
        "movq 8(%%rsp), %%rcx\n\t"             /* load our rcx(context) */
        "movq %%rax, %c[rax](%[context]) \n\t" /* save guest rax and free it */
        "popq %%rax\n\t"                       /* pop the guest rcx in rax */
        "movq %%rax, %c[rcx](%[context]) \n\t" /* save the guest rcx */
        "movq %%rbx, %c[rbx](%[context]) \n\t"
        "movq %%rdx, %c[rdx](%[context]) \n\t"
        "movq %%rbp, %c[rbp](%[context]) \n\t"
        "movq %%rdi, %c[rdi](%[context]) \n\t"
        "movq %%rsi, %c[rsi](%[context]) \n\t"
        "movq %%r8,  %c[r8](%[context])  \n\t"
        "movq %%r9,  %c[r9](%[context])  \n\t"
        "movq %%r10, %c[r10](%[context]) \n\t"
        "movq %%r11, %c[r11](%[context]) \n\t"
        "movq %%r12, %c[r12](%[context]) \n\t"
        "movq %%r13, %c[r13](%[context]) \n\t"
        "movq %%r14, %c[r14](%[context]) \n\t"
        "movq %%r15, %c[r15](%[context]) \n\t"
        /* restore the host state */
        "popq %%rcx\n\t"
        "popq %%r15\n\t"
        "popq %%r14\n\t"
        "popq %%r13\n\t"
        "popq %%r12\n\t"
        "popq %%r11\n\t"
        "popq %%r10\n\t"
        "popq %%r9\n\t"
        "popq %%r8\n\t"
        "popq %%rsi\n\t"
        "popq %%rdi\n\t"
        "popq %%rbp\n\t"
        "popfq\n\t"
        "jmp 7f\n\t"
        "5:popq %%rcx\n\t"
        "popq %%r15\n\t"
        "popq %%r14\n\t"
        "popq %%r13\n\t"
        "popq %%r12\n\t"
        "popq %%r11\n\t"
        "popq %%r10\n\t"
        "popq %%r9\n\t"
        "popq %%r8\n\t"
        "popq %%rsi\n\t"
        "popq %%rdi\n\t"
        "popq %%rbp\n\t"
        "popfq\n\t"
        "movq $1, (%[context])\n\t" /* -1 valid failure */
        "jmp 7f\n\t"
        "6:popq %%rcx\n\t"
        "popq %%r15\n\t"
        "popq %%r14\n\t"
        "popq %%r13\n\t"
        "popq %%r12\n\t"
        "popq %%r11\n\t"
        "popq %%r10\n\t"
        "popq %%r9\n\t"
        "popq %%r8\n\t"
        "popq %%rsi\n\t"
        "popq %%rdi\n\t"
        "popq %%rbp\n\t"
        "popfq\n\t"
        "movq $2, (%[context])\n\t" /* -2 invalid failure */
        "jmp 7f\n\t"
        "11:popq %%rcx\n\t"
        "popq %%r15\n\t"
        "popq %%r14\n\t"
        "popq %%r13\n\t"
        "popq %%r12\n\t"
        "popq %%r11\n\t"
        "popq %%r10\n\t"
        "popq %%r9\n\t"
        "popq %%r8\n\t"
        "popq %%rsi\n\t"
        "popq %%rdi\n\t"
        "popq %%rbp\n\t"
        "10:"
        "popfq\n\t"
        "7:sti\n\t"
        :
        : [resume] "m"(resume), "d"((uint64_t)HOST_RSP), [context] "c"(context),
          "b"((uint64_t)HOST_RIP), [rax] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RAX])),
          [rbx] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RBX])), [rcx] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RCX])),
          [rdx] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RDX])), [rsi] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RSI])),
          [rdi] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RDI])), [rbp] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_RBP])),
          [r8] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R8])), [r9] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R9])),
          [r10] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R10])), [r11] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R11])),
          [r12] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R12])), [r13] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R13])),
          [r14] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R14])), [r15] "i"(offsetof(struct vcpu_hw_context, g_regs[GUEST_REGS_R15]))
        : "cc", "memory", "rax");

    /* TR is not reloaded back the cpu after VM exit. */
    reload_host_tss();

    if (context->sign != 0xdeadbeef) {
        vmm_printf("Context: 0x%p Sign: 0x%x\n", context, context->sign);
        BUG();
    }

    if (context->instruction_error != 0) {
        vmm_printf("VM Entry failed: Error: %d\n", context->instruction_error);
        BUG();
    }

    arch_guest_handle_vm_exit(context);

    return VMM_OK;
}

/**
 * @brief 运行 vCPU：加载其 VMCS 并进入客户机直至 VM-Exit
 *
 * @param context vCPU 硬件上下文，携带 vmcs/vmcs_pa 及 vmcs_state 状态位
 *
 * @details 若 VMCS 尚未激活：当存在其它当前 VMCS 且其物理地址不同则先清
 *          除 context->vmcs_state 的 CURRENT 状态位，再执行 VMPTRLD 并置
 *          ACTIVE|CURRENT 状态位；已 LAUNCHED 过则带 resume=true
 *          调用 __vmcs_run()（vmresume），否则置 LAUNCHED 位后以
 *          resume=false 首次 vmlaunch。返回异常时以 BUG_ON 终止。
 */
static void vmx_vcpu_run(struct vcpu_hw_context *context)
{
    int             rc;
    physical_addr_t phys;

    if (unlikely(!(context->vmcs_state & VMCS_STATE_ACTIVE))) {
        /*
         * If the current VMCS is not same as we are going to load
         * make the current VMCS non-current.
         */
        if (current_vmcs(&phys) && phys != context->vmcs_pa) {
            context->vmcs_state &= ~VMCS_STATE_CURRENT;
        }

        /* VMPTRLD: mark this vmcs active, current & clear */
        __vmptrld(context->vmcs_pa);
        context->vmcs_state |= (VMCS_STATE_ACTIVE | VMCS_STATE_CURRENT);
    }

    if (likely(context->vmcs_state & VMCS_STATE_LAUNCHED)) {
        rc = __vmcs_run(context, true);
    } else {
        context->vmcs_state |= VMCS_STATE_LAUNCHED;
        rc = __vmcs_run(context, false);
    }

    BUG_ON(rc != VMM_OK);
}

/**
 * @brief 为 vCPU 创建并装载 VMCS，完成 Intel VMX 虚拟控制结构设置
 *
 * @param context vCPU 硬件上下文，用于记录 vmcs/vmcs_pa/vmcs_state 并
 *                挂接 vcpu_run、vcpu_exit 回调
 * @return 成功返回 VMM_OK；VMCS 创建失败返回 VMM_ERR_NOMEM；
 *         VA 转 PA 失败返回 VMM_ERR_INVALID；VMCLEAR/VMPTRLD 失败返回
 *         VMM_ERR_ACCESS；控制参数设置失败返回 vmx_set_control_params()
 *         的错误码；失败路径会释放已分配的 VMCS 页
 *
 * @details 装载 VMCS 后设置控制参数、将 vCPU 置为上电复位状态，绑定
 *          vmx_vcpu_run/vmx_vcpu_exit 回调，并对调试端口 0x80 启用
 *          IO 端口拦截；启用审计配置时额外执行 VMCS 审计。
 */
int intel_setup_vm_control(struct vcpu_hw_context *context)
{
    /* Create a VMCS */
    struct vmcs *vmcs;
    int          ret = VMM_ERR_FAIL;

    vmcs             = create_vmcs();

    if (vmcs == NULL) {
        vmm_printf("Failed to create VMCS.\n");
        ret = VMM_ERR_NOMEM;
        goto _fail;
    }

    context->vmcs = vmcs;

    if (vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)context->vmcs, &context->vmcs_pa) != VMM_OK) {
        vmm_printf("Critical conversion of VMCB VA=>PA failed!\n");
        ret = VMM_ERR_INVALID;
        goto _fail;
    }

    if ((ret = __vmpclear(context->vmcs_pa)) != VMM_OK) {
        vmm_printf("VMCS clear failed with error: %d\n", ret);
        ret = VMM_ERR_ACCESS;
        goto _fail;
    }

    if ((ret = __vmptrld(context->vmcs_pa)) != VMM_OK) {
        vmm_printf("VMCS load failed with error: %d\n", ret);
        ret = VMM_ERR_ACCESS;
        goto _fail;
    }

    context->vmcs_state &= ~(VMCS_STATE_LAUNCHED);
    context->vmcs_state |= (VMCS_STATE_ACTIVE | VMCS_STATE_CURRENT);

    if ((ret = vmx_set_control_params(context)) != VMM_OK) {
        vmm_printf("Failed to set control parameters of VCPU.\n");
        goto _fail;
    }

    vmx_set_vm_to_powerup_state(context);

    context->vcpu_run  = vmx_vcpu_run;
    context->vcpu_exit = vmx_vcpu_exit;

    /* Monitor the coreboot's debug port output */
    enable_ioport_intercept(context, 0x80);

#ifdef CONFIG_ENABLE_VTX_GUEST_CONFIG_AUDIT
    audit_vmcs(0, vmcs_revision_id, this_cpu(vmxon_region_pa));
#endif

    return VMM_OK;

_fail:

    if (context->vmcs) {
        vmm_host_free_pages((virtual_addr_t)context->vmcs, 1);
    }

    return ret;
}

/**
 * @brief Intel 硬件虚拟化初始化入口（早期启动阶段）
 *
 * @param cpuinfo 当前 CPU 特性信息，传递给 enable_vmx() 做 VMX 能力校验
 * @return 成功启用 VMX 返回 VMM_OK；enable_vmx() 失败返回 VMM_ERR_FAIL
 */
int __init intel_init(struct cpuinfo_x86 *cpuinfo)
{
    /* Enable VMX */
    if (enable_vmx(cpuinfo) != VMM_OK) {
        X86_DEBUG_LOG(vmx, LVL_ERR, "ERROR: Failed to enable virtual machine.\n");
        return VMM_ERR_FAIL;
    }

    return VMM_OK;
}
