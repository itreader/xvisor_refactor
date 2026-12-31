/**
 * @file tests/common/basic/pic/gic.h
 * @brief 中文简要说明
 */
#ifndef _GIC_H__
#define _GIC_H__

#include <arch_types.h>

#define GIC_CPU_CTRL           0x00
#define GIC_CPU_PRIMASK        0x04
#define GIC_CPU_BINPOINT       0x08
#define GIC_CPU_INTACK         0x0c
#define GIC_CPU_EOI            0x10
#define GIC_CPU_RUNNINGPRI     0x14
#define GIC_CPU_HIGHPRI        0x18

#define GIC_DIST_CTRL          0x000
#define GIC_DIST_CTR           0x004
#define GIC_DIST_ENABLE_SET    0x100
#define GIC_DIST_ENABLE_CLEAR  0x180
#define GIC_DIST_PENDING_SET   0x200
#define GIC_DIST_PENDING_CLEAR 0x280
#define GIC_DIST_ACTIVE_BIT    0x300
#define GIC_DIST_PRI           0x400
#define GIC_DIST_TARGET        0x800
#define GIC_DIST_CONFIG        0xc00
#define GIC_DIST_SOFTINT       0xf00

int gic_active_irq(uint32_t gic_nr);
int gic_eoi_irq(uint32_t gic_nr, uint32_t irq);
int gic_mask(uint32_t gic_nr, uint32_t irq);
int gic_unmask(uint32_t gic_nr, uint32_t irq);
int gic_dist_init(uint32_t gic_nr, virtual_addr_t base, uint32_t irq_start);
int gic_cpu_init(uint32_t gic_nr, virtual_addr_t base);

#endif
