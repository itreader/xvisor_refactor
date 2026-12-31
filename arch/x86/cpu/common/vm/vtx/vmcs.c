/**
 * Copyright (c) 2004, Intel Corporation.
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
 * @file intel_vmcs.c
 * @author Himanshu Chauhan
 * @brief Intel VMCS setup functions.
 * Largely derived from Intel code available online.
 */

#include <control_reg_access.h>
#include <cpu_features.h>
#include <cpu_interrupts.h>
#include <libs/bitops.h>
#include <libs/stringlib.h>
#include <processor_flags.h>
#include <vm/ept.h>
#include <vm/vmcs.h>
#include <vm/vmx.h>
#include <vmm_compiler.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_host_address_space.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <vmm_types.h>
#include <x86_debug_log.h>

DEFINE_X86_DEBUG_LOG_SUBSYS_LEVEL(vmcs, X86_DEBUG_LOG_LVL_INFO);

#define BYTES_PER_LONG (BITS_PER_LONG / 8)

static int __unused __read_mostly opt_vpid_enabled               = 1;
static int __unused __read_mostly opt_unrestricted_guest_enabled = 1;

/*
 * These two parameters are used to config the controls for Pause-Loop Exiting:
 * ple_gap:    upper bound on the amount of time between two successive
 *             executions of PAUSE in a loop.
 * ple_window: upper bound on the amount of time a guest is allowed to execute
 *         in a PAUSE loop.
 * Time is measured based on a counter that runs at the same rate as the TSC,
 * refer SDM volume 3b section 21.6.13 & 22.1.3.
 */
static uint32_t __unused __read_mostly ple_gap                   = 41;
static uint32_t __unused __read_mostly ple_window                = 4096;

static uint32_t vmx_basic_msr_low  __read_mostly;
static uint32_t vmx_basic_msr_high __read_mostly;
static uint32_t vmx_misc_msr_low   __read_mostly;
static uint32_t vmx_misc_msr_high  __read_mostly;

/* Dynamic (run-time adjusted) execution control flags. */
uint32_t vmx_pin_based_exec_control  __read_mostly;
uint32_t vmx_pin_based_exec_default1 __read_mostly;
uint32_t vmx_pin_based_exec_default0 __read_mostly;

uint32_t vmx_cpu_based_exec_control  __read_mostly;
uint32_t vmx_cpu_based_exec_default1 __read_mostly;
uint32_t vmx_cpu_based_exec_default0 __read_mostly;

uint32_t vmx_secondary_exec_control  __read_mostly;
uint32_t vmx_secondary_exec_default1 __read_mostly;
uint32_t vmx_secondary_exec_default0 __read_mostly;

uint32_t vmx_vmexit_control  __read_mostly;
uint32_t vmx_vmexit_default1 __read_mostly;
uint32_t vmx_vmexit_default0 __read_mostly;

uint32_t vmx_vmentry_control  __read_mostly;
uint32_t vmx_vmentry_default1 __read_mostly;
uint32_t vmx_vmentry_default0 __read_mostly;
uint32_t cpu_has_vmx_ept_2mb  __read_mostly;

uint64_t vmx_ept_vpid_cap               __read_mostly;
uint32_t vmx_on_size                    __read_mostly;
uint8_t cpu_has_vmx_ins_outs_instr_info __read_mostly;
uint32_t vmxon_region_size              __read_mostly;
uint32_t vmxon_region_nr_pages          __read_mostly;

uint32_t vmcs_revision_id __read_mostly;

/**
 * @brief 打印当前处理器 VMX 支持的进阶特性
 *
 * @details 逐项检查 APIC 访问虚拟化、APIC TPR 影子、EPT、VPID、虚拟 NMI、
 *          MSR 直接访问位图与不受限客户机等能力标志并打印；
 *          一个都没有时打印 none，支持 2MB 大页时额外提示 EPT 能力。
 */
static void __init vmx_display_features(void)
{
    int printed = 0;

    vmm_printf("VMX: Supported advanced features:\n");

#define P(p, s)                                                                                                                                      \
    if (p) {                                                                                                                                         \
        vmm_printf(" - %s\n", s);                                                                                                                    \
        printed = 1;                                                                                                                                 \
    }
    P(cpu_has_vmx_virtualize_apic_accesses, "APIC MMIO access virtualisation");
    P(cpu_has_vmx_tpr_shadow, "APIC TPR shadow");
    P(cpu_has_vmx_ept, "Extended Page Tables (EPT)");
    P(cpu_has_vmx_vpid, "Virtual-Processor Identifiers (VPID)");
    P(cpu_has_vmx_vnmi, "Virtual NMI");
    P(cpu_has_vmx_msr_bitmap, "MSR direct-access bitmap");
    P(cpu_has_vmx_unrestricted_guest, "Unrestricted Guest");
#undef P

    if (!printed) {
        vmm_printf(" - none\n");
    }

    if (cpu_has_vmx_ept_2mb) {
        vmm_printf("EPT supports 2MB super page.\n");
    }
}

/* VMX copabilities detection */
/**
 * @brief 探测 VMX 能力并初始化各控制字段的默认允许位
 *
 * @details 读 MSR_IA32_VMX_BASIC 与 MSR_IA32_VMX_MISC：要求支持 unrestricted
 *          guest，否则 panic；保存 VMCS revision id 并按 BASIC 高位计算 VMXON
 *          区域页数。随后依据 BASIC 的 bit55 选择 TRUE 系列或普通控制 MSR，
 *          分别读出引脚级、处理器级、VM-Exit、VM-Entry 控制的 default0/default1；
 *          二级控制可用时读取其允许位，并在 EPT/VPID 存在时读取
 *          MSR_IA32_VMX_EPT_VPID_CAP。首次调用时用 default1 初始化各控制字并
 *          打印支持的特性。
 */
