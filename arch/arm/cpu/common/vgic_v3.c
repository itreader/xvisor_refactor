/**
 * Copyright (c) 2017 Anup Patel.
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
 * @file vgic_v3.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief GICv3 ops for Hardware assisted GICv2 emulator.
 */

#include <arch_gicv3.h>
#include <drv/irqchip/arm-gic-v3.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_host_address_space.h>
#include <vmm_host_io.h>
#include <vmm_limits.h>
#include <vmm_stdio.h>

#include <vgic.h>

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define vtr_to_max_lr_idx(v)  ((v) & 0xf)
#define vtr_to_nr_pri_bits(v) (((uint32_t)(v) >> 29) + 1)

struct vgic_v3_priv {
    bool            vcpu_mapped;
    physical_addr_t vcpu_pa;
    physical_size_t vcpu_sz;
    virtual_addr_t  vcpu_va;
    uint32_t        maint_irq;
    uint32_t        lr_cnt;
    uint32_t        pri_bits;
};

static struct vgic_v3_priv vgicp;

/**
 * @brief 读取指定列表寄存器（List Register）的 64 位值
 *
 * @param lr 列表寄存器编号（0-15，越界时视为无效）
 * @return 返回编号对应的 ICH_LRn_EL2 系统寄存器值；编号无效时返回 0x0
 */
static uint64_t vgic_v3_read_lr(uint32_t lr)
{
    switch (lr) {
        case 0:
            return arch_gic_read_sysreg(ICH_LR0_EL2);

        case 1:
            return arch_gic_read_sysreg(ICH_LR1_EL2);

        case 2:
            return arch_gic_read_sysreg(ICH_LR2_EL2);

        case 3:
            return arch_gic_read_sysreg(ICH_LR3_EL2);

        case 4:
            return arch_gic_read_sysreg(ICH_LR4_EL2);

        case 5:
            return arch_gic_read_sysreg(ICH_LR5_EL2);

        case 6:
            return arch_gic_read_sysreg(ICH_LR6_EL2);

        case 7:
            return arch_gic_read_sysreg(ICH_LR7_EL2);

        case 8:
            return arch_gic_read_sysreg(ICH_LR8_EL2);

        case 9:
            return arch_gic_read_sysreg(ICH_LR9_EL2);

        case 10:
            return arch_gic_read_sysreg(ICH_LR10_EL2);

        case 11:
            return arch_gic_read_sysreg(ICH_LR11_EL2);

        case 12:
            return arch_gic_read_sysreg(ICH_LR12_EL2);

        case 13:
            return arch_gic_read_sysreg(ICH_LR13_EL2);

        case 14:
            return arch_gic_read_sysreg(ICH_LR14_EL2);

        case 15:
            return arch_gic_read_sysreg(ICH_LR15_EL2);

        default:
            DPRINTF("%s: LR%d is invalid\n", __func__, lr);
            break;
    };

    return 0x0;
}

/**
 * @brief 向指定列表寄存器写入 64 位值
 *
 * @param lr 列表寄存器编号（0-15，越界时不执行任何写入）
 * @param val 要写入编号对应 ICH_LRn_EL2 系统寄存器的值
 */
static void vgic_v3_write_lr(uint32_t lr, uint64_t val)
{
    switch (lr) {
        case 0:
            arch_gic_write_sysreg(val, ICH_LR0_EL2);
            return;

        case 1:
            arch_gic_write_sysreg(val, ICH_LR1_EL2);
            return;

        case 2:
            arch_gic_write_sysreg(val, ICH_LR2_EL2);
            return;

        case 3:
            arch_gic_write_sysreg(val, ICH_LR3_EL2);
            return;

        case 4:
            arch_gic_write_sysreg(val, ICH_LR4_EL2);
            return;

        case 5:
            arch_gic_write_sysreg(val, ICH_LR5_EL2);
            return;

        case 6:
            arch_gic_write_sysreg(val, ICH_LR6_EL2);
            return;

        case 7:
            arch_gic_write_sysreg(val, ICH_LR7_EL2);
            return;

        case 8:
            arch_gic_write_sysreg(val, ICH_LR8_EL2);
            return;

        case 9:
            arch_gic_write_sysreg(val, ICH_LR9_EL2);
            return;

        case 10:
            arch_gic_write_sysreg(val, ICH_LR10_EL2);
            return;

        case 11:
            arch_gic_write_sysreg(val, ICH_LR11_EL2);
            return;

        case 12:
            arch_gic_write_sysreg(val, ICH_LR12_EL2);
            return;

        case 13:
            arch_gic_write_sysreg(val, ICH_LR13_EL2);
            return;

        case 14:
            arch_gic_write_sysreg(val, ICH_LR14_EL2);
            return;

        case 15:
            arch_gic_write_sysreg(val, ICH_LR15_EL2);
            return;

        default:
            DPRINTF("%s: LR%d is invalid\n", __func__, lr);
            return;
    };
}

