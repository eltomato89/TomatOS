/* TomatOS - <stdio.h>
*  Desc: newlib's <stdio.h>, plus getline() and getdelim().
*
*  newlib has both functions, under the names __getline and __getdelim,
*  and its <stdio.h> declares only those ("see __getline for now"); the
*  POSIX names are left to the system's library, which on TomatOS is
*  libtomatos (misc.c). They are POSIX 2008 and in a great deal of ported
*  code, so they are declared here, after newlib's own header, which
*  #include_next fetches.
*/
#ifndef TOMATOS_STDIO_H
#define TOMATOS_STDIO_H

#include_next <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#if __POSIX_VISIBLE >= 200809
ssize_t getdelim(char **__restrict line, size_t *__restrict size, int delim,
                 FILE *__restrict stream);
ssize_t getline(char **__restrict line, size_t *__restrict size,
                FILE *__restrict stream);
#endif

#ifdef __cplusplus
}
#endif

#endif
