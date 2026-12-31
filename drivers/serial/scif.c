/**
 * Copyright (c) 2016 Anup Patel.
 * All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 * @file scif.c
 * @author Anup Patel (anup@brainfault.org)
 * @brief source file for SuperH SCIF serial port driver.
 */

#include <drv/clk.h>
#include <drv/serial.h>
#include <drv/serial/scif.h>
#include <libs/mathlib.h>
#include <libs/stringlib.h>
#include <vmm_device_driver.h>
#include <vmm_device_tree.h>
#include <vmm_error.h>
#include <vmm_heap.h>
#include <vmm_host_io.h>
#include <vmm_host_irq.h>
#include <vmm_modules.h>
#include <vmm_platform.h>

#define MODULE_DESC          "SuperH SCIF Serial Driver"
#define MODULE_AUTHOR        "Anup Patel"
#define MODULE_LICENSE       "GPL"
#define MODULE_IPRIORITY     (SERIAL_IPRIORITY + 1)
#define MODULE_INIT          scif_driver_init
#define MODULE_EXIT          scif_driver_exit

#define SCI_OF_DATA(type)    ((void *)(type))
#define SCI_OF_REGTYPE(data) ((uint64_t)(data))

struct plat_sci_reg {
    uint8_t offset, size;
};

/* Helper for invalidating specific entries of an inherited map. */
#define sci_reg_invalid                                                                                                                              \
    {                                                                                                                                                \
        .offset = 0, .size = 0                                                                                                                       \
    }

