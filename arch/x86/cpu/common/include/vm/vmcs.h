/**
 * vmcs.h: VMCS related definitions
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
 * @file vmcs.h
 * @brief Intel VMX 的 VMCS 结构、字段编码与执行控制位定义
 *
 * @details 定义 VMCS/VMXON 区域布局、MSR 载入表结构、各类执行控制位
 *          （pin-based、CPU-based、VM-entry、VM-exit、secondary）与
 *          EPT/VPID 能力位，并给出 enum vmcs_field 字段编码表以及
 *          VMCS 创建、装载、字段设置与转储等接口。定义形式取自
 *          Linux/KVM 的 VMX 头文件。
 */

#ifndef __VMCS_H__
#define __VMCS_H__

#include <cpu_vm.h>
#include <vmm_types.h>

/**
 * @brief VMCS 区域头部
 *
 * @details 后跟长度由 IA32_VMX_BASIC 决定的数据区，因此 data 使用零长数组。
 */
struct vmcs {
    uint32_t      revision_id; /**< VMCS 修订标识符，须与 MSR 报告值一致 */
    uint32_t      abort_id;    /**< VM-abort 原因编码 */
    unsigned char data[0]; /* vmcs size is read from MSR */
};

/**
 * @brief VMX 的 MSR 载入/存储表项
 *
 * @details 按 IA32_VMX_BASIC 规定的格式排布，供 VM-entry 载入 MSR 列表
 *          与 VM-exit 存储/载入 MSR 列表使用。
 */
struct vmx_msr_entry {
    uint32_t index;  /**< MSR 编号 */
    uint32_t mbz;    /**< 必须为 0 的保留字段 */
    uint64_t data;   /**< 写入该 MSR 的值，或 VM-exit 时读回的值 */
};

/** @name 宿主 MSR 保存区中各 MSR 的下标
 * @{
 */
enum {
    VMX_INDEX_MSR_LSTAR = 0,           /**< IA32_LSTAR（syscall 入口地址） */
    VMX_INDEX_MSR_STAR,                /**< IA32_STAR（syscall 段选择子对） */
    VMX_INDEX_MSR_SYSCALL_MASK,        /**< IA32_FMASK（syscall 清零的标志位） */

    VMX_MSR_COUNT                      /**< 保存的 MSR 数量 */
};
/** @} */

/** @brief 宿主 syscall 相关 MSR 值的保存区 */
struct vmx_msr_state {
    uint64_t flags;                    /**< 保留的状态标志 */
    uint64_t msrs[VMX_MSR_COUNT];      /**< 按 VMX_INDEX_MSR_* 索引的 MSR 值 */
};

/**
 * @brief VMCS 的软件侧状态位
 *
 * @details 由 vcpu_hw_context::vmcs_state 组合使用，记录该 VMCS 是否已
 *          启动、是否已激活、是否为本逻辑处理器的当前 VMCS。
 */
typedef enum {
    VMCS_STATE_LAUNCHED = (0x1 << 0),  /**< 已执行过 VMLAUNCH，可用 VMRESUME */
    VMCS_STATE_ACTIVE   = (0x1 << 1),  /**< 已 VMPTRLD 装载，处于活跃状态 */
    VMCS_STATE_CURRENT  = (0x1 << 2),  /**< 当前处理器的 current VMCS */
} vmcs_state_t;

/** @name CPU-based（primary）执行控制位
 * @{
 */