/**
 * @brief 将 GICv3 硬件状态复位为默认值
 *
 * @param hw 待复位的 GICv3 硬件状态（写入其 v3 成员）
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 */
static void vgic_v3_reset_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    hw->v3.hcr  = ICH_HCR_EN;
    hw->v3.vmcr = 0;

    for (i = 0; i < array_size(hw->v3.ap0r); i++) {
        hw->v3.ap0r[i] = 0x0;
    }

    for (i = 0; i < array_size(hw->v3.ap1r); i++) {
        hw->v3.ap1r[i] = 0x0;
    }

    for (i = 0; i < vgicp.lr_cnt; i++) {
        hw->v3.lr[i] = 0x0;
    }
}

/**
 * @brief 保存 GICv3 系统寄存器状态并关闭系统寄存器接口
 *
 * @param hw 用于保存状态的 GICv3 硬件状态（写入其 v3 成员）
 * @param model 虚拟 GIC 模型类型；为 VGIC_MODEL_V2 时先执行 dsb(st) 使内存映射接口的写对系统寄存器接口可见
 *
 * @details 依次读取 ICH_HCR_EL2（随后清零）、ICH_VMCR_EL2、优先级激活寄存器
 *          ICH_AP0Rn/ICH_AP1Rn（按 pri_bits 决定读取个数）与各列表寄存器，
 *          最后清除 ICC_SRE_EL2.ENABLE 以退出系统寄存器接口模式。
 */
static void vgic_v3_save_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    /*
     * Make sure stores to the GIC via the memory mapped interface
     * are now visible to the system register interface.
     */
    if (model == VGIC_MODEL_V2) {
        dsb(st);
    }

    hw->v3.hcr = arch_gic_read_sysreg(ICH_HCR_EL2);
    arch_gic_write_sysreg(0x0, ICH_HCR_EL2);

    hw->v3.vmcr = arch_gic_read_sysreg(ICH_VMCR_EL2);

    switch (vgicp.pri_bits) {
        case 7:
            hw->v3.ap0r[3] = arch_gic_read_sysreg(ICH_AP0R3_EL2);
            hw->v3.ap0r[2] = arch_gic_read_sysreg(ICH_AP0R2_EL2);

        case 6:
            hw->v3.ap0r[1] = arch_gic_read_sysreg(ICH_AP0R1_EL2);

        default:
            hw->v3.ap0r[0] = arch_gic_read_sysreg(ICH_AP0R0_EL2);
    };

    switch (vgicp.pri_bits) {
        case 7:
            hw->v3.ap1r[3] = arch_gic_read_sysreg(ICH_AP1R3_EL2);
            hw->v3.ap1r[2] = arch_gic_read_sysreg(ICH_AP1R2_EL2);

        case 6:
            hw->v3.ap1r[1] = arch_gic_read_sysreg(ICH_AP1R1_EL2);

        default:
            hw->v3.ap1r[0] = arch_gic_read_sysreg(ICH_AP1R0_EL2);
    };

    for (i = 0; i < vgicp.lr_cnt; i++) {
        hw->v3.lr[i] = vgic_v3_read_lr(i);
    }

    arch_gic_write_sre(arch_gic_read_sre() & ~ICC_SRE_EL2_ENABLE);
}

/**
 * @brief 恢复 GICv3 系统寄存器状态并重新启用系统寄存器接口
 *
 * @param hw 包含待恢复值的 GICv3 硬件状态（读取其 v3 成员）
 * @param model 虚拟 GIC 模型类型；为 VGIC_MODEL_V2 时先清零 ICC_SRE_EL1 并在末尾执行 isb/dsb，
 *              避免 Group0 中断以 FIQ 形式误投递给客户机
 *
 * @details 先设置 ICC_SRE_EL1 与 ICC_SRE_EL2.ENABLE，再写回 ICH_HCR_EL2、ICH_VMCR_EL2、
 *          优先级激活寄存器 ICH_AP0Rn/ICH_AP1Rn 与各列表寄存器。
 */
