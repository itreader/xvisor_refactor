/**
 * @file tests/arm64/common/basic/arch_generic_timer.h
 * @brief 中文简要说明
 */

#ifndef __ARCH_GENERIC_TIMER_H__
#define __ARCH_GENERIC_TIMER_H__

#include <arch_types.h>
#include <arm_inline_asm.h>

#define arch_read_cntfrq()        mrs(cntfrq_el0)

#define arch_read_cntv_ctl()      mrs(cntv_ctl_el0)

#define arch_write_cntv_ctl(val)  msr(cntv_ctl_el0, (val))

#define arch_read_cntv_cval()     mrs(cntv_cval_el1)

#define arch_write_cntv_cval(val) msr(cntv_cval_el1, (val))

#define arch_read_cntv_tval()     mrs(cntv_tval_el0)

#define arch_write_cntv_tval(val) msr(cntv_tval_el0, (val))

#define arch_read_cntvct()        mrs(cntvct_el0)

#endif /* __ARCH_GENERIC_TIMER_H__ */
