/**
 * Copyright (c) 2019 Western Digital Corporation or its affiliates.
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
 * @file riscv_sbi.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 管理程序二进制接口（SBI）定义
 *
 * @details 定义 RISC-V SBI 规范中的扩展编号、功能调用号、返回错误码，
 *          以及 BASE、TIME、IPI、RFENCE、HSM、SRST、PMU、DBCN、NACL
 *          等扩展相关的常量、枚举与辅助宏。
 */

#ifndef __RISCV_SBI_H__
#define __RISCV_SBI_H__

#include <vmm_const.h>

/** @name SBI 扩展编号
 *
 * 包含 SBI v0.1 的遗留扩展编号，以及 SBI v0.2 起使用的扩展编号。
 * @{
 */
/** @brief v0.1：设置定时器 */
#define SBI_EXT_0_1_SET_TIMER                  0x0
/** @brief v0.1：向控制台输出字符 */
#define SBI_EXT_0_1_CONSOLE_PUTCHAR            0x1
/** @brief v0.1：从控制台读取字符 */
#define SBI_EXT_0_1_CONSOLE_GETCHAR            0x2
/** @brief v0.1：清除 IPI */
#define SBI_EXT_0_1_CLEAR_IPI                  0x3
/** @brief v0.1：发送 IPI */
#define SBI_EXT_0_1_SEND_IPI                   0x4
/** @brief v0.1：远程执行 FENCE.I */
#define SBI_EXT_0_1_REMOTE_FENCE_I             0x5
/** @brief v0.1：远程执行 SFENCE.VMA */
#define SBI_EXT_0_1_REMOTE_SFENCE_VMA          0x6
/** @brief v0.1：远程执行带 ASID 参数的 SFENCE.VMA */
#define SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID     0x7
/** @brief v0.1：关机 */
#define SBI_EXT_0_1_SHUTDOWN                   0x8
/** @brief 基础扩展 */
#define SBI_EXT_BASE                           0x10
/** @brief 定时器扩展 */
#define SBI_EXT_TIME                           0x54494D45
/** @brief 处理器间中断（IPI）扩展 */
#define SBI_EXT_IPI                            0x735049
/** @brief 远程栅栏（RFENCE）扩展 */
#define SBI_EXT_RFENCE                         0x52464E43
/** @brief Hart 状态管理（HSM）扩展 */
#define SBI_EXT_HSM                            0x48534D
/** @brief 系统复位（SRST）扩展 */
#define SBI_EXT_SRST                           0x53525354
/** @brief 性能监控单元（PMU）扩展 */
#define SBI_EXT_PMU                            0x504D55
/** @brief 调试控制台（DBCN）扩展 */
#define SBI_EXT_DBCN                           0x4442434E
/** @brief NACL 共享内存加速扩展 */
#define SBI_EXT_NACL                           0x4E41434C
/** @} */

/** @name BASE 扩展功能调用号
 * @{
 */
/** @brief 获取 SBI 规范版本 */
#define SBI_EXT_BASE_GET_SPEC_VERSION          0x0
/** @brief 获取 SBI 实现 ID */
#define SBI_EXT_BASE_GET_IMP_ID                0x1
/** @brief 获取 SBI 实现版本 */
#define SBI_EXT_BASE_GET_IMP_VERSION           0x2
/** @brief 探测指定扩展是否可用 */
#define SBI_EXT_BASE_PROBE_EXT                 0x3
/** @brief 获取 mvendorid 寄存器值 */
#define SBI_EXT_BASE_GET_MVENDORID             0x4
/** @brief 获取 marchid 寄存器值 */
#define SBI_EXT_BASE_GET_MARCHID               0x5
/** @brief 获取 mimpid 寄存器值 */
#define SBI_EXT_BASE_GET_MIMPID                0x6
/** @} */

/** @name TIME 扩展功能调用号
 * @{
 */
/** @brief 设置定时器 */
#define SBI_EXT_TIME_SET_TIMER                 0x0
/** @} */

/** @name IPI 扩展功能调用号
 * @{
 */
/** @brief 向指定 HART 发送 IPI */
#define SBI_EXT_IPI_SEND_IPI                   0x0
/** @} */

/** @name RFENCE 扩展功能调用号
 * @{
 */
