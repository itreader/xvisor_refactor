/**
 * @file irq_domain.h
 * @brief Linux irq domain 兼容层
 *
 * 三个内联函数把 Linux 的线性映射域接口转接到 core 的宿主中断域实现：
 * 建立线性域时固定用 -1 表示没有预设的根硬件中断号，创建映射返回虚拟中断号，
 * 释放映射按虚拟中断号回收。
 */

#ifndef _LINUX_IRQDOMAIN_H
#define _LINUX_IRQDOMAIN_H

#include <linux/interrupt.h>
#include <linux/of.h>

/**
 * @brief 为某个中断控制器建立线性中断号映射域
 *
 * @param[in] of_node   控制器对应的设备树节点
 * @param[in] size      该域能覆盖的中断描述符个数
 * @param[in] ops       映射、翻译与清除回调
 * @param[in] host_data 控制器私有数据，回调时原样带回
 *
 * @return 成功返回新建的中断域，失败返回 NULL
 */
static inline struct irq_domain *irq_domain_add_linear(struct device_node *of_node, uint32_t size, const struct irq_domain_ops *ops, void *host_data)
{
    return vmm_host_irq_domain_add(of_node, -1, size, ops, host_data);
}

/**
 * @brief 为某个硬件中断号在该域内建立映射
 *
 * @param[in] domain     目标中断域
 * @param[in] hw_irq_num 控制器内部的硬件中断号
 *
 * @return 分配到的虚拟中断号
 */
static inline uint32_t irq_create_mapping(struct irq_domain *domain, irq_hw_number_t hw_irq_num)
{
    return vmm_host_irq_domain_create_mapping(domain, hw_irq_num);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */










static inline void irq_dispose_mapping(uint32_t hirq)
{
    vmm_host_irq_domain_dispose_mapping(hirq);
}

#endif
