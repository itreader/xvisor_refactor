/**
 * @file cpu_msr.h
 * @brief x86 模型专用寄存器（MSR）编号与其字段位定义
 *
 * @details 按厂商与架构分类登记 Xvisor 需要访问的 MSR 编号以及各寄存器内的
 *          位段宏：涵盖 x86-64 的 EFER、FS/GS/TSC_AUX，Intel 的 MTRR、PAT、
 *          SYSENTER 入口、机器检查（MCG 与每 bank 寄存器）、调试与最近分支
 *          记录、性能监控（P6、P4、Core 固定计数器）以及 VMX 使能所需的能力
 *          寄存器；另含 AMD K6/K7/K8/AMD64/Family 10h、Centaur、VIA、
 *          Transmeta、Geode 等平台专有 MSR。编号供 cpu_read_msr() 与
 *          cpu_write_msr() 等例程使用，本文件为 C 与汇编代码共用的纯宏定义头。
 *
 * 编号取自 Linux 内核 arch/x86/include/asm/msr-index.h。
 */

#ifndef __MSR_INDEX_H__
#define __MSR_INDEX_H__

/* CPU model specific register (MSR) numbers */

/** @name x86-64 专用 MSR 索引
 * @{
 */
#define MSR_EFER                                          0xc0000080 /**< 扩展特性寄存器 EFER */
#define MSR_STAR                                          0xc0000081 /**< 兼容模式下 SYSCALL 的 CS 与 RIP 目标 */
#define MSR_LSTAR                                         0xc0000082 /**< 长模式下 SYSCALL 的 RIP 目标 */
#define MSR_CSTAR                                         0xc0000083 /**< 兼容模式下 SYSCALL 的 RIP 目标（已废弃） */
#define MSR_SYSCALL_MASK                                  0xc0000084 /**< SYSCALL 进入时屏蔽的 EFLAGS 位 */
#define MSR_FS_BASE                                       0xc0000100 /**< 64 位 FS 段基址 */
#define MSR_GS_BASE                                       0xc0000101 /**< 64 位 GS 段基址 */
#define MSR_SHADOW_GS_BASE                                0xc0000102 /**< SWAPGS 指令交换用的 GS 影子基址 */
#define MSR_TSC_AUX                                       0xc0000103 /**< TSC 辅助寄存器（一般存放 CPU 号） */
/** @} */

/** @name EFER 位位置与启用掩码
 * @{
 */
#define _EFER_SCE                                         0 /**< EFER.SCE 位位置：启用 SYSCALL/SYSRET */
#define _EFER_LME                                         8 /**< EFER.LME 位位置：启用长模式 */
#define _EFER_LMA                                         10 /**< EFER.LMA 位位置：长模式已激活（只读） */
#define _EFER_NX                                          11 /**< EFER.NX 位位置：启用不可执行页保护 */
#define _EFER_SVME                                        12 /**< EFER.SVME 位位置：启用 AMD SVM */
#define _EFER_LMSLE                                       13 /**< EFER.LMSLE 位位置：AMD 长模式段限长校验 */
#define _EFER_FFXSE                                       14 /**< EFER.FFXSE 位位置：AMD 快速 FXSAVE/FXRSTOR */

#define EFER_SCE                                          (1 << _EFER_SCE) /**< EFER.SCE 启用掩码 */
#define EFER_LME                                          (1 << _EFER_LME) /**< EFER.LME 启用掩码 */
#define EFER_LMA                                          (1 << _EFER_LMA) /**< EFER.LMA 状态掩码 */
#define EFER_NX                                           (1 << _EFER_NX) /**< EFER.NX 启用掩码 */
#define EFER_SVME                                         (1 << _EFER_SVME) /**< EFER.SVME 启用掩码 */
#define EFER_LMSLE                                        (1 << _EFER_LMSLE) /**< EFER.LMSLE 启用掩码 */
#define EFER_FFXSE                                        (1 << _EFER_FFXSE) /**< EFER.FFXSE 启用掩码 */
/** @} */

/** @name Intel 通用 MSR（性能计数、MTRR 能力、SYSENTER 入口与机器检查全局）
 * @{
 */
#define MSR_IA32_PERFCTR0                                 0x000000c1 /**< IA32 性能计数器 0 */
#define MSR_IA32_PERFCTR1                                 0x000000c2 /**< IA32 性能计数器 1 */
#define MSR_FSB_FREQ                                      0x000000cd /**< 前端总线频率读数（P6 家族） */

#define MSR_MTRRcap                                       0x000000fe /**< MTRR 能力寄存器（可变范围个数等） */
#define MSR_IA32_BBL_CR_CTL                               0x00000119 /**< 杂项控制寄存器（早期 Pentium IV） */

#define MSR_IA32_SYSENTER_CS                              0x00000174 /**< SYSENTER 加载的 CS 选择子 */
#define MSR_IA32_SYSENTER_ESP                             0x00000175 /**< SYSENTER 加载的栈指针 */
#define MSR_IA32_SYSENTER_EIP                             0x00000176 /**< SYSENTER 加载的指令指针 */

#define MSR_IA32_MCG_CAP                                  0x00000179 /**< 机器检查全局能力寄存器 */
#define MSR_IA32_MCG_STATUS                               0x0000017a /**< 机器检查全局状态寄存器 */
#define MSR_IA32_MCG_CTL                                  0x0000017b /**< 机器检查全局控制寄存器 */

#define MSR_IA32_PEBS_ENABLE                              0x000003f1 /**< PEBS（基于采样的事件）记录使能 */
#define MSR_IA32_DS_AREA                                  0x00000600 /**< 调试区（DS Area）线性基址 */
#define MSR_IA32_TSC_DEADLINE                             0x000006e0 /**< TSC-Deadline 模式下的截止时刻 */
#define MSR_IA32_PERF_CAPABILITIES                        0x00000345 /**< 性能监控能力描述 */
/** @} */

/** @name 固定范围 MTRR 寄存器
 * @{
 */
