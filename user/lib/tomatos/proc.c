/* TomatOS - libtomatos, processes and the system
*  Desc: posix_spawn(), waitpid(), the user and group ids, uname() and
*        sysconf().
*
*  A TomatOS process is started from a file by the kernel (spawnv): there is
*  no fork() to copy the parent and no exec() to replace it, so the POSIX
*  interface that fits is posix_spawn(). The kernel takes a path, an argv,
*  an envp and up to three descriptors to install as the child's 0, 1 and 2
*  (tos_spawn_opts); everything else a program may ask posix_spawn() for is
*  expressed in those terms here, or refused with an honest error.
*/
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tomatos.h"

pid_t waitpid(pid_t pid, int *status, int options)
{
	return (pid_t)__tomatos_ret(tos_waitpid((int)pid, status, options));
}

/* newlib's wait() is reached through _wait_r, which calls this. */
pid_t wait(int *status)
{
	return waitpid(-1, status, 0);
}

pid_t getppid(void)
{
	return (pid_t)tos_getppid();
}

/* Every program runs as the one user there is, and that user is root:
*  FAT has no owners to check against. */
uid_t getuid(void)  { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void)  { return 0; }
gid_t getegid(void) { return 0; }

/* ------------------------------------------------------------------ */
/* posix_spawn                                                         */
/* ------------------------------------------------------------------ */

/* The file actions, as recorded. Applied in order at spawn time to a model
*  of the child's descriptors 0..2 (spawn_plan below), because that is all
*  the kernel lets the parent decide. */
enum { ACT_OPEN, ACT_DUP2, ACT_CLOSE };

struct spawn_action
{
	int   kind;
	int   fd;
	int   newfd;          /* ACT_DUP2: the target                     */
	int   oflag;          /* ACT_OPEN                                 */
	mode_t mode;
	char *path;           /* ACT_OPEN, owned                          */
};

struct __posix_spawn_file_actions
{
	int                  count;
	int                  cap;
	struct spawn_action *v;
};

struct __posix_spawnattr
{
	short    flags;
	pid_t    pgroup;
	sigset_t sigmask;
	sigset_t sigdefault;
};

int posix_spawn_file_actions_init(posix_spawn_file_actions_t *fa)
{
	struct __posix_spawn_file_actions *p = calloc(1, sizeof *p);

	if(p == 0) return ENOMEM;
	*fa = p;
	return 0;
}

int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *fa)
{
	struct __posix_spawn_file_actions *p;
	int i;

	if(fa == 0 || *fa == 0) return EINVAL;
	p = *fa;
	for(i = 0; i < p->count; i++) free(p->v[i].path);
	free(p->v);
	free(p);
	*fa = 0;
	return 0;
}

static int add_action(posix_spawn_file_actions_t *fa, const struct spawn_action *a)
{
	struct __posix_spawn_file_actions *p;

	if(fa == 0 || *fa == 0) return EINVAL;
	if(a->fd < 0 || a->fd >= TOS_OPEN_MAX) return EBADF;
	p = *fa;
	if(p->count == p->cap)
	{
		int cap = p->cap ? p->cap * 2 : 4;
		struct spawn_action *v = realloc(p->v, (size_t)cap * sizeof *v);

		if(v == 0) return ENOMEM;
		p->v = v;
		p->cap = cap;
	}
	p->v[p->count++] = *a;
	return 0;
}

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *restrict fa,
                                     int fd, const char *restrict path,
                                     int oflag, mode_t mode)
{
	struct spawn_action a = { ACT_OPEN, fd, -1, oflag, mode, 0 };
	int r;

	a.path = strdup(path);
	if(a.path == 0) return ENOMEM;
	r = add_action(fa, &a);
	if(r != 0) free(a.path);
	return r;
}

int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *fa,
                                     int fd, int newfd)
{
	struct spawn_action a = { ACT_DUP2, fd, newfd, 0, 0, 0 };

	if(newfd < 0 || newfd >= TOS_OPEN_MAX) return EBADF;
	return add_action(fa, &a);
}

int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *fa, int fd)
{
	struct spawn_action a = { ACT_CLOSE, fd, -1, 0, 0, 0 };

	return add_action(fa, &a);
}

int posix_spawnattr_init(posix_spawnattr_t *at)
{
	struct __posix_spawnattr *p = calloc(1, sizeof *p);

	if(p == 0) return ENOMEM;
	*at = p;
	return 0;
}

