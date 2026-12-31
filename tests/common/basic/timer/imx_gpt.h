/**
 * @file tests/common/basic/timer/imx_gpt.h
 * @brief 中文简要说明
 */
#ifndef _ARM_IMX_GPT_H__
#define _ARM_IMX_GPT_H__

#include <arch_types.h>

void     imx_gpt_enable(void);
void     imx_gpt_disable(void);
uint64_t imx_gpt_irqcount(void);
uint64_t imx_gpt_irqdelay(void);
uint64_t imx_gpt_timestamp(void);
void     imx_gpt_change_period(uint32_t usecs);
int      imx_gpt_init(uint32_t usecs, uint32_t base, uint32_t irq, uint32_t freerun);

#endif
