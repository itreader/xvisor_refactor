/**
 * vmcb.h: VMCB related definitions
 * Copyright (c) 2005-2007, Advanced Micro Devices, Inc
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
 * @file vmcb.h
 * @brief AMD SVM VMCB（虚拟机控制块）结构与拦截/退出码定义
 *
 * @details 定义 VMCB 布局（控制区与保存区）、各类拦截位枚举
 *          （general1/general2/CR/DR）、VM 退出码枚举、事件注入（eventinj）、
 *          虚拟中断（vintr）、IOIO 退出信息与 LBR 控制等位域联合，以及
 *          异常向量宏。字段偏移与位含义以 AMD APM 的 VMCB 格式定义为准；
 *          定义形式参考 Linux/KVM 的 SVM 头文件。
 */
#ifndef _AMD_VMCB_H__
#define _AMD_VMCB_H__

#include <cpu_mmu.h> /* segment definitions */
#include <vmm_types.h>

/**
 * @brief CR 拦截时 VMCB exitinfo1 的有效标志位
 *
 * @details SVM 处理器在 CR 读写拦截时将 exitinfo1 的 bit63 置 1，
 *          表示低位的通用寄存器编号有效（见 svm/intercept.c 中
 *          __handle_crN_read/__handle_crN_write 的用法）。
 */
#define VALID_CRN_TRAP (1ULL << 63)

/**
 * @name 通用拦截位 1（VMCB general1_intercepts）
 * @{
 *
 * 每一位对应一类可由 VMCB 控制区拦截的事件或指令，置 1 表示客户机
 * 执行相应操作时触发 #VMEXIT。
 */
enum generic_interrupt_1_bits {
    GENERAL1_INTERCEPT_INTR          = 1 << 0,  /**< 拦截可屏蔽外部中断INTR */
    GENERAL1_INTERCEPT_NMI           = 1 << 1,  /**< 拦截不可屏蔽中断NMI */
    GENERAL1_INTERCEPT_SMI           = 1 << 2,  /**< 拦截系统管理中断SMI */
    GENERAL1_INTERCEPT_INIT          = 1 << 3,  /**< 拦截INIT处理器初始化事件 */
    GENERAL1_INTERCEPT_VINTR         = 1 << 4,  /**< 拦截虚拟中断（VINTR）寄存器写 */
    GENERAL1_INTERCEPT_CR0_SEL_WRITE = 1 << 5,  /**< CR0 选择性写拦截（selective CR0 write，具体范围以 AMD APM 为准）*/
    GENERAL1_INTERCEPT_IDTR_READ     = 1 << 6,  /**< 拦截SIDT（读IDTR）*/
    GENERAL1_INTERCEPT_GDTR_READ     = 1 << 7,  /**< 拦截SGDT（读GDTR）*/
    GENERAL1_INTERCEPT_LDTR_READ     = 1 << 8,  /**< 拦截SLDT（读LDTR）*/
    GENERAL1_INTERCEPT_TR_READ       = 1 << 9,  /**< 拦截STR（读任务寄存器TR）*/
    GENERAL1_INTERCEPT_IDTR_WRITE    = 1 << 10, /**< 拦截LIDT（写IDTR）*/
    GENERAL1_INTERCEPT_GDTR_WRITE    = 1 << 11, /**< 拦截LGDT（写GDTR）*/
    GENERAL1_INTERCEPT_LDTR_WRITE    = 1 << 12, /**< 拦截LLDT（写LDTR）*/
    GENERAL1_INTERCEPT_TR_WRITE      = 1 << 13, /**< 拦截LTR（写任务寄存器TR）*/
    GENERAL1_INTERCEPT_RDTSC         = 1 << 14, /**< 拦截RDTSC指令 */
    GENERAL1_INTERCEPT_RDPMC         = 1 << 15, /**< 拦截RDPMC指令 */
    GENERAL1_INTERCEPT_PUSHF         = 1 << 16, /**< 拦截PUSHF指令 */
    GENERAL1_INTERCEPT_POPF          = 1 << 17, /**< 拦截POPF指令 */
    GENERAL1_INTERCEPT_CPUID         = 1 << 18, /**< 拦截CPUID指令 */
    GENERAL1_INTERCEPT_RSM           = 1 << 19, /**< 拦截RSM指令（退出SMM）*/
    GENERAL1_INTERCEPT_IRET          = 1 << 20, /**< 拦截IRET指令 */
    GENERAL1_INTERCEPT_SWINT         = 1 << 21, /**< 拦截软件中断（INT n、INT1等）*/
    GENERAL1_INTERCEPT_INVD          = 1 << 22, /**< 拦截INVD指令 */
    GENERAL1_INTERCEPT_PAUSE         = 1 << 23, /**< 拦截PAUSE指令 */
    GENERAL1_INTERCEPT_HLT           = 1 << 24, /**< 拦截HLT指令 */
    GENERAL1_INTERCEPT_INVLPG        = 1 << 25, /**< 拦截INVLPG指令 */
    GENERAL1_INTERCEPT_INVLPGA       = 1 << 26, /**< 拦截INVLPGA指令 */
    GENERAL1_INTERCEPT_IOIO_PROT     = 1 << 27, /**< 拦截受IO权限位图（IOPM）管控的IN/OUT指令 */
    GENERAL1_INTERCEPT_MSR_PROT      = 1 << 28, /**< 拦截受MSR权限位图（MSRPM）管控的RDMSR/WRMSR指令 */
    GENERAL1_INTERCEPT_TASK_SWITCH   = 1 << 29, /**< 拦截任务切换（TSS相关）*/
    GENERAL1_INTERCEPT_FERR_FREEZE   = 1 << 30, /**< 拦截x87浮点错误锁存（FERR#冻结）*/
    GENERAL1_INTERCEPT_SHUTDOWN_EVT  = 1 << 31  /**< 拦截关机事件（Shutdown）*/
};
/** @} */

