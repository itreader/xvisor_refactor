/**
 * Copyright (c) 2020 Western Digital Corporation or its affiliates.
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
 * @file cpu_vcpu_sbi_replace.c
 * @author Anup Patel (anup.patel@wdc.com)
 * @brief SBI v0.2 替换类扩展（replacement extensions）的实现
 *
 * @details 实现 SBI v0.2 规范中由监管者直接替代底层固件处理的扩展：
 *          TIME、IPI、RFENCE、SRST 与 DBCN，使客户机的 SBI 调用在
 *          虚拟 CPU 上下文内完成，而无需陷入宿主固件。
 */

#include <cpu_guest_serial.h>
#include <cpu_sbi.h>
#include <cpu_vcpu_nested.h>
#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_timer.h>
#include <generic_mmu.h>
#include <riscv_sbi.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_macros.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>
#include <vio/vmm_vserial.h>

/**
 * @brief 处理 SBI TIME 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_TIME）
 * @param func_id TIME 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针（当前未使用）
 * @return 成功返回 0，功能号不受支持时返回 SBI_ERR_NOT_SUPPORTED
 *
 * @details RV32 下客户机把 64 位时间值拆分在 args[1]:args[0] 中传递，
 *          这里负责重新拼装后启动虚拟 CPU 的定时器。
 */
static int vcpu_sbi_time_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    if (func_id != SBI_EXT_TIME_SET_TIMER) {
        return SBI_ERR_NOT_SUPPORTED;
    }

    if (riscv_private(vcpu)->xlen == 32) {
        cpu_vcpu_timer_start(vcpu, ((uint64_t)args[1] << 32) | (uint64_t)args[0]);
    } else {
        cpu_vcpu_timer_start(vcpu, (uint64_t)args[0]);
    }

    return 0;
}

/** @brief SBI TIME 扩展的操作集定义 */
const struct cpu_vcpu_sbi_extension vcpu_sbi_time = {
    .name        = "time",
    .extid_start = SBI_EXT_TIME,
    .extid_end   = SBI_EXT_TIME,
    .handle      = vcpu_sbi_time_ecall,
};

/**
 * @brief 处理 SBI RFENCE 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_RFENCE）
 * @param func_id RFENCE 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针（当前未使用）
 * @return 成功返回 0，功能号不受支持时返回 SBI_ERR_NOT_SUPPORTED
 *
 * @details 先按调用者给出的 HART 位图与基址筛选目标虚拟 CPU，汇总其所在
 *          宿主 CPU 后转换为 HART 位图，再向宿主固件发起对应的远程 FENCE
 *          调用。嵌套虚拟化开启时还会刷新嵌套软件 TLB，并在需要时临时
 *          切换 hgatp 中的 VMID。
 */
