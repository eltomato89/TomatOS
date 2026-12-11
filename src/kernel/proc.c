/* TomatOS - processes: descriptors, working directory, parent
*  Desc: The struct proc behind every ring 3 program, and the system calls
*        that work the same for every kind of descriptor.
*
*  proc.h has the model and the rules every kind of descriptor follows; this
*  file is the part they share. What a descriptor DOES is the kind's own
*  business -- sysfile.c, fdcon.c, syssock.c, syswin.c -- and the calls here
*  only find the kfile, check what can be checked without knowing the kind
*  (is it open, is it open for writing, does the buffer belong to the
*  caller), and hand over.
*
*  WHERE A PROC LIVES. proc_tab[] has one pointer per task slot. The proc
*  itself comes from the kernel heap: some three and a half kilobytes, most
*  of it the working directory and two path buffers, which is too much to
*  keep for all 64 slots whether they run a program or not, and far too much
*  to put on a 4 KiB kernel stack while a path is being taken apart.
*
*  WHO MAY CHANGE IT. The task the proc belongs to, from its own system
*  calls -- a program is one thread, so its calls never overlap -- and
*  whoever releases it once the task has ended. Releasing starts by taking
*  the pointer out of proc_tab[] with interrupts off; from then on nobody
*  else can find it, so the release owns it outright, and whoever comes
*  second -- the reaper and the slot recycler both getting there -- finds
*  nothing and does nothing. The reaper, which owns neither the program
*  nor the slot, also decides with interrupts off that the program has
*  ended, in the same step as the claim (proc_claim()); a decision made
*  before it could be about a proc that is gone or replaced by then.
*
*  A KILL WAITS for the release. Between the claim and the last descriptor
*  closed, the proc and everything still in it are known to nobody but the
*  releasing task's locals -- and closing can sleep, on the FAT lock or the
*  network, for as long as the device takes. A program that is killed in
*  there -- Ctrl+C on a program in its own exit, kill() from its parent --
*  never runs again, and every descriptor it had not closed yet, with its
*  FAT node or its window's frames, would stay taken. So the release is a
*  task_nokill_begin()/_end() stretch (system.h), and so is every call here
*  that holds a kfile in a local only: close() and dup2() between taking
*  the descriptor out of the table and dropping the reference, and a last
*  reference's release() itself (kfile_drop()). A kill that arrives in one
*  is carried out when it ends.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <proc.h>
#include <syscall.h>
#include <sysimpl.h>
#include <uaccess.h>

/* Open file descriptions in the whole system, for TOS_ENFILE. Each costs a
*  heap allocation and whatever its kind holds -- a FAT node, a TCP slot --
*  so the limit is a backstop against a program that opens in a loop. */
#define KFILE_MAX  256

static proc *proc_tab[MAX_TASKS];
static int   kfiles_open;

static unsigned long irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* ------------------------------------------------------------------ */
/* Open file descriptions                                              */
/* ------------------------------------------------------------------ */

kfile *kfile_new(int kind, const kfile_ops *ops, void *obj, uint32_t flags)
{
	unsigned long irq;
	kfile *f;

	irq = irq_save();
	if (kfiles_open >= KFILE_MAX)
	{
		irq_restore(irq);
		return 0;
	}
	kfiles_open++;
	irq_restore(irq);

	f = (kfile *)malloc(sizeof(kfile));
	if (f == 0)
	{
		irq = irq_save();
		kfiles_open--;
		irq_restore(irq);
		return 0;
	}

	f->refs    = 1;
	f->kind    = kind;
	f->flags   = flags;
	f->pos     = 0;
	f->ops     = ops;
	f->obj     = obj;
	f->aborted = 0;
	return f;
}

void kfile_ref(kfile *f)
{
	unsigned long irq;

	irq = irq_save();
	f->refs++;
	irq_restore(irq);
}

