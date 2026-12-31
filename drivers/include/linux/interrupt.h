#ifndef _INTERRUPT_H
#define _INTERRUPT_H

#include <vmm_host_extend_irq.h>
#include <vmm_host_irq.h>
#include <vmm_host_irq_domain.h>

typedef vmm_irq_return_t irqreturn_t;
typedef uint32_t         irq_hw_number_t;

#define irq_chip                      vmm_host_irq_chip
#define irq_data                      vmm_host_irq
#define irq_domain                    vmm_host_irq_domain
#define irq_domain_ops                vmm_host_irq_domain_ops

#define IRQ_TYPE_EDGE_RISING          VMM_IRQ_TYPE_EDGE_RISING
#define IRQ_TYPE_EDGE_FALLING         VMM_IRQ_TYPE_EDGE_FALLING
#define IRQ_TYPE_EDGE_BOTH            VMM_IRQ_TYPE_EDGE_BOTH
#define IRQ_TYPE_LEVEL_HIGH           VMM_IRQ_TYPE_LEVEL_HIGH
#define IRQ_TYPE_LEVEL_LOW            VMM_IRQ_TYPE_LEVEL_LOW
#define IRQ_TYPE_NONE                 VMM_IRQ_TYPE_NONE

#define IRQ_NONE                      VMM_IRQ_NONE
#define IRQ_HANDLED                   VMM_IRQ_HANDLED

#define IRQF_SHARED                   0x0
#define IRQF_TRIGGER_RISING           VMM_IRQ_TYPE_EDGE_RISING

#define IRQ_RETVAL(x)                 ((x) != VMM_IRQ_NONE)

#define irq_data_get_irq_chip_data(d) vmm_host_irq_get_chip_data(d)

/**
 * @brief 申请中断处理函数（Linux 兼容入口）
 *
 * `flags` 在本兼容层被完全丢弃，只把号、名字、处理函数与设备指针
 * 转交给 `vmm_host_irq_register()`；因此触发沿、共享与线程化等
 * Linux 中断标志在 Xvisor 中不产生任何效果。
 *
 * @param[in] irq   虚拟中断号
 * @param[in] func  中断处理回调
 * @param[in] flags Linux `IRQF_*` 掩码，本实现未使用
 * @param[in] name  注册用的中断名称
 * @param[in] dev   设备标识，须与 `free_irq()` 一致
 * @return 成功返回 0，否则为负错误码
 */
static inline int request_irq(uint32_t irq, vmm_host_irq_function_t func, uint64_t flags, const char *name, void *dev)
{
    return vmm_host_irq_register(irq, name, func, dev);
}

/**
 * @brief 释放此前通过 `request_irq()` 登记的中断处理函数
 *
 * @param[in] irq 中断号
 * @param[in] dev 注册时传入的设备标识，用于匹配登记项
 */
static inline void free_irq(uint32_t irq, void *dev)
{
    vmm_host_irq_unregister(irq, dev);
}

/**
 * @brief 等待指定中断上正在运行的处理函数结束
 *
 * @note 空实现（注释原文即"For now do nothing."），调用方以为已同步，
 *       实际不等待任何在途处理；释放共享资源时据此判断安全是错的。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] irq 待同步的中断号，本实现未使用
 */
static inline void synchronize_irq(uint32_t irq)
{
    /* For now do nothing. */
}

/**
 * @brief 使能指定中断
 *
 * @note 直接落到 `vmm_host_irq_enable()`，没有 Linux 的 enable/disable
 *       引用计数，重复调用之间不配对。属代码现状，本批仅登记不改。
 *
 * @param[in] irq 待使能的中断号
 */
static inline void enable_irq(uint32_t irq)
{
    vmm_host_irq_enable(irq);
}

/**
 * @brief 屏蔽指定中断
 *
 * @note 只关断使能位，不等待在途处理函数退出，语义等同 Linux 的
 *       `disable_irq_nosync()`（宏 `disable_irq_nosync` 也直接别名到此）。
 *       属代码现状，本批仅登记不改。
 *
 * @param[in] irq 待屏蔽的中断号
 */
static inline void disable_irq(uint32_t irq)
{
    vmm_host_irq_disable(irq);
}

#define disable_irq_nosync       disable_irq

#define local_irq_save(flags)    arch_cpu_irq_save(flags)
#define local_irq_restore(flags) arch_cpu_irq_restore(flags)

/* Placeholders */
#define tasklet_schedule(x)
#define tasklet_hi_schedule(x)
#define tasklet_kill(x)

#endif /* _INTERRUPT_H */
