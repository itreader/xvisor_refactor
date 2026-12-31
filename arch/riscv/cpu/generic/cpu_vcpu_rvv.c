/**
 * Copyright (c) 2019 Anup Patel.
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
 * @file cpu_vcpu_rvv.c
 * @author Jaromir Mikusik
 * @brief 虚拟 CPU 的 RVV（向量扩展）状态管理实现
 *
 * @details 负责向量寄存器的分配与释放、vtype/vl/vcsr 等 CSR 字段的
 *          重置，以及虚拟 CPU 上下文切换时的向量状态保存与恢复。
 */

#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_stdio.h>
#include <libs/stringlib.h>

#include <cpu_hwcap.h>
#include <cpu_vcpu_switch.h>
#include <cpu_vcpu_rvv.h>

/*
 * 未启用 RVV 时提供空的哑函数：真正的实现依赖向量指令，未开启 RVV
 * 时无法编译；此时 riscv_isa_extension_available(isa, v) 总是返回
 * false，因此不会发生向量上下文切换。
 *
 * 这样其他代码就不需要用 ifdef 包裹。
 */
#ifndef RVV_ENABLED
/**
 * @brief RVV 上下文保存的哑实现（未启用 RVV 时使用）
 *
 * @param rvv 向量上下文，当前未使用
 */
void __cpu_vcpu_rvv_save(struct riscv_priv_rvv *rvv) {}

/**
 * @brief RVV 上下文恢复的哑实现（未启用 RVV 时使用）
 *
 * @param rvv 向量上下文，当前未使用
 */
void __cpu_vcpu_rvv_restore(struct riscv_priv_rvv *rvv) {}
#endif

/**
 * @brief 将虚拟 CPU 的 RVV 状态恢复为初始值
 *
 * @param vcpu 待重置的虚拟 CPU
 *
 * @details 依据客户机 ISA 是否包含 V 扩展设置 sstatus.VS 的初始状态，
 *          清零 vtype/vl/vxrm/vxsat/vstart/vcsr，并在已分配向量寄存器
 *          时将其全部清零；vlenb 与向量寄存器指针保持不变。
 */
void cpu_vcpu_rvv_reset(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_rvv *rvv = &riscv_private(vcpu)->rvv;

    riscv_regs(vcpu)->sstatus &= ~SSTATUS_VS;
    if (riscv_isa_extension_available(riscv_private(vcpu)->isa, v)) {
        riscv_regs(vcpu)->sstatus |= SSTATUS_VS_INITIAL;
    } else {
        riscv_regs(vcpu)->sstatus |= SSTATUS_VS_OFF;
    }

    /* 仅清零 CSR 字段，保留 vlenb 与向量寄存器指针 */
    rvv->vtype  = 0;
    rvv->vl     = 0;
    rvv->vxrm   = 0;
    rvv->vxsat  = 0;
    rvv->vstart = 0;
    rvv->vcsr   = 0;

    /* 若向量寄存器已分配，则将其清零 */
    if (rvv->v != NULL) {
        memset(rvv->v, 0, 32 * rvv->vlenb);
    }
}

/**
 * @brief 把 sstatus.VS 标记为 Clean 状态
 *
 * @param regs 虚拟 CPU 的架构寄存器集合
 */
static inline void cpu_vcpu_rvv_clean(arch_regs_t *regs)
{
    regs->sstatus &= ~SSTATUS_VS;
    regs->sstatus |= SSTATUS_VS_CLEAN;
}

/**
 * @brief 强制保存虚拟 CPU 的向量寄存器内容
 *
 * @param vcpu 待保存的虚拟 CPU
 *
 * @details 仅在客户机 ISA 支持 V 扩展时执行实际的保存操作。
 */
static inline void cpu_vcpu_rvv_force_save(vmm_vcpu_t *vcpu)
{
    unsigned long *isa = riscv_private(vcpu)->isa;

    if (riscv_isa_extension_available(isa, v)) {
        __cpu_vcpu_rvv_save(&riscv_private(vcpu)->rvv);
    }
}

/**
 * @brief 强制恢复虚拟 CPU 的向量寄存器内容
 *
 * @param vcpu 待恢复的虚拟 CPU
 *
 * @details 仅在客户机 ISA 支持 V 扩展时执行实际的恢复操作。
 */
static inline void cpu_vcpu_rvv_force_restore(vmm_vcpu_t *vcpu)
{
    unsigned long *isa = riscv_private(vcpu)->isa;

    if (riscv_isa_extension_available(isa, v)) {
        __cpu_vcpu_rvv_restore(&riscv_private(vcpu)->rvv);
    }
}

/**
 * @brief 初始化虚拟 CPU 的 RVV 状态
 *
 * @param vcpu 待初始化的虚拟 CPU
 * @return 成功返回 VMM_OK，内存分配失败时返回 VMM_ERR_NOMEM
 *
 * @details 客户机不支持 V 扩展时直接返回；否则临时使能向量单元读取
 *          硬件实际的 vlenb，再为 32 个向量寄存器分配存储空间。
 */