int posix_spawnattr_destroy(posix_spawnattr_t *at)
{
	if(at == 0 || *at == 0) return EINVAL;
	free(*at);
	*at = 0;
	return 0;
}

int posix_spawnattr_getflags(const posix_spawnattr_t *restrict at,
                             short *restrict flags)
{
	*flags = (*at)->flags;
	return 0;
}

int posix_spawnattr_setflags(posix_spawnattr_t *at, short flags)
{
	if(flags & ~(POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETPGROUP |
	             POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SETSCHEDULER |
	             POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK))
		return EINVAL;
	(*at)->flags = flags;
	return 0;
}

int posix_spawnattr_getpgroup(const posix_spawnattr_t *restrict at,
                              pid_t *restrict pgroup)
{
	*pgroup = (*at)->pgroup;
	return 0;
}

int posix_spawnattr_setpgroup(posix_spawnattr_t *at, pid_t pgroup)
{
	(*at)->pgroup = pgroup;
	return 0;
}

int posix_spawnattr_getsigmask(const posix_spawnattr_t *restrict at,
                               sigset_t *restrict set)
{
	*set = (*at)->sigmask;
	return 0;
}

int posix_spawnattr_setsigmask(posix_spawnattr_t *restrict at,
                               const sigset_t *restrict set)
{
	(*at)->sigmask = *set;
	return 0;
}

int posix_spawnattr_getsigdefault(const posix_spawnattr_t *restrict at,
                                  sigset_t *restrict set)
{
	*set = (*at)->sigdefault;
	return 0;
}

int posix_spawnattr_setsigdefault(posix_spawnattr_t *restrict at,
                                  const sigset_t *restrict set)
{
	(*at)->sigdefault = *set;
	return 0;
}

/* What the file actions come to, in the kernel's terms.
*
*  child[n] is the caller's descriptor that becomes the child's n (0..2),
*  or -1 for "inherit n as it is". A dup2 onto 0..2 sets it -- from the
*  model, so dup2(1, 2) after dup2(p, 1) gives the child p as its 2, as the
*  same two calls would in a forked child. An open onto 0..2 is done here,
*  in the caller, close-on-exec so that only the remapping reaches the
*  child, and closed again after the spawn. A close of a descriptor above 2
*  is done by marking it close-on-exec for the duration of the spawn and
*  restoring its flag afterwards: the child does not get it and the caller
*  keeps it, which is the whole effect a close in a forked child has.
*
*  What cannot be expressed is refused with ENOTSUP before anything is
*  started: a dup2 or open onto a descriptor above 2 (the kernel installs
*  only 0..2) and a close of 0..2 (a child always has all three). */
struct spawn_plan
{
	int child[3];
	int opened[TOS_OPEN_MAX]; /* descriptors to close after the spawn;
	                          *  open() fails with EMFILE before this fills */
	int nopened;
	int marked[TOS_OPEN_MAX]; /* descriptors marked, to restore            */
	int nmarked;
};

static void plan_undo(struct spawn_plan *pl)
{
	while(pl->nopened > 0) close(pl->opened[--pl->nopened]);
	while(pl->nmarked > 0) fcntl(pl->marked[--pl->nmarked], F_SETFD, 0);
}

static int plan_build(struct spawn_plan *pl, const posix_spawn_file_actions_t *fa)
{
	const struct __posix_spawn_file_actions *p;
	int i;

	pl->child[0] = pl->child[1] = pl->child[2] = -1;
	pl->nopened = 0;
	pl->nmarked = 0;
	if(fa == 0 || *fa == 0) return 0;

	p = *fa;
	for(i = 0; i < p->count; i++)
	{
		const struct spawn_action *a = &p->v[i];
		int src, fd, flags;

		switch(a->kind)
		{
		case ACT_DUP2:
			if(a->newfd > 2) return ENOTSUP;
			src = (a->fd <= 2 && pl->child[a->fd] >= 0) ? pl->child[a->fd] : a->fd;
			if(fcntl(src, F_GETFD) < 0) return EBADF;
			pl->child[a->newfd] = src;
			break;

		case ACT_OPEN:
			if(a->fd > 2) return ENOTSUP;
			fd = open(a->path, a->oflag | O_CLOEXEC, a->mode);
			if(fd < 0) return errno;
			pl->opened[pl->nopened++] = fd;
			pl->child[a->fd] = fd;
			break;

		case ACT_CLOSE:
			if(a->fd <= 2) return ENOTSUP;
			flags = fcntl(a->fd, F_GETFD);
			if(flags < 0 || (flags & FD_CLOEXEC)) break;
			if(fcntl(a->fd, F_SETFD, FD_CLOEXEC) < 0) return errno;
			pl->marked[pl->nmarked++] = a->fd;
			break;
		}
	}
	return 0;
}