/** @brief 在远程 HART 上执行 FENCE.I */
#define SBI_EXT_RFENCE_REMOTE_FENCE_I          0x0
/** @brief 在远程 HART 上执行 SFENCE.VMA */
#define SBI_EXT_RFENCE_REMOTE_SFENCE_VMA       0x1
/** @brief 在远程 HART 上执行带 ASID 参数的 SFENCE.VMA */
#define SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID  0x2
/** @brief 在远程 HART 上执行带 VMID 参数的 HFENCE.GVMA */
#define SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA_VMID 0x3
/** @brief 在远程 HART 上执行 HFENCE.GVMA */
#define SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA      0x4
/** @brief 在远程 HART 上执行带 ASID 参数的 HFENCE.VVMA */
#define SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA_ASID 0x5
/** @brief 在远程 HART 上执行 HFENCE.VVMA */
#define SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA      0x6
/** @} */

/** @name HSM 扩展功能调用号
 * @{
 */
/** @brief 启动指定 HART */
#define SBI_EXT_HSM_HART_START                 0x0
/** @brief 停止当前 HART */
#define SBI_EXT_HSM_HART_STOP                  0x1
/** @brief 获取指定 HART 的状态 */
#define SBI_EXT_HSM_HART_GET_STATUS            0x2
/** @brief 挂起当前 HART */
#define SBI_EXT_HSM_HART_SUSPEND               0x3
/** @} */

/** @name HSM HART 状态
 * @{
 */
/** @brief 已启动 */
#define SBI_HSM_STATE_STARTED                  0x0
/** @brief 已停止 */
#define SBI_HSM_STATE_STOPPED                  0x1
/** @brief 启动进行中 */
#define SBI_HSM_STATE_START_PENDING            0x2
/** @brief 停止进行中 */
#define SBI_HSM_STATE_STOP_PENDING             0x3
/** @brief 已挂起 */
#define SBI_HSM_STATE_SUSPENDED                0x4
/** @brief 挂起进行中 */
#define SBI_HSM_STATE_SUSPEND_PENDING          0x5
/** @brief 恢复进行中 */
#define SBI_HSM_STATE_RESUME_PENDING           0x6
/** @} */

/** @name HSM 挂起类型编码字段
 * @{
 */
/** @brief 挂起类型基址掩码 */
#define SBI_HSM_SUSP_BASE_MASK                 0x7fffffff
/** @brief 非返回型挂起的标志位 */
#define SBI_HSM_SUSP_NON_RET_BIT               0x80000000
/** @brief 平台自定义挂起类型的基址 */
#define SBI_HSM_SUSP_PLAT_BASE                 0x10000000
/** @} */

/** @name HSM 预定义挂起类型
 * @{
 */
/** @brief 默认的返回型挂起类型 */
#define SBI_HSM_SUSPEND_RET_DEFAULT            0x00000000
/** @brief 平台自定义的返回型挂起类型起始值 */
#define SBI_HSM_SUSPEND_RET_PLATFORM           SBI_HSM_SUSP_PLAT_BASE
/** @brief 返回型挂起类型的最大值 */
#define SBI_HSM_SUSPEND_RET_LAST               SBI_HSM_SUSP_BASE_MASK
/** @brief 默认的非返回型挂起类型 */
#define SBI_HSM_SUSPEND_NON_RET_DEFAULT        SBI_HSM_SUSP_NON_RET_BIT
/** @brief 平台自定义的非返回型挂起类型起始值 */
#define SBI_HSM_SUSPEND_NON_RET_PLATFORM       (SBI_HSM_SUSP_NON_RET_BIT | SBI_HSM_SUSP_PLAT_BASE)
/** @brief 非返回型挂起类型的最大值 */
#define SBI_HSM_SUSPEND_NON_RET_LAST           (SBI_HSM_SUSP_NON_RET_BIT | SBI_HSM_SUSP_BASE_MASK)
/** @} */

/** @name SRST 扩展功能调用号
 * @{
 */
/** @brief 系统复位 */
#define SBI_EXT_SRST_RESET                     0x0
/** @} */

/** @name SRST 复位类型
 * @{
 */
/** @brief 关机 */
#define SBI_SRST_RESET_TYPE_SHUTDOWN           0x0
/** @brief 冷重启 */
#define SBI_SRST_RESET_TYPE_COLD_REBOOT        0x1
/** @brief 热重启 */
#define SBI_SRST_RESET_TYPE_WARM_REBOOT        0x2
/** @brief 最后一个复位类型 */
#define SBI_SRST_RESET_TYPE_LAST               SBI_SRST_RESET_TYPE_WARM_REBOOT
/** @} */

