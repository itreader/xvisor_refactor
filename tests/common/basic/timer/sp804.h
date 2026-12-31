/**
 * @file tests/common/basic/timer/sp804.h
 * @brief 中文简要说明
 */
#ifndef _ARM_SP804_H__
#define _ARM_SP804_H__

#include <arch_types.h>

void     sp804_enable(void);
void     sp804_disable(void);
uint64_t sp804_irqcount(void);
uint64_t sp804_irqdelay(void);
uint64_t sp804_timestamp(void);
void     sp804_change_period(uint32_t usecs);
int      sp804_init(uint32_t usecs, uint32_t base, uint32_t irq, uint64_t counter_mask, uint64_t counter_mult, uint64_t counter_shift);

#endif
