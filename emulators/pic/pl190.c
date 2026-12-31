/**
 * Copyright (c) 2012 Jean-Chrsitophe Dubois.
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
 * @file pl190.c
 * @author Jean-Christophe Dubois (jcd@tribudubois.net)
 * @brief Versatile PL190（向量中断控制器 VIC）模拟器
 *
 * @details 本文件实现 ARM PrimeCell PL190 向量中断控制器模拟器，
 *          建模 32 条中断输入线、IRQ/FIQ 路由、使能与软中断寄存器，
 *          以及向量表（vect_addr）、优先级保持（vect_control/prev_prio）
 *          与 VECTADDR 读取时的优先级栈行为，并把中断状态变化上报到
 *          vcpu 或上级中断控制器（级联从 PIC）。
 *
 * The source has been largely adapted from QEMU 0.14.xx hw/pl190.c
 *
 * Arm PrimeCell PL190 Vector Interrupt Controller
 *
 * Copyright (c) 2006 CodeSourcery.
 * Written by Paul Brook
 *
 * The original code is licensed under the GPL.
 */

#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_modules.h>
#include <vmm_vcpu_irq.h>

/** 模块静态描述信息，供 VMM_DECLARE_MODULE 使用 */
#define MODULE_DESC      "ARM PL190 Emulator"
#define MODULE_AUTHOR    "Jean-Christophe Dubois"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      pl190_emulator_init
#define MODULE_EXIT      pl190_emulator_exit

/* 虚拟优先级层数：16 个用户向量槽位外加未向量化（unvectored）IRQ。
   若实现级联中断，还需要额外一层。 */

#define PL190_NUM_PRIO   17

/**
 * @brief PL190 模拟器状态
 *
 * @details 保存设备树配置（ID、中断线范围、级联属性）以及中断
 *          锁存、软中断、使能、FIQ 路由、向量表与优先级栈等运行时状态。
 */
struct pl190_emulator_state {
    struct vmm_guest *guest;    /**< 所属客户机 */
    vmm_spinlock_t    lock;     /**< 保护中断电平更新的自旋锁 */

    /* 配置 */
    uint8_t  id[8];         /**< PL190 ID 寄存器组（0xfe0..0xffc 读回） */
    uint32_t num_irq;       /**< 本控制器管理的中断线条数 */
    uint32_t base_irq;      /**< 全局（虚拟）中断号基址，用于换算本地线号 */
    bool     is_child_pic;  /**< 是否为级联从 PIC（输出转发到上级而非 vcpu） */
    uint32_t parent_irq;    /**< 向上级/vcpu 上报所用的 IRQ 线号（FIQ 为其 +1） */

    uint32_t level;         /**< 外部输入中断线的锁存电平位图 */
    uint32_t soft_level;    /**< 软中断置位位图 */
    uint32_t irq_enable;    /**< 中断使能位图 */
    uint32_t fiq_select;    /**< FIQ 路由位图：置位的线走 FIQ 而非 IRQ */
    uint8_t  vect_control[16];  /**< 向量控制：bit5 使能向量/优先级保持，低 5 位为优先级槽号 */
    uint32_t vect_addr[PL190_NUM_PRIO];  /**< 向量地址表：16 个优先级槽加默认地址（索引 16） */
    /* prio_mask[i]：优先级高于槽位 i 的中断线位图掩码 */
    uint32_t prio_mask[PL190_NUM_PRIO + 1];
    int protected;          /**< 保护模式（仅特权态访问）开关：只保存 bit0，未真正实现 */
    int priority;           /**< 当前优先级层号；PL190_NUM_PRIO 表示初始最低层 */
    int prev_prio[PL190_NUM_PRIO];  /**< 读 VECTADDR 压栈、写 VECTADDR 弹栈的优先级历史 */
    int irq;                /**< 最近一次判定为 IRQ 输出的状态（当前实现未使用） */
    int fiq;                /**< 最近一次判定为 FIQ 输出的状态（当前实现未使用） */
};

/**
 * @brief          计算当前经 IRQ 路由的有效中断状态位图
 *
 * @param[in]      s PL190 模拟器状态
 *
 * @return         （外部锁存电平 | 软中断）& 使能位图 & ~FIQ 路由位图，
 *                 即待报为 IRQ（而非 FIQ）的中断线集合
 */