static void vgic_v3_restore_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    arch_gic_write_sre(arch_gic_read_sre() | ICC_SRE_EL2_ENABLE);

    /*
     * VFIQEn is RES1 if ICC_SRE_EL1.SRE is 1. This causes a
     * Group0 interrupt (as generated in GICv2 mode) to be
     * delivered as a FIQ to the guest, with potentially fatal
     * consequences. So we must make sure that ICC_SRE_EL1 has
     * been actually programmed with the value we want before
     * starting to mess with the rest of the GIC.
     */
    if (model == VGIC_MODEL_V2) {
        arch_gic_write_sysreg(0, ICC_SRE_EL1);
        arch_gic_write_sre(arch_gic_read_sre() & ~ICC_SRE_EL2_ENABLE);
    } else {
        arch_gic_write_sysreg(1, ICC_SRE_EL1);
    }

    isb();

    arch_gic_write_sysreg(hw->v3.hcr, ICH_HCR_EL2);
    arch_gic_write_sysreg(hw->v3.vmcr, ICH_VMCR_EL2);

    switch (vgicp.pri_bits) {
        case 7:
            arch_gic_write_sysreg(hw->v3.ap0r[3], ICH_AP0R3_EL2);
            arch_gic_write_sysreg(hw->v3.ap0r[2], ICH_AP0R2_EL2);

        case 6:
            arch_gic_write_sysreg(hw->v3.ap0r[1], ICH_AP0R1_EL2);

        default:
            arch_gic_write_sysreg(hw->v3.ap0r[0], ICH_AP0R0_EL2);
    };

    switch (vgicp.pri_bits) {
        case 7:
            arch_gic_write_sysreg(hw->v3.ap1r[3], ICH_AP1R3_EL2);
            arch_gic_write_sysreg(hw->v3.ap1r[2], ICH_AP1R2_EL2);

        case 6:
            arch_gic_write_sysreg(hw->v3.ap1r[1], ICH_AP1R1_EL2);

        default:
            arch_gic_write_sysreg(hw->v3.ap1r[0], ICH_AP1R0_EL2);
    };

    for (i = 0; i < vgicp.lr_cnt; i++) {
        vgic_v3_write_lr(i, hw->v3.lr[i]);
    }

    /*
     * Ensures that the above will have reached the
     * (re)distributors. This ensure the guest will read the
     * correct values from the memory-mapped interface.
     */
    if (model == VGIC_MODEL_V2) {
        isb();
        dsb(sy);
    }
}

/**
 * @brief 检查列表寄存器是否发生下溢（underflow）
 *
 * @return 发生下溢（ICH_MISR_EL2 的 U 位为 1）返回 TRUE，否则返回 FALSE
 */
static bool vgic_v3_check_underflow(void)
{
    uint32_t misr = arch_gic_read_sysreg(ICH_MISR_EL2);
    return (misr & ICH_MISR_U) ? TRUE : FALSE;
}

/**
 * @brief 使能 GICv3 列表寄存器下溢维护中断
 *
 * @details 置位 ICH_HCR_EL2 的 UIE 位，当列表寄存器被取空时产生维护中断，
 *          由虚拟 GIC 在下溢中断中补充注入待处理中断。
 */
static void vgic_v3_enable_underflow(void)
{
    uint32_t hcr = arch_gic_read_sysreg(ICH_HCR_EL2);
    arch_gic_write_sysreg(hcr | ICH_HCR_UIE, ICH_HCR_EL2);
}

/**
 * @brief 关闭 GICv3 列表寄存器下溢维护中断
 *
 * @details 清除 ICH_HCR_EL2 的 UIE 位，停止因列表寄存器下溢产生维护中断。
 */
static void vgic_v3_disable_underflow(void)
{
    uint32_t hcr = arch_gic_read_sysreg(ICH_HCR_EL2);
    arch_gic_write_sysreg(hcr & ~ICH_HCR_UIE, ICH_HCR_EL2);
}

/**
 * @brief 读取空列表状态寄存器（ELSR）
 *
 * @param elrsr0 输出参数，写入 ICH_ELSR_EL2 的空列表状态位图（16 个列表寄存器对应低 16 位）
 * @param elrsr1 输出参数，GICv3 最多 16 个列表寄存器，高 32 位不存在，固定写入 0x0
 */
static void vgic_v3_read_elrsr(uint32_t *elrsr0, uint32_t *elrsr1)
{
    *elrsr0 = arch_gic_read_sysreg(ICH_ELSR_EL2);
    *elrsr1 = 0x0;
}

/**
 * @brief 读取异常列表状态寄存器（EISR）
 *
 * @param eisr0 输出参数，写入 ICH_EISR_EL2 的异常列表状态位图（16 个列表寄存器对应低 16 位）
 * @param eisr1 输出参数，GICv3 最多 16 个列表寄存器，高 32 位不存在，固定写入 0x0
 */