void vmx_detect_capability(void)
{
    cpu_read_msr32(MSR_IA32_VMX_BASIC, &vmx_basic_msr_high, &vmx_basic_msr_low);

    cpu_read_msr32(MSR_IA32_VMX_MISC, &vmx_misc_msr_high, &vmx_misc_msr_low);

    if (!(vmx_misc_msr_low & (0x1UL << 5))) {
        vmm_panic("CPU doesn't supports the mandated unrestricted guest mode!\n");
    }

    /* save the revision_id */
    vmcs_revision_id = vmx_basic_msr_low;

    X86_DEBUG_LOG(vmcs, LVL_VERBOSE, "%s: Basic MSR: 0x%lx\n", __func__, cpu_read_msr(MSR_IA32_VMX_BASIC));
    X86_DEBUG_LOG(vmcs, LVL_VERBOSE, "%s: Basic low: 0x%x\n", __func__, vmx_basic_msr_low);

    vmxon_region_size = VMM_ROUNDUP2_PAGE_SIZE(vmx_basic_msr_high & 0x1ffful);
    X86_DEBUG_LOG(vmcs, LVL_VERBOSE, "%s: VMXON Region Size: 0x%x\n", __func__, vmxon_region_size);

    vmxon_region_nr_pages = VMM_SIZE_TO_PAGE(vmxon_region_size);

    /* Determine the default1 and default0 for control msrs
     *
     * Intel IA-32 manual 3B Appendix G.3
     *
     * bit == 0 in msr high word ==> must be zero (default0, allowed1)
     * bit == 1 in msr low word ==> must be one (default1, allowed0)
     *
     */
    if (!(vmx_basic_msr_high & (1u << 23))) {
        /* PIN BASED CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_PINBASED_CTLS, &vmx_pin_based_exec_default1, &vmx_pin_based_exec_default0);

        /* PROCESSOR(CPU) BASED CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_PROCBASED_CTLS, &vmx_cpu_based_exec_default1, &vmx_cpu_based_exec_default0);

        /* VMEXIT CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_EXIT_CTLS, &vmx_vmexit_default1, &vmx_vmexit_default0);

        /* VMENTRY CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_ENTRY_CTLS, &vmx_vmentry_default1, &vmx_vmentry_default0);
    } else { /* if the 55 bit is 1 */
        /* PIN BASED CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_TRUE_PINBASED_CTLS, &vmx_pin_based_exec_default1, &vmx_pin_based_exec_default0);

        /* PROCESSOR(CPU) BASED CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_TRUE_PROCBASED_CTLS, &vmx_cpu_based_exec_default1, &vmx_cpu_based_exec_default0);

        /* VMEXIT CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_TRUE_EXIT_CTLS, &vmx_vmexit_default1, &vmx_vmexit_default0);

        /* VMENTRY CONTROL */
        cpu_read_msr32(MSR_IA32_VMX_TRUE_ENTRY_CTLS, &vmx_vmentry_default1, &vmx_vmentry_default0);
    }

    /* detect EPT and VPID capability */
    if (vmx_cpu_based_exec_default1 & CPU_BASED_ACTIVATE_SECONDARY_CONTROLS) {
        cpu_read_msr32(MSR_IA32_VMX_PROCBASED_CTLS2, &vmx_secondary_exec_default1, &vmx_secondary_exec_default0);

        /* The IA32_VMX_EPT_VPID_CAP MSR exists only when EPT or VPID available */
        if (vmx_secondary_exec_default1 & (SECONDARY_EXEC_ENABLE_EPT | SECONDARY_EXEC_ENABLE_VPID)) {
            vmx_ept_vpid_cap = cpu_read_msr(MSR_IA32_VMX_EPT_VPID_CAP);
        } else {
            vmx_ept_vpid_cap = 0;
        }
    }

    if (!vmx_pin_based_exec_control) {
        /* First time through. */
        vmcs_revision_id           = vmx_basic_msr_low;
        vmx_pin_based_exec_control = vmx_pin_based_exec_default1;
        vmx_cpu_based_exec_control = vmx_cpu_based_exec_default1;
        vmx_secondary_exec_control &= vmx_secondary_exec_default0;
        vmx_secondary_exec_control &= vmx_secondary_exec_default1;
        vmx_secondary_exec_control |= vmx_secondary_exec_default1;
        vmx_vmexit_control              = vmx_vmexit_default1;
        vmx_vmentry_control             = vmx_vmentry_default1;
        cpu_has_vmx_ins_outs_instr_info = !!(vmx_basic_msr_high & (1U << 22));
        vmx_display_features();
    }
}

/**
 * @brief 分配一页内存并清零，作为 VMCS 使用
 *
 * @return 返回新分配 VMCS 的宿主虚拟地址指针
 *
 * @note 分配结果未做空指针校验即用于清零，调用方需自行确认返回值有效性
 */
struct vmcs *alloc_vmcs(void)
{
    struct vmcs *vmcs;

    vmcs = (struct vmcs *)vmm_host_alloc_pages(
        1, /* number of pages */
        VMM_MEMORY_FLAGS_IO);

    memset((char *)vmcs, 0, (1 * PAGE_SIZE));

    return vmcs;
}

/**
 * @brief 分配并清零 VMXON 区域
 *
 * @details 按 vmx_detect_capability 得到的 vmxon_region_nr_pages 页数分配宿主内存，
 *          分配成功后整体清零。
 *
 * @return 成功返回 VMXON 区域的虚拟地址指针，内存分配失败返回 NULL
 */
void *alloc_vmx_on_region(void)
{
    void *vmcs;

    vmcs = (void *)vmm_host_alloc_pages(
        vmxon_region_nr_pages, /* number of pages */
        VMM_MEMORY_FLAGS_IO);

    if (!vmcs) {
        return NULL;
    }

    memset((char *)vmcs, 0, (vmxon_region_nr_pages * PAGE_SIZE));

    return vmcs;
}

/**
 * @brief 获取本逻辑处理器上处于 current 状态的 VMCS
 *
 * @details 用 VMPTRST 读出当前 VMCS 的物理地址，再把物理地址映射为宿主虚拟地址；
 *          物理地址为 0 或全 1 表示本逻辑处理器上没有当前 VMCS。
 *
 * @param[out] phys 输出参数，非空时回填当前 VMCS 的物理地址，可传 NULL
 *
 * @return 成功返回当前 VMCS 的虚拟地址指针；无当前 VMCS 或物理地址无法映射时返回 NULL
 */
struct vmcs *current_vmcs(physical_addr_t *phys)
{
    physical_addr_t vmcs_phys = 0;
    virtual_addr_t  vmcs_virt = 0;

    vmcs_phys                 = __vmptrst();

    /* There is not current VMCS */
    if (!vmcs_phys || vmcs_phys == 0xFFFFFFFFFFFFFFFFULL) {
        X86_DEBUG_LOG(
            vmcs, LVL_ERR,
            "%s: There is not active(current) VMCS on this "
            "logical processor.\n",
            __func__);
        return NULL;
    }

    if (vmm_host_physicalAddr_to_virtualAddr(vmcs_phys, &vmcs_virt) != VMM_OK) {
        X86_DEBUG_LOG(vmcs, LVL_ERR, "%s: Could not find virtual address for current VMCS\n", __func__);
        return NULL;
    }

    if (phys) {
        *phys = vmcs_phys;
    }

    return (struct vmcs *)(vmcs_virt);
}

/**
 * @brief 校验 VMX_BASIC 约束后创建一块 VMCS
 *
 * @details 依次检查 VMCS 大小不超过 4KB、VMX_BASIC_MSR[48] 为 0（64 位处理器要求）、
 *          VMCS 访问的内存类型为 Write-Back，全部通过后才分配一页并写入修订标识。
 *
 * @return 成功返回已填充 revision_id 的 VMCS 指针，任一校验不通过返回 NULL
 */
struct vmcs *create_vmcs(void)
{
    /* verify settings */

    /* IA-32 SDM Vol 3B: VMCS size is never greater than 4kB. */
    if ((vmx_basic_msr_high & 0x1fff) > PAGE_SIZE) {
        X86_DEBUG_LOG(vmcs, LVL_ERR, "VMCS size larger than 4K\n");
        return NULL;
    }

    /* IA-32 SDM Vol 3B: 64-bit CPUs always have VMX_BASIC_MSR[48]==0. */
    if (vmx_basic_msr_high & (1u << 16)) {
        X86_DEBUG_LOG(vmcs, LVL_ERR, "VMX_BASIC_MSR[48] = 1\n");
        return NULL;
    }

    /* Require Write-Back (WB) memory type for VMCS accesses. */
    if (((vmx_basic_msr_high >> 18) & 15) != 6) {
        X86_DEBUG_LOG(vmcs, LVL_ERR, "Write-back memory required for VMCS\n");
        return NULL;
    }

    /* Alloc a page for vmcs */
    struct vmcs *vmcs = alloc_vmcs();

    vmcs->revision_id = vmcs_revision_id;

    return vmcs;
}

/**
 * @brief 初始化 VMCS 的宿主状态区
 *
 * @details 把宿主 CR0/CR3/CR4、CS（VMM_CODE_SEG_SEL）与 TR（VMM_TSS_SEG_SEL）
 *          等段选择子（DS/ES/FS/GS/SS 置 0）、FS/GS/TR 基址、由 sgdt/sidt 读到的
 *          GDTR/IDTR 基址、SYSENTER 的 CS/EIP/ESP、PAT 以及 EFER（LMA|LME）
 *          写入当前 VMCS，保证 VM Exit 后能回到长模式宿主环境。
 */