/**
 * @name 通用拦截位 2（VMCB general2_intercepts）
 * @{
 *
 * SVM 扩展指令类拦截位，位含义与名字一一对应。
 */
enum generic_interrupts_2_bits {
    GENERAL2_INTERCEPT_VMRUN             = 1 << 0,  /**< 拦截VMRUN指令 */
    GENERAL2_INTERCEPT_VMMCALL           = 1 << 1,  /**< 拦截VMMCALL超级调用指令 */
    GENERAL2_INTERCEPT_VMLOAD            = 1 << 2,  /**< 拦截VMLOAD指令 */
    GENERAL2_INTERCEPT_VMSAVE            = 1 << 3,  /**< 拦截VMSAVE指令 */
    GENERAL2_INTERCEPT_STGI              = 1 << 4,  /**< 拦截STGI（置全局中断标志）*/
    GENERAL2_INTERCEPT_CLGI              = 1 << 5,  /**< 拦截CLGI（清全局中断标志）*/
    GENERAL2_INTERCEPT_SKINIT            = 1 << 6,  /**< 拦截SKINIT指令 */
    GENERAL2_INTERCEPT_RDTSCP            = 1 << 7,  /**< 拦截RDTSCP指令 */
    GENERAL2_INTERCEPT_ICEBP             = 1 << 8,  /**< 拦截ICEBP（INT1）指令 */
    GENERAL2_INTERCEPT_WBINVD            = 1 << 9,  /**< 拦截WBINVD指令 */
    GENERAL2_INTERCEPT_MONITOR           = 1 << 10, /**< 拦截MONITOR指令 */
    GENERAL2_INTERCEPT_MWAIT             = 1 << 11, /**< 拦截MWAIT指令 */
    GENERAL2_INTERCEPT_MWAIT_CONDITIONAL = 1 << 12  /**< 拦截条件MWAIT事件 */
};
/** @} */

/**
 * @name 控制寄存器拦截位（VMCB cr_intercepts）
 * @{
 *
 * 位 0–15 分别拦截 CR0–CR15 的读，位 16–31 分别拦截 CR0–CR15 的写。
 */
