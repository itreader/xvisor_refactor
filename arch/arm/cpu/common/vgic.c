/**
 * Copyright (c) 2013 Anup Patel.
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
 * @file vgic.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief Hardware assisted GICv2 emulator using GIC virt extensions.
 *
 * This source is based on GICv2 software emulator located at:
 * emulators/pic/gic.c
 */

#include <arch_regs.h>
#include <libs/bitmap.h>
#include <vmm_device_emulate.h>
#include <vmm_error.h>
#include <vmm_guest_address_space.h>
#include <vmm_heap.h>
#include <vmm_host_irq.h>
#include <vmm_limits.h>
#include <vmm_modules.h>
#include <vmm_scheduler.h>
#include <vmm_smp.h>
#include <vmm_stdio.h>
#include <vmm_vcpu_irq.h>

#include <vgic.h>

#define MODULE_DESC      "GICv2 HW-assisted Emulator"
#define MODULE_AUTHOR    "Anup Patel"
#define MODULE_LICENSE   "GPL"
#define MODULE_IPRIORITY 0
#define MODULE_INIT      vgic_emulator_init
#define MODULE_EXIT      vgic_emulator_exit

#undef DEBUG

#ifdef DEBUG
#define DPRINTF(msg...) vmm_printf(msg)
#else
#define DPRINTF(msg...)
#endif

#define VGIC_MAX_NCPU   8
#define VGIC_MAX_NIRQ   256
#define VGIC_LR_UNKNOWN 0xFF

struct vgic_host_ctrl {
    bool               avail;
    struct vgic_ops    ops;
    struct vgic_params params;
};

static struct vgic_host_ctrl vgich;

struct vgic_irq_state {
    uint32_t active : VGIC_MAX_NCPU;
    uint32_t level : VGIC_MAX_NCPU;
    uint32_t model   : 1; /* 0 = N:N, 1 = 1:N */
    uint32_t trigger : 1; /* nonzero = edge triggered.  */
    uint32_t host_irq;    /* If UINT_MAX then not mapped to host irq else mapped */
};

struct vgic_vcpu_state {
    /* General Info */
    vmm_vcpu_t *vcpu;
    uint32_t    parent_irq;

    /* Register state */
    struct vgic_hw_state hw;

    /* Maintainence Info */
    uint32_t lr_used_count;
    uint32_t lr_used[VGIC_MAX_LRS / 32];
    uint8_t  irq_lr[VGIC_MAX_NIRQ];
};

struct vgic_guest_state {
    /* Guest to which this VGIC belongs */
    struct vmm_guest *guest;

    /* Configuration */
    uint8_t  id[8];
    uint32_t num_cpu;
    uint32_t num_irq;

    /* Context of each VCPU */
    struct vgic_vcpu_state vstate[VGIC_MAX_NCPU];

    /* Lock to protect VGIC distributor state */
    vmm_spinlock_t dist_lock;

    /* Chip enable/disable */
    uint32_t enabled;

    /* Distribution Control */
    struct vgic_irq_state irq_state[VGIC_MAX_NIRQ];
    uint32_t              sgi_source[VGIC_MAX_NCPU][16];
    uint32_t              irq_target[VGIC_MAX_NIRQ];
    uint32_t              priority1[32][VGIC_MAX_NCPU];
    uint32_t              priority2[VGIC_MAX_NIRQ - 32];
    uint32_t              irq_enabled[VGIC_MAX_NCPU][VGIC_MAX_NIRQ / 32];
    uint32_t              irq_pending[VGIC_MAX_NCPU][VGIC_MAX_NIRQ / 32];
};

/**
 * @brief 在目标 CPU 上设置中断为使能状态
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅对掩码中置位的 CPU 生效
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_set_enabled(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        s->irq_enabled[i][irq >> 5] |= (1 << (irq & 0x1f));
    }
}

/**
 * @brief 在目标 CPU 上清除中断的使能状态
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅对掩码中置位的 CPU 生效
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_clear_enabled(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        s->irq_enabled[i][irq >> 5] &= ~(1 << (irq & 0x1f));
    }
}

/**
 * @brief 测试中断在目标 CPU 上是否已使能
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅检查掩码中置位的 CPU
 *
 * @return TRUE 表示任一目标 CPU 上该中断已使能，否则 FALSE
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_test_enabled(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        if (s->irq_enabled[i][irq >> 5] & (1 << (irq & 0x1f))) {
            return TRUE;
        }
    }

    return FALSE;
}

/**
 * @brief 在目标 CPU 上设置中断为挂起状态
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅对掩码中置位的 CPU 生效
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_set_pending(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        s->irq_pending[i][irq >> 5] |= (1 << (irq & 0x1f));
    }
}

/**
 * @brief 在目标 CPU 上清除中断的挂起状态
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅对掩码中置位的 CPU 生效
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_clear_pending(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        s->irq_pending[i][irq >> 5] &= ~(1 << (irq & 0x1f));
    }
}

/**
 * @brief 测试中断在目标 CPU 上是否处于挂起状态
 *
 * @param[in] s   VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq 中断号
 * @param[in] cm  CPU 位掩码，仅检查掩码中置位的 CPU
 *
 * @return TRUE 表示任一目标 CPU 上该中断已挂起，否则 FALSE
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_test_pending(struct vgic_guest_state *s, uint32_t irq, uint32_t cm)
{
    uint32_t i;

    for (i = 0; i < s->num_cpu; i++) {
        if (!(cm & (1 << i))) {
            continue;
        }

        if (s->irq_pending[i][irq >> 5] & (1 << (irq & 0x1f))) {
            return TRUE;
        }
    }

    return FALSE;
}

#define VGIC_ALL_CPU_MASK(s)            ((1 << (s)->num_cpu) - 1)
#define VGIC_NUM_CPU(s)                 ((s)->num_cpu)
#define VGIC_NUM_IRQ(s)                 ((s)->num_irq)
#define VGIC_SET_ENABLED(s, irq, cm)    __vgic_set_enabled(s, irq, cm)
#define VGIC_CLEAR_ENABLED(s, irq, cm)  __vgic_clear_enabled(s, irq, cm)
#define VGIC_TEST_ENABLED(s, irq, cm)   __vgic_test_enabled(s, irq, cm)
#define VGIC_SET_PENDING(s, irq, cm)    __vgic_set_pending(s, irq, cm)
#define VGIC_CLEAR_PENDING(s, irq, cm)  __vgic_clear_pending(s, irq, cm)
#define VGIC_TEST_PENDING(s, irq, cm)   __vgic_test_pending(s, irq, cm)
#define VGIC_SET_ACTIVE(s, irq, cm)     (s)->irq_state[irq].active |= (cm)
#define VGIC_CLEAR_ACTIVE(s, irq, cm)   (s)->irq_state[irq].active &= ~(cm)
#define VGIC_TEST_ACTIVE(s, irq, cm)    ((s)->irq_state[irq].active & (cm))
#define VGIC_SET_MODEL(s, irq)          (s)->irq_state[irq].model = 1
#define VGIC_CLEAR_MODEL(s, irq)        (s)->irq_state[irq].model = 0
#define VGIC_TEST_MODEL(s, irq)         (s)->irq_state[irq].model
#define VGIC_SET_LEVEL(s, irq, cm)      (s)->irq_state[irq].level |= (cm)
#define VGIC_CLEAR_LEVEL(s, irq, cm)    (s)->irq_state[irq].level &= ~(cm)
#define VGIC_TEST_LEVEL(s, irq, cm)     (((s)->irq_state[irq].level & (cm)) ? TRUE : FALSE)
#define VGIC_SET_TRIGGER(s, irq)        (s)->irq_state[irq].trigger = 1
#define VGIC_CLEAR_TRIGGER(s, irq)      (s)->irq_state[irq].trigger = 0
#define VGIC_TEST_RAW_TRIGGER(s, irq)   (s)->irq_state[irq].trigger
#define VGIC_TEST_TRIGGER(s, irq)       (((irq < 32) || ((s)->irq_state[irq].host_irq != UINT_MAX)) ? 1 : (s)->irq_state[irq].trigger)
#define VGIC_GET_PRIORITY(s, irq, cpu)  (((irq) < 32) ? (s)->priority1[irq][cpu] : (s)->priority2[(irq) - 32])
#define VGIC_TARGET(s, irq)             (s)->irq_target[irq]
#define VGIC_SET_HOST_IRQ(s, irq, hirq) (s)->irq_state[irq].host_irq = (hirq)
#define VGIC_GET_HOST_IRQ(s, irq)       (s)->irq_state[irq].host_irq

#define VGIC_TEST_EISR(eisr, lr)        ((eisr)[((lr) >> 5) & 0x1] & (1 << ((lr) & 0x1f)))
#define VGIC_SET_EISR(vs, lr)           ((eisr)[((lr) >> 5) & 0x1] |= (1 << ((lr) & 0x1f)))
#define VGIC_CLEAR_EISR(vs, lr)         ((eisr)[((lr) >> 5) & 0x1] &= ~(1 << ((lr) & 0x1f)))

#define VGIC_TEST_ELRSR(elrsr, lr)      ((elrsr)[((lr) >> 5) & 0x1] & (1 << ((lr) & 0x1f)))
#define VGIC_SET_ELRSR(vs, lr)          ((elrsr)[((lr) >> 5) & 0x1] |= (1 << ((lr) & 0x1f)))
#define VGIC_CLEAR_ELRSR(vs, lr)        ((elrsr)[((lr) >> 5) & 0x1] &= ~(1 << ((lr) & 0x1f)))

#define VGIC_HAVE_LR_USED(vs)           ((vs)->lr_used_count)
#define VGIC_TEST_LR_USED(vs, lr)       ((vs)->lr_used[((lr) >> 5)] & (1 << ((lr) & 0x1f)))
#define VGIC_SET_LR_USED(vs, lr)                                                                                                                     \
    do {                                                                                                                                             \
        (vs)->lr_used[((lr) >> 5)] |= (1 << ((lr) & 0x1f));                                                                                          \
        (vs)->lr_used_count++;                                                                                                                       \
    } while (0)
#define VGIC_CLEAR_LR_USED(vs, lr)                                                                                                                   \
    do {                                                                                                                                             \
        (vs)->lr_used[((lr) >> 5)] &= ~(1 << ((lr) & 0x1f));                                                                                         \
        (vs)->lr_used_count--;                                                                                                                       \
    } while (0)

#define VGIC_SET_LR_MAP(vs, irq, lr) ((vs)->irq_lr[irq] = (lr))
#define VGIC_GET_LR_MAP(vs, irq)     ((vs)->irq_lr[irq])

/**
 * @brief 将中断排队写入给定 VCPU 的列表寄存器（LR）
 *
 * @param[in]     s   VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs  目标 VCPU 的 VGIC 状态指针
 * @param[in]     irq 中断号
 *
 * @return TRUE 表示排队成功（复用或新分配 LR）；FALSE 表示无空闲
 *         LR 导致溢出
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_queue_irq(struct vgic_guest_state *s, struct vgic_vcpu_state *vs, uint32_t irq)
{
    register uint32_t hirq, lr;
    struct vgic_lr    lrv = {.virtid = 0, .physid = 0, .prio = 0, .flags = 0};

    DPRINTF("%s: IRQ=%d VCPU=%s\n", __func__, irq, vs->vcpu->name);

    lr = VGIC_GET_LR_MAP(vs, irq);

    if ((lr < vgich.params.lr_cnt) && VGIC_TEST_LR_USED(vs, lr)) {
        vgich.ops.get_lr(lr, &lrv, VGIC_MODEL_V2);

        if (lrv.virtid == irq) {
            lrv.flags |= VGIC_LR_STATE_PENDING;
            vgich.ops.set_lr(lr, &lrv, VGIC_MODEL_V2);
            return TRUE;
        }
    }

    /* Try to use another LR for this interrupt */
    for (lr = 0; lr < vgich.params.lr_cnt; lr++) {
        if (!VGIC_TEST_LR_USED(vs, lr)) {
            break;
        }
    }

    if (lr >= vgich.params.lr_cnt) {
        DPRINTF("%s: LR overflow IRQ=%d VCPU=%s\n", __func__, irq, vs->vcpu->name);
        return FALSE;
    }

    DPRINTF("%s: VCPU=%s LR%d allocated for IRQ%d\n", __func__, vs->vcpu->name, lr, irq);
    VGIC_SET_LR_MAP(vs, irq, lr);
    VGIC_SET_LR_USED(vs, lr);

    lrv.virtid = irq;
    lrv.physid = 0;
    lrv.prio   = 0;
    lrv.flags  = VGIC_LR_STATE_PENDING;
    hirq       = VGIC_GET_HOST_IRQ(s, irq);

    if (hirq != UINT_MAX) {
        lrv.flags |= VGIC_LR_HW;
        lrv.physid = hirq;
    }

    vgich.ops.set_lr(lr, &lrv, VGIC_MODEL_V2);

    return TRUE;
}