static void vgic_v3_read_eisr(uint32_t *eisr0, uint32_t *eisr1)
{
    *eisr0 = arch_gic_read_sysreg(ICH_EISR_EL2);
    *eisr1 = 0x0;
}

/**
 * @brief 将软件描述的虚拟中断写入指定列表寄存器
 *
 * @param lr 列表寄存器编号（0-15）
 * @param lrv 虚拟中断描述（虚拟中断号、优先级、挂起/激活/硬件中断/EOI 标志）
 * @param model 虚拟 GIC 模型类型；VGIC_MODEL_V2 按 GICH_LR_VIRTUALID 截取虚拟中断号，
 *              否则按 ICH_LR_VIRTUAL_ID_MASK 截取并一律置 ICH_LR_GROUP（仅支持 Group1 中断）
 */
static void vgic_v3_set_lr(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model)
{
    uint64_t lrval = 0;

    if (model == VGIC_MODEL_V2) {
        lrval |= lrv->virtid & GICH_LR_VIRTUALID;
    } else {
        lrval |= lrv->virtid & ICH_LR_VIRTUAL_ID_MASK;
    }

    lrval |= ((uint64_t)lrv->prio << ICH_LR_PRIORITY_SHIFT);

    if (lrv->flags & VGIC_LR_STATE_PENDING) {
        lrval |= ICH_LR_PENDING_BIT;
    }

    if (lrv->flags & VGIC_LR_STATE_ACTIVE) {
        lrval |= ICH_LR_ACTIVE_BIT;
    }

    if (lrv->flags & VGIC_LR_HW) {
        lrval |= ICH_LR_HW;
        lrval |= ((uint64_t)lrv->physid << ICH_LR_PHYS_ID_SHIFT) & ICH_LR_PHYS_ID_MASK;
    } else {
        if (lrv->flags & VGIC_LR_EOI_INT) {
            lrval |= ICH_LR_EOI;
        }
    }

    /*
     * We currently only support Group1 interrupts, which is a
     * known defect. This needs to be addressed at some point.
     */
    if (model == VGIC_MODEL_V3) {
        lrval |= ICH_LR_GROUP;
    }

    DPRINTF("%s: LR%d = 0x%" PRIx64 "\n", __func__, lr, lrval);

    vgic_v3_write_lr(lr, lrval);
}

/**
 * @brief 从指定列表寄存器读出虚拟中断描述
 *
 * @param lr 列表寄存器编号（0-15）
 * @param lrv 输出参数，写入解析出的虚拟中断号、物理中断号、优先级与状态标志
 * @param model 虚拟 GIC 模型类型；决定按 GICH_LR_VIRTUALID 还是 ICH_LR_VIRTUAL_ID_MASK 解析虚拟中断号
 */
static void vgic_v3_get_lr(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model)
{
    uint64_t lrval = vgic_v3_read_lr(lr);

    DPRINTF("%s: LR%d = 0x%" PRIx64 "\n", __func__, lr, lrval);

    if (model == VGIC_MODEL_V2) {
        lrv->virtid = lrval & GICH_LR_VIRTUALID;
    } else {
        lrv->virtid = lrval & ICH_LR_VIRTUAL_ID_MASK;
    }

    lrv->physid = 0;
    lrv->prio   = (lrval >> ICH_LR_PRIORITY_SHIFT) & 0xFF;
    lrv->flags  = 0;

    if (lrval & ICH_LR_PENDING_BIT) {
        lrv->flags |= VGIC_LR_STATE_PENDING;
    }

    if (lrval & ICH_LR_ACTIVE_BIT) {
        lrv->flags |= VGIC_LR_STATE_ACTIVE;
    }

    if (lrval & ICH_LR_HW) {
        lrv->flags |= VGIC_LR_HW;
        lrv->physid = (lrval & ICH_LR_PHYS_ID_MASK) >> ICH_LR_PHYS_ID_SHIFT;
    } else {
        if (lrval & ICH_LR_EOI) {
            lrv->flags |= VGIC_LR_EOI_INT;
        }
    }
}

/**
 * @brief 清零指定列表寄存器
 *
 * @param lr 列表寄存器编号（0-15，越界时不执行任何写入）
 */
static void vgic_v3_clear_lr(uint32_t lr)
{
    DPRINTF("%s: LR%d\n", __func__, lr);

    vgic_v3_write_lr(lr, 0x0);
}

static const struct vmm_device_tree_nodeid vgic_host_match[] = {
    {
     .compatible = "arm,gic-v3",
     },
    {},
};