/* kfile_put(), saying whether the reference goes with a program that was
*  aborted. Only the last reference's say counts: a socket a parent shares
*  with a child that faulted is still the parent's to close as it likes.
*
*  A kill waits for the end (see the head of this file): once the count is
*  down, the last reference is held by this function's locals only, and a
*  release cut short would never be finished by anyone. */
static void kfile_drop(kfile *f, int aborted)
{
	unsigned long irq;
	int last;

	task_nokill_begin();

	irq = irq_save();
	f->refs--;
	last = (f->refs == 0);
	irq_restore(irq);

	if (last)
	{
		/* With interrupts on: a release may sleep on the FAT lock or wait
		*  for the network. Nobody else can reach f any more -- the last
		*  descriptor that named it is gone -- so there is nothing to race
		*  with. */
		f->aborted = aborted;
		if (f->ops != 0 && f->ops->release != 0)
			f->ops->release(f);

		irq = irq_save();
		kfiles_open--;
		irq_restore(irq);

		free(f);
	}

	task_nokill_end();
}

void kfile_put(kfile *f)
{
	kfile_drop(f, 0);
}

/* lseek() for every kind that has a position and a size. */
int kfile_seek_to(kfile *f, int64_t *off, int whence, int64_t size)
{
	int64_t base;

	switch (whence)
	{
	case TOS_SEEK_SET: base = 0;      break;
	case TOS_SEEK_CUR: base = f->pos; break;
	case TOS_SEEK_END: base = size;   break;
	default:           return -TOS_EINVAL;
	}

	base += *off;
	if (base < 0) return -TOS_EINVAL;

	f->pos = base;
	*off   = base;
	return 0;
}

/* ------------------------------------------------------------------ */
/* The process table                                                   */
/* ------------------------------------------------------------------ */

kfile *proc_file(proc *p, int fd)
{
	if (p == 0 || fd < 0 || fd >= TOS_OPEN_MAX) return 0;
	return p->fd[fd];
}

int proc_fd_install(proc *p, kfile *f, int from, int fdflags)
{
	int i;

	if (from < 0) from = 0;

	for (i = from; i < TOS_OPEN_MAX; i++)
	{
		if (p->fd[i] == 0)
		{
			p->fd[i]      = f;
			p->fdflags[i] = (uint8_t)(fdflags & PROC_FD_CLOEXEC);
			return i;
		}
	}
	return -TOS_EMFILE;
}

proc *proc_of(int pid)
{
	proc *p;

	if (pid < 0 || pid >= MAX_TASKS) return 0;

	p = proc_tab[pid];
	if (p == 0 || p->gen != taskmgr_task_gen(pid)) return 0;
	return p;
}

/* Everything proc_create() and proc_self() share: a proc for pid, built
*  from parent (0 for none) and opts (0 for none), registered in
*  proc_tab[]. */
static int proc_build(int pid, proc *parent, const tos_spawn_opts *opts)
{
	unsigned long irq;
	const int32_t *map;
	kfile *con;
	kfile *f;
	proc  *p;
	int    i;

	p = (proc *)malloc(sizeof(proc));
	if (p == 0) return -TOS_ENOMEM;
	memset(p, 0, sizeof(proc));

	p->pid = pid;
	p->gen = taskmgr_task_gen(pid);
	p->exit_wstatus = -1;

	if (parent != 0)
	{
		p->parent     = parent->pid;
		p->parent_gen = parent->gen;
		p->pgid       = parent->pgid;
		p->sid        = parent->sid;
		strcpy(p->cwd, parent->cwd);

		/* A new session or another group, before the program runs a
		*  single instruction -- sys_spawnv() has checked that the group
		*  is one the parent may name. */
		if (opts != 0 && (opts->flags & TOS_SPAWN_SETSID))
		{
			p->sid  = pid;
			p->pgid = pid;
		}
		else if (opts != 0 && (opts->flags & TOS_SPAWN_PGROUP))
		{
			p->pgid = opts->pgid > 0 ? opts->pgid : pid;
		}

		for (i = 0; i < TOS_OPEN_MAX; i++)
		{
			f = parent->fd[i];
			if (f == 0 || (parent->fdflags[i] & PROC_FD_CLOEXEC)) continue;
			kfile_ref(f);
			p->fd[i] = f;
		}

		if (opts != 0)
		{
			/* fd_in, fd_out and fd_err are three consecutive fields. */
			map = &opts->fd_in;
			for (i = 0; i < 3; i++)
			{
				if (map[i] < 0) continue;

				f = proc_file(parent, (int)map[i]);
				if (f == 0)
				{
					for (i = 0; i < TOS_OPEN_MAX; i++)
						if (p->fd[i] != 0) kfile_put(p->fd[i]);
					free(p);
					return -TOS_EBADF;
				}
				kfile_ref(f);
				if (p->fd[i] != 0) kfile_put(p->fd[i]);
				p->fd[i] = f;
			}
		}
	}
	else
	{
		/* Started by the kernel: a group and a session of its own, which
		*  is what every program was before there were any. */
		p->parent = -1;
		p->pgid   = pid;
		p->sid    = pid;
		strcpy(p->cwd, "/");

		con = fdcon_open();
		if (con == 0)
		{
			free(p);
			return -TOS_ENOMEM;
		}
		kfile_ref(con);
		kfile_ref(con);
		p->fd[0] = con;
		p->fd[1] = con;
		p->fd[2] = con;
	}

	irq = irq_save();
	proc_tab[pid] = p;
	irq_restore(irq);
	return 0;
}