static void vmcs_init_host_env(void)
{
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) xdt;

    /* Host control registers. */
    __vmwrite(HOST_CR0, read_cr0());
    __vmwrite(HOST_CR3, read_cr3());
    __vmwrite(HOST_CR4, read_cr4());

    /* Host data selectors. */
    __vmwrite(HOST_CS_SELECTOR, (uint16_t)VMM_CODE_SEG_SEL);
    __vmwrite(HOST_SS_SELECTOR, 0);
    __vmwrite(HOST_DS_SELECTOR, 0);
    __vmwrite(HOST_ES_SELECTOR, 0);
    __vmwrite(HOST_FS_SELECTOR, 0);
    __vmwrite(HOST_GS_SELECTOR, 0);
    __vmwrite(HOST_TR_SELECTOR, (uint16_t)VMM_TSS_SEG_SEL);

    __vmwrite(HOST_FS_BASE, 0);
    __vmwrite(HOST_GS_BASE, read_msr(MSR_GS_BASE));
    __vmwrite(HOST_TR_BASE, 0);

    /* GDT */
    __asm__ __volatile__("sgdt (%0) \n" ::"a"(&xdt) : "memory");
    __vmwrite(HOST_GDTR_BASE, xdt.base);

    vmm_printf("GDT Base: %lx limt: %u\n", xdt.base, xdt.limit);
    /* IDT */
    __asm__ __volatile__("sidt (%0) \n" ::"a"(&xdt) : "memory");
    __vmwrite(HOST_IDTR_BASE, xdt.base);
    vmm_printf("SIDT Base: %lx limt: %u\n", xdt.base, xdt.limit);

    /* Host SYSENTER CS:RIP. */
    __vmwrite(HOST_IA32_SYSENTER_CS, 0);
    __vmwrite(HOST_IA32_SYSENTER_EIP, 0);
    __vmwrite(HOST_IA32_SYSENTER_ESP, 0);
    __vmwrite(HOST_IA32_PAT, read_msr(MSR_IA32_CR_PAT));
    __vmwrite(HOST_IA32_EFER, EFER_LMA | EFER_LME);
}

/**
 * @brief 构造并写入引脚级 VM 执行控制字段
 *
 * @details 先取 default1 & default0 作为必须为 1 的位，再从候选位中挑出允许
 *          配置的项；本实现仅显式打开 PIN_BASED_EXT_INTR_MASK（外部中断引发
 *          VM Exit），其余候选位保持默认，最后写入 PIN_BASED_VM_EXEC_CONTROL。
 */
void set_pin_based_exec_controls(void)
{
    uint32_t pin_controls[] = {
        PIN_BASED_EXT_INTR_MASK, PIN_BASED_NMI_EXITING, PIN_BASED_VIRTUAL_NMIS, PIN_BASED_PREEMPTION_TIMER, PIN_BASED_PROCESS_INTRS};
    uint32_t pin_controls_processed =
        (PIN_BASED_EXT_INTR_MASK | PIN_BASED_NMI_EXITING | PIN_BASED_VIRTUAL_NMIS | PIN_BASED_PREEMPTION_TIMER | PIN_BASED_PROCESS_INTRS);
    uint32_t vmx_pin_based_control = 0;
    uint32_t i                     = 0;
    uint32_t nr_pin_controls       = sizeof(pin_controls) / sizeof(uint32_t);

    /* Set the single settings */
    vmx_pin_based_control |= (vmx_pin_based_exec_default1 & vmx_pin_based_exec_default0);
    pin_controls_processed &= ~(vmx_pin_based_exec_default1 & vmx_pin_based_exec_default0);

    for (i = 0; i < nr_pin_controls; i++) {
        if (!(pin_controls[i] & pin_controls_processed)) {
            /* one of the single settings. Already set
             * in the previous step so skip */
            continue;
        }

        /* controls that allow 0 or 1 settings */
        switch (pin_controls[i]) {
            case PIN_BASED_EXT_INTR_MASK:
                /* we want to support this, set 1 for external
                 * interrupts to cause VM exits */
                vmx_pin_based_control |= PIN_BASED_EXT_INTR_MASK;
                break;

            default:
                break;
        }
    }

    /* Initialize pin based control */
    __vmwrite(PIN_BASED_VM_EXEC_CONTROL, vmx_pin_based_control);
}

/**
 * @brief 构造并写入处理器级（及二级）VM 执行控制字段
 *
 * @details 以 default1 & default0 为基础，对允许 0/1 的候选位打开 HLT、INVLPG、
 *          CR3 读写、CR8 读写、MOV DR、IO 位图、MSR 位图、MONITOR、PAUSE 等
 *          VM Exit。启用 ACTIVATE_SECONDARY_CONTROLS 时构造二级控制字段，要求
 *          EPT、VPID 与 unrestricted guest 均在允许位内（否则 panic），使能这
 *          三项后写 SECONDARY_VM_EXEC_CONTROL；最后写 CPU_BASED_VM_EXEC_CONTROL。
 */
void set_proc_based_exec_controls(void)
{
    uint32_t proc_controls[] = {CPU_BASED_VIRTUAL_INTR_PENDING, CPU_BASED_USE_TSC_OFFSETING, CPU_BASED_HLT_EXITING,
                                CPU_BASED_INVLPG_EXITING,       CPU_BASED_MWAIT_EXITING,     CPU_BASED_RDPMC_EXITING,
                                CPU_BASED_RDTSC_EXITING,        CPU_BASED_CR3_LOAD_EXITING,  CPU_BASED_CR3_STORE_EXITING,
                                CPU_BASED_CR8_LOAD_EXITING,     CPU_BASED_CR8_STORE_EXITING, CPU_BASED_TPR_SHADOW,
                                CPU_BASED_VIRTUAL_NMI_PENDING,  CPU_BASED_MOV_DR_EXITING,    CPU_BASED_UNCOND_IO_EXITING,
                                CPU_BASED_ACTIVATE_IO_BITMAP,   CPU_BASED_MONITOR_TRAP_FLAG, CPU_BASED_ACTIVATE_MSR_BITMAP,
                                CPU_BASED_MONITOR_EXITING,      CPU_BASED_PAUSE_EXITING,     CPU_BASED_ACTIVATE_SECONDARY_CONTROLS};
    uint32_t proc_controls_processed =
        (CPU_BASED_VIRTUAL_INTR_PENDING | CPU_BASED_USE_TSC_OFFSETING | CPU_BASED_HLT_EXITING | CPU_BASED_INVLPG_EXITING | CPU_BASED_MWAIT_EXITING |
         CPU_BASED_RDPMC_EXITING | CPU_BASED_RDTSC_EXITING | CPU_BASED_CR3_LOAD_EXITING | CPU_BASED_CR3_STORE_EXITING | CPU_BASED_CR8_LOAD_EXITING |
         CPU_BASED_CR8_STORE_EXITING | CPU_BASED_TPR_SHADOW | CPU_BASED_VIRTUAL_NMI_PENDING | CPU_BASED_MOV_DR_EXITING | CPU_BASED_UNCOND_IO_EXITING |
         CPU_BASED_ACTIVATE_IO_BITMAP | CPU_BASED_MONITOR_TRAP_FLAG | CPU_BASED_ACTIVATE_MSR_BITMAP | CPU_BASED_MONITOR_EXITING |
         CPU_BASED_PAUSE_EXITING | CPU_BASED_ACTIVATE_SECONDARY_CONTROLS);
    uint32_t vmx_proc_based_control     = 0;
    uint32_t vmx_proc_secondary_control = 0;
    uint32_t i                          = 0;
    uint32_t nr_proc_controls           = sizeof(proc_controls) / sizeof(uint32_t);

    /* Set the single settings */
    vmx_proc_based_control |= (vmx_cpu_based_exec_default1 & vmx_cpu_based_exec_default0);
    proc_controls_processed &= ~(vmx_cpu_based_exec_default1 & vmx_cpu_based_exec_default0);

    for (i = 0; i < nr_proc_controls; i++) {
        if (!(proc_controls[i] & proc_controls_processed)) {
            /* one of the single settings. Already set
             * in the previous step so skip */
            continue;
        }

        /* controls that allow 0 or 1 settings */
        switch (proc_controls[i]) {
            case CPU_BASED_HLT_EXITING:
            case CPU_BASED_INVLPG_EXITING:
            case CPU_BASED_CR3_LOAD_EXITING:
            case CPU_BASED_CR3_STORE_EXITING:
            case CPU_BASED_ACTIVATE_IO_BITMAP:
            case CPU_BASED_ACTIVATE_MSR_BITMAP:
            case CPU_BASED_ACTIVATE_SECONDARY_CONTROLS:
            case CPU_BASED_MONITOR_EXITING:
            case CPU_BASED_PAUSE_EXITING:
                /* we want to support this, set 1 for external
                 * interrupts to cause VM exits */
                vmx_proc_based_control |= proc_controls[i];

                if (proc_controls[i] == CPU_BASED_ACTIVATE_SECONDARY_CONTROLS) {
                    vmx_proc_secondary_control = 0;

                    if (!(SECONDARY_EXEC_ENABLE_EPT & vmx_secondary_exec_control)) {
                        vmm_panic("EPT is not allowed in secondary exec controls\n");
                    } else {
                        vmm_printf("Enabling EPT.\n");
                        vmx_proc_secondary_control |= SECONDARY_EXEC_ENABLE_EPT;
                    }

                    if (!(SECONDARY_EXEC_ENABLE_VPID & vmx_secondary_exec_control)) {
                        vmm_panic("VPID is not allowed in secondary exec controls\n");
                    } else {
                        vmm_printf("Enabling VPID\n");
                        vmx_proc_secondary_control |= SECONDARY_EXEC_ENABLE_VPID;
                    }

                    if (!(SECONDARY_EXEC_UNRESTRICTED_GUEST & vmx_secondary_exec_control)) {
                        vmm_panic("Unrestricted guest is not allowed in seconary exec controls\n");
                    } else {
                        vmm_printf("Enabling unrestricted guest.\n");
                        vmx_proc_secondary_control |= SECONDARY_EXEC_UNRESTRICTED_GUEST;
                    }

                    __vmwrite(SECONDARY_VM_EXEC_CONTROL, vmx_proc_secondary_control);
                }

                break;

            default:
                break;
        }
    }

    /* Initialize proc based control */
    __vmwrite(CPU_BASED_VM_EXEC_CONTROL, vmx_proc_based_control);
}

