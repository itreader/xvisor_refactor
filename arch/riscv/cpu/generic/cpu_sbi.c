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
 * @file cpu_sbi.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief SBI 辅助函数的实现
 *
 * @details 封装运行在 M 模式的 SBI 固件所提供的 ECALL 服务，包括规范版本
 *          探测、错误码映射、CPU 位图到 HART 位图的转换、控制台字符收发、
 *          IPI 发送、定时器设置以及远程 FENCE 操作，并按探测到的
 *          SBI 规范版本选择 v0.1 或 v0.2 的实现。
 */

#include <cpu_sbi.h>
#include <generic_default_terminal.h>
#include <riscv_sbi.h>
#include <vmm_compiler.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_main.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>

/** @brief 当前探测到的 SBI 规范版本号，默认按 v0.1 处理 */
static uint64_t sbi_spec_version = SBI_SPEC_VERSION_DEFAULT;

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
 * @return SBI 固件通过 a0/a1 返回的 error/value 结果
 *
 * @details 按 RISC-V SBI 调用约定把扩展 ID、功能号和参数装入 a0~a7，
 *          执行 ecall 陷入 M 模式固件；返回后 a0 为错误码，a1 为附加返回值。
 */
struct sbiret sbi_ecall(int ext, int fid, uint64_t arg0, uint64_t arg1, uint64_t arg2, uint64_t arg3, uint64_t arg4, uint64_t arg5)
{
    struct sbiret ret;

    register ulong a0 asm("a0") = (ulong)(arg0);
    register ulong a1 asm("a1") = (ulong)(arg1);
    register ulong a2 asm("a2") = (ulong)(arg2);
    register ulong a3 asm("a3") = (ulong)(arg3);
    register ulong a4 asm("a4") = (ulong)(arg4);
    register ulong a5 asm("a5") = (ulong)(arg5);
    register ulong a6 asm("a6") = (ulong)(fid);
    register ulong a7 asm("a7") = (ulong)(ext);
    /* a0/a1 作为输入输出寄存器：返回时分别承载错误码与返回值 */
    asm volatile("ecall" : "+r"(a0), "+r"(a1) : "r"(a2), "r"(a3), "r"(a4), "r"(a5), "r"(a6), "r"(a7) : "memory");
    ret.error = a0;
    ret.value = a1;

    return ret;
}

/**
 * @brief 将 SBI 规范错误码转换为 Xvisor 错误码
 *
 * @param err SBI 规范定义的错误码
 * @return 成功返回 0，否则返回对应的 VMM_ERR_xxx 错误码
 */
int sbi_err_map_xvisor_errno(int err)
{
    switch (err) {
        case SBI_SUCCESS:
            return 0;

        case SBI_ERR_DENIED:
            return VMM_ERR_ACCESS;

        case SBI_ERR_INVALID_PARAM:
            return VMM_ERR_INVALID;

        case SBI_ERR_INVALID_ADDRESS:
            return VMM_ERR_FAULT;

        case SBI_ERR_NOT_SUPPORTED:
        case SBI_ERR_FAILED:
        default:
            return VMM_ERR_NOTSUPP;
    };
}

/**
 * @brief 将逻辑 CPU 位图转换为硬件 HART 位图
 *
 * @param cmask 输入的逻辑 CPU 位图
 * @param hmask 输出的硬件 HART 位图
 *
 * @details 遍历位图中的每个逻辑 CPU 并查询其 HART ID；映射失败或 HART
 *          编号超过 CONFIG_CPU_COUNT 的 CPU 会被跳过并打印告警。
 */
void sbi_cpumask_to_hartmask(const vmm_cpumask_t *cmask, vmm_cpumask_t *hmask)
{
    int      rc;
    uint32_t cpu;
    uint64_t hart;

    if (!cmask || !hmask) {
        return;
    }

    vmm_cpumask_clear(hmask);
    for_each_cpu(cpu, cmask)
    {
        rc = vmm_smp_map_hwid(cpu, &hart);

        if ((rc != 0) || (CONFIG_CPU_COUNT <= hart)) {
            vmm_lwarning("SBI", "invalid hart=%lu for cpu=%d\n", hart, cpu);
            continue;
        }

        vmm_cpumask_set_cpu(hart, hmask);
    }
}