#define MSR_MTRRfix64K_00000                              0x00000250 /**< 固定范围 MTRR：64KB @0x00000 */
#define MSR_MTRRfix16K_80000                              0x00000258 /**< 固定范围 MTRR：16KB @0x80000 */
#define MSR_MTRRfix16K_A0000                              0x00000259 /**< 固定范围 MTRR：16KB @0xA0000 */
#define MSR_MTRRfix4K_C0000                               0x00000268 /**< 固定范围 MTRR：4KB @0xC0000 */
#define MSR_MTRRfix4K_C8000                               0x00000269 /**< 固定范围 MTRR：4KB @0xC8000 */
#define MSR_MTRRfix4K_D0000                               0x0000026a /**< 固定范围 MTRR：4KB @0xD0000 */
#define MSR_MTRRfix4K_D8000                               0x0000026b /**< 固定范围 MTRR：4KB @0xD8000 */
#define MSR_MTRRfix4K_E0000                               0x0000026c /**< 固定范围 MTRR：4KB @0xE0000 */
#define MSR_MTRRfix4K_E8000                               0x0000026d /**< 固定范围 MTRR：4KB @0xE8000 */
#define MSR_MTRRfix4K_F0000                               0x0000026e /**< 固定范围 MTRR：4KB @0xF0000 */
#define MSR_MTRRfix4K_F8000                               0x0000026f /**< 固定范围 MTRR：4KB @0xF8000 */
#define MSR_MTRRdefType                                   0x000002ff /**< MTRR 默认内存类型 */
/** @} */

/** @name 调试控制与最近分支记录 MSR
 * @{
 */
#define MSR_IA32_DEBUGCTLMSR                              0x000001d9 /**< 调试控制寄存器 */
#define MSR_IA32_LASTBRANCHFROMIP                         0x000001db /**< 最近一次分支的来源指令指针 */
#define MSR_IA32_LASTBRANCHTOIP                           0x000001dc /**< 最近一次分支的目标指令指针 */
#define MSR_IA32_LASTINTFROMIP                            0x000001dd /**< 最近一次中断或异常的来源指令指针 */
#define MSR_IA32_LASTINTTOIP                              0x000001de /**< 最近一次中断或异常的目标指令指针 */
/** @} */

/** @name 可变范围 MTRR 基址与掩码寄存器
 * @{
 */
#define MSR_IA32_MTRR_PHYSBASE0                           0x00000200 /**< 可变范围 MTRR 0 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK0                           0x00000201 /**< 可变范围 MTRR 0 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE1                           0x00000202 /**< 可变范围 MTRR 1 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK1                           0x00000203 /**< 可变范围 MTRR 1 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE2                           0x00000204 /**< 可变范围 MTRR 2 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK2                           0x00000205 /**< 可变范围 MTRR 2 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE3                           0x00000206 /**< 可变范围 MTRR 3 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK3                           0x00000207 /**< 可变范围 MTRR 3 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE4                           0x00000208 /**< 可变范围 MTRR 4 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK4                           0x00000209 /**< 可变范围 MTRR 4 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE5                           0x0000020a /**< 可变范围 MTRR 5 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK5                           0x0000020b /**< 可变范围 MTRR 5 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE6                           0x0000020c /**< 可变范围 MTRR 6 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK6                           0x0000020d /**< 可变范围 MTRR 6 地址掩码与有效位 */
#define MSR_IA32_MTRR_PHYSBASE7                           0x0000020e /**< 可变范围 MTRR 7 物理基址与内存类型 */
#define MSR_IA32_MTRR_PHYSMASK7                           0x0000020f /**< 可变范围 MTRR 7 地址掩码与有效位 */
/** @} */

/** @name 页属性表 PAT MSR
 * @{
 */
#define MSR_IA32_CR_PAT                                   0x00000277 /**< 页属性表 PAT */
#define MSR_IA32_CR_PAT_RESET                             0x0007040600070406ULL /**< PAT 的上电复位值 */
/** @} */

/** @name 机器检查架构每 bank 控制、状态与索引宏
 * @{
 */
#define MSR_IA32_MC0_CTL                                  0x00000400 /**< 机器检查 bank0 控制寄存器 */
#define MSR_IA32_MC0_STATUS                               0x00000401 /**< 机器检查 bank0 状态寄存器 */
#define MSR_IA32_MC0_ADDR                                 0x00000402 /**< 机器检查 bank0 故障地址寄存器 */
#define MSR_IA32_MC0_MISC                                 0x00000403 /**< 机器检查 bank0 附加信息寄存器 */
#define MSR_IA32_MC0_CTL2                                 0x00000280 /**< 机器检查 bank0 控制寄存器 2（CMCI 阈值） */
#define CMCI_EN                                           (1UL << 30) /**< 纠正错误阈值中断（CMCI）使能位 */
#define CMCI_THRESHOLD_MASK                               0x7FFF /**< 纠正错误阈值计数字段掩码 */

#define MSR_IA32_MC1_CTL                                  0x00000404 /**< 机器检查 bank1 控制寄存器 */
#define MSR_IA32_MC1_CTL2                                 0x00000281 /**< 机器检查 bank1 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC1_STATUS                               0x00000405 /**< 机器检查 bank1 状态寄存器 */
#define MSR_IA32_MC1_ADDR                                 0x00000406 /**< 机器检查 bank1 故障地址寄存器 */
#define MSR_IA32_MC1_MISC                                 0x00000407 /**< 机器检查 bank1 附加信息寄存器 */

#define MSR_IA32_MC2_CTL                                  0x00000408 /**< 机器检查 bank2 控制寄存器 */
#define MSR_IA32_MC2_CTL2                                 0x00000282 /**< 机器检查 bank2 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC2_STATUS                               0x00000409 /**< 机器检查 bank2 状态寄存器 */
#define MSR_IA32_MC2_ADDR                                 0x0000040A /**< 机器检查 bank2 故障地址寄存器 */
#define MSR_IA32_MC2_MISC                                 0x0000040B /**< 机器检查 bank2 附加信息寄存器 */

#define MSR_IA32_MC3_CTL2                                 0x00000283 /**< 机器检查 bank3 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC3_CTL                                  0x0000040C /**< 机器检查 bank3 控制寄存器 */
#define MSR_IA32_MC3_STATUS                               0x0000040D /**< 机器检查 bank3 状态寄存器 */
#define MSR_IA32_MC3_ADDR                                 0x0000040E /**< 机器检查 bank3 故障地址寄存器 */
#define MSR_IA32_MC3_MISC                                 0x0000040F /**< 机器检查 bank3 附加信息寄存器 */

#define MSR_IA32_MC4_CTL2                                 0x00000284 /**< 机器检查 bank4 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC4_CTL                                  0x00000410 /**< 机器检查 bank4 控制寄存器 */
#define MSR_IA32_MC4_STATUS                               0x00000411 /**< 机器检查 bank4 状态寄存器 */
#define MSR_IA32_MC4_ADDR                                 0x00000412 /**< 机器检查 bank4 故障地址寄存器 */
#define MSR_IA32_MC4_MISC                                 0x00000413 /**< 机器检查 bank4 附加信息寄存器 */