#define CPU_BASED_VIRTUAL_INTR_PENDING        0x00000004 /**< 虚拟中断挂起拦截 */
#define CPU_BASED_USE_TSC_OFFSETING           0x00000008 /**< 启用 TSC 偏移 */
#define CPU_BASED_HLT_EXITING                 0x00000080 /**< HLT 触发 VM EXIT */
#define CPU_BASED_INVLPG_EXITING              0x00000200 /**< INVLPG 触发 VM EXIT */
#define CPU_BASED_MWAIT_EXITING               0x00000400 /**< MWAIT 触发 VM EXIT */
#define CPU_BASED_RDPMC_EXITING               0x00000800 /**< RDPMC 触发 VM EXIT */
#define CPU_BASED_RDTSC_EXITING               0x00001000 /**< RDTSC 触发 VM EXIT */
#define CPU_BASED_CR3_LOAD_EXITING            0x00008000 /**< 写 CR3 触发 VM EXIT */
#define CPU_BASED_CR3_STORE_EXITING           0x00010000 /**< 读 CR3 触发 VM EXIT */
#define CPU_BASED_CR8_LOAD_EXITING            0x00080000 /**< 读 CR8 触发 VM EXIT */
#define CPU_BASED_CR8_STORE_EXITING           0x00100000 /**< 写 CR8 触发 VM EXIT */
#define CPU_BASED_TPR_SHADOW                  0x00200000 /**< 启用 TPR 影子 */
#define CPU_BASED_VIRTUAL_NMI_PENDING         0x00400000 /**< 虚拟 NMI 挂起 */
#define CPU_BASED_MOV_DR_EXITING              0x00800000 /**< 访问调试寄存器触发 VM EXIT */
#define CPU_BASED_UNCOND_IO_EXITING           0x01000000 /**< 无条件 I/O 拦截 */
#define CPU_BASED_ACTIVATE_IO_BITMAP          0x02000000 /**< 启用 I/O 拦截位图 */
#define CPU_BASED_MONITOR_TRAP_FLAG           0x08000000 /**< 启用监控陷阱标志 MTF */
#define CPU_BASED_ACTIVATE_MSR_BITMAP         0x10000000 /**< 启用 MSR 拦截位图 */
#define CPU_BASED_MONITOR_EXITING             0x20000000 /**< MONITOR 触发 VM EXIT */
#define CPU_BASED_PAUSE_EXITING               0x40000000 /**< PAUSE 触发 VM EXIT */
#define CPU_BASED_ACTIVATE_SECONDARY_CONTROLS 0x80000000 /**< 启用二级执行控制 */
/** @} */
/** @brief IA32_VMX_PROCBASED_CTLS 允许的一级执行控制位掩码 */
extern uint32_t vmx_cpu_based_exec_control;

/** @name Pin-based 执行控制位
 * @{
 */
#define PIN_BASED_EXT_INTR_MASK    0x00000001 /**< 外部中断触发 VM EXIT */
#define PIN_BASED_NMI_EXITING      0x00000008 /**< NMI 触发 VM EXIT */
#define PIN_BASED_VIRTUAL_NMIS     0x00000020 /**< 启用虚拟 NMI */
#define PIN_BASED_PREEMPTION_TIMER 0x00000040 /**< 启用 VMX 抢占定时器 */
#define PIN_BASED_PROCESS_INTRS    0x00000080 /**< 处理投递式中断（Posted Interrupts） */
/** @} */
/** @brief IA32_VMX_PINBASED_CTLS 允许的引脚级执行控制位掩码 */
extern uint32_t vmx_pin_based_exec_control;

/** @name VM-exit 控制位
 * @{
 */
