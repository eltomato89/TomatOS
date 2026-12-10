/* TomatOS - <stdlib.h> for user programs
*
*  The heap and number parsing. See stddef.h for why these headers exist.
*
*  The heap is user/lib/malloc.c on top of SYS_BRK: memory comes from the
*  kernel in 64 KiB steps, mapped and zeroed at once, and malloc() returns 0
*  when the kernel says no -- there is no overcommit and no swap, so 0 is
*  the whole story and a program should check for it. Blocks are 16-byte
*  aligned, which is what SSE wants.
*
*  No exit() here: a program ends by returning from main() or by sys_exit().
*  No errno either -- strtol() and strtoul() saturate on overflow, as the
*  standard says, and the caller who needs to know compares against the
*  limits.
*/
#ifndef __USER_STDLIB_H
#define __USER_STDLIB_H

#include "stddef.h"

void *malloc(size_t size);
void  free(void *ptr);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t size);

long          strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);

int  abs(int v);
long labs(long v);

#endif