/** @brief SBI DBCN 扩展是否可用 */
static bool            sbi_dbcn_avail;
/** @brief DBCN 控制台读操作使用的单字节缓冲区 */
static uint8_t         sbi_dbcn_read_char;
/** @brief 单字节缓冲区 sbi_dbcn_read_char 的物理地址 */
static physical_addr_t sbi_dbcn_read_pa;

/**
 * @brief 向控制台输出一个字符
 *
 * @param ch 要输出的字符
 *
 * @details 优先使用 SBI DBCN 扩展；DBCN 不可用时回退到 SBI v0.1 的
 *          console_putchar 调用。
 */
void sbi_console_putchar(int ch)
{
    if (!sbi_dbcn_avail) {
        sbi_ecall(SBI_EXT_0_1_CONSOLE_PUTCHAR, 0, ch, 0, 0, 0, 0, 0);
        return;
    }

    sbi_ecall(SBI_EXT_DBCN, SBI_EXT_DBCN_CONSOLE_WRITE_BYTE, ch, 0, 0, 0, 0, 0);
}

/**
 * @brief 从控制台读取一个字符
 *
 * @return 读取到的字符；无字符可读时返回 VMM_ERR_NOENT，出错时返回映射后的错误码
 *
 * @details DBCN 可用时把字符读到 sbi_dbcn_read_char 的物理地址再取回；
 *          DBCN 不可用时回退到 SBI v0.1 的 console_getchar。
 */
int sbi_console_getchar(void)
{
    struct sbiret ret;

    if (!sbi_dbcn_avail) {
        ret = sbi_ecall(SBI_EXT_0_1_CONSOLE_GETCHAR, 0, 0, 0, 0, 0, 0, 0);
        return ret.error;
    }

    sbi_dbcn_read_char = 0;
    ret                = sbi_ecall(
        SBI_EXT_DBCN, SBI_EXT_DBCN_CONSOLE_READ, 1,
#ifdef CONFIG_64BIT
        sbi_dbcn_read_pa, 0,
#else
        (uint64_t)sbi_dbcn_read_pa, ((uint64_t)sbi_dbcn_read_pa) >> 32,
#endif
        0, 0, 0);
    if (ret.error != 0) {
        return sbi_err_map_xvisor_errno(ret.error);
    }
    if (ret.value == 0) {
        return VMM_ERR_NOENT;
    }

    return sbi_dbcn_read_char;
}

/**
 * @brief 关闭当前 HART（SBI v0.1 语义）
 *
 * @return 始终返回 0
 */
int sbi_shutdown(void)
{
    sbi_ecall(SBI_EXT_0_1_SHUTDOWN, 0, 0, 0, 0, 0, 0, 0);

    return 0;
}

/**
 * @brief 清除当前 HART 上挂起的 IPI
 */
void sbi_clear_ipi(void)
{
    sbi_ecall(SBI_EXT_0_1_CLEAR_IPI, 0, 0, 0, 0, 0, 0, 0);
}

/**
 * @brief 使用 SBI v0.1 方式向目标 HART 发送 IPI
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @return 始终返回 0
 */
static int __sbi_send_ipi_v01(const uint64_t *hart_mask)
{
    sbi_ecall(SBI_EXT_0_1_SEND_IPI, 0, (uint64_t)hart_mask, 0, 0, 0, 0, 0);
    return 0;
}

/**
 * @brief 使用 SBI v0.1 方式设置定时器
 *
 * @param stime_value 下一次定时器事件应触发的时刻（time 计数值）
 */
static void __sbi_set_timer_v01(uint64_t stime_value)
{
#ifdef CONFIG_64BIT
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, stime_value, 0, 0, 0, 0, 0);
#else
    sbi_ecall(SBI_EXT_0_1_SET_TIMER, 0, stime_value, stime_value >> 32, 0, 0, 0, 0);
#endif
}

/**
 * @brief 使用 SBI v0.1 方式执行远程 FENCE 操作
 *
 * @param fid RFENCE 功能号
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 地址范围起始值
 * @param size 地址范围大小
 * @param arg4 带 ASID 的功能号使用的附加参数
 * @param arg5 当前未使用
 * @return 成功返回 0，功能号未知时返回 VMM_ERR_INVALID
 */
