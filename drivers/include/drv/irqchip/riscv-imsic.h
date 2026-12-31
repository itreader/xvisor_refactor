/**
 * @file drivers/include/drv/irqchip/riscv-imsic.h
 * @brief 中文简要说明
 */
/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (C) 2022 Anup Patel.
 */
#ifndef __RISCV_IMSIC_H__
#define __RISCV_IMSIC_H__

#include <linux/types.h>

#define IMSIC_MMIO_PAGE_SHIFT  12
#define IMSIC_MMIO_PAGE_SZ     (1UL << IMSIC_MMIO_PAGE_SHIFT)
#define IMSIC_MMIO_PAGE_LE     0x00
#define IMSIC_MMIO_PAGE_BE     0x04

#define IMSIC_MIN_ID           63
#define IMSIC_MAX_ID           2048

#define IMSIC_EIDELIVERY       0x70

#define IMSIC_EITHRESHOLD      0x72

#define IMSIC_EIP0             0x80
#define IMSIC_EIP63            0xbf
#define IMSIC_EIPx_BITS        32

#define IMSIC_EIE0             0xc0
#define IMSIC_EIE63            0xff
#define IMSIC_EIEx_BITS        32

#define IMSIC_FIRST            IMSIC_EIDELIVERY
#define IMSIC_LAST             IMSIC_EIE63

#define IMSIC_MMIO_SETIPNUM_LE 0x00
#define IMSIC_MMIO_SETIPNUM_BE 0x04

struct imsic_global_config {
    /*
     * MSI Target Address Scheme
     *
     * XLEN-1                                                12     0
     * |                                                     |     |
     * -------------------------------------------------------------
     * |xxxxxx|Group Index|xxxxxxxxxxx|HART Index|Guest Index|  0  |
     * -------------------------------------------------------------
     */

    /* Bits representing Guest index, HART index, and Group index */
    uint32_t guest_index_bits;
    uint32_t hart_index_bits;
    uint32_t group_index_bits;
    uint32_t group_index_shift;

    /* Global base address matching all target MSI addresses */
    physical_addr_t base_addr;

    /* Number of interrupt identities */
    uint32_t nr_ids;
};

struct imsic_local_config {
    physical_addr_t msi_pa;
    void           *msi_va;
};

#ifdef CONFIG_RISCV_IMSIC

extern const struct imsic_global_config *imsic_get_global_config(void);

extern const struct imsic_local_config *imsic_get_local_config(uint32_t cpu);

#else

/**
 * @brief 未启用 RISC-V IMSIC 时取全局 MSI 配置的桩
 *
 * @return 恒为 NULL，调用方须据此放弃 IMSIC 路径
 */
static inline const struct imsic_global_config *imsic_get_global_config(void)
{
    return NULL;
}

/**
 * @brief 未启用 RISC-V IMSIC 时取某 Hart 本地 MSI 配置的桩
 *
 * @param[in] cpu Hart 编号，本实现未使用
 * @return 恒为 NULL
 */
static inline const struct imsic_local_config *imsic_get_local_config(uint32_t cpu)
{
    return NULL;
}

#endif

#endif