#define VM_EXIT_SAVE_DBG_CTRL         0x00000004 /**< VM-exit 保存调试控制寄存器 */
#define VM_EXIT_IA32E_MODE            0x00000200 /**< VM-exit 后宿主进入 IA-32e 模式 */
#define VM_EXIT_LOAD_PERF_GLOBAL_CTRL 0x00001000 /**< VM-exit 载入 IA32_PERF_GLOBAL_CTRL */
#define VM_EXIT_ACK_INTR_ON_EXIT      0x00008000 /**< VM-exit 时应答中断 */
#define VM_EXIT_SAVE_GUEST_PAT        0x00040000 /**< VM-exit 保存客户机 PAT */
#define VM_EXIT_LOAD_HOST_PAT         0x00080000 /**< VM-exit 载入宿主 PAT */
#define VM_EXIT_SAVE_GUEST_EFER       0x00100000 /**< VM-exit 保存客户机 EFER */
#define VM_EXIT_LOAD_HOST_EFER        0x00200000 /**< VM-exit 载入宿主 EFER */
#define VM_EXIT_SAVE_PREEMPT_TIMER    0x00400000 /**< VM-exit 保存抢占定时器值 */
#define VM_EXIT_CLEAR_BNDCFGS         0x00800000 /**< VM-exit 清零 IA32_BNDCFGS */
#define VM_EXIT_CONCEAL_VMX_PT        0x01000000 /**< VM-exit 隐藏 VMX 对处理器跟踪的影响 */
/** @} */
/** @brief IA32_VMX_EXIT_CTLS 允许的 VM-exit 控制位掩码 */
extern uint32_t vmx_vmexit_control;

/** @name VM-entry 控制位
 * @{
 */
#define VM_ENTRY_LOAD_DEBUG_CONTROLS   0x00000004 /**< VM-entry 载入调试控制寄存器 */
#define VM_ENTRY_IA32E_MODE            0x00000200 /**< 客户机运行于 IA-32e 模式 */
#define VM_ENTRY_SMM                   0x00000400 /**< 以 SMM 方式进入客户机 */
#define VM_ENTRY_DEACT_DUAL_MONITOR    0x00000800 /**< 进入后退出双监视器处理 */
#define VM_ENTRY_LOAD_PERF_GLOBAL_CTRL 0x00002000 /**< VM-entry 载入 IA32_PERF_GLOBAL_CTRL */
#define VM_ENTRY_LOAD_GUEST_PAT        0x00004000 /**< VM-entry 载入客户机 PAT */
#define VM_ENTRY_LOAD_GUEST_EFER       0x00008000 /**< VM-entry 载入客户机 EFER */
#define VM_ENTRY_LOAD_GUEST_BNDCFGS    0x00010000 /**< VM-entry 载入 IA32_BNDCFGS */
#define VM_ENTRY_CONCEAL_VMX_PT        0x00020000 /**< VM-entry 隐藏 VMX 对处理器跟踪的影响 */
/** @} */
/** @brief IA32_VMX_ENTRY_CTLS 允许的 VM-entry 控制位掩码 */
extern uint32_t vmx_vmentry_control;

/** @name Secondary（二级）执行控制位
 * @{
 */
#define SECONDARY_EXEC_VIRTUALIZE_APIC_ACCESSES 0x00000001 /**< 虚拟化 APIC 访问 */
#define SECONDARY_EXEC_ENABLE_EPT               0x00000002 /**< 启用 EPT */
#define SECONDARY_EXEC_ENABLE_RDTSCP            0x00000008 /**< RDTSCP 触发 VM EXIT */
#define SECONDARY_EXEC_ENABLE_VPID              0x00000020 /**< 启用 VPID */
#define SECONDARY_EXEC_WBINVD_EXITING           0x00000040 /**< WBINVD 触发 VM EXIT */
#define SECONDARY_EXEC_UNRESTRICTED_GUEST       0x00000080 /**< 允许非保护模式客户机 */
#define SECONDARY_EXEC_PAUSE_LOOP_EXITING       0x00000400 /**< 启用 PAUSE 循环退出 */
/** @} */
/** @brief IA32_VMX_PROCBASED_CTLS2 允许的二级执行控制位掩码 */
extern uint32_t vmx_secondary_exec_control;

/** @brief VM-exit 指令信息字段是否报告 INS/OUTS 细节（来自 IA32_VMX_MISC） */
extern uint8_t cpu_has_vmx_ins_outs_instr_info;

/** @name IA32_VMX_EPT_VPID_CAP 中与 EPT 相关的能力位
 * @{
 */
