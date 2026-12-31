/**
 * @file tests/arm32/virt-v7/basic/gic_config.h
 * @brief 中文简要说明
 */
#ifndef _GIC_CONFIG_H__
#define _GIC_CONFIG_H__

#include <arm_plat.h>

#define GIC_CPU_BASE  VIRT_V7_GIC_CPU
#define GIC_DIST_BASE VIRT_V7_GIC_DIST

#define GIC_NR_IRQS   NR_IRQS_VIRT_V7
#define GIC_MAX_NR    NR_GIC_VIRT_V7

#endif