static int __sbi_rfence_v01(uint64_t fid, const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t arg4, uint64_t arg5)
{
    int result = 0;

    switch (fid) {
        case SBI_EXT_RFENCE_REMOTE_FENCE_I:
            sbi_ecall(SBI_EXT_0_1_REMOTE_FENCE_I, 0, (uint64_t)hart_mask, 0, 0, 0, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA:
            sbi_ecall(SBI_EXT_0_1_REMOTE_SFENCE_VMA, 0, (uint64_t)hart_mask, start, size, 0, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID:
            sbi_ecall(SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID, 0, (uint64_t)hart_mask, start, size, arg4, 0, 0);
            break;

        default:
            vmm_printf("%s: unknown function ID [%lu]\n", __func__, fid);
            result = VMM_ERR_INVALID;
            break;
    };

    return result;
}

/**
 * @brief 使用 SBI v0.2 TIME 扩展设置定时器
 *
 * @param stime_value 下一次定时器事件应触发的时刻（time 计数值）
 */
static void __sbi_set_timer_v02(uint64_t stime_value)
{
#ifdef CONFIG_64BIT
    sbi_ecall(SBI_EXT_TIME, SBI_EXT_TIME_SET_TIMER, stime_value, 0, 0, 0, 0, 0);
#else
    sbi_ecall(SBI_EXT_TIME, SBI_EXT_TIME_SET_TIMER, stime_value, stime_value >> 32, 0, 0, 0, 0);
#endif
}

/**
 * @brief 使用 SBI v0.2 IPI 扩展向一组 HART 发送 IPI 的单次调用
 *
 * @param hmask HART 位图
 * @param hbase 位图对应的起始 HART 编号
 * @return 成功返回 0，失败时返回映射后的错误码
 */
static int __sbi_send_ipi_v02_real(uint64_t hmask, uint64_t hbase)
{
    struct sbiret ret = {0};
    int           result;

    ret = sbi_ecall(SBI_EXT_IPI, SBI_EXT_IPI_SEND_IPI, hmask, hbase, 0, 0, 0, 0);

    if (ret.error != 0) {
        result = sbi_err_map_xvisor_errno(ret.error);
        vmm_printf(
            "%s: hmask=0x%lx hbase=%lu failed "
            "(error %d)\n",
            __func__, hmask, hbase, result);
        return result;
    }

    return 0;
}

/**
 * @brief 使用 SBI v0.2 IPI 扩展发送 IPI
 *
 * @param hart_mask 指向目标 HART 位图的指针，为 NULL 时表示所有 HART
 * @return 成功返回 0，失败时返回映射后的错误码
 *
 * @details 把目标 HART 编号压缩成 (hbase, hmask) 对后分批下发，避免单个
 *          位图宽度超过机器字长。
 */
static int __sbi_send_ipi_v02(const uint64_t *hart_mask)
{
    uint64_t hart, hmask, hbase;
    int      result;

    if (!hart_mask) {
        return __sbi_send_ipi_v02_real(0UL, -1UL);
    }

    hmask = 0;
    hbase = 0;
    for_each_set_bit(hart, hart_mask, CONFIG_CPU_COUNT)
    {
        if ((hmask != 0) && ((hbase + BITS_PER_LONG) <= hart)) {
            result = __sbi_send_ipi_v02_real(hmask, hbase);

            if (result != 0) {
                return result;
            }

            hmask = 0;
            hbase = 0;
        }

        if (!hmask) {
            hbase = hart;
        }

        hmask |= 1UL << (hart - hbase);
    }

    if (hmask != 0) {
        result = __sbi_send_ipi_v02_real(hmask, hbase);

        if (result != 0) {
            return result;
        }
    }

    return 0;
}

/**
 * @brief 使用 SBI v0.2 RFENCE 扩展执行单次远程 FENCE
 *
 * @param fid RFENCE 功能号
 * @param hmask HART 位图
 * @param hbase 位图对应的起始 HART 编号
 * @param start 地址范围起始值
 * @param size 地址范围大小
 * @param arg4 带 ASID/VMID 的功能号使用的附加参数
 * @return 成功返回 0，失败时返回映射后的错误码
 */
static int __sbi_rfence_v02_real(uint64_t fid, uint64_t hmask, uint64_t hbase, uint64_t start, uint64_t size, uint64_t arg4)
{
    struct sbiret ret    = {0};
    int           result = 0;

    switch (fid) {
        case SBI_EXT_RFENCE_REMOTE_FENCE_I:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, 0, 0, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, arg4, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA_VMID:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, arg4, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, 0, 0);
            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA_ASID:
            ret = sbi_ecall(SBI_EXT_RFENCE, fid, hmask, hbase, start, size, arg4, 0);
            break;

        default:
            vmm_printf("%s: unknown function ID [%lu]\n", __func__, fid);
            result = VMM_ERR_INVALID;
            break;
    };

    if (ret.error != 0) {
        result = sbi_err_map_xvisor_errno(ret.error);
        vmm_printf("%s: hbase=%lu hmask=0x%lx failed (error %d)\n", __func__, hbase, hmask, result);
    }

    return result;
}

/**
 * @brief 使用 SBI v0.2 RFENCE 扩展执行远程 FENCE
 *
 * @param fid RFENCE 功能号
 * @param hart_mask 指向目标 HART 位图的指针，为 NULL 时表示所有 HART
 * @param start 地址范围起始值
 * @param size 地址范围大小
 * @param arg4 带 ASID/VMID 的功能号使用的附加参数
 * @param arg5 当前未使用
 * @return 成功返回 0，失败时返回映射后的错误码
 */
static int __sbi_rfence_v02(uint64_t fid, const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t arg4, uint64_t arg5)
{
    uint64_t hart, hmask, hbase;
    int      result;

    if (!hart_mask) {
        return __sbi_rfence_v02_real(fid, 0UL, -1UL, start, size, arg4);
    }

    hmask = 0;
    hbase = 0;
    for_each_set_bit(hart, hart_mask, CONFIG_CPU_COUNT)
    {
        if ((hmask != 0) && ((hbase + BITS_PER_LONG) <= hart)) {
            result = __sbi_rfence_v02_real(fid, hmask, hbase, start, size, arg4);

            if (result != 0) {
                return result;
            }

            hmask = 0;
            hbase = 0;
        }

        if (!hmask) {
            hbase = hart;
        }

        hmask |= 1UL << (hart - hbase);
    }

    if (hmask != 0) {
        result = __sbi_rfence_v02_real(fid, hmask, hbase, start, size, arg4);

        if (result != 0) {
            return result;
        }
    }

    return 0;
}

/** @brief 当前使用的定时器设置实现，默认是 SBI v0.1 版本 */
static void (*__sbi_set_timer)(uint64_t stime)          = __sbi_set_timer_v01;
/** @brief 当前使用的 IPI 发送实现，默认是 SBI v0.1 版本 */
static int (*__sbi_send_ipi)(const uint64_t *hart_mask) = __sbi_send_ipi_v01;
/** @brief 当前使用的远程 FENCE 实现，默认是 SBI v0.1 版本 */
static int (*__sbi_rfence)(uint64_t fid, const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t arg4, uint64_t arg5) = __sbi_rfence_v01;

/**
 * @brief 向一组目标 HART 发送 IPI
 *
 * @param hart_mask 指向目标 HART 位图的指针
 */
void sbi_send_ipi(const uint64_t *hart_mask)
{
    __sbi_send_ipi(hart_mask);
}

/**
 * @brief 为下一次定时器事件编程定时器
 *
 * @param stime_value 下一次定时器事件应触发的时刻（time 计数值）
 */
void sbi_set_timer(uint64_t stime_value)
{
    __sbi_set_timer(stime_value);
}

/**
 * @brief 向一组目标 HART 发送 FENCE.I
 *
 * @param hart_mask 指向目标 HART 位图的指针
 */
void sbi_remote_fence_i(const uint64_t *hart_mask)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_FENCE_I, hart_mask, 0, 0, 0, 0);
}