#define MSR_IA32_MC5_CTL2                                 0x00000285 /**< 机器检查 bank5 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC5_CTL                                  0x00000414 /**< 机器检查 bank5 控制寄存器 */
#define MSR_IA32_MC5_STATUS                               0x00000415 /**< 机器检查 bank5 状态寄存器 */
#define MSR_IA32_MC5_ADDR                                 0x00000416 /**< 机器检查 bank5 故障地址寄存器 */
#define MSR_IA32_MC5_MISC                                 0x00000417 /**< 机器检查 bank5 附加信息寄存器 */

#define MSR_IA32_MC6_CTL2                                 0x00000286 /**< 机器检查 bank6 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC6_CTL                                  0x00000418 /**< 机器检查 bank6 控制寄存器 */
#define MSR_IA32_MC6_STATUS                               0x00000419 /**< 机器检查 bank6 状态寄存器 */
#define MSR_IA32_MC6_ADDR                                 0x0000041A /**< 机器检查 bank6 故障地址寄存器 */
#define MSR_IA32_MC6_MISC                                 0x0000041B /**< 机器检查 bank6 附加信息寄存器 */

#define MSR_IA32_MC7_CTL2                                 0x00000287 /**< 机器检查 bank7 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC7_CTL                                  0x0000041C /**< 机器检查 bank7 控制寄存器 */
#define MSR_IA32_MC7_STATUS                               0x0000041D /**< 机器检查 bank7 状态寄存器 */
#define MSR_IA32_MC7_ADDR                                 0x0000041E /**< 机器检查 bank7 故障地址寄存器 */
#define MSR_IA32_MC7_MISC                                 0x0000041F /**< 机器检查 bank7 附加信息寄存器 */

#define MSR_IA32_MC8_CTL2                                 0x00000288 /**< 机器检查 bank8 控制寄存器 2（CMCI 阈值） */
#define MSR_IA32_MC8_CTL                                  0x00000420 /**< 机器检查 bank8 控制寄存器 */
#define MSR_IA32_MC8_STATUS                               0x00000421 /**< 机器检查 bank8 状态寄存器 */
#define MSR_IA32_MC8_ADDR                                 0x00000422 /**< 机器检查 bank8 故障地址寄存器 */
#define MSR_IA32_MC8_MISC                                 0x00000423 /**< 机器检查 bank8 附加信息寄存器 */

#define MSR_IA32_MCx_CTL(x)                               (MSR_IA32_MC0_CTL + 4 * (x)) /**< 按 bank 号求 MCn_CTL 索引 */
#define MSR_IA32_MCx_STATUS(x)                            (MSR_IA32_MC0_STATUS + 4 * (x)) /**< 按 bank 号求 MCn_STATUS 索引 */
#define MSR_IA32_MCx_ADDR(x)                              (MSR_IA32_MC0_ADDR + 4 * (x)) /**< 按 bank 号求 MCn_ADDR 索引 */
#define MSR_IA32_MCx_MISC(x)                              (MSR_IA32_MC0_MISC + 4 * (x)) /**< 按 bank 号求 MCn_MISC 索引 */
/** @} */

/** @name P6 家族性能监控 MSR
 * @{
 */
#define MSR_P6_PERFCTR0                                   0x000000c1 /**< P6 性能计数器 0 */
#define MSR_P6_PERFCTR1                                   0x000000c2 /**< P6 性能计数器 1 */
#define MSR_P6_EVNTSEL0                                   0x00000186 /**< P6 事件选择寄存器 0 */
#define MSR_P6_EVNTSEL1                                   0x00000187 /**< P6 事件选择寄存器 1 */
/** @} */

/** @name CPUID 受限特性掩码 MSR
 * @{
 */
#define MSR_IA32_CPUID_FEATURE_MASK1                      0x00000478 /**< CPUID 受限特性掩码寄存器组 0 */
/** @} */

/** @name VMX 使能与 VMCS 能力 MSR
 * @{
 */
#define MSR_IA32_VMX_BASIC                                0x480 /**< VMX 基本能力：VMCS 修订号、区域大小、地址宽度等 */
#define MSR_IA32_VMX_PINBASED_CTLS                        0x481 /**< 基于引脚的执行控制允许值 */
#define MSR_IA32_VMX_PROCBASED_CTLS                       0x482 /**< 基于处理的执行控制允许值 */
#define MSR_IA32_VMX_EXIT_CTLS                            0x483 /**< VM-Exit 控制允许值 */
#define MSR_IA32_VMX_ENTRY_CTLS                           0x484 /**< VM-Entry 控制允许值 */
#define MSR_IA32_VMX_MISC                                 0x485 /**< VMX 杂项能力（活动区、MSR 存储次数等） */
#define MSR_IA32_VMX_CR0_FIXED0                           0x486 /**< VMX 操作下必须为 1 的 CR0 位 */
#define MSR_IA32_VMX_CR0_FIXED1                           0x487 /**< VMX 操作下必须为 0 的 CR0 位 */
#define MSR_IA32_VMX_CR4_FIXED0                           0x488 /**< VMX 操作下必须为 1 的 CR4 位 */
#define MSR_IA32_VMX_CR4_FIXED1                           0x489 /**< VMX 操作下必须为 0 的 CR4 位 */
#define MSR_IA32_VMX_PROCBASED_CTLS2                      0x48b /**< 二级基于处理的执行控制允许值 */
#define MSR_IA32_VMX_EPT_VPID_CAP                         0x48c /**< EPT 与 VPID 能力描述 */
#define MSR_IA32_VMX_TRUE_PINBASED_CTLS                   0x48d /**< 引脚执行控制的真实允许值（不含虚拟化保留位） */
#define MSR_IA32_VMX_TRUE_PROCBASED_CTLS                  0x48e /**< 处理执行控制的真实允许值 */
#define MSR_IA32_VMX_TRUE_EXIT_CTLS                       0x48f /**< VM-Exit 的真实允许值 */
#define MSR_IA32_VMX_TRUE_ENTRY_CTLS                      0x490 /**< VM-Entry 的真实允许值 */
#define MSR_IA32_VMX_VMFUNC                               0x491 /**< VMFUNC 支持的子功能位 */
#define IA32_FEATURE_CONTROL_MSR                          0x3a /**< 平台特性控制 MSR（BIOS 据此锁定 VMX 等能力） */
#define IA32_FEATURE_CONTROL_MSR_LOCK                     0x0001 /**< 特性控制 MSR 的锁定位 */
#define IA32_FEATURE_CONTROL_MSR_ENABLE_VMXON_INSIDE_SMX  0x0002 /**< 允许在 SMX 环境下执行 VMXON */
#define IA32_FEATURE_CONTROL_MSR_ENABLE_VMXON_OUTSIDE_SMX 0x0004 /**< 允许在 SMX 之外执行 VMXON */
#define IA32_FEATURE_CONTROL_MSR_SENTER_PARAM_CTL         0x7f00 /**< SENTER 参数控制字段 */
#define IA32_FEATURE_CONTROL_MSR_ENABLE_SENTER            0x8000 /**< 允许执行 GETSEC[SENTER] */
/** @} */