enum cr_interrupt_bits {
    CR_INTERCEPT_CR0_READ   = 1 << 0,
    CR_INTERCEPT_CR1_READ   = 1 << 1,
    CR_INTERCEPT_CR2_READ   = 1 << 2,
    CR_INTERCEPT_CR3_READ   = 1 << 3,
    CR_INTERCEPT_CR4_READ   = 1 << 4,
    CR_INTERCEPT_CR5_READ   = 1 << 5,
    CR_INTERCEPT_CR6_READ   = 1 << 6,
    CR_INTERCEPT_CR7_READ   = 1 << 7,
    CR_INTERCEPT_CR8_READ   = 1 << 8,
    CR_INTERCEPT_CR9_READ   = 1 << 9,
    CR_INTERCEPT_CR10_READ  = 1 << 10,
    CR_INTERCEPT_CR11_READ  = 1 << 11,
    CR_INTERCEPT_CR12_READ  = 1 << 12,
    CR_INTERCEPT_CR13_READ  = 1 << 13,
    CR_INTERCEPT_CR14_READ  = 1 << 14,
    CR_INTERCEPT_CR15_READ  = 1 << 15,
    CR_INTERCEPT_CR0_WRITE  = 1 << 16,
    CR_INTERCEPT_CR1_WRITE  = 1 << 17,
    CR_INTERCEPT_CR2_WRITE  = 1 << 18,
    CR_INTERCEPT_CR3_WRITE  = 1 << 19,
    CR_INTERCEPT_CR4_WRITE  = 1 << 20,
    CR_INTERCEPT_CR5_WRITE  = 1 << 21,
    CR_INTERCEPT_CR6_WRITE  = 1 << 22,
    CR_INTERCEPT_CR7_WRITE  = 1 << 23,
    CR_INTERCEPT_CR8_WRITE  = 1 << 24,
    CR_INTERCEPT_CR9_WRITE  = 1 << 25,
    CR_INTERCEPT_CR10_WRITE = 1 << 26,
    CR_INTERCEPT_CR11_WRITE = 1 << 27,
    CR_INTERCEPT_CR12_WRITE = 1 << 28,
    CR_INTERCEPT_CR13_WRITE = 1 << 29,
    CR_INTERCEPT_CR14_WRITE = 1 << 30,
    CR_INTERCEPT_CR15_WRITE = 1 << 31,
};
/** @} */

/**
 * @name 调试寄存器拦截位（VMCB dr_intercepts）
 * @{
 *
 * 位 0–15 分别拦截 DR0–DR15 的读，位 16–31 分别拦截 DR0–DR15 的写。
 */
enum dr_interrupt_bits {
    DR_INTERCEPT_DR0_READ   = 1 << 0,
    DR_INTERCEPT_DR1_READ   = 1 << 1,
    DR_INTERCEPT_DR2_READ   = 1 << 2,
    DR_INTERCEPT_DR3_READ   = 1 << 3,
    DR_INTERCEPT_DR4_READ   = 1 << 4,
    DR_INTERCEPT_DR5_READ   = 1 << 5,
    DR_INTERCEPT_DR6_READ   = 1 << 6,
    DR_INTERCEPT_DR7_READ   = 1 << 7,
    DR_INTERCEPT_DR8_READ   = 1 << 8,
    DR_INTERCEPT_DR9_READ   = 1 << 9,
    DR_INTERCEPT_DR10_READ  = 1 << 10,
    DR_INTERCEPT_DR11_READ  = 1 << 11,
    DR_INTERCEPT_DR12_READ  = 1 << 12,
    DR_INTERCEPT_DR13_READ  = 1 << 13,
    DR_INTERCEPT_DR14_READ  = 1 << 14,
    DR_INTERCEPT_DR15_READ  = 1 << 15,
    DR_INTERCEPT_DR0_WRITE  = 1 << 16,
    DR_INTERCEPT_DR1_WRITE  = 1 << 17,
    DR_INTERCEPT_DR2_WRITE  = 1 << 18,
    DR_INTERCEPT_DR3_WRITE  = 1 << 19,
    DR_INTERCEPT_DR4_WRITE  = 1 << 20,
    DR_INTERCEPT_DR5_WRITE  = 1 << 21,
    DR_INTERCEPT_DR6_WRITE  = 1 << 22,
    DR_INTERCEPT_DR7_WRITE  = 1 << 23,
    DR_INTERCEPT_DR8_WRITE  = 1 << 24,
    DR_INTERCEPT_DR9_WRITE  = 1 << 25,
    DR_INTERCEPT_DR10_WRITE = 1 << 26,
    DR_INTERCEPT_DR11_WRITE = 1 << 27,
    DR_INTERCEPT_DR12_WRITE = 1 << 28,
    DR_INTERCEPT_DR13_WRITE = 1 << 29,
    DR_INTERCEPT_DR14_WRITE = 1 << 30,
    DR_INTERCEPT_DR15_WRITE = 1 << 31,
};