/**
 * @brief 将软件生成中断（SGI）排队写入给定 VCPU
 *
 * @param[in]     s         VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs        目标 VCPU 的 VGIC 状态指针
 * @param[in]     irq       SGI 中断号（0-15）
 *
 * @return TRUE 表示所有源的 SGI 均已排队并清除挂起位；FALSE 表示
 *         仍有源未排队
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_queue_sgi(struct vgic_guest_state *s, struct vgic_vcpu_state *vs, uint32_t irq)
{
    uint32_t c, source = s->sgi_source[vs->vcpu->subid][irq];

    for (c = 0; c < VGIC_NUM_CPU(s); c++) {
        if (!(source & (1 << c))) {
            continue;
        }

        if (__vgic_queue_irq(s, vs, irq)) {
            source &= ~(1 << c);
        }
    }

    s->sgi_source[vs->vcpu->subid][irq] = source;

    if (!source) {
        VGIC_CLEAR_PENDING(s, irq, (1 << vs->vcpu->subid));
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 将硬件中断排队写入给定 VCPU
 *
 * @param[in]     s   VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs  目标 VCPU 的 VGIC 状态指针
 * @param[in]     irq 硬件中断号
 *
 * @return TRUE 表示已排队（或电平中断已激活、此前已排队）；
 *         FALSE 表示无空闲 LR、排队失败
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_queue_hw_irq(struct vgic_guest_state *s, struct vgic_vcpu_state *vs, uint32_t irq)
{
    uint32_t cm = (1 << vs->vcpu->subid);

    if (VGIC_TEST_ACTIVE(s, irq, cm)) {
        return TRUE; /* level interrupt, already queued */
    }

    if (__vgic_queue_irq(s, vs, irq)) {
        VGIC_CLEAR_PENDING(s, irq, cm);

        if (!VGIC_TEST_TRIGGER(s, irq)) {
            VGIC_SET_ACTIVE(s, irq, cm);
        }

        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 检查给定 VCPU 是否存在挂起的中断
 *
 * @param[in] s  VGIC 虚拟中断控制器访客状态指针
 * @param[in] vs 目标 VCPU 的 VGIC 状态指针
 *
 * @return true 表示分发器已使能且有已使能的挂起中断、或仍有已
 *         占用的 LR；false 表示无挂起中断
 *
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static bool __vgic_vcpu_irq_pending(struct vgic_guest_state *s, struct vgic_vcpu_state *vs)
{
    uint32_t i, mask;

    if (!s->enabled) {
        return false;
    }

    DPRINTF("%s: VCPU=%s\n", __func__, vs->vcpu->name);

    mask = s->irq_pending[vs->vcpu->subid][0];
    mask &= s->irq_enabled[vs->vcpu->subid][0];

    if (mask) {
        return true;
    }

    for (i = 1; i < VGIC_MAX_NIRQ / 32; i++) {
        mask = s->irq_pending[vs->vcpu->subid][i];
        mask &= s->irq_enabled[vs->vcpu->subid][i];

        if (mask) {
            return true;
        }
    }

    return VGIC_HAVE_LR_USED(vs) ? true : false;
}

/**
 * @brief 将挂起的 VGIC 软件状态刷入 VGIC 硬件（针对给定 VCPU）
 *
 * @param[in]     s   VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs  目标 VCPU 的 VGIC 状态指针
 *
 * @details 按 0-31（SGI/PPI）和 32 以上的顺序处理已使能且挂起的
 *          中断；若 LR 不足导致溢出，则使能 underflow 中断。
 *          分发器未使能时直接返回。
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_flush_vcpu_hwstate(struct vgic_guest_state *s, struct vgic_vcpu_state *vs)
{
    bool     overflow = FALSE;
    uint32_t i, irq, mask;

    if (!s->enabled) {
        return;
    }

    DPRINTF("%s: VCPU=%s\n", __func__, vs->vcpu->name);

    mask = s->irq_pending[vs->vcpu->subid][0];
    mask &= s->irq_enabled[vs->vcpu->subid][0];

    if (mask) {
        for (irq = 0; irq < 16; irq++) {
            if (!(mask & (0x1 << irq))) {
                continue;
            }

            if (!__vgic_queue_sgi(s, vs, irq)) {
                overflow = TRUE;
                goto done;
            }
        }

        for (irq = 16; irq < 32; irq++) {
            if (!(mask & (0x1 << irq))) {
                continue;
            }

            if (!__vgic_queue_hw_irq(s, vs, irq)) {
                overflow = TRUE;
                goto done;
            }
        }
    }

    for (i = 1; i < VGIC_MAX_NIRQ / 32; i++) {
        mask = s->irq_pending[vs->vcpu->subid][i];
        mask &= s->irq_enabled[vs->vcpu->subid][i];

        if (!mask) {
            continue;
        }

        for (irq = 0; irq < 32; irq++) {
            if (!(mask & (0x1 << irq))) {
                continue;
            }

            if (!__vgic_queue_hw_irq(s, vs, i * 32 + irq)) {
                overflow = TRUE;
                goto done;
            }
        }
    }

done:

    if (overflow) {
        vgich.ops.enable_underflow();
    }
}

/**
 * @brief 将当前 VCPU 的 VGIC 软件状态与硬件状态同步
 *
 * @param[in]     s   VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs  目标 VCPU 的 VGIC 状态指针
 *
 * @details 读取 EISR/ELRSR 并回收空的 LR：对电平触发中断清除激活
 *          位，若电平仍为高且目标匹配则重新置挂起位；无已占用 LR
 *          时直接返回。
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_sync_vcpu_hwstate(struct vgic_guest_state *s, struct vgic_vcpu_state *vs)
{
    uint32_t          elrsr[2], eisr[2];
    struct vgic_lr    lrv = {.virtid = 0, .physid = 0, .prio = 0, .flags = 0};
    register uint32_t lr, irq, cm = (1 << vs->vcpu->subid);

    /* If no LR used then skip */
    if (!VGIC_HAVE_LR_USED(vs)) {
        return;
    }

    /* Useful debug prints */
    DPRINTF("%s: VCPU=%s LR_USED0=0x%08x LR_USED1=0x%08x\n", __func__, vs->vcpu->name, vs->lr_used[0], vs->lr_used[1]);

    /* Read EOI LR status registers */
    vgich.ops.read_eisr(&eisr[0], &eisr[1]);
    DPRINTF("%s: VCPU=%s EISR0=0x%08x EISR1=0x%08x\n", __func__, vs->vcpu->name, eisr[0], eisr[1]);

    /* Read empty LR status registers */
    vgich.ops.read_elrsr(&elrsr[0], &elrsr[1]);
    DPRINTF("%s: VCPU=%s ELRSR0=0x%08x ELRSR1=0x%08x\n", __func__, vs->vcpu->name, elrsr[0], elrsr[1]);

    /* Re-claim empty LR registers */
    elrsr[0] |= eisr[0];
    elrsr[1] |= eisr[1];
    elrsr[0] &= vs->lr_used[0];
    elrsr[1] &= vs->lr_used[1];

    for (lr = 0; lr < vgich.params.lr_cnt; lr++) {
        if (!VGIC_TEST_ELRSR(elrsr, lr)) {
            continue;
        }

        /* Read and clear the LR register */
        vgich.ops.get_lr(lr, &lrv, VGIC_MODEL_V2);
        vgich.ops.clear_lr(lr);

        /* Determine irq number */
        irq = lrv.virtid;
        DPRINTF("%s: VCPU=%s LR%d IRQ%d done\n", __func__, vs->vcpu->name, lr, irq);

        /* Should be a valid irq number */
        BUG_ON(irq >= VGIC_MAX_NIRQ);

        /* Mark level triggered interrupts as pending if
         * they are still raised.
         */
        if (!VGIC_TEST_TRIGGER(s, irq)) {
            /* Clear active bit */
            VGIC_CLEAR_ACTIVE(s, irq, cm);

            /* Update pending bit */
            if (VGIC_TEST_LEVEL(s, irq, cm) && (VGIC_TARGET(s, irq) & cm) != 0) {
                VGIC_SET_PENDING(s, irq, cm);
            } else {
                VGIC_CLEAR_PENDING(s, irq, cm);
            }
        }

        /* Mark this LR as free */
        VGIC_CLEAR_LR_USED(vs, lr);

        /* Map irq to unknown LR */
        VGIC_SET_LR_MAP(vs, irq, VGIC_LR_UNKNOWN);
    }
}