#define VMX_EPT_WALK_LENGTH_4_SUPPORTED                  0x00000040 /**< 支持 4 级 EPT 页表遍历 */
#define VMX_EPT_MEMORY_TYPE_UC                           0x00000100 /**< EPT 支持 UC 内存类型 */
#define VMX_EPT_MEMORY_TYPE_WB                           0x00004000 /**< EPT 支持 WB 内存类型 */
#define VMX_EPT_SUPERPAGE_2MB                            0x00010000 /**< EPT 支持 2MB 大页 */
#define VMX_EPT_SUPERPAGE_1GB                            0x00020000 /**< EPT 支持 1GB 大页 */
#define VMX_EPT_INVEPT_INSTRUCTION                       0x00100000 /**< 支持 INVEPT 指令 */
#define VMX_EPT_INVEPT_SINGLE_CONTEXT                    0x02000000 /**< 支持单上下文 INVEPT */
#define VMX_EPT_INVEPT_ALL_CONTEXT                       0x04000000 /**< 支持全上下文 INVEPT */
/** @} */

/** @name IA32_VMX_EPT_VPID_CAP 中与 VPID 相关的能力位
 * @{
 */
#define VMX_VPID_INVVPID_INSTRUCTION                     0x100000000ULL /**< 支持 INVVPID 指令 */
#define VMX_VPID_INVVPID_INDIVIDUAL_ADDR                 0x10000000000ULL /**< 支持按地址失效 */
#define VMX_VPID_INVVPID_SINGLE_CONTEXT                  0x20000000000ULL /**< 支持单上下文失效 */
#define VMX_VPID_INVVPID_ALL_CONTEXT                     0x40000000000ULL /**< 支持全上下文失效 */
#define VMX_VPID_INVVPID_SINGLE_CONTEXT_RETAINING_GLOBAL 0x80000000000ULL /**< 支持单上下文保留全局项失效 */
/** @} */

/** @name 由能力掩码派生的 VMX 特性判定宏
 * @{
 */
#define cpu_has_wbinvd_exiting                           (vmx_secondary_exec_control & SECONDARY_EXEC_WBINVD_EXITING)
#define cpu_has_vmx_virtualize_apic_accesses             (vmx_secondary_exec_control & SECONDARY_EXEC_VIRTUALIZE_APIC_ACCESSES)
#define cpu_has_vmx_tpr_shadow                           (vmx_cpu_based_exec_control & CPU_BASED_TPR_SHADOW)
#define cpu_has_vmx_vnmi                                 (vmx_pin_based_exec_control & PIN_BASED_VIRTUAL_NMIS)
#define cpu_has_vmx_msr_bitmap                           (vmx_cpu_based_exec_control & CPU_BASED_ACTIVATE_MSR_BITMAP)
#define cpu_has_vmx_secondary_exec_control               (vmx_cpu_based_exec_control & CPU_BASED_ACTIVATE_SECONDARY_CONTROLS)
#define cpu_has_vmx_ept                                  (vmx_secondary_exec_control & SECONDARY_EXEC_ENABLE_EPT)
#define cpu_has_vmx_vpid                                 (vmx_secondary_exec_control & SECONDARY_EXEC_ENABLE_VPID)
#define cpu_has_monitor_trap_flag                        (vmx_cpu_based_exec_control & CPU_BASED_MONITOR_TRAP_FLAG)
#define cpu_has_vmx_pat                                  (vmx_vmentry_control & VM_ENTRY_LOAD_GUEST_PAT)
#define cpu_has_vmx_unrestricted_guest                   (vmx_secondary_exec_control & SECONDARY_EXEC_UNRESTRICTED_GUEST)
#define vmx_unrestricted_guest(v)                        ((v)->arch.hvm_vmx.secondary_exec_control & SECONDARY_EXEC_UNRESTRICTED_GUEST)
#define cpu_has_vmx_ple                                  (vmx_secondary_exec_control & SECONDARY_EXEC_PAUSE_LOOP_EXITING)
/** @} */

