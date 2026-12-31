/**
 * @file tests/common/basic/basic_stdio.h
 * @brief 中文简要说明
 */

#ifndef __BASIC_STDIO_H__
#define __BASIC_STDIO_H__

#include <arch_types.h>

#define __printf(a, b) __attribute__((format(printf, a, b)))

bool basic_isprintable(char ch);
void basic_putc(char ch);
bool basic_can_getc(void);
char basic_getc(void);
void basic_stdio_init(void);
void basic_puts(const char *str);
void basic_gets(char *s, int maxwidth, char endchar);
int  __printf(2, 3) basic_sprintf(char *out, const char *format, ...);
int  __printf(3, 4) basic_snprintf(char *out, uint32_t out_sz, const char *format, ...);
int  __printf(1, 2) basic_printf(const char *format, ...);

#endif /* __BASIC_STDIO_H__ */