/**
 * @brief 先同步再刷新给定 VCPU 的 VGIC 软硬件状态
 *
 * @param[in]     s   VGIC 虚拟中断控制器访客状态指针
 * @param[in,out] vs  目标 VCPU 的 VGIC 状态指针
 *
 * @note 仅当给定 VCPU 为当前 VCPU 时调用
 * @note 必须在持有 VGIC 分发器锁的情况下调用
 */
static void __vgic_sync_and_flush_vcpu(struct vgic_guest_state *s, struct vgic_vcpu_state *vs)
{
    /* The VGIC HW state may have changed when the
     * VCPU was running hence, sync VGIC VCPU state.
     */
    __vgic_sync_vcpu_hwstate(s, vs);

    /* Flush VGIC state changes to VGIC HW for
     * reflecting latest changes while, the VCPU
     * was not running.
     */
    __vgic_flush_vcpu_hwstate(s, vs);
}

/**
 * @brief 根据挂起状态断言/撤销 VCPU 的外部中断
 *
 * @param[in] vcpu        VCPU 结构体指针
 * @param[in] irq_pending 是否存在挂起的中断
 */
static void vgic_vcpu_irq_update(vmm_vcpu_t *vcpu, bool irq_pending)
{
    if (irq_pending) {
        vmm_vcpu_irq_assert(vcpu, CPU_EXTERNAL_IRQ, 0x0);
    } else {
        vmm_vcpu_irq_deassert(vcpu, CPU_EXTERNAL_IRQ);
    }
}

/**
 * @brief 处理设备仿真框架断言/撤销的中断（核心公共流程）
 *
 * @param[in] s          VGIC 虚拟中断控制器访客状态指针
 * @param[in] irq        中断号
 * @param[in] cpu        中断来源/目标 CPU 编号（SGI 与 PPI 场景；
 *                       SPI 场景会被改写为路由到的目标 CPU）
 * @param[in] two_levels 是否一次性处理两个电平变化
 * @param[in] level0     第一个电平（TRUE 为拉高，FALSE 为拉低）
 * @param[in] level1     第二个电平（仅 two_levels 为 TRUE 时生效）
 *
 * @details 更新电平、挂起与路由状态后，对当前运行的 VCPU 执行同步
 *          与刷新，最后在锁外更新 VCPU 的中断断言状态。分发器未
 *          使能或 SPI 无目标 CPU 时直接返回。
 */
static void __vgic_irq_handle(struct vgic_guest_state *s, uint32_t irq, int cpu, bool two_levels, int level0, int level1)
{
    irq_flags_t             flags;
    bool                    irq_pending;
    int                     i, cm, target, level;
    struct vgic_vcpu_state *vs;

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    if (!s->enabled) {
        vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);
        return;
    }

    if (irq < 32) {
        /* In case of PPIs and SGIs */
        cm = target = (1 << cpu);
    } else {
        /* In case of SPIs */
        cm     = VGIC_ALL_CPU_MASK(s);
        target = VGIC_TARGET(s, irq);

        for (cpu = 0; cpu < VGIC_NUM_CPU(s); cpu++) {
            if (target & (1 << cpu)) {
                break;
            }
        }

        if (VGIC_NUM_CPU(s) <= cpu) {
            vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);
            return;
        }
    }

    /* Find out VCPU pointer */
    BUG_ON(cpu < 0);
    vs = &s->vstate[cpu];

    /* Check level changes */
    for (i = 0; i < ((two_levels) ? 2 : 1); i++) {
        level = (i == 0) ? level0 : level1;

        /* If level not changed then skip */
        if (level == VGIC_TEST_LEVEL(s, irq, cm)) {
            continue;
        }

        /* Debug print */
        DPRINTF("%s: irq=%d cpu=%d level=%d\n", __func__, irq, cpu, level);

        /* Update IRQ state */
        if (level) {
            VGIC_SET_LEVEL(s, irq, cm);
            VGIC_SET_PENDING(s, irq, target);
        } else {
            VGIC_CLEAR_LEVEL(s, irq, cm);
        }
    }

    /* Check for pending interrupts */
    irq_pending = __vgic_vcpu_irq_pending(s, vs);

    /* Sync & Flush VGIC state changes to VGIC HW */
    if (vmm_scheduler_current_vcpu() == vs->vcpu) {
        __vgic_sync_and_flush_vcpu(s, vs);
    }

    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    /* Update VCPU irqs */
    vgic_vcpu_irq_update(vs->vcpu, irq_pending);
}