/**
 * @brief 构造并写入 VM-Entry 执行控制字段
 *
 * @details 以 default1 & default0 为基础，对允许 0/1 的候选位显式置位
 *          VM_ENTRY_LOAD_DEBUG_CONTROLS、清除 VM_ENTRY_DEACT_DUAL_MONITOR，
 *          最后写入 VM_ENTRY_CONTROLS。
 */
void set_vmx_entry_exec_controls(void)
{
    uint32_t entry_controls[] = {
        VM_ENTRY_LOAD_DEBUG_CONTROLS,
        VM_ENTRY_IA32E_MODE,
        VM_ENTRY_SMM,
        VM_ENTRY_DEACT_DUAL_MONITOR,
        VM_ENTRY_LOAD_PERF_GLOBAL_CTRL,
        VM_ENTRY_LOAD_GUEST_PAT,
        VM_ENTRY_LOAD_GUEST_EFER,
        VM_ENTRY_LOAD_GUEST_BNDCFGS,
        VM_ENTRY_CONCEAL_VMX_PT};
    uint32_t entry_controls_processed =
        (VM_ENTRY_LOAD_DEBUG_CONTROLS | VM_ENTRY_IA32E_MODE | VM_ENTRY_SMM | VM_ENTRY_DEACT_DUAL_MONITOR | VM_ENTRY_LOAD_PERF_GLOBAL_CTRL |
         VM_ENTRY_LOAD_GUEST_PAT | VM_ENTRY_LOAD_GUEST_EFER | VM_ENTRY_LOAD_GUEST_BNDCFGS | VM_ENTRY_CONCEAL_VMX_PT);
    uint32_t vmx_entry_control = 0;
    uint32_t i                 = 0;
    uint32_t nr_entry_controls = sizeof(entry_controls) / sizeof(uint32_t);

    /* Set the single settings */
    vmx_entry_control |= (vmx_vmentry_default1 & vmx_vmentry_default0);
    entry_controls_processed &= ~(vmx_vmentry_default1 & vmx_vmentry_default0);

    for (i = 0; i < nr_entry_controls; i++) {
        if (!(entry_controls[i] & entry_controls_processed)) {
            /* one of the single settings. Already set
             * in the previous step so skip */
            continue;
        }

        /* controls that allow 0 or 1 settings */
        switch (entry_controls[i]) {
            case VM_ENTRY_LOAD_DEBUG_CONTROLS:
                vmx_entry_control |= entry_controls[i];
                break;

            case VM_ENTRY_DEACT_DUAL_MONITOR:
                vmx_entry_control &= ~VM_ENTRY_DEACT_DUAL_MONITOR;
                break;

            default:
                break;
        }
    }

    /* Initialize VMEntry control */
    __vmwrite(VM_ENTRY_CONTROLS, vmx_entry_control);
}

/**
 * @brief 构造并写入 VM-Exit 执行控制字段
 *
 * @details 以 default1 & default0 为基础，对允许 0/1 的候选位置位 IA-32e 模式、
 *          保存/加载客户机与宿主 PAT/EFER、退出时应答中断等选项，最后写入
 *          VM_EXIT_CONTROLS。
 */
void set_vmx_exit_exec_controls(void)
{
    uint32_t exit_controls[] = {VM_EXIT_SAVE_DBG_CTRL,      VM_EXIT_IA32E_MODE,    VM_EXIT_LOAD_PERF_GLOBAL_CTRL, VM_EXIT_ACK_INTR_ON_EXIT,
                                VM_EXIT_SAVE_GUEST_PAT,     VM_EXIT_LOAD_HOST_PAT, VM_EXIT_SAVE_GUEST_EFER,       VM_EXIT_LOAD_HOST_EFER,
                                VM_EXIT_SAVE_PREEMPT_TIMER, VM_EXIT_CLEAR_BNDCFGS, VM_EXIT_CONCEAL_VMX_PT};
    uint32_t exit_controls_processed =
        (VM_EXIT_SAVE_DBG_CTRL | VM_EXIT_IA32E_MODE | VM_EXIT_LOAD_PERF_GLOBAL_CTRL | VM_EXIT_ACK_INTR_ON_EXIT | VM_EXIT_SAVE_GUEST_PAT |
         VM_EXIT_LOAD_HOST_PAT | VM_EXIT_SAVE_GUEST_EFER | VM_EXIT_LOAD_HOST_EFER | VM_EXIT_SAVE_PREEMPT_TIMER | VM_EXIT_CLEAR_BNDCFGS |
         VM_EXIT_CONCEAL_VMX_PT);
    uint32_t vmx_exit_control = 0;
    uint32_t i                = 0;
    uint32_t nr_exit_controls = sizeof(exit_controls) / sizeof(uint32_t);

    /* Set the single settings */
    vmx_exit_control |= (vmx_vmexit_default1 & vmx_vmexit_default0);
    exit_controls_processed &= ~(vmx_vmexit_default1 & vmx_vmexit_default0);

    for (i = 0; i < nr_exit_controls; i++) {
        if (!(exit_controls[i] & exit_controls_processed)) {
            /* one of the single settings. Already set
             * in the previous step so skip */
            continue;
        }

        /* controls that allow 0 or 1 settings */
        switch (exit_controls[i]) {
            case VM_EXIT_IA32E_MODE:
            case VM_EXIT_SAVE_GUEST_PAT:
            case VM_EXIT_LOAD_HOST_PAT:
            case VM_EXIT_SAVE_GUEST_EFER:
            case VM_EXIT_LOAD_HOST_EFER:
            case VM_EXIT_ACK_INTR_ON_EXIT:
                vmx_exit_control |= exit_controls[i];
                break;

            default:
                break;
        }
    }

    /* Initialize VMEntry control */
    __vmwrite(VM_EXIT_CONTROLS, vmx_exit_control);
}

