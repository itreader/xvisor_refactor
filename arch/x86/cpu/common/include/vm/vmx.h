/**
 * vmx.h: VMX Architecture related definitions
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
 * @file vmx.h
 * @brief Intel VMX 指令封装、VM EXIT 原因与 EPT/VPID 能力判定
 *
 * @details 汇总 VMX 指令（VMXON/VMXOFF/VMPTRLD/VMPTRST/VMCLEAR/VMREAD/
 *          VMWRITE）的内联汇编封装与错误码，VM EXIT 原因编号、中断信息
 *          与退出资格字段格式，EPT 表项与失效类型常量，以及
 *          Intel VMX 初始化与 vCPU 控制块建立的对外声明。定义形式取自
 *          Linux/KVM 的 VMX 头文件。
 */

#ifndef __VMX_H__
#define __VMX_H__

#include <vm/vmcs.h>
#include <vmm_error.h>
#include <vmm_types.h>

/** @name VMX 模式下 CR0/CR4 的允许取值掩码（来自 IA32_VMX_CR*_FIXED* MSR）
 * @{
 */
extern uint64_t vmx_cr0_fixed0; /**< CR0 进入 VMX 时必须置 1 的位 */
extern uint64_t vmx_cr0_fixed1; /**< CR0 进入 VMX 时允许置 1 的位 */
extern uint64_t vmx_cr4_fixed0; /**< CR4 进入 VMX 时必须置 1 的位 */
extern uint64_t vmx_cr4_fixed1; /**< CR4 进入 VMX 时允许置 1 的位 */
/** @} */

/** @name VMX 指令的执行结果码
 * @{
 */
#define VMX_FAIL_INVALID                        -1 /**< CF 置位：指令不允许执行（如 VMX 已开启） */
#define VMX_FAIL_VALID                          -2 /**< ZF 置位：操作数无效（地址或当前 VMCS 不合法） */
#define VMX_FAIL_UD_GF                          -3 /**< 指令触发 #UD/#GP，经异常表 fixup 返回 */
/** @} */

/** @name EPT 页表与表项字段
 * @{
 */
#define EPT_TABLE_ORDER                         9       /**< 单张 EPT 页表的阶（2^9 = 512 项） */
#define EPTE_SUPER_PAGE_MASK                    0x80    /**< 大页标志位（PS） */
#define EPTE_MFN_MASK                           0xffffffffff000ULL /**< 表项中的机器帧号（物理页框） */
#define EPTE_AVAIL1_MASK                        0xF00   /**< 供软件使用的 4 个可用位 */
#define EPTE_EMT_MASK                           0x38    /**< 期望内存类型（EMT）字段 */
#define EPTE_IGMT_MASK                          0x40    /**< 忽略内存类型（IGMT）字段 */
#define EPTE_AVAIL1_SHIFT                       8       /**< 可用位字段的移位 */
#define EPTE_EMT_SHIFT                          3       /**< EMT 字段的移位 */
#define EPTE_IGMT_SHIFT                         6       /**< IGMT 字段的移位 */
/** @} */

/*
 * Exit Reasons
 */
/** @name VM EXIT 原因编号
 * @details 取自 VMCS 的 VM-Exit Reason 字段低 16 位，编号含义见 Intel
 *          SDM 附录 C；未被本头文件列出的编号为保留或更高版本扩展。
 * @{
 */
#define VMX_EXIT_REASONS_FAILED_VMENTRY         0x80000000 /**< 置位表示 VM-entry 失败，低 16 位为入口失败原因 */