/**
 * @brief 处理单次中断电平变化（irqchip handle 回调）
 *
 * @param[in] irq    中断号
 * @param[in] cpu    CPU 编号
 * @param[in] level  新的电平状态
 * @param[in] opaque 指向 VGIC 访客状态的指针（注册时传入）
 */
static void vgic_irq_handle(uint32_t irq, int cpu, int level, void *opaque)
{
    __vgic_irq_handle(opaque, irq, cpu, FALSE, level, 0);
}

/**
 * @brief 处理两次连续的中断电平变化（irqchip handle2 回调）
 *
 * @param[in] irq    中断号
 * @param[in] cpu    CPU 编号
 * @param[in] level0 第一个电平状态
 * @param[in] level1 第二个电平状态
 * @param[in] opaque 指向 VGIC 访客状态的指针（注册时传入）
 */
static void vgic_irq_handle2(uint32_t irq, int cpu, int level0, int level1, void *opaque)
{
    __vgic_irq_handle(opaque, irq, cpu, TRUE, level0, level1);
}

/**
 * @brief 处理仿真框架的 host 中断到 guest 中断的映射请求
 *
 * @param[in] irq      中断号
 * @param[in] host_irq 主机（物理）中断号
 * @param[in] opaque   指向 VGIC 访客状态的指针（注册时传入）
 *
 * @details 中断号超出范围时忽略；否则记录映射，供排队硬件中断时
 *          填入 LR 的物理中断号。
 */
void vgic_irq_map_host2guest(uint32_t irq, uint32_t host_irq, void *opaque)
{
    irq_flags_t              flags;
    struct vgic_guest_state *s = opaque;

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Skip invalid irq */
    if (VGIC_NUM_IRQ(s) <= irq) {
        goto done;
    }

    /* Update guest state */
    VGIC_SET_HOST_IRQ(s, irq, host_irq);

done:
    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);
}

/**
 * @brief 处理仿真框架的取消 host 到 guest 中断映射请求
 *
 * @param[in] irq    中断号
 * @param[in] opaque 指向 VGIC 访客状态的指针（注册时传入）
 *
 * @details 中断号超出范围时忽略；否则将映射的主机中断号重置为
 *          UINT_MAX（表示未映射）。
 */
void vgic_irq_unmap_host2guest(uint32_t irq, void *opaque)
{
    irq_flags_t              flags;
    struct vgic_guest_state *s = opaque;

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Skip invalid irq */
    if (VGIC_NUM_IRQ(s) <= irq) {
        goto done;
    }

    /* Update guest state */
    VGIC_SET_HOST_IRQ(s, irq, UINT_MAX);

done:
    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);
}

/**
 * @brief 处理 VGIC 硬件产生的维护中断
 *
 * @param[in] irq_no 维护中断号（未使用）
 * @param[in] dev    注册时传入的设备数据（未使用）
 *
 * @return 恒返回 VMM_IRQ_HANDLED
 *
 * @details 清除 underflow 后，同步并刷新当前 VCPU 的 VGIC 状态，
 *          再依据挂起情况更新 VCPU 中断。
 */
static vmm_irq_return_t vgic_maint_irq(int irq_no, void *dev)
{
    irq_flags_t              flags;
    bool                     irq_pending;
    struct vgic_guest_state *s;
    struct vgic_vcpu_state  *vs;
    vmm_vcpu_t              *vcpu = vmm_scheduler_current_vcpu();

    /* Clear underflow interrupt if enabled */
    if (vgich.ops.check_underflow()) {
        vgich.ops.disable_underflow();
    }

    /* We should not get this interrupt when not
     * running a VGIC enabled normal VCPU.
     */
    BUG_ON(!vcpu);
    BUG_ON(!vcpu->is_normal);
    BUG_ON(!arm_vgic_avail(vcpu));

    /* Get VGIC state pointers */
    s  = arm_vgic_private(vcpu);
    vs = &s->vstate[vcpu->subid];

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Sync & Flush VGIC state changes to VGIC HW */
    __vgic_sync_and_flush_vcpu(s, vs);

    /* Check for pending interrupts */
    irq_pending = __vgic_vcpu_irq_pending(s, vs);

    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    /* Update VCPU irqs */
    vgic_vcpu_irq_update(vs->vcpu, irq_pending);

    return VMM_IRQ_HANDLED;
}

/**
 * @brief 判断当前 VCPU 是否有中断挂起（VGIC 挂起回调）
 *
 * @param[in] vcpu_ptr 指向 VCPU 结构体的指针
 *
 * @return TRUE 表示有挂起中断；FALSE 表示无挂起中断
 */
static bool vgic_irq_pending(void *vcpu_ptr)
{
    irq_flags_t              flags;
    struct vgic_guest_state *s;
    struct vgic_vcpu_state  *vs;
    vmm_vcpu_t              *vcpu         = vcpu_ptr;
    bool                     intr_pending = FALSE;

    BUG_ON(!vcpu);

    s  = arm_vgic_private(vcpu);
    vs = &s->vstate[vcpu->subid];

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Sync & Flush VGIC state changes to VGIC HW */
    __vgic_sync_and_flush_vcpu(s, vs);

    /* Check for pending interrupts */
    intr_pending = __vgic_vcpu_irq_pending(s, vs);

    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    return intr_pending;
}

/**
 * @brief 保存当前 VCPU 的 VGIC 上下文（切换出时调用）
 *
 * @param[in] vcpu_ptr 指向 VCPU 结构体的指针
 *
 * @details 先同步 VGIC 软硬件状态，再保存 VCPU 的 VGIC 硬件寄存器。
 */
static void vgic_save_vcpu_context(void *vcpu_ptr)
{
    irq_flags_t              flags;
    struct vgic_guest_state *s;
    struct vgic_vcpu_state  *vs;
    vmm_vcpu_t              *vcpu = vcpu_ptr;

    BUG_ON(!vcpu);

    s  = arm_vgic_private(vcpu);
    vs = &s->vstate[vcpu->subid];

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* The VGIC HW state may have changed when the
     * VCPU was running hence, sync VGIC VCPU state.
     */
    __vgic_sync_vcpu_hwstate(s, vs);

    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    /* Save VGIC HW registers for VCPU */
    vgich.ops.save_state(&vs->hw, VGIC_MODEL_V2);
}

/**
 * @brief 恢复当前 VCPU 的 VGIC 上下文（切换入时调用）
 *
 * @param[in] vcpu_ptr 指向 VCPU 结构体的指针
 *
 * @details 先恢复 VCPU 的 VGIC 硬件寄存器，再将挂起的软件状态刷新
 *          到硬件。
 */
static void vgic_restore_vcpu_context(void *vcpu_ptr)
{
    irq_flags_t              flags;
    struct vgic_guest_state *s;
    struct vgic_vcpu_state  *vs;
    vmm_vcpu_t              *vcpu = vcpu_ptr;

    BUG_ON(!vcpu);

    s  = arm_vgic_private(vcpu);
    vs = &s->vstate[vcpu->subid];

    /* Restore VGIC HW registers for VCPU */
    vgich.ops.restore_state(&vs->hw, VGIC_MODEL_V2);

    /* Lock VGIC distributor state */
    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Flush VGIC state changes to VGIC HW for
     * reflecting latest changes while, the VCPU
     * was not running.
     */
    __vgic_flush_vcpu_hwstate(s, vs);

    /* Unlock VGIC distributor state */
    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);
}

/**
 * @brief 按字节读取 VGIC 分发器寄存器（内部实现）
 *
 * @param[in]     s      VGIC 虚拟中断控制器访客状态指针
 * @param[in]     cpu    发起访问的 CPU 编号
 * @param[in]     offset 分发器寄存器字节偏移
 * @param[out]    dst    存放读出字节的缓冲区
 *
 * @return VMM_OK 表示偏移被识别并完成读取；VMM_ERR_FAIL 表示参数
 *         无效或偏移未实现
 *
 * @note 调用者必须持有 VGIC 分发器锁（由 vgic_dist_read 保证）
 */
