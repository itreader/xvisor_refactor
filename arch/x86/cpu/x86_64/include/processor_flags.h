/**
 * @file processor_flags.h
 * @brief x86 控制寄存器与 EFLAGS 的位定义及 Cyrix 配置寄存器索引
 *
 * @details 以宏的形式给出 EFLAGS、CR0、CR3、CR4 与 CR8 各有效位的掩码，
 *          供 C 代码与汇编代码共同使用：Xvisor 在切换宿主与客户机上下文、
 *          开关分页与 VMX 扩展、伪造或校验客户机标志位时都依赖这些常量；
 *          文件末尾另附 NSC/Cyrix CPU 配置寄存器（PCR、GCR、CCR、DIR、ARR、
 *          RCR）的索引号。AMD 与 Transmeta 的配置 MSR 未在此列出，
 *          参见 cpu_msr.h。
 *
 * 取自 Linux 内核 arch/x86/include/uapi/asm/processor-flags.h。
 */
#ifndef _UAPI_ASM_X86_PROCESSOR_FLAGS_H
#define _UAPI_ASM_X86_PROCESSOR_FLAGS_H

/** @name EFLAGS 标志位
 * @{
 */
#define X86_EFLAGS_CF      0x00000001 /**< 进位标志 CF */
#define X86_EFLAGS_BIT1    0x00000002 /**< 位 1，恒为 1 */
#define X86_EFLAGS_PF      0x00000004 /**< 奇偶标志 PF */
#define X86_EFLAGS_AF      0x00000010 /**< 辅助进位标志 AF */
#define X86_EFLAGS_ZF      0x00000040 /**< 零标志 ZF */
#define X86_EFLAGS_SF      0x00000080 /**< 符号标志 SF */
#define X86_EFLAGS_TF      0x00000100 /**< 陷阱标志 TF（单步调试） */
#define X86_EFLAGS_IF      0x00000200 /**< 中断允许标志 IF */
#define X86_EFLAGS_DF      0x00000400 /**< 方向标志 DF */
#define X86_EFLAGS_OF      0x00000800 /**< 溢出标志 OF */
#define X86_EFLAGS_IOPL    0x00003000 /**< IO 特权级 IOPL 字段掩码 */
#define X86_EFLAGS_NT      0x00004000 /**< 嵌套任务标志 NT */
#define X86_EFLAGS_RF      0x00010000 /**< 恢复标志 RF */
#define X86_EFLAGS_VM      0x00020000 /**< 虚拟 8086 模式标志 VM */
#define X86_EFLAGS_AC      0x00040000 /**< 对齐检查标志 AC */
#define X86_EFLAGS_VIF     0x00080000 /**< 虚拟中断标志 VIF */
#define X86_EFLAGS_VIP     0x00100000 /**< 虚拟中断挂起标志 VIP */
#define X86_EFLAGS_ID      0x00200000 /**< ID 标志，置位表示支持 CPUID */
/** @} */

/** @name CR0 基本控制位
 * @{
 */
#define X86_CR0_PE         0x00000001 /**< 保护启用 PE */
#define X86_CR0_MP         0x00000002 /**< 监视协处理器 MP */
#define X86_CR0_EM         0x00000004 /**< 协处理器模拟 EM */
#define X86_CR0_TS         0x00000008 /**< 任务已切换 TS */
#define X86_CR0_ET         0x00000010 /**< 扩展类型 ET */
#define X86_CR0_NE         0x00000020 /**< 数值错误报告 NE */
#define X86_CR0_WP         0x00010000 /**< 写保护 WP */
#define X86_CR0_AM         0x00040000 /**< 对齐掩码 AM */
#define X86_CR0_NW         0x20000000 /**< 非直通写 NW */
#define X86_CR0_CD         0x40000000 /**< 缓存禁止 CD */
#define X86_CR0_PG         0x80000000 /**< 分页启用 PG */
/** @} */

/** @name CR3 页表基址与缓存控制位
 * @{
 */