/* GUEST_INTERRUPTIBILITY_INFO flags. */
/** @name 客户机可屏蔽性信息标志位
 * @{
 */
#define VMX_INTR_SHADOW_STI                              0x00000001 /**< STI 造成的中断遮蔽 */
#define VMX_INTR_SHADOW_MOV_SS                           0x00000002 /**< MOV SS 造成的中断遮蔽 */
#define VMX_INTR_SHADOW_SMI                              0x00000004 /**< SMM 造成的中断遮蔽 */
#define VMX_INTR_SHADOW_NMI                              0x00000008 /**< NMI 造成的中断遮蔽 */
/** @} */

/* VMCS field encodings. */
/**
 * @brief VMCS 字段编码
 *
 * @details 编码位段含义见 vmcs_auditor.h：低 16 位为字段编号，
 *          11:10 表示字段类型（控制/只读/客户机状态/宿主状态），
 *          14:13 表示字段宽度（16/64/32/自然宽度），奇数编码表示 64 位
 *          字段的高半部分。作为 VMREAD/VMWRITE 的操作数。
 */
enum vmcs_field {
    VIRTUAL_PROCESSOR_ID             = 0x00000000,
    GUEST_ES_SELECTOR                = 0x00000800,
    GUEST_CS_SELECTOR                = 0x00000802,
    GUEST_SS_SELECTOR                = 0x00000804,
    GUEST_DS_SELECTOR                = 0x00000806,
    GUEST_FS_SELECTOR                = 0x00000808,
    GUEST_GS_SELECTOR                = 0x0000080a,
    GUEST_LDTR_SELECTOR              = 0x0000080c,
    GUEST_TR_SELECTOR                = 0x0000080e,
    HOST_ES_SELECTOR                 = 0x00000c00,
    HOST_CS_SELECTOR                 = 0x00000c02,
    HOST_SS_SELECTOR                 = 0x00000c04,
    HOST_DS_SELECTOR                 = 0x00000c06,
    HOST_FS_SELECTOR                 = 0x00000c08,
    HOST_GS_SELECTOR                 = 0x00000c0a,
    HOST_TR_SELECTOR                 = 0x00000c0c,
    IO_BITMAP_A                      = 0x00002000,
    IO_BITMAP_A_HIGH                 = 0x00002001,
    IO_BITMAP_B                      = 0x00002002,
    IO_BITMAP_B_HIGH                 = 0x00002003,
    MSR_BITMAP                       = 0x00002004,
    MSR_BITMAP_HIGH                  = 0x00002005,
    VM_EXIT_MSR_STORE_ADDR           = 0x00002006,
    VM_EXIT_MSR_STORE_ADDR_HIGH      = 0x00002007,
    VM_EXIT_MSR_LOAD_ADDR            = 0x00002008,
    VM_EXIT_MSR_LOAD_ADDR_HIGH       = 0x00002009,
    VM_ENTRY_MSR_LOAD_ADDR           = 0x0000200a,
    VM_ENTRY_MSR_LOAD_ADDR_HIGH      = 0x0000200b,
    TSC_OFFSET                       = 0x00002010,
    TSC_OFFSET_HIGH                  = 0x00002011,
    VIRTUAL_APIC_PAGE_ADDR           = 0x00002012,
    VIRTUAL_APIC_PAGE_ADDR_HIGH      = 0x00002013,
    APIC_ACCESS_ADDR                 = 0x00002014,
    APIC_ACCESS_ADDR_HIGH            = 0x00002015,
    EPT_POINTER                      = 0x0000201a,
    EPT_POINTER_HIGH                 = 0x0000201b,
    GUEST_PHYSICAL_ADDRESS           = 0x00002400,
    GUEST_PHYSICAL_ADDRESS_HIGH      = 0x00002401,
    VMCS_LINK_POINTER                = 0x00002800,
    VMCS_LINK_POINTER_HIGH           = 0x00002801,
    GUEST_IA32_DEBUGCTL              = 0x00002802,
    GUEST_IA32_DEBUGCTL_HIGH         = 0x00002803,
    GUEST_IA32_PAT                   = 0x00002804,
    GUEST_IA32_PAT_HIGH              = 0x00002805,
    GUEST_IA32_EFER                  = 0x00002806,
    GUEST_IA32_EFER_HIGH             = 0x00002807,
    GUEST_IA32_PERF_GLOBAL_CTRL      = 0x00002808,
    GUEST_IA32_PERF_GLOBAL_CTRL_HIGH = 0x00002809,
    GUEST_PDPTR0                     = 0x0000280a,
    GUEST_PDPTR0_HIGH                = 0x0000280b,
    GUEST_PDPTR1                     = 0x0000280c,
    GUEST_PDPTR1_HIGH                = 0x0000280d,
    GUEST_PDPTR2                     = 0x0000280e,
    GUEST_PDPTR2_HIGH                = 0x0000280f,
    GUEST_PDPTR3                     = 0x00002810,
    GUEST_PDPTR3_HIGH                = 0x00002811,
    HOST_IA32_PAT                    = 0x00002c00,
    HOST_IA32_PAT_HIGH               = 0x00002c01,
    HOST_IA32_EFER                   = 0x00002c02,
    HOST_IA32_EFER_HIGH              = 0x00002c03,
    HOST_IA32_PERF_GLOBAL_CTRL       = 0x00002c04,
    HOST_IA32_PERF_GLOBAL_CTRL_HIGH  = 0x00002c05,
    PIN_BASED_VM_EXEC_CONTROL        = 0x00004000,
    CPU_BASED_VM_EXEC_CONTROL        = 0x00004002,
    EXCEPTION_BITMAP                 = 0x00004004,
    PAGE_FAULT_ERROR_CODE_MASK       = 0x00004006,
    PAGE_FAULT_ERROR_CODE_MATCH      = 0x00004008,
    CR3_TARGET_COUNT                 = 0x0000400a,
    VM_EXIT_CONTROLS                 = 0x0000400c,
    VM_EXIT_MSR_STORE_COUNT          = 0x0000400e,
    VM_EXIT_MSR_LOAD_COUNT           = 0x00004010,
    VM_ENTRY_CONTROLS                = 0x00004012,
    VM_ENTRY_MSR_LOAD_COUNT          = 0x00004014,
    VM_ENTRY_INTR_INFO_FIELD         = 0x00004016,
    VM_ENTRY_EXCEPTION_ERROR_CODE    = 0x00004018,
    VM_ENTRY_INSTRUCTION_LEN         = 0x0000401a,
    TPR_THRESHOLD                    = 0x0000401c,
    SECONDARY_VM_EXEC_CONTROL        = 0x0000401e,
    PLE_GAP                          = 0x00004020,
    PLE_WINDOW                       = 0x00004022,
    VM_INSTRUCTION_ERROR             = 0x00004400,
    VM_EXIT_REASON                   = 0x00004402,
    VM_EXIT_INTR_INFO                = 0x00004404,
    VM_EXIT_INTR_ERROR_CODE          = 0x00004406,
    IDT_VECTORING_INFO_FIELD         = 0x00004408,
    IDT_VECTORING_ERROR_CODE         = 0x0000440a,
    VM_EXIT_INSTRUCTION_LEN          = 0x0000440c,
    VMX_INSTRUCTION_INFO             = 0x0000440e,
    GUEST_ES_LIMIT                   = 0x00004800,
    GUEST_CS_LIMIT                   = 0x00004802,
    GUEST_SS_LIMIT                   = 0x00004804,
    GUEST_DS_LIMIT                   = 0x00004806,
    GUEST_FS_LIMIT                   = 0x00004808,
    GUEST_GS_LIMIT                   = 0x0000480a,
    GUEST_LDTR_LIMIT                 = 0x0000480c,
    GUEST_TR_LIMIT                   = 0x0000480e,
    GUEST_GDTR_LIMIT                 = 0x00004810,
    GUEST_IDTR_LIMIT                 = 0x00004812,
    GUEST_ES_AR_BYTES                = 0x00004814,
    GUEST_CS_AR_BYTES                = 0x00004816,
    GUEST_SS_AR_BYTES                = 0x00004818,
    GUEST_DS_AR_BYTES                = 0x0000481a,
    GUEST_FS_AR_BYTES                = 0x0000481c,
    GUEST_GS_AR_BYTES                = 0x0000481e,
    GUEST_LDTR_AR_BYTES              = 0x00004820,
    GUEST_TR_AR_BYTES                = 0x00004822,
    GUEST_INTERRUPTIBILITY_INFO      = 0x00004824,
    GUEST_ACTIVITY_STATE             = 0x00004826,
    GUEST_SYSENTER_CS                = 0x0000482A,
    VMX_PREEMPTION_TIMER_VALUE       = 0x0000482E,
    HOST_IA32_SYSENTER_CS            = 0x00004c00,
    CR0_GUEST_HOST_MASK              = 0x00006000,
    CR4_GUEST_HOST_MASK              = 0x00006002,
    CR0_READ_SHADOW                  = 0x00006004,
    CR4_READ_SHADOW                  = 0x00006006,
    CR3_TARGET_VALUE0                = 0x00006008,
    CR3_TARGET_VALUE1                = 0x0000600a,
    CR3_TARGET_VALUE2                = 0x0000600c,
    CR3_TARGET_VALUE3                = 0x0000600e,
    EXIT_QUALIFICATION               = 0x00006400,
    GUEST_LINEAR_ADDRESS             = 0x0000640a,
    GUEST_CR0                        = 0x00006800,
    GUEST_CR3                        = 0x00006802,
    GUEST_CR4                        = 0x00006804,
    GUEST_ES_BASE                    = 0x00006806,
    GUEST_CS_BASE                    = 0x00006808,
    GUEST_SS_BASE                    = 0x0000680a,
    GUEST_DS_BASE                    = 0x0000680c,
    GUEST_FS_BASE                    = 0x0000680e,
    GUEST_GS_BASE                    = 0x00006810,
    GUEST_LDTR_BASE                  = 0x00006812,
    GUEST_TR_BASE                    = 0x00006814,
    GUEST_GDTR_BASE                  = 0x00006816,
    GUEST_IDTR_BASE                  = 0x00006818,
    GUEST_DR7                        = 0x0000681a,
    GUEST_RSP                        = 0x0000681c,
    GUEST_RIP                        = 0x0000681e,
    GUEST_RFLAGS                     = 0x00006820,
    GUEST_PENDING_DBG_EXCEPTIONS     = 0x00006822,
    GUEST_SYSENTER_ESP               = 0x00006824,
    GUEST_SYSENTER_EIP               = 0x00006826,
    HOST_CR0                         = 0x00006c00,
    HOST_CR3                         = 0x00006c02,
    HOST_CR4                         = 0x00006c04,
    HOST_FS_BASE                     = 0x00006c06,
    HOST_GS_BASE                     = 0x00006c08,
    HOST_TR_BASE                     = 0x00006c0a,
    HOST_GDTR_BASE                   = 0x00006c0c,
    HOST_IDTR_BASE                   = 0x00006c0e,
    HOST_IA32_SYSENTER_ESP           = 0x00006c10,
    HOST_IA32_SYSENTER_EIP           = 0x00006c12,
    HOST_RSP                         = 0x00006c14,
    HOST_RIP                         = 0x00006c16,
};
/** @} */