static int __vgic_dist_readb(struct vgic_guest_state *s, int cpu, uint32_t offset, uint8_t *dst)
{
    uint32_t done = 0, i, irq, mask;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    done = 1;

    switch (offset >> 8) {
        case 0x0:           /* Control */
            switch (offset - (offset & 0x3)) {
                case 0x000: /* Distributor control */
                    if (offset == 0x000) {
                        *dst = s->enabled;
                    } else {
                        *dst = 0x0;
                    }

                    break;

                case 0x004: /* Controller type */
                    if (offset == 0x004) {
                        *dst = (VGIC_NUM_CPU(s) - 1) << 5;
                        *dst |= (VGIC_NUM_IRQ(s) / 32) - 1;
                    } else {
                        *dst = 0x0;
                    }

                    break;

                default:
                    done = 0;
                    break;
            };

            break;

        case 0x1: /* Enable */
            irq = (offset & 0x7F) * 8;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= VGIC_TEST_ENABLED(s, irq + i, (1 << cpu)) ? (1 << i) : 0x0;
            }

            break;

        case 0x2: /* Pending */
            irq = (offset & 0x7F) * 8;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            mask = (irq < 32) ? (1 << cpu) : VGIC_ALL_CPU_MASK(s);
            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= VGIC_TEST_PENDING(s, irq + i, mask) ? (1 << i) : 0x0;
            }

            break;

        case 0x3: /* Active */
            irq = (offset & 0x7F) * 8;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            mask = (irq < 32) ? (1 << cpu) : VGIC_ALL_CPU_MASK(s);
            *dst = 0;

            for (i = 0; i < 8; i++) {
                *dst |= VGIC_TEST_ACTIVE(s, irq + i, mask) ? (1 << i) : 0x0;
            }

            break;

        case 0x4: /* Priority */
            irq = offset - 0x400;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = VGIC_GET_PRIORITY(s, irq, cpu) << 4;
            break;

        case 0x8: /* CPU targets */
            irq = offset - 0x800;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                *dst = 1 << cpu;
            } else {
                *dst = VGIC_TARGET(s, irq);
            }

            break;

        case 0xC: /* Configuration */
            irq = (offset - 0xC00) * 4;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            *dst = 0;

            for (i = 0; i < 4; i++) {
                if (VGIC_TEST_MODEL(s, irq + i)) {
                    *dst |= (1 << (i * 2));
                }

                if (VGIC_TEST_RAW_TRIGGER(s, irq + i)) {
                    *dst |= (2 << (i * 2));
                }
            }

            break;

        case 0xF:
            if (0xFE0 <= offset) {
                if (offset & 0x3) {
                    *dst = 0;
                } else {
                    *dst = s->id[(offset - 0xFE0) >> 2];
                }
            } else {
                done = 0;
            }

            break;

        default:
            done = 0;
            break;
    };

    return (done) ? VMM_OK : VMM_ERR_FAIL;
}

/**
 * @brief 按字节写入 VGIC 分发器寄存器（内部实现）
 *
 * @param[in] s      VGIC 虚拟中断控制器访客状态指针
 * @param[in] cpu    发起访问的 CPU 编号
 * @param[in] offset 分发器寄存器字节偏移
 * @param[in] src    待写入的字节值
 *
 * @return VMM_OK 表示偏移被识别并完成写入；VMM_ERR_FAIL 表示参数
 *         无效或偏移未实现
 *
 * @note 调用者必须持有 VGIC 分发器锁（由 vgic_dist_write 保证）
 */
static int __vgic_dist_writeb(struct vgic_guest_state *s, int cpu, uint32_t offset, uint8_t src)
{
    uint32_t done = 0, i, irq, mask, cm;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    done = 1;

    switch (offset >> 8) {
        case 0x0:           /* Control */
            switch (offset - (offset & 0x3)) {
                case 0x000: /* Distributor control */
                    if (offset == 0x000) {
                        s->enabled = src & 0x1;
                    }

                    break;

                case 0x004: /* Controller type */
                    /* Ignored. */
                    break;

                default:
                    done = 0;
                    break;
            };

            break;

        case 0x1: /* Enable */
            irq = (offset & 0x7F) * 8;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (!(offset & 0x80)) { /* Set-enableX */
                if (irq < 16) {
                    src = 0xFF;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    mask = ((irq + i) < 32) ? (1 << cpu) : VGIC_TARGET(s, (irq + i));
                    cm   = ((irq + i) < 32) ? (1 << cpu) : VGIC_ALL_CPU_MASK(s);
                    VGIC_SET_ENABLED(s, irq + i, cm);

                    if (cm == VGIC_ALL_CPU_MASK(s)) {
                        vmm_device_emulate_notify_irq_enabled(s->guest, irq + i, -1);
                    } else {
                        vmm_device_emulate_notify_irq_enabled(s->guest, irq + i, cpu);
                    }

                    /* If a raised level triggered IRQ enabled
                     * then mark is as pending.
                     */
                    if (VGIC_TEST_LEVEL(s, (irq + i), mask) && !VGIC_TEST_TRIGGER(s, (irq + i))) {
                        VGIC_SET_PENDING(s, (irq + i), mask);
                    }
                }
            } else { /* Clear-enableX */
                if (irq < 16) {
                    src = 0x00;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    cm = ((irq + i) < 32) ? (1 << cpu) : VGIC_ALL_CPU_MASK(s);
                    VGIC_CLEAR_ENABLED(s, irq + i, cm);

                    if (cm == VGIC_ALL_CPU_MASK(s)) {
                        vmm_device_emulate_notify_irq_disabled(s->guest, irq + i, -1);
                    } else {
                        vmm_device_emulate_notify_irq_disabled(s->guest, irq + i, cpu);
                    }
                }
            }

            break;

        case 0x2: /* Pending */
            irq = (offset & 0x7F) * 8;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (!(offset & 0x80)) { /* Set-pendingX */
                if (irq < 16) {
                    src = 0x00;
                }

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    mask = VGIC_TARGET(s, irq + i);
                    VGIC_SET_PENDING(s, irq + i, mask);
                }
            } else { /* Clear-pendingX */
                /* ??? This currently clears the pending bit for
                 * all CPUs, even for per-CPU interrupts.  It's
                 * unclear whether this is the corect behavior.
                 */
                mask = VGIC_ALL_CPU_MASK(s);

                for (i = 0; i < 8; i++) {
                    if (!(src & (1 << i))) {
                        continue;
                    }

                    VGIC_CLEAR_PENDING(s, irq + i, mask);
                }
            }

            break;

        case 0x3: /* Active */
            /* Ignore. */
            break;

        case 0x4: /* Priority */
            irq = offset - 0x400;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                s->priority1[irq][cpu] = src >> 4;
            } else {
                s->priority2[irq - 32] = src >> 4;
            }

            break;

        case 0x8: /* CPU targets */
            irq = offset - 0x800;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 16) {
                src = 0x0;
            } else if (irq < 32) {
                src = VGIC_ALL_CPU_MASK(s);
            }

            s->irq_target[irq] = src & VGIC_ALL_CPU_MASK(s);
            break;

        case 0xC: /* Configuration */
            irq = (offset - 0xC00) * 4;

            if (VGIC_NUM_IRQ(s) <= irq) {
                done = 0;
                break;
            }

            if (irq < 32) {
                src |= 0xAA;
            }

            for (i = 0; i < 4; i++) {
                if (src & (1 << (i * 2))) {
                    VGIC_SET_MODEL(s, irq + i);
                } else {
                    VGIC_CLEAR_MODEL(s, irq + i);
                }

                if (src & (2 << (i * 2))) {
                    VGIC_SET_TRIGGER(s, irq + i);
                } else {
                    VGIC_CLEAR_TRIGGER(s, irq + i);
                }
            }

            break;

        default:
            done = 0;
            break;
    };

    return (done) ? VMM_OK : VMM_ERR_FAIL;
}

/**
 * @brief 以 32 位字读取 VGIC 分发器寄存器
 *
 * @param[in]     s      VGIC 虚拟中断控制器访客状态指针
 * @param[in]     cpu    发起访问的 CPU 编号
 * @param[in]     offset 分发器寄存器字节偏移
 * @param[out]    dst    存放读出值的指针
 *
 * @return VMM_ERR_FAIL 表示 s 或 dst 为空；其余情况恒返回 VMM_OK
 *
 * @details 逐字节调用 __vgic_dist_readb() 组装 32 位值；字节读取
 *          失败时提前停止但错误码不向上返回。
 */
