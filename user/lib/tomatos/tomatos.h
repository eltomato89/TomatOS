/* TomatOS - libtomatos, internal
*  Desc: What the files of libtomatos.a share, and the ONE place they reach
*        the kernel from.
*
*  libtomatos.a is the layer between newlib and the kernel: the functions
*  newlib's reentrant wrappers call when it needs the system -- read, write,
*  sbrk, gettimeofday and the rest, under their plain POSIX names, because
*  newlib's generic i686-elf target is built with MISSING_SYSCALL_NAMES
*  (newlib/configure.host, the default case) and so calls "read" where
*  other targets call "_read" -- and the POSIX functions newlib does not
*  have.
*
*  Every system call goes through the header included here and nowhere
*  else. Today that is the legacy user/include/syscall.h, the int 0x80
*  wrappers the old programs use; the kernel's file descriptors, cwd and the
*  rest of the POSIX subset arrive with a new ABI header, and moving to it is
*  an edit to this file and to the functions that call through it, not to
*  newlib and not to the programs.
*
*  Not installed, not seen by programs: the quotes find it next to the file
*  that includes it.
*/
#ifndef TOMATOS_LIBTOMATOS_H
#define TOMATOS_LIBTOMATOS_H

#include <errno.h>
#include <stddef.h>

/* The gate. "" so that -iquote user/include finds it; programs of the
*  newlib flavour see user/include only through quotes, so <string.h> and
*  friends there cannot shadow newlib's. */
#include "syscall.h"

/* Sets errno and answers -1: the shape every failing call here returns in.
*  A function rather than a macro so the call sites stay one line. */
int __tomatos_fail(int err);

/* A negative SYS_E* code from the kernel, turned into errno, and -1. */
int __tomatos_sysfail(int sysret);

/* The console: file descriptors 0, 1 and 2 until the kernel has a table of
*  its own. Same contracts as read() and write(); fd is 0 for reading and 1
*  or 2 for writing. console_is_fd() answers whether fd is one of the three
*  and still open. */
int __tomatos_console_is_fd(int fd);
int __tomatos_console_read(void *buf, size_t len);
int __tomatos_console_write(const void *buf, size_t len);
int __tomatos_console_close(int fd);

#endif
