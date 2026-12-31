/**
 * @file libs/include/libs/stringlib.h
 * @brief 中文简要说明
 */
#ifndef __STRINGLIB_H__
#define __STRINGLIB_H__

#include <arch_config.h>
#include <libs/ctype.h>
#include <vmm_types.h>

/** Some of the string APIs (e.g. memset(), memcpy(), etc) can be
 *  optionally implemented in arch code by specifying #define ARCH_HAS_XXXX
 *  in arch_config.h where xxxx() would be the string API
 *
 *  Usually the arch dependent functions would have arch_ prefix
 *  but in this case we cannot uses this prefix for arch implementation
 *  of string APIs because GCC generates implicity calls to some of the
 *  string APIs such as memcpy, memset, memzero, etc.
 */

size_t strlen(const char *s);

size_t strnlen(const char *s, size_t n);

char *strcpy(char *dest, const char *src);

char *strncpy(char *dest, const char *src, size_t n);

size_t strlcpy(char *dest, const char *src, size_t n);

char *strcat(char *dest, const char *src);

char *strncat(char *dest, const char *src, size_t n);

size_t strlcat(char *dest, const char *src, size_t n);

int strcmp(const char *a, const char *b);

int strncmp(const char *a, const char *b, size_t n);

int strcasecmp(const char *s1, const char *s2);

int strncasecmp(const char *a, const char *b, size_t n);

char *strchr(const char *s, int c);

char *strrchr(const char *s, int c);

char *strnchr(const char *s, size_t n, int c);

const char *strstr(const char *string, const char *substring);

void str2lower(char *s);

void str2upper(char *s);

int atoi(const char *s);

long strtol(const char *s, char **endptr, int base);

long long strtoll(const char *s, char **endptr, int base);

uint64_t strtoul(const char *s, char **endptr, int base);

uint64_t strtoull(const char *s, char **endptr, int base);

int str2ipaddr(unsigned char *ipaddr, const char *str);

char *strpbrk(const char *cs, const char *ct);

char *strsep(char **s, const char *ct);

void *memcpy(void *dest, const void *src, size_t count);

void *memcpy_toio(void *dest, const void *src, size_t count);

void *memcpy_fromio(void *dest, const void *src, size_t count);

void *memmove(void *dest, const void *src, size_t count);

void *memset(void *dest, int c, size_t count);

void *memset_io(void *dest, int c, size_t count);

int memcmp(const void *s1, const void *s2, size_t count);

void *memchr(const void *s, int c, size_t n);

char *skip_spaces(const char *str);

size_t strspn(const char *s, const char *accept);

size_t strcspn(const char *s, const char *reject);

char *strtok_r(char *str, const char *delim, char **context);

int u64_to_size_str(uint64_t val, char *out, size_t out_len);

int match_string(const char *const *array, size_t n, const char *string);

int sscanf(const char *buf, const char *fmt, ...);

#endif /* __STRINGLIB_H__ */