/** @name AMD K7 与 K8 MSR（列表不完整，完整清单见架构手册）
 * @{
 */
#define MSR_K7_EVNTSEL0                                   0xc0010000 /**< K7 事件选择寄存器 0 */
#define MSR_K7_PERFCTR0                                   0xc0010004 /**< K7 性能计数器 0 */
#define MSR_K7_EVNTSEL1                                   0xc0010001 /**< K7 事件选择寄存器 1 */
#define MSR_K7_PERFCTR1                                   0xc0010005 /**< K7 性能计数器 1 */
#define MSR_K7_EVNTSEL2                                   0xc0010002 /**< K7 事件选择寄存器 2 */
#define MSR_K7_PERFCTR2                                   0xc0010006 /**< K7 性能计数器 2 */
#define MSR_K7_EVNTSEL3                                   0xc0010003 /**< K7 事件选择寄存器 3 */
#define MSR_K7_PERFCTR3                                   0xc0010007 /**< K7 性能计数器 3 */
#define MSR_K8_TOP_MEM1                                   0xc001001a /**< K8 顶部内存边界 1（MMIO 分隔点） */
#define MSR_K7_CLK_CTL                                    0xc001001b /**< K7 时钟控制寄存器 */
#define MSR_K8_TOP_MEM2                                   0xc001001d /**< K8 顶部内存边界 2（MMIO 分隔点） */
#define MSR_K8_SYSCFG                                     0xc0010010 /**< K8 系统配置寄存器 */

#define K8_MTRRFIXRANGE_DRAM_ENABLE                       0x00040000 /**< MtrrFixDramEn 位：固定范围 MTRR 使能 */
#define K8_MTRRFIXRANGE_DRAM_MODIFY                       0x00080000 /**< MtrrFixDramModEn 位：固定范围 MTRR 允许修改 */
#define K8_MTRR_RDMEM_WRMEM_MASK                          0x18181818 /**< RdMem 与 WrMem 字段的组合掩码 */

#define MSR_K7_HWCR                                       0xc0010015 /**< K7 硬件配置寄存器 HWCR */
#define MSR_K8_HWCR                                       0xc0010015 /**< K8 硬件配置寄存器 HWCR（与 K7 同址） */
#define MSR_K7_FID_VID_CTL                                0xc0010041 /**< K7 FID/VID 频率与电压调节控制 */
#define MSR_K7_FID_VID_STATUS                             0xc0010042 /**< K7 FID/VID 当前频率与电压状态 */
#define MSR_K8_PSTATE_LIMIT                               0xc0010061 /**< K8 可用 P-state 数量上限 */
#define MSR_K8_PSTATE_CTRL                                0xc0010062 /**< K8 P-state 软件策略控制 */
#define MSR_K8_PSTATE_STATUS                              0xc0010063 /**< K8 当前 P-state 状态 */
#define MSR_K8_PSTATE0                                    0xc0010064 /**< K8 P-state 0 的频点与电压设定 */
#define MSR_K8_PSTATE1                                    0xc0010065 /**< K8 P-state 1 的频点与电压设定 */
#define MSR_K8_PSTATE2                                    0xc0010066 /**< K8 P-state 2 的频点与电压设定 */
#define MSR_K8_PSTATE3                                    0xc0010067 /**< K8 P-state 3 的频点与电压设定 */
#define MSR_K8_PSTATE4                                    0xc0010068 /**< K8 P-state 4 的频点与电压设定 */
#define MSR_K8_PSTATE5                                    0xc0010069 /**< K8 P-state 5 的频点与电压设定 */
#define MSR_K8_PSTATE6                                    0xc001006A /**< K8 P-state 6 的频点与电压设定 */
#define MSR_K8_PSTATE7                                    0xc001006B /**< K8 P-state 7 的频点与电压设定 */
#define MSR_K8_ENABLE_C1E                                 0xc0010055 /**< K8 C1E 深度睡眠使能 */
#define MSR_K8_VM_CR                                      0xc0010114 /**< K8 虚拟机控制寄存器（可禁止置位 SVME） */
#define MSR_K8_VM_HSAVE_PA                                0xc0010117 /**< K8 SVM 宿主状态保存区物理地址 */

#define MSR_K8_FEATURE_MASK                               0xc0011004 /**< K8 CPUID 特性限制掩码（标准功能） */
#define MSR_K8_EXT_FEATURE_MASK                           0xc0011005 /**< K8 CPUID 特性限制掩码（扩展功能） */

#define _K8_VMCR_SVME_DISABLE                             4 /**< VM_CR.SVME_DISABLE 位位置：禁止置位 EFER.SVME */
#define K8_VMCR_SVME_DISABLE                              (1 << _K8_VMCR_SVME_DISABLE) /**< VM_CR.SVME_DISABLE 掩码 */
/** @} */

/** @name AMD64 北桥与缓存配置 MSR
 * @{
 */
#define MSR_AMD64_NB_CFG                                  0xc001001f /**< AMD64 北桥配置寄存器 */
#define MSR_AMD64_DC_CFG                                  0xc0011022 /**< AMD64 数据缓存配置寄存器 */
#define AMD64_NB_CFG_CF8_EXT_ENABLE_BIT                   46 /**< NB_CFG 中启用 CF8 扩展访问的位位置 */
/** @} */

/** @name AMD Family 10h 机器检查 MSR
 * @{
 */
#define MSR_F10_MC4_MISC1                                 0xc0000408 /**< Family 10h 机器检查 bank4 杂项寄存器 1 */
#define MSR_F10_MC4_MISC2                                 0xc0000409 /**< Family 10h 机器检查 bank4 杂项寄存器 2 */
#define MSR_F10_MC4_MISC3                                 0xc000040A /**< Family 10h 机器检查 bank4 杂项寄存器 3 */
/** @} */

/** @name AMD Family 10h MMCONFIG 基址 MSR 字段
 * @{
 */
