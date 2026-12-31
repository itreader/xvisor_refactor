/**
 * @file arch/include/arch_default_terminal.h
 * @brief 中文简要说明
 */
#ifndef _ARCH_DEFTERM_H__
#define _ARCH_DEFTERM_H__

#include <vmm_types.h>

/** Get input character from default terminal */
int arch_default_terminal_getc(uint8_t *ch);

/** Early output character to default terminal
 *  NOTE: This function is optional. The vmm_stdio implementation
 *  provides a default weak implementation of this function.
 *  NOTE: It is called before default terminal is initialized.
 */
void arch_default_terminal_early_putc(uint8_t ch);

/** Output character to default terminal */
int arch_default_terminal_putc(uint8_t ch);

/** Initialize default terminal */
int arch_default_terminal_init(void);

#endif