/** @name VMCS 附加常量
 * @{
 */
#define VMCS_VPID_WIDTH       16       /**< VPID 字段的有效位宽（16 位） */

#define GUEST_ACTIVITY_ACTIVE 0        /**< 客户机活动状态：正常运行 */
#define GUEST_ACTIVITY_HLT    1        /**< 客户机活动状态：HLT 停机等待 */
/** @} */

/** @brief 虚拟 CPU 硬件上下文类型的前置声明，定义见 cpu_vm.h */
struct vcpu_hw_context;

/**
 * @brief 读取 VMX 能力 MSR 并缓存宿主 VMX 特性
 *
 * 依次读取 IA32_VMX_BASIC、IA32_VMX_MISC、各控制 MSR 与
 * IA32_VMX_EPT_VPID_CAP，保存 VMCS 修订标识、VMXON 区域页数，
 * 并填写本文件中各 vmx_* 控制位掩码全局变量。
 *
 * @note IA32_VMX_MISC 未报告“无限制客户机”位时直接 vmm_panic()
 */
extern void         vmx_detect_capability(void);
/**
 * @brief 校验 VMX_BASIC 约束后创建一块 VMCS
 *
 * @return 成功返回已写入 revision_id 的 VMCS 指针，任一校验不通过返回 NULL
 */