#define MSR_FAM10H_MMIO_CONF_BASE                         0xc0010058 /**< Family 10h MMCONFIG 基址与总线范围控制 */
#define FAM10H_MMIO_CONF_ENABLE                           (1 << 0) /**< MMIO 配置空间访问使能位 */
#define FAM10H_MMIO_CONF_BUSRANGE_MASK                    0xf /**< 总线范围位数字段掩码 */
#define FAM10H_MMIO_CONF_BUSRANGE_SHIFT                   2 /**< 总线范围位数字段偏移 */
#define FAM10H_MMIO_CONF_BASE_MASK                        0xfffffff /**< MMIO 基址高位字段掩码 */
#define FAM10H_MMIO_CONF_BASE_SHIFT                       20 /**< MMIO 基址高位字段偏移 */
/** @} */

/** @name AMD 微码 MSR
 * @{
 */
#define MSR_AMD_PATCHLEVEL                                0x0000008b /**< AMD 微码补丁级别（只读） */
#define MSR_AMD_PATCHLOADER                               0xc0010020 /**< AMD 微码补丁加载入口 */
/** @} */

/** @name K6 MSR 索引
 * @{
 */
#define MSR_K6_EFER                                       0xc0000080 /**< K6 扩展特性寄存器 */
#define MSR_K6_STAR                                       0xc0000081 /**< K6 SYSCALL 目标寄存器 */
#define MSR_K6_WHCR                                       0xc0000082 /**< K6 硬件配置寄存器 */
#define MSR_K6_UWCCR                                      0xc0000085 /**< K6 未对齐写合并缓存寄存器 */
#define MSR_K6_EPMR                                       0xc0000086 /**< K6 硬件电源管理寄存器 */
#define MSR_K6_PSOR                                       0xc0000087 /**< K6 页结构重叠寄存器 */
#define MSR_K6_PFIR                                       0xc0000088 /**< K6 页结构故障信息寄存器 */
/** @} */

/** @name Centaur-Hauls 与 IDT MSR 索引
 * @{
 */
#define MSR_IDT_FCR1                                      0x00000107 /**< IDT 与 Centaur 特性控制寄存器 1 */
#define MSR_IDT_FCR2                                      0x00000108 /**< IDT 与 Centaur 特性控制寄存器 2 */
#define MSR_IDT_FCR3                                      0x00000109 /**< IDT 与 Centaur 特性控制寄存器 3 */
#define MSR_IDT_FCR4                                      0x0000010a /**< IDT 与 Centaur 特性控制寄存器 4 */

#define MSR_IDT_MCR0                                      0x00000110 /**< IDT 与 Centaur 指令别名控制寄存器 0 */
#define MSR_IDT_MCR1                                      0x00000111 /**< IDT 与 Centaur 指令别名控制寄存器 1 */
#define MSR_IDT_MCR2                                      0x00000112 /**< IDT 与 Centaur 指令别名控制寄存器 2 */
#define MSR_IDT_MCR3                                      0x00000113 /**< IDT 与 Centaur 指令别名控制寄存器 3 */
#define MSR_IDT_MCR4                                      0x00000114 /**< IDT 与 Centaur 指令别名控制寄存器 4 */
#define MSR_IDT_MCR5                                      0x00000115 /**< IDT 与 Centaur 指令别名控制寄存器 5 */
#define MSR_IDT_MCR6                                      0x00000116 /**< IDT 与 Centaur 指令别名控制寄存器 6 */
#define MSR_IDT_MCR7                                      0x00000117 /**< IDT 与 Centaur 指令别名控制寄存器 7 */
#define MSR_IDT_MCR_CTRL                                  0x00000120 /**< IDT 与 Centaur 指令缓存别名控制寄存器 */
/** @} */

/** @name VIA Cyrix MSR 索引
 * @{
 */
#define MSR_VIA_FCR                                       0x00001107 /**< VIA 与 Centaur 指令及 CPUID 特性控制寄存器 */
#define MSR_VIA_LONGHAUL                                  0x0000110a /**< VIA LongHaul 频率与电压调节控制 */
#define MSR_VIA_RNG                                       0x0000110b /**< VIA 硬件随机数发生器状态与控制 */
#define MSR_VIA_BCR2                                      0x00001147 /**< VIA 总线控制寄存器 2 */
/** @} */

/** @name Transmeta MSR 索引
 * @{
 */
#define MSR_TMTA_LONGRUN_CTRL                             0x80868010 /**< Transmeta LongRun 频率控制 */
#define MSR_TMTA_LONGRUN_FLAGS                            0x80868011 /**< Transmeta LongRun 标志 */
#define MSR_TMTA_LRTI_READOUT                             0x80868018 /**< Transmeta LongRun 温度指示读数 */
#define MSR_TMTA_LRTI_VOLT_MHZ                            0x8086801a /**< Transmeta LongRun 电压与频率读数 */
/** @} */

/** @name Intel P5 与平台标识 MSR
 * @{
 */
#define MSR_IA32_P5_MC_ADDR                               0x00000000 /**< P5 机器检查地址寄存器 */
#define MSR_IA32_P5_MC_TYPE                               0x00000001 /**< P5 机器检查类型寄存器 */
#define MSR_IA32_TSC                                      0x00000010 /**< 时间戳计数器 TSC */
#define MSR_IA32_PLATFORM_ID                              0x00000017 /**< 平台标识（APIC ID 与板级信息） */
#define MSR_IA32_EBL_CR_POWERON                           0x0000002a /**< 引导期配置寄存器上电值 */
#define MSR_IA32_EBC_FREQUENCY_ID                         0x0000002c /**< 嵌入式总线控制器频率标识 */
/** @} */

/** @name Local APIC 基址 MSR 字段
 * @{
 */
#define MSR_IA32_APICBASE                                 0x0000001b /**< Local APIC 基址与使能控制 */
#define MSR_IA32_APICBASE_BSP                             (1 << 8) /**< 当前处理器是 BSP 的标志位 */
#define MSR_IA32_APICBASE_EXTD                            (1 << 10) /**< x2APIC 扩展模式使能位 */
#define MSR_IA32_APICBASE_ENABLE                          (1 << 11) /**< Local APIC 使能位 */
#define MSR_IA32_APICBASE_BASE                            (0xfffff << 12) /**< Local APIC MMIO 基址字段掩码 */
/** @} */

/** @name Intel 微码 MSR
 * @{
 */
#define MSR_IA32_UCODE_WRITE                              0x00000079 /**< 微码数据写入端口 */
#define MSR_IA32_UCODE_REV                                0x0000008b /**< 当前微码修订版本 */
/** @} */

