/**
 * @file arch/x86/board/common/include/brd_default_terminal.h
 * @brief 中文简要说明
 */

#ifndef __BRD_DEFTERM_H
#define __BRD_DEFTERM_H

#include <arch_types.h>

#define SERIAL_CONSOLE_NAME     "serial"
#define VGA_CONSOLE_NAME        "vga"
#define FB_CONSOLE_NAME         "fb"

#define SERIAL0_CONFIG_DTS_PATH "/motherboard/uart0"
#define SERIAL1_CONFIG_DTS_PATH "/motherboard/uart1"
#define VGA_CONFIG_DTS_PATH     "/motherboard/vga"
#define FB_CONFIG_DTS_PATH      "/motherboard/fb"

#define DEFAULT_CONSOLE_STR     "console=vga"

#define CONSOLE_SETUP_STR_LEN   1024

struct default_terminal_ops {
    int (*putc)(uint8_t ch);
    int (*getc)(uint8_t *ch);
    int (*init)(void);
};

typedef int (*EARLY_PUTC)(uint8_t ch);

extern EARLY_PUTC early_putc;

#endif /* __BRD_DEFTERM_H */
