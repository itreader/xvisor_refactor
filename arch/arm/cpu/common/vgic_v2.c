/**
 * Copyright (c) 2015 Anup Patel.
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
 * @file vgic_v2.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief GICv2 ops for Hardware assisted GICv2 emulator.
 */

#include <drv/irqchip/arm-gic.h>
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

struct vgic_v2_priv {
    physical_addr_t hctrl_pa;
    virtual_addr_t  hctrl_va;
    physical_addr_t vcpu_pa;
    physical_size_t vcpu_sz;
    virtual_addr_t  vcpu_va;
    uint32_t        maint_irq;
    uint32_t        lr_cnt;
};

static struct vgic_v2_priv vgicp;

/**
 * @brief 将 GICv2 硬件状态复位为默认值
 *
 * @param hw 待复位的 GICv2 硬件状态（写入其 v2 成员）
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 *
 * @details 将 GICH_HCR 置为 GICH_HCR_EN，清零 GICH_VMCR、GICH_APR，
 *          并按列表寄存器数量清零各 GICH_LR。
 */
static void vgic_v2_reset_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    hw->v2.hcr  = GICH_HCR_EN;
    hw->v2.vmcr = 0;
    hw->v2.apr  = 0;

    for (i = 0; i < vgicp.lr_cnt; i++) {
        hw->v2.lr[i] = 0x0;
    }
}

/**
 * @brief 保存 GICv2 接口寄存器状态并关闭硬件辅助接口
 *
 * @param hw 用于保存状态的 GICv2 硬件状态（写入其 v2 成员）
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 *
 * @details 依次读取 GICH_HCR、GICH_VMCR、GICH_APR 与各列表寄存器，并在读取
 *          GICH_HCR 后将其清零以关闭硬件辅助接口。
 */
static void vgic_v2_save_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    hw->v2.hcr  = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_HCR);
    hw->v2.vmcr = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_VMCR);
    hw->v2.apr  = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_APR);
    vmm_writel_relaxed(0x0, (void *)vgicp.hctrl_va + GICH_HCR);

    for (i = 0; i < vgicp.lr_cnt; i++) {
        hw->v2.lr[i] = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_LR0 + 4 * i);
    }
}

/**
 * @brief 恢复 GICv2 接口寄存器状态
 *
 * @param hw 包含待恢复值的 GICv2 硬件状态（读取其 v2 成员）
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 *
 * @details 将 GICH_HCR、GICH_VMCR、GICH_APR 与各列表寄存器的保存值写回硬件。
 */
static void vgic_v2_restore_state(struct vgic_hw_state *hw, enum vgic_model_type model)
{
    uint32_t i;

    vmm_writel_relaxed(hw->v2.hcr, (void *)vgicp.hctrl_va + GICH_HCR);
    vmm_writel_relaxed(hw->v2.vmcr, (void *)vgicp.hctrl_va + GICH_VMCR);
    vmm_writel_relaxed(hw->v2.apr, (void *)vgicp.hctrl_va + GICH_APR);

    for (i = 0; i < vgicp.lr_cnt; i++) {
        vmm_writel_relaxed(hw->v2.lr[i], (void *)vgicp.hctrl_va + GICH_LR0 + 4 * i);
    }
}

/**
 * @brief 检查列表寄存器是否发生下溢（underflow）
 *
 * @return 发生下溢（GICH_MISR 的 U 位为 1）返回 TRUE，否则返回 FALSE
 */
static bool vgic_v2_check_underflow(void)
{
    uint32_t misr;
    misr = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_MISR);
    return (misr & GICH_MISR_U) ? TRUE : FALSE;
}

/**
 * @brief 使能 GICv2 列表寄存器下溢维护中断
 *
 * @details 置位 GICH_HCR 的 UIE 位，当列表寄存器被取空时产生维护中断，
 *          由虚拟 GIC 在下溢中断中补充注入待处理中断。
 */
static void vgic_v2_enable_underflow(void)
{
    uint32_t hcr;
    hcr = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_HCR);
    hcr |= GICH_HCR_UIE;
    vmm_writel_relaxed(hcr, (void *)vgicp.hctrl_va + GICH_HCR);
}

/**
 * @brief 关闭 GICv2 列表寄存器下溢维护中断
 *
 * @details 清除 GICH_HCR 的 UIE 位，停止因列表寄存器下溢产生维护中断。
 */
static void vgic_v2_disable_underflow(void)
{
    uint32_t hcr;
    hcr = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_HCR);
    hcr &= ~GICH_HCR_UIE;
    vmm_writel_relaxed(hcr, (void *)vgicp.hctrl_va + GICH_HCR);
}