static int vgic_dist_read(struct vgic_guest_state *s, int cpu, uint32_t offset, uint32_t *dst)
{
    int         rc = VMM_OK, i;
    irq_flags_t flags;
    uint8_t     val;

    if (!s || !dst) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    *dst = 0;

    for (i = 0; i < 4; i++) {
        if ((rc = __vgic_dist_readb(s, cpu, offset + i, &val))) {
            break;
        }

        *dst |= val << (i * 8);
    }

    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    return VMM_OK;
}

/**
 * @brief 以 32 位字写入 VGIC 分发器寄存器
 *
 * @param[in] s        VGIC 虚拟中断控制器访客状态指针
 * @param[in] cpu      发起访问的 CPU 编号
 * @param[in] offset   分发器寄存器字节偏移
 * @param[in] src_mask 字节写掩码（按位取反后决定哪些字节被写入）
 * @param[in] src      待写入的 32 位值（偏移 0xF00 时为 SGI 触发值）
 *
 * @return VMM_OK 表示全部写入成功；VMM_ERR_FAIL 表示 s 为空；
 *         其他非零值为最后一次字节写入返回的错误码
 *
 * @details 偏移 0xF00 为软件中断触发寄存器：解析中断号与目标 CPU
 *          掩码后置挂起并记录 SGI 源；其余偏移逐字节调用
 *          __vgic_dist_writeb()。写入后同步刷新 VGIC 状态并更新
 *          各 VCPU 的中断断言。
 */
static int vgic_dist_write(struct vgic_guest_state *s, int cpu, uint32_t offset, uint32_t src_mask, uint32_t src)
{
    int                     rc = VMM_OK;
    uint32_t                i, irq, sgi_mask, update_mask = 0;
    irq_flags_t             flags;
    struct vgic_vcpu_state *vs;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    vs = &s->vstate[cpu];

    if (offset == 0xF00) {
        /* Software Interrupt */
        irq = src & 0x3FF;

        switch ((src >> 24) & 3) {
            case 0:
                sgi_mask = (src >> 16) & VGIC_ALL_CPU_MASK(s);
                break;

            case 1:
                sgi_mask = VGIC_ALL_CPU_MASK(s) ^ (1 << cpu);
                break;

            case 2:
                sgi_mask = 1 << cpu;
                break;

            default:
                sgi_mask = VGIC_ALL_CPU_MASK(s);
                break;
        };

        VGIC_SET_PENDING(s, irq, sgi_mask);

        for (i = 0; (irq < 16) && (i < VGIC_NUM_CPU(s)); i++) {
            if (!(sgi_mask & (1 << i))) {
                continue;
            }

            if (s->vstate[i].vcpu->subid == vs->vcpu->subid) {
                continue;
            }

            s->sgi_source[i][irq] |= (1 << cpu);
            DPRINTF("%s: VCPU=%s IRQ%d SRC_ID=0x%d pending\n", __func__, s->vstate[i].vcpu->name, irq, cpu);
        }
    } else {
        sgi_mask = 0x0;
        src_mask = ~src_mask;

        for (i = 0; i < 4; i++) {
            if (src_mask & 0xFF) {
                if ((rc = __vgic_dist_writeb(s, cpu, offset + i, src & 0xFF))) {
                    break;
                }
            }

            src_mask = src_mask >> 8;
            src      = src >> 8;
        }
    }

    /* Sync & Flush VGIC state changes to VGIC HW */
    __vgic_sync_and_flush_vcpu(s, vs);

    /* Check for pending interrupts */
    for (i = 0; i < VGIC_NUM_CPU(s); i++) {
        if (__vgic_vcpu_irq_pending(s, &s->vstate[i])) {
            update_mask |= (1U << i);
        }
    }

    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    /* Update VCPU irqs */
    for (i = 0; i < VGIC_NUM_CPU(s); i++) {
        vgic_vcpu_irq_update(s->vstate[i].vcpu, (update_mask & (1U << i)) ? TRUE : FALSE);
    }

    return rc;
}

/**
 * @brief 由当前 VCPU 读取 VGIC 分发器寄存器（4 字节对齐）
 *
 * @param[in]  s      VGIC 虚拟中断控制器访客状态指针
 * @param[in]  offset 分发器寄存器字节偏移
 * @param[out] dst    存放读出值的指针
 *
 * @return VMM_OK 表示读取成功；VMM_ERR_FAIL 表示当前 VCPU 无效或
 *         不属于该访客，其余为 vgic_dist_read() 的返回值
 */
static int vgic_dist_reg_read(struct vgic_guest_state *s, uint32_t offset, uint32_t *dst)
{
    vmm_vcpu_t *vcpu;

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    return vgic_dist_read(s, vcpu->subid, offset & 0xFFC, dst);
}

/**
 * @brief 由当前 VCPU 写入 VGIC 分发器寄存器（4 字节对齐）
 *
 * @param[in] s       VGIC 虚拟中断控制器访客状态指针
 * @param[in] offset  分发器寄存器字节偏移
 * @param[in] regmask 字节写掩码
 * @param[in] regval  待写入的 32 位值
 *
 * @return VMM_ERR_FAIL 表示当前 VCPU 无效或不属于该访客，其余为
 *         vgic_dist_write() 的返回值
 */
static int vgic_dist_reg_write(struct vgic_guest_state *s, uint32_t offset, uint32_t regmask, uint32_t regval)
{
    vmm_vcpu_t *vcpu;

    vcpu = vmm_scheduler_current_vcpu();

    if (!vcpu || !vcpu->guest) {
        return VMM_ERR_FAIL;
    }

    if (s->guest->id != vcpu->guest->id) {
        return VMM_ERR_FAIL;
    }

    return vgic_dist_write(s, vcpu->subid, offset & 0xFFC, regmask, regval);
}

/**
 * @brief 分发器仿真设备的 8 位读回调
 *
 * @param[in]  edev   仿真设备结构体指针
 * @param[in]  offset 分发器寄存器字节偏移
 * @param[out] dst    存放读出字节的指针
 *
 * @return 读取成功返回 VMM_OK，否则返回底层错误码
 */
static int vgic_dist_emulator_read8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = vgic_dist_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFF;
    }

    return rc;
}

/**
 * @brief 分发器仿真设备的 16 位读回调
 *
 * @param[in]  edev   仿真设备结构体指针
 * @param[in]  offset 分发器寄存器字节偏移
 * @param[out] dst    存放读出半字的指针
 *
 * @return 读取成功返回 VMM_OK，否则返回底层错误码
 */
static int vgic_dist_emulator_read16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t *dst)
{
    int      rc;
    uint32_t regval = 0x0;

    rc              = vgic_dist_reg_read(edev->private, offset, &regval);

    if (!rc) {
        *dst = regval & 0xFFFF;
    }

    return rc;
}

/**
 * @brief 分发器仿真设备的 32 位读回调
 *
 * @param[in]  edev   仿真设备结构体指针
 * @param[in]  offset 分发器寄存器字节偏移
 * @param[out] dst    存放读出字的指针
 *
 * @return 透传 vgic_dist_reg_read() 的返回值
 */
static int vgic_dist_emulator_read32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t *dst)
{
    return vgic_dist_reg_read(edev->private, offset, dst);
}

/**
 * @brief 分发器仿真设备的 8 位写回调
 *
 * @param[in] edev   仿真设备结构体指针
 * @param[in] offset 分发器寄存器字节偏移
 * @param[in] src    待写入的字节值
 *
 * @return 透传 vgic_dist_reg_write() 的返回值
 */
static int vgic_dist_emulator_write8(vmm_emulate_device_t *edev, physical_addr_t offset, uint8_t src)
{
    return vgic_dist_reg_write(edev->private, offset, 0xFFFFFF00, src);
}

/**
 * @brief 分发器仿真设备的 16 位写回调
 *
 * @param[in] edev   仿真设备结构体指针
 * @param[in] offset 分发器寄存器字节偏移
 * @param[in] src    待写入的半字值
 *
 * @return 透传 vgic_dist_reg_write() 的返回值
 */
static int vgic_dist_emulator_write16(vmm_emulate_device_t *edev, physical_addr_t offset, uint16_t src)
{
    return vgic_dist_reg_write(edev->private, offset, 0xFFFF0000, src);
}

/**
 * @brief 分发器仿真设备的 32 位写回调
 *
 * @param[in] edev   仿真设备结构体指针
 * @param[in] offset 分发器寄存器字节偏移
 * @param[in] src    待写入的字值
 *
 * @return 透传 vgic_dist_reg_write() 的返回值
 */
static int vgic_dist_emulator_write32(vmm_emulate_device_t *edev, physical_addr_t offset, uint32_t src)
{
    return vgic_dist_reg_write(edev->private, offset, 0x00000000, src);
}