int proc_create(int pid, const tos_spawn_opts *opts)
{
	proc *parent;

	if (pid < 0 || pid >= MAX_TASKS) return -TOS_EINVAL;

	/* A previous occupant's proc that nobody released -- cannot happen
	*  while tasks.c calls proc_slot_recycled(), and must not leak if it
	*  ever does. */
	if (proc_tab[pid] != 0) proc_release(pid);

	/* The spawning task: the kernel shell has no proc and gives none. */
	parent = proc_self();

	return proc_build(pid, parent, parent != 0 ? opts : 0);
}

proc *proc_self(void)
{
	proc *p;
	int pid;

	pid = taskmgr_get_currpid();
	if (pid < 0) return 0;

	p = proc_of(pid);
	if (p != 0) return p;

	/* Kernel tasks have no address space of their own and no proc. */
	if (taskmgr_task_space(pid) == 0) return 0;

	/* A ring 3 task that was not started by the loader. */
	if (proc_tab[pid] != 0) proc_release(pid);
	if (proc_build(pid, 0, 0) != 0) return 0;
	return proc_tab[pid];
}

/* Has the program p was made for ended? Its slot says so, or the slot
*  already belongs to a newer occupant. Interrupts off, so that the answer
*  still holds when the caller acts on it. */
static int proc_is_dead(int pid, const proc *p)
{
	int state;

	state = taskmgr_task_state(pid);
	return state == TASK_STATE_EXITED || state == TASK_STATE_ABORTED ||
	       state == TASK_STATE_NULL || p->gen != taskmgr_task_gen(pid);
}

/* Takes pid's proc out of the table and, in the same step with interrupts
*  off, has sysproc_task_ending() fix how the program ended and put a
*  record that is not ready yet into its parent's exits[]. One step,
*  because of the slot: once the proc is out of the table, a spawn may give
*  the slot to a new program, and a record pushed after that would be one
*  for the new program's pid -- the parent's waitpid() for its new child
*  would take the old one's end.
*
*  dead_only: only if the program has ended (proc_is_dead()), decided in
*  that same step. The reaper needs it: it is not the slot's owner, and
*  between a look with interrupts on and the claim, the program could
*  claim its own proc in sys_exit(), or a spawn could give the slot and a
*  new proc to a new program -- which the reaper would then release from
*  under it. The proc, now the caller's alone, or 0. */
static proc *proc_claim(int pid, int dead_only)
{
	unsigned long irq;
	proc *p;

	irq = irq_save();
	p = proc_tab[pid];
	if (p != 0 && dead_only && !proc_is_dead(pid, p)) p = 0;
	if (p != 0)
	{
		proc_tab[pid] = 0;
		sysproc_task_ending(p);
	}
	irq_restore(irq);

	return p;
}

