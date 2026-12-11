/* TomatOS - libtomatos, files and descriptors beyond newlib's list
*  Desc: The <unistd.h> calls newlib's generic target does not have --
*        rmdir, chdir, getcwd, dup, ftruncate, access, ioctl -- and
*        realpath() and statvfs().
*
*  Most of these are one kernel call each and look it. The three that are
*  not say why where they are.
*/
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "tomatos.h"

int rmdir(const char *path)
{
	return __tomatos_ret(tos_rmdir(path));
}

int chdir(const char *path)
{
	return __tomatos_ret(tos_chdir(path));
}

int fsync(int fd)
{
	return __tomatos_ret(tos_fsync(fd));
}

/* The kernel takes a 32-bit length -- FAT files end at 4 GiB -- and
*  newlib's off_t is 32 bits and signed, so every non-negative length a
*  program can pass fits. */
int ftruncate(int fd, off_t length)
{
	if(length < 0) return __tomatos_fail(EINVAL);
	return __tomatos_ret(tos_ftruncate(fd, (uint32_t)length));
}

int truncate(const char *path, off_t length)
{
	int fd, r, err;

	if(length < 0) return __tomatos_fail(EINVAL);
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if(fd < 0) return -1;
	r = ftruncate(fd, length);
	err = errno;
	close(fd);
	errno = err;
	return r;
}

/* getcwd(0, 0) -- allocate as much as it takes -- is a glibc extension
*  that ported code relies on often enough to be worth the few lines. The
*  kernel answers the length without the terminator, or ERANGE. */
char *getcwd(char *buf, size_t size)
{
	int r;

	if(buf == 0)
	{
		char *tmp = malloc(TOS_PATH_MAX);

		if(tmp == 0) return 0;
		r = tos_getcwd(tmp, TOS_PATH_MAX);
		if(r < 0 || (size != 0 && (size_t)r + 1 > size))
		{
			free(tmp);
			errno = r < 0 ? -r : ERANGE;
			return 0;
		}
		buf = realloc(tmp, (size_t)r + 1);
		return buf != 0 ? buf : tmp;
	}

	if(size == 0)
	{
		errno = EINVAL;
		return 0;
	}
	r = tos_getcwd(buf, (uint32_t)size);
	if(r < 0)
	{
		errno = -r;
		return 0;
	}
	return buf;
}

/* One kernel call covers all three: newfd -1 is "the lowest free one". */
int dup(int fd)
{
	return __tomatos_ret(tos_dup(fd, -1, 0));
}

/* dup2(fd, fd) is a no-op that still checks fd, which the kernel's dup
*  would not do the POSIX way (it would refuse or close); so that case is
*  answered here. */
int dup2(int fd, int newfd)
{
	if(fd == newfd) return fcntl(fd, F_GETFD) < 0 ? -1 : fd;
	return __tomatos_ret(tos_dup(fd, newfd, 0));
}

int dup3(int fd, int newfd, int flags)
{
	if(fd == newfd || (flags & ~O_CLOEXEC) != 0) return __tomatos_fail(EINVAL);
	return __tomatos_ret(tos_dup(fd, newfd, (flags & O_CLOEXEC) ? FD_CLOEXEC : 0));
}

/* fds[0] is read from, fds[1] written to. The kernel takes O_NONBLOCK and
*  O_CLOEXEC for both ends at once; anything else is refused here, so that
*  a flag the kernel would ignore does not pass for one it honoured. */
int pipe2(int fds[2], int flags)
{
	int32_t k[2];
	int r;

	if(fds == 0) return __tomatos_fail(EFAULT);
	if((flags & ~(O_NONBLOCK | O_CLOEXEC)) != 0) return __tomatos_fail(EINVAL);
	r = tos_pipe(k, flags);
	if(r < 0) return __tomatos_fail(-r);
	fds[0] = (int)k[0];
	fds[1] = (int)k[1];
	return 0;
}

int pipe(int fds[2])
{
	return pipe2(fds, 0);
}

/* FAT has one permission, the read-only attribute, and the kernel reports
*  it in st_mode: every file and directory is rwxr-xr-x, a read-only one
*  without the w bits (file_fill_stat() in src/kernel/sysfile.c). Every
*  program runs as uid 0, which owns everything, so the owner's three bits
*  are the whole answer.
*
*  W_OK on a read-only file is EACCES, which is what open() for writing
*  answers for it too. Linux would let root pass here, but root on Linux
*  can then also write the file; the FAT driver refuses everybody, and an
*  access() that said yes to a write the kernel will refuse would be the
*  one answer worse than none. */
int access(const char *path, int mode)
{
	struct stat st;

	if(mode & ~(R_OK | W_OK | X_OK)) return __tomatos_fail(EINVAL);
	if(stat(path, &st) != 0) return -1;

	if(((mode & R_OK) && !(st.st_mode & S_IRUSR)) ||
	   ((mode & W_OK) && !(st.st_mode & S_IWUSR)) ||
	   ((mode & X_OK) && !(st.st_mode & S_IXUSR)))
		return __tomatos_fail(EACCES);
	return 0;
}