/**
 * @name SVM #VMEXIT 退出码（VMCB exitcode 字段取值）
 * @{
 *
 * AMD APM 定义的退出码编码：0–15 为 CR0–CR15 读、16–31 为 CR 写、
 * 32–47 为 DR 读、48–63 为 DR 写、64–95 为处理器异常（每类异常一个
 * 退出码，异常名见行尾英文注释）、96–140 为其它拦截事件、1024 为
 * 嵌套分页故障（NPF）。
 */
enum vm_exit_code {
    /* control register read exitcodes */
    VMEXIT_CR0_READ          = 0,
    VMEXIT_CR1_READ          = 1,
    VMEXIT_CR2_READ          = 2,
    VMEXIT_CR3_READ          = 3,
    VMEXIT_CR4_READ          = 4,
    VMEXIT_CR5_READ          = 5,
    VMEXIT_CR6_READ          = 6,
    VMEXIT_CR7_READ          = 7,
    VMEXIT_CR8_READ          = 8,
    VMEXIT_CR9_READ          = 9,
    VMEXIT_CR10_READ         = 10,
    VMEXIT_CR11_READ         = 11,
    VMEXIT_CR12_READ         = 12,
    VMEXIT_CR13_READ         = 13,
    VMEXIT_CR14_READ         = 14,
    VMEXIT_CR15_READ         = 15,

    /* control register write exitcodes */
    VMEXIT_CR0_WRITE         = 16,
    VMEXIT_CR1_WRITE         = 17,
    VMEXIT_CR2_WRITE         = 18,
    VMEXIT_CR3_WRITE         = 19,
    VMEXIT_CR4_WRITE         = 20,
    VMEXIT_CR5_WRITE         = 21,
    VMEXIT_CR6_WRITE         = 22,
    VMEXIT_CR7_WRITE         = 23,
    VMEXIT_CR8_WRITE         = 24,
    VMEXIT_CR9_WRITE         = 25,
    VMEXIT_CR10_WRITE        = 26,
    VMEXIT_CR11_WRITE        = 27,
    VMEXIT_CR12_WRITE        = 28,
    VMEXIT_CR13_WRITE        = 29,
    VMEXIT_CR14_WRITE        = 30,
    VMEXIT_CR15_WRITE        = 31,

    /* debug register read exitcodes */
    VMEXIT_DR0_READ          = 32,
    VMEXIT_DR1_READ          = 33,
    VMEXIT_DR2_READ          = 34,
    VMEXIT_DR3_READ          = 35,
    VMEXIT_DR4_READ          = 36,
    VMEXIT_DR5_READ          = 37,
    VMEXIT_DR6_READ          = 38,
    VMEXIT_DR7_READ          = 39,
    VMEXIT_DR8_READ          = 40,
    VMEXIT_DR9_READ          = 41,
    VMEXIT_DR10_READ         = 42,
    VMEXIT_DR11_READ         = 43,
    VMEXIT_DR12_READ         = 44,
    VMEXIT_DR13_READ         = 45,
    VMEXIT_DR14_READ         = 46,
    VMEXIT_DR15_READ         = 47,