/* Everything after the claim, with interrupts on: the terminal, the
*  windows, the descriptors, and only then the parent. */
static void proc_finish(proc *p)
{
	kfile *f;
	int    aborted;
	int    i;

	tty_task_gone(p->pid);
	syswin_task_gone(p->pid);

	/* How it ended decides how its descriptors end (kfile.aborted), and
	*  the proc is the one place that knows: sys_exit() records a status
	*  before it releases, and every other way out -- a fault, kill(),
	*  Ctrl+C -- leaves exit_wstatus at -1. Not the task this runs in:
	*  the reaper is a kernel task, but a spawn that finds the dead
	*  program's slot first releases it from the spawning program. */
	aborted = (p->exit_wstatus < 0);

	for (i = 0; i < TOS_OPEN_MAX; i++)
	{
		f = p->fd[i];
		p->fd[i] = 0;
		if (f != 0) kfile_drop(f, aborted);
	}

	/* The parent last. A parent that waits for its child and then renames
	*  the file the child wrote its output to -- a file the child never
	*  closed, as most programs never close their stdout -- must find it
	*  closed, and a socket the child held must be closed too. Told before
	*  the loop above, the parent could run in between and get EBUSY. */
	sysproc_task_gone(p);

	free(p);
}

void proc_release(int pid)
{
	proc *p;

	if (pid < 0 || pid >= MAX_TASKS) return;

	/* From before the claim: after it, the proc is this function's alone,
	*  and a kill in the middle would leave every descriptor not closed yet
	*  open for good (see the head of this file). The stretch ends with
	*  interrupts on in every caller -- sys_exit() turns them off only
	*  after the release. */
	task_nokill_begin();

	p = proc_claim(pid, 0);
	if (p != 0) proc_finish(p);

	task_nokill_end();
}

void proc_note_exit(int status)
{
	proc *p;

	/* The caller's own proc, so no interrupts off (rule 1) -- and not
	*  proc_self(), which would build a proc for a hand-made task only to
	*  release it again a moment later. */
	p = proc_of(taskmgr_get_currpid());
	if (p != 0) p->exit_wstatus = TOS_W_EXITCODE(status);
}

void proc_reap_dead(void)
{
	proc *p;
	int i;

	for (i = 0; i < MAX_TASKS; i++)
	{
		/* Only a shortcut past the empty slots; proc_claim() looks again,
		*  and decides, with interrupts off. */
		if (proc_tab[i] == 0) continue;

		/* The reaper is a kernel task nobody kills; the stretch is
		*  proc_release()'s rule kept for its own sake. */
		task_nokill_begin();
		p = proc_claim(i, 1);
		if (p != 0) proc_finish(p);
		task_nokill_end();
	}
}

void proc_slot_recycled(int slot)
{
	if (slot < 0 || slot >= MAX_TASKS) return;
	if (proc_tab[slot] != 0) proc_release(slot);

	/* The screen is the one thing a task holds by pid alone, outside its
	*  proc. See syscall_slot_recycled(). */
	syscall_slot_recycled(slot);
}

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

/* memmove(), which the kernel's library does not have: a path made
*  absolute is moved right over itself to make room for the working
*  directory, so the copy has to run backwards when the ranges overlap. */
static void mem_move(char *dst, const char *src, size_t n)
{
	if (dst == src || n == 0) return;

	if (dst < src)
	{
		while (n--) *dst++ = *src++;
	}
	else
	{
		dst += n;
		src += n;
		while (n--) *--dst = *--src;
	}
}

/* Makes the absolute path in buf canonical, in place: no empty, "." or ".."
*  components, no doubled or trailing slash, "/" for the root. ".." at the
*  root stays at the root, as on every Unix. Purely by the text -- there are
*  no symbolic links that would make "a/../b" mean anything but "b".
*
*  The output is never longer than the input read so far, so writing over
*  the input as it goes is safe. */
static int path_normalise(char *buf)
{
	const char *r;
	const char *start;
	char *w;
	int n;

	r = buf;
	w = buf + 1;                    /* buf[0] is the leading slash */

	for (;;)
	{
		while (*r == '/') r++;
		if (*r == '\0') break;

		start = r;
		while (*r != '\0' && *r != '/') r++;
		n = (int)(r - start);

		if (n == 1 && start[0] == '.') continue;

		if (n == 2 && start[0] == '.' && start[1] == '.')
		{
			while (w > buf + 1 && w[-1] != '/') w--;
			if (w > buf + 1) w--;
			continue;
		}

		if (n > TOS_NAME_MAX) return -TOS_ENAMETOOLONG;

		if (w > buf + 1) *w++ = '/';
		mem_move(w, start, (size_t)n);
		w += n;
	}

	*w = '\0';
	return 0;
}

