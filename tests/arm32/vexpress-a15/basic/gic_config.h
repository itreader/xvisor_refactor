/**
 * @file tests/arm32/vexpress-a15/basic/gic_config.h
 * @brief 中文简要说明
 */
#ifndef _GIC_CONFIG_H__
#define _GIC_CONFIG_H__

#include <arm_plat.h>

#define GIC_CPU_BASE  A15_MPCORE_GIC_CPU
#define GIC_DIST_BASE A15_MPCORE_GIC_DIST
#define GIC_NR_IRQS   NR_IRQS_CA15X4
#define GIC_MAX_NR    NR_GIC_CA15X4

#endif