/**
 * @brief 为虚拟 CPU 设置 VMX 执行控制字段与截获表
 *
 * @details 先写入 pin-based、proc-based（含 secondary）、VM-entry、VM-exit 控制字段，
 *          再分配 IO bitmap A/B（各 4K）与 MSR bitmap（4K）并写入对应 VMCS 字段，
 *          随后建立客户机 EPT、写入 EPT_POINTER 与 VIRTUAL_PROCESSOR_ID，
 *          最后初始化 VMCS 的宿主环境。
 *
 * @param[in,out] context 虚拟 CPU 硬件上下文，提供关联 vCPU，并接收截获表与 EPT 信息
 *
 * @return 全部设置成功返回 VMM_OK；EPT 建立失败时返回 setup_ept 的错误码
 *
 * @note 写入 VIRTUAL_PROCESSOR_ID 前会把 assoc_vcpu->subid 强制置为 1，
 *       因此所有 vCPU 的 VPID 均为 1
 */
int vmx_set_control_params(struct vcpu_hw_context *context)
{
    int      rc      = VMM_OK;
    uint32_t vcpu_id = context->assoc_vcpu->subid = 1;

    set_pin_based_exec_controls();
    set_proc_based_exec_controls();
    set_vmx_entry_exec_controls();
    set_vmx_exit_exec_controls();

    /* A and B - 4K each */
    context->icept_table.io_table_phys = cpu_create_vcpu_intercept_table(VMM_SIZE_TO_PAGE(8 << 10), &context->icept_table.io_table_virt);

    __vmwrite(IO_BITMAP_A, context->icept_table.io_table_phys);
    __vmwrite(IO_BITMAP_B, context->icept_table.io_table_phys + VMM_PAGE_SIZE);

    context->icept_table.msr_table_phys = cpu_create_vcpu_intercept_table(VMM_SIZE_TO_PAGE(4 << 10), &context->icept_table.msr_table_virt);

    __vmwrite(MSR_BITMAP, context->icept_table.msr_table_phys);

    /* Set up the VCPU's guest extended page tables */
    if ((rc = setup_ept(context)) != VMM_OK) {
        X86_DEBUG_LOG(vmcs, LVL_ERR, "EPT Setup failed with error: %d\n", rc);
        return rc;
    }

    __vmwrite(EPT_POINTER, context->eptp);
    __vmwrite(VIRTUAL_PROCESSOR_ID, vcpu_id);

    /* Initialize host save area */
    vmcs_init_host_env();

    return VMM_OK;
}

struct xgt_desc {
    unsigned short size;
    uint64_t       address;
} __attribute__((packed));

/**
 * @brief 保存宿主栈指针到 VMCS 的 HOST_RSP 字段
 *
 * @details 进入 hypervisor 时 CPU 不会把 SS、RSP、CS、RIP、RFLAGS 等上下文压栈，
 *          这些信息改由 VMCS 宿主字段保存，此处仅记录当前宿主 RSP。
 *
 * @param context 虚拟 CPU 硬件上下文（当前实现中未使用该参数）
 */
void vmx_save_host_state(struct vcpu_hw_context *context)
{
    uint64_t rsp;

    /*
     * Skip end of cpu_user_regs when entering the hypervisor because the
     * CPU does not save context onto the stack. SS,RSP,CS,RIP,RFLAGS,etc
     * all get saved into the VMCS instead.
     */
    __asm__ __volatile__("movq %%rsp, %0 \n\t" : "=r"(rsp));
    __vmwrite(HOST_RSP, rsp);
}

/**
 * @brief 关闭指定 MSR 的读写截获，使客户机可直接访问该 MSR
 *
 * @details 在虚拟 CPU 的 MSR bitmap 中清除对应位：低段范围清 read-low/write-low，
 *          0xc0000000-0xc0001fff 范围取低 13 位后清 read-high/write-high。
 *          MSR bitmap 尚未分配时直接返回，其它范围的 MSR 不做处理。
 *
 * @param[in] context 虚拟 CPU 硬件上下文，提供 MSR bitmap 的虚拟地址
 * @param[in] msr     待放开截获的 MSR 编号
 */
void vmx_disable_intercept_for_msr(struct vcpu_hw_context *context, uint32_t msr)
{
    uint64_t *msr_bitmap = (uint64_t *)context->icept_table.msr_table_virt;

    /* VMX MSR bitmap supported? */
    if (msr_bitmap == NULL) {
        return;
    }

    /*
     * See Intel PRM Vol. 3, 20.6.9 (MSR-Bitmap Address). Early manuals
     * have the write-low and read-high bitmap offsets the wrong way round.
     * We can control MSRs 0x00000000-0x00001fff and 0xc0000000-0xc0001fff.
     */
    if (msr <= 0x1fff) {
        clear_bit(msr, msr_bitmap + 0x000 / BYTES_PER_LONG); /* read-low */
        clear_bit(msr, msr_bitmap + 0x800 / BYTES_PER_LONG); /* write-low */
    } else if ((msr >= 0xc0000000) && (msr <= 0xc0001fff)) {
        msr &= 0x1fff;
        clear_bit(msr, msr_bitmap + 0x400 / BYTES_PER_LONG); /* read-high */
        clear_bit(msr, msr_bitmap + 0xc00 / BYTES_PER_LONG); /* write-high */
    }
}