/* The path in buf (len bytes, terminated), made absolute and canonical. */
static int path_finish(proc *p, char *buf, int len, char **out)
{
	int cl;

	if (len == 0) return -TOS_ENOENT;

	if (buf[0] != '/')
	{
		cl = (int)strlen(p->cwd);
		if (cl + 1 + len + 1 > TOS_PATH_MAX) return -TOS_ENAMETOOLONG;

		mem_move(buf + cl + 1, buf, (size_t)len + 1);
		memcpy(buf, p->cwd, (size_t)cl);
		buf[cl] = '/';
	}

	*out = buf;
	return path_normalise(buf);
}

int proc_path(proc *p, int which, uint32_t upath, char **out)
{
	char *buf;
	int len;

	if (which < 0 || which > 1) return -TOS_EINVAL;
	buf = p->scratch[which];

	len = copy_string_from_user(upath, buf, TOS_PATH_MAX);
	if (len < 0)
	{
		/* Unreadable, or no terminator within the limit. A pointer that
		*  is wrong from its first byte is a fault; one that reads on for
		*  a kilobyte without ending is a name too long. A string that
		*  runs off the end of the caller's memory before it ends is
		*  counted as the second, which is wrong only for a program that
		*  is broken either way. */
		if (!user_range_ok(upath, 1, 0)) return -TOS_EFAULT;
		return -TOS_ENAMETOOLONG;
	}

	return path_finish(p, buf, len, out);
}

int proc_path_k(proc *p, int which, const char *path, char **out)
{
	char *buf;
	int len;

	if (which < 0 || which > 1) return -TOS_EINVAL;
	buf = p->scratch[which];

	len = (int)strlen(path);
	if (len >= TOS_PATH_MAX) return -TOS_ENAMETOOLONG;
	if (path != buf) mem_move(buf, path, (size_t)len + 1);

	return path_finish(p, buf, len, out);
}

/* path, made absolute against cwd and canonical, into out (TOS_PATH_MAX
*  bytes). For the kernel shell, which has a working directory of its own
*  and no proc to keep it in. */
int proc_path_join(const char *cwd, const char *path, char *out)
{
	int cl;
	int len;

	len = (int)strlen(path);
	if (len == 0) return -TOS_ENOENT;

	if (path[0] == '/')
	{
		if (len >= TOS_PATH_MAX) return -TOS_ENAMETOOLONG;
		memcpy(out, path, (size_t)len + 1);
	}
	else
	{
		cl = (int)strlen(cwd);
		if (cl + 1 + len + 1 > TOS_PATH_MAX) return -TOS_ENAMETOOLONG;
		memcpy(out, cwd, (size_t)cl);
		out[cl] = '/';
		memcpy(out + cl + 1, path, (size_t)len + 1);
	}

	return path_normalise(out);
}

/* Sets the working directory of a program that has not started yet: the
*  kernel shell hands its own to what it starts, which exec_spawn_path()
*  would otherwise begin in "/". path is absolute and canonical. */
int proc_set_cwd(int pid, const char *path)
{
	proc *p;

	p = proc_of(pid);
	if (p == 0) return -TOS_ESRCH;
	if ((int)strlen(path) >= TOS_PATH_MAX || path[0] != '/')
		return -TOS_EINVAL;

	strcpy(p->cwd, path);
	return 0;
}

/* ------------------------------------------------------------------ */
/* The calls every kind shares                                         */
/* ------------------------------------------------------------------ */

/* The caller's proc and the kfile behind fd, or the error to answer. */
static int fd_lookup(int fd, proc **pp, kfile **fp)
{
	proc *p;
	kfile *f;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	f = proc_file(p, fd);
	if (f == 0) return -TOS_EBADF;

	*pp = p;
	*fp = f;
	return 0;
}

/* close(fd) */
int sys_fd_close(struct regs *r)
{
	proc *p;
	kfile *f;
	int fd;
	int rc;

	fd = (int)r->ebx;
	rc = fd_lookup(fd, &p, &f);
	if (rc < 0) return rc;

	/* Out of the table, the reference is held by f alone until
	*  kfile_put() has dropped it: a kill in between would leave it
	*  taken for good. See the head of this file. */
	task_nokill_begin();
	p->fd[fd]      = 0;
	p->fdflags[fd] = 0;
	kfile_put(f);
	task_nokill_end();
	return 0;
}

