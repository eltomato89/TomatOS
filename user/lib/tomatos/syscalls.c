/* TomatOS - libtomatos, the system interface newlib calls
*  Desc: read, write, open, sbrk, _exit and the rest of newlib's "system
*        calls", on the kernel's v0.8 descriptors.
*
*  newlib's i686-elf target supplies the C library and leaves the operating
*  system out: wherever it needs one, its reentrant wrappers (_read_r and
*  friends in libc/reent) call a function of the plain POSIX name -- read,
*  write, open, sbrk, fstat ... -- and expect somebody else to define it.
*  This is that somebody. The same functions are what a program calling
*  read() or getpid() itself reaches, so there is one implementation of
*  each, not a newlib one and a POSIX one.
*
*  Descriptors are the kernel's: 0, 1 and 2 are the console in every
*  program (src/kernel/fdcon.c), and open() returns the next free number of
*  a table of TOS_OPEN_MAX. Calls whose kernel half has not been written yet
*  answer ENOSYS, which is passed on unchanged -- a program that checks for
*  errors then says why it cannot work, and nltest's file tests skip
*  themselves on exactly that errno.
*
*  errno here is newlib's, _REENT->_errno; the single-threaded build has
*  one _REENT, so there is nothing for the wrappers to copy between.
*/
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tomatos.h"

/* newlib declares _rename only as a macro over rename() in reent.h, for the
*  targets that have no _rename; with HAVE_RENAME (tools/build-newlib.sh)
*  its rename() calls this one. */
int _rename(const char *from, const char *to);

int __tomatos_fail(int err)
{
	errno = err;
	return -1;
}

