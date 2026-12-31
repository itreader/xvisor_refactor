/**
 * @file drivers/include/linux/irq.h
 * @brief 中文简要说明
 */
#ifndef _LINUX_IRQ_H
#define _LINUX_IRQ_H

#include <linux/bug.h>
#include <linux/interrupt.h>

/**
 * @brief 在中断域内按硬件中断号查虚拟中断号
 *
 * @param[in] host        目标中断域
 * @param[in] hw_irq_num  硬件中断号
 * @return 已映射的虚拟中断号；未映射时返回 0，调用方无法区分"0 号"与"未映射"
 */
static inline uint32_t irq_find_mapping(struct irq_domain *host, irq_hw_number_t hw_irq_num)
{
    return vmm_host_irq_domain_find_mapping(host, hw_irq_num);
}

/* FIXME: Need to fix this */
/**
 * @brief 预判某中断能否被申请
 *
 * @note 实现只触发一次 `WARN_ONCE(1, "FIXME!! FIXME!!")` 并恒返回 1，
 *       完全不做任何可行性检查；代码自身的 FIXME 说明尚未接线。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] irq       待检查的中断号，本实现未使用
 * @param[in] irqflags  申请时打算使用的标志，本实现未使用
 * @return 恒为 1（表示可申请）
 */
/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */
static inline int can_request_irq(uint32_t irq, uint64_t irqflags)
{
    WARN_ONCE(1, "FIXME!! FIXME!!");
    return 1;
}
#endif