static inline uint32_t pl190_irq_status(struct pl190_emulator_state *s)
{
    return (s->level | s->soft_level) & s->irq_enable & ~s->fiq_select;
}

/**
 * @brief          按最新中断状态向 vcpu 或上级控制器输出 IRQ/FIQ
 *
 * @param[in,out]  s PL190 模拟器状态
 *
 * @details        取客户机 0 号 vcpu；级联从 PIC 时，经
 *                 vmm_device_emulate_emulate_irq() 把 IRQ 状态变化上报
 *                 给 parent_irq 线；否则当 IRQ 状态含比当前优先级层更高
 *                 的中断（status & prio_mask[priority]）时置起
 *                 parent_irq，反之清除；当（电平|软中断）与 FIQ 路由
 *                 相交时置起 parent_irq+1（FIQ 线），反之清除。
 *
 * @note           找不到 0 号 vcpu 时直接返回，不做任何上报。
 */
static void pl190_update(struct pl190_emulator_state *s)
{
    uint32_t    status;
    vmm_vcpu_t *vcpu = vmm_manager_guest_vcpu(s->guest, 0);

    if (!vcpu) {
        return;
    }

    status = pl190_irq_status(s);

    if (s->is_child_pic) {
        vmm_device_emulate_emulate_irq(s->guest, s->parent_irq, status);
    } else {
        if (status & s->prio_mask[s->priority]) {
            vmm_vcpu_irq_assert(vcpu, s->parent_irq, 0x0);
        } else {
            vmm_vcpu_irq_deassert(vcpu, s->parent_irq);
        }

        if ((s->level | s->soft_level) & s->fiq_select) {
            vmm_vcpu_irq_assert(vcpu, s->parent_irq + 1, 0x0);
        } else {
            vmm_vcpu_irq_deassert(vcpu, s->parent_irq + 1);
        }
    }
}

/**
 * @brief          设置或清除指定中断线的锁存电平并刷新输出
 *
 * @param[in,out]  s     PL190 模拟器状态
 * @param[in]      irq   本地中断线号（0..num_irq-1，未做范围检查）
 * @param[in]      level 非 0 置起该线，0 清除该线
 */
static void pl190_set_irq(struct pl190_emulator_state *s, int irq, int level)
{
    if (level) {
        s->level |= 1u << irq;
    } else {
        s->level &= ~(1u << irq);
    }

    pl190_update(s);
}

/**
 * @brief          处理设备仿真框架送来的中断线电平变化
 *
 * @param[in]      irq    全局（虚拟）中断号，函数内换算为本地线号
 * @param[in]      cpu    触发中断的 vcpu 编号（本实现未使用）
 * @param[in]      level  新的线电平（0 或 1）
 * @param[in,out]  opaque 指向 PL190 模拟器状态
 *
 * @details        先把全局中断号减去 base_irq 得到本地线号；若电平与
 *                 当前锁存位相同则忽略，否则在关中断自旋锁保护下调用
 *                 pl190_set_irq() 更新并刷新输出。
 *
 * @note           level 与位掩码 (1u << irq) 直接比较：仅当 irq 为 0 且
 *                 置起、或该位已清零且 level 为 0 时才会提前返回；
 *                 其余情形多余调用 pl190_set_irq()，结果幂等无碍。
 */
static void pl190_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    irq_flags_t                  flags;
    struct pl190_emulator_state *s = opaque;

    irq -= s->base_irq;

    if (level == (s->level & (1u << irq))) {
        return;
    }

    vmm_spin_lock_irq_save(&s->lock, flags);

    pl190_set_irq(s, irq, level);

    vmm_spin_unlock_irq_restore(&s->lock, flags);
}

/**
 * @brief          依据向量控制寄存器重建优先级掩码并刷新中断输出
 *
 * @param[in,out]  s PL190 模拟器状态
 *
 * @details        遍历 16 个向量控制项：prio_mask[i] 为优先级高于槽位 i
 *                 的中断线掩码；控制项 bit5 使能向量/优先级保持时，
 *                 其低 5 位 n 表示中断 i 被链入优先级槽 n（掩码置位
 *                 1 << n）；槽 16（未向量化 IRQ）的掩码在最后写入。
 */