#define X86_CR3_PWT        0x00000008 /**< 页写直通 PWT */
#define X86_CR3_PCD        0x00000010 /**< 页缓存禁止 PCD */
#define X86_CR3_PCID_MASK  0x00000fff /**< 进程上下文标识符 PCID 字段掩码 */
/** @} */

/** @name CR4 处理器特性使能位
 * @{
 */
#define X86_CR4_VME        0x00000001 /**< 启用虚拟 8086 模式扩展 */
#define X86_CR4_PVI        0x00000002 /**< 启用虚拟中断标志（VME 配合） */
#define X86_CR4_TSD        0x00000004 /**< 禁止特权级 3 读取时间戳计数器 */
#define X86_CR4_DE         0x00000008 /**< 启用调试扩展 */
#define X86_CR4_PSE        0x00000010 /**< 启用页大小扩展（2MB 大页） */
#define X86_CR4_PAE        0x00000020 /**< 启用物理地址扩展 */
#define X86_CR4_MCE        0x00000040 /**< 启用机器检查异常 */
#define X86_CR4_PGE        0x00000080 /**< 启用全局页（不随 TLB 刷新失效） */
#define X86_CR4_PCE        0x00000100 /**< 允许特权级 3 读取性能计数器 */
#define X86_CR4_OSFXSR     0x00000200 /**< 启用快速 FXSAVE/FXRSTOR */
#define X86_CR4_OSXMMEXCPT 0x00000400 /**< 启用未屏蔽的 SSE 异常 */
#define X86_CR4_VMXE       0x00002000 /**< 启用 VMX 虚拟化（VT-x） */
#define X86_CR4_RDWRGSFS   0x00010000 /**< 允许特权级 3 使用 RD/WR GS、FS 基址 */
#define X86_CR4_PCIDE      0x00020000 /**< 启用 PCID 支持 */
#define X86_CR4_OSXSAVE    0x00040000 /**< 启用 XSAVE 与 XRSTOR */
#define X86_CR4_SMEP       0x00100000 /**< 启用 SMEP（禁止用户态取指执行内核代码） */
#define X86_CR4_SMAP       0x00200000 /**< 启用 SMAP（禁止用户态页被内核访问） */
/** @} */

/** @name CR8 任务优先级寄存器
 * @{
 */
#define X86_CR8_TPR        0x0000000F /**< 任务优先级寄存器 TPR 字段掩码 */
/** @} */

/** @name NSC 与 Cyrix CPU 配置寄存器索引
 * @{
 */
#define CX86_PCR0          0x20 /**< Cyrix 处理器配置寄存器 0 索引 */
#define CX86_GCR           0xb8 /**< Cyrix 全局配置寄存器索引 */
#define CX86_CCR0          0xc0 /**< Cyrix 芯片配置寄存器 0 索引 */
#define CX86_CCR1          0xc1 /**< Cyrix 芯片配置寄存器 1 索引 */
#define CX86_CCR2          0xc2 /**< Cyrix 芯片配置寄存器 2 索引 */
#define CX86_CCR3          0xc3 /**< Cyrix 芯片配置寄存器 3 索引 */
#define CX86_CCR4          0xe8 /**< Cyrix 芯片配置寄存器 4 索引 */
#define CX86_CCR5          0xe9 /**< Cyrix 芯片配置寄存器 5 索引 */
#define CX86_CCR6          0xea /**< Cyrix 芯片配置寄存器 6 索引 */
#define CX86_CCR7          0xeb /**< Cyrix 芯片配置寄存器 7 索引 */
#define CX86_PCR1          0xf0 /**< Cyrix 处理器配置寄存器 1 索引 */
#define CX86_DIR0          0xfe /**< Cyrix 地址映射寄存器 0 索引 */
#define CX86_DIR1          0xff /**< Cyrix 地址映射寄存器 1 索引 */
#define CX86_ARR_BASE      0xc4 /**< Cyrix 地址映射寄存器 ARR 起始索引 */
#define CX86_RCR_BASE      0xdc /**< Cyrix 区域控制寄存器 RCR 起始索引 */
/** @} */

#endif /* _UAPI_ASM_X86_PROCESSOR_FLAGS_H */