#define EXIT_REASON_EXCEPTION_NMI               0          /**< 异常或 NMI */
#define EXIT_REASON_EXTERNAL_INTERRUPT          1          /**< 外部中断 */
#define EXIT_REASON_TRIPLE_FAULT                2          /**< 三重故障 */
#define EXIT_REASON_INIT                        3          /**< INIT 信号 */
#define EXIT_REASON_SIPI                        4          /**< Startup IPI */
#define EXIT_REASON_IO_SMI                      5          /**< I/O 触发的 SMI */
#define EXIT_REASON_OTHER_SMI                   6          /**< 其它原因的 SMI */
#define EXIT_REASON_PENDING_VIRT_INTR           7          /**< 虚拟中断（寄存器丢失） */
#define EXIT_REASON_PENDING_VIRT_NMI            8          /**< 虚拟 NMI */
#define EXIT_REASON_TASK_SWITCH                 9          /**< 任务切换 */
#define EXIT_REASON_CPUID                       10         /**< CPUID */
#define EXIT_REASON_HLT                         12         /**< HLT */
#define EXIT_REASON_INVD                        13         /**< INVD */
#define EXIT_REASON_INVLPG                      14         /**< INVLPG */
#define EXIT_REASON_RDPMC                       15         /**< RDPMC */
#define EXIT_REASON_RDTSC                       16         /**< RDTSC */
#define EXIT_REASON_RSM                         17         /**< RSM */
#define EXIT_REASON_VMCALL                      18         /**< VMCALL */
#define EXIT_REASON_VMCLEAR                     19         /**< VMCLEAR */
#define EXIT_REASON_VMLAUNCH                    20         /**< VMLAUNCH */
#define EXIT_REASON_VMPTRLD                     21         /**< VMPTRLD */
#define EXIT_REASON_VMPTRST                     22         /**< VMPTRST */
#define EXIT_REASON_VMREAD                      23         /**< VMREAD */
#define EXIT_REASON_VMRESUME                    24         /**< VMRESUME */
#define EXIT_REASON_VMWRITE                     25         /**< VMWRITE */
#define EXIT_REASON_VMXOFF                      26         /**< VMXOFF */
#define EXIT_REASON_VMXON                       27         /**< VMXON */
#define EXIT_REASON_CR_ACCESS                   28         /**< 控制寄存器访问 */
#define EXIT_REASON_DR_ACCESS                   29         /**< 调试寄存器访问 */
#define EXIT_REASON_IO_INSTRUCTION              30         /**< I/O 指令 */
#define EXIT_REASON_MSR_READ                    31         /**< RDMSR */
#define EXIT_REASON_MSR_WRITE                   32         /**< WRMSR */
#define EXIT_REASON_INVALID_GUEST_STATE         33         /**< VM-entry 失败：客户机状态非法 */
#define EXIT_REASON_MSR_LOADING                 34         /**< VM-entry 失败：MSR 载入 */
#define EXIT_REASON_MWAIT_INSTRUCTION           36         /**< MWAIT */
#define EXIT_REASON_MONITOR_TRAP_FLAG           37         /**< 监控陷阱标志 MTF */
#define EXIT_REASON_MONITOR_INSTRUCTION         39         /**< MONITOR */
#define EXIT_REASON_PAUSE_INSTRUCTION           40         /**< PAUSE */
#define EXIT_REASON_MCE_DURING_VMENTRY          41         /**< VM-entry 期间发生机器检查 */
#define EXIT_REASON_TPR_BELOW_THRESHOLD         43         /**< TPR 低于阈值 */
#define EXIT_REASON_APIC_ACCESS                 44         /**< APIC 访问 */
#define EXIT_REASON_EPT_VIOLATION               48         /**< EPT 违例 */
#define EXIT_REASON_EPT_MISCONFIG               49         /**< EPT 表项配置错误 */
#define EXIT_REASON_RDTSCP                      51         /**< RDTSCP */
#define EXIT_REASON_WBINVD                      54         /**< WBINVD */
#define EXIT_REASON_XSETBV                      55         /**< XSETBV */
/** @} */

/*
 * Interruption-information format
 */
/** @name 中断信息字段（VM-entry 与 VM-exit 共用）格式
 * @{
 */
#define INTR_INFO_VECTOR_MASK                   0xff       /* 7:0 */
#define INTR_INFO_INTR_TYPE_MASK                0x700      /* 10:8 */
#define INTR_INFO_DELIVER_CODE_MASK             0x800      /* 11 */
#define INTR_INFO_NMI_UNBLOCKED_BY_IRET         0x1000     /* 12 */
#define INTR_INFO_VALID_MASK                    0x80000000 /* 31 */
#define INTR_INFO_RESVD_BITS_MASK               0x7ffff000
/** @} */