static int spawn_path(pid_t *pid, const char *path, const struct spawn_plan *pl,
                      const posix_spawnattr_t *at,
                      char *const argv[], char *const envp[])
{
	tos_spawn_opts opts;
	int r;

	opts.fd_in  = pl->child[0];
	opts.fd_out = pl->child[1];
	opts.fd_err = pl->child[2];
	opts.flags  = 0;
	opts.pgid   = 0;
	opts.reserved = 0;

	/* The group is set by the kernel before the child runs (spawnv()'s
	*  TOS_SPAWN_PGROUP), which is what POSIX asks of POSIX_SPAWN_SETPGROUP
	*  and what a setpgid() after the call could not promise. */
	if(at != 0 && *at != 0 && ((*at)->flags & POSIX_SPAWN_SETPGROUP))
	{
		opts.flags = TOS_SPAWN_PGROUP;
		opts.pgid  = (int32_t)(*at)->pgroup;
	}

	r = tos_spawnv(path, argv, envp, &opts);
	if(r < 0) return -r;
	if(pid != 0) *pid = (pid_t)r;
	return 0;
}

/* The attributes there is something to do about: the process group
*  (spawn_path()). Without signals, a signal mask or default set is already
*  what was asked for; with one user, resetting the ids changes nothing. A
*  scheduler would be a promise not kept, so that is refused. */
static int attr_check(const posix_spawnattr_t *at)
{
	if(at == 0 || *at == 0) return 0;
	if((*at)->flags & (POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SETSCHEDULER))
		return ENOTSUP;
	if(((*at)->flags & POSIX_SPAWN_SETPGROUP) && (*at)->pgroup < 0)
		return EINVAL;
	return 0;
}

int posix_spawn(pid_t *restrict pid, const char *restrict path,
                const posix_spawn_file_actions_t *fa,
                const posix_spawnattr_t *restrict at,
                char *const argv[restrict], char *const envp[restrict])
{
	struct spawn_plan pl;
	int r = attr_check(at);

	if(r != 0) return r;
	r = plan_build(&pl, fa);
	if(r == 0) r = spawn_path(pid, path, &pl, at, argv, envp);
	plan_undo(&pl);
	return r;
}

/* PATH search, the way execvp() does it: a name with a slash is used as
*  it is; otherwise each directory in PATH is tried in turn, and the search
*  goes on past the ones that do not have the file and stops at the first
*  other answer. The kernel is asked each time rather than stat() first --
*  it has to open the file anyway, and it can also start a boot module of
*  the same name on a machine whose disk it cannot read.
*
*  Programs on the TomatOS volume are called NAME.ELF (mcopy writes them in
*  upper-case 8.3, see run_path() in src/kernel/main.c), so a name without
*  a dot is also tried with ".ELF" behind it: posix_spawnp(.., "hello", ..)
*  finds /BIN/HELLO.ELF the way the shell does. */
int posix_spawnp(pid_t *restrict pid, const char *restrict file,
                 const posix_spawn_file_actions_t *fa,
                 const posix_spawnattr_t *restrict at,
                 char *const argv[restrict], char *const envp[restrict])
{
	struct spawn_plan pl;
	const char *search, *dir;
	char path[TOS_PATH_MAX];
	int r, seen_eacces = 0;
	size_t flen;

	if(file == 0 || file[0] == '\0') return ENOENT;
	if(strchr(file, '/') != 0) return posix_spawn(pid, file, fa, at, argv, envp);

	r = attr_check(at);
	if(r != 0) return r;

	search = getenv("PATH");
	if(search == 0 || search[0] == '\0') search = "/BIN";
	flen = strlen(file);

	r = plan_build(&pl, fa);
	if(r != 0)
	{
		plan_undo(&pl);
		return r;
	}

	r = ENOENT;
	for(dir = search; ; dir++)
	{
		const char *end = strchr(dir, ':');
		size_t dlen = end != 0 ? (size_t)(end - dir) : strlen(dir);
		int pass;

		/* An empty entry is the working directory, by tradition. */
		if(dlen == 0) { dir = "."; dlen = 1; }

		for(pass = 0; pass < 2; pass++)
		{
			size_t n;
			size_t i;

			if(pass == 1 && strchr(file, '.') != 0) break;
			if(dlen + 1 + flen + 4 + 1 > sizeof path) { r = ENAMETOOLONG; continue; }

			memcpy(path, dir, dlen);
			path[dlen] = '/';
			memcpy(path + dlen + 1, file, flen);
			n = dlen + 1 + flen;
			if(pass == 1)
			{
				for(i = dlen + 1; i < n; i++)
					if(path[i] >= 'a' && path[i] <= 'z') path[i] -= 'a' - 'A';
				memcpy(path + n, ".ELF", 4);
				n += 4;
			}
			path[n] = '\0';

			r = spawn_path(pid, path, &pl, at, argv, envp);
			if(r == 0) goto done;
			if(r == EACCES) seen_eacces = 1;
			if(r != ENOENT && r != ENOTDIR && r != EACCES &&
			   r != ENAMETOOLONG) goto done;
		}

		if(end == 0) break;
		dir = end;
	}
	if(seen_eacces) r = EACCES;

done:
	plan_undo(&pl);
	return r;
}