    /* debug register write exitcodes */
    VMEXIT_DR0_WRITE         = 48,
    VMEXIT_DR1_WRITE         = 49,
    VMEXIT_DR2_WRITE         = 50,
    VMEXIT_DR3_WRITE         = 51,
    VMEXIT_DR4_WRITE         = 52,
    VMEXIT_DR5_WRITE         = 53,
    VMEXIT_DR6_WRITE         = 54,
    VMEXIT_DR7_WRITE         = 55,
    VMEXIT_DR8_WRITE         = 56,
    VMEXIT_DR9_WRITE         = 57,
    VMEXIT_DR10_WRITE        = 58,
    VMEXIT_DR11_WRITE        = 59,
    VMEXIT_DR12_WRITE        = 60,
    VMEXIT_DR13_WRITE        = 61,
    VMEXIT_DR14_WRITE        = 62,
    VMEXIT_DR15_WRITE        = 63,

    /* processor exception exitcodes (VMEXIT_EXCP[0-31]) */
    VMEXIT_EXCEPTION_DE      = 64, /* divide-by-zero-error */
    VMEXIT_EXCEPTION_DB      = 65, /* debug */
    VMEXIT_EXCEPTION_NMI     = 66, /* non-maskable-interrupt */
    VMEXIT_EXCEPTION_BP      = 67, /* breakpoint */
    VMEXIT_EXCEPTION_OF      = 68, /* overflow */
    VMEXIT_EXCEPTION_BR      = 69, /* bound-range */
    VMEXIT_EXCEPTION_UD      = 70, /* invalid-opcode*/
    VMEXIT_EXCEPTION_NM      = 71, /* device-not-available */
    VMEXIT_EXCEPTION_DF      = 72, /* double-fault */
    VMEXIT_EXCEPTION_09      = 73, /* unsupported (reserved) */
    VMEXIT_EXCEPTION_TS      = 74, /* invalid-tss */
    VMEXIT_EXCEPTION_NP      = 75, /* segment-not-present */
    VMEXIT_EXCEPTION_SS      = 76, /* stack */
    VMEXIT_EXCEPTION_GP      = 77, /* general-protection */
    VMEXIT_EXCEPTION_PF      = 78, /* page-fault */
    VMEXIT_EXCEPTION_15      = 79, /* reserved */
    VMEXIT_EXCEPTION_MF      = 80, /* x87 floating-point exception-pending */
    VMEXIT_EXCEPTION_AC      = 81, /* alignment-check */
    VMEXIT_EXCEPTION_MC      = 82, /* machine-check */
    VMEXIT_EXCEPTION_XF      = 83, /* simd floating-point */

    /* exceptions 20-31 (exitcodes 84-95) are reserved */

    /* ...and the rest of the #VMEXITs */
    VMEXIT_INTR              = 96,
    VMEXIT_NMI               = 97,
    VMEXIT_SMI               = 98,
    VMEXIT_INIT              = 99,
    VMEXIT_VINTR             = 100,
    VMEXIT_CR0_SEL_WRITE     = 101,
    VMEXIT_IDTR_READ         = 102,
    VMEXIT_GDTR_READ         = 103,
    VMEXIT_LDTR_READ         = 104,
    VMEXIT_TR_READ           = 105,
    VMEXIT_IDTR_WRITE        = 106,
    VMEXIT_GDTR_WRITE        = 107,
    VMEXIT_LDTR_WRITE        = 108,
    VMEXIT_TR_WRITE          = 109,
    VMEXIT_RDTSC             = 110,
    VMEXIT_RDPMC             = 111,
    VMEXIT_PUSHF             = 112,
    VMEXIT_POPF              = 113,
    VMEXIT_CPUID             = 114,
    VMEXIT_RSM               = 115,
    VMEXIT_IRET              = 116,
    VMEXIT_SWINT             = 117,
    VMEXIT_INVD              = 118,
    VMEXIT_PAUSE             = 119,
    VMEXIT_HLT               = 120,
    VMEXIT_INVLPG            = 121,
    VMEXIT_INVLPGA           = 122,
    VMEXIT_IOIO              = 123,
    VMEXIT_MSR               = 124,
    VMEXIT_TASK_SWITCH       = 125,
    VMEXIT_FERR_FREEZE       = 126,
    VMEXIT_SHUTDOWN          = 127,
    VMEXIT_VMRUN             = 128,
    VMEXIT_VMMCALL           = 129,
    VMEXIT_VMLOAD            = 130,
    VMEXIT_VMSAVE            = 131,
    VMEXIT_STGI              = 132,
    VMEXIT_CLGI              = 133,
    VMEXIT_SKINIT            = 134,
    VMEXIT_RDTSCP            = 135,
    VMEXIT_ICEBP             = 136,
    VMEXIT_WBINVD            = 137,
    VMEXIT_MONITOR           = 138,
    VMEXIT_MWAIT             = 139,
    VMEXIT_MWAIT_CONDITIONAL = 140,
    VMEXIT_NPF               = 1024, /* nested paging fault */
    VMEXIT_INVALID           = -1
};
/** @} */