/**
 * @brief 复位分发器仿真设备（重置整个 VGIC 状态）
 *
 * @param[in] edev 仿真设备结构体指针
 *
 * @return 恒返回 VMM_OK
 *
 * @details 复位各 VCPU 的硬件状态与 LR 占用，清除 SGI 源、使能、
 *          挂起、激活、配置与触发类型；0-15 号 SGI 恢复为默认使能
 *          且边沿触发；最后禁用访客分发器接口。中断电平保持不变，
 *          以免丢失已拉高的电平。
 */
static int vgic_dist_emulator_reset(vmm_emulate_device_t *edev)
{
    uint32_t                 i, j;
    irq_flags_t              flags;
    struct vgic_guest_state *s = edev->private;

    DPRINTF("%s: guest=%s\n", __func__, s->guest->name);

    vmm_spin_lock_irq_save_lite(&s->dist_lock, flags);

    /* Reset context for all VCPUs
     *
     * 1. Force VMCR to zero. This will restore the
     * binary points to reset values.
     * 2. Deactivate host/HW interrupts for pending LRs.
     */
    for (i = 0; i < VGIC_NUM_CPU(s); i++) {
        vgich.ops.reset_state(&s->vstate[i].hw, VGIC_MODEL_V2);
        s->vstate[i].lr_used_count = 0x0;

        for (j = 0; j < ((vgich.params.lr_cnt + 31) / 32); j++) {
            s->vstate[i].lr_used[j] = 0x0;
        }

        for (j = 0; j < VGIC_NUM_IRQ(s); j++) {
            VGIC_SET_LR_MAP(&s->vstate[i], j, VGIC_LR_UNKNOWN);
        }
    }

    /* Clear SGI sources */
    for (i = 0; i < VGIC_NUM_CPU(s); i++) {
        for (j = 0; j < 16; j++) {
            s->sgi_source[i][j] = 0x0;
        }
    }

    /* We should not reset level as guest IRQ might
     * have been raised already.
     */
    for (i = 0; i < VGIC_NUM_IRQ(s); i++) {
        VGIC_CLEAR_ENABLED(s, i, VGIC_ALL_CPU_MASK(s));
        vmm_device_emulate_notify_irq_disabled(s->guest, i, -1);
        VGIC_CLEAR_PENDING(s, i, VGIC_ALL_CPU_MASK(s));
        VGIC_CLEAR_ACTIVE(s, i, VGIC_ALL_CPU_MASK(s));
        VGIC_CLEAR_MODEL(s, i);
        VGIC_CLEAR_TRIGGER(s, i);
    }

    /* Reset software generated interrupts */
    for (i = 0; i < 16; i++) {
        VGIC_SET_ENABLED(s, i, VGIC_ALL_CPU_MASK(s));
        vmm_device_emulate_notify_irq_enabled(s->guest, i, -1);
        VGIC_SET_TRIGGER(s, i);
    }

    /* Disable guest dist interface */
    s->enabled = 0;

    vmm_spin_unlock_irq_restore_lite(&s->dist_lock, flags);

    return VMM_OK;
}

static struct vmm_device_emulation_irqchip vgic_irqchip = {
    .name             = "VGIC",
    .handle           = vgic_irq_handle,
    .handle2          = vgic_irq_handle2,
    .map_host2guest   = vgic_irq_map_host2guest,
    .unmap_host2guest = vgic_irq_unmap_host2guest,
};

/**
 * @brief 分配并初始化 VGIC 访客状态
 *
 * @param[in] name       名称（当前未使用）
 * @param[in] guest      所属访客结构体指针
 * @param[in] num_cpu    虚拟 CPU 数量
 * @param[in] num_irq    虚拟中断数量
 * @param[in] parent_irq 父中断号（GIC 虚拟 CPU 接口对应的中断）
 *
 * @return 成功返回 VGIC 访客状态指针；内存分配失败返回 NULL
 *
 * @details 初始化寄存器 ID、断开主机中断映射、绑定各 VCPU 状态、
 *          为每个中断注册 VGIC irqchip，并为访客内所有 VCPU 安装
 *          VGIC 保存/恢复与挂起检查钩子。
 */
static struct vgic_guest_state *vgic_state_alloc(const char *name, struct vmm_guest *guest, uint32_t num_cpu, uint32_t num_irq, uint32_t parent_irq)
{
    uint32_t                 i;
    vmm_vcpu_t              *vcpu;
    struct vgic_guest_state *s = NULL;

    /* Alloc VGIC state */
    s                          = vmm_zalloc(sizeof(struct vgic_guest_state));

    if (!s) {
        return NULL;
    }

    s->guest   = guest;

    s->num_cpu = num_cpu;
    s->num_irq = num_irq;
    s->id[0]   = 0x90 /* id0 */;
    s->id[1]   = 0x13 /* id1 */;
    s->id[2]   = 0x04 /* id2 */;
    s->id[3]   = 0x00 /* id3 */;
    s->id[4]   = 0x0d /* id4 */;
    s->id[5]   = 0xf0 /* id5 */;
    s->id[6]   = 0x05 /* id6 */;
    s->id[7]   = 0xb1 /* id7 */;

    for (i = 0; i < VGIC_NUM_IRQ(s); i++) {
        VGIC_SET_HOST_IRQ(s, i, UINT_MAX);
    }

    for (i = 0; i < VGIC_NUM_CPU(s); i++) {
        s->vstate[i].vcpu       = vmm_manager_guest_vcpu(guest, i);
        s->vstate[i].parent_irq = parent_irq;
    }

    INIT_SPIN_LOCK(&s->dist_lock);

    /* Register guest irqchip */
    for (i = 0; i < VGIC_NUM_IRQ(s); i++) {
        vmm_device_emulate_register_irqchip(guest, i, &vgic_irqchip, s);
    }

    /* Setup save/restore hooks */
    list_for_each_entry(vcpu, &guest->vcpu_list, head)
    {
        arm_vgic_setup(vcpu, vgic_save_vcpu_context, vgic_restore_vcpu_context, vgic_irq_pending, s);
    }

    return s;
}

/**
 * @brief 释放 VGIC 访客状态
 *
 * @param[in] s VGIC 虚拟中断控制器访客状态指针
 *
 * @return VMM_OK 表示释放成功；VMM_ERR_FAIL 表示 s 为空
 *
 * @details 先清理各 VCPU 的保存/恢复钩子并注销 irqchip，再释放
 *          状态内存。
 */
static int vgic_state_free(struct vgic_guest_state *s)
{
    uint32_t    i;
    vmm_vcpu_t *vcpu;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    /* Cleanup save/restore hooks */
    list_for_each_entry(vcpu, &s->guest->vcpu_list, head)
    {
        arm_vgic_cleanup(vcpu);
    }

    /* Unregister guest irqchip */
    for (i = 0; i < s->num_irq; i++) {
        vmm_device_emulate_unregister_irqchip(s->guest, i, &vgic_irqchip, s);
    }

    /* Free VGIC state */
    vmm_free(s);

    return VMM_OK;
}

/**
 * @brief 分发器仿真设备的探测与初始化回调
 *
 * @param[in]     guest 访客结构体指针
 * @param[in,out] edev  仿真设备结构体指针（成功后填入私有状态）
 * @param[in]     eid   设备树匹配节点 ID（未使用）
 *
 * @return VMM_OK 表示探测成功；VMM_ERR_NODEV 表示硬件 VGIC 不可用
 *         或不支持仿真 GICv2/VCPU 数超限；VMM_ERR_NOMEM 表示状态
 *         分配失败；其他值为设备树读取错误码
 */
static int vgic_dist_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    int                      rc;
    uint32_t                 parent_irq, num_irq;
    struct vgic_guest_state *s;

    if (!vgich.avail) {
        return VMM_ERR_NODEV;
    }

    if (!vgich.params.can_emulate_gic_v2) {
        return VMM_ERR_NODEV;
    }

    if (guest->vcpu_count > VGIC_MAX_NCPU) {
        return VMM_ERR_NODEV;
    }

    rc = vmm_device_tree_read_u32(edev->node, "parent_irq", &parent_irq);

    if (rc) {
        return rc;
    }

    if (vmm_device_tree_read_u32(edev->node, "num_irq", &num_irq)) {
        num_irq = VGIC_MAX_NIRQ;
    }

    if (num_irq > VGIC_MAX_NIRQ) {
        num_irq = VGIC_MAX_NIRQ;
    }

    s = vgic_state_alloc(edev->node->name, guest, guest->vcpu_count, num_irq, parent_irq);

    if (!s) {
        return VMM_ERR_NOMEM;
    }

    edev->private = s;

    return VMM_OK;
}

