/**
 * @file tests/common/basic/serial/uart8250.h
 * @brief 中文简要说明
 */

#ifndef __UART8250_H_
#define __UART8250_H_

#include <arch_types.h>

bool uart8250_can_getc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width);

char uart8250_getc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width);

void uart8250_putc(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, char ch);

void uart8250_init(virtual_addr_t base, uint32_t reg_shift, uint32_t reg_width, uint32_t baudrate, uint32_t input_clock);

#endif /* __UART8250_H_ */