/**
 * @brief 向一组目标 HART 发送 SFENCE.VMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 */
void sbi_remote_sfence_vma(const uint64_t *hart_mask, uint64_t start, uint64_t size)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_SFENCE_VMA, hart_mask, start, size, 0, 0);
}

/**
 * @brief 向一组目标 HART 发送带 ASID 的 SFENCE.VMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 * @param asid 地址空间 ID
 */
void sbi_remote_sfence_vma_asid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t asid)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID, hart_mask, start, size, asid, 0);
}

/**
 * @brief 向一组目标 HART 发送 HFENCE.GVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 客户机物理地址起始值
 * @param size 客户机物理地址范围大小
 */
void sbi_remote_hfence_gvma(const uint64_t *hart_mask, uint64_t start, uint64_t size)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA, hart_mask, start, size, 0, 0);
}

/**
 * @brief 向一组目标 HART 发送带 VMID 的 HFENCE.GVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 客户机物理地址起始值
 * @param size 客户机物理地址范围大小
 * @param vmid 虚拟机 ID
 */
void sbi_remote_hfence_gvma_vmid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t vmid)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA_VMID, hart_mask, start, size, vmid, 0);
}

/**
 * @brief 向一组目标 HART 发送 HFENCE.VVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 */
void sbi_remote_hfence_vvma(const uint64_t *hart_mask, uint64_t start, uint64_t size)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA, hart_mask, start, size, 0, 0);
}