static void pl190_update_vectors(struct pl190_emulator_state *s)
{
    uint32_t mask;
    int      i;
    int      n;

    mask = 0;

    for (i = 0; i < 16; i++) {
        s->prio_mask[i] = mask;

        if (s->vect_control[i] & 0x20) {
            n = s->vect_control[i] & 0x1f;
            mask |= 1 << n;
        }
    }

    s->prio_mask[16] = mask;

    pl190_update(s);
}

/**
 * @brief          读取 PL190 寄存器
 *
 * @param[in]      s      PL190 模拟器状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出的 32 位寄存器值
 *
 * @details        0xfe0..0xfff 读 ID 寄存器组；0x100..0x13f 读向量地址表；
 *                 0x200..0x23f 读向量控制表；其余按偏移整字索引：
 *                 0=IRQSTATUS（经 IRQ 路由的有效中断）、1=FIQSTATUS、
 *                 2=RAWINTR（原始锁存电平）、3=INTSELECT（FIQ 路由）、
 *                 4=INTENABLE、6=SOFTINT、8=PROTECTION、11 恒读 0、
 *                 12=VECTADDR、13=DEFVECTADDR。
 *
 * @return         成功返回 VMM_OK 并写入 dst；s 或 dst 为 NULL、
 *                 偏移非法时返回 VMM_ERR_FAIL
 *
 * @note           读 VECTADDR（case 12）有副作用：在 ISR 开头把当前
 *                 优先级下调到本次中断所在层（压栈 prev_prio）并触发
 *                 pl190_update()；无待发中断时按规范未定义行为处理，
 *                 返回默认向量地址。
 */
static int pl190_reg_read(struct pl190_emulator_state *s, uint32_t offset, uint32_t *dst)
{
    int i;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    if (offset >= 0xfe0 && offset < 0x1000) {
        *dst = s->id[(offset - 0xfe0) >> 2];
        return VMM_OK;
    }

    if (offset >= 0x100 && offset < 0x140) {
        *dst = s->vect_addr[(offset - 0x100) >> 2];
        return VMM_OK;
    }

    if (offset >= 0x200 && offset < 0x240) {
        *dst = s->vect_control[(offset - 0x200) >> 2];
        return VMM_OK;
    }

    switch (offset >> 2) {
        case 0: /* IRQSTATUS */
            *dst = pl190_irq_status(s);
            break;

        case 1: /* FIQSATUS */
            *dst = (s->level | s->soft_level) & s->fiq_select;
            break;

        case 2: /* RAWINTR */
            *dst = s->level | s->soft_level;
            break;

        case 3: /* INTSELECT */
            *dst = s->fiq_select;
            break;

        case 4: /* INTENABLE */
            *dst = s->irq_enable;
            break;

        case 6: /* SOFTINT */
            *dst = s->soft_level;
            break;

        case 8: /* PROTECTION */
            *dst = s->protected;
            break;

        case 11:
            /* 恒读作 0 */
            *dst = 0;
            break;

        case 12: /* VECTADDR */

            /* 在 ISR 开头读取向量地址：把当前优先级层提升到本次
               中断所属层。 */
            for (i = 0; i < s->priority; i++) {
                if ((s->level | s->soft_level) & s->prio_mask[i]) {
                    break;
                }
            }

            /* 无待发中断时读取该寄存器行为未定义，
               此处返回默认向量地址。 */
            if (i == PL190_NUM_PRIO) {
                *dst = s->vect_addr[16];
            } else {
                if (i < s->priority) {
                    s->prev_prio[i] = s->priority;
                    s->priority     = i;
                    pl190_update(s);
                }

                *dst = s->vect_addr[s->priority];
            }

            break;

        case 13: /* DEFVECTADDR */
            *dst = s->vect_addr[16];
            break;

        default:
            return VMM_ERR_FAIL;
            break;
    }

    return VMM_OK;
}

