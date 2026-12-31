/**
 * @file emulators/include/emu/lapic.h
 * @brief 中文简要说明
 */
/*
 *  APIC support - internal interfaces
 *
 *  Copyright (c) 2004-2005 Fabrice Bellard
 *  Copyright (c) 2011      Jan Kiszka, Siemens AG
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see <http://www.gnu.org/licenses/>
 */

/**
 * @file           lapic.h
 * @brief          本地 APIC（LAPIC）模拟的内部接口与寄存器常量
 * @details        定义 LAPIC 本地向量表项、投递模式、目的/触发模式等编码，
 *                 以及每 vCPU 一份的 apic_state 状态结构，供 lapic.c 与
 *                 平台中断控制器代码共用。
 * @author         Fabrice Bellard、Jan Kiszka（源自 QEMU APIC 模拟）
 */
#ifndef _APIC_H
#define _APIC_H

#include <vmm_error.h>
#include <vmm_manager.h>
#include <vmm_timer.h>
#include <vmm_types.h>

/**
 * @name APIC 本地向量表（LVT）索引
 * @{
 */
#define APIC_LVT_TIMER          0 /**< 定时器 LVT 项 */
#define APIC_LVT_THERMAL        1 /**< 热监控 LVT 项 */
#define APIC_LVT_PERFORM        2 /**< 性能计数器 LVT 项 */
#define APIC_LVT_LINT0          3 /**< 本地中断输入 0 LVT 项 */
#define APIC_LVT_LINT1          4 /**< 本地中断输入 1 LVT 项 */
#define APIC_LVT_ERROR          5 /**< 错误中断 LVT 项 */
#define APIC_LVT_NB             6 /**< LVT 项总数 */
/** @} */

/**
 * @name APIC 投递模式（ICR/LVT 的 bit[8:10]）
 * @{
 */
#define APIC_DM_FIXED           0 /**< 固定向量投递 */
#define APIC_DM_LOWPRI          1 /**< 最低优先级投递 */
#define APIC_DM_SMI             2 /**< 系统管理中断 */
#define APIC_DM_NMI             4 /**< 不可屏蔽中断 */
#define APIC_DM_INIT            5 /**< INIT 消息 */
#define APIC_DM_SIPI            6 /**< Start-up 消息 */
#define APIC_DM_EXTINT          7 /**< 外部中断（来自 8259） */
/** @} */

/**
 * @name APIC 目的模式
 * @{
 */
#define APIC_DESTMODE_FLAT      0xf /**< 扁平模式（本实现以 0xf 表示） */
#define APIC_DESTMODE_CLUSTER   1 /**< 集群模式 */
/** @} */

/**
 * @name APIC 触发模式
 * @{
 */
#define APIC_TRIGGER_EDGE       0 /**< 边沿触发 */
#define APIC_TRIGGER_LEVEL      1 /**< 电平触发 */
/** @} */

/**
 * @name LVT 项位定义
 * @{
 */
#define APIC_LVT_TIMER_PERIODIC (1 << 17) /**< 定时器周期模式 */
#define APIC_LVT_MASKED         (1 << 16) /**< 屏蔽该 LVT 源 */
#define APIC_LVT_LEVEL_TRIGGER  (1 << 15) /**< 电平触发 */
#define APIC_LVT_REMOTE_IRR     (1 << 14) /**< 远程 IRR 待应答 */
#define APIC_INPUT_POLARITY     (1 << 13) /**< 输入引脚高有效 */
#define APIC_SEND_PENDING       (1 << 12) /**< 发送待处理（Accept 上置） */
/** @} */

/**
 * @name ESR 错误位
 * @{
 */
#define ESR_ILLEGAL_ADDRESS     (1 << 7) /**< 向非法 APIC 地址发送了消息 */
/** @} */

/**
 * @name 杂项中断控制器（IOAPIC/SVR）位定义
 * @{
 */
#define APIC_SV_DIRECTED_IO     (1 << 12) /**< 定向 EOI 总线结束 */
#define APIC_SV_ENABLE          (1 << 8) /**< SVR 中的 LAPIC 使能位 */
/** @} */

