/* TomatOS - libtomatos, internal
*  Desc: What the files of libtomatos.a share, and the place they reach the
*        kernel from.
*
*  libtomatos.a is the layer between newlib and the kernel: the functions
*  newlib's reentrant wrappers call when it needs the system -- read, write,
*  sbrk, gettimeofday and the rest, under their plain POSIX names, because
*  newlib's generic i686-elf target is built with MISSING_SYSCALL_NAMES
*  (newlib/configure.host, the default case) and so calls "read" where
*  other targets call "_read" -- and the POSIX functions newlib's generic
*  target does not have: directories, poll and select, termios, processes,
*  sockets and name lookup.
*
*  It is thin on purpose. The kernel's v0.8 calls (abi/tomatos/abi.h) were
*  designed for this library: their constants ARE newlib's where newlib has
*  them (abi_check.c proves it at compile time), so almost every function
*  here is "make the call, turn -errno into errno and -1". What remains is
*  conversion where the two layouts cannot agree -- newlib's struct stat
*  has 16-bit fields, its struct timespec a 32-bit tv_nsec after a 64-bit
*  tv_sec -- and the user-space halves of things the kernel deliberately
*  leaves to the library: reading directory records, PATH search, select()
*  on top of poll(), getaddrinfo() on top of a lookup of one address.
*
*  Not installed, not seen by programs: the quotes find it next to the file
*  that includes it.
*/
#ifndef TOMATOS_LIBTOMATOS_H
#define TOMATOS_LIBTOMATOS_H

#include <errno.h>
#include <stddef.h>

/* The v0.8 calls, raw: tos_open() and friends return the kernel's answer,
*  >= 0 or -TOS_Exxx, and set no errno. Found in user/include, which the
*  newlib flavour searches last (mk/newlib.mk says why last). */
#include <tomatos/sys.h>

/* The legacy calls that have no v0.8 number and are not retired: exit,
*  getpid, brk, getrandom, sysinfo, fsinfo. Their numbers and structures
*  are still only in the old user/include/syscall.h. When that header goes,
*  these six need a home in abi.h first; nothing else here uses it. */
#include "syscall.h"

/* A v0.8 result as POSIX wants it: >= 0 passes through, -TOS_Exxx becomes
*  errno and -1. The TOS_E* values are newlib's errno values, so there is
*  nothing to translate. */
static inline int __tomatos_ret(int r)
{
	if(r < 0)
	{
		errno = -r;
		return -1;
	}
	return r;
}

/* Sets errno and answers -1: the shape of every failure decided here
*  rather than by the kernel. */
int __tomatos_fail(int err);

/* A legacy SYS_E* code (-1 .. -15, user/include/syscall.h) as errno, and
*  -1. Only the legacy calls above still answer in those. */
int __tomatos_sysfail(int sysret);

/* The kernel's stat record into newlib's struct stat, field by field. -1
*  with EOVERFLOW for a size newlib's 32-bit off_t cannot hold. */
struct stat;
int __tomatos_stat_from(struct stat *st, const tos_stat *t);

#endif
