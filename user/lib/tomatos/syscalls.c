/* TomatOS - libtomatos, the system interface newlib calls
*  Desc: read, write, sbrk, _exit and the rest of newlib's "system calls".
*
*  newlib's i686-elf target supplies the C library and leaves the operating
*  system out: wherever it needs one, its reentrant wrappers (_read_r and
*  friends in libc/reent) call a function of the plain POSIX name -- read,
*  write, open, sbrk, fstat ... -- and expect somebody else to define it.
*  This is that somebody. The same functions are what a program calling
*  read() or getpid() itself reaches, so there is one implementation of
*  each, not a newlib one and a POSIX one.
*
*  What the kernel can do TODAY is little: print a string, read a key, move
*  the heap's break, exit, and say the task's id. File descriptors, files by
*  descriptor, directories, a working directory and processes that can be
*  waited for arrive with the kernel's POSIX subset. Until then every call
*  that needs one of those fails honestly, with ENOSYS -- "this system does
*  not have that call" -- rather than pretending: a program that checks for
*  errors then says why it cannot work, and nltest's file tests skip
*  themselves on exactly that errno.
*
*  Errors are reported the newlib way: errno set, -1 returned. errno here is
*  newlib's, _REENT->_errno; the single-threaded build has one _REENT, so
*  there is nothing for the wrappers to copy between.
*/
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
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

/* The kernel's SYS_E* codes, user/include/syscall.h, as errno values. The
*  kernel's numbers are its own and small; errno's are newlib's (sys/errno.h).
*  Anything not listed is a code newer than this table, and EIO is the
*  honest "something below failed". */
int __tomatos_sysfail(int sysret)
{
	int err;

	switch(sysret)
	{
	case SYS_ENOSYS:     err = ENOSYS;     break;
	case SYS_EFAULT:     err = EFAULT;     break;
	case SYS_ENOENT:     err = ENOENT;     break;
	case SYS_EIO:        err = EIO;        break;
	case SYS_EINVAL:     err = EINVAL;     break;
	case SYS_ENOMEM:     err = ENOMEM;     break;
	case SYS_ENETDOWN:   err = ENETDOWN;   break;
	case SYS_ETIMEDOUT:  err = ETIMEDOUT;  break;
	case SYS_ECONNRESET: err = ECONNRESET; break;
	case SYS_EEXIST:     err = EEXIST;     break;
	case SYS_EROFS:      err = EROFS;      break;
	case SYS_ENOSPC:     err = ENOSPC;     break;
	case SYS_ENODEV:     err = ENODEV;     break;
	case SYS_EBUSY:      err = EBUSY;      break;
	case SYS_EAGAIN:     err = EAGAIN;     break;
	default:             err = EIO;        break;
	}

	return __tomatos_fail(err);
}

/* ------------------------------------------------------------------ */
/* Descriptors: only the console has any yet                           */
/* ------------------------------------------------------------------ */

int read(int fd, void *buf, size_t len)
{
	if(fd != 0 || !__tomatos_console_is_fd(fd)) return __tomatos_fail(EBADF);
	return __tomatos_console_read(buf, len);
}

int write(int fd, const void *buf, size_t len)
{
	if((fd != 1 && fd != 2) || !__tomatos_console_is_fd(fd))
		return __tomatos_fail(EBADF);
	return __tomatos_console_write(buf, len);
}

int close(int fd)
{
	return __tomatos_console_close(fd);
}

off_t lseek(int fd, off_t offset, int whence)
{
	(void)offset;
	(void)whence;
	if(!__tomatos_console_is_fd(fd)) return __tomatos_fail(EBADF);
	return __tomatos_fail(ESPIPE);
}

/* The console is a character device. newlib's stdio asks this when it first
*  touches a stream, and S_IFCHR together with isatty() is what makes stdout
*  line buffered rather than fully buffered -- a prompt without a newline
*  still needs an fflush(), as everywhere, but a line appears when it ends. */
int fstat(int fd, struct stat *st)
{
	if(!__tomatos_console_is_fd(fd)) return __tomatos_fail(EBADF);
	*st = (struct stat){ 0 };
	st->st_mode = S_IFCHR | 0620;
	st->st_nlink = 1;
	return 0;
}

int isatty(int fd)
{
	if(!__tomatos_console_is_fd(fd))
	{
		errno = EBADF;
		return 0;
	}
	return 1;
}

int open(const char *path, int flags, ...)
{
	(void)path;
	(void)flags;
	return __tomatos_fail(ENOSYS);
}

int fcntl(int fd, int cmd, ...)
{
	(void)fd;
	(void)cmd;
	return __tomatos_fail(ENOSYS);
}

/* ------------------------------------------------------------------ */
/* Files by name                                                       */
/* ------------------------------------------------------------------ */

int stat(const char *restrict path, struct stat *restrict st)
{
	(void)path;
	(void)st;
	return __tomatos_fail(ENOSYS);
}

int unlink(const char *path)
{
	(void)path;
	return __tomatos_fail(ENOSYS);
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
	(void)from;
	(void)to;
	return __tomatos_fail(ENOSYS);
}

int mkdir(const char *path, mode_t mode)
{
	(void)path;
	(void)mode;
	return __tomatos_fail(ENOSYS);
}

/* ------------------------------------------------------------------ */
/* Memory                                                              */
/* ------------------------------------------------------------------ */

/* newlib's malloc grows the heap with sbrk(n) and, when the top of the heap
*  is free, gives memory back with sbrk(-n). The kernel's SYS_BRK takes an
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
	unsigned long got;

	if(brk == 0)
	{
		got = sys_brk(0);
		if(SYS_BRK_FAILED(got))
		{
			errno = ENOMEM;
			return (void *)-1;
		}
		brk = got;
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

	got = sys_brk(want);
	if(SYS_BRK_FAILED(got) || got != want)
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
*  then calls this. Whatever the status, the kernel ends the task; SYS_EXIT
*  does not come back. */
void _exit(int status)
{
	sys_exit(status);
	__builtin_unreachable();
}

pid_t getpid(void)
{
	return (pid_t)sys_getpid();
}

/* There are no signals between processes yet, so the one kill() that can
*  work is a program's kill() of itself -- which is what newlib's raise()
*  does for a signal nobody has installed a handler for, and so what abort()
*  comes down to. Done the way a Unix does it: the signals whose default is
*  to do nothing do nothing, and the rest end the program, with 128 plus the
*  signal number as the status, the shells' convention for "killed by". */
int kill(pid_t pid, int sig)
{
	if(pid != getpid() && pid != 0) return __tomatos_fail(ENOSYS);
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

/* There is no signal delivery to mask. The set handed in is accepted and
*  the old one is empty, so code that blocks signals around a critical
*  section -- newlib's own db/hash does -- runs unchanged. */
int sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
	(void)how;
	(void)set;
	if(old != 0) *old = 0;
	return 0;
}

/* A TomatOS process cannot copy itself, and a program is started by the
*  kernel from a file (SYS_SPAWN), not by replacing a running image -- so
*  these two will stay ENOSYS. posix_spawn() is the way to start a program
*  once the kernel can be waited on. */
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

pid_t wait(int *status)
{
	(void)status;
	return __tomatos_fail(ENOSYS);
}
