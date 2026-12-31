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
 * @file cpu_vcpu_sbi.c
 * @author Atish Patra (atish.patra@wdc.com)
 * @brief SBI 调用（ECALL）处理的实现
 *
 * @details 维护内置 SBI 扩展表以及每个虚拟 CPU 的扩展私有数据，
 *          按扩展 ID 查找并分派客户机在 VS 模式下发起的 ECALL，
 *          并提供 xvisor 错误码到 SBI 错误码的转换。
 */

#include <cpu_vcpu_sbi.h>
#include <cpu_vcpu_trap.h>
#include <riscv_sbi.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_macros.h>
#include <vmm_manager.h>
#include <vmm_stdio.h>

/** @name 各 SBI 扩展的操作集定义（由各自的源文件提供）
 * @{
 */
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_time;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_rfence;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_ipi;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_base;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_hsm;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_dbcn;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_srst;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_nacl;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_legacy;
extern const struct cpu_vcpu_sbi_extension vcpu_sbi_xvisor;
/** @} */

/** @brief 内置 SBI 扩展表，其下标同时用作各虚拟 CPU 扩展表的下标 */
static const struct cpu_vcpu_sbi_extension *sbi_exts[] = {
    &vcpu_sbi_time, &vcpu_sbi_rfence, &vcpu_sbi_ipi,  &vcpu_sbi_base,   &vcpu_sbi_hsm,
    &vcpu_sbi_dbcn, &vcpu_sbi_srst,   &vcpu_sbi_nacl, &vcpu_sbi_legacy, &vcpu_sbi_xvisor,
};

/** @brief 单个虚拟 CPU 的 SBI 扩展私有数据 */
struct cpu_vcpu_sbi {
    /** @brief 该虚拟 CPU 已启用的扩展表，下标与全局 sbi_exts 对应，NULL 表示扩展被禁用 */
    const struct cpu_vcpu_sbi_extension **sbi_exts;
};

/**
 * @brief 查找覆盖指定扩展 ID 的 SBI 扩展
 *
 * @param vcpu 虚拟 CPU
 * @param ext_id 客户机请求的 SBI 扩展 ID
 * @return 找到返回扩展描述符指针，未找到返回 NULL
 */
const struct cpu_vcpu_sbi_extension *cpu_vcpu_sbi_find_extension(vmm_vcpu_t *vcpu, uint64_t ext_id)
{
    int                  i;
    struct cpu_vcpu_sbi *s = riscv_sbi_private(vcpu);

    for (i = 0; i < array_size(sbi_exts); i++) {
        if (s->sbi_exts[i] == NULL) {
            continue;
        }

        if ((ext_id >= s->sbi_exts[i]->extid_start) && (ext_id <= s->sbi_exts[i]->extid_end)) {
            return sbi_exts[i];
        }
    }

    return NULL;
}

/**
 * @brief 处理客户机在 VS 模式下触发的 SBI ECALL
 *
 * @param vcpu 发起 ECALL 的虚拟 CPU
 * @param cause 陷入原因（当前未使用）
 * @param regs 陷入时的客户机寄存器上下文
 * @return 固定返回 0；执行结果通过 SBI 返回值（a0/a1）或重定向陷入送回客户机
 */