static const struct plat_sci_reg sci_regmap[SCIx_NR_REGTYPES][SCIx_NR_REGS] =
    {
        [SCIx_PROBE_REGTYPE] =
            {
                                  [0 ... SCIx_NR_REGS - 1] = sci_reg_invalid,
                                  },

        /*
         * Common SCI definitions, dependent on the port's regshift
         * value.
         */
        [SCIx_SCI_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 8},
                                  [SCBRR]  = {0x01, 8},
                                  [SCSCR]  = {0x02, 8},
                                  [SCxTDR] = {0x03, 8},
                                  [SCxSR]  = {0x04, 8},
                                  [SCxRDR] = {0x05, 8},
                                  [SCFCR]  = sci_reg_invalid,
                                  [SCFDR]  = sci_reg_invalid,
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common definitions for legacy IrDA ports, dependent on
         * regshift value.
         */
        [SCIx_IRDA_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 8},
                                  [SCBRR]  = {0x01, 8},
                                  [SCSCR]  = {0x02, 8},
                                  [SCxTDR] = {0x03, 8},
                                  [SCxSR]  = {0x04, 8},
                                  [SCxRDR] = {0x05, 8},
                                  [SCFCR]  = {0x06, 8},
                                  [SCFDR]  = {0x07, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SCIFA definitions.
         */
        [SCIx_SCIFA_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x20, 8},
                                  [SCxSR]  = {0x14, 16},
                                  [SCxRDR] = {0x24, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = {0x30, 16},
                                  [SCPDR]  = {0x34, 16},
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SCIFB definitions.
         */
        [SCIx_SCIFB_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x40, 8},
                                  [SCxSR]  = {0x14, 16},
                                  [SCxRDR] = {0x60, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = sci_reg_invalid,
                                  [SCTFDR] = {0x38, 16},
                                  [SCRFDR] = {0x3c, 16},
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = {0x30, 16},
                                  [SCPDR]  = {0x34, 16},
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SH-2(A) SCIF definitions for ports with FIFO data
         * count registers.
         */
        [SCIx_SH2_SCIF_FIFODATA_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = {0x20, 16},
                                  [SCLSR]  = {0x24, 16},
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SH-3 SCIF definitions.
         */
        [SCIx_SH3_SCIF_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 8},
                                  [SCBRR]  = {0x02, 8},
                                  [SCSCR]  = {0x04, 8},
                                  [SCxTDR] = {0x06, 8},
                                  [SCxSR]  = {0x08, 16},
                                  [SCxRDR] = {0x0a, 8},
                                  [SCFCR]  = {0x0c, 8},
                                  [SCFDR]  = {0x0e, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SH-4(A) SCIF(B) definitions.
         */
        [SCIx_SH4_SCIF_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = {0x20, 16},
                                  [SCLSR]  = {0x24, 16},
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SCIF definitions for ports with a Baud Rate Generator for
         * External Clock (BRG).
         */
        [SCIx_SH4_SCIF_BRG_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = {0x20, 16},
                                  [SCLSR]  = {0x24, 16},
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = {0x30, 16},
                                  [SCCKS]  = {0x34, 16},
                                  },

        /*
         * Common HSCIF definitions.
         */
        [SCIx_HSCIF_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = {0x20, 16},
                                  [SCLSR]  = {0x24, 16},
                                  [HSSRR]  = {0x40, 16},
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = {0x30, 16},
                                  [SCCKS]  = {0x34, 16},
                                  },

        /*
         * Common SH-4(A) SCIF(B) definitions for ports without an SCSPTR
         * register.
         */
        [SCIx_SH4_SCIF_NO_SCSPTR_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = {0x24, 16},
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * Common SH-4(A) SCIF(B) definitions for ports with FIFO data
         * count registers.
         */
        [SCIx_SH4_SCIF_FIFODATA_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x0c, 8},
                                  [SCxSR]  = {0x10, 16},
                                  [SCxRDR] = {0x14, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = {0x1c, 16}, /* aliased to SCFDR */
                [SCRFDR] = {0x20, 16},
                                  [SCSPTR] = {0x24, 16},
                                  [SCLSR]  = {0x28, 16},
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },

        /*
         * SH7705-style SCIF(B) ports, lacking both SCSPTR and SCLSR
         * registers.
         */
        [SCIx_SH7705_SCIF_REGTYPE] =
            {
                                  [SCSMR]  = {0x00, 16},
                                  [SCBRR]  = {0x04, 8},
                                  [SCSCR]  = {0x08, 16},
                                  [SCxTDR] = {0x20, 8},
                                  [SCxSR]  = {0x14, 16},
                                  [SCxRDR] = {0x24, 8},
                                  [SCFCR]  = {0x18, 16},
                                  [SCFDR]  = {0x1c, 16},
                                  [SCTFDR] = sci_reg_invalid,
                                  [SCRFDR] = sci_reg_invalid,
                                  [SCSPTR] = sci_reg_invalid,
                                  [SCLSR]  = sci_reg_invalid,
                                  [HSSRR]  = sci_reg_invalid,
                                  [SCPCR]  = sci_reg_invalid,
                                  [SCPDR]  = sci_reg_invalid,
                                  [SCDL]   = sci_reg_invalid,
                                  [SCCKS]  = sci_reg_invalid,
                                  },
};

#define sci_getreg(regtype, offset) (sci_regmap[regtype] + offset)

/**
 * @brief 按寄存器类型表读取 SCIF 寄存器
 *
 * @details 以 regtype 选出寄存器映射表，再按 offset（寄存器枚举值）取出
 *          该寄存器的偏移与宽度：宽度 8 用 vmm_readb，16 用 vmm_readw；
 *          表中标记为无效（size 为 0）的寄存器直接返回 0。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型（SCIx_*_REGTYPE）
 * @param[in] offset 寄存器枚举值（如 SCSMR、SCxSR）
 *
 * @return 寄存器值；寄存器在该映射中无效时返回 0
 */
static uint32_t sci_serial_in(virtual_addr_t base, uint64_t regtype, int offset)
{
    const struct plat_sci_reg *reg = sci_getreg(regtype, offset);

    if (reg->size == 8) {
        return vmm_readb((void *)(base + reg->offset));
    } else if (reg->size == 16) {
        return vmm_readw((void *)(base + reg->offset));
    }

    return 0;
}

/**
 * @brief 按寄存器类型表写入 SCIF 寄存器
 *
 * @details 以 regtype 选出寄存器映射表，再按 offset 取出偏移与宽度：
 *          宽度 8 用 vmm_writeb，16 用 vmm_writew；无效寄存器不做任何操作。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型（SCIx_*_REGTYPE）
 * @param[in] offset 寄存器枚举值
 * @param[in] value 待写入的值
 */

static void sci_serial_out(virtual_addr_t base, uint64_t regtype, int offset, int value)
{
    const struct plat_sci_reg *reg = sci_getreg(regtype, offset);

    if (reg->size == 8) {
        vmm_writeb(value, (void *)(base + reg->offset));
    } else if (reg->size == 16) {
        vmm_writew(value, (void *)(base + reg->offset));
    }
}

/**
 * @brief 查询 SCIF 接收 FIFO 是否有数据
 *
 * @details 读 SCxSR，只要 RDF（接收 FIFO 数据满）或 DR（数据就绪）任一
 *          位置位就认为有数据。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型
 *
 * @return 有数据返回 TRUE，否则 FALSE
 */

bool scif_lowlevel_can_getc(virtual_addr_t base, uint64_t regtype)
{
    uint16_t mask = SCFSR_RDF | SCFSR_DR;

    if (sci_serial_in(base, regtype, SCxSR) & mask) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 阻塞地从 SCIF 读取一个字节
 *
 * @details 自旋等待接收数据就绪，读 SCxRDR 取数据，然后清除 SCxSR 中的
 *          RDF 与 DR 标志位。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型
 *
 * @return 读到的字节
 */

uint8_t scif_lowlevel_getc(virtual_addr_t base, uint64_t regtype)
{
    uint8_t  data;
    uint16_t scfsr;

    /* Wait until there is data in the FIFO */
    while (!scif_lowlevel_can_getc(base, regtype)) {
    }

    /* Read RX data */
    data  = sci_serial_in(base, regtype, SCxRDR);

    /* Clear required RX flags */
    scfsr = sci_serial_in(base, regtype, SCxSR);
    scfsr &= ~(SCFSR_RDF | SCFSR_DR);
    sci_serial_out(base, regtype, SCxSR, scfsr);

    return data;
}

/**
 * @brief 查询 SCIF 发送通路是否可写
 *
 * @details 读 SCxSR，检查 TEND（发送结束）位。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型
 *
 * @return TEND 置位返回 TRUE，否则 FALSE
 */

bool scif_lowlevel_can_putc(virtual_addr_t base, uint64_t regtype)
{
    if (sci_serial_in(base, regtype, SCxSR) & SCFSR_TEND) {
        return TRUE;
    }

    return FALSE;
}

/**
 * @brief 阻塞地向 SCIF 写入一个字节
 *
 * @details 自旋等待发送结束（TEND 置位），把 ch 写入 SCxTDR，随后清除
 *          SCxSR 中的 TEND 与 TDFE 标志。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型
 * @param[in] ch 待发送字节
 */

void scif_lowlevel_putc(virtual_addr_t base, uint64_t regtype, uint8_t ch)
{
    uint16_t scfsr;

    /* Wait until there is space in the FIFO */
    while (!scif_lowlevel_can_putc(base, regtype)) {
    }

    /* Send the character */
    sci_serial_out(base, regtype, SCxTDR, ch);

    /* Clear required TX flags */
    scfsr = sci_serial_in(base, regtype, SCxSR);
    scfsr &= ~(SCFSR_TEND | SCFSR_TDFE);
    sci_serial_out(base, regtype, SCxSR, scfsr);
}

/**
 * @brief 初始化 SuperH SCIF 控制器
 *
 * @details 实现要点：
 *          1. 先等待上一次发送完全结束（TEND），以便从早期打印平滑接管；
 *          2. 清 SCSCR 关闭收发与全部中断，写 SCFCR 复位收发 FIFO；
 *          3. 读 SCxSR / SCLSR 后清零，清除全部错误与标志；
 *          4. SCFCR 设置收发 FIFO 触发级别为 11；
 *          5. 置 SCSCR 的 TE/RE 打开收发；
 *          6. 最后按需清除 SCxSR 中的错误位与 SCLSR 的溢出位。
 *
 * @param[in] base 控制器基址（虚拟地址）
 * @param[in] regtype 寄存器映射类型
 * @param[in] skip_baudrate_config 是否跳过波特率配置
 * @param[in] baudrate 目标波特率
 * @param[in] input_clock 输入时钟频率
 * @param[in] use_internal_clock 是否使用内部时钟
 *
 * @note skip_baudrate_config、baudrate、input_clock、use_internal_clock
 *       四个参数均未被使用，SCBRR 波特率寄存器从未被写入。
 */

void scif_lowlevel_init(
    virtual_addr_t base, uint64_t regtype, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock, bool use_internal_clock)
{
    uint16_t tmp;

    /*
     * Wait until last bit has been transmitted. This is needed for
     * a smooth transition when we come from early prints
     */
    while (!(sci_serial_in(base, regtype, SCxSR) & SCFSR_TEND)) {
    }

    /* Disable TX/RX parts and all interrupts */
    sci_serial_out(base, regtype, SCSCR, 0);

    /* Reset TX/RX FIFOs */
    sci_serial_out(base, regtype, SCFCR, SCFCR_RFRST | SCFCR_TFRST);

    /* Clear all errors and flags */
    sci_serial_in(base, regtype, SCxSR);
    sci_serial_out(base, regtype, SCxSR, 0);
    sci_serial_in(base, regtype, SCLSR);
    sci_serial_out(base, regtype, SCLSR, 0);

    /* Setup trigger level for TX/RX FIFOs */
    sci_serial_out(base, regtype, SCFCR, SCFCR_RTRG11 | SCFCR_TTRG11);

    /* Enable TX/RX parts */
    tmp = sci_serial_in(base, regtype, SCSCR);
    tmp |= (SCSCR_TE | SCSCR_RE);
    sci_serial_out(base, regtype, SCSCR, tmp);

    /* Clear all errors */
    if (sci_serial_in(base, regtype, SCxSR) & SCIF_ERRORS) {
        sci_serial_out(base, regtype, SCxSR, ~SCIF_ERRORS);
    }

    if (sci_serial_in(base, regtype, SCLSR) & SCLSR_ORER) {
        sci_serial_out(base, regtype, SCLSR, 0);
    }
}

struct scif_port {
    struct serial *p;
    virtual_addr_t base;
    uint64_t       regtype;
    bool           skip_baudrate_config;
    uint32_t       baudrate;
    uint32_t       input_clock;
    /* Clocks */
    struct clk    *clks[SCI_NUM_CLKS];
    bool           use_internal_clock;
    uint32_t       irq;
    uint16_t       mask;
};

/**
 * @brief SCIF 中断处理程序
 *
 * @details 读 SCSCR 与 SCxSR（去掉 TEND 位）得到待处理状态；若发送中断
 *          未使能（SCSCR_TIE 为 0）则忽略 TDFE 位。随后循环处理：
 *          1. 排空 RX FIFO，逐字节通过 serial_rx 投递给串口框架；
 *          2. 清除 SCxSR 中的错误位与 SCLSR 的溢出位；
 *          3. 重新读取状态，直到没有待处理标志为止。
 *
 * @param[in] irq_no 中断号（本实现未使用）
 * @param[in] dev 指向 struct scif_port
 *
 * @return 恒为 VMM_IRQ_HANDLED
 */

static vmm_irq_return_t scif_irq_handler(int irq_no, void *dev)
{
    uint8_t           ch;
    uint16_t          ctrl, status;
    struct scif_port *port    = (struct scif_port *)dev;
    virtual_addr_t    base    = port->base;
    uint64_t          regtype = port->regtype;

    ctrl                      = sci_serial_in(base, regtype, SCSCR);
    status                    = sci_serial_in(base, regtype, SCxSR) & ~SCFSR_TEND;

    /* Ignore next flag if TX Interrupt is disabled */
    if (!(ctrl & SCSCR_TIE)) {
        status &= ~SCFSR_TDFE;
    }

    while (status != 0) {
        /* Pull-out bytes from RX FIFO */
        while (scif_lowlevel_can_getc(base, regtype)) {
            ch = scif_lowlevel_getc(base, regtype);
            serial_rx(port->p, &ch, 1);
        }

        /* Error Interrupt */
        if (sci_serial_in(base, regtype, SCxSR) & SCIF_ERRORS) {
            sci_serial_out(base, regtype, SCxSR, ~SCIF_ERRORS);
        }

        if (sci_serial_in(base, regtype, SCLSR) & SCLSR_ORER) {
            sci_serial_out(base, regtype, SCLSR, 0);
        }

        ctrl   = sci_serial_in(base, regtype, SCSCR);
        status = sci_serial_in(base, regtype, SCxSR) & ~SCFSR_TEND;

        /* Ignore next flag if TX Interrupt is disabled */
        if (!(ctrl & SCSCR_TIE)) {
            status &= ~SCFSR_TDFE;
        }
    }

    return VMM_IRQ_HANDLED;
}

/**
 * @brief SCIF 发送回调，供串口框架写出数据
 *
 * @details 逐字节检查发送通路是否可写，可写则写入；不可写时提前退出，
 *          返回值可能小于 len。
 *
 * @param[in] p 串口实例，用于取出 tx private（struct scif_port）
 * @param[in] src 待发送数据
 * @param[in] len 待发送字节数
 *
 * @return 实际写出的字节数
 */

static uint32_t scif_tx(struct serial *p, uint8_t *src, size_t len)
{
    uint32_t          i;
    struct scif_port *port = serial_tx_private(p);

    for (i = 0; i < len; i++) {
        if (!scif_lowlevel_can_putc(port->base, port->regtype)) {
            break;
        }

        scif_lowlevel_putc(port->base, port->regtype, src[i]);
    }

    return i;
}

/**
 * @brief 获取并使能 SCIF 所需的全部时钟
 *
 * @details 依次按 "fck"/"sck"/"brg_int"/"scif_clock" 取时钟（HSCIF 类型的
 *          "sck" 改名为 "hsck"）；遇到 PROBE_DEFER 立即返回该错误。
 *          对 fck 额外兼容旧名 "sci_ick" 与全局的 "peripheral_clock"。
 *          取到的时钟保存到 clks 数组，最后统一 clock_prepare_enable。
 *
 * @param[out] sci_port 端口结构，clks 数组被填充
 * @param[in] dev 设备模型中的 SCIF 设备
 *
 * @return 0 表示成功；需要延迟 probe 时返回 VMM_ERR_PROBE_DEFER
 */

static int sci_init_clocks(struct scif_port *sci_port, vmm_device_t *dev)
{
    const char *clock_names[] = {
        [SCI_FCK]      = "fck",
        [SCI_SCK]      = "sck",
        [SCI_BRG_INT]  = "brg_int",
        [SCI_SCIF_CLK] = "scif_clock",
    };
    struct clk *clk;
    uint32_t    i;

    if (sci_port->regtype == SCIx_HSCIF_REGTYPE) {
        clock_names[SCI_SCK] = "hsck";
    }

    for (i = 0; i < SCI_NUM_CLKS; i++) {
        clk = devm_clock_get(dev, clock_names[i]);

        if (VMM_PTR_ERR(clk) == VMM_ERR_PROBE_DEFER) {
            return VMM_ERR_PROBE_DEFER;
        }

        if (VMM_IS_ERR(clk) && i == SCI_FCK) {
            /*
             * "fck" used to be called "sci_ick", and we need to
             * maintain DT backward compatibility.
             */
            clk = devm_clock_get(dev, "sci_ick");

            if (VMM_PTR_ERR(clk) == VMM_ERR_PROBE_DEFER) {
                return VMM_ERR_PROBE_DEFER;
            }

            if (!VMM_IS_ERR(clk)) {
                goto found;
            }

            /*
             * Not all SH platforms declare a clock lookup entry
             * for SCI devices, in which case we need to get the
             * global "peripheral_clock" clock.
             */
            clk = devm_clock_get(dev, "peripheral_clock");

            if (!VMM_IS_ERR(clk)) {
                goto found;
            }

            vmm_lerror("scif", "failed to get %s (%ld)\n", clock_names[i], VMM_PTR_ERR(clk));
            return VMM_PTR_ERR(clk);
        }

    found:

        if (VMM_IS_ERR(clk)) {
            vmm_lerror("scif", "failed to get %s (%ld)\n", clock_names[i], VMM_PTR_ERR(clk));
        }

        sci_port->clks[i] = VMM_IS_ERR(clk) ? NULL : clk;
    }

    for (i = 0; i < SCI_NUM_CLKS; i++) {
        clock_prepare_enable(sci_port->clks[i]);
    }

    return 0;
}

/**
 * @brief SCIF 驱动 probe
 *
 * @details 实现要点：
 *          1. 通过 vmm_platform_match_nodeid 取匹配项，其 data 字段即
 *             寄存器映射类型 regtype；
 *          2. 分配端口结构并申请寄存器映射，读取 "baudrate"（默认
 *             115200）与输入时钟，时钟缺失时置 skip_baudrate_config；
 *             设备树存在 "clock-internal" 属性时置 use_internal_clock；
 *          3. 解析并注册中断，初始化时钟，调用底层初始化；
 *          4. 以 256 字节接收 FIFO 创建串口实例并保存 dev->private；
 *          5. 置 SCSCR 的 RIE/REIE 打开接收与错误中断。
 *          失败路径按 free_irq / free_reg / free_port 逆序回收资源。
 *
 * @param[in] dev 设备模型中的 SCIF 设备
 *
 * @return VMM_OK 表示成功，否则为负错误码
 *
 * @note 调用 sci_init_clocks 时未检查其返回值，即使时钟尚未就绪
 *       （VMM_ERR_PROBE_DEFER）也会继续初始化。
 */

static int scif_driver_probe(vmm_device_t *dev)
{
    int                                  rc;
    struct scif_port                    *port;
    const struct vmm_device_tree_nodeid *devid;

    devid = vmm_platform_match_nodeid(dev);

    if (!devid) {
        rc = VMM_ERR_NODEV;
        goto free_nothing;
    }

    port = vmm_zalloc(sizeof(struct scif_port));

    if (!port) {
        rc = VMM_ERR_NOMEM;
        goto free_nothing;
    }

    rc = vmm_device_tree_request_regmap(dev->of_node, &port->base, 0, "SCIF UART");

    if (rc) {
        goto free_port;
    }

    if (vmm_device_tree_read_u32(dev->of_node, "baudrate", &port->baudrate)) {
        port->baudrate = 115200;
    }

    rc = vmm_device_tree_clock_frequency(dev->of_node, &port->input_clock);

    if (rc) {
        port->skip_baudrate_config = TRUE;
    } else {
        port->skip_baudrate_config = FALSE;
    }

    if (vmm_device_tree_getattr(dev->of_node, "clock-internal")) {
        port->use_internal_clock = TRUE;
    } else {
        port->use_internal_clock = FALSE;
    }

    port->irq = vmm_device_tree_irq_parse_map(dev->of_node, 0);

    if (!port->irq) {
        rc = VMM_ERR_NODEV;
        goto free_reg;
    }

    if ((rc = vmm_host_irq_register(port->irq, dev->name, scif_irq_handler, port))) {
        goto free_reg;
    }

    port->regtype = SCI_OF_REGTYPE(devid->data);

    /* initialize clocks */
    sci_init_clocks(port, dev);

    /* Call low-level init function */
    scif_lowlevel_init(port->base, port->regtype, port->skip_baudrate_config, port->baudrate, port->input_clock, port->use_internal_clock);

    /* Create Serial Port */
    port->p = serial_create(dev, 256, scif_tx, port);

    if (VMM_IS_ERR_OR_NULL(port->p)) {
        rc = VMM_PTR_ERR(port->p);
        goto free_irq;
    }

    /* Save port pointer */
    dev->private = port;

    /* Enable RX and Error interrupts */
    port->mask   = sci_serial_in(port->base, port->regtype, SCSCR);
    port->mask |= (SCSCR_RIE | SCSCR_REIE);
    sci_serial_out(port->base, port->regtype, SCSCR, port->mask);

    return VMM_OK;

free_irq:
    vmm_host_irq_unregister(port->irq, port);
free_reg:
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
free_port:
    vmm_free(port);
free_nothing:
    return rc;
}

/**
 * @brief SCIF 驱动 remove
 *
 * @details 清除 SCSCR 中的 RIE/REIE 屏蔽接收与错误中断，再依次销毁串口
 *          实例、注销中断、释放寄存器映射与端口结构，并把 dev->private
 *          置空。
 *
 * @param[in] dev 设备模型中的 SCIF 设备
 *
 * @return 恒为 VMM_OK；dev->private 为空时直接返回
 */

static int scif_driver_remove(vmm_device_t *dev)
{
    struct scif_port *port = dev->private;

    if (!port) {
        return VMM_OK;
    }

    /* Mask RX and Error interrupts */
    port->mask &= ~(SCSCR_RIE | SCSCR_REIE);
    sci_serial_out(port->base, port->regtype, SCSCR, port->mask);

    /* Free-up resources */
    serial_destroy(port->p);
    vmm_host_irq_unregister(port->irq, port);
    vmm_device_tree_regunmap_release(dev->of_node, port->base, 0);
    vmm_free(port);
    dev->private = NULL;

    return VMM_OK;
}

static struct vmm_device_tree_nodeid scif_devid_table[] = {
    /* Generic types */
    {
     .compatible = "renesas,scif",
     .data       = SCI_OF_DATA(SCIx_SH4_SCIF_BRG_REGTYPE),
     },
    {
     .compatible = "renesas,scifa",
     .data       = SCI_OF_DATA(SCIx_SCIFA_REGTYPE),
     },
    {/* end of list */},
};

static vmm_driver_t scif_driver = {
    .name        = "scif_serial",
    .match_table = scif_devid_table,
    .probe       = scif_driver_probe,
    .remove      = scif_driver_remove,
};

/**
 * @brief 模块初始化：注册 SCIF 设备驱动
 *
 * @details 匹配表包含 "renesas,scif"（对应 SH4 SCIF+BRG 寄存器布局）与
 *          "renesas,scifa"（对应 SCIFA 寄存器布局）。
 *
 * @return 注册结果，VMM_OK 表示成功
 */

static int __init scif_driver_init(void)
{
    return vmm_device_driver_register_driver(&scif_driver);
}

/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */











static void __exit scif_driver_exit(void)
{
    vmm_device_driver_unregister_driver(&scif_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