/**
 * @brief          写入 PL190 寄存器
 *
 * @param[in,out]  s        PL190 模拟器状态
 * @param[in]      offset   寄存器字节偏移
 * @param[in]      src_mask 需从写入值中屏蔽掉的位（窄访问时被覆盖字节之外的位）
 * @param[in]      src      客户机写入的原始值（写入前先执行 src & ~src_mask）
 *
 * @details        0x100..0x13f 写向量地址表、0x200..0x23f 写向量控制表，
 *                 两者写后重建优先级掩码；其余按偏移整字索引：
 *                 0=IRQSTATUS（只读，Linux 仍会写入，忽略）、
 *                 3=INTSELECT（FIQ 路由，直接赋值）、4=INTENABLE（按位或
 *                 置位）、5=INTENCLEAR（按位与清）、6=SOFTINT（或）、
 *                 7=SOFTINTCLEAR（与清）、8=PROTECTION（仅保存 bit0，
 *                 保护模式未实现）、11 忽略、12=VECTADDR（写值被忽略，
 *                 仅弹栈恢复上一层优先级）、13=DEFVECTADDR（赋值）、
 *                 0x300（ITCR）测试模式：非 0 写入返回错误。
 *                 其余分支写后统一调用 pl190_update() 刷新输出。
 *
 * @return         成功返回 VMM_OK；s 为 NULL、偏移非法或 ITCR 非 0
 *                 写入（测试模式未实现）返回 VMM_ERR_FAIL
 *
 * @note           对 OR/AND-NOT 类寄存器（INTENABLE 等），src_mask 屏蔽
 *                 可保证窄访问只改动被写字节；但对直接赋值类寄存器
 *                 （INTSELECT/VECTADDR/DEFVECTADDR 等），窄访问会把
 *                 访问宽度以外的位清零。
 */
static int pl190_reg_write(struct pl190_emulator_state *s, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    if (!s) {
        return VMM_ERR_FAIL;
    }

    src = src & ~src_mask;

    if (offset >= 0x100 && offset < 0x140) {
        s->vect_addr[(offset - 0x100) >> 2] = src;
        pl190_update_vectors(s);
        return VMM_OK;
    }

    if (offset >= 0x200 && offset < 0x240) {
        s->vect_control[(offset - 0x200) >> 2] = src;
        pl190_update_vectors(s);
        return VMM_OK;
    }

    switch (offset >> 2) {
        case 0: /* SELECT */
            /* 只读寄存器，但 Linux 仍会尝试写入：忽略该写。 */
            break;

        case 3: /* INTSELECT */
            s->fiq_select = src;
            break;

        case 4: /* INTENABLE */
            s->irq_enable |= src;
            break;

        case 5: /* INTENCLEAR */
            s->irq_enable &= ~src;
            break;

        case 6: /* SOFTINT */
            s->soft_level |= src;
            break;

        case 7: /* SOFTINTCLEAR */
            s->soft_level &= ~src;
            break;

        case 8: /* PROTECTION */
            /* TODO：保护模式（仅特权态可访问）未实现。 */
            s->protected = src & 1;
            break;

        case 11:
            /* 忽略 */
            break;

        case 12: /* VECTADDR */

            /* 恢复上一层优先级；写入的值本身被忽略。 */
            if (s->priority < PL190_NUM_PRIO) {
                s->priority = s->prev_prio[s->priority];
            }

            break;

        case 13: /* DEFVECTADDR */
            s->vect_addr[16] = src;
            break;

        case 0xc0: /* ITCR */
            if (src) {
                /* 测试模式未实现 */
                return VMM_ERR_FAIL;
            }

            break;

        default:
            return VMM_ERR_FAIL;
            break;
    }

    pl190_update(s);

    return VMM_OK;
}

/**
 * @brief          以 8 位宽度读模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出的低 8 位
 *
 * @return       透传 pl190_reg_read() 的结果（VMM_OK / VMM_ERR_FAIL）
 */
static int pl190_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl190_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief          以 16 位宽度读模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出的低 16 位
 *
 * @return         透传 pl190_reg_read() 的结果
 */
static int pl190_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = pl190_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief          以 32 位宽度读模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[out]     dst    读出的 32 位寄存器值
 *
 * @return         透传 pl190_reg_read() 的结果
 */