/* ioctl's third argument is a pointer for every request the kernel knows
*  (TCGETS and friends, TIOCGWINSZ, FIONREAD, FIONBIO), so it is taken as
*  one. */
int ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	void *arg;

	va_start(ap, request);
	arg = va_arg(ap, void *);
	va_end(ap);
	return __tomatos_ret(tos_ioctl(fd, (uint32_t)request, arg));
}

/* ------------------------------------------------------------------ */
/* realpath                                                            */
/* ------------------------------------------------------------------ */

/* The absolute path with no ".", no ".." and no doubled slashes. TomatOS
*  has no symbolic links, so this is purely lexical: the working directory
*  in front of a relative path, then the components folded one by one --
*  which is also what the kernel does with every path it is given
*  (proc_path() in src/kernel/proc.c), so the answer names exactly the file
*  the kernel would open. The result must exist, as POSIX requires.
*
*  The buffer, when the caller passes one, is PATH_MAX bytes by contract;
*  the result is never longer than TOS_PATH_MAX, which is less. */
char *realpath(const char *restrict path, char *restrict resolved)
{
	char *work, *out, *p;
	size_t len = 0;
	struct stat st;

	if(path == 0)
	{
		errno = EINVAL;
		return 0;
	}
	if(path[0] == '\0')
	{
		errno = ENOENT;
		return 0;
	}

	/* The joined input, then the result built in a second buffer. */
	work = malloc(2 * TOS_PATH_MAX);
	if(work == 0) return 0;
	out = work + TOS_PATH_MAX;

	if(path[0] == '/')
	{
		work[0] = '\0';
	}
	else if(getcwd(work, TOS_PATH_MAX) == 0)
	{
		free(work);
		return 0;
	}
	if(strlen(work) + 1 + strlen(path) + 1 > TOS_PATH_MAX)
	{
		free(work);
		errno = ENAMETOOLONG;
		return 0;
	}
	strcat(work, "/");
	strcat(work, path);

	for(p = work; *p != '\0'; )
	{
		const char *comp;
		size_t n;

		while(*p == '/') p++;
		comp = p;
		while(*p != '/' && *p != '\0') p++;
		n = (size_t)(p - comp);

		if(n == 0 || (n == 1 && comp[0] == '.')) continue;
		if(n == 2 && comp[0] == '.' && comp[1] == '.')
		{
			while(len > 0 && out[len - 1] != '/') len--;
			if(len > 0) len--;          /* the slash in front of it */
			continue;
		}
		out[len++] = '/';
		memcpy(out + len, comp, n);
		len += n;
	}
	if(len == 0) out[len++] = '/';
	out[len] = '\0';

	if(stat(out, &st) != 0)
	{
		int err = errno;

		free(work);
		errno = err;
		return 0;
	}

	if(resolved == 0)
	{
		resolved = malloc(len + 1);
		if(resolved == 0)
		{
			free(work);
			return 0;
		}
	}
	memcpy(resolved, out, len + 1);
	free(work);
	return resolved;
}

/* ------------------------------------------------------------------ */
/* statvfs                                                             */
/* ------------------------------------------------------------------ */

/* There is one mounted volume, and fsinfo() (abi.h) describes it in
*  kilobytes and its cluster size; the path is checked to exist and then
*  answered for that volume. FAT has no inode table, so the file counts are
*  0, which is what statvfs() reports for "not applicable". */
static int fill_statvfs(struct statvfs *out)
{
	tos_fsinfo fi;
	int r = tos_fsinfo_get(&fi);
	unsigned long unit;

	if(r < 0) return __tomatos_fail(-r);

	unit = fi.cluster_bytes != 0 ? fi.cluster_bytes : 512;
	memset(out, 0, sizeof *out);
	out->f_bsize   = unit;
	out->f_frsize  = unit;
	out->f_blocks  = (fsblkcnt_t)((uint64_t)fi.total_kib * 1024 / unit);
	out->f_bfree   = (fsblkcnt_t)((uint64_t)fi.free_kib * 1024 / unit);
	out->f_bavail  = out->f_bfree;
	out->f_fsid    = (unsigned long)fi.drive;
	out->f_namemax = TOS_NAME_MAX;
	return 0;
}

int statvfs(const char *restrict path, struct statvfs *restrict out)
{
	struct stat st;

	if(stat(path, &st) != 0) return -1;
	return fill_statvfs(out);
}

int fstatvfs(int fd, struct statvfs *out)
{
	struct stat st;

	if(fstat(fd, &st) != 0) return -1;
	return fill_statvfs(out);
}