/**
 * @brief VMCB 事件注入字段（eventinj / exitintinfo 的 64 位布局）
 *
 * @details bytes 整体读写，fields 按 AMD APM 的事件注入格式拆分位域；
 *          宿主向 VMCB 的 eventinj 填写并置 v 位即可在下次 VMRUN 时向
 *          客户机注入异常/中断（见 arch_guest_helper.c 中的用法）。
 */
typedef union {
    uint64_t bytes;                        /**< 64 位原始值 */

    struct {
        uint64_t vector    : 8;            /**< 事件向量（中断号或异常号）*/
        uint64_t type      : 3;            /**< 事件类型（EVENT_TYPE_*）*/
        uint64_t ev        : 1;            /**< 错误码有效标志（error-code valid）*/
        uint64_t resvd1    : 19;           /**< 保留 */
        uint64_t v         : 1;            /**< 注入有效标志（valid），置 1 时 VMRUN 注入 */
        uint64_t errorcode : 32;           /**< 错误码 */
    } fields;
} __packed eventinj_t;

/** @brief VMCB 事件注入 type 字段的编码取值（AMD APM）*/
enum event_types {
    EVENT_TYPE_INTR      = 0,              /**< 可屏蔽中断 */
    EVENT_TYPE_NMI       = 2,              /**< 不可屏蔽中断 */
    EVENT_TYPE_EXCEPTION = 3,              /**< 处理器异常 */
    EVENT_TYPE_SWINT     = 4,              /**< 软件中断 */
};

/**
 * @name x86 处理器异常向量号
 * @{
 *
 * 用于按向量号构造 VM 异常拦截位或事件注入向量。
 */
#define VM_EXCEPTION_DIV_BY_ZERO  0        /**< #DE 除零错误 */
#define VM_EXCEPTION_DEBUG        1        /**< #DB 调试异常 */
#define VM_EXCEPTION_NMI          2        /**< NMI 不可屏蔽中断 */
#define VM_EXCEPTION_BREAK        3        /**< #BP 断点 */
#define VM_EXCEPTION_OVFLOW       4        /**< #OF 溢出 */
#define VM_EXCEPTION_RANGE        5        /**< #BR 边界检查失败 */
#define VM_EXCEPTION_INVAL_OPC    6        /**< #UD 无效操作码 */
#define VM_EXCEPTION_NO_DEV       7        /**< #NM 设备不可用 */
#define VM_EXCEPTION_DOUBLE_FAULT 8        /**< #DF 双重故障 */
#define VM_EXCEPTION_INVAL_TSS    10       /**< #TS 无效 TSS */
#define VM_EXCEPTION_SEG_ABSENT   11       /**< #NP 段不存在 */
#define VM_EXCEPTION_STACK_FAULT  12       /**< #SS 栈段故障 */
#define VM_EXCEPTION_GPF          13       /**< #GP 一般保护故障 */
#define VM_EXCEPTION_PAGE_FAULT   14       /**< #PF 缺页 */
#define VM_EXCEPTION_FLOAT        16       /**< #MF x87 浮点异常 */
#define VM_EXCEPTION_AC           17       /**< #AC 对齐检查 */
#define VM_EXCEPTION_MC           18       /**< #MC 机器检查 */
#define VM_EXCEPTION_VIRT         20       /**< #VE 虚拟化异常 */
#define VM_EXCEPTION_SECURITY     30       /**< #SX 安全异常 */
/** @} */

