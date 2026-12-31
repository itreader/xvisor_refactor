/**
 * Copyright (c) 2010 Anup Patel.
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
 * @file vmm_vcpu_irq.h
 * @author Anup Patel (anup@brainfault.org)
 * @brief VCPU 中断（虚拟中断）接口
 *
 * @details 提供虚拟中断的断言/去断言/清除、待处理中断的分发，以及 VCPU
 *          等待中断（WFI）状态的进入、恢复和查询接口。
 */
#ifndef _VMM_VCPU_IRQ_H__
#define _VMM_VCPU_IRQ_H__

#include <vmm_manager.h>
#include <vmm_types.h>

/**
 * @brief 分发 VCPU 的待处理虚拟中断
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @param regs 寄存器上下文指针
 *
 * @details 仅对处于可中断状态的普通 VCPU 生效；每次选择优先级最高的已断言
 *          中断执行，架构支持一次执行多个中断时循环处理直至无待处理中断。
 */
void vmm_vcpu_irq_process(vmm_vcpu_t *vcpu, arch_regs_t *regs);

/**
 * @brief 断言（触发）VCPU 的指定虚拟中断
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @param irq_no 中断号
 * @param reason 中断原因，保存在 VCPU 中断描述中供客户机读取
 *
 * @details 仅对处于可中断状态的普通 VCPU 生效；断言成功后增加待执行计数，
 *          并唤醒处于 WFI 等待状态的 VCPU。
 */
void vmm_vcpu_irq_assert(vmm_vcpu_t *vcpu, uint32_t irq_no, uint64_t reason);

/**
 * @brief 清除 VCPU 的指定虚拟中断
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @param irq_no 中断号
 *
 * @details 必须在 vcpu 为当前 VCPU 的上下文中调用（否则触发 BUG_ON）；
 *          携带当前保存的原因调用架构清除接口，随后清除断言状态和原因。
 */
void vmm_vcpu_irq_clear(vmm_vcpu_t *vcpu, uint32_t irq_no);

/**
 * @brief 去断言 VCPU 的指定虚拟中断
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @param irq_no 中断号
 *
 * @details 调用架构去断言接口并清除断言状态和原因；与 vmm_vcpu_irq_clear()
 *          不同，不会把中断转入待执行状态。
 */
void vmm_vcpu_irq_deassert(vmm_vcpu_t *vcpu, uint32_t irq_no);

/**
 * @brief 唤醒处于中断等待（WFI）状态的 VCPU
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 VMM_OK；vcpu 为空或不是普通 VCPU 返回 VMM_ERR_FAIL；
 *         其它为 VCPU 状态转换失败的错误码
 */
int vmm_vcpu_irq_wait_resume(vmm_vcpu_t *vcpu);

/**
 * @brief 使 VCPU 进入中断等待（WFI）状态
 *
 * @param vcpu 指向 VCPU 结构体的指针（必须为当前 VCPU）
 * @param nsecs 等待超时时间（纳秒）；为 0 时使用默认值
 *              CONFIG_WFI_TIMEOUT_MSECS
 * @return 成功返回 VMM_OK；vcpu 为空或不是普通 VCPU 返回 VMM_ERR_FAIL
 *
 * @details 已有待处理中断时不进入等待；否则先让步调度若干次，超过阈值后
 *          设置 WFI 状态并启动超时事件，最终暂停 VCPU。
 */
int vmm_vcpu_irq_wait_timeout(vmm_vcpu_t *vcpu, uint64_t nsecs);

/**
 * @brief 让 VCPU 进入中断等待（使用默认超时）
 *
 * 等价于以 nsecs 为 0 调用 vmm_vcpu_irq_wait_timeout()，此时使用默认超时
 * CONFIG_WFI_TIMEOUT_MSECS，而不是无限等待。
 */
#define vmm_vcpu_irq_wait(vcpu) vmm_vcpu_irq_wait_timeout(vcpu, 0)

/**
 * @brief 查询 VCPU 是否处于中断等待（WFI）状态
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return VCPU 正在等待中断返回 TRUE；参数无效时实现返回 VMM_ERR_FAIL
 *         （转换为 bool 后为非 0）
 */
bool vmm_vcpu_irq_wait_state(vmm_vcpu_t *vcpu);

/**
 * @brief 初始化 VCPU 的虚拟中断子系统
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 VMM_OK（非普通 VCPU 直接成功）；vcpu 为空返回
 *         VMM_ERR_FAIL；内存分配失败返回 VMM_ERR_NOMEM；其它为停止 WFI
 *         超时事件的错误码
 *
 * @details 首次初始化时分配中断描述数组和 WFI 超时事件；每次调用都会重置
 *          中断计数、断言状态及 WFI 状态。
 */
int vmm_vcpu_irq_init(vmm_vcpu_t *vcpu);

/**
 * @brief 反初始化 VCPU 的虚拟中断子系统
 *
 * @param vcpu 指向 VCPU 结构体的指针
 * @return 成功返回 VMM_OK（非普通 VCPU 直接成功）；vcpu 为空返回
 *         VMM_ERR_FAIL
 *
 * @details 停止并释放 WFI 超时事件以及中断描述数组。
 */
int vmm_vcpu_irq_deinit(vmm_vcpu_t *vcpu);

#endif
