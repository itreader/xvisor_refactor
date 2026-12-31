/**
 * @file tests/common/basic/basic_irq.h
 * @brief 中文简要说明
 */
#ifndef __BASIC_IRQ_H__
#define __BASIC_IRQ_H__

#include <arch_types.h>

typedef int (*irq_handler_t)(uint32_t irq_no, struct pt_regs *regs);

void basic_irq_setup(void);

void basic_irq_register(uint32_t irq_no, irq_handler_t hndl);

int basic_irq_exec_handler(struct pt_regs *regs);

void basic_irq_enable(void);

void basic_irq_disable(void);

void basic_irq_wfi(void);

#endif
