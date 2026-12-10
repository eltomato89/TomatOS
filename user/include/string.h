/* TomatOS - <string.h> for user programs
*
*  The string and memory functions, under the standard header name. The ones
*  every program had already are in user/lib/lib.c and lib.h explains them;
*  the rest are in user/lib/libc.c and arrived with ported code. See
*  stddef.h for why these headers exist.
*
*  Missing on purpose: strcpy, strcat and strncpy. strlcpy() is the copy
*  offered, and lib.h says why.
*/
#ifndef __USER_STRING_H
#define __USER_STRING_H

#include "stddef.h"

void  *memcpy(void *dst, const void *src, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
void  *memset(void *dst, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
void  *memchr(const void *s, int c, size_t n);

size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *haystack, const char *needle);
size_t strlcpy(char *dst, const char *src, size_t size);

/* Case-insensitive in ASCII only, which is what a protocol header or a host
*  name needs and all this library knows about case. */
int    strcasecmp(const char *a, const char *b);
int    strncasecmp(const char *a, const char *b, size_t n);

#endif