extern struct vmcs *create_vmcs(void);
/**
 * @brief 获取本逻辑处理器上处于 current 状态的 VMCS
 *
 * @param phys 输出参数，非空时回填当前 VMCS 的物理地址，可为 NULL
 * @return 成功返回当前 VMCS 的虚拟地址指针，无当前 VMCS 或无法映射时返回 NULL
 */
extern struct vmcs *current_vmcs(physical_addr_t *phys);
/**
 * @brief 分配并清零 VMXON 区域
 *
 * @return 成功返回 VMXON 区域的虚拟地址指针，内存分配失败返回 NULL
 */
void               *alloc_vmx_on_region(void);
/**
 * @brief 为虚拟 CPU 设置 VMCS 执行控制字段、截获表与 EPT
 *
 * @param context 虚拟 CPU 硬件上下文，接收截获表与 EPT 信息
 * @return 全部设置成功返回 VMM_OK，EPT 建立失败返回相应错误码
 */
extern int          vmx_set_control_params(struct vcpu_hw_context *context);
/**
 * @brief 把 VMCS 客户机状态置为 MBR 引导启动状态（当前仓库仅有声明）
 *
 * @param context 虚拟 CPU 硬件上下文
 */
extern void         vmx_set_vm_to_mbr_start_state(struct vcpu_hw_context *context);
/**
 * @brief 保存当前宿主栈指针到 VMCS 的 HOST_RSP 字段
 *
 * @param context 虚拟 CPU 硬件上下文（实现中未使用该参数）
 */