#define GUEST_CRx_FILTER(x, __value)                                                                                                                 \
    ({                                                                                                                                               \
        uint64_t _v = __value;                                                                                                                       \
        (_v |= vmx_cr##x##_fixed0);                                                                                                                  \
        (_v &= vmx_cr##x##_fixed1);                                                                                                                  \
        (_v);                                                                                                                                        \
    })

#define DB_VECTOR  1
#define NMI_VECTOR 2
#define PF_VECTOR  14
#define AC_VECTOR  17

typedef union {
    struct {
        uint32_t ureserved : 19;
        uint32_t avl       : 1;
        uint32_t res       : 4;
        uint32_t present   : 1;
        uint32_t dpl       : 2;
        uint32_t dtype     : 1;
        uint32_t stype     : 4;
    } bits;

    uint32_t val;
} guest_ar_t;

/**
 * @brief 把 VMCS 的客户机状态置为复位（上电）初始状态
 *
 * @details 按复位语义写入客户机控制寄存器（CR0 经固定位过滤并清除 PE/PG、分页未开启）、
 *          各段寄存器的基址/限长/访问字节/选择子（CS:RIP 指向复位向量 0xFFFF0）、
 *          IDTR/GDTR/LDTR/TR、EFER 与 SYSENTER 字段，同时清零 MSR 截获计数、
 *          CR0/CR4 掩码与影子值等控制字段，异常位图仅置 DB 与 AC 两位，
 *          最后调用 vmcs_dump 打印结果用于确认。
 *
 * @param[in,out] context 虚拟 CPU 硬件上下文，写入客户机 CR0-CR3 的影子值
 *
 * @note 写入 GUEST_CR0 的是经固定位过滤并清除 PE/PG 的值，
 *       而 context->g_cr0 保存的是未过滤的原始值，两者可能不一致
 */
void vmx_set_vm_to_powerup_state(struct vcpu_hw_context *context)
{
    /* Control registers */
    __vmwrite(GUEST_CR0, (GUEST_CRx_FILTER(0, (X86_CR0_ET | X86_CR0_CD | X86_CR0_NW)) & ~(X86_CR0_PE | X86_CR0_PG)));
    __vmwrite(GUEST_CR3, 0);
    __vmwrite(GUEST_CR4, GUEST_CRx_FILTER(4, 0));

    /* Guest segment bases. */
    __vmwrite(GUEST_ES_BASE, 0);
    __vmwrite(GUEST_ES_LIMIT, 0xFFFF);
    __vmwrite(GUEST_ES_AR_BYTES, 0x93);
    __vmwrite(GUEST_ES_SELECTOR, 0);

    __vmwrite(GUEST_SS_BASE, 0);
    __vmwrite(GUEST_SS_LIMIT, 0);
    __vmwrite(GUEST_SS_AR_BYTES, 0x93);
    __vmwrite(GUEST_SS_SELECTOR, 0);

    __vmwrite(GUEST_DS_BASE, 0);
    __vmwrite(GUEST_DS_LIMIT, 0xFFFF);
    __vmwrite(GUEST_DS_AR_BYTES, 0x93);
    __vmwrite(GUEST_DS_SELECTOR, 0);

    __vmwrite(GUEST_FS_BASE, 0);
    __vmwrite(GUEST_FS_LIMIT, 0xFFFF);
    __vmwrite(GUEST_FS_AR_BYTES, 0x93);
    __vmwrite(GUEST_FS_SELECTOR, 0);

    __vmwrite(GUEST_GS_BASE, 0);
    __vmwrite(GUEST_GS_LIMIT, 0xFFFF);
    __vmwrite(GUEST_GS_AR_BYTES, 0x93);
    __vmwrite(GUEST_GS_SELECTOR, 0);

    /*
     * Make the CS.RIP point to 0xFFFF0. The reset vector. The Bios seems
     * to be linked in a fashion that the reset vectors lies at0x3fff0.
     * The guest physical address will be 0xFFFF0 when the first page fault
     * happens in paged real mode. Hence, the the bios is loaded at 0xc0c0000
     * so that 0xc0c0000 + 0x3fff0 becomes 0xc0ffff0 => The host physical
     * for reset vector. Everything else then just falls in place.
     */
    __vmwrite(GUEST_CS_BASE, 0);
    __vmwrite(GUEST_CS_LIMIT, 0xFFFF);
    __vmwrite(GUEST_CS_AR_BYTES, 0x93);
    __vmwrite(GUEST_CS_SELECTOR, 0x0);

    /* Initial state */
    __vmwrite(GUEST_RSP, 0x0);
    __vmwrite(GUEST_RFLAGS, 0x2);
    __vmwrite(GUEST_RIP, 0xFFF0);

    /* Guest IDT. */
    __vmwrite(GUEST_IDTR_BASE, 0);
    __vmwrite(GUEST_IDTR_LIMIT, 0xFFFF);

    /* Guest GDT. */
    __vmwrite(GUEST_GDTR_BASE, 0);
    __vmwrite(GUEST_GDTR_LIMIT, 0xFFFF);

    /* Guest LDT. */
    __vmwrite(GUEST_LDTR_AR_BYTES, 0x82); /* LDT */
    __vmwrite(GUEST_LDTR_SELECTOR, 0);
    __vmwrite(GUEST_LDTR_BASE, 0);
    __vmwrite(GUEST_LDTR_LIMIT, 0xFFFF);

    /* Guest TSS. */
    __vmwrite(GUEST_TR_SELECTOR, 0);
    __vmwrite(GUEST_TR_AR_BYTES, 0x8b); /* 32-bit TSS (busy) */
    __vmwrite(GUEST_TR_BASE, 0);
    __vmwrite(GUEST_TR_LIMIT, 0xFFFF);

    __vmwrite(GUEST_IA32_EFER, 0);
    __vmwrite(GUEST_SYSENTER_CS, 0);
    __vmwrite(GUEST_SYSENTER_EIP, 0);
    __vmwrite(GUEST_SYSENTER_ESP, 0);

    __vmwrite(GUEST_INTERRUPTIBILITY_INFO, 0);
    __vmwrite(GUEST_DR7, 0x00000400);
    __vmwrite(GUEST_IA32_DEBUGCTL, 0);
    __vmwrite(VMCS_LINK_POINTER, ~0UL);

    __vmwrite(EXCEPTION_BITMAP, (1 << DB_VECTOR) | (1 << AC_VECTOR));
    __vmwrite(GUEST_PENDING_DBG_EXCEPTIONS, 0);

    /* MSR intercepts. */
    __vmwrite(VM_EXIT_MSR_LOAD_COUNT, 0);
    __vmwrite(VM_EXIT_MSR_STORE_COUNT, 0);
    __vmwrite(VM_ENTRY_MSR_LOAD_COUNT, 0);

    __vmwrite(VM_ENTRY_INTR_INFO_FIELD, 0);

    __vmwrite(CR0_GUEST_HOST_MASK, 0UL);
    __vmwrite(CR0_READ_SHADOW, 0UL);
    __vmwrite(CR4_GUEST_HOST_MASK, ~0UL);
    __vmwrite(PAGE_FAULT_ERROR_CODE_MASK, 0);
    __vmwrite(PAGE_FAULT_ERROR_CODE_MATCH, 0);
    __vmwrite(CR3_TARGET_COUNT, 0);
    __vmwrite(GUEST_ACTIVITY_STATE, GUEST_ACTIVITY_ACTIVE);
    __vmwrite(GUEST_IA32_PAT, 0);

    context->g_cr0 = (X86_CR0_ET | X86_CR0_CD | X86_CR0_NW);
    context->g_cr1 = context->g_cr2 = context->g_cr3 = 0;

    vmcs_dump(context);
}

/**
 * @brief 从客户机 MSR 保存区读取指定 MSR 的数据
 *
 * @details 遍历 context 中由 VM-exit 存储/VM-entry 加载使用的 MSR 表项，
 *          按表项 index 匹配 MSR 编号。
 *
 * @param[in]  context 虚拟 CPU 硬件上下文，提供 msr_area 与 msr_count
 * @param[in]  msr     待读取的 MSR 编号
 * @param[out] val     输出参数，命中时写入该 MSR 保存的数据
 *
 * @return 命中并读取成功返回 0；MSR 不在保存区中返回 -1（此时 val 未被写入）
 */
int vmx_read_guest_msr(struct vcpu_hw_context *context, uint32_t msr, uint64_t *val)
{
    uint32_t                    i, msr_count = context->msr_count;
    const struct vmx_msr_entry *msr_area = context->msr_area;

    for (i = 0; i < msr_count; i++) {
        if (msr_area[i].index == msr) {
            *val = msr_area[i].data;
            return 0;
        }
    }

    return -1;
}

/**
 * @brief 向客户机 MSR 保存区写入指定 MSR 的数据
 *
 * @details 按表项 index 匹配 MSR 编号，命中后更新其 data 字段。
 *          只修改内存中的 MSR 表项，不直接写硬件 MSR。
 *
 * @param[in] context 虚拟 CPU 硬件上下文，提供 msr_area 与 msr_count
 * @param[in] msr     待写入的 MSR 编号
 * @param[in] val     要保存的 MSR 数据
 *
 * @return 命中并写入成功返回 0；MSR 不在保存区中返回 -1
 */
int vmx_write_guest_msr(struct vcpu_hw_context *context, uint32_t msr, uint64_t val)
{
    uint32_t              i, msr_count = context->msr_count;
    struct vmx_msr_entry *msr_area = context->msr_area;

    for (i = 0; i < msr_count; i++) {
        if (msr_area[i].index == msr) {
            msr_area[i].data = val;
            return 0;
        }
    }

    return -1;
}

/**
 * @brief 把 MSR 加入客户机 MSR 区（VM-exit 存储并 VM-entry 加载）
 *
 * @details 区域尚未分配时先分配一页，并把其地址写入 VM_EXIT_MSR_STORE_ADDR 与
 *          VM_ENTRY_MSR_LOAD_ADDR；随后按 index 查重，未重复则在末尾追加表项，
 *          更新 msr_count 并同步写入 VM_EXIT_MSR_STORE_COUNT 与 VM_ENTRY_MSR_LOAD_COUNT。
 *
 * @param[in,out] context 虚拟 CPU 硬件上下文，提供并更新 msr_area、msr_count
 * @param[in]     msr     待加入的 MSR 编号
 *
 * @return 已存在或新增成功返回 0；MSR 区已满返回 -1；内存分配失败返回 -2
 *
 * @note 新增表项的 data 初值为 0，因此 VM-entry 时会把 0 加载进该 MSR
 */
int vmx_add_guest_msr(struct vcpu_hw_context *context, uint32_t msr)
{
    uint32_t              i, msr_count = context->msr_count;
    struct vmx_msr_entry *msr_area = context->msr_area;

    if (msr_area == NULL) {
        if ((msr_area = (struct vmx_msr_entry *)vmm_host_alloc_pages(1, 1)) == NULL) {
            return -2;
        }

        context->msr_area = msr_area;
        __vmwrite(VM_EXIT_MSR_STORE_ADDR, (uint64_t)msr_area);
        __vmwrite(VM_ENTRY_MSR_LOAD_ADDR, (uint64_t)msr_area);
    }

    for (i = 0; i < msr_count; i++) {
        if (msr_area[i].index == msr) {
            return 0;
        }
    }

    if (msr_count == (PAGE_SIZE / sizeof(struct vmx_msr_entry))) {
        return -1;
    }

    msr_area[msr_count].index = msr;
    msr_area[msr_count].mbz   = 0;
    msr_area[msr_count].data  = 0;
    context->msr_count        = ++msr_count;
    __vmwrite(VM_EXIT_MSR_STORE_COUNT, msr_count);
    __vmwrite(VM_ENTRY_MSR_LOAD_COUNT, msr_count);

    return 0;
}

/**
 * @brief 把 MSR 加入宿主 MSR 加载区（VM-exit 时加载回宿主）
 *
 * @details 加载区尚未分配时先分配一页并写入 VM_EXIT_MSR_LOAD_ADDR；随后按 index 查重，
 *          未重复则追加表项，其 data 取当前宿主 MSR 的值（cpu_read_msr），
 *          更新 host_msr_count 并写入 VM_EXIT_MSR_LOAD_COUNT。
 *
 * @param[in,out] context 虚拟 CPU 硬件上下文，提供并更新 host_msr_area、host_msr_count
 * @param[in]     msr     待加入的 MSR 编号
 *
 * @return 已存在或新增成功返回 0；内存分配失败返回 VMM_ERR_NOMEM；加载区已满返回 -1
 */
int vmx_add_host_load_msr(struct vcpu_hw_context *context, uint32_t msr)
{
    uint32_t              i, msr_count = context->host_msr_count;
    struct vmx_msr_entry *msr_area = context->host_msr_area;

    if (msr_area == NULL) {
        if ((msr_area = (struct vmx_msr_entry *)vmm_host_alloc_pages(1, VMM_MEMORY_FLAGS_IO)) == NULL) {
            return VMM_ERR_NOMEM;
        }

        context->host_msr_area = msr_area;
        __vmwrite(VM_EXIT_MSR_LOAD_ADDR, (uint64_t)msr_area);
    }

    for (i = 0; i < msr_count; i++) {
        if (msr_area[i].index == msr) {
            return 0;
        }
    }

    if (msr_count == (PAGE_SIZE / sizeof(struct vmx_msr_entry))) {
        return -1;
    }

    msr_area[msr_count].index = msr;
    msr_area[msr_count].mbz   = 0;
    msr_area[msr_count].data  = cpu_read_msr(msr);
    context->host_msr_count   = ++msr_count;
    __vmwrite(VM_EXIT_MSR_LOAD_COUNT, msr_count);

    return 0;
}

/**
 * @brief 读取并打印客户机某个段寄存器的选择子、访问字节、限长与基址
 *
 * @details 以 GUEST_ES_* 字段编号为基准，用与传入选择子字段的编号差推算同一寄存器的
 *          其余字段编号，再通过 vmr 读取当前 VMCS 的字段值。
 *
 * @param name     打印时使用的段寄存器名称
 * @param selector 该段寄存器选择子字段的 VMCS 字段编号
 */
static void __unused vmx_dump_sel(char *name, uint32_t selector)
{
    uint32_t sel, attr, limit;
    uint64_t base;
    sel   = vmr(selector);
    attr  = vmr(selector + (GUEST_ES_AR_BYTES - GUEST_ES_SELECTOR));
    limit = vmr(selector + (GUEST_ES_LIMIT - GUEST_ES_SELECTOR));
    base  = vmr(selector + (GUEST_ES_BASE - GUEST_ES_SELECTOR));
    vmm_printf("%s: sel=0x%" PRIx32 ", attr=0x%" PRIx32 ", limit=0x%" PRIx32 ", base=0x%" PRIx64 "\n", name, sel, attr, limit, base);
}

/**
 * @brief 以续行形式打印描述符表寄存器的限长与基址
 *
 * @details 限长直接由传入字段读取，基址字段编号由 GUEST_GDTR_BASE 与
 *          GUEST_GDTR_LIMIT 的字段编号差值推算得到，字段值通过 vmr 读取。
 *
 * @param name 打印时使用的名称（如 GDTR、IDTR）
 * @param lim  该描述符表寄存器限长字段的 VMCS 字段编号
 */
static void __unused vmx_dump_sel2(char *name, uint32_t lim)
{
    uint32_t limit;
    uint64_t base;
    limit = vmr(lim);
    base  = vmr(lim + (GUEST_GDTR_BASE - GUEST_GDTR_LIMIT));
    vmm_printf(
        "%s:                           "
        "limit=0x%" PRIx32 ", base=0x%" PRIx64 "\n",
        name, limit, base);
}

/**
 * @brief 打印当前 VMCS 的客户机状态、宿主状态与控制字段
 *
 * @details 通过 vmr 逐个读取 VMCS 字段并分组输出：客户机侧包含 CR0/CR3/CR4 的实际值、
 *          影子值与宿主机掩码、各段寄存器与描述符表、RSP/RIP/RFLAGS、调试与 PAT、
 *          TSC 偏移、活动状态及 VM-entry/VM-exit 控制；宿主侧包含 RSP/RIP、段选择子、
 *          基址、控制寄存器与 PAT；控制状态侧包含 pin/cpu/secondary 执行控制、
 *          异常位图、进出中断注入信息、VM-exit 原因与限定码、TPR 阈值、EPT 指针与
 *          虚拟处理器 ID，末尾输出各控制 MSR 的 default0/default1 取值。
 *
 * @param context 虚拟 CPU 硬件上下文（当前实现中未使用该参数，
 *                字段读取均针对本逻辑处理器的当前 VMCS）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









void vmcs_dump(struct vcpu_hw_context *context)
{
    uint64_t x;

    vmm_printf("*** Guest State ***\n");
    vmm_printf(
        "CR0: actual=0x%016llx, shadow=0x%016llx, gh_mask=%016llx\n", (uint64_t)vmr(GUEST_CR0), (uint64_t)vmr(CR0_READ_SHADOW),
        (uint64_t)vmr(CR0_GUEST_HOST_MASK));
    vmm_printf(
        "CR4: actual=0x%016llx, shadow=0x%016llx, gh_mask=%016llx\n", (uint64_t)vmr(GUEST_CR4), (uint64_t)vmr(CR4_READ_SHADOW),
        (uint64_t)vmr(CR4_GUEST_HOST_MASK));
    vmm_printf("CR3: actual=0x%016llx, target_count=%d\n", (uint64_t)vmr(GUEST_CR3), (int)vmr(CR3_TARGET_COUNT));
    vmm_printf("     target0=%016llx, target1=%016llx\n", (uint64_t)vmr(CR3_TARGET_VALUE0), (uint64_t)vmr(CR3_TARGET_VALUE1));
    vmm_printf("     target2=%016llx, target3=%016llx\n", (uint64_t)vmr(CR3_TARGET_VALUE2), (uint64_t)vmr(CR3_TARGET_VALUE3));
    vmm_printf("RSP = 0x%016llx, RIP = 0x%016llx\n", (uint64_t)vmr(GUEST_RSP), (uint64_t)vmr(GUEST_RIP));
    vmm_printf("RFLAGS=0x%016llx DR7 = 0x%016llx\n", (uint64_t)vmr(GUEST_RFLAGS), (uint64_t)vmr(GUEST_DR7));
    vmm_printf(
        "Sysenter RSP=%016llx CS:RIP=%04x:%016llx\n", (uint64_t)vmr(GUEST_SYSENTER_ESP), (int)vmr(GUEST_SYSENTER_CS),
        (uint64_t)vmr(GUEST_SYSENTER_EIP));
    vmx_dump_sel("CS", GUEST_CS_SELECTOR);
    vmx_dump_sel("DS", GUEST_DS_SELECTOR);
    vmx_dump_sel("SS", GUEST_SS_SELECTOR);
    vmx_dump_sel("ES", GUEST_ES_SELECTOR);
    vmx_dump_sel("FS", GUEST_FS_SELECTOR);
    vmx_dump_sel("GS", GUEST_GS_SELECTOR);
    vmx_dump_sel2("GDTR", GUEST_GDTR_LIMIT);
    vmx_dump_sel("LDTR", GUEST_LDTR_SELECTOR);
    vmx_dump_sel2("IDTR", GUEST_IDTR_LIMIT);
    vmx_dump_sel("TR", GUEST_TR_SELECTOR);
    vmm_printf("Fixed CR0: Fixed0:%llx Fixed1: %llx\n", (uint64_t)vmx_cr0_fixed0, (uint64_t)vmx_cr0_fixed1);
    vmm_printf("Fixed CR4: Fixed0:%llx Fixed1: %llx\n", (uint64_t)vmx_cr4_fixed0, (uint64_t)vmx_cr4_fixed1);
    vmm_printf("Exit Reason=%08x Exit Qualification=%08x\n", (uint32_t)vmr(VM_EXIT_REASON), (uint32_t)vmr(EXIT_QUALIFICATION));
    vmm_printf("Guest PAT = 0x%08x%08x\n", (uint32_t)vmr(GUEST_IA32_PAT_HIGH), (uint32_t)vmr(GUEST_IA32_PAT));
    x = (uint64_t)vmr(TSC_OFFSET_HIGH) << 32;
    x |= (uint32_t)vmr(TSC_OFFSET);
    vmm_printf("TSC Offset = %016llx\n", x);
    x = (uint64_t)vmr(GUEST_IA32_DEBUGCTL_HIGH) << 32;
    x |= (uint32_t)vmr(GUEST_IA32_DEBUGCTL);
    vmm_printf("DebugCtl=%016llx DebugExceptions=%016llx\n", x, (uint64_t)vmr(GUEST_PENDING_DBG_EXCEPTIONS));
    vmm_printf("Interruptibility=%04x ActivityState=%04x\n", (int)vmr(GUEST_INTERRUPTIBILITY_INFO), (int)vmr(GUEST_ACTIVITY_STATE));
    vmm_printf("VMENTRY Controls: 0x%08x, VMEXIT Controls: 0x%08x\n", (uint32_t)vmr(VM_ENTRY_CONTROLS), (uint32_t)vmr(VM_EXIT_CONTROLS));
    vmm_printf("*** Host State ***\n");
    vmm_printf("RSP = 0x%016llx  RIP = 0x%016llx\n", (uint64_t)vmr(HOST_RSP), (uint64_t)vmr(HOST_RIP));
    vmm_printf(
        "CS=%04x DS=%04x ES=%04x FS=%04x GS=%04x SS=%04x TR=%04x\n", (uint16_t)vmr(HOST_CS_SELECTOR), (uint16_t)vmr(HOST_DS_SELECTOR),
        (uint16_t)vmr(HOST_ES_SELECTOR), (uint16_t)vmr(HOST_FS_SELECTOR), (uint16_t)vmr(HOST_GS_SELECTOR), (uint16_t)vmr(HOST_SS_SELECTOR),
        (uint16_t)vmr(HOST_TR_SELECTOR));
    vmm_printf(
        "FSBase=%016llx GSBase=%016llx TRBase=%016llx\n", (uint64_t)vmr(HOST_FS_BASE), (uint64_t)vmr(HOST_GS_BASE), (uint64_t)vmr(HOST_TR_BASE));
    vmm_printf("GDTBase=%016llx IDTBase=%016llx\n", (uint64_t)vmr(HOST_GDTR_BASE), (uint64_t)vmr(HOST_IDTR_BASE));
    vmm_printf("CR0=%016llx CR3=%016llx CR4=%016llx\n", (uint64_t)vmr(HOST_CR0), (uint64_t)vmr(HOST_CR3), (uint64_t)vmr(HOST_CR4));
    vmm_printf(
        "Sysenter RSP=%016llx CS:RIP=%04x:%016llx\n", (uint64_t)vmr(HOST_IA32_SYSENTER_ESP), (int)vmr(HOST_IA32_SYSENTER_CS),
        (uint64_t)vmr(HOST_IA32_SYSENTER_EIP));
    vmm_printf("Host PAT = 0x%08x%08x\n", (uint32_t)vmr(HOST_IA32_PAT_HIGH), (uint32_t)vmr(HOST_IA32_PAT));

    vmm_printf("*** Control State ***\n");
    vmm_printf(
        "PinBased=%08x CPUBased=%08x SecondaryExec=%08x\n", (uint32_t)vmr(PIN_BASED_VM_EXEC_CONTROL), (uint32_t)vmr(CPU_BASED_VM_EXEC_CONTROL),
        (uint32_t)vmr(SECONDARY_VM_EXEC_CONTROL));
    vmm_printf("EntryControls=%08x ExitControls=%08x\n", (uint32_t)vmr(VM_ENTRY_CONTROLS), (uint32_t)vmr(VM_EXIT_CONTROLS));
    vmm_printf("ExceptionBitmap=%08x\n", (uint32_t)vmr(EXCEPTION_BITMAP));
    vmm_printf(
        "VMEntry: intr_info=%08x errcode=%08x ilen=%08x\n", (uint32_t)vmr(VM_ENTRY_INTR_INFO_FIELD), (uint32_t)vmr(VM_ENTRY_EXCEPTION_ERROR_CODE),
        (uint32_t)vmr(VM_ENTRY_INSTRUCTION_LEN));
    vmm_printf(
        "VMExit: intr_info=%08x errcode=%08x ilen=%08x\n", (uint32_t)vmr(VM_EXIT_INTR_INFO), (uint32_t)vmr(VM_EXIT_INTR_ERROR_CODE),
        (uint32_t)vmr(VM_ENTRY_INSTRUCTION_LEN));
    vmm_printf("        reason=%08x qualification=%08x\n", (uint32_t)vmr(VM_EXIT_REASON), (uint32_t)vmr(EXIT_QUALIFICATION));
    vmm_printf("IDTVectoring: info=%08x errcode=%08x\n", (uint32_t)vmr(IDT_VECTORING_INFO_FIELD), (uint32_t)vmr(IDT_VECTORING_ERROR_CODE));
    vmm_printf("TPR Threshold = 0x%02x\n", (uint32_t)vmr(TPR_THRESHOLD));
    vmm_printf("EPT pointer = 0x%08x%08x\n", (uint32_t)vmr(EPT_POINTER_HIGH), (uint32_t)vmr(EPT_POINTER));
    vmm_printf("Virtual processor ID = 0x%04x\n", (uint32_t)vmr(VIRTUAL_PROCESSOR_ID));

    vmm_printf("*** DEFAULT CONTROL SETTINGS ***\n");
    vmm_printf("pin-based default0: 0x%x default1: 0x%x\n", vmx_pin_based_exec_default0, vmx_pin_based_exec_default1);
    vmm_printf("cpu-based default0: 0x%x default1: 0x%x\n", vmx_cpu_based_exec_default0, vmx_cpu_based_exec_default1);
    vmm_printf("secondary-exec default0: 0x%x default1: 0x%x\n", vmx_secondary_exec_default0, vmx_secondary_exec_default1);
    vmm_printf("vmexit default0: 0x%x default1: 0x%x\n", vmx_vmexit_default0, vmx_vmexit_default1);
    vmm_printf("vmentry default0: 0x%x default1: 0x%x\n", vmx_vmentry_default0, vmx_vmentry_default1);
}