/**
 * @brief 向一组目标 HART 发送带 ASID 的 HFENCE.VVMA
 *
 * @param hart_mask 指向目标 HART 位图的指针
 * @param start 虚拟地址起始值
 * @param size 虚拟地址范围大小
 * @param asid 地址空间 ID
 */
void sbi_remote_hfence_vvma_asid(const uint64_t *hart_mask, uint64_t start, uint64_t size, uint64_t asid)
{
    __sbi_rfence(SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA_ASID, hart_mask, start, size, asid, 0);
}

/**
 * @brief 调用 SBI base 扩展的功能号并返回结果
 *
 * @param fid base 扩展内的功能号
 * @return 调用成功时返回 SBI 返回值，失败时返回 SBI 错误码
 */
static long sbi_ext_base_func(long fid)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_BASE, fid, 0, 0, 0, 0, 0, 0);

    if (!ret.error) {
        return ret.value;
    } else {
        return ret.error;
    }
}

/** @brief 获取 SBI 规范版本号 */
#define sbi_get_spec_version()     sbi_ext_base_func(SBI_EXT_BASE_GET_SPEC_VERSION)

/** @brief 获取 SBI 实现的 ID */
#define sbi_get_firmware_id()      sbi_ext_base_func(SBI_EXT_BASE_GET_IMP_ID)

/** @brief 获取 SBI 实现的版本号 */
#define sbi_get_firmware_version() sbi_ext_base_func(SBI_EXT_BASE_GET_IMP_VERSION)

/**
 * @brief 探测指定 SBI 扩展是否受支持
 *
 * @param extid 扩展 ID
 * @return 受支持时返回大于 0 的探测值，不受支持时返回 VMM_ERR_NOTSUPP
 */
int sbi_probe_extension(long extid)
{
    struct sbiret ret;

    ret = sbi_ecall(SBI_EXT_BASE, SBI_EXT_BASE_PROBE_EXT, extid, 0, 0, 0, 0, 0);

    if ((ret.error == 0) && (ret.value != 0)) {
        return ret.value;
    }

    return VMM_ERR_NOTSUPP;
}

/**
 * @brief 检查底层 SBI 实现是否仅为 v0.1
 *
 * @return 仅支持 v0.1 时返回 1，否则返回 0
 */
int sbi_spec_is_0_1(void)
{
    return (sbi_spec_version == SBI_SPEC_VERSION_DEFAULT) ? 1 : 0;
}

/**
 * @brief 检查底层 SBI 实现是否提供 v0.2 的 RFENCE 扩展
 *
 * @return 提供时返回 1，否则返回 0
 */
int sbi_has_0_2_rfence(void)
{
    return (__sbi_rfence == __sbi_rfence_v01) ? 0 : 1;
}

/**
 * @brief 获取 SBI 规范的主版本号
 *
 * @return 主版本号
 */
uint64_t sbi_major_version(void)
{
    return (sbi_spec_version >> SBI_SPEC_VERSION_MAJOR_SHIFT) & SBI_SPEC_VERSION_MAJOR_MASK;
}

/**
 * @brief 获取 SBI 规范的次版本号
 *
 * @return 次版本号
 */
uint64_t sbi_minor_version(void)
{
    return sbi_spec_version & SBI_SPEC_VERSION_MINOR_MASK;
}

/**
 * @brief 默认终端驱动的字符输出回调
 *
 * @param ch 要输出的字符
 * @return 始终返回 VMM_OK
 */
static int sbi_default_terminal_putc(uint8_t ch)
{
    sbi_console_putchar(ch);
    return VMM_OK;
}

/**
 * @brief 默认终端驱动的字符输入回调
 *
 * @param ch 指向接收字符的缓冲区
 * @return 成功返回 VMM_OK，无字符可读时返回 VMM_ERR_IO
 */
static int sbi_default_terminal_getc(uint8_t *ch)
{
    int rch = sbi_console_getchar();

    if (rch < 0) {
        return VMM_ERR_IO;
    }

    *ch = rch;

    return VMM_OK;
}