/**
 * @brief VMCB 虚拟中断控制字段（vintr）的 64 位布局
 *
 * @details 按 AMD APM 的 Virtual Interrupt Control 格式拆分位域；宿主
 *          置 irq 位与 vector 后由硬件在合适时机以客户机视角投递中断
 *          （见 arch_guest_helper.c 与 svm.c 的用法）。
 */
typedef union {
    uint64_t bytes;                        /**< 64 位原始值 */

    struct {
        uint64_t tpr          : 8;         /**< 虚拟任务优先级（V_TPR）*/
        uint64_t irq          : 1;         /**< 虚拟中断挂起标志（V_IRQ）*/
        uint64_t rsvd0        : 7;         /**< 保留 */
        uint64_t prio         : 4;         /**< 虚拟优先级（V_PRIO）*/
        uint64_t ign_tpr      : 1;         /**< 忽略 V_TPR 标志（V_IGN_TPR）*/
        uint64_t rsvd1        : 3;         /**< 保留 */
        uint64_t intr_masking : 1;         /**< 用客户机 EFLAGS.IF 屏蔽虚拟中断（V_INTR_MASKING）*/
        uint64_t rsvd2        : 7;         /**< 保留 */
        uint64_t vector       : 8;         /**< 虚拟中断向量（V_VECTOR）*/
        uint64_t rsvd3        : 24;        /**< 保留 */
    } fields;
} __packed vintr_t;

/**
 * @brief IOIO 退出的 ExitInfo1 位域布局（AMD APM）
 *
 * @details svm/intercept.c 的 __handle_ioio() 目前用移位/掩码手工解析
 *          同样布局，本联合类型自身未见使用。
 */
typedef union {
    uint64_t bytes;                        /**< 64 位原始值 */

    struct {
        uint64_t type : 1;                 /**< 方向：1 为读端口（IN），0 为写端口（OUT）*/
        uint64_t rsv0 : 1;                 /**< 保留 */
        uint64_t str  : 1;                 /**< 字符串操作（INS/OUTS 等）*/
        uint64_t rep  : 1;                 /**< 带 REP 前缀 */
        uint64_t sz8  : 1;                 /**< 访问宽度 8 位 */
        uint64_t sz16 : 1;                 /**< 访问宽度 16 位 */
        uint64_t sz32 : 1;                 /**< 访问宽度 32 位 */
        uint64_t rsv1 : 9;                 /**< 保留 */
        uint64_t port : 16;                /**< 被访问的端口号 */
    } fields;
} __packed ioio_info_t;

/**
 * @brief VMCB LBR 虚拟化控制字段（lbr_control）的 64 位布局
 *
 * @details 本仓库当前未见使用者。
 */
typedef union {
    uint64_t bytes;                        /**< 64 位原始值 */

    struct {
        uint64_t enable : 1;               /**< 使能 LBR 虚拟化（记录最后一次分支/中断地址）*/
    } fields;
} __packed lbrctrl_t;

/**
 * @brief AMD SVM 虚拟机控制块 VMCB
 *
 * @details 低偏移部分为控制区：拦截位图、IOPM/MSRPM 基址、TSC 偏移、
 *          ASID/TLB 控制、vintr、退出信息等；偏移 1024（0x400）起为
 *          保存区，保存客户机段选择子、控制寄存器、调试寄存器、通用
 *          寄存器与 SYSCALL/LBR 相关状态。VMRUN 以 4K 对齐物理地址的
 *          该结构为输入。各字段偏移以 AMD APM 的 VMCB layout 为准，
 *          行尾保留原英文 offset 注释。
 */