/** @name SRST 复位原因
 * @{
 */
/** @brief 无复位原因 */
#define SBI_SRST_RESET_REASON_NONE             0x0
/** @brief 系统故障 */
#define SBI_SRST_RESET_REASON_SYSFAIL          0x1
/** @} */

/** @name PMU 扩展功能调用号
 * @{
 */
/** @brief 获取可用计数器数量 */
#define SBI_EXT_PMU_NUM_COUNTERS               0x0
/** @brief 获取指定计数器信息 */
#define SBI_EXT_PMU_COUNTER_GET_INFO           0x1
/** @brief 配置并匹配事件到计数器 */
#define SBI_EXT_PMU_COUNTER_CFG_MATCH          0x2
/** @brief 启动计数器 */
#define SBI_EXT_PMU_COUNTER_START              0x3
/** @brief 停止计数器 */
#define SBI_EXT_PMU_COUNTER_STOP               0x4
/** @brief 读取固件计数器 */
#define SBI_EXT_PMU_COUNTER_FW_READ            0x5

/** @} */

/**
 * @brief SBI PMU 扩展定义的通用硬件事件编号
 */
enum sbi_pmu_hw_generic_events_t {
    /** @brief 无事件 */
    SBI_PMU_HW_NO_EVENT                = 0,
    /** @brief CPU 周期数 */
    SBI_PMU_HW_CPU_CYCLES              = 1,
    /** @brief 执行的指令数 */
    SBI_PMU_HW_INSTRUCTIONS            = 2,
    /** @brief 缓存引用次数 */
    SBI_PMU_HW_CACHE_REFERENCES        = 3,
    /** @brief 缓存未命中次数 */
    SBI_PMU_HW_CACHE_MISSES            = 4,
    /** @brief 分支指令数 */
    SBI_PMU_HW_BRANCH_INSTRUCTIONS     = 5,
    /** @brief 分支预测失败次数 */
    SBI_PMU_HW_BRANCH_MISSES           = 6,
    /** @brief 总线周期数 */
    SBI_PMU_HW_BUS_CYCLES              = 7,
    /** @brief 前端停顿周期数 */
    SBI_PMU_HW_STALLED_CYCLES_FRONTEND = 8,
    /** @brief 后端停顿周期数 */
    SBI_PMU_HW_STALLED_CYCLES_BACKEND  = 9,
    /** @brief 参考 CPU 周期数 */
    SBI_PMU_HW_REF_CPU_CYCLES          = 10,

    /** @brief 通用硬件事件数量上限 */
    SBI_PMU_HW_GENERAL_MAX,
};

/**
 * @brief 通用硬件缓存事件标识
 *
 * 通用缓存事件由以下三个维度的组合表示：
 *
 *       { L1-D, L1-I, LLC, ITLB, DTLB, BPU, NODE } x
 *       { 读, 写, 预取 } x
 *       { 访问, 未命中 }
 */
enum sbi_pmu_hw_cache_id {
    /** @brief 一级数据缓存 */
    SBI_PMU_HW_CACHE_L1D  = 0,
    /** @brief 一级指令缓存 */
    SBI_PMU_HW_CACHE_L1I  = 1,
    /** @brief 最后一级缓存 */
    SBI_PMU_HW_CACHE_LL   = 2,
    /** @brief 数据地址转换后备缓冲器（DTLB） */
    SBI_PMU_HW_CACHE_DTLB = 3,
    /** @brief 指令地址转换后备缓冲器（ITLB） */
    SBI_PMU_HW_CACHE_ITLB = 4,
    /** @brief 分支预测单元 */
    SBI_PMU_HW_CACHE_BPU  = 5,
    /** @brief 缓存节点 */
    SBI_PMU_HW_CACHE_NODE = 6,

    /** @brief 缓存标识数量上限 */
    SBI_PMU_HW_CACHE_MAX,
};

/**
 * @brief 通用硬件缓存事件的操作类型
 */
enum sbi_pmu_hw_cache_op_id {
    /** @brief 读操作 */
    SBI_PMU_HW_CACHE_OP_READ     = 0,
    /** @brief 写操作 */
    SBI_PMU_HW_CACHE_OP_WRITE    = 1,
    /** @brief 预取操作 */
    SBI_PMU_HW_CACHE_OP_PREFETCH = 2,

    /** @brief 操作类型数量上限 */
    SBI_PMU_HW_CACHE_OP_MAX,
};

/**
 * @brief 通用硬件缓存事件的计数结果类型
 */
