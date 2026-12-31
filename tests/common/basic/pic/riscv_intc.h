/**
 * @file tests/common/basic/pic/riscv_intc.h
 * @brief 中文简要说明
 */
#ifndef __RISCV_INTC_H__
#define __RISCV_INTC_H__

#include <arch_types.h>

uint32_t riscv_intc_nr_irqs(void);
uint32_t riscv_intc_active_irq(void);
int      riscv_intc_ack_irq(uint32_t irq);
int      riscv_intc_eoi_irq(uint32_t irq);
int      riscv_intc_mask(uint32_t irq);
int      riscv_intc_unmask(uint32_t irq);
int      riscv_intc_init(void);

#endif