static int pl190_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return pl190_reg_read(edev->private, offset, dst);
}

/**
 * @brief          以 8 位宽度写模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 8 位值
 *
 * @details        src_mask 传 0xFFFFFF00，表示访问宽度之外的
 *                 高 24 位需屏蔽（参见 pl190_reg_write 注释）。
 *
 * @return         透传 pl190_reg_write() 的结果
 */
static int pl190_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return pl190_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief          以 16 位宽度写模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 16 位值
 *
 * @details        src_mask 传 0xFFFF0000，屏蔽高 16 位。
 *
 * @return         透传 pl190_reg_write() 的结果
 */
static int pl190_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return pl190_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief          以 32 位宽度写模拟器寄存器
 *
 * @param[in]      edev   被模拟的虚拟设备，private 指向 PL190 状态
 * @param[in]      offset 寄存器字节偏移
 * @param[in]      src    待写入的 32 位值
 *
 * @details        全宽写入，src_mask 传 0（无需屏蔽任何位）。
 *
 * @return         透传 pl190_reg_write() 的结果
 */
static int pl190_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return pl190_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief          复位 PL190 向量与优先级状态
 *
 * @param[in]      edev 被模拟的虚拟设备，private 指向 PL190 状态
 *
 * @details        清零 16 个向量地址槽位、向量控制项与默认向量地址
 *                 （索引 16），把 prio_mask[17] 置为全 1（最低优先级层
 *                 无更高优先级掩码约束），当前优先级恢复为
 *                 PL190_NUM_PRIO，最后重建优先级掩码并刷新中断输出。
 *
 * @return         恒为 VMM_OK
 *
 * @note           不复位中断锁存电平、软中断、使能与 FIQ 路由等状态。
 */
static int pl190_emulator_reset(vmm_emulate_device_t *edev)
{
    int                          i;
    struct pl190_emulator_state *s = edev->private;

    for (i = 0; i < 16; i++) {
        s->vect_addr[i]    = 0;
        s->vect_control[i] = 0;
    }

    s->vect_addr[16] = 0;
    s->prio_mask[17] = 0xffffffff;
    s->priority      = PL190_NUM_PRIO;
    pl190_update_vectors(s);

    return VMM_OK;
}

/** PL190 中断芯片句柄：设备仿真框架收到线变化时回调 pl190_irq_handle */
static struct vmm_device_emulation_irqchip pl190_irqchip = {
    .name   = "PL190",
    .handle = pl190_irq_handle,
};

/**
 * @brief          PL190 模拟器探测回调：解析设备树并建立状态
 *
 * @param[in]      guest 探测到本设备的客户机
 * @param[in,out]  edev  被模拟的虚拟设备，成功后 private 指向新状态
 * @param[in]      eid   匹配到的设备树 nodeid，data 携带默认配置数组
 *
 * @details        分配状态后读取设备树属性：parent_irq 为必填，缺失即
 *                 失败；child_pic 存在则置级联从 PIC；base_irq/num_irq
 *                 缺失时回退为 eid->data[1]/[0]；ID 寄存器组 id[0..7]
 *                 依次取自 eid->data[2..9] 的低 8 位。随后为
 *                 [base_irq, base_irq+num_irq) 每条中断线向仿真框架
 *                 注册 pl190_irqchip。
 *
 * @return         成功返回 VMM_OK；状态分配失败返回 VMM_ERR_NOMEM；
 *                 parent_irq 缺失返回 vmm_device_tree_read_u32() 的错误码
 *
 * @note           探测失败路径已释放状态，但 base_irq/num_irq 回退值
 *                 直接取自配置数组，未做范围校验。
 */
