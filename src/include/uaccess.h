/* TomatOS - reaching into the calling program's memory
*  Desc: The checks and copies every system call uses on a user pointer.
*
*  They live in syscall.c, next to the long argument there about why a check
*  followed by a plain read is sound on this kernel (see syscall_install()):
*  every address they accept lies in the lower three quarters of the CURRENT
*  task's own directory, which nobody but that task edits, and the task is
*  parked inside the very call doing the reading. Until v0.8 they were static
*  to that file because every handler was in it. The POSIX layer spreads the
*  handlers over several files -- proc.c, sysfile.c, syssock.c and the rest --
*  and each of them needs exactly these, so they are exported here rather
*  than copied.
*
*  The same rules hold for every caller:
*    - only for the CURRENT task's memory, from inside one of its system
*      calls. Never from the reaper, never for another task's address;
*    - check first, then copy; copy_to_user() does not check by itself;
*    - never with interrupts off for longer than the copy of a few dozen
*      bytes: a user page is always present (nothing in this kernel maps on
*      a fault), so a copy never sleeps, but a long one holds everything
*      else off.
*/
#ifndef __UACCESS_H
#define __UACCESS_H

#include <stdint.h>

/* 1 when every byte of [addr, addr+len) is mapped and reachable from ring 3
*  (and writable, if asked), else 0. len 0 is always fine. */
extern int user_range_ok(uint32_t addr, uint32_t len, int writable);

/* The length of the NUL terminated string at addr, or -1 if it is not
*  readable or has no terminator within max bytes. */
extern int user_string_len(uint32_t addr, int max);

/* Copies len bytes out to the user. The range must have been checked with
*  user_range_ok(dst, len, 1) first. */
extern void copy_to_user(uint32_t dst, const void *src, uint32_t len);

/* Copies len bytes in from the user. Checks the range itself and answers 0,
*  or -1 when it is not readable -- in which case dst is untouched. */
extern int copy_from_user(void *dst, uint32_t src, uint32_t len);

/* Copies a NUL terminated string of at most size - 1 characters into dst
*  and answers its length, or -1 when it is not readable or too long. */
extern int copy_string_from_user(uint32_t addr, char *dst, int size);

#endif