/** @name Intel 性能状态与控制 MSR
 * @{
 */
#define MSR_IA32_PERF_STATUS                              0x00000198 /**< 当前性能状态（实际频率与电压） */
#define MSR_IA32_PERF_CTL                                 0x00000199 /**< 请求的性能状态（P-state 控制） */
/** @} */

/** @name Intel MPERF 与 APERF 计数 MSR
 * @{
 */
#define MSR_IA32_MPERF                                    0x000000e7 /**< 最大性能状态计数时钟 MPERF */
#define MSR_IA32_APERF                                    0x000000e8 /**< 实际频率累计计数 APERF */
/** @} */

/** @name Intel 热管理与杂项使能 MSR 字段
 * @{
 */
#define MSR_IA32_THERM_CONTROL                            0x0000019a /**< 热监测控制 */
#define MSR_IA32_THERM_INTERRUPT                          0x0000019b /**< 热中断配置与阈值 */
#define MSR_IA32_THERM_STATUS                             0x0000019c /**< 热状态与读数 */
#define MSR_IA32_MISC_ENABLE                              0x000001a0 /**< 杂项使能与能力控制寄存器 */
#define MSR_IA32_MISC_ENABLE_PERF_AVAIL                   (1 << 7) /**< 性能监控功能可用标志位 */
#define MSR_IA32_MISC_ENABLE_BTS_UNAVAIL                  (1 << 11) /**< 分支跟踪存储不可用标志位 */
#define MSR_IA32_MISC_ENABLE_PEBS_UNAVAIL                 (1 << 12) /**< PEBS 不可用标志位 */
#define MSR_IA32_MISC_ENABLE_MONITOR_ENABLE               (1 << 18) /**< 启用 MONITOR 与 MWAIT 精简模式 */
#define MSR_IA32_MISC_ENABLE_XTPR_DISABLE                 (1 << 23) /**< 禁用 xTPR 消息传递 */
/** @} */

/** @name Intel Model 6 事件选择 MSR
 * @{
 */
#define MSR_P6_EVNTSEL0                                   0x00000186 /**< P6 事件选择寄存器 0 */
#define MSR_P6_EVNTSEL1                                   0x00000187 /**< P6 事件选择寄存器 1 */
/** @} */

/** @name Pentium IV 与 Xeon 机器检查上下文 MSR
 * @{
 */
#define MSR_IA32_MCG_EAX                                  0x00000180 /**< P4 机器检查保存的上下文字段 EAX */
#define MSR_IA32_MCG_EBX                                  0x00000181 /**< P4 机器检查保存的上下文字段 EBX */
#define MSR_IA32_MCG_ECX                                  0x00000182 /**< P4 机器检查保存的上下文字段 ECX */
#define MSR_IA32_MCG_EDX                                  0x00000183 /**< P4 机器检查保存的上下文字段 EDX */
#define MSR_IA32_MCG_ESI                                  0x00000184 /**< P4 机器检查保存的上下文字段 ESI */
#define MSR_IA32_MCG_EDI                                  0x00000185 /**< P4 机器检查保存的上下文字段 EDI */
#define MSR_IA32_MCG_EBP                                  0x00000186 /**< P4 机器检查保存的上下文字段 EBP */
#define MSR_IA32_MCG_ESP                                  0x00000187 /**< P4 机器检查保存的上下文字段 ESP */
#define MSR_IA32_MCG_EFLAGS                               0x00000188 /**< P4 机器检查保存的上下文字段 EFLAGS */
#define MSR_IA32_MCG_EIP                                  0x00000189 /**< P4 机器检查保存的上下文字段 EIP */
#define MSR_IA32_MCG_MISC                                 0x0000018a /**< P4 机器检查附加信息寄存器 */
#define MSR_IA32_MCG_R8                                   0x00000190 /**< P4 机器检查保存的上下文字段 R8 */
#define MSR_IA32_MCG_R9                                   0x00000191 /**< P4 机器检查保存的上下文字段 R9 */
#define MSR_IA32_MCG_R10                                  0x00000192 /**< P4 机器检查保存的上下文字段 R10 */
#define MSR_IA32_MCG_R11                                  0x00000193 /**< P4 机器检查保存的上下文字段 R11 */
#define MSR_IA32_MCG_R12                                  0x00000194 /**< P4 机器检查保存的上下文字段 R12 */
#define MSR_IA32_MCG_R13                                  0x00000195 /**< P4 机器检查保存的上下文字段 R13 */
#define MSR_IA32_MCG_R14                                  0x00000196 /**< P4 机器检查保存的上下文字段 R14 */
#define MSR_IA32_MCG_R15                                  0x00000197 /**< P4 机器检查保存的上下文字段 R15 */
/** @} */

/** @name Pentium IV 性能计数器与事件选择 MSR
 * @{
 */
