/**
 * Copyright (c) 2013 Himanshu Chauhan.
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
 * @file vm.c
 * @author Himanshu Chauhan (hschauhan@nulltrace.org)
 * @brief Generic vm related code.
 */
#include <arch_guest_helper.h>
#include <cpu_features.h>
#include <cpu_mmu.h>
#include <cpu_page_table_helper.h>
#include <cpu_vm.h>
#include <libs/stringlib.h>
#include <vm/svm.h>
#include <vm/svm_intercept.h>
#include <vm/vmx.h>
#include <vm/vmx_intercept.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <x86_debug_log.h>

DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(x86_vm_helper, X86_DEBUG_LOG_LVL_INFO);

/**
 * @brief 为虚拟 CPU 分配并清零一张拦截表，返回其物理地址
 *
 * 按 size 折算页数调用 vmm_host_alloc_pages 分配普通内存，再将虚拟地址
 * 换算为物理地址并把表内容清零，虚拟地址经输出参数写回。
 *
 * @param size 拦截表的字节大小
 * @param table_vaddr 输出参数，成功时写入分配得到的虚拟地址
 * @return 成功返回拦截表物理地址；物理地址换算失败时返回 0
 */
physical_addr_t cpu_create_vcpu_intercept_table(size_t size, virtual_addr_t *table_vaddr)
{
    physical_addr_t phys = 0;

    virtual_addr_t vaddr = vmm_host_alloc_pages(VMM_SIZE_TO_PAGE(size), VMM_MEMORY_FLAGS_NORMAL);

    if (vmm_host_virtualAddr_to_physicalAddr(vaddr, &phys) != VMM_OK) {
        return 0;
    }

    memset((void *)vaddr, 0x00, size);

    *table_vaddr = vaddr;

    return phys;
}

/**
 * @brief 释放虚拟 CPU 的拦截表所占页面
 *
 * @param vaddr 拦截表的虚拟地址
 * @param size 拦截表的字节大小，按页折算后交给 vmm_host_free_pages
 * @return 返回 vmm_host_free_pages 的执行结果（成功为 VMM_OK）
 */
int cpu_free_vcpu_intercept_table(virtual_addr_t vaddr, size_t size)
{
    return vmm_host_free_pages(vaddr, VMM_SIZE_TO_PAGE(size));
}

/**
 * @brief 按 flags 指定的位关闭 SVM VMCB 中的相应拦截
 *
 * USER_ITC_TASKSWITCH 清除 CR3 写拦截；USER_ITC_SWINT 与 USER_ITC_SYSCALL
 * 均清除 general1_intercepts 的 INTRCPT_INTN 位；USER_ITC_IRET 清除
 * INTRCPT_IRET 位；USER_SINGLE_STEPPING 清除虚拟标志中的 TF 位并取消
 * 调试异常（INTRCPT_EXC_DB）拦截。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vmcb
 * @param flags USER_ITC_* 与 USER_SINGLE_STEPPING 标志位的组合
 */
void cpu_disable_vcpu_intercept(struct vcpu_hw_context *context, int flags)
{
    /* disable taskswitch interception */
    if (flags & USER_ITC_TASKSWITCH) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Disable taskswitch interception\n");
        context->vmcb->cr_intercepts &= ~INTRCPT_WRITE_CR3;
    }

    if (flags & USER_ITC_SWINT) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Disable software interrupt interception\n");
        context->vmcb->general1_intercepts &= ~INTRCPT_INTN;
    }

    if (flags & USER_ITC_IRET) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Enable software interrupt interception\n");
        context->vmcb->general1_intercepts &= ~INTRCPT_IRET;
    }

    if (flags & USER_ITC_SYSCALL) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Disable syscall interception\n");
        context->vmcb->general1_intercepts &= ~INTRCPT_INTN;
    }

    /* disable single stepping */
    if (flags & USER_SINGLE_STEPPING) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Disable single stepping\n");
        context->vmcb->rflags &= ~X86_EFLAGS_TF;
        context->vmcb->exception_intercepts &= ~INTRCPT_EXC_DB;
    }
}

