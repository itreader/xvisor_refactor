/**
 * @file tests/common/basic/basic_string.h
 * @brief 中文简要说明
 */

#ifndef __BASIC_STRING_H__
#define __BASIC_STRING_H__

#include <arch_types.h>

void    *basic_memcpy(void *dest, const void *src, uint32_t count);
void    *basic_memmove(void *dest, const void *src, uint32_t count);
void    *basic_memset(void *dest, int c, uint32_t count);
int      basic_memcmp(const void *s1, const void *s2, uint32_t count);
char    *basic_memchr(const char *p, int ch, int count);
char    *basic_strchr(const char *p, int ch);
char    *basic_strcpy(char *dest, const char *src);
char    *basic_strcat(char *dest, const char *src);
int      basic_strcmp(const char *a, const char *b);
size_t   basic_strlen(const char *s);
int      basic_str2int(char *src);
void     basic_int2str(char *dst, int src);
void     basic_ulonglong2str(char *dst, uint64_t src);
uint32_t basic_hexstr2uint(char *src);
uint64_t basic_hexstr2ulonglong(char *src);
void     basic_uint2hexstr(char *dst, uint32_t src);
void     basic_ulonglong2hexstr(char *dst, uint64_t src);
char    *basic_strrchr(const char *src, int c);

#endif /* __BASIC_STRING_H__ */
