/**
 * @file tests/common/basic/timer/generic_timer.h
 * @brief 中文简要说明
 */
#ifndef _ARM_GENERIC_TIMER_H__
#define _ARM_GENERIC_TIMER_H__

#include <arch_types.h>

void     generic_timer_enable(void);
void     generic_timer_disable(void);
uint64_t generic_timer_irqcount(void);
uint64_t generic_timer_irqdelay(void);
uint64_t generic_timer_timestamp(void);
void     generic_timer_change_period(uint32_t usecs);
int      generic_timer_init(uint32_t usecs, uint32_t irq);

#endif