static int pl190_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    uint32_t                     i;
    int                          rc = VMM_OK;
    struct pl190_emulator_state *s;

    s = vmm_zalloc(sizeof(struct pl190_emulator_state));

    if (!s) {
        rc = VMM_ERR_NOMEM;
        goto pl190_emulator_probe_done;
    }

    rc = vmm_device_tree_read_u32(edev->node, "parent_irq", &s->parent_irq);

    if (rc) {
        goto pl190_emulator_probe_freestate_fail;
    }

    if (vmm_device_tree_getattr(edev->node, "child_pic")) {
        s->is_child_pic = TRUE;
    } else {
        s->is_child_pic = FALSE;
    }

    if (vmm_device_tree_read_u32(edev->node, "base_irq", &s->base_irq)) {
        s->base_irq = ((uint32_t *)eid->data)[1];
    }

    if (vmm_device_tree_read_u32(edev->node, "num_irq", &s->num_irq)) {
        s->num_irq = ((uint32_t *)eid->data)[0];
    }

    s->id[0] = ((uint32_t *)eid->data)[2];
    s->id[1] = ((uint32_t *)eid->data)[3];
    s->id[2] = ((uint32_t *)eid->data)[4];
    s->id[3] = ((uint32_t *)eid->data)[5];
    s->id[4] = ((uint32_t *)eid->data)[6];
    s->id[5] = ((uint32_t *)eid->data)[7];
    s->id[6] = ((uint32_t *)eid->data)[8];
    s->id[7] = ((uint32_t *)eid->data)[9];

    s->guest = guest;
    INIT_SPIN_LOCK(&s->lock);

    edev->private = s;

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &pl190_irqchip, s);
    }

    goto pl190_emulator_probe_done;

pl190_emulator_probe_freestate_fail:
    vmm_free(s);

pl190_emulator_probe_done:
    return rc;
}

/**
 * @brief          PL190 模拟器移除回调：注销中断线并释放状态
 *
 * @param[in,out]  edev 被移除的虚拟设备
 *
 * @details        为 [base_irq, base_irq+num_irq) 每条中断线注销
 *                 pl190_irqchip，释放状态并清空 edev->private。
 *
 * @return         成功返回 VMM_OK；edev->private 为 NULL 返回 VMM_ERR_FAIL
 */
static int pl190_emulator_remove(vmm_emulate_device_t *edev)
{
    uint32_t                     i;
    struct pl190_emulator_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    for (i = s->base_irq; i < (s->base_irq + s->num_irq); i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, i, &pl190_irqchip, s);
    }

    vmm_free(s);
    edev->private = NULL;

    return VMM_OK;
}

/** PL190 默认配置数组：供设备树缺省时回退（索引含义见行内注释） */
static uint32_t pl190_emulator_configs[] = {
    /* === realview 平台 === */
    /* num_irq（中断线数） */ 32,
    /* base_irq（全局中断号基址） */ 0,
    /* id0 */ 0x90,
    /* id1 */ 0x11,
    /* id2 */ 0x04,
    /* id3 */ 0x00,
    /* id4 */ 0x0d,
    /* id5 */ 0xf0,
    /* id6 */ 0x05,
    /* id7 */ 0x81,
    /* 保留 */ 0,
    /* 保留 */ 0,
    /* 保留 */ 0,
    /* 保留 */ 0,
    /* 保留 */ 0,
};

/** PL190 设备树匹配表 */
static struct vmm_device_tree_nodeid pl190_emulator_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "versatilepb,pl190",
     .data       = pl190_emulator_configs,
     },
    {/* 列表结束 */},
};

/** PL190 模拟器操作表（小端访问） */
static vmm_emulator_t pl190_emulator = {
    .name        = "pl190",
    .match_table = pl190_emulator_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = pl190_emulator_probe,
    .read8       = pl190_emulator_read8,
    .write8      = pl190_emulator_write8,
    .read16      = pl190_emulator_read16,
    .write16     = pl190_emulator_write16,
    .read32      = pl190_emulator_read32,
    .write32     = pl190_emulator_write32,
    .reset       = pl190_emulator_reset,
    .remove      = pl190_emulator_remove,
};

/**
 * @brief          模块初始化：注册 PL190 设备模拟器
 *
 * @return         返回 vmm_device_emulate_register_emulator() 的结果
 */
static int __init pl190_emulator_init(void)
{
    return vmm_device_emulate_register_emulator(&pl190_emulator);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static void __exit pl190_emulator_exit(void)
{
    vmm_device_emulate_unregister_emulator(&pl190_emulator);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
