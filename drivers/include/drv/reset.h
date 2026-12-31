/*
 * Copyright (C) 2014 Institut de Recherche Technologique SystemX and OpenWide.
 * All rights reserved.
 * Code from the Linux kernel 3.16.
 * Modified by Jimmy Durand Wesolowski <jimmy.durand-wesolowski@openwide.fr>
 * for Xvisor.
 *
 * The code contained herein is licensed under the GNU Lesser General
 * Public License.  You may obtain a copy of the GNU Lesser General
 * Public License Version 2.1 or later at the following locations:
 *
 * http://www.opensource.org/licenses/lgpl-license.html
 * http://www.gnu.org/copyleft/lgpl.html
 *
 * @file reset.h
 * @author Jimmy Durand Wesolowski (jimmy.durand-wesolowski@openwide.fr)
 * @brief This file contains the reset driver support API.
 */

#ifndef _RESET_H_
#define _RESET_H_

#include <vmm_error.h>
#include <vmm_stdio.h>

struct vmm_device;
typedef struct vmm_device vmm_device_t;
struct vmm_device_tree_node;
typedef struct vmm_device_tree_node vmm_device_tree_node_t;
struct reset_control;

#if IS_ENABLED(CONFIG_RESET_CONTROLLER)

int reset_control_reset(struct reset_control *rstc);
int reset_control_assert(struct reset_control *rstc);
int reset_control_deassert(struct reset_control *rstc);

struct reset_control *reset_control_get(vmm_device_t *dev, const char *id);
void                  reset_control_put(struct reset_control *rstc);
struct reset_control *devm_reset_control_get(vmm_device_t *dev, const char *id);

int device_reset(vmm_device_t *dev);

/**
 * @brief 复位设备，并把"设备没有复位控制器"视为可接受的正常情况。
 *
 * 直接转调 device_reset 完成实际复位；与强制版本不同，调用方按可选语义忽略其返回的
 * 复位失败错误。
 *
 * @param[in] dev 需要复位的设备
 * @return 返回 device_reset 的执行结果
 */
static inline int device_reset_optional(vmm_device_t *dev)
{
    return device_reset(dev);
}

/**
 * @brief 获取可选的复位控制句柄，把未找到复位控制器视为正常。
 *
 * 转调 reset_control_get 依据 id 取回复位控制器句柄；返回的错误指针交由调用方按可选
 * 语义忽略。
 *
 * @param[in] dev 申请复位控制的设备
 * @param[in] id 复位信号的消费者标识，可为空表示默认信号
 * @return 返回 reset_control_get 取回的复位控制句柄或错误指针
 */
static inline struct reset_control *reset_control_get_optional(vmm_device_t *dev, const char *id)
{
    return reset_control_get(dev, id);
}

/**
 * @brief 获取由设备生命周期管理的可选复位控制句柄。
 *
 * 转调 devm_reset_control_get，取回的句柄随设备卸载自动释放，调用方无需显式归还；
 * 未找到复位控制器时的错误交由调用方按可选语义忽略。
 *
 * @param[in] dev 申请复位控制的设备
 * @param[in] id 复位信号的消费者标识，可为空表示默认信号
 * @return 返回 devm_reset_control_get 取回的复位控制句柄或错误指针
 */
static inline struct reset_control *devm_reset_control_get_optional(vmm_device_t *dev, const char *id)
{
    return devm_reset_control_get(dev, id);
}

struct reset_control *of_reset_control_get(vmm_device_tree_node_t *node, const char *id);

#else

/**
 * @brief 触发一次复位脉冲（未启用复位控制器时的退化桩）。
 *
 * 本分支没有真实的复位能力，仅登记一次 WARN_ON 提示该接口被误用，随后仍按成功返回，
 * 以便依赖复位控制的通用代码继续运行。
 *
 * @param[in] rstc 复位控制句柄，退化桩下被忽略
 * @return 恒返回 0
 */
static inline int reset_control_reset(struct reset_control *rstc)
{
    WARN_ON(1);
    return 0;
}

/**
 * @brief 断言并使复位信号保持有效（退化桩）。
 *
 * 真实实现会把设备置于复位态直至 deassert 撤销；本分支只触发 WARN_ON 表明复位控制器
 * 未启用，然后按成功返回。
 *
 * @param[in] rstc 复位控制句柄，退化桩下被忽略
 * @return 恒返回 0
 */
static inline int reset_control_assert(struct reset_control *rstc)
{
    WARN_ON(1);
    return 0;
}

/**
 * @brief 撤销复位信号的有效状态（退化桩）。
 *
 * 与 assert 相反，真实实现会解除复位、让设备退出复位态；本分支只登记 WARN_ON 并返回
 * 成功，不操作任何硬件。
 *
 * @param[in] rstc 复位控制句柄，退化桩下被忽略
 * @return 恒返回 0
 */
static inline int reset_control_deassert(struct reset_control *rstc)
{
    WARN_ON(1);
    return 0;
}

/**
 * @brief 归还此前获取的复位控制句柄（退化桩）。
 *
 * 真实构建下释放 reset_control_get 取得的引用；本分支未启用复位控制器而无资源可释放，
 * 只触发 WARN_ON 提示误用。作为 void 接口不回报错误。
 *
 * @param[in] rstc 待归还的复位控制句柄，退化桩下被忽略
 */
static inline void reset_control_put(struct reset_control *rstc)
{
    WARN_ON(1);
}

/**
 * @brief 可选地复位设备（未启用复位控制器时的退化桩）。
 *
 * 没有复位控制器时无法执行复位，直接以"不支持"告知调用方，供其按可选语义忽略。
 *
 * @param[in] dev 需要复位的设备，退化桩下被忽略
 * @return 恒返回 VMM_ERR_NOSYS
 */
static inline int device_reset_optional(vmm_device_t *dev)
{
    return VMM_ERR_NOSYS;
}

/**
 * @brief 未启用复位控制器时获取可选复位控制句柄的桩
 *
 * @param[in] dev 申请复位控制的设备，本实现未使用
 * @param[in] id  复位信号标识，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOSYS)`，调用方须按可选语义忽略
 */
static inline struct reset_control *reset_control_get_optional(vmm_device_t *dev, const char *id)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOSYS);
}

/**
 * @brief 未启用复位控制器时获取托管复位控制句柄的桩
 *
 * @param[in] dev 申请复位控制的设备，本实现未使用
 * @param[in] id  复位信号标识，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOSYS)`
 */
static inline struct reset_control *devm_reset_control_get_optional(vmm_device_t *dev, const char *id)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOSYS);
}

/**
 * @brief 未启用复位控制器时按设备树节点取复位控制句柄的桩
 *
 * @param[in] node 目标设备节点，本实现未使用
 * @param[in] id   复位信号标识，本实现未使用
 * @return 恒为 `VMM_ERR_RR_PTR(VMM_ERR_NOSYS)`
 */
static inline struct reset_control *of_reset_control_get(vmm_device_tree_node_t *node, const char *id)
{
    return VMM_ERR_RR_PTR(VMM_ERR_NOSYS);
}

#endif /* CONFIG_RESET_CONTROLLER */

#endif /* _RESET_H_ */