#define MSR_P4_BPU_PERFCTR0                               0x00000300 /**< Pentium IV BPU 单元性能计数器 0 */
#define MSR_P4_BPU_PERFCTR1                               0x00000301 /**< Pentium IV BPU 单元性能计数器 1 */
#define MSR_P4_BPU_PERFCTR2                               0x00000302 /**< Pentium IV BPU 单元性能计数器 2 */
#define MSR_P4_BPU_PERFCTR3                               0x00000303 /**< Pentium IV BPU 单元性能计数器 3 */
#define MSR_P4_MS_PERFCTR0                                0x00000304 /**< Pentium IV MS 单元性能计数器 0 */
#define MSR_P4_MS_PERFCTR1                                0x00000305 /**< Pentium IV MS 单元性能计数器 1 */
#define MSR_P4_MS_PERFCTR2                                0x00000306 /**< Pentium IV MS 单元性能计数器 2 */
#define MSR_P4_MS_PERFCTR3                                0x00000307 /**< Pentium IV MS 单元性能计数器 3 */
#define MSR_P4_FLAME_PERFCTR0                             0x00000308 /**< Pentium IV FLAME 单元性能计数器 0 */
#define MSR_P4_FLAME_PERFCTR1                             0x00000309 /**< Pentium IV FLAME 单元性能计数器 1 */
#define MSR_P4_FLAME_PERFCTR2                             0x0000030a /**< Pentium IV FLAME 单元性能计数器 2 */
#define MSR_P4_FLAME_PERFCTR3                             0x0000030b /**< Pentium IV FLAME 单元性能计数器 3 */
#define MSR_P4_IQ_PERFCTR0                                0x0000030c /**< Pentium IV IQ 单元性能计数器 0 */
#define MSR_P4_IQ_PERFCTR1                                0x0000030d /**< Pentium IV IQ 单元性能计数器 1 */
#define MSR_P4_IQ_PERFCTR2                                0x0000030e /**< Pentium IV IQ 单元性能计数器 2 */
#define MSR_P4_IQ_PERFCTR3                                0x0000030f /**< Pentium IV IQ 单元性能计数器 3 */
#define MSR_P4_IQ_PERFCTR4                                0x00000310 /**< Pentium IV IQ 单元性能计数器 4 */
#define MSR_P4_IQ_PERFCTR5                                0x00000311 /**< Pentium IV IQ 单元性能计数器 5 */
#define MSR_P4_BPU_CCCR0                                  0x00000360 /**< Pentium IV BPU 单元计数器控制寄存器 0 */
#define MSR_P4_BPU_CCCR1                                  0x00000361 /**< Pentium IV BPU 单元计数器控制寄存器 1 */
#define MSR_P4_BPU_CCCR2                                  0x00000362 /**< Pentium IV BPU 单元计数器控制寄存器 2 */
#define MSR_P4_BPU_CCCR3                                  0x00000363 /**< Pentium IV BPU 单元计数器控制寄存器 3 */
#define MSR_P4_MS_CCCR0                                   0x00000364 /**< Pentium IV MS 单元计数器控制寄存器 0 */
#define MSR_P4_MS_CCCR1                                   0x00000365 /**< Pentium IV MS 单元计数器控制寄存器 1 */
#define MSR_P4_MS_CCCR2                                   0x00000366 /**< Pentium IV MS 单元计数器控制寄存器 2 */
#define MSR_P4_MS_CCCR3                                   0x00000367 /**< Pentium IV MS 单元计数器控制寄存器 3 */
#define MSR_P4_FLAME_CCCR0                                0x00000368 /**< Pentium IV FLAME 单元计数器控制寄存器 0 */
#define MSR_P4_FLAME_CCCR1                                0x00000369 /**< Pentium IV FLAME 单元计数器控制寄存器 1 */
#define MSR_P4_FLAME_CCCR2                                0x0000036a /**< Pentium IV FLAME 单元计数器控制寄存器 2 */
#define MSR_P4_FLAME_CCCR3                                0x0000036b /**< Pentium IV FLAME 单元计数器控制寄存器 3 */
#define MSR_P4_IQ_CCCR0                                   0x0000036c /**< Pentium IV IQ 单元计数器控制寄存器 0 */
#define MSR_P4_IQ_CCCR1                                   0x0000036d /**< Pentium IV IQ 单元计数器控制寄存器 1 */
#define MSR_P4_IQ_CCCR2                                   0x0000036e /**< Pentium IV IQ 单元计数器控制寄存器 2 */
#define MSR_P4_IQ_CCCR3                                   0x0000036f /**< Pentium IV IQ 单元计数器控制寄存器 3 */
#define MSR_P4_IQ_CCCR4                                   0x00000370 /**< Pentium IV IQ 单元计数器控制寄存器 4 */
#define MSR_P4_IQ_CCCR5                                   0x00000371 /**< Pentium IV IQ 单元计数器控制寄存器 5 */
#define MSR_P4_ALF_ESCR0                                  0x000003ca /**< Pentium IV ALF 单元事件选择寄存器 0 */
#define MSR_P4_ALF_ESCR1                                  0x000003cb /**< Pentium IV ALF 单元事件选择寄存器 1 */
#define MSR_P4_BPU_ESCR0                                  0x000003b2 /**< Pentium IV BPU 单元事件选择寄存器 0 */
#define MSR_P4_BPU_ESCR1                                  0x000003b3 /**< Pentium IV BPU 单元事件选择寄存器 1 */
#define MSR_P4_BSU_ESCR0                                  0x000003a0 /**< Pentium IV BSU 单元事件选择寄存器 0 */
#define MSR_P4_BSU_ESCR1                                  0x000003a1 /**< Pentium IV BSU 单元事件选择寄存器 1 */
#define MSR_P4_CRU_ESCR0                                  0x000003b8 /**< Pentium IV CRU 单元事件选择寄存器 0 */
#define MSR_P4_CRU_ESCR1                                  0x000003b9 /**< Pentium IV CRU 单元事件选择寄存器 1 */
#define MSR_P4_CRU_ESCR2                                  0x000003cc /**< Pentium IV CRU 单元事件选择寄存器 2 */
#define MSR_P4_CRU_ESCR3                                  0x000003cd /**< Pentium IV CRU 单元事件选择寄存器 3 */
#define MSR_P4_CRU_ESCR4                                  0x000003e0 /**< Pentium IV CRU 单元事件选择寄存器 4 */
#define MSR_P4_CRU_ESCR5                                  0x000003e1 /**< Pentium IV CRU 单元事件选择寄存器 5 */
#define MSR_P4_DAC_ESCR0                                  0x000003a8 /**< Pentium IV DAC 单元事件选择寄存器 0 */
#define MSR_P4_DAC_ESCR1                                  0x000003a9 /**< Pentium IV DAC 单元事件选择寄存器 1 */
#define MSR_P4_FIRM_ESCR0                                 0x000003a4 /**< Pentium IV FIRM 单元事件选择寄存器 0 */
#define MSR_P4_FIRM_ESCR1                                 0x000003a5 /**< Pentium IV FIRM 单元事件选择寄存器 1 */
#define MSR_P4_FLAME_ESCR0                                0x000003a6 /**< Pentium IV FLAME 单元事件选择寄存器 0 */
#define MSR_P4_FLAME_ESCR1                                0x000003a7 /**< Pentium IV FLAME 单元事件选择寄存器 1 */
#define MSR_P4_FSB_ESCR0                                  0x000003a2 /**< Pentium IV FSB 单元事件选择寄存器 0 */
#define MSR_P4_FSB_ESCR1                                  0x000003a3 /**< Pentium IV FSB 单元事件选择寄存器 1 */
#define MSR_P4_IQ_ESCR0                                   0x000003ba /**< Pentium IV IQ 单元事件选择寄存器 0 */
#define MSR_P4_IQ_ESCR1                                   0x000003bb /**< Pentium IV IQ 单元事件选择寄存器 1 */
#define MSR_P4_IS_ESCR0                                   0x000003b4 /**< Pentium IV IS 单元事件选择寄存器 0 */
#define MSR_P4_IS_ESCR1                                   0x000003b5 /**< Pentium IV IS 单元事件选择寄存器 1 */
#define MSR_P4_ITLB_ESCR0                                 0x000003b6 /**< Pentium IV ITLB 单元事件选择寄存器 0 */
#define MSR_P4_ITLB_ESCR1                                 0x000003b7 /**< Pentium IV ITLB 单元事件选择寄存器 1 */
#define MSR_P4_IX_ESCR0                                   0x000003c8 /**< Pentium IV IX 单元事件选择寄存器 0 */
#define MSR_P4_IX_ESCR1                                   0x000003c9 /**< Pentium IV IX 单元事件选择寄存器 1 */
#define MSR_P4_MOB_ESCR0                                  0x000003aa /**< Pentium IV MOB 单元事件选择寄存器 0 */
#define MSR_P4_MOB_ESCR1                                  0x000003ab /**< Pentium IV MOB 单元事件选择寄存器 1 */
#define MSR_P4_MS_ESCR0                                   0x000003c0 /**< Pentium IV MS 单元事件选择寄存器 0 */
#define MSR_P4_MS_ESCR1                                   0x000003c1 /**< Pentium IV MS 单元事件选择寄存器 1 */
#define MSR_P4_PMH_ESCR0                                  0x000003ac /**< Pentium IV PMH 单元事件选择寄存器 0 */
#define MSR_P4_PMH_ESCR1                                  0x000003ad /**< Pentium IV PMH 单元事件选择寄存器 1 */
#define MSR_P4_RAT_ESCR0                                  0x000003bc /**< Pentium IV RAT 单元事件选择寄存器 0 */
#define MSR_P4_RAT_ESCR1                                  0x000003bd /**< Pentium IV RAT 单元事件选择寄存器 1 */
#define MSR_P4_SAAT_ESCR0                                 0x000003ae /**< Pentium IV SAAT 单元事件选择寄存器 0 */
#define MSR_P4_SAAT_ESCR1                                 0x000003af /**< Pentium IV SAAT 单元事件选择寄存器 1 */
#define MSR_P4_SSU_ESCR0                                  0x000003be /**< Pentium IV SSU 单元事件选择寄存器 0 */
#define MSR_P4_SSU_ESCR1                                  0x000003bf /**< Pentium IV SSU 单元事件选择寄存器 1（手册未记载，属推测） */