/*
 * Exit Qualifications for MOV for Control Register Access
 */
/** @name CR 访问退出的资格字段位段
 * @{
 */
/* 3:0 - control register number (CRn) */
#define VMX_CONTROL_REG_ACCESS_NUM              0xf
/* 5:4 - access type (CR write, CR read, CLTS, LMSW) */
#define VMX_CONTROL_REG_ACCESS_TYPE             0x30
/* 10:8 - general purpose register operand */
#define VMX_CONTROL_REG_ACCESS_GPR              0xf00
/** @} */

/** @name CR 访问类型取值（对应字段位 5:4）
 * @{
 */
#define VMX_CONTROL_REG_ACCESS_TYPE_MOV_TO_CR   (0 << 4)   /**< MOV 写 CRn */
#define VMX_CONTROL_REG_ACCESS_TYPE_MOV_FROM_CR (1 << 4)   /**< MOV 读 CRn */
#define VMX_CONTROL_REG_ACCESS_TYPE_CLTS        (2 << 4)   /**< CLTS */
#define VMX_CONTROL_REG_ACCESS_TYPE_LMSW        (3 << 4)   /**< LMSW */
/** @} */

/** @name CR 访问指令的通用寄存器编号（对应字段位 10:8）
 * @{
 */
#define VMX_CONTROL_REG_ACCESS_GPR_EAX          (0 << 8)   /**< 操作数为 RAX/EAX */
#define VMX_CONTROL_REG_ACCESS_GPR_ECX          (1 << 8)   /**< 操作数为 RCX/ECX */
#define VMX_CONTROL_REG_ACCESS_GPR_EDX          (2 << 8)   /**< 操作数为 RDX/EDX */
#define VMX_CONTROL_REG_ACCESS_GPR_EBX          (3 << 8)   /**< 操作数为 RBX/EBX */
#define VMX_CONTROL_REG_ACCESS_GPR_ESP          (4 << 8)   /**< 操作数为 RSP/ESP */
#define VMX_CONTROL_REG_ACCESS_GPR_EBP          (5 << 8)   /**< 操作数为 RBP/EBP */
#define VMX_CONTROL_REG_ACCESS_GPR_ESI          (6 << 8)   /**< 操作数为 RSI/ESI */
#define VMX_CONTROL_REG_ACCESS_GPR_EDI          (7 << 8)   /**< 操作数为 RDI/EDI */
#define VMX_CONTROL_REG_ACCESS_GPR_R8           (8 << 8)   /**< 操作数为 R8 */
#define VMX_CONTROL_REG_ACCESS_GPR_R9           (9 << 8)   /**< 操作数为 R9 */
#define VMX_CONTROL_REG_ACCESS_GPR_R10          (10 << 8)  /**< 操作数为 R10 */
#define VMX_CONTROL_REG_ACCESS_GPR_R11          (11 << 8)  /**< 操作数为 R11 */
#define VMX_CONTROL_REG_ACCESS_GPR_R12          (12 << 8)  /**< 操作数为 R12 */
#define VMX_CONTROL_REG_ACCESS_GPR_R13          (13 << 8)  /**< 操作数为 R13 */
#define VMX_CONTROL_REG_ACCESS_GPR_R14          (14 << 8)  /**< 操作数为 R14 */
#define VMX_CONTROL_REG_ACCESS_GPR_R15          (15 << 8)  /**< 操作数为 R15 */
/** @} */

/*
 * Access Rights
 */
/** @name 段访问权限（access rights）字段的位段
 * @{
 */