enum sbi_pmu_hw_cache_op_result_id {
    /** @brief 访问次数 */
    SBI_PMU_HW_CACHE_RESULT_ACCESS = 0,
    /** @brief 未命中次数 */
    SBI_PMU_HW_CACHE_RESULT_MISS   = 1,

    /** @brief 计数结果类型数量上限 */
    SBI_PMU_HW_CACHE_RESULT_MAX,
};

/**
 * @brief 固件事件编号
 *
 * 即使硬件不支持性能事件，OpenSBI 也会提供这些特殊的“固件”事件。
 * 在 Linux 内核 perf 框架中，这些事件按原始事件类型编码。
 */
enum sbi_pmu_fw_event_code_id {
    /** @brief 非对齐加载异常 */
    SBI_PMU_FW_MISALIGNED_LOAD       = 0,
    /** @brief 非对齐存储异常 */
    SBI_PMU_FW_MISALIGNED_STORE      = 1,
    /** @brief 加载访问异常 */
    SBI_PMU_FW_ACCESS_LOAD           = 2,
    /** @brief 存储访问异常 */
    SBI_PMU_FW_ACCESS_STORE          = 3,
    /** @brief 非法指令异常 */
    SBI_PMU_FW_ILLEGAL_INSN          = 4,
    /** @brief 设置定时器 */
    SBI_PMU_FW_SET_TIMER             = 5,
    /** @brief 已发送 IPI */
    SBI_PMU_FW_IPI_SENT              = 6,
    /** @brief 已接收 IPI */
    SBI_PMU_FW_IPI_RECVD             = 7,
    /** @brief 已发送 FENCE.I 请求 */
    SBI_PMU_FW_FENCE_I_SENT          = 8,
    /** @brief 已接收 FENCE.I 请求 */
    SBI_PMU_FW_FENCE_I_RECVD         = 9,
    /** @brief 已发送 SFENCE.VMA 请求 */
    SBI_PMU_FW_SFENCE_VMA_SENT       = 10,
    /** @brief 已接收 SFENCE.VMA 请求 */
    SBI_PMU_FW_SFENCE_VMA_RCVD       = 11,
    /** @brief 已发送带 ASID 的 SFENCE.VMA 请求 */
    SBI_PMU_FW_SFENCE_VMA_ASID_SENT  = 12,
    /** @brief 已接收带 ASID 的 SFENCE.VMA 请求 */
    SBI_PMU_FW_SFENCE_VMA_ASID_RCVD  = 13,

    /** @brief 已发送 HFENCE.GVMA 请求 */
    SBI_PMU_FW_HFENCE_GVMA_SENT      = 14,
    /** @brief 已接收 HFENCE.GVMA 请求 */
    SBI_PMU_FW_HFENCE_GVMA_RCVD      = 15,
    /** @brief 已发送带 VMID 的 HFENCE.GVMA 请求 */
    SBI_PMU_FW_HFENCE_GVMA_VMID_SENT = 16,
    /** @brief 已接收带 VMID 的 HFENCE.GVMA 请求 */
    SBI_PMU_FW_HFENCE_GVMA_VMID_RCVD = 17,

    /** @brief 已发送 HFENCE.VVMA 请求 */
    SBI_PMU_FW_HFENCE_VVMA_SENT      = 18,
    /** @brief 已接收 HFENCE.VVMA 请求 */
    SBI_PMU_FW_HFENCE_VVMA_RCVD      = 19,
    /** @brief 已发送带 ASID 的 HFENCE.VVMA 请求 */
    SBI_PMU_FW_HFENCE_VVMA_ASID_SENT = 20,
    /** @brief 已接收带 ASID 的 HFENCE.VVMA 请求 */
    SBI_PMU_FW_HFENCE_VVMA_ASID_RCVD = 21,
    /** @brief 固件事件数量上限 */
    SBI_PMU_FW_MAX,
};

/**
 * @brief SBI PMU 事件索引类型
 */
enum sbi_pmu_event_type_id {
    /** @brief 硬件事件 */
    SBI_PMU_EVENT_TYPE_HW       = 0x0,
    /** @brief 硬件缓存事件 */
    SBI_PMU_EVENT_TYPE_HW_CACHE = 0x1,
    /** @brief 原始硬件事件 */
    SBI_PMU_EVENT_TYPE_HW_RAW   = 0x2,
    /** @brief 固件事件 */
    SBI_PMU_EVENT_TYPE_FW       = 0xf,
    /** @brief 事件类型数量上限 */
    SBI_PMU_EVENT_TYPE_MAX,
};