/* read(fd, buf, len) */
int sys_fd_read(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t buf;
	uint32_t len;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	buf = (uint32_t)r->ecx;
	len = (uint32_t)r->edx;

	if ((f->flags & TOS_O_ACCMODE) == TOS_O_WRONLY) return -TOS_EBADF;
	if (f->ops->read == 0)
		return f->kind == KF_DIR ? -TOS_EISDIR : -TOS_EINVAL;

	if (len > TOS_IO_MAX) len = TOS_IO_MAX;
	if (len == 0) return 0;
	if (!user_range_ok(buf, len, 1)) return -TOS_EFAULT;

	return f->ops->read(f, (void *)buf, len);
}

/* write(fd, buf, len) */
int sys_fd_write(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t buf;
	uint32_t len;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	buf = (uint32_t)r->ecx;
	len = (uint32_t)r->edx;

	if ((f->flags & TOS_O_ACCMODE) == TOS_O_RDONLY) return -TOS_EBADF;
	if (f->ops->write == 0)
		return f->kind == KF_DIR ? -TOS_EISDIR : -TOS_EINVAL;

	if (len > TOS_IO_MAX) len = TOS_IO_MAX;
	if (len == 0) return 0;
	if (!user_range_ok(buf, len, 0)) return -TOS_EFAULT;

	return f->ops->write(f, (const void *)buf, len);
}

/* lseek(fd, int64_t *offset, whence) -- the offset goes in and the new
*  position comes back through the same pointer, so a 64-bit offset needs no
*  register pair. */
int sys_fd_lseek(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t uoff;
	int64_t off;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	uoff = (uint32_t)r->ecx;
	if (copy_from_user(&off, uoff, sizeof(off)) != 0) return -TOS_EFAULT;
	if (!user_range_ok(uoff, sizeof(off), 1)) return -TOS_EFAULT;

	if (f->ops->lseek == 0) return -TOS_ESPIPE;

	rc = f->ops->lseek(f, &off, (int)r->edx);
	if (rc < 0) return rc;

	copy_to_user(uoff, &off, sizeof(off));
	return 0;
}

/* fstat(fd, tos_stat *out) */
int sys_fd_fstat(struct regs *r)
{
	tos_stat st;
	proc *p;
	kfile *f;
	uint32_t out;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	out = (uint32_t)r->ecx;
	if (!user_range_ok(out, sizeof(st), 1)) return -TOS_EFAULT;

	memset(&st, 0, sizeof(st));
	st.nlink   = 1;
	st.blksize = 512;
	if (f->ops->stat != 0)
	{
		rc = f->ops->stat(f, &st);
		if (rc < 0) return rc;
	}

	copy_to_user(out, &st, sizeof(st));
	return 0;
}

/* getdents(fd, buf, len) */
int sys_fd_getdents(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t buf;
	uint32_t len;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	buf = (uint32_t)r->ecx;
	len = (uint32_t)r->edx;

	if (f->ops->getdents == 0) return -TOS_ENOTDIR;
	if (len > TOS_IO_MAX) len = TOS_IO_MAX;
	if (len < TOS_DIRENT_HEADER + 4) return -TOS_EINVAL;
	if (!user_range_ok(buf, len, 1)) return -TOS_EFAULT;

	return f->ops->getdents(f, (void *)buf, len);
}

/* ftruncate(fd, length) */
int sys_fd_ftruncate(struct regs *r)
{
	proc *p;
	kfile *f;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	if ((f->flags & TOS_O_ACCMODE) == TOS_O_RDONLY) return -TOS_EINVAL;
	if (f->ops->truncate == 0) return -TOS_EINVAL;

	return f->ops->truncate(f, (uint32_t)r->ecx);
}

/* fsync(fd) -- nothing to do for a kind that keeps nothing back. */
int sys_fd_fsync(struct regs *r)
{
	proc *p;
	kfile *f;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	if (f->ops->fsync == 0) return 0;
	return f->ops->fsync(f);
}

