/**
 * @file drivers/include/drv/serial/bcm283x_mu.h
 * @brief 中文简要说明
 */

#ifndef __BCM283X_MU_H__
#define __BCM283X_MU_H__

#include <vmm_types.h>

#define BCM283X_MU_IO               0x00
#define BCM283X_MU_IER              0x04
#define BCM283X_MU_IIR              0x08
#define BCM283X_MU_LCR              0x0c
#define BCM283X_MU_MCR              0x10
#define BCM283X_MU_LSR              0x14
#define BCM283X_MU_MSR              0x18
#define BCM283X_MU_SCRATCH          0x1c
#define BCM283X_MU_CNTL             0x20
#define BCM283X_MU_STAT             0x24
#define BCM283X_MU_BAUD             0x28

#define BCM283X_MU_IER_TX_INTERRUPT (1 << 1)
#define BCM283X_MU_IER_RX_INTERRUPT (1 << 0)

#define BCM283X_MU_IIR_RX_INTERRUPT (1 << 2)
#define BCM283X_MU_IIR_TX_INTERRUPT (1 << 1)
#define BCM283X_MU_IIR_FLUSH        0xc6

#define BCM283X_MU_LCR_7BIT         2
#define BCM283X_MU_LCR_8BIT         3

#define BCM283X_MU_LSR_TX_IDLE      (1 << 6)
#define BCM283X_MU_LSR_TX_EMPTY     (1 << 5)
#define BCM283X_MU_LSR_RX_OVERRUN   (1 << 1)
#define BCM283X_MU_LSR_RX_READY     (1 << 0)

#define BCM283X_MU_CNTL_RX_ENABLE   (1 << 0)
#define BCM283X_MU_CNTL_TX_ENABLE   (1 << 1)

bool    bcm283x_mu_lowlevel_can_getc(virtual_addr_t base);
uint8_t bcm283x_mu_lowlevel_getc(virtual_addr_t base);
bool    bcm283x_mu_lowlevel_can_putc(virtual_addr_t base);
void    bcm283x_mu_lowlevel_putc(virtual_addr_t base, uint8_t ch);
void    bcm283x_mu_lowlevel_init(virtual_addr_t base, bool skip_baudrate_config, uint32_t baudrate, uint32_t input_clock);

#endif /* __BCM283X_MU__ */
