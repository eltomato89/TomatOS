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
*  >= 0 or -TOS_Exxx, and set no errno. Found in user/include (USER_CFLAGS
*  in the Makefile). */
#include <tomatos/sys.h>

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

/* newlib's ino_t is 16 bits; the kernel's inode numbers are 32, a
*  directory entry's sector times 16 plus its slot (src/fs/fat.c). Cut to
*  16 bits, entries 4096 sectors apart would share a number by construction
*  and the first entry of every 4096th sector would be 0, which a directory
*  entry must never be. Folded instead, the high half into the low, with 0
*  moved to 0xFFFF. Two entries can still share a number -- 16 bits cannot
*  name every entry of a large volume -- so a number is a hint, and a
*  program that must know whether two names are one file compares more than
*  st_ino. */
static inline unsigned int __tomatos_ino(uint32_t ino)
{
	uint32_t f = (ino ^ (ino >> 16)) & 0xFFFFu;

	return f != 0 ? f : 0xFFFFu;
}

/* The kernel's stat record into newlib's struct stat, field by field. -1
*  with EOVERFLOW for a size newlib's 32-bit off_t cannot hold. */
struct stat;
int __tomatos_stat_from(struct stat *st, const tos_stat *t);

#endif