/**
 * @brief SBI PMU 计数器类型
 */
enum sbi_pmu_ctr_type {
    /** @brief 硬件计数器 */
    SBI_PMU_CTR_TYPE_HW = 0,
    /** @brief 固件计数器 */
    SBI_PMU_CTR_TYPE_FW,
};

/** @name PMU 事件索引解码辅助宏
 * @{
 */
/** @brief 事件类型字段在事件索引中的偏移 */
#define SBI_PMU_EVENT_IDX_OFFSET                  20
/** @brief 事件索引掩码 */
#define SBI_PMU_EVENT_IDX_MASK                    0xFFFFF
/** @brief 事件编码字段掩码 */
#define SBI_PMU_EVENT_IDX_CODE_MASK               0xFFFF
/** @brief 事件类型字段掩码 */
#define SBI_PMU_EVENT_IDX_TYPE_MASK               0xF0000
/** @brief 原始硬件事件索引标志 */
#define SBI_PMU_EVENT_RAW_IDX                     0x20000

/** @brief 无效的事件索引 */
#define SBI_PMU_EVENT_IDX_INVALID                 0xFFFFFFFF
/** @} */

/** @name PMU 计数器配置匹配功能标志
 * @{
 */
/** @brief 跳过事件与计数器的匹配 */
#define SBI_PMU_CFG_FLAG_SKIP_MATCH               (1 << 0)
/** @brief 配置时清零计数器值 */
#define SBI_PMU_CFG_FLAG_CLEAR_VALUE              (1 << 1)
/** @brief 配置完成后自动启动计数器 */
#define SBI_PMU_CFG_FLAG_AUTO_START               (1 << 2)
/** @brief 禁止在虚拟用户模式（VU）下计数 */
#define SBI_PMU_CFG_FLAG_SET_VUINH                (1 << 3)
/** @brief 禁止在虚拟监管模式（VS）下计数 */
#define SBI_PMU_CFG_FLAG_SET_VSINH                (1 << 4)
/** @brief 禁止在用户模式（U）下计数 */
#define SBI_PMU_CFG_FLAG_SET_UINH                 (1 << 5)
/** @brief 禁止在监管模式（S）下计数 */
#define SBI_PMU_CFG_FLAG_SET_SINH                 (1 << 6)
/** @brief 禁止在机器模式（M）下计数 */
#define SBI_PMU_CFG_FLAG_SET_MINH                 (1 << 7)
/** @} */

/** @name PMU 计数器启动功能标志
 * @{
 */
/** @brief 使用给定初值启动计数器 */
#define SBI_PMU_START_FLAG_SET_INIT_VALUE         (1 << 0)
/** @} */

/** @name PMU 计数器停止功能标志
 * @{
 */
/** @brief 停止后复位计数器 */
#define SBI_PMU_STOP_FLAG_RESET                   (1 << 0)
/** @} */

/** @name DBCN 扩展功能调用号
 * @{
 */
/** @brief 向调试控制台写入缓冲区数据 */
#define SBI_EXT_DBCN_CONSOLE_WRITE                0x0
/** @brief 从调试控制台读取数据 */
#define SBI_EXT_DBCN_CONSOLE_READ                 0x1
/** @brief 向调试控制台写入单个字节 */
#define SBI_EXT_DBCN_CONSOLE_WRITE_BYTE           0x2
/** @} */

/** @name NACL 扩展功能调用号
 * @{
 */
/** @brief 探测 NACL 特性支持情况 */
#define SBI_EXT_NACL_PROBE_FEATURE                0x0
/** @brief 设置共享内存区域 */
#define SBI_EXT_NACL_SET_SHMEM                    0x1
/** @brief 同步 CSR 状态 */
#define SBI_EXT_NACL_SYNC_CSR                     0x2
/** @brief 同步 HFENCE 请求 */
#define SBI_EXT_NACL_SYNC_HFENCE                  0x3
/** @brief 同步 SRET 状态 */
#define SBI_EXT_NACL_SYNC_SRET                    0x4
/** @} */

/** @name NACL 特性编号
 * @{
 */
/** @brief CSR 同步特性 */
#define SBI_NACL_FEAT_SYNC_CSR                    0x0
/** @brief HFENCE 同步特性 */
#define SBI_NACL_FEAT_SYNC_HFENCE                 0x1
/** @brief SRET 同步特性 */
#define SBI_NACL_FEAT_SYNC_SRET                   0x2
/** @brief CSR 自动交换特性 */
#define SBI_NACL_FEAT_AUTOSWAP_CSR                0x3
/** @} */