extern void         vmx_save_host_state(struct vcpu_hw_context *context);
/**
 * @brief 把 VMCS 客户机状态置为复位（上电）初始状态
 *
 * @param context 虚拟 CPU 硬件上下文，同步更新客户机 CR0-CR3 影子值
 */
extern void         vmx_set_vm_to_powerup_state(struct vcpu_hw_context *context);
/**
 * @brief 打印当前 VMCS 的客户机状态、宿主状态与控制字段
 *
 * @param context 虚拟 CPU 硬件上下文（实现中未使用该参数，
 *                字段读取均针对本逻辑处理器的当前 VMCS）
 */
void                vmcs_dump(struct vcpu_hw_context *context);

/**
 * @brief VMX 汇编出口：VM EXIT 处理入口（当前代码树中仅有声明）
 *
 * @note 未找到对应实现与调用点；实际 VM EXIT 由 vtx/intercept.c 的
 *       退出处理流程承担。
 */
extern void vmx_asm_vmexit_handler(void);
/**
 * @brief VMX 汇编入口：VMLAUNCH/VMRESUME 进入客户机（当前代码树中仅有声明）
 *
 * @note 未找到对应实现与调用点；进入客户机实际由 vtx/vmx.c 的
 *       __vmcs_run() 内联汇编完成。
 */
extern void vmx_asm_vmentry(void);

#endif /* __VMCS_H__ */