static int vcpu_sbi_rfence_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    uint32_t                  host_cpu;
    vmm_vcpu_t               *rvcpu;
    vmm_cpumask_t             cm, hm;
    struct vmm_guest         *guest = vcpu->guest;
    uint64_t                  hgatp, hmask = args[0], hbase = args[1];
    struct riscv_priv_nested *nprivate = riscv_nested_private(vcpu);

    vmm_cpumask_clear(&cm);
    vmm_manager_for_each_guest_vcpu(rvcpu, guest)
    {
        if (!(vmm_manager_vcpu_get_state(rvcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
            continue;
        }

        if (hbase != -1UL) {
            if (rvcpu->subid < hbase) {
                continue;
            }

            if (!(hmask & (1UL << (rvcpu->subid - hbase)))) {
                continue;
            }
        }

        if (vmm_manager_vcpu_get_hcpu(rvcpu, &host_cpu) != 0) {
            continue;
        }

        vmm_cpumask_set_cpu(host_cpu, &cm);
    }
    sbi_cpumask_to_hartmask(&cm, &hm);

    switch (func_id) {
        case SBI_EXT_RFENCE_REMOTE_FENCE_I:
            sbi_remote_fence_i(vmm_cpumask_bits(&hm));
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA:
            sbi_remote_hfence_vvma(vmm_cpumask_bits(&hm), args[2], args[3]);
            break;

        case SBI_EXT_RFENCE_REMOTE_SFENCE_VMA_ASID:
            sbi_remote_hfence_vvma_asid(vmm_cpumask_bits(&hm), args[2], args[3], args[4]);
            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA:
        case SBI_EXT_RFENCE_REMOTE_HFENCE_GVMA_VMID:
            /* 刷新调用者虚拟 CPU 的嵌套软件 TLB */
            cpu_vcpu_nested_software_tlb_flush(vcpu, args[2], args[3]);

            if (mmu_page_table_has_hw_tag(nprivate->page_table)) {
                /*
                 * 嵌套虚拟化使用两个 VMID：一个用于虚拟 HS/U 模式，
                 * 另一个用于虚拟 VS/VU 模式。因此需要把客户机的远程
                 * HFENCE.GVMA 限制在虚拟 VS/VU 模式所用的 VMID 上。
                 */
                sbi_remote_hfence_gvma_vmid(vmm_cpumask_bits(&hm), args[2], args[3], mmu_page_table_has_hw_tag(nprivate->page_table));
            } else {
                /*
                 * 硬件不支持 VMID，因此在所有 VMID 上执行远程
                 * HFENCE.GVMA。
                 */
                sbi_remote_hfence_gvma(vmm_cpumask_bits(&hm), args[2], args[3]);
            }

            break;

        case SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA:
        case SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA_ASID:
            hgatp = 0;

            if (mmu_page_table_has_hw_tag(nprivate->page_table)) {
                /*
                 * 嵌套虚拟化使用两个 VMID：一个用于虚拟 HS/U 模式，
                 * 另一个用于虚拟 VS/VU 模式。因此在向宿主固件转发
                 * SBI 调用之前需要先切换 hgatp.VMID。
                 */
                hgatp = mmu_page_table_hw_tag(nprivate->page_table);
                hgatp = csr_swap(CSR_HGATP, hgatp << HGATP_VMID_SHIFT);
            }

            if (func_id == SBI_EXT_RFENCE_REMOTE_HFENCE_VVMA) {
                sbi_remote_hfence_vvma(vmm_cpumask_bits(&hm), args[2], args[3]);
            } else {
                sbi_remote_hfence_vvma_asid(vmm_cpumask_bits(&hm), args[2], args[3], args[4]);
            }

            if (mmu_page_table_has_hw_tag(nprivate->page_table)) {
                csr_write(CSR_HGATP, hgatp);
            }

            break;

        default:
            return SBI_ERR_NOT_SUPPORTED;
    };

    return 0;
}

/** @brief SBI RFENCE 扩展的操作集定义 */
const struct cpu_vcpu_sbi_extension vcpu_sbi_rfence = {
    .name        = "rfence",
    .extid_start = SBI_EXT_RFENCE,
    .extid_end   = SBI_EXT_RFENCE,
    .handle      = vcpu_sbi_rfence_ecall,
};

/**
 * @brief 处理 SBI IPI 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_IPI）
 * @param func_id IPI 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针（当前未使用）
 * @return 成功返回 0，功能号不受支持时返回 SBI_ERR_NOT_SUPPORTED
 *
 * @details 按 (hbase, hmask) 筛选处于可中断状态的客户机虚拟 CPU，
 *          并向其注入 VS 模式软件中断。
 */
static int vcpu_sbi_ipi_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    vmm_vcpu_t       *rvcpu;
    struct vmm_guest *guest = vcpu->guest;
    uint64_t          hmask = args[0], hbase = args[1];

    if (func_id != SBI_EXT_IPI_SEND_IPI) {
        return SBI_ERR_NOT_SUPPORTED;
    }

    vmm_manager_for_each_guest_vcpu(rvcpu, guest)
    {
        if (!(vmm_manager_vcpu_get_state(rvcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
            continue;
        }

        if (hbase != -1UL) {
            if (rvcpu->subid < hbase) {
                continue;
            }

            if (!(hmask & (1UL << (rvcpu->subid - hbase)))) {
                continue;
            }
        }

        vmm_vcpu_irq_assert(rvcpu, IRQ_VS_SOFT, 0x0);
    }

    return 0;
}

/** @brief SBI IPI 扩展的操作集定义 */
const struct cpu_vcpu_sbi_extension vcpu_sbi_ipi = {
    .name        = "ipi",
    .extid_start = SBI_EXT_IPI,
    .extid_end   = SBI_EXT_IPI,
    .handle      = vcpu_sbi_ipi_ecall,
};

/**
 * @brief 处理 SBI SRST 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_SRST）
 * @param func_id SRST 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针（当前未使用）
 * @return 成功返回 0，参数非法或功能号不受支持时返回对应的 SBI 错误码
 *
 * @details 复位类型与复位原因必须能放进 32 位，否则视为非法参数；
 *          关机与冷/热复位请求转交给虚拟机管理器处理。
 */
static int vcpu_sbi_srst_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    int               ret;
    struct vmm_guest *guest = vcpu->guest;

    if (func_id != SBI_EXT_SRST_RESET) {
        return SBI_ERR_NOT_SUPPORTED;
    }

    if ((((uint32_t)-1U) <= ((uint64_t)args[0])) || (((uint32_t)-1U) <= ((uint64_t)args[1]))) {
        return SBI_ERR_INVALID_PARAM;
    }

    switch (args[0]) {
        case SBI_SRST_RESET_TYPE_SHUTDOWN:
            ret = vmm_manager_guest_shutdown_request(guest);

            if (ret != 0) {
                vmm_printf(
                    "%s: guest %s shutdown request failed "
                    "with error = %d\n",
                    __func__, guest->name, ret);
            }

            break;

        case SBI_SRST_RESET_TYPE_COLD_REBOOT:
        case SBI_SRST_RESET_TYPE_WARM_REBOOT:
            ret = vmm_manager_guest_reboot_request(guest);

            if (ret != 0) {
                vmm_printf(
                    "%s: guest %s reset request failed "
                    "with error = %d\n",
                    __func__, guest->name, ret);
            }

            break;

        default:
            return SBI_ERR_NOT_SUPPORTED;
    };

    return 0;
}

/** @brief SBI SRST 扩展的操作集定义 */
const struct cpu_vcpu_sbi_extension vcpu_sbi_srst = {
    .name        = "srst",
    .extid_start = SBI_EXT_SRST,
    .extid_end   = SBI_EXT_SRST,
    .handle      = vcpu_sbi_srst_ecall,
};

/** @brief DBCN 控制台读写的单次最大缓冲区大小 */
#define DBCN_BUF_SIZE 256

/**
 * @brief 处理 SBI DBCN 扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI 扩展 ID（当前未使用，固定为 SBI_EXT_DBCN）
 * @param func_id DBCN 扩展内的功能号
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针
 * @return 成功返回 SBI_SUCCESS，失败时返回对应的 SBI 错误码
 *
 * @details 支持向客户机虚拟串口写入数据（按缓冲区大小截断）以及写入
 *          单个字节；读操作不受支持，因为客户机始终拥有可读写的控制台。
 */
static int vcpu_sbi_dbcn_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    struct riscv_guest_serial *gs  = riscv_guest_serial(vcpu->guest);
    int                        ret = SBI_SUCCESS;
    uint8_t                    buf[DBCN_BUF_SIZE];
    uint64_t                   len;

    switch (func_id) {
        case SBI_EXT_DBCN_CONSOLE_WRITE:
        case SBI_EXT_DBCN_CONSOLE_READ:
            /*
             * RV32 上 M 模式没有 MMU，无法访问完整的 34 位物理地址空间，
             * 只能访问物理地址空间的前 4GB。因此 RV32 上物理地址的高
             * 32 位（即 a2 寄存器）非零时直接返回失败。
             *
             * 类似地，RV64 上物理地址的高 64 位（即 a2 寄存器）非零时
             * 也直接返回失败。
             */
            if (args[2] != 0) {
                ret = SBI_ERR_FAILED;
                break;
            }

            len = (DBCN_BUF_SIZE < args[0]) ? DBCN_BUF_SIZE : args[0];

            if (func_id == SBI_EXT_DBCN_CONSOLE_WRITE) {
                len        = vmm_guest_memory_read(vcpu->guest, args[1], buf, len, TRUE);
                out->value = vmm_vserial_receive(gs->vserial, buf, len);
            } else {
                /*
                 * 不支持读操作，因为客户机始终拥有支持读写的
                 * 正常控制台。
                 */
                ret = SBI_ERR_DENIED;
            }

            break;

        case SBI_EXT_DBCN_CONSOLE_WRITE_BYTE:
            buf[0] = (uint8_t)args[0];

            if (vmm_vserial_receive(gs->vserial, buf, 1) == 0) {
                ret = SBI_ERR_FAILED;
            }

            out->value = 0;
            break;

        default:
            ret = SBI_ERR_NOT_SUPPORTED;
            break;
    }

    return ret;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct cpu_vcpu_sbi_extension vcpu_sbi_dbcn = {
    .name        = "dbcn",
    .extid_start = SBI_EXT_DBCN,
    .extid_end   = SBI_EXT_DBCN,
    .handle      = vcpu_sbi_dbcn_ecall,
};