/** @name NACL 共享内存布局
 *
 * 共享内存按 4KB 页对齐：首页（偏移 0x0000~0x0FFF）为 scratch 区，
 * 内部依次划分 SRET 上下文、CSR 自动交换、保留、HFENCE 请求和脏位图
 * 子区；CSR 保存区从偏移 0x1000 开始，可容纳 1024 个 XLEN 位寄存器。
 * @{
 */
/** @brief 共享内存地址的页内偏移位数（4KB 对齐） */
#define SBI_NACL_SHMEM_ADDR_SHIFT                 12
/** @brief scratch 区起始偏移 */
#define SBI_NACL_SHMEM_SCRATCH_OFFSET             0x0000
/** @brief scratch 区大小 */
#define SBI_NACL_SHMEM_SCRATCH_SIZE               0x1000
/** @brief SRET 上下文区相对 scratch 区起始的偏移 */
#define SBI_NACL_SHMEM_SRET_OFFSET                0x0000
/** @brief SRET 上下文区大小 */
#define SBI_NACL_SHMEM_SRET_SIZE                  0x0200
/** @brief CSR 自动交换区偏移 */
#define SBI_NACL_SHMEM_AUTOSWAP_OFFSET            (SBI_NACL_SHMEM_SRET_OFFSET + SBI_NACL_SHMEM_SRET_SIZE)
/** @brief CSR 自动交换区大小 */
#define SBI_NACL_SHMEM_AUTOSWAP_SIZE              0x0080
/** @brief 保留未使用区偏移 */
#define SBI_NACL_SHMEM_UNUSED_OFFSET              (SBI_NACL_SHMEM_AUTOSWAP_OFFSET + SBI_NACL_SHMEM_AUTOSWAP_SIZE)
/** @brief 保留未使用区大小 */
#define SBI_NACL_SHMEM_UNUSED_SIZE                0x0580
/** @brief HFENCE 请求区偏移 */
#define SBI_NACL_SHMEM_HFENCE_OFFSET              (SBI_NACL_SHMEM_UNUSED_OFFSET + SBI_NACL_SHMEM_UNUSED_SIZE)
/** @brief HFENCE 请求区大小 */
#define SBI_NACL_SHMEM_HFENCE_SIZE                0x0780
/** @brief 脏位图区偏移 */
#define SBI_NACL_SHMEM_DBITMAP_OFFSET             (SBI_NACL_SHMEM_HFENCE_OFFSET + SBI_NACL_SHMEM_HFENCE_SIZE)
/** @brief 脏位图区大小 */
#define SBI_NACL_SHMEM_DBITMAP_SIZE               0x0080
/** @brief CSR 保存区偏移 */
#define SBI_NACL_SHMEM_CSR_OFFSET                 (SBI_NACL_SHMEM_DBITMAP_OFFSET + SBI_NACL_SHMEM_DBITMAP_SIZE)
/** @brief CSR 保存区大小（1024 个 XLEN 位寄存器） */
#define SBI_NACL_SHMEM_CSR_SIZE                   ((__riscv_xlen / 8) * 1024)
/** @brief 共享内存总大小 */
#define SBI_NACL_SHMEM_SIZE                       (SBI_NACL_SHMEM_CSR_OFFSET + SBI_NACL_SHMEM_CSR_SIZE)
/** @} */

/** @name CSR 保存区访问辅助宏
 * @{
 */
/**
 * @brief 计算 CSR 编号在 CSR 保存区中的索引
 *
 * @param __csr_num CSR 编号
 * @return CSR 在保存区中的索引
 */
#define SBI_NACL_SHMEM_CSR_INDEX(__csr_num)       ((((__csr_num) & 0xc00) >> 2) | ((__csr_num) & 0xff))
/** @} */

/** @name HFENCE 请求表项访问宏
 * @{
 */