#define X86_SEG_AR_SEG_TYPE                     0xf        /* 3:0, segment type */
#define X86_SEG_AR_DESC_TYPE                    (1u << 4)  /* 4, descriptor type */
#define X86_SEG_AR_DPL                          0x60       /* 6:5, descriptor privilege level */
#define X86_SEG_AR_SEG_PRESENT                  (1u << 7)  /* 7, segment present */
#define X86_SEG_AR_AVL                          (1u << 12) /* 12, available for system software */
#define X86_SEG_AR_CS_LM_ACTIVE                 (1u << 13) /* 13, long mode active (CS only) */
#define X86_SEG_AR_DEF_OP_SIZE                  (1u << 14) /* 14, default operation size */
#define X86_SEG_AR_GRANULARITY                  (1u << 15) /* 15, granularity */
#define X86_SEG_AR_SEG_UNUSABLE                 (1u << 16) /* 16, segment unusable */
/** @} */

/** @brief IA32_VMX_EPT_VPID_CAP 的值，EPT 与 VPID 能力位掩码 */
extern uint64_t vmx_ept_vpid_cap;

/** @name 由 EPT/VPID 能力掩码派生的特性判定宏
 * @{
 */
#define cpu_has_vmx_ept_wl4_supported         (vmx_ept_vpid_cap & VMX_EPT_WALK_LENGTH_4_SUPPORTED)
#define cpu_has_vmx_ept_mt_uc                 (vmx_ept_vpid_cap & VMX_EPT_MEMORY_TYPE_UC)
#define cpu_has_vmx_ept_mt_wb                 (vmx_ept_vpid_cap & VMX_EPT_MEMORY_TYPE_WB)
#define cpu_has_vmx_ept_2MB                   (vmx_ept_vpid_cap & VMX_EPT_SUPERPAGE_2MB)
#define cpu_has_vmx_invept                    (vmx_ept_vpid_cap & VMX_EPT_INVEPT_INSTRUCTION)
#define cpu_has_vmx_ept_invept_single_context (vmx_ept_vpid_cap & VMX_EPT_INVEPT_SINGLE_CONTEXT)
#define cpu_has_vmx_ept_invept_all_context    (vmx_ept_vpid_cap & VMX_EPT_INVEPT_ALL_CONTEXT)
/** @} */

/** @name INVEPT 指令的类型操作数
 * @{
 */
#define INVEPT_SINGLE_CONTEXT                 1           /**< 仅失效指定 EPTP 对应的上下文 */
#define INVEPT_ALL_CONTEXT                    2           /**< 失效全部 EPT 上下文 */
/** @} */

/** @brief INVEPT 指令的内存操作数描述符（16 字节） */
struct invept_desc {
    uint64_t eptp;    /**< 待失效的 EPT 页表指针 */
    uint64_t reserved; /**< 保留字段，必须为 0 */
} __attribute__((packed));

/** @name VPID 失效能力判定宏
 * @{
 */
#define cpu_has_vmx_vpid_invvpid_individual_addr                 (vmx_ept_vpid_cap & VMX_VPID_INVVPID_INDIVIDUAL_ADDR)
#define cpu_has_vmx_vpid_invvpid_single_context                  (vmx_ept_vpid_cap & VMX_VPID_INVVPID_SINGLE_CONTEXT)
#define cpu_has_vmx_vpid_invvpid_single_context_retaining_global (vmx_ept_vpid_cap & VMX_VPID_INVVPID_SINGLE_CONTEXT_RETAINING_GLOBAL)
/** @} */

/** @name INVVPID 指令的类型操作数
 * @{
 */
#define INVVPID_INDIVIDUAL_ADDR                                  0 /**< 按逻辑地址失效单个 VPID 的表项 */
#define INVVPID_SINGLE_CONTEXT                                   1 /**< 失效单个 VPID 的全部表项 */
#define INVVPID_ALL_CONTEXT                                      2 /**< 失效所有 VPID 的表项 */
#define INVVPID_SINGLE_CONTEXT_RETAINING_GLOBAL                  3 /**< 失效单个 VPID 的非全局表项 */
/** @} */

/** @name 异常表 fixup 段的汇编伪指令
 * @{
 */
#define __FIXUP_ALIGN                                            ".align 8" /**< fixup 代码段的对齐伪指令 */
#define __FIXUP_WORD                                             ".quad"    /**< 异常表项所使用的数据宽度伪指令 */
/** @} */