/* newlib's struct stat is older than large files and wide inode numbers:
*  st_ino is 16 bits, st_dev and st_nlink too, st_size a 32-bit off_t. The
*  kernel answers in fixed 32- and 64-bit fields (tos_stat), and this is
*  where the two meet. A truncated inode number is harmless -- it is only
*  ever compared for equality within one directory, and FAT has nothing
*  better to offer anyway -- but a truncated size would make a 3 GB file
*  look like a small one, so that is EOVERFLOW, as POSIX says. */
int __tomatos_stat_from(struct stat *st, const tos_stat *t)
{
	if(t->size > LONG_MAX) return __tomatos_fail(EOVERFLOW);

	memset(st, 0, sizeof *st);
	st->st_dev     = (dev_t)t->dev;
	st->st_ino     = (ino_t)t->ino;
	st->st_mode    = (mode_t)t->mode;
	st->st_nlink   = (nlink_t)t->nlink;
	st->st_uid     = (uid_t)t->uid;
	st->st_gid     = (gid_t)t->gid;
	st->st_rdev    = (dev_t)t->rdev;
	st->st_size    = (off_t)t->size;
	st->st_atim.tv_sec  = (time_t)t->atime;
	st->st_atim.tv_nsec = (long)t->atime_nsec;
	st->st_mtim.tv_sec  = (time_t)t->mtime;
	st->st_mtim.tv_nsec = (long)t->mtime_nsec;
	st->st_ctim.tv_sec  = (time_t)t->ctime;
	st->st_ctim.tv_nsec = (long)t->ctime_nsec;
	st->st_blksize = (blksize_t)t->blksize;
	st->st_blocks  = (blkcnt_t)t->blocks;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */

/* One call moves at most TOS_IO_MAX bytes, and a short count is a normal
*  answer (abi.h). newlib's stdio loops on short writes and reads, and so
*  does any program written for POSIX, so nothing is looped here. */
int read(int fd, void *buf, size_t len)
{
	return __tomatos_ret(tos_read(fd, buf, (uint32_t)len));
}

int write(int fd, const void *buf, size_t len)
{
	return __tomatos_ret(tos_write(fd, buf, (uint32_t)len));
}

/* The mode is read only when O_CREAT says there is one, as the variadic
*  prototype requires: a caller that passed two arguments has nothing in
*  the third slot. */
int open(const char *path, int flags, ...)
{
	int mode = 0;

	if(flags & O_CREAT)
	{
		va_list ap;

		va_start(ap, flags);
		mode = va_arg(ap, int);
		va_end(ap);
	}
	return __tomatos_ret(tos_open(path, flags, mode));
}

int close(int fd)
{
	return __tomatos_ret(tos_close(fd));
}

/* The kernel takes the offset in and hands the new position back through
*  the same 64-bit slot. newlib's off_t is 32 bits; a position beyond it is
*  EOVERFLOW -- and has then been set, which POSIX allows and which is no
*  worse than the alternative of seeking somewhere the caller did not ask
*  for. */
off_t lseek(int fd, off_t offset, int whence)
{
	int64_t pos = offset;
	int r = tos_lseek(fd, &pos, whence);

	if(r < 0) return __tomatos_ret(r);
	if(pos > LONG_MAX) return __tomatos_fail(EOVERFLOW);
	return (off_t)pos;
}

int fstat(int fd, struct stat *st)
{
	tos_stat t;
	int r = tos_fstat(fd, &t);

	if(r < 0) return __tomatos_ret(r);
	return __tomatos_stat_from(st, &t);
}

int stat(const char *restrict path, struct stat *restrict st)
{
	tos_stat t;
	int r = tos_path_stat(path, &t);

	if(r < 0) return __tomatos_ret(r);
	return __tomatos_stat_from(st, &t);
}

/* There are no symbolic links, so lstat() is stat(). */
int lstat(const char *restrict path, struct stat *restrict st)
{
	return stat(path, st);
}

/* A terminal is what answers TCGETS -- the console does (src/kernel/tty.c),
*  and newlib decides from isatty(1) whether stdout is line-buffered. */
int isatty(int fd)
{
	tos_termios t;
	int r = tos_ioctl(fd, TOS_TCGETS, &t);

	if(r == 0) return 1;

	errno = (r == -TOS_EBADF) ? EBADF : ENOTTY;
	return 0;
}

/* Every command takes an int or nothing: F_DUPFD and F_DUPFD_CLOEXEC the
*  lowest number to use, F_SETFD and F_SETFL the flags. Reading an int that
*  was not passed is what every C library does here; the kernel ignores it
*  for the commands that take none. */
int fcntl(int fd, int cmd, ...)
{
	va_list ap;
	int arg;

	va_start(ap, cmd);
	arg = va_arg(ap, int);
	va_end(ap);
	return __tomatos_ret(tos_fcntl(fd, cmd, arg));
}

/* ------------------------------------------------------------------ */
/* Files by name                                                       */
/* ------------------------------------------------------------------ */

int unlink(const char *path)
{
	return __tomatos_ret(tos_unlink(path));
}

/* Not "not yet": FAT has no hard links, a file is exactly one directory
*  entry, so there is nothing a later kernel could do here. EMLINK -- "too
*  many links" -- is what POSIX has for a file system that cannot add one. */
int link(const char *from, const char *to)
{
	(void)from;
	(void)to;
	return __tomatos_fail(EMLINK);
}

int _rename(const char *from, const char *to)
{
	return __tomatos_ret(tos_rename(from, to));
}

int mkdir(const char *path, mode_t mode)
{
	return __tomatos_ret(tos_mkdir(path, (int)mode));
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* newlib's malloc grows the heap with sbrk(n) and, when the top of the heap
*  is free, gives memory back with sbrk(-n). The kernel's brk() takes an
*  address and answers the break it set, so this keeps the current break and
*  converts: the first call asks the kernel where the break is (brk(0)), and
*  from then on the break is known here. The kernel maps fresh, zeroed pages
*  as the break rises and unmaps them as it falls.
*
*  A failure is ENOMEM and (void *)-1, which is what malloc tests for; the
*  break is then where it was. */
void *sbrk(ptrdiff_t incr)
{
	static uintptr_t brk;
	uintptr_t old, want;
	int got;

	if(brk == 0)
	{
		got = tos_brk(0);
		if(TOS_IS_ERR(got))
		{
			errno = ENOMEM;
			return (void *)-1;
		}
		brk = (uintptr_t)(uint32_t)got;
	}

	old = brk;
	if(incr == 0) return (void *)old;

	want = old + (uintptr_t)incr;

	/* Wrapped around the top or the bottom of the address space. */
	if((incr > 0 && want < old) || (incr < 0 && want > old))
	{
		errno = ENOMEM;
		return (void *)-1;
	}

	got = tos_brk((uint32_t)want);
	if(TOS_IS_ERR(got) || (uintptr_t)(uint32_t)got != want)
	{
		errno = ENOMEM;
		return (void *)-1;
	}

	brk = want;
	return (void *)old;
}

/* ------------------------------------------------------------------ */
/* The process                                                         */
/* ------------------------------------------------------------------ */

/* exit() in newlib runs the atexit handlers, flushes and closes stdio, and
*  then calls this. The kernel closes the descriptors and ends the task;
*  exit() does not come back. */
void _exit(int status)
{
	tos_exit(status);
	__builtin_unreachable();
}

pid_t getpid(void)
{
	return (pid_t)tos_getpid();
}

/* kill() is the kernel's (src/kernel/sysproc.c): it ends the target, and
*  the parent's waitpid() sees WIFSIGNALED with the signal. newlib's raise()
*  ends up here for a signal nobody installed a handler for, which is what
*  abort() comes down to. The fallback below only runs on a kernel without
*  the call (ENOSYS): the signals whose default is to do nothing do
*  nothing, and the rest end the program with 128 plus the signal number,
*  the shells' convention for "killed by". */
int kill(pid_t pid, int sig)
{
	int r = tos_kill(pid, sig);

	if(r != -TOS_ENOSYS || (pid != getpid() && pid != 0))
		return __tomatos_ret(r);

	if(sig < 0 || sig >= NSIG) return __tomatos_fail(EINVAL);

	switch(sig)
	{
	case 0:          /* "does it exist": it does */
	case SIGCHLD:
	case SIGURG:
	case SIGWINCH:
	case SIGCONT:
		return 0;
	default:
		_exit(128 + sig);
	}
}

/* There is no asynchronous signal delivery to mask. The set handed in is
*  accepted and the old one is empty, so code that blocks signals around a
*  critical section -- newlib's own db/hash does -- runs unchanged. */
int sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
	(void)how;
	(void)set;
	if(old != 0) *old = 0;
	return 0;
}

/* A TomatOS process cannot copy itself, and a program is started by the
*  kernel from a file (spawnv), not by replacing a running image -- so these
*  two stay ENOSYS. posix_spawn() is the way to start a program. */
pid_t fork(void)
{
	return __tomatos_fail(ENOSYS);
}

int execve(const char *path, char *const argv[], char *const envp[])
{
	(void)path;
	(void)argv;
	(void)envp;
	return __tomatos_fail(ENOSYS);
}