/** @brief 单个 HFENCE 表项大小 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY_SZ            ((__riscv_xlen / 8) * 4)
/** @brief HFENCE 表项数量上限 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY_MAX           (SBI_NACL_SHMEM_HFENCE_SIZE / SBI_NACL_SHMEM_HFENCE_ENTRY_SZ)
/**
 * @brief 计算第 num 个 HFENCE 表项的偏移
 *
 * @param __num 表项索引
 * @return 表项相对共享内存起始地址的偏移
 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY(__num)        (SBI_NACL_SHMEM_HFENCE_OFFSET + (__num) * SBI_NACL_SHMEM_HFENCE_ENTRY_SZ)
/**
 * @brief 计算第 num 个 HFENCE 表项控制字段的偏移
 *
 * @param __num 表项索引
 * @return 控制字段相对共享内存起始地址的偏移
 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY_CTRL(__num)   SBI_NACL_SHMEM_HFENCE_ENTRY(__num)
/**
 * @brief 计算第 num 个 HFENCE 表项页号（PNUM）字段的偏移
 *
 * @param __num 表项索引
 * @return 页号字段相对共享内存起始地址的偏移
 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY_PNUM(__num)   (SBI_NACL_SHMEM_HFENCE_ENTRY(__num) + (__riscv_xlen / 8))
/**
 * @brief 计算第 num 个 HFENCE 表项页计数（PCOUNT）字段的偏移
 *
 * @param __num 表项索引
 * @return 页计数字段相对共享内存起始地址的偏移
 */
#define SBI_NACL_SHMEM_HFENCE_ENTRY_PCOUNT(__num) (SBI_NACL_SHMEM_HFENCE_ENTRY(__num) + ((__riscv_xlen / 8) * 3))
/** @} */

/** @name NACL HFENCE 控制字段的 ASID/VMID 布局
 * @{
 */
#if __riscv_xlen == 32
/** @brief 控制字段中 ASID 的位宽（RV32） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ASID_BITS 9
/** @brief 控制字段中 VMID 的位宽（RV32） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_VMID_BITS 7
#else
/** @brief 控制字段中 ASID 的位宽（RV64） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ASID_BITS 16
/** @brief 控制字段中 VMID 的位宽（RV64） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_VMID_BITS 14
#endif
/** @brief VMID 字段的移位量（等于 ASID 位宽） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_VMID_SHIFT    SBI_NACL_SHMEM_HFENCE_CTRL_ASID_BITS
/** @brief ASID 字段掩码 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ASID_MASK     ((1UL << SBI_NACL_SHMEM_HFENCE_CTRL_ASID_BITS) - 1)
/** @brief VMID 字段掩码 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_VMID_MASK     ((1UL << SBI_NACL_SHMEM_HFENCE_CTRL_VMID_BITS) - 1)
/** @} */

/** @name NACL HFENCE 控制字段的刷新阶布局
 * @{
 */
/** @brief 刷新阶（order）字段位宽 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_BITS    7
/** @brief 刷新阶字段移位量 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_SHIFT   (__riscv_xlen - 16)
/** @brief 刷新阶字段掩码 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_MASK    ((1UL << SBI_NACL_SHMEM_HFENCE_CTRL_ORDER_BITS) - 1)
/** @brief 刷新阶的基数（4KB 页偏移位数） */
#define SBI_NACL_SHMEM_HFENCE_ORDER_BASE         12
/** @} */

/** @name NACL HFENCE 控制字段的刷新类型布局
 * @{
 */
/** @brief 刷新类型字段位宽 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_BITS     4
/** @brief 刷新类型字段移位量 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_SHIFT    (__riscv_xlen - 8)
/** @brief 刷新类型字段掩码 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_MASK     ((1UL << SBI_NACL_SHMEM_HFENCE_CTRL_TYPE_BITS) - 1)
/** @} */

/** @name NACL HFENCE 刷新类型取值
 * @{
 */
/** @brief 按地址刷新客户机地址转换（HFENCE.GVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_GVMA          0x0
/** @brief 刷新全部客户机地址转换（HFENCE.GVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_ALL      0x1
/** @brief 按 VMID 刷新客户机地址转换（HFENCE.GVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_VMID     0x2
/** @brief 按 VMID 刷新全部客户机地址转换 */
#define SBI_NACL_SHMEM_HFENCE_TYPE_GVMA_VMID_ALL 0x3
/** @brief 按地址刷新虚拟化地址转换（HFENCE.VVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_VVMA          0x4
/** @brief 刷新全部虚拟化地址转换（HFENCE.VVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ALL      0x5
/** @brief 按 ASID 刷新虚拟化地址转换（HFENCE.VVMA） */
#define SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ASID     0x6
/** @brief 按 ASID 刷新全部虚拟化地址转换 */
#define SBI_NACL_SHMEM_HFENCE_TYPE_VVMA_ASID_ALL 0x7
/** @} */