/**
 * @brief 分发器仿真设备的移除回调
 *
 * @param[in,out] edev 仿真设备结构体指针
 *
 * @return VMM_OK 表示移除成功；VMM_ERR_FAIL 表示私有状态为空
 */
static int vgic_dist_emulator_remove(vmm_emulate_device_t *edev)
{
    struct vgic_guest_state *s = edev->private;

    if (!s) {
        return VMM_ERR_FAIL;
    }

    vgic_state_free(s);
    edev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid vgic_dist_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "arm,vgic,dist",
     },
    {/* end of list */                  },
};

static vmm_emulator_t vgic_dist_emulator = {
    .name        = "vgic-dist",
    .match_table = vgic_dist_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = vgic_dist_emulator_probe,
    .remove      = vgic_dist_emulator_remove,
    .reset       = vgic_dist_emulator_reset,
    .read8       = vgic_dist_emulator_read8,
    .write8      = vgic_dist_emulator_write8,
    .read16      = vgic_dist_emulator_read16,
    .write16     = vgic_dist_emulator_write16,
    .read32      = vgic_dist_emulator_read32,
    .write32     = vgic_dist_emulator_write32,
};

/**
 * @brief CPU 接口仿真设备的复位回调
 *
 * @param[in] edev 仿真设备结构体指针（未使用）
 *
 * @return 恒返回 VMM_OK（复位工作已由分发器设备统一完成）
 */
static int vgic_cpu_emulator_reset(vmm_emulate_device_t *edev)
{
    /* Nothing to do here. */
    return VMM_OK;
}

/**
 * @brief CPU 接口仿真设备的探测与初始化回调
 *
 * @param[in]     guest 访客结构体指针
 * @param[in,out] edev  仿真设备结构体指针
 * @param[in]     eid   设备树匹配节点 ID（未使用）
 *
 * @return VMM_OK 表示已将 CPU 接口区域重定向到真实硬件 VGIC 的
 *         VCPU 接口物理地址；VMM_ERR_NODEV 表示硬件 VGIC 不可用、
 *         不支持仿真 GICv2、VCPU 数超限或区域非真实映射；其他值
 *         为地址空间覆写操作的返回错误码
 */
static int vgic_cpu_emulator_probe(struct vmm_guest *guest, vmm_emulate_device_t *edev, const struct vmm_device_tree_nodeid *eid)
{
    if (!vgich.avail) {
        return VMM_ERR_NODEV;
    }

    if (!vgich.params.can_emulate_gic_v2) {
        return VMM_ERR_NODEV;
    }

    if (guest->vcpu_count > VGIC_MAX_NCPU) {
        return VMM_ERR_NODEV;
    }

    if (!(edev->reg->flags & VMM_REGION_REAL)) {
        return VMM_ERR_NODEV;
    }

    return vmm_guest_overwrite_real_device_mapping(guest, edev->reg, VMM_REGION_GPHYS_START(edev->reg), vgich.params.vcpu_pa);
}

/**
 * @brief CPU 接口仿真设备的移除回调
 *
 * @param[in] edev 仿真设备结构体指针（未使用）
 *
 * @return 恒返回 VMM_OK（无需清理的私有状态）
 */
static int vgic_cpu_emulator_remove(vmm_emulate_device_t *edev)
{
    /* Nothing to do here. */
    return VMM_OK;
}

static struct vmm_device_tree_nodeid vgic_cpu_emuid_table[] = {
    {
     .type       = "pic",
     .compatible = "arm,vgic,cpu",
     },
    {/* end of list */                  },
};

static vmm_emulator_t vgic_cpu_emulator = {
    .name        = "vgic-cpu",
    .match_table = vgic_cpu_emuid_table,
    .endian      = VMM_DEVICE_EMULATE_LITTLE_ENDIAN,
    .probe       = vgic_cpu_emulator_probe,
    .remove      = vgic_cpu_emulator_remove,
    .reset       = vgic_cpu_emulator_reset,
};

/**
 * @brief 在每个在线 CPU 上启用 VGIC 维护中断（IPI 回调）
 *
 * @param[in] arg0 维护中断号（以 void 指针携带的 uint32_t）
 * @param[in] arg1 维护中断处理函数指针（vgic_maint_irq）
 * @param[in] arg3 附加参数（未使用）
 */
static void vgic_enable_maint_irq(void *arg0, void *arg1, void *arg3)
{
    int      rc;
    uint32_t maint_irq = (uint32_t)(uint64_t)arg0;

    rc                 = vmm_host_irq_register(maint_irq, "VGIC", arg1, NULL);

    if (rc) {
        vmm_printf("%s: cpu=%d maint_irq=%d failed (error %d)\n", __func__, vmm_smp_processor_id(), maint_irq, rc);
    }
}

/**
 * @brief VGIC 仿真模块初始化入口
 *
 * @return VMM_OK 表示初始化成功（或未找到 GIC 节点而视为不可用）；
 *         其他值为探测或注册仿真设备失败的错误码
 *
 * @details 依次探测 GICv2/GICv3 虚拟化扩展能力，注册分发器与 CPU
 *          接口两个仿真设备，并在各在线 CPU 上启用维护中断。任一步
 *          失败时按相反顺序回滚。
 */
static int __init vgic_emulator_init(void)
{
    int rc;

    vgich.avail = FALSE;

    rc          = vgic_v2_probe(&vgich.ops, &vgich.params);

    if (rc == VMM_ERR_NODEV) {
        rc = vgic_v3_probe(&vgich.ops, &vgich.params);

        if (rc == VMM_ERR_NODEV) {
            vmm_printf("vgic: GIC node not found\n");
            rc = VMM_OK;
            goto fail;
        } else if (rc != VMM_OK) {
            vmm_printf("vgic: vgic_v3_probe() return error %d\n", rc);
            goto fail;
        }
    } else if (rc != VMM_OK) {
        vmm_printf("vgic: vgic_v2_probe() return error %d\n", rc);
        goto fail;
    }

    rc = vmm_device_emulate_register_emulator(&vgic_dist_emulator);

    if (rc) {
        goto fail_unprobe;
    }

    rc = vmm_device_emulate_register_emulator(&vgic_cpu_emulator);

    if (rc) {
        goto fail_unreg_dist;
    }

    vmm_smp_ipi_async_call(cpu_online_mask, vgic_enable_maint_irq, (void *)(uint64_t)vgich.params.maint_irq, vgic_maint_irq, NULL);

    vmm_printf("vgic: emulator available\n");

    vgich.avail = TRUE;

    return VMM_OK;

fail_unreg_dist:
    vmm_device_emulate_unregister_emulator(&vgic_dist_emulator);
fail_unprobe:
    vgic_v2_remove(&vgich.ops, &vgich.params);
fail:
    vmm_printf("vgic: emulator not available\n");
    return rc;
}

/**
 * @brief 在每个在线 CPU 上禁用 VGIC 维护中断（IPI 回调）
 *
 * @param[in] arg0 维护中断号（以 void 指针携带的 uint32_t）
 * @param[in] arg1 附加参数（未使用）
 * @param[in] arg3 附加参数（未使用）
 */
static void vgic_disable_maint_irq(void *arg0, void *arg1, void *arg3)
{
    int      rc;
    uint32_t maint_irq = (uint32_t)(uint64_t)arg0;

    rc                 = vmm_host_irq_unregister(maint_irq, NULL);

    if (rc) {
        vmm_printf("%s: cpu=%d maint_irq=%d failed (error %d)\n", __func__, vmm_smp_processor_id(), maint_irq, rc);
    }
}

/**
 * @brief VGIC 仿真模块退出入口
 *
 * @details 在各在线 CPU 上禁用维护中断，注销 CPU 接口与分发器仿真
 *          设备，最后移除 GICv2 驱动。模块未处于可用状态时仅打印
 *          提示并返回。
 */
static void __exit vgic_emulator_exit(void)
{
    if (!vgich.avail) {
        vmm_printf("%s: GIC node not found\n", __func__);
        return;
    }

    vmm_smp_ipi_async_call(cpu_online_mask, vgic_disable_maint_irq, (void *)(uint64_t)vgich.params.maint_irq, NULL, NULL);

    vmm_device_emulate_unregister_emulator(&vgic_cpu_emulator);

    vmm_device_emulate_unregister_emulator(&vgic_dist_emulator);

    vgic_v2_remove(&vgich.ops, &vgich.params);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