/* getcwd(buf, size) -> length without the terminator */
int sys_fd_getcwd(struct regs *r)
{
	proc *p;
	uint32_t buf;
	uint32_t size;
	uint32_t len;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	buf  = (uint32_t)r->ebx;
	size = (uint32_t)r->ecx;
	len  = (uint32_t)strlen(p->cwd);

	if (size < len + 1) return -TOS_ERANGE;
	if (!user_range_ok(buf, len + 1, 1)) return -TOS_EFAULT;

	copy_to_user(buf, p->cwd, len + 1);
	return (int)len;
}

/* dup(fd, newfd, fd flags): newfd -1 takes the lowest free descriptor, as
*  dup() does; any other value replaces whatever was there, as dup2() and
*  dup3() do. */
int sys_fd_dup(struct regs *r)
{
	proc *p;
	kfile *f;
	kfile *old;
	int newfd;
	int flags;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	newfd = (int)r->ecx;
	flags = (int)r->edx & PROC_FD_CLOEXEC;

	/* A reference taken and not in the table yet, or one out of the table
	*  and not dropped yet, is held by a local only: both stretches wait
	*  for a kill (see the head of this file). */
	if (newfd == -1)
	{
		task_nokill_begin();
		kfile_ref(f);
		rc = proc_fd_install(p, f, 0, flags);
		if (rc < 0) kfile_put(f);
		task_nokill_end();
		return rc;
	}

	if (newfd < 0 || newfd >= TOS_OPEN_MAX) return -TOS_EBADF;
	if (newfd == (int)r->ebx) return newfd;

	task_nokill_begin();
	kfile_ref(f);
	old = p->fd[newfd];
	p->fd[newfd]      = f;
	p->fdflags[newfd] = (uint8_t)flags;
	if (old != 0) kfile_put(old);
	task_nokill_end();
	return newfd;
}

/* fcntl(fd, cmd, arg) */
int sys_fd_fcntl(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t changeable;
	int cmd;
	int arg;
	int fd;
	int rc;

	fd = (int)r->ebx;
	rc = fd_lookup(fd, &p, &f);
	if (rc < 0) return rc;

	cmd = (int)r->ecx;
	arg = (int)r->edx;

	switch (cmd)
	{
	case TOS_F_DUPFD:
	case TOS_F_DUPFD_CLOEXEC:
		if (arg < 0 || arg >= TOS_OPEN_MAX) return -TOS_EINVAL;
		/* As in sys_fd_dup(). */
		task_nokill_begin();
		kfile_ref(f);
		rc = proc_fd_install(p, f, arg,
		                     cmd == TOS_F_DUPFD_CLOEXEC ? PROC_FD_CLOEXEC : 0);
		if (rc < 0) kfile_put(f);
		task_nokill_end();
		return rc;

	case TOS_F_GETFD:
		return p->fdflags[fd];

	case TOS_F_SETFD:
		p->fdflags[fd] = (uint8_t)(arg & PROC_FD_CLOEXEC);
		return 0;

	case TOS_F_GETFL:
		return (int)f->flags;

	case TOS_F_SETFL:
		/* Only these two can change after open; the access mode cannot. */
		changeable = TOS_O_APPEND | TOS_O_NONBLOCK;
		f->flags = (f->flags & ~changeable) | ((uint32_t)arg & changeable);
		return 0;
	}

	return -TOS_EINVAL;
}

/* ioctl(fd, request, arg). FIONBIO is the same for every kind -- it is
*  F_SETFL's O_NONBLOCK by another name -- so it is answered here; the rest
*  is the kind's. */
int sys_fd_ioctl(struct regs *r)
{
	proc *p;
	kfile *f;
	uint32_t request;
	uint32_t arg;
	int32_t on;
	int rc;

	rc = fd_lookup((int)r->ebx, &p, &f);
	if (rc < 0) return rc;

	request = (uint32_t)r->ecx;
	arg     = (uint32_t)r->edx;

	if (request == TOS_FIONBIO)
	{
		if (copy_from_user(&on, arg, sizeof(on)) != 0) return -TOS_EFAULT;
		if (on) f->flags |= TOS_O_NONBLOCK;
		else    f->flags &= ~(uint32_t)TOS_O_NONBLOCK;
		return 0;
	}

	if (f->ops->ioctl == 0) return -TOS_ENOTTY;
	return f->ops->ioctl(f, request, arg);
}
