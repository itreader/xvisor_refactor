/**
 * @file tests/common/basic/arch_irq.h
 * @brief 中文简要说明
 */
#ifndef __ARCH_IRQ_H__
#define __ARCH_IRQ_H__

#include <arch_types.h>

void arch_irq_setup(void);

void arch_irq_enable(void);

void arch_irq_disable(void);

void arch_irq_wfi(void);

#endif