/* ------------------------------------------------------------------ */
/* The system                                                          */
/* ------------------------------------------------------------------ */

/* The kernel's own version and build, from sysinfo(), which is where the
*  boot banner gets them too; the host name from kinfo(SYSTEM), which is
*  "hostname" in /ETC/SYSTEM.CFG -- "tomatos" when the kernel cannot say. */
int uname(struct utsname *out)
{
	tos_sysinfo si;
	tos_ki_system sys;

	if(out == 0) return __tomatos_fail(EFAULT);
	memset(out, 0, sizeof *out);
	memset(&si, 0, sizeof si);
	tos_sysinfo_get(&si, sizeof si);

	strcpy(out->sysname, "TomatOS");
	memset(&sys, 0, sizeof sys);
	if(tos_kinfo(TOS_KI_SYSTEM, 0, &sys, sizeof sys) > 0 &&
	   sys.hostname[0] != '\0')
		memcpy(out->nodename, sys.hostname,
		       strnlen(sys.hostname, sizeof sys.hostname - 1));
	else
		strcpy(out->nodename, "tomatos");
	strcpy(out->machine, "i686");
	memcpy(out->release, si.kernel_version,
	       strnlen(si.kernel_version, sizeof si.kernel_version));
	memcpy(out->version, si.kernel_build,
	       strnlen(si.kernel_build, sizeof si.kernel_build));
	if(out->release[0] == '\0') strcpy(out->release, "unknown");
	return 0;
}

int getpagesize(void)
{
	return 4096;
}

/* The limits the kernel actually has (abi.h), and -1 without touching
*  errno for the ones that have no limit, as POSIX specifies. */
long sysconf(int name)
{
	tos_sysinfo si;

	switch(name)
	{
	/* What spawnv() takes: the argv and envp strings together, each with
	*  its terminator. The pointer arrays do not count against it -- the
	*  kernel keeps room for both at TOS_ARGV_MAX entries (exec.c) -- so a
	*  block within it does load. A caller sizes a command line by this,
	*  and a larger number would only be one the kernel then refuses with
	*  E2BIG. */
	case _SC_ARG_MAX:          return TOS_ARG_MAX;
	case _SC_CHILD_MAX:        return 64;
	case _SC_CLK_TCK:          return 1000;   /* times() counts in ms */
	case _SC_OPEN_MAX:         return TOS_OPEN_MAX;
	case _SC_PAGESIZE:         return 4096;
	case _SC_NPROCESSORS_CONF:
	case _SC_NPROCESSORS_ONLN: return 1;
	case _SC_PHYS_PAGES:
	case _SC_AVPHYS_PAGES:
		memset(&si, 0, sizeof si);
		if(tos_sysinfo_get(&si, sizeof si) <= 0) return -1;
		return (long)((name == _SC_PHYS_PAGES ? si.mem_total_kib
		                                      : si.mem_free_kib) / 4);
	case _SC_HOST_NAME_MAX:    return 64;
	case _SC_LINE_MAX:         return 2048;
	case _SC_IOV_MAX:          return 1024;
	case _SC_GETPW_R_SIZE_MAX:
	case _SC_GETGR_R_SIZE_MAX: return -1;
	default:
		errno = EINVAL;
		return -1;
	}
}
