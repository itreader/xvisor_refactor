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
 * @file cpu_vcpu_sbi_legacy.c
 * @author Atish Patra (atish.patra@wdc.com)
 * @brief SBI v0.1 遗留扩展的实现
 *
 * @details 实现 SBI v0.1 规范的定时器、控制台、IPI、远程 fence 和
 *          关机功能。v0.1 调用直接把扩展 ID 放在 a7 中，因此扩展 ID
 *          同时充当功能号；参数仍通过 a0-a5 传递。
 */

#include <cpu_guest_serial.h>
#include <cpu_sbi.h>
#include <cpu_tlb.h>
#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_timer.h>
#include <cpu_vcpu_trap.h>
#include <cpu_vcpu_unpriv.h>
#include <riscv_sbi.h>
#include <vio/vmm_vserial.h>
#include <vmm_cpumask.h>
#include <vmm_error.h>
#include <vmm_manager.h>
#include <vmm_vcpu_irq.h>

/**
 * @brief 处理 SBI v0.1 遗留扩展的 ECALL 请求
 *
 * @param vcpu 发起调用的虚拟 CPU
 * @param ext_id SBI v0.1 扩展 ID（同时作为功能号）
 * @param func_id SBI 功能号（遗留扩展未使用）
 * @param args 指向 SBI 调用参数的数组
 * @param out 指向 SBI 返回值结构的指针，trap 字段用于报告客户机内存访问异常
 * @return 成功返回 0，失败返回相应的 SBI 错误码
 *
 * @details 支持设置定时器、控制台输出/输入、清除/发送 IPI、远程
 *          FENCE.I/SFENCE.VMA 和关机请求；远程操作通过 SBI 转发到
 *          目标虚拟 CPU 当前所在的宿主 CPU。
 */
static int vcpu_sbi_legacy_ecall(vmm_vcpu_t *vcpu, uint64_t ext_id, uint64_t func_id, uint64_t *args, struct cpu_vcpu_sbi_return *out)
{
    uint8_t                    send;
    uint32_t                   host_cpu;
    int                        i, ret = 0;
    uint64_t                   hmask;
    vmm_vcpu_t                *rvcpu;
    vmm_cpumask_t              cm, hm;
    struct vmm_guest          *guest = vcpu->guest;
    struct riscv_guest_serial *gs    = riscv_guest_serial(guest);

    switch (ext_id) {
        case SBI_EXT_0_1_SET_TIMER:
            /* 32 位客户机用 args[1]:args[0] 组合 64 位定时器时间值 */
            if (riscv_private(vcpu)->xlen == 32) {
                cpu_vcpu_timer_start(vcpu, ((uint64_t)args[1] << 32) | (uint64_t)args[0]);
            } else {
                cpu_vcpu_timer_start(vcpu, (uint64_t)args[0]);
            }

            break;

        case SBI_EXT_0_1_CONSOLE_PUTCHAR:
            /* 把字符写入客户机的虚拟串口 */
            send = (uint8_t)args[0];
            vmm_vserial_receive(gs->vserial, &send, 1);
            break;

        case SBI_EXT_0_1_CONSOLE_GETCHAR:
            /* TODO: 如有需要再实现字符读取功能 */
            ret = SBI_ERR_NOT_SUPPORTED;
            break;

        case SBI_EXT_0_1_CLEAR_IPI:
            vmm_vcpu_irq_clear(vcpu, IRQ_VS_SOFT);
            break;

        case SBI_EXT_0_1_SEND_IPI:
            if (args[0] != 0U) {
                hmask = __cpu_vcpu_unpriv_read_ulong(args[0], out->trap);
            } else {
                hmask = (1UL << guest->vcpu_count) - 1;
            }

            if (out->trap->scause != 0U) {
                break;
            }

            /* 向目标掩码中处于可中断状态的虚拟 CPU 注入软件中断 */
            for_each_set_bit(i, &hmask, BITS_PER_LONG)
            {
                rvcpu = vmm_manager_guest_vcpu(guest, i);

                if (!(vmm_manager_vcpu_get_state(rvcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
                    continue;
                }

                vmm_vcpu_irq_assert(rvcpu, IRQ_VS_SOFT, 0x0);
            }
            break;

        case SBI_EXT_0_1_SHUTDOWN:
            ret = vmm_manager_guest_shutdown_request(guest);

            if (ret != 0) {
                vmm_printf(
                    "%s: guest %s shutdown request failed "
                    "with error = %d\n",
                    __func__, guest->name, ret);
                ret = SBI_ERR_FAILED;
            }

            break;

        case SBI_EXT_0_1_REMOTE_FENCE_I:
        case SBI_EXT_0_1_REMOTE_SFENCE_VMA:
        case SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID:
            if (args[0] != 0U) {
                hmask = __cpu_vcpu_unpriv_read_ulong(args[0], out->trap);
            } else {
                hmask = (1UL << guest->vcpu_count) - 1;
            }

            if (out->trap->scause != 0U) {
                break;
            }

            vmm_cpumask_clear(&cm);
            /* 收集目标虚拟 CPU 当前所在的宿主 CPU */
            for_each_set_bit(i, &hmask, BITS_PER_LONG)
            {
                rvcpu = vmm_manager_guest_vcpu(guest, i);

                if (!(vmm_manager_vcpu_get_state(rvcpu) & VMM_VCPU_STATE_INTERRUPTIBLE)) {
                    continue;
                }

                if (vmm_manager_vcpu_get_hcpu(rvcpu, &host_cpu) != 0) {
                    continue;
                }

                vmm_cpumask_set_cpu(host_cpu, &cm);
            }
            sbi_cpumask_to_hartmask(&cm, &hm);

            if (ext_id == SBI_EXT_0_1_REMOTE_FENCE_I) {
                sbi_remote_fence_i(vmm_cpumask_bits(&hm));
            } else if (ext_id == SBI_EXT_0_1_REMOTE_SFENCE_VMA) {
                sbi_remote_hfence_vvma(vmm_cpumask_bits(&hm), args[1], args[2]);
            } else if (ext_id == SBI_EXT_0_1_REMOTE_SFENCE_VMA_ASID) {
                sbi_remote_hfence_vvma_asid(vmm_cpumask_bits(&hm), args[1], args[2], args[3]);
            } else {
                /* 其余扩展 ID 不会进入该分支，保持空操作 */
            }

            break;

        default:
            ret = SBI_ERR_NOT_SUPPORTED;
            break;
    };

    return ret;
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










const struct cpu_vcpu_sbi_extension vcpu_sbi_legacy = {
    .name        = "legacy",
    .extid_start = SBI_EXT_0_1_SET_TIMER,
    .extid_end   = SBI_EXT_0_1_SHUTDOWN,
    .handle      = vcpu_sbi_legacy_ecall,
};