/**
 * @brief 按 flags 指定的位开启 SVM VMCB 中的相应拦截
 *
 * USER_ITC_TASKSWITCH 设置 CR3 写拦截（INTRCPT_WRITE_CR3）；
 * USER_ITC_SWINT 与 USER_ITC_IRET 分别设置 general1_intercepts 的
 * INTRCPT_INTN 与 INTRCPT_IRET 位；其余标志位当前被忽略。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vmcb
 * @param flags USER_ITC_* 标志位的组合
 */
void cpu_enable_vcpu_intercept(struct vcpu_hw_context *context, int flags)
{
    /* enable taskswitch interception */
    if (flags & USER_ITC_TASKSWITCH) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Enable taskswitch interception\n");
        context->vmcb->cr_intercepts |= INTRCPT_WRITE_CR3;
    }

    /* enable software interrupt interception */
    if (flags & USER_ITC_SWINT) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Enable software interrupt interception\n");
        context->vmcb->general1_intercepts |= INTRCPT_INTN;
    }

    if (flags & USER_ITC_IRET) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_INFO, "Enable software interrupt interception\n");
        context->vmcb->general1_intercepts |= INTRCPT_IRET;
    }
}

/**
 * @brief 开启客户机对某个 I/O 端口的访问拦截
 *
 * 在 I/O 拦截位图中把该端口对应的比特置 1：以 ioport >> 3 定位字节，
 * 以 ioport & 0x7 定位字节内的位。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 io_table_virt
 * @param ioport 需要拦截的 I/O 端口号
 */
void enable_ioport_intercept(struct vcpu_hw_context *context, uint32_t ioport)
{
    uint32_t byte_offset = ioport >> 3;
    uint8_t  port_offset = ioport & 0x7;

    uint8_t *iop_base    = (uint8_t *)(context->icept_table.io_table_virt + byte_offset);
    *iop_base |= (0x1 << port_offset);
}

/**
 * @brief 关闭客户机对某个 I/O 端口的访问拦截
 *
 * 清除 enable_ioport_intercept() 所设置的同一比特，使该端口的访问不再
 * 触发陷入。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 io_table_virt
 * @param ioport 需要放开拦截的 I/O 端口号
 */
void disable_ioport_intercept(struct vcpu_hw_context *context, uint32_t ioport)
{
    uint32_t byte_offset = ioport >> 3;
    uint8_t  port_offset = ioport & 0x7;

    uint8_t *iop_base    = (uint8_t *)context->icept_table.io_table_virt + byte_offset;
    *iop_base &= ~(0x1 << port_offset);
}

/**
 * @brief 初始化虚拟 CPU 的硬件上下文
 *
 * 依次绑定 cpuinfo、从宿主页表控制器分配第二阶段影子页表、分配 32 位
 * 客户机影子页表页池并取出首个页表页、创建 I/O 与 MSR 拦截表，最后按
 * CPU 厂商分别调用 amd_setup_vm_control 或 intel_setup_vm_control 完成
 * VM 控制结构设置；任一步失败则跳转到错误出口回收已分配资源。
 *
 * @param cpuinfo 该虚拟 CPU 所绑定物理 CPU 的信息，提供厂商识别
 * @param context 待初始化的虚拟 CPU 硬件上下文
 * @return 成功返回 VMM_OK；分配或 VM 控制设置失败时释放资源后返回
 *         VMM_ERR_FAIL（厂商未知同样返回失败）
 */
