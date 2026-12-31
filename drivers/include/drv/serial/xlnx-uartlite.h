/**
 * @file drivers/include/drv/serial/xlnx-uartlite.h
 * @brief 中文简要说明
 */
#ifndef __XLNX_UARTLITE_H__
#define __XLNX_UARTLITE_H__

#include <vmm_types.h>

#define UARTLITE_STAT_INTR_ENABLED       (1 << 4) /* interrupts is enabled */
#define UARTLITE_STAT_TX_FIFO_FULL       (1 << 3) /* transmit FIFO is full */
#define UARTLITE_STAT_TX_FIFO_EMPTY      (1 << 2) /* transmit FIFO is empty */
#define UARTLITE_STAT_RX_FIFO_FULL       (1 << 1) /* receive FIFO is full */
#define UARTLITE_STAT_RX_FIFO_VALID_DATA (1 << 0) /* receive FIFO has data */

#define UARTLITE_CTRL_ENABLE_INTR        (1 << 4) /* Enable interrupt */
#define UARTLITE_CTRL_RST_RX_FIFO        (1 << 1) /* Reset/clear the receive FIFO */
#define UARTLITE_CTRL_RST_TX_FIFO        (1 << 0) /* Reset/clear the transmit FIFO */

struct xlnx_uartlite {
    uint32_t rx_fifo;
    uint32_t tx_fifo;
    uint32_t stat_reg;
    uint32_t ctrl_reg;
};

struct xlnx_uartlite_priv {
    struct serial        *p;
    struct xlnx_uartlite *regs;
    uint32_t              input_clock;
    uint32_t              irq;
};

bool    xlnx_uartlite_lowlevel_can_getc(struct xlnx_uartlite *regs);
uint8_t xlnx_uartlite_lowlevel_getc(struct xlnx_uartlite *regs);
bool    xlnx_uartlite_lowlevel_can_putc(struct xlnx_uartlite *reg);
void    xlnx_uartlite_lowlevel_putc(struct xlnx_uartlite *reg, uint8_t ch);
void    xlnx_uartlite_lowlevel_init(struct xlnx_uartlite_priv *port);

#endif /* __XLNX_UARTLITE_H__ */