/**
 * @brief 执行 VMPTRLD 指令，装载指定 VMCS 为当前 VMCS
 *
 * 内联汇编以栈变量 addr 的地址（%rcx）作为内存操作数，由 CPU 从中
 * 读出 VMCS 区域物理地址完成装载。
 *
 * @param addr 待装载 VMCS 区域的物理地址
 * @return 成功返回 0；ZF 置位返回 VMX_FAIL_VALID，CF 置位返回
 *         VMX_FAIL_INVALID；指令不可执行（#UD/#GP，经 fixup 表处理）
 *         返回 VMX_FAIL_UD_GF
 */
static inline int __vmptrld(uint64_t addr)
{
    int rc = 0;

    asm volatile("1: vmptrld (%1) \n\t"
                 "jz 5f\n"
                 "jc 2f\n"
                 "jmp 3f\n"
                 "5:sub $%c4, %0\n"
                 "jmp  3f\n"
                 "2:sub  $%c3, %0\n"
                 "3:\n"
                 ".section .fixup,\"ax\"\n"
                 "4:sub $%c5, %0 ; jmp 3b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,4b\n"
                 ".previous\n"
                 : "=a"(rc)
                 : "c"(&addr), "0"(0), "i"(-VMX_FAIL_INVALID), "i"(-VMX_FAIL_VALID), "i"(-VMX_FAIL_UD_GF)
                 : "memory", "cc");

    return rc;
}

/**
 * @brief 执行 VMPTRST 指令，获取当前 VMCS 的物理地址
 *
 * @return 当前处于 current 状态的 VMCS 区域物理地址；不存在当前 VMCS
 *         或指令不可执行（#UD，经 fixup 表处理）时返回 0
 *
 * @details 指令的错误码只写入内部变量 rc，未传递给调用者，
 *          调用者只能通过返回值是否为 0 间接判断。
 */
static inline uint64_t __vmptrst(void)
{
    uint64_t addr = 0;
    int      rc   = VMM_OK;

    asm volatile("1: vmptrst %1 \n\t"
                 "2:\n"
                 ".section .fixup,\"ax\"\n"
                 "3: sub $%c2, %0 ; jmp 2b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,3b\n"
                 ".previous\n"
                 : "=q"(rc), "=m"(addr)
                 : "i"(-VMX_FAIL_UD_GF)
                 : "memory");

    return addr;
}

/**
 * @brief 执行 VMCLEAR 指令，使指定 VMCS 变为非活跃状态
 *
 * 内联汇编以栈变量 addr 的地址（%rcx）作为内存操作数，由 CPU 从中
 * 读出待清除的 VMCS 区域物理地址。
 *
 * @param addr 待清除 VMCS 区域的物理地址
 * @return 成功返回 VMM_OK；ZF 置位返回 VMX_FAIL_VALID，CF 置位返回
 *         VMX_FAIL_INVALID；指令不可执行（#UD/#GP，经 fixup 表处理）
 *         返回 VMX_FAIL_UD_GF
 */
static inline int __vmpclear(uint64_t addr)
{
    int rc = VMM_OK;

    asm volatile("1: vmclear (%1) \n\t"
                 "jz 5f\n"
                 "jc 2f\n"
                 "jmp 3f\n"
                 "5:sub $%c4, %0\n"
                 "jmp  3f\n"
                 "2:sub  $%c3, %0\n"
                 "3:\n"
                 ".section .fixup,\"ax\"\n"
                 "4:sub $%c5, %0 ; jmp 3b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,4b\n"
                 ".previous\n"
                 : "=a"(rc)
                 : "c"(&addr), "0"(0), "i"(-VMX_FAIL_INVALID), "i"(-VMX_FAIL_VALID), "i"(-VMX_FAIL_UD_GF)
                 : "memory", "cc");

    return rc;
}

