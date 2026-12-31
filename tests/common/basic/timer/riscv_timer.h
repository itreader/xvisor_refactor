/**
 * @file tests/common/basic/timer/riscv_timer.h
 * @brief 中文简要说明
 */
#ifndef __RISCV_TIMER_H__
#define __RISCV_TIMER_H__

#include <arch_types.h>

void     riscv_timer_enable(void);
void     riscv_timer_disable(void);
uint64_t riscv_timer_irqcount(void);
uint64_t riscv_timer_irqdelay(void);
uint64_t riscv_timer_timestamp(void);
int      riscv_timer_irqhndl(uint32_t irq_no, struct pt_regs *regs);
void     riscv_timer_change_period(uint32_t usecs);
int      riscv_timer_init(uint32_t usecs, uint64_t freq);

#endif