struct vmcb {
    uint32_t   cr_intercepts;        /* offset 0x00 */
    uint32_t   dr_intercepts;        /* offset 0x04 */
    uint32_t   exception_intercepts; /* offset 0x08 */
    uint32_t   general1_intercepts;  /* offset 0x0C */
    uint32_t   general2_intercepts;  /* offset 0x10 */
    uint32_t   res01;                /* offset 0x14 */
    uint64_t   res02;                /* offset 0x18 */
    uint64_t   res03;                /* offset 0x20 */
    uint64_t   res04;                /* offset 0x28 */
    uint64_t   res05;                /* offset 0x30 */
    uint32_t   res06;                /* offset 0x38 */
    uint16_t   res06a;               /* offset 0x3C */
    uint16_t   pause_filter_count;   /* offset 0x3E */
    uint64_t   iopm_base_pa;         /* offset 0x40 */
    uint64_t   msrpm_base_pa;        /* offset 0x48 */
    uint64_t   tsc_offset;           /* offset 0x50 */
    uint32_t   guest_asid;           /* offset 0x58 */
    uint8_t    tlb_control;          /* offset 0x5C */
    uint8_t    res07[3];
    vintr_t    vintr;                /* offset 0x60 */
    uint64_t   interrupt_shadow;     /* offset 0x68 */
    uint64_t   exitcode;             /* offset 0x70 */
    uint64_t   exitinfo1;            /* offset 0x78 */
    uint64_t   exitinfo2;            /* offset 0x80 */
    eventinj_t exitintinfo;          /* offset 0x88 */
    uint64_t   np_enable;            /* offset 0x90 */
    uint64_t   res08[2];
    eventinj_t eventinj;             /* offset 0xA8 */
    uint64_t   n_cr3;                /* offset 0xB0 */
    lbrctrl_t  lbr_control;          /* offset 0xB8 */
    uint64_t   res09;                /* offset 0xC0 */
    uint64_t   nextrip;              /* offset 0xC8 */
    uint64_t   res10a[102];          /* offset 0xD0 pad to save area */

    struct seg_selector es;          /* offset 1024 */
    struct seg_selector cs;
    struct seg_selector ss;
    struct seg_selector ds;
    struct seg_selector fs;
    struct seg_selector gs;
    struct seg_selector gdtr;
    struct seg_selector ldtr;
    struct seg_selector idtr;
    struct seg_selector tr;
    uint64_t            res10[5];
    uint8_t             res11[3];
    uint8_t             cpl;
    uint32_t            res12;
    uint64_t            efer; /* offset 1024 + 0xD0 */
    uint64_t            res13[14];
    uint64_t            cr4;  /* loffset 1024 + 0x148 */
    uint64_t            cr3;
    uint64_t            cr0;
    uint64_t            dr7;
    uint64_t            dr6;
    uint64_t            rflags;
    uint64_t            rip;
    uint64_t            res14[11];
    uint64_t            rsp;
    uint64_t            res15[3];
    uint64_t            rax;
    uint64_t            star;
    uint64_t            lstar;
    uint64_t            cstar;
    uint64_t            sfmask;
    uint64_t            kerngsbase;
    uint64_t            sysenter_cs;
    uint64_t            sysenter_esp;
    uint64_t            sysenter_eip;
    uint64_t            cr2;
    uint64_t            pdpe0;
    uint64_t            pdpe1;
    uint64_t            pdpe2;
    uint64_t            pdpe3;
    uint64_t            g_pat;
    uint64_t            debugctlmsr;
    uint64_t            lastbranchfromip;
    uint64_t            lastbranchtoip;
    uint64_t            lastintfromip;
    uint64_t            lastinttoip;
    uint64_t            res16[301];
} __packed;

/**
 * @brief 校验 VMCB 内容的一致性
 *
 * @param vmcb 指向待校验 VMCB 的指针
 * @note 本仓库中未见该函数的实现与调用者
 */
extern void vmcb_check_consistency(struct vmcb *vmcb);

/**
 * @brief 转储 VMCB 各字段内容用于调试
 *
 * @param vmcb 指向待转储 VMCB 的指针
 * @note 本仓库中未见该函数的实现与调用者
 */
extern void vmcb_dump(const struct vmcb *vmcb);

/**
 * @brief 打印 VMCB 中的 guest 状态字段
 *
 * @param vmcb 指向待打印 VMCB 的指针
 * @note 本仓库中未见该函数的实现与调用者
 */
extern void print_vmcb_state(struct vmcb *vmcb);
/**
 * @brief 打印 VMCB 中 exitcode 字段对应的退出原因
 *
 * @param vmcb 指向待读取 exitcode 的 VMCB 的指针
 * @note 本仓库中未见该函数的实现与调用者
 */
extern void print_vmexit_exitcode(struct vmcb *);

#endif /* __VMCB_H__ */