int cpu_init_vcpu_hw_context(struct cpuinfo_x86 *cpuinfo, struct vcpu_hw_context *context)
{
    int ret = VMM_ERR_FAIL;
    int boffs;

    context->cpuinfo    = cpuinfo;

    context->shadow_pgt = mmu_page_table_alloc(&host_page_table_ctl, PAGE_TABLE_STAGE_2);

    if (!context->shadow_pgt) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_DEBUG, "ERROR: Failed to allocate shadow page table for vcpu.\n");
        goto _error;
    }

    context->shadow32_pg_list = (union page32 *)vmm_host_alloc_pages(NR_32BIT_PGLIST_PAGES, VMM_MEMORY_FLAGS_NORMAL);

    if (!context->shadow32_pg_list) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Failed to allocated 32bit/paged real mode shadow table.\n");
        goto _error;
    }

    memset(context->shadow32_pg_list, 0, (NR_32BIT_PGLIST_PAGES * PAGE_SIZE));

    /* Mark all pages in list free */
    bitmap_zero(context->shadow32_pg_map, NR_32BIT_PGLIST_PAGES);
    boffs                 = bitmap_find_free_region(context->shadow32_pg_map, NR_32BIT_PGLIST_PAGES, 0);
    context->shadow32_pgt = context->shadow32_pg_list + boffs;
    memset(context->shadow32_pgt, 0, PAGE_SIZE);
    context->pgmap_free_cache          = boffs + 1;

    context->icept_table.io_table_phys = cpu_create_vcpu_intercept_table(IO_INTCPT_TBL_SZ, &context->icept_table.io_table_virt);

    if (!context->icept_table.io_table_phys) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Failed to create I/O intercept table\n");
        goto _error;
    }

    context->icept_table.msr_table_phys = cpu_create_vcpu_intercept_table(MSR_INTCPT_TBL_SZ, &context->icept_table.msr_table_virt);

    if (!context->icept_table.msr_table_phys) {
        X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Failed to create MSR intercept table for vcpu.\n");
        goto _error;
    }

    switch (cpuinfo->vendor) {
        case x86_VENDOR_AMD:
            if ((ret = amd_setup_vm_control(context)) != VMM_OK) {
                X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Failed to setup VM control.\n");
                goto _error;
            }

            break;

        case x86_VENDOR_INTEL:
            if ((ret = intel_setup_vm_control(context)) != VMM_OK) {
                X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Failed to setup vm control.\n");
                goto _error;
            }

            break;

        default:
            X86_DEBUG_LOG(x86_vm_helper, LVL_ERR, "ERROR: Invalid vendor %d\n", cpuinfo->vendor);
            goto _error;
            break;
    }

    return VMM_OK;

_error:

    if (context->shadow32_pg_list) {
        vmm_host_free_pages((virtual_addr_t)context->shadow32_pg_list, NR_32BIT_PGLIST_PAGES * PAGE_SIZE);
    }

    if (context->shadow_pgt) {
        mmu_page_table_free(&host_page_table_ctl, context->shadow_pgt);
    }

    if (context->icept_table.io_table_virt) {
        cpu_free_vcpu_intercept_table(context->icept_table.io_table_virt, IO_INTCPT_TBL_SZ);
    }

    if (context->icept_table.msr_table_virt) {
        cpu_free_vcpu_intercept_table(context->icept_table.msr_table_virt, MSR_INTCPT_TBL_SZ);
    }

    /* FIXME: VM: Free nested page table pages. */
    return VMM_ERR_FAIL;
}

/*
 * Identify the CPU and enable the VM feature on it.
 * Only AMD processors are supported right now.
 */
/**
 * @brief 在当前物理 CPU 上识别厂商并使能虚拟化扩展
 *
 * AMD 厂商调用 amd_init 初始化 SVM，Intel 厂商调用 intel_init 初始化
 * VMX；厂商未知时直接触发 vmm_panic。
 *
 * @param cpuinfo 当前物理 CPU 的信息，提供厂商字段
 * @return 返回对应厂商初始化函数的执行结果；初始化失败时为相应错误码
 */
int cpu_enable_vm_extensions(struct cpuinfo_x86 *cpuinfo)
{
    int ret = VMM_ERR_FAIL;
    ;

    switch (cpuinfo->vendor) {
        case x86_VENDOR_AMD:
            X86_DEBUG_LOG(x86_vm_helper, LVL_VERBOSE, "Initializing SVM on AMD.\n");
            ret = amd_init(cpuinfo);
            break;

        case x86_VENDOR_INTEL:
            X86_DEBUG_LOG(x86_vm_helper, LVL_VERBOSE, "Initializing VMX on Intel.\n");
            ret = intel_init(cpuinfo);
            break;

        case x86_VENDOR_UNKNOWN:
        default:
            vmm_panic("Unknown CPU vendor: %d\n", cpuinfo->vendor);
            break;
    }

    return ret;
}

/**
 * @brief 虚拟 CPU 生命周期入口：进入无限循环反复运行客户机
 *
 * 死循环中调用 context->vcpu_run 执行一次客户机运行（含 VM 陷入处理），
 * 返回后继续下一轮，函数不会返回。
 *
 * @param context 目标虚拟 CPU 的硬件上下文，提供 vcpu_run 回调
 */
void cpu_boot_vcpu(struct vcpu_hw_context *context)
{
    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (;;) {
        context->vcpu_run(context);
    }
}