/**
 * @brief 读取空列表状态寄存器（ELSR）
 *
 * @param elrsr0 输出参数，写入 GICH_ELRSR0 的空列表状态位图（低 32 个列表寄存器）
 * @param elrsr1 输出参数，列表寄存器数量大于 32 时写入 GICH_ELRSR1 的位图（高 32 个），否则固定写入 0x0
 */
static void vgic_v2_read_elrsr(uint32_t *elrsr0, uint32_t *elrsr1)
{
    *elrsr0 = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_ELRSR0);

    if (32 < vgicp.lr_cnt) {
        *elrsr1 = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_ELRSR1);
    } else {
        *elrsr1 = 0x0;
    }
}

/**
 * @brief 读取异常列表状态寄存器（EISR）
 *
 * @param eisr0 输出参数，写入 GICH_EISR0 的异常列表状态位图（低 32 个列表寄存器）
 * @param eisr1 输出参数，列表寄存器数量大于 32 时写入 GICH_EISR1 的位图（高 32 个），否则固定写入 0x0
 */
static void vgic_v2_read_eisr(uint32_t *eisr0, uint32_t *eisr1)
{
    *eisr0 = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_EISR0);

    if (32 < vgicp.lr_cnt) {
        *eisr1 = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_EISR1);
    } else {
        *eisr1 = 0x0;
    }
}

/**
 * @brief 将软件描述的虚拟中断写入指定列表寄存器
 *
 * @param lr 列表寄存器编号
 * @param lrv 虚拟中断描述（虚拟中断号、优先级、挂起/激活/硬件中断/EOI 标志）
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 */
static void vgic_v2_set_lr(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model)
{
    uint32_t lrval = lrv->virtid & GICH_LR_VIRTUALID;

    lrval |= (lrv->prio << GICH_LR_PRIO_SHIFT) & GICH_LR_PRIO;

    if (lrv->flags & VGIC_LR_STATE_PENDING) {
        lrval |= GICH_LR_PENDING;
    }

    if (lrv->flags & VGIC_LR_STATE_ACTIVE) {
        lrval |= GICH_LR_ACTIVE;
    }

    if (lrv->flags & VGIC_LR_HW) {
        lrval |= GICH_LR_HW;
        lrval |= (lrv->physid << GICH_LR_PHYSID_SHIFT) & GICH_LR_PHYSID;
    } else {
        if (lrv->flags & VGIC_LR_EOI_INT) {
            lrval |= GICH_LR_PHYSID_EOI;
        }
    }

    DPRINTF("%s: LR%d = 0x%08x\n", __func__, lr, lrval);

    vmm_writel_relaxed(lrval, (void *)vgicp.hctrl_va + GICH_LR0 + 4 * lr);
}

/**
 * @brief 从指定列表寄存器读出虚拟中断描述
 *
 * @param lr 列表寄存器编号
 * @param lrv 输出参数，写入解析出的虚拟中断号、物理中断号、优先级与状态标志
 * @param model 虚拟 GIC 模型类型（本实现未使用）
 */
static void vgic_v2_get_lr(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model)
{
    uint32_t lrval;

    lrval = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_LR0 + 4 * lr);

    DPRINTF("%s: LR%d = 0x%08x\n", __func__, lr, lrval);

    lrv->virtid = lrval & GICH_LR_VIRTUALID;
    lrv->physid = 0;
    lrv->prio   = (lrval & GICH_LR_PRIO) >> GICH_LR_PRIO_SHIFT;
    lrv->flags  = 0;

    if (lrval & GICH_LR_PENDING) {
        lrv->flags |= VGIC_LR_STATE_PENDING;
    }

    if (lrval & GICH_LR_ACTIVE) {
        lrv->flags |= VGIC_LR_STATE_ACTIVE;
    }

    if (lrval & GICH_LR_HW) {
        lrv->flags |= VGIC_LR_HW;
        lrv->physid = (lrval & GICH_LR_PHYSID) >> GICH_LR_PHYSID_SHIFT;
    } else {
        if (lrval & GICH_LR_PHYSID_EOI) {
            lrv->flags |= VGIC_LR_EOI_INT;
        }
    }
}

/**
 * @brief 清零指定列表寄存器
 *
 * @param lr 列表寄存器编号
 */
static void vgic_v2_clear_lr(uint32_t lr)
{
    DPRINTF("%s: LR%d\n", __func__, lr);

    vmm_writel_relaxed(0x0, (void *)vgicp.hctrl_va + GICH_LR0 + 4 * lr);
}

static const struct vmm_device_tree_nodeid vgic_host_match[] = {
    {
     .compatible = "arm,cortex-a15-gic",
     },
    {
     .compatible = "arm,gic-400",
     },
    {},
};