/**
 * @brief 执行 VMREAD 指令，读取当前 VMCS 的指定字段
 *
 * @param field VMCS 字段编码（区分 32 位与 64 位字段域）
 * @param value 输出：读取到的字段值，仅在读取成功时被写入
 * @return 成功返回 VMM_OK；ZF 置位返回 VMX_FAIL_VALID，CF 置位返回
 *         VMX_FAIL_INVALID；指令不可执行（#UD/#GP，经 fixup 表处理）
 *         返回 VMX_FAIL_UD_GF
 */
static inline int __vmread(uint64_t field, uint64_t *value)
{
    uint64_t edx;
    int      rc = VMM_OK;

    asm volatile("1: vmread %2, %1\n\t"
                 "jz 5f\n"
                 "jc 2f\n"
                 "jmp 3f\n"
                 "5:sub $%c4, %0\n"
                 "jmp  3f\n"
                 "2:sub  $%c3, %0\n"
                 "3:\n"
                 ".section .fixup,\"ax\"\n"
                 "4:sub $%c5, %0 ; jmp 3b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,4b\n"
                 ".previous\n"
                 : "=r"(rc), "=r"(edx)
                 : "r"(field), "i"(-VMX_FAIL_INVALID), "i"(-VMX_FAIL_VALID), "i"(-VMX_FAIL_UD_GF), "0"(0)
                 : "memory", "cc");

    if (!rc) {
        *value = edx;
    }

    return rc;
}

/**
 * @brief 执行 VMWRITE 指令，写当前 VMCS 的指定字段
 *
 * @param field VMCS 字段编码（区分 32 位与 64 位字段域）
 * @param value 写入该字段的新值
 * @return 成功返回 VMM_OK；ZF 置位返回 VMX_FAIL_VALID，CF 置位返回
 *         VMX_FAIL_INVALID；指令不可执行（#UD/#GP，经 fixup 表处理）
 *         返回 VMX_FAIL_UD_GF
 */
static inline int __vmwrite(uint64_t field, uint64_t value)
{
    int rc = VMM_OK;
    asm volatile("1: vmwrite %1, %2\n"
                 "jz 5f\n"
                 "jc 2f\n"
                 "jmp 3f\n"
                 "5:sub $%c4, %0\n"
                 "jmp  3f\n"
                 "2:sub  $%c3, %0\n"
                 "3:\n"
                 ".section .fixup,\"ax\"\n"
                 "4:sub $%c5, %0 ; jmp 3b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,4b\n"
                 ".previous\n"
                 : "=qm"(rc)
                 : "r"(value), "r"(field), "i"(-VMX_FAIL_INVALID), "i"(-VMX_FAIL_VALID), "i"(-VMX_FAIL_UD_GF)
                 : "memory");

    return rc;
}

/**
 * @brief 安全读取当前 VMCS 字段，错误码通过出参回传
 *
 * @param field VMCS 字段编码
 * @param error 输出：__vmread 的返回码，读取成功时写入 0
 * @return 读取成功返回字段值；读取失败返回 0（此时 *error 非 0）
 */
static inline uint64_t __vmread_safe(uint64_t field, int *error)
{
    uint64_t ecx;
    int      rc;

    if ((rc = __vmread(field, &ecx)) != VMM_OK) {
        *error = rc;
        return 0;
    }

    *error = 0;

    return ecx;
}

/**
 * @brief 读取当前 VMCS 字段的便捷封装（VMCS Read）
 *
 * @param field VMCS 字段编码
 * @return 读取成功返回字段值；读取失败返回 0，错误码被丢弃
 */
static inline uint64_t vmr(uint64_t field)
{
    int      rc;
    uint64_t val;
    val = __vmread_safe(field, &rc);
    return rc ? 0 : val;
}

/**
 * @brief 置位当前 VMCS 指定字段中的某一位
 *
 * 先读字段原值，再写回按 (1UL << bit) 合并后的值。
 *
 * @param field VMCS 字段编码
 * @param bit 待置位的位序号（相对字段最低位，从 0 开始）
 * @return 全部读写成功返回 VMM_OK；否则返回 __vmread 或 __vmwrite
 *         的错误码
 */
