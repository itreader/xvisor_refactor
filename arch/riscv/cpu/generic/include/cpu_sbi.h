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
 * @file cpu_sbi.h
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief 监管者二进制接口（SBI）辅助函数头文件
 *
 * @details 封装运行在 M 模式的 SBI 固件所提供的 ECALL 服务，包括规范版本
 *          探测、错误码映射、CPU 位图与 HART 位图转换、控制台字符收发、
 *          IPI 发送、定时器设置以及远程 FENCE 操作。
 */

#ifndef __CPU_SBI_H__
#define __CPU_SBI_H__

#include <vmm_types.h>

/** @brief SBI v0.1 规范版本号的默认取值 */
#define SBI_SPEC_VERSION_DEFAULT 0x1

struct vmm_cpumask;
/** @brief CPU 位图类型（前向声明） */
typedef struct vmm_cpumask vmm_cpumask_t;

/**
 * @brief SBI ECALL 的返回结果
 *
 * 对应 SBI 规范中 a0（error）与 a1（value）两个返回寄存器。
 */
struct sbiret {
    long error; /**< SBI 规范错误码，SBI_SUCCESS 表示调用成功 */
    long value; /**< 成功时返回的附加数值，含义由具体扩展定义 */
};

/**
 * @brief 发起一次 SBI ECALL 调用
 *
 * @param ext 扩展 ID（对应 a7 寄存器）
 * @param fid 扩展内的功能号（对应 a6 寄存器）
 * @param arg0 第一个参数（对应 a0 寄存器）
 * @param arg1 第二个参数（对应 a1 寄存器）
 * @param arg2 第三个参数（对应 a2 寄存器）
 * @param arg3 第四个参数（对应 a3 寄存器）
 * @param arg4 第五个参数（对应 a4 寄存器）
 * @param arg5 第六个参数（对应 a5 寄存器）
 * @return SBI 固件返回的 error/value 结果
 */
struct sbiret sbi_ecall(int ext, int fid, uint64_t arg0, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4, uint64_t arg5);

/**
 * @brief 将 SBI 规范错误码转换为 Xvisor 错误码
 *
 * @param err SBI 规范定义的错误码
 * @return 成功返回 VMM_OK，否则返回对应的 VMM_ERR_xxx 错误码
 */
int sbi_err_map_xvisor_errno(int err);

/**
 * @brief 将逻辑 CPU 位图转换为硬件 HART 位图
 *
 * @param cmask 输入的逻辑 CPU 位图
 * @param hmask 输出的硬件 HART 位图
 *
 * @details 对位图中的每个逻辑 CPU 查询其 HART ID，映射失败或 HART 编号
 *          越界的 CPU 会被跳过并打印告警。
 */
void sbi_cpumask_to_hartmask(const vmm_cpumask_t *cmask, vmm_cpumask_t *hmask);

/**
 * @brief 向控制台设备写入一个字符
 *
 * @param ch 要写入控制台的字符
 *
 * @details 优先使用 SBI DBCN 扩展；不可用时回退到 SBI v0.1 的
 *          console_putchar 调用。
 */
void sbi_console_putchar(int ch);

/**
 * @brief 从控制台设备读取一个字符
 *
 * @return 读取到的字符；无可用字符或出错时返回负的错误码
 */
int sbi_console_getchar(void);

/**
 * @brief 关闭所有 HART，停止执行监管者代码
 *
 * @return 始终返回 0
 */
int sbi_shutdown(void);

/**
 * @brief 清除当前 HART 上挂起的 IPI
 */
void sbi_clear_ipi(void);

/**
 * @brief 向一组目标 HART 发送 IPI
 *
 * @param hart_mask 指向目标 HART 位图的指针
 */
void sbi_send_ipi(const uint64_t *hart_mask);

/**
 * @brief 为下一次定时器事件编程定时器
 *
 * @param stime_value 下一次定时器事件应触发的时刻（time 计数值）
 */
void sbi_set_timer(uint64_t stime_value);

/**
 * @brief 向一组目标 HART 发送 FENCE.I
 *
 * @param hart_mask 指向目标 HART 位图的指针
 */
void sbi_remote_fence_i(const uint64_t *hart_mask);

/**
 * @brief 向一组目标 HART 发送 SFENCE.VMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 */
void sbi_remote_sfence_vma(const uint64_t *hart_mask, uint64_t start, uint64_t size);

/**
 * @brief 向一组目标 HART 发送带 ASID 的 SFENCE.VMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 * @param asid 地址空间 ID
 */
void sbi_remote_sfence_vma_asid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t asid);

/**
 * @brief 向一组目标 HART 发送 HFENCE.GVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 客户机物理地址起始值
 * @param size 客户机物理地址范围大小
 */
void sbi_remote_hfence_gvma(const uint64_t *hart_mask, uint64_t start, uint64_t size);

/**
 * @brief 向一组目标 HART 发送带 VMID 的 HFENCE.GVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 客户机物理地址起始值
 * @param size 客户机物理地址范围大小
 * @param vmid 虚拟机 ID
 */
void sbi_remote_hfence_gvma_vmid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t vmid);

/**
 * @brief 向一组目标 HART 发送 HFENCE.VVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 */
void sbi_remote_hfence_vvma(const uint64_t *hart_mask, uint64_t start, uint64_t size);

/**
 * @brief 向一组目标 HART 发送带 ASID 的 HFENCE.VVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 * @param asid 地址空间 ID
 */
void sbi_remote_hfence_vvma_asid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t asid);

/**
 * @brief 检查指定的 SBI 扩展是否受支持
 *
 * @param ext 扩展 ID
 * @return 受支持时返回大于 0 的扩展探测值，不受支持时返回 VMM_ERR_NOTSUPP
 */
int sbi_probe_extension(long ext);

/**
 * @brief 检查底层 SBI 实现是否仅为 v0.1
 *
 * @return 仅支持 SBI v0.1 时返回 1，否则返回 0
 */
int sbi_spec_is_0_1(void);

/**
 * @brief 检查底层 SBI 实现是否提供 v0.2 的 RFENCE 扩展
 *
 * @return 支持时返回 1，否则返回 0
 */
int sbi_has_0_2_rfence(void);

/**
 * @brief 获取 SBI 规范的主版本号
 *
 * @return 主版本号
 */
uint64_t sbi_major_version(void);

/**
 * @brief 获取 SBI 规范的次版本号
 *
 * @return 次版本号
 */
uint64_t sbi_minor_version(void);

/**
 * @brief 初始化 SBI 库
 *
 * @details 探测 SBI 规范版本及各扩展的支持情况，并为定时器、IPI、
 *          RFENCE、SRST、DBCN 等操作选择对应的实现。
 *
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int sbi_init(void);

#ifdef CONFIG_SMP
/**
 * @brief 初始化 SBI IPI 驱动
 *
 * @return 成功返回 VMM_OK，失败返回 VMM_ERR_xxx 错误码
 */
int sbi_ipi_init(void);
#else
/**
 * @brief 初始化 SBI IPI 驱动（单核构建下的空实现）
 *
 * @return 始终返回 0
 */
static inline int sbi_ipi_init(void)
{
    return 0;
}
#endif

#endif