/**
 * @brief 探测 GICv3 硬件并填充虚拟 GIC 的 ops 与参数
 *
 * @param ops 输出参数，填入 GICv3 的状态保存/恢复、列表寄存器读写等回调函数
 * @param params 输出参数，填入 VGIC_V3 类型、vCPU 接口物理地址、维护中断号、LR 数量等参数
 * @return 成功返回 VMM_OK；设备树中未找到 "arm,gic-v3" 节点或无维护中断返回 VMM_ERR_NODEV，
 *         寄存器映射失败返回相应 VMM_ERR_xxx 错误码
 *
 * @details 从设备树定位 GICv3 节点，尝试映射 vCPU 接口（第 4 段寄存器，映射成功才可模拟
 *          GICv2），解析维护中断，并由 ICH_VTR_EL2 得出列表寄存器数量与优先级位数。
 */
int vgic_v3_probe(struct vgic_ops *ops, struct vgic_params *params)
{
    int                     rc;
    uint64_t                val;
    vmm_device_tree_node_t *node;

    node = vmm_device_tree_find_matching(NULL, vgic_host_match);

    if (!node) {
        rc = VMM_ERR_NODEV;
        goto fail;
    }

    vgicp.vcpu_mapped = FALSE;

    rc                = vmm_device_tree_regaddr(node, &vgicp.vcpu_pa, 4);

    if (!rc) {
        rc = vmm_device_tree_regsize(node, &vgicp.vcpu_sz, 4);

        if (rc) {
            goto fail_dref;
        }

        rc = vmm_device_tree_request_regmap(node, &vgicp.vcpu_va, 4, "GIC VCPU");

        if (rc) {
            goto fail_dref;
        }

        vgicp.vcpu_mapped = TRUE;
    }

    vgicp.maint_irq = vmm_device_tree_irq_parse_map(node, 0);

    if (!vgicp.maint_irq) {
        rc = VMM_ERR_NODEV;
        goto fail_unmap_vcpu;
    }

    val            = arch_gic_read_sysreg(ICH_VTR_EL2);
    vgicp.lr_cnt   = vtr_to_max_lr_idx(val) + 1;
    vgicp.pri_bits = vtr_to_nr_pri_bits(val);

    vmm_device_tree_dref_node(node);

    params->type               = VGIC_V3;
    params->can_emulate_gic_v2 = vgicp.vcpu_mapped;
    params->can_emulate_gic_v3 = TRUE;
    params->vcpu_pa            = vgicp.vcpu_pa;
    params->maint_irq          = vgicp.maint_irq;
    params->lr_cnt             = vgicp.lr_cnt;

    ops->reset_state           = vgic_v3_reset_state;
    ops->save_state            = vgic_v3_save_state;
    ops->restore_state         = vgic_v3_restore_state;
    ops->check_underflow       = vgic_v3_check_underflow;
    ops->enable_underflow      = vgic_v3_enable_underflow;
    ops->disable_underflow     = vgic_v3_disable_underflow;
    ops->read_elrsr            = vgic_v3_read_elrsr;
    ops->read_eisr             = vgic_v3_read_eisr;
    ops->set_lr                = vgic_v3_set_lr;
    ops->get_lr                = vgic_v3_get_lr;
    ops->clear_lr              = vgic_v3_clear_lr;

    vmm_printf("vgic_v3: vcpu=0x%lx GICv2 emulation %s\n", (uint64_t)vgicp.vcpu_pa, (vgicp.vcpu_mapped) ? "available" : "not available");
    vmm_printf("vgic_v3: lr_cnt=%d pri_bits=%d maint_irq=%d\n", vgicp.lr_cnt, vgicp.pri_bits, vgicp.maint_irq);

    return VMM_OK;

fail_unmap_vcpu:

    if (vgicp.vcpu_mapped) {
        vmm_device_tree_regunmap_release(node, vgicp.vcpu_va, 3);
        vgicp.vcpu_mapped = FALSE;
    }

fail_dref:
    vmm_device_tree_dref_node(node);
fail:
    return rc;
}

/**
 * @brief 移除 GICv3，释放 vCPU 接口映射并放开设备树节点
 *
 * @param ops 虚拟 GIC 操作表（本实现未使用）
 * @param params 虚拟 GIC 参数（本实现未使用）
 */
void vgic_v3_remove(struct vgic_ops *ops, struct vgic_params *params)
{
    vmm_device_tree_node_t *node;

    node = vmm_device_tree_find_matching(NULL, vgic_host_match);

    if (!node) {
        return;
    }

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (vgicp.vcpu_mapped) {
        vmm_device_tree_regunmap(node, vgicp.vcpu_va, 3);
        vgicp.vcpu_mapped = FALSE;
    }

    vmm_device_tree_dref_node(node);
}