/**
 * @name 虚拟 APIC 使能
 * @{
 */
#define VAPIC_ENABLE_BIT        0 /**< vapic 使能位所在比特 */
#define VAPIC_ENABLE_MASK       (1 << VAPIC_ENABLE_BIT) /**< vapic 使能掩码 */
/** @} */

/**
 * @name APIC 数量与 MMIO 窗口
 * @{
 */
#define MAX_APICS               255 /**< 系统支持的最大 APIC 数 */
#define APIC_DEFAULT_ADDRESS    0xfee00000 /**< LAPIC MMIO 默认基地址 */
#define APIC_SPACE_SIZE         0x100000 /**< LAPIC MMIO 窗口大小（1MB） */
/** @} */

/** @brief LAPIC 状态（前向声明） */
typedef struct apic_state apic_state_t;

/**
 * @brief          单个 vCPU 的本地 APIC 状态
 *
 * @details        中断相关寄存器以数组镜像：isr/tmr/irr 各 8 个 32 位字，
 *                 覆盖 256 个中断向量位；lvt 保存 APIC_LVT_NB 个本地向量表项；
 *                 定时器分量按 divide_conf 换算 count_shift 后，用
 *                 initial_count/initial_count_load_time 推算 next_time。
 */
struct apic_state {
    vmm_vcpu_t       *vcpu;  /* associated VCPU */ /**< 该 LAPIC 所属的 vCPU */
    struct vmm_guest *guest; /* associated guest */ /**< 该 LAPIC 所属的游客实例 */
    uint32_t          apicbase; /**< IA32_APIC_BASE MSR 中的 MMIO 基地址与使能/全局位 */
    uint8_t           id; /**< APIC ID */
    uint8_t           arb_id; /**< APIC 仲裁优先级 ID */
    uint8_t           tpr; /**< 任务优先级寄存器 */
    uint32_t          spurious_vec; /**< 杂项向量寄存器（SVR） */
    uint8_t           log_dest; /**< 逻辑目标地址 */
    uint8_t           dest_mode; /**< 目的模式（扁平/集群） */
    uint32_t          isr[8]; /* in service register */ /**< 正在服务寄存器：256 位向量图 */
    uint32_t          tmr[8]; /* trigger mode register */ /**< 触发模式寄存器：记录边沿/电平属性 */
    uint32_t          irr[8]; /**< 中断请求寄存器：256 位向量图 */
    uint32_t          lvt[APIC_LVT_NB]; /**< 本地向量表项 */
    uint32_t          esr;    /* error register */ /**< 错误状态寄存器 */
    uint32_t          icr[2]; /**< 中断控制寄存器低/高两半 */

    uint32_t          divide_conf; /**< 定时器分频配置值 */
    int               count_shift; /**< 由 divide_conf 换算出的右移位数 */
    uint32_t          initial_count; /**< 定时器初始计数值 */
    int64_t           initial_count_load_time; /**< 装载计数时的虚拟时钟时间戳 */
    int64_t           next_time; /**< 下次到期时间对应的计数时刻 */
    int               idx; /**< MMIO 寄存器访问索引暂存 */
    vmm_timer_event_t timer; /**< LAPIC 定时器事件 */
    int64_t           timer_expiry; /**< 定时器事件已登记的到期时间戳 */
    int               sipi_vector; /**< 最近一次 SIPI 给出的启动向量 */
    int               wait_for_sipi; /**< INIT 后等待 SIPI 的中间状态 */
    uint32_t          num_irq; /**< 该 LAPIC 可接收的本地中断数量 */
    uint32_t          base_irq; /**< 本地中断号到向量的映射基号 */

    physical_addr_t     vapic_paddr; /**< 虚拟 APIC 页在游客物理地址空间的位置 */
    struct vmm_spinlock state_lock; /**< 保护 LAPIC 状态的自旋锁 */
};

#endif /* !_APIC_H */