int cpu_vcpu_rvv_init(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_rvv *rvv = &riscv_private(vcpu)->rvv;
    unsigned long          sstatus;

    if (!riscv_isa_extension_available(riscv_private(vcpu)->isa, v)) {
        return VMM_OK;
    }

    /* 临时使能向量单元 */
    sstatus = csr_read(CSR_SSTATUS);
    csr_set(CSR_SSTATUS, SSTATUS_VS);

    /* 读取硬件实际的 vlenb */
    rvv->vlenb = csr_read(CSR_VLENB);

    /* 恢复原来的向量单元状态 */
    csr_write(CSR_SSTATUS, sstatus);

    /* 为 32 个向量寄存器各分配 vlenb 字节的存储空间 */
    rvv->v = vmm_zalloc(32 * rvv->vlenb);
    if (rvv->v == NULL) {
        return VMM_ERR_NOMEM;
    }

    return VMM_OK;
}

/**
 * @brief 释放虚拟 CPU 的 RVV 状态
 *
 * @param vcpu 待释放的虚拟 CPU
 */
void cpu_vcpu_rvv_deinit(vmm_vcpu_t *vcpu)
{
    struct riscv_priv_rvv *rvv = &riscv_private(vcpu)->rvv;

    if (rvv->v != NULL) {
        vmm_free(rvv->v);
        rvv->v = NULL;
    }
}

/**
 * @brief 在虚拟 CPU 切出时保存 RVV 状态
 *
 * @param vcpu 切出的虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是保存；否则仅在 sstatus.VS 为 Dirty
 *          时按需保存，并把 VS 标记为 Clean。
 */
void cpu_vcpu_rvv_save(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (riscv_nested_virt(vcpu)) {
        /* 嵌套虚拟化开启时总是保存 RVV 状态 */
        cpu_vcpu_rvv_force_save(vcpu);
    } else {
        /* 嵌套虚拟化关闭时按 VS 状态位延迟保存 RVV 状态 */
        if ((regs->sstatus & SSTATUS_VS) == SSTATUS_VS_DIRTY) {
            cpu_vcpu_rvv_force_save(vcpu);
            cpu_vcpu_rvv_clean(regs);
        }
    }
}

/**
 * @brief 在虚拟 CPU 切入时恢复 RVV 状态
 *
 * @param vcpu 切入的虚拟 CPU
 * @param regs 虚拟 CPU 的架构寄存器集合
 *
 * @details 嵌套虚拟化开启时总是恢复；否则在向量单元未关闭时恢复，
 *          并把 VS 标记为 Clean。
 */
void cpu_vcpu_rvv_restore(vmm_vcpu_t *vcpu, arch_regs_t *regs)
{
    if (riscv_nested_virt(vcpu)) {
        /* 嵌套虚拟化开启时总是恢复 RVV 状态 */
        cpu_vcpu_rvv_force_restore(vcpu);
    } else {
        /* 嵌套虚拟化关闭时按 VS 状态位延迟恢复 RVV 状态 */
        if ((regs->sstatus & SSTATUS_VS) != SSTATUS_VS_OFF) {
            cpu_vcpu_rvv_force_restore(vcpu);
            cpu_vcpu_rvv_clean(regs);
        }
    }
}

/**
 * @brief 打印虚拟 CPU 的 RVV 状态
 *
 * @param cdev 输出使用的字符设备
 * @param vcpu 待打印的虚拟 CPU
 *
 * @details 客户机不支持 V 扩展或向量寄存器尚未分配时不输出任何内容；
 *          否则打印 vtype/vl/vstart/vcsr/vlenb 以及 32 个向量寄存器的
 *          原始字节。
 */
void cpu_vcpu_rvv_dump_regs(vmm_char_device_t *cdev, vmm_vcpu_t *vcpu)
{
    int          vregn;
    unsigned int i;
    uint8_t     *vreg;
    struct riscv_priv *private = riscv_private(vcpu);

    if (!riscv_isa_extension_available(private->isa, v)) {
        return;
    }
    if (private->rvv.v == NULL) {
        return;
    }

    vmm_cdev_printf(cdev, "\n");
    vmm_cdev_printf(cdev, "           vtype =0x%016" PRIx64 "\n", private->rvv.vtype);
    vmm_cdev_printf(cdev, "           vl    =0x%016" PRIx64 "\n", private->rvv.vl);
    vmm_cdev_printf(cdev, "           vstart=0x%016" PRIx64 "\n", private->rvv.vstart);
    vmm_cdev_printf(cdev, "           vcsr  =0x%016" PRIx64 "\n", private->rvv.vcsr);
    vmm_cdev_printf(cdev, "           vlenb =0x%016" PRIx64 "\n", private->rvv.vlenb);

    for (vregn = 0; vregn < 32; vregn++) {
        vmm_cdev_printf(cdev, "            v%02d=0x", vregn);
        vreg = private->rvv.v + vregn * private->rvv.vlenb;
        /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









for (i = 0; i < private->rvv.vlenb; i++) {
            vmm_cdev_printf(cdev, "%02x", vreg[i]);
        }
        vmm_cdev_printf(cdev, "\n");
    }
}
