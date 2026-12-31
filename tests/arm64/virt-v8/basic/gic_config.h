/**
 * @file tests/arm64/virt-v8/basic/gic_config.h
 * @brief 中文简要说明
 */
#ifndef _GIC_CONFIG_H__
#define _GIC_CONFIG_H__

#include <arm_plat.h>

#define GIC_CPU_BASE  VIRT_V8_GIC_CPU
#define GIC_DIST_BASE VIRT_V8_GIC_DIST

#if !defined(GIC_NR_IRQS) || (GIC_NR_IRQS < NR_IRQS_CA15X4)
#undef GIC_NR_IRQS
#define GIC_NR_IRQS NR_IRQS_VIRT_V8
#endif

#if !defined(GIC_MAX_NR) || (GIC_MAX_NR < NR_GIC_CA15X4)
#undef GIC_MAX_NR
#define GIC_MAX_NR NR_GIC_VIRT_V8
#endif

#endif