int cpu_vcpu_sbi_ecall(vmm_vcpu_t *vcpu, ulong cause, arch_regs_t *regs)
{
    int                                  ret = 0;
    const struct cpu_vcpu_sbi_extension *ext;
    uint64_t                             extension_id = regs->a7;
    uint64_t                             func_id      = regs->a6;
    struct cpu_vcpu_trap                 trap         = {0};
    struct cpu_vcpu_sbi_return           out          = {.value = 0, .trap = &trap, .regs_updated = FALSE};
    bool                                 is_0_1_spec  = FALSE;
    uint64_t                             args[6];

    /* 把虚拟 VS 模式发起的 SBI 调用转发给虚拟 HS 模式 */
    if (riscv_nested_virt(vcpu)) {
        riscv_stats_private(vcpu)->nested_sbi++;
        trap.sepc   = regs->sepc;
        trap.scause = CAUSE_VIRTUAL_SUPERVISOR_ECALL;
        trap.stval  = 0;
        trap.htval  = 0;
        trap.htinst = 0;
        cpu_vcpu_redirect_trap(vcpu, regs, &trap);
        return VMM_OK;
    }

    args[0] = regs->a0;
    args[1] = regs->a1;
    args[2] = regs->a2;
    args[3] = regs->a3;
    args[4] = regs->a4;
    args[5] = regs->a5;

    ext     = cpu_vcpu_sbi_find_extension(vcpu, extension_id);

    if ((ext != NULL) && (ext->handle != NULL)) {
        ret = ext->handle(vcpu, extension_id, func_id, args, &out);

        if (extension_id >= SBI_EXT_0_1_SET_TIMER && extension_id <= SBI_EXT_0_1_SHUTDOWN) {
            is_0_1_spec = TRUE;
        }
    } else {
        ret = SBI_ERR_NOT_SUPPORTED;
    }

    if (trap.scause != 0) {
        trap.sepc = regs->sepc;
        cpu_vcpu_redirect_trap(vcpu, regs, &trap);
    } else if (!out.regs_updated) {
        /* 只有在发生致命错误时本函数才应返回非零值。目前还没有可靠
         * 的方法区分致命错误与非致命错误，因此除重定向陷入外，所有
         * 返回值都按非致命错误处理并据此回填客户机寄存器；待致命
         * 错误被定义后，这种情况需要单独处理。
         */
        regs->sepc += 4;
        regs->a0 = ret;

        if (!is_0_1_spec) {
            regs->a1 = out.value;
        }
    } else {
        /* 无需额外处理：MISRA-C:2012 15.7 要求 if...else if 链以 else 结束 */
    }

    return 0;
}

/**
 * @brief 初始化虚拟 CPU 的 SBI 扩展表
 *
 * @param vcpu 虚拟 CPU
 * @return 成功返回 0，内存分配失败返回 VMM_ERR_NOMEM
 */
int cpu_vcpu_sbi_init(vmm_vcpu_t *vcpu)
{
    int                                  i;
    struct cpu_vcpu_sbi                 *s;
    const struct cpu_vcpu_sbi_extension *ext;
    char                                 aname[32];

    s = vmm_zalloc(sizeof(*s));

    if (s == NULL) {
        return VMM_ERR_NOMEM;
    }

    s->sbi_exts = vmm_calloc(array_size(sbi_exts), sizeof(struct cpu_vcpu_sbi_extension *));

    if (s->sbi_exts == NULL) {
        vmm_free(s);
        return VMM_ERR_NOMEM;
    }

    riscv_sbi_private(vcpu) = s;

    for (i = 0; i < array_size(sbi_exts); i++) {
        ext = sbi_exts[i];

        if ((ext->probe != NULL) && !ext->probe(vcpu)) {
            continue;
        }

        /* 非 base 扩展可以通过设备树禁用 */
        if (SBI_EXT_BASE < ext->extid_start || ext->extid_end < SBI_EXT_BASE) {
            vmm_snprintf(aname, sizeof(aname), "xvisor,disable-sbi-%s", ext->name);

            if (vmm_device_tree_getattr(vcpu->node, aname) != NULL) {
                continue;
            }
        }

        s->sbi_exts[i] = ext;
    }

    return 0;
}

/**
 * @brief 释放虚拟 CPU 的 SBI 扩展表
 *
 * @param vcpu 虚拟 CPU
 */
void cpu_vcpu_sbi_deinit(vmm_vcpu_t *vcpu)
{
    struct cpu_vcpu_sbi *s = riscv_sbi_private(vcpu);

    vmm_free(s->sbi_exts);
    vmm_free(s);
}

/**
 * @brief 将 xvisor 错误码转换为 SBI 错误码
 *
 * @param xvisor_error 待转换的 xvisor 错误码
 * @return 对应的 SBI 错误码
 */
int cpu_vcpu_sbi_xlate_error(int xvisor_error)
{
    switch (xvisor_error) {
        case VMM_OK:
            return SBI_SUCCESS;

        case VMM_ERR_NOTAVAIL:
        case VMM_ERR_NOENT:
        case VMM_ERR_NODEV:
        case VMM_ERR_OPNOTSUPP:
        case VMM_ERR_NOTSUPP:
            return SBI_ERR_NOT_SUPPORTED;

        case VMM_ERR_INVALID:
            return SBI_ERR_INVALID_PARAM;

        case VMM_ERR_ACCESS:
            return SBI_ERR_DENIED;

        case VMM_ERR_RANGE:
            return SBI_ERR_INVALID_ADDRESS;

        case VMM_ERR_ALREADY:
        case VMM_ERR_EXIST:
            return SBI_ERR_ALREADY_AVAILABLE;

        case VMM_ERR_NOSYS:
            return SBI_ERR_NO_SHMEM;

        default:
            break;
    }

    return SBI_ERR_FAILED;
}