/**
 * @brief 探测 GICv2 硬件并填充虚拟 GIC 的 ops 与参数
 *
 * @param ops 输出参数，填入 GICv2 的状态保存/恢复、列表寄存器读写等回调函数
 * @param params 输出参数，填入 VGIC_V2 类型、vCPU 接口物理地址、维护中断号、LR 数量等参数
 * @return 成功返回 VMM_OK；设备树中未找到匹配的 GIC 节点或无维护中断返回 VMM_ERR_NODEV，
 *         寄存器映射失败返回相应 VMM_ERR_xxx 错误码
 *
 * @details 从设备树定位 "arm,cortex-a15-gic" 或 "arm,gic-400" 节点，映射 GICH 控制接口
 *          （第 3 段寄存器）与 GICV vCPU 接口（第 4 段寄存器），解析维护中断，并由
 *          GICH_VTR 得出列表寄存器数量。
 */
int vgic_v2_probe(struct vgic_ops *ops, struct vgic_params *params)
{
    int                     rc;
    vmm_device_tree_node_t *node;

    node = vmm_device_tree_find_matching(NULL, vgic_host_match);

    if (!node) {
        rc = VMM_ERR_NODEV;
        goto fail;
    }

    rc = vmm_device_tree_regaddr(node, &vgicp.hctrl_pa, 2);

    if (rc) {
        goto fail_dref;
    }

    rc = vmm_device_tree_request_regmap(node, &vgicp.hctrl_va, 2, "GIC HCTRL");

    if (rc) {
        goto fail_dref;
    }

    rc = vmm_device_tree_regaddr(node, &vgicp.vcpu_pa, 3);

    if (rc) {
        goto fail_unmap_hctrl;
    }

    rc = vmm_device_tree_regsize(node, &vgicp.vcpu_sz, 3);

    if (rc) {
        goto fail_unmap_hctrl;
    }

    rc = vmm_device_tree_request_regmap(node, &vgicp.vcpu_va, 3, "GIC VCPU");

    if (rc) {
        goto fail_unmap_hctrl;
    }

    vgicp.maint_irq = vmm_device_tree_irq_parse_map(node, 0);

    if (!vgicp.maint_irq) {
        rc = VMM_ERR_NODEV;
        goto fail_unmap_vcpu;
    }

    vgicp.lr_cnt = vmm_readl_relaxed((void *)vgicp.hctrl_va + GICH_VTR);
    vgicp.lr_cnt = (vgicp.lr_cnt & GICH_VTR_LRCNT_MASK) + 1;

    vmm_device_tree_dref_node(node);

    params->type               = VGIC_V2;
    params->can_emulate_gic_v2 = TRUE;
    params->can_emulate_gic_v3 = FALSE;
    params->vcpu_pa            = vgicp.vcpu_pa;
    params->maint_irq          = vgicp.maint_irq;
    params->lr_cnt             = vgicp.lr_cnt;

    ops->reset_state           = vgic_v2_reset_state;
    ops->save_state            = vgic_v2_save_state;
    ops->restore_state         = vgic_v2_restore_state;
    ops->check_underflow       = vgic_v2_check_underflow;
    ops->enable_underflow      = vgic_v2_enable_underflow;
    ops->disable_underflow     = vgic_v2_disable_underflow;
    ops->read_elrsr            = vgic_v2_read_elrsr;
    ops->read_eisr             = vgic_v2_read_eisr;
    ops->set_lr                = vgic_v2_set_lr;
    ops->get_lr                = vgic_v2_get_lr;
    ops->clear_lr              = vgic_v2_clear_lr;

    vmm_printf("vgic_v2: hctrl=0x%lx vcpu=0x%lx\n", (uint64_t)vgicp.hctrl_pa, (uint64_t)vgicp.vcpu_pa);
    vmm_printf("vgic_v2: lr_cnt=%d maint_irq=%d\n", vgicp.lr_cnt, vgicp.maint_irq);

    return VMM_OK;

fail_unmap_vcpu:
    vmm_device_tree_regunmap_release(node, vgicp.vcpu_va, 3);
fail_unmap_hctrl:
    vmm_device_tree_regunmap_release(node, vgicp.hctrl_va, 2);
fail_dref:
    vmm_device_tree_dref_node(node);
fail:
    return rc;
}

/**
 * @brief 移除 GICv2，释放寄存器映射并放开设备树节点
 *
 * @param ops 虚拟 GIC 操作表（本实现未使用）
 * @param params 虚拟 GIC 参数（本实现未使用）
 */
void vgic_v2_remove(struct vgic_ops *ops, struct vgic_params *params)
{
    vmm_device_tree_node_t *node;

    node = vmm_device_tree_find_matching(NULL, vgic_host_match);

    /**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */









if (!node) {
        return;
    }

    vmm_device_tree_regunmap(node, vgicp.vcpu_va, 3);

    vmm_device_tree_regunmap(node, vgicp.hctrl_va, 2);

    vmm_device_tree_dref_node(node);
}