/**
 * @brief 默认终端驱动的初始化回调
 *
 * @param node 设备树节点，当前未使用
 * @return 虚拟地址到物理地址转换函数的返回值
 *
 * @details 预先计算 DBCN 单字符读取缓冲区的物理地址，供 SBI DBCN
 *          控制台读接口直接写入。
 */
static int sbi_default_terminal_init(vmm_device_tree_node_t *node)
{
    return vmm_host_virtualAddr_to_physicalAddr((virtual_addr_t)&sbi_dbcn_read_char, &sbi_dbcn_read_pa);
}

/** @brief 默认终端操作集（基于 SBI 控制台接口） */
static struct default_terminal_ops sbi_default_terminal_ops = {
    .putc = sbi_default_terminal_putc,
    .getc = sbi_default_terminal_getc,
    .init = sbi_default_terminal_init,
};

/**
 * @brief 通过 SBI SRST 扩展请求系统复位
 *
 * @param type 复位类型
 * @param reason 复位原因
 *
 * @details SRST 复位成功后不会返回，因此执行到下一行即表示请求失败，
 *          直接打印错误信息。
 */
static void __sbi_srst_reset(uint64_t type, uint64_t reason)
{
    sbi_ecall(SBI_EXT_SRST, SBI_EXT_SRST_RESET, type, reason, 0, 0, 0, 0);
    vmm_printf("%s: type=0x%lx reason=0x%lx failed\n", __func__, type, reason);
}

/**
 * @brief 通过 SBI SRST 扩展关闭系统
 *
 * @return 始终返回 0
 */
static int sbi_srst_shutdown(void)
{
    __sbi_srst_reset(SBI_SRST_RESET_TYPE_SHUTDOWN, SBI_SRST_RESET_REASON_NONE);

    return 0;
}

/**
 * @brief 通过 SBI SRST 扩展冷复位系统
 *
 * @return 始终返回 0
 */
static int sbi_srst_reset(void)
{
    __sbi_srst_reset(SBI_SRST_RESET_TYPE_COLD_REBOOT, SBI_SRST_RESET_REASON_NONE);

    return 0;
}

/**
 * @brief 初始化 SBI 支持
 *
 * @return 始终返回 0
 *
 * @details 探测 SBI 规范版本，并据此为定时器、IPI、RFENCE 选择 v0.1 或
 *          v0.2 的实现；同时注册 SRST 关机/复位回调并探测 DBCN 扩展。
 */
int __init sbi_init(void)
{
    int ret;

    ret = sbi_get_spec_version();

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (ret > 0) {
        sbi_spec_version = ret;
    }

    vmm_init_printf("SBI specification v%lu.%lu detected\n", sbi_major_version(), sbi_minor_version());

    if (!sbi_spec_is_0_1()) {
        vmm_init_printf("SBI implementation ID=0x%lx Version=0x%lx\n", sbi_get_firmware_id(), sbi_get_firmware_version());

        if (sbi_probe_extension(SBI_EXT_TIME) > 0) {
            __sbi_set_timer = __sbi_set_timer_v02;
            vmm_init_printf("SBI TIME extension detected\n");
        }

        if (sbi_probe_extension(SBI_EXT_IPI) > 0) {
            __sbi_send_ipi = __sbi_send_ipi_v02;
            vmm_init_printf("SBI IPI extension detected\n");
        }

        if (sbi_probe_extension(SBI_EXT_RFENCE) > 0) {
            __sbi_rfence = __sbi_rfence_v02;
            vmm_init_printf("SBI RFENCE extension detected\n");
        }

        if (sbi_probe_extension(SBI_EXT_SRST) > 0) {
            vmm_register_system_shutdown(sbi_srst_shutdown);
            vmm_register_system_reset(sbi_srst_reset);
            vmm_init_printf("SBI SRST extension detected\n");
        }

        if ((sbi_spec_version >= SBI_SPEC_MK_VERSION(2, 0)) && (sbi_probe_extension(SBI_EXT_DBCN) > 0)) {
            sbi_dbcn_avail = TRUE;
            vmm_init_printf("SBI DBCN extension detected\n");
        }
    } else {
        vmm_register_system_shutdown(sbi_shutdown);
    }

    if (!sbi_has_0_2_rfence()) {
        vmm_init_printf("WARNING: SBI RFENCE not available !\n");
    }

    default_terminal_set_initial_ops(&sbi_default_terminal_ops);

    return 0;
}