static inline int __vm_set_bit(uint64_t field, uint32_t bit)
{
    uint64_t value;
    int      rc = VMM_OK;

    if ((rc = __vmread(field, &value)) != VMM_OK) {
        return rc;
    }

    if ((rc = __vmwrite(field, value | (1UL << bit))) != VMM_OK) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 清除当前 VMCS 指定字段中的某一位
 *
 * 先读字段原值，再写回按 ~(1UL << bit) 掩码后的值。
 *
 * @param field VMCS 字段编码
 * @param bit 待清除的位序号（相对字段最低位，从 0 开始）
 * @return 全部读写成功返回 VMM_OK；否则返回 __vmread 或 __vmwrite
 *         的错误码
 */
static inline int __vm_clear_bit(uint64_t field, uint32_t bit)
{
    uint64_t value;
    int      rc = VMM_OK;

    if ((rc = __vmread(field, &value)) != VMM_OK) {
        return rc;
    }

    if ((rc = __vmwrite(field, value & ~(1UL << bit))) != VMM_OK) {
        return rc;
    }

    return VMM_OK;
}

/**
 * @brief 执行 VMXOFF 指令，使当前处理器退出 VMX 操作模式
 *
 * 无返回值、不检查错误：按 Intel SDM 定义，在非 VMX root 操作下执行将
 * 产生无效操作码异常（#UD）。本仓库当前未见调用者。
 */
static inline void __vmxoff(void)
{
    asm volatile("vmxoff\n" : : : "memory");
}

/**
 * @brief 执行 VMXON 指令，使当前处理器进入 VMX 操作模式
 *
 * 内联汇编以栈变量 addr 的地址（%rcx）作为内存操作数，由 CPU 从中
 * 读出 VMXON 区域物理地址；调用前该区域首个 32 位须写入 VMCS
 * 修订标识。
 *
 * @param addr VMXON 区域的物理地址
 * @return 成功返回 VMM_OK；ZF 置位返回 VMX_FAIL_VALID，CF 置位返回
 *         VMX_FAIL_INVALID；指令不可执行（#UD/#GP，经 fixup 表处理，
 *         通常由 CR4.VMXE 未置位引起）返回 VMX_FAIL_UD_GF
 */
static inline int __vmxon(uint64_t addr)
{
    int rc = VMM_OK;

    asm volatile("1: vmxon (%1)\n"
                 "jz 5f\n"
                 "jc 2f\n"
                 "jmp 3f\n"
                 "5:sub $%c4, %0\n"
                 "jmp  3f\n"
                 "2:sub  $%c3, %0\n"
                 "3:\n"
                 ".section .fixup,\"ax\"\n"
                 "4:sub $%c5, %0 ; jmp 3b\n"
                 ".previous\n"
                 ".section __ex_table,\"a\"\n"
                 "   "__FIXUP_ALIGN
                 "\n"
                 "   "__FIXUP_WORD
                 " 1b,4b\n"
                 ".previous\n"
                 : "=a"(rc)
                 : "c"(&addr), "0"(0), "i"(-VMX_FAIL_INVALID), "i"(-VMX_FAIL_VALID), "i"(-VMX_FAIL_UD_GF)
                 : "memory");

    return rc;
}

/**
 * @name EPT violation 的 exit qualification 位定义
 * @{
 *
 * 复刻 Intel SDM 中 EPT violation 退出时 VMCS exit qualification 字段的位
 * 定义：0–2 位表示引发违例的访问类型，3–5 位为对应的 effective 访问标志，
 * 7–8 位与客户机线性地址（GLA）相关。EFFECTIVE_* 与 GLA_FAULT 沿用宏的
 * 英文原名，精确语义以 Intel SDM 的 EPT violation qualification 表为准。
 * vmx_intercept.h 中另有 VMX_EPTV_GUEST_LINEAR_ADDRESS_* 两个同位宏。
 * 本组宏在当前仓库中未见使用者。
 */
#define _EPT_READ_VIOLATION   0                        /**< 位号：数据读引发 EPT 违例 */
#define EPT_READ_VIOLATION    (1UL << _EPT_READ_VIOLATION) /**< 数据读引发 EPT 违例 */
#define _EPT_WRITE_VIOLATION  1                        /**< 位号：数据写引发 EPT 违例 */
#define EPT_WRITE_VIOLATION   (1UL << _EPT_WRITE_VIOLATION) /**< 数据写引发 EPT 违例 */
#define _EPT_EXEC_VIOLATION   2                        /**< 位号：取指引发 EPT 违例 */
#define EPT_EXEC_VIOLATION    (1UL << _EPT_EXEC_VIOLATION) /**< 取指引发 EPT 违例 */
#define _EPT_EFFECTIVE_READ   3                        /**< 位号：有效读（effective read） */
#define EPT_EFFECTIVE_READ    (1UL << _EPT_EFFECTIVE_READ) /**< 有效读（effective read） */
#define _EPT_EFFECTIVE_WRITE  4                        /**< 位号：有效写（effective write） */
#define EPT_EFFECTIVE_WRITE   (1UL << _EPT_EFFECTIVE_WRITE) /**< 有效写（effective write） */
#define _EPT_EFFECTIVE_EXEC   5                        /**< 位号：有效执行（effective execute） */
#define EPT_EFFECTIVE_EXEC    (1UL << _EPT_EFFECTIVE_EXEC) /**< 有效执行（effective execute） */
#define _EPT_GLA_VALID        7                        /**< 位号：客户机线性地址（GLA）字段有效 */
#define EPT_GLA_VALID         (1UL << _EPT_GLA_VALID)  /**< GLA 字段有效 */
#define _EPT_GLA_FAULT        8                        /**< 位号：与 GLA 翻译相关（宏名沿用英文原名，见 Intel SDM） */
#define EPT_GLA_FAULT         (1UL << _EPT_GLA_FAULT)  /**< GLA 相关标志（语义见 Intel SDM） */
/** @} */

#define EPT_PAGETABLE_ENTRIES 512                      /**< 一张 EPT 页表页含 512 项（9 位索引），未见使用 */

/** @brief vCPU 硬件上下文（定义见 cpu_vm.h）的前向声明 */
struct vcpu_hw_context;
/** @brief CPU 特性信息结构（定义见 x86 相关头文件）的前向声明 */
struct cpuinfo_x86;

/**
 * @brief 在当前 CPU 上初始化 Intel VMX 支持
 *
 * 校验 CPU 具备硬件虚拟化能力与 EPT/VPID 支持，按 MSR_IA32_VMX_CR0/CR4_FIXED0
 * 与 FIXED1 校正 CR0、CR4，检查 IA32_FEATURE_CONTROL 的锁定与 VMXON 允许位，
 * 分配 VMXON 区域并执行 VMXON 使处理器进入 VMX 操作模式。
 *
 * @param cpuinfo 当前 CPU 的特性信息（依据 hw_virt_available 判断 VMX 可用性）
 * @return 成功返回 VMM_OK；CPU 缺少 VMX 特性或启用 VMX 过程中任一步失败
 *         返回 VMM_ERR_FAIL
 */
extern int __init intel_init(struct cpuinfo_x86 *cpuinfo);
/**
 * @brief 为指定 vCPU 建立 VMX 运行环境（创建并初始化 VMCS）
 *
 * 分配 VMCS 并换算其物理地址，依次执行 VMCLEAR 与 VMPTRLD，填充 VMCS
 * 控制项与复位状态，最后设置 vcpu_run/vcpu_exit 回调。
 *
 * @param context 待设置的 vCPU 硬件上下文，成功后其 vmcs、vmcs_pa、
 *                vmcs_state 与运行回调被填写
 * @return 成功返回 VMM_OK；VMCS 分配失败返回 VMM_ERR_NOMEM；物理地址
 *         转换失败返回 VMM_ERR_INVALID；VMCLEAR/VMPTRLD 失败返回
 *         VMM_ERR_ACCESS；VMCS 控制项设置失败返回相应的错误码
 */
extern int        intel_setup_vm_control(struct vcpu_hw_context *context);

#endif /* __VMX_H__ */
