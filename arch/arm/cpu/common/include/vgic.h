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
 * @file vgic.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hardware assisted GICv2 emulator header
 */

#ifndef __VGIC_H__
#define __VGIC_H__

#include <vmm_types.h>

#define VGIC_V2_MAX_LRS  (1 << 6)
#define VGIC_V3_MAX_LRS  16

#define VGIC_MAX_LRS     VGIC_V2_MAX_LRS

#define VGIC_V3_MAX_CPUS 255
#define VGIC_V2_MAX_CPUS 8

#define VGIC_MAX_IRQS    1024

enum vgic_type {
    VGIC_V2, /* Good old GICv2 */
    VGIC_V3, /* New fancy GICv3 */
};

enum vgic_model_type {
    VGIC_MODEL_V2, /* Good old GICv2 */
    VGIC_MODEL_V3, /* New fancy GICv3 */
};

#define VGIC_LR_STATE_PENDING (1 << 0)
#define VGIC_LR_STATE_ACTIVE  (1 << 1)
#define VGIC_LR_STATE_MASK    (3 << 0)
#define VGIC_LR_HW            (1 << 2)
#define VGIC_LR_EOI_INT       (1 << 3)

struct vgic_lr {
    uint16_t virtid;
    uint16_t physid;
    uint8_t  prio;
    uint8_t  flags;
};

struct vgic_v2_hw_state {
    uint32_t hcr;
    uint32_t vmcr;
    uint32_t apr;
    uint32_t lr[VGIC_V2_MAX_LRS];
};

struct vgic_v3_hw_state {
    uint32_t hcr;
    uint32_t vmcr;
    uint32_t ap0r[4];
    uint32_t ap1r[4];
    uint64_t lr[VGIC_V3_MAX_LRS];
};

struct vgic_hw_state {
    union {
        struct vgic_v2_hw_state v2;
        struct vgic_v3_hw_state v3;
    };
};

struct vgic_params {
    enum vgic_type type;

    bool can_emulate_gic_v2;
    bool can_emulate_gic_v3;

    physical_addr_t vcpu_pa;

    uint32_t maint_irq;
    uint32_t lr_cnt;
};

struct vgic_ops {
    void (*reset_state)(struct vgic_hw_state *state, enum vgic_model_type model);
    void (*save_state)(struct vgic_hw_state *state, enum vgic_model_type model);
    void (*restore_state)(struct vgic_hw_state *state, enum vgic_model_type model);
    bool (*check_underflow)(void);
    void (*enable_underflow)(void);
    void (*disable_underflow)(void);
    void (*read_elrsr)(uint32_t *elrsr0, uint32_t *elrsr1);
    void (*read_eisr)(uint32_t *eisr0, uint32_t *eisr1);
    void (*set_lr)(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model);
    void (*get_lr)(uint32_t lr, struct vgic_lr *lrv, enum vgic_model_type model);
    void (*clear_lr)(uint32_t lr);
};

/**
 * @brief 探测 GICv2 硬件并填充虚拟 GIC 的 ops 与 params
 *
 * @param ops 输出参数，填入 GICv2 的状态保存/恢复、列表寄存器读写等回调函数
 * @param params 输出参数，填入 VGIC_V2 类型、vCPU 接口物理地址、维护中断号、LR 数量等参数
 * @return 成功返回 VMM_OK；设备树中未找到匹配的 GIC 节点或无维护中断返回 VMM_ERR_NODEV，
 *         寄存器映射失败返回相应 VMM_ERR_xxx 错误码
 */
int  vgic_v2_probe(struct vgic_ops *ops, struct vgic_params *params);

/**
 * @brief 移除 GICv2，释放寄存器映射并放开设备树节点
 *
 * @param ops 虚拟 GIC 操作表（当前实现未使用）
 * @param params 虚拟 GIC 参数（当前实现未使用）
 */
void vgic_v2_remove(struct vgic_ops *ops, struct vgic_params *params);

/**
 * @brief 探测 GICv3 硬件并填充虚拟 GIC 的 ops 与 params
 *
 * @param ops 输出参数，填入 GICv3 的状态保存/恢复、列表寄存器读写等回调函数
 * @param params 输出参数，填入 VGIC_V3 类型、vCPU 接口物理地址、维护中断号、LR 数量等参数
 * @return 成功返回 VMM_OK；设备树中未找到 "arm,gic-v3" 节点或无维护中断返回 VMM_ERR_NODEV，
 *         寄存器映射失败返回相应 VMM_ERR_xxx 错误码
 */
int  vgic_v3_probe(struct vgic_ops *ops, struct vgic_params *params);

/**
 * @brief 移除 GICv3，释放 vCPU 接口映射并放开设备树节点
 *
 * @param ops 虚拟 GIC 操作表（当前实现未使用）
 * @param params 虚拟 GIC 参数（当前实现未使用）
 */
void vgic_v3_remove(struct vgic_ops *ops, struct vgic_params *params);

#endif /* __VGIC_H__ */