/** @name NACL HFENCE 控制字段的挂起标志布局
 * @{
 */
/** @brief 挂起标志位宽 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_PEND_BITS     1
/** @brief 挂起标志移位量 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_PEND_SHIFT    (__riscv_xlen - 1)
/** @brief 挂起标志掩码 */
#define SBI_NACL_SHMEM_HFENCE_CTRL_PEND_MASK     ((1UL << SBI_NACL_SHMEM_HFENCE_CTRL_PEND_BITS) - 1)
/** @brief 挂起标志（置位表示请求待处理） */
#define SBI_NACL_SHMEM_HFENCE_CTRL_PEND          (SBI_NACL_SHMEM_HFENCE_CTRL_PEND_MASK << SBI_NACL_SHMEM_HFENCE_CTRL_PEND_SHIFT)
/** @} */

/** @name NACL CSR 自动交换区布局
 * @{
 */
/** @brief 自动交换 hstatus 的标志位 */
#define SBI_NACL_SHMEM_AUTOSWAP_FLAG_HSTATUS     (1 << 0)
/** @brief 自动交换 hstatus 的保存偏移 */
#define SBI_NACL_SHMEM_AUTOSWAP_HSTATUS          ((__riscv_xlen / 8) * 1)
/** @} */

/** @name NACL SRET 上下文区布局
 * @{
 */
/**
 * @brief 计算第 i 个通用寄存器在 SRET 区中的偏移
 *
 * @param __i 寄存器编号
 * @return 该寄存器槽位相对 SRET 区起始的偏移
 */
#define SBI_NACL_SHMEM_SRET_X(__i)               ((__riscv_xlen / 8) * (__i))
/** @brief SRET 区中寄存器槽位的最大索引 */
#define SBI_NACL_SHMEM_SRET_X_LAST               31
/** @} */

/** @name SBI 基础规范版本与扩展编号范围
 * @{
 */
/** @brief 主版本号在规范版本值中的移位量 */
#define SBI_SPEC_VERSION_MAJOR_SHIFT             24
/** @brief 主版本号掩码 */
#define SBI_SPEC_VERSION_MAJOR_MASK              0x7f
/** @brief 次版本号掩码 */
#define SBI_SPEC_VERSION_MINOR_MASK              0xffffff
/** @brief 厂商自定义扩展编号起始值 */
#define SBI_EXT_VENDOR_START                     0x09000000
/** @brief 厂商自定义扩展编号结束值 */
#define SBI_EXT_VENDOR_END                       0x09FFFFFF
/** @brief 固件自定义扩展编号起始值 */
#define SBI_EXT_FIRMWARE_START                   0x0A000000
/** @brief 固件自定义扩展编号结束值 */
#define SBI_EXT_FIRMWARE_END                     0x0AFFFFFF
/** @} */

/**
 * @brief 由主版本号和次版本号构造 SBI 规范版本值
 *
 * @param __major 主版本号
 * @param __minor 次版本号
 * @return 编码后的规范版本值
 */
#define SBI_SPEC_MK_VERSION(__major, __minor)    ((((__major) & SBI_SPEC_VERSION_MAJOR_MASK) << SBI_SPEC_VERSION_MAJOR_SHIFT) | (__minor))

/** @name SBI 返回错误码
 *
 * 除 SBI_SUCCESS 外，其余错误码均为负数。
 * @{
 */
/** @brief 成功 */
#define SBI_SUCCESS                              0
/** @brief 通用失败 */
#define SBI_ERR_FAILED                           -1
/** @brief 不支持该功能 */
#define SBI_ERR_NOT_SUPPORTED                    -2
/** @brief 参数无效 */
#define SBI_ERR_INVALID_PARAM                    -3
/** @brief 操作被拒绝 */
#define SBI_ERR_DENIED                           -4
/** @brief 地址无效 */
#define SBI_ERR_INVALID_ADDRESS                  -5
/** @brief 资源已经可用 */
#define SBI_ERR_ALREADY_AVAILABLE                -6
/** @brief 已经启动 */
#define SBI_ERR_ALREADY_STARTED                  -7
/** @brief 已经停止 */
#define SBI_ERR_ALREADY_STOPPED                  -8
/** @brief 共享内存不可用 */
#define SBI_ERR_NO_SHMEM                         -9

/** @brief 最后一个错误码 */
#define SBI_LAST_ERR                             SBI_ERR_ALREADY_STOPPED
/** @} */

#endif