#define MSR_P4_TBPU_ESCR0                                 0x000003c2 /**< Pentium IV TBPU 单元事件选择寄存器 0 */
#define MSR_P4_TBPU_ESCR1                                 0x000003c3 /**< Pentium IV TBPU 单元事件选择寄存器 1 */
#define MSR_P4_TC_ESCR0                                   0x000003c4 /**< Pentium IV TC 单元事件选择寄存器 0 */
#define MSR_P4_TC_ESCR1                                   0x000003c5 /**< Pentium IV TC 单元事件选择寄存器 1 */
#define MSR_P4_U2L_ESCR0                                  0x000003b0 /**< Pentium IV U2L 单元事件选择寄存器 0 */
#define MSR_P4_U2L_ESCR1                                  0x000003b1 /**< Pentium IV U2L 单元事件选择寄存器 1 */
/** @} */

/** @name Netburst 最近分支记录 MSR
 * @{
 */
#define MSR_P4_LER_FROM_LIP                               0x000001d7 /**< Netburst 最近分支记录：来源线性指令指针 */
#define MSR_P4_LER_TO_LIP                                 0x000001d8 /**< Netburst 最近分支记录：目标线性指令指针 */
#define MSR_P4_LASTBRANCH_TOS                             0x000001da /**< Netburst 分支记录栈栈顶指针 */
#define MSR_P4_LASTBRANCH_0                               0x000001db /**< Netburst 分支记录栈条目 0 */
#define NUM_MSR_P4_LASTBRANCH                             4 /**< Netburst 分支记录栈条目数量 */
#define MSR_P4_LASTBRANCH_0_FROM_LIP                      0x00000680 /**< Netburst 分支记录来源指令指针起始索引 */
#define MSR_P4_LASTBRANCH_0_TO_LIP                        0x000006c0 /**< Netburst 分支记录目标指令指针起始索引 */
#define NUM_MSR_P4_LASTBRANCH_FROM_TO                     16 /**< Netburst 分支记录来源与目标条目数量 */
/** @} */

/** @name Pentium M 与 Core 最近分支记录 MSR
 * @{
 */
#define MSR_PM_LASTBRANCH_TOS                             0x000001c9 /**< Pentium M 分支记录栈栈顶指针 */
#define MSR_PM_LASTBRANCH_0                               0x00000040 /**< Pentium M 分支记录栈条目 0 */
#define NUM_MSR_PM_LASTBRANCH                             8 /**< Pentium M 分支记录栈条目数量 */
/** @} */

/** @name Core 2 最近分支记录 MSR
 * @{
 */
#define MSR_C2_LASTBRANCH_TOS                             0x000001c9 /**< Core 2 分支记录栈栈顶指针 */
#define MSR_C2_LASTBRANCH_0_FROM_IP                       0x00000040 /**< Core 2 分支记录来源指令指针起始索引 */
#define MSR_C2_LASTBRANCH_0_TO_IP                         0x00000060 /**< Core 2 分支记录目标指令指针起始索引 */
#define NUM_MSR_C2_LASTBRANCH_FROM_TO                     4 /**< Core 2 分支记录来源与目标条目数量 */
/** @} */

/** @name Intel Core 架构固定性能计数 MSR
 * @{
 */
#define MSR_CORE_PERF_FIXED_CTR0                          0x00000309 /**< Core 架构固定性能计数器 0 */
#define MSR_CORE_PERF_FIXED_CTR1                          0x0000030a /**< Core 架构固定性能计数器 1 */
#define MSR_CORE_PERF_FIXED_CTR2                          0x0000030b /**< Core 架构固定性能计数器 2 */
#define MSR_CORE_PERF_FIXED_CTR_CTRL                      0x0000038d /**< 固定性能计数器的计数权限控制 */
#define MSR_CORE_PERF_GLOBAL_STATUS                       0x0000038e /**< 全局性能计数状态（溢出标志） */
#define MSR_CORE_PERF_GLOBAL_CTRL                         0x0000038f /**< 全局性能计数器启用开关 */
#define MSR_CORE_PERF_GLOBAL_OVF_CTRL                     0x00000390 /**< 全局性能计数溢出状态清除 */
/** @} */

/** @name Geode MSR 索引
 * @{
 */
#define MSR_GEODE_BUSCONT_CONF0                           0x00001900 /**< Geode 总线控制器配置寄存器 0 */
/** @} */

#endif /* __MSR_INDEX_H__ */
