/* TomatOS - processes and time
*  Desc: spawnv, waitpid, kill, getppid, clock_gettime, nanosleep.
*
*  A program starts another with spawnv() -- fork() and exec() in one call,
*  since there is no fork() -- learns how it ended with waitpid(), and can
*  end it early with kill(). The pieces this needs are elsewhere: exec.c
*  builds the task, proc.c gives it its descriptors and remembers its
*  parent, and tasks.c knows whether it still runs. What lives here is the
*  bookkeeping between a parent and its children.
*
*  HOW A PARENT LEARNS ABOUT A CHILD. When a program ends, however it ends,
*  its proc is released -- by sys_exit() for a program that exits, by the
*  reaper for one that was aborted -- in two steps. Taking the proc out of
*  the table calls sysproc_task_ending(), which writes an exit record into
*  the PARENT's proc (exits[], PROC_EXITREC_MAX of them) that is not ready
*  yet. Once every descriptor of the child is closed, sysproc_task_gone()
*  makes it ready and wakes the parent, which may be waiting in waitpid().
*  So a parent that has waited for its child finds the child's files closed
*  and can rename them. There are no zombies in the task table: the record
*  is all that is left of the child, and waitpid() takes it.
*
*  A parent that never calls waitpid() is not punished for it beyond
*  losing old answers: when its exits[] are full, the oldest record is
*  dropped to make room. A shell that starts nine programs in the
*  background and asks about none of them can still ask about the last
*  eight. A record for a parent that has itself ended goes nowhere.
*
*  THE STATUS is newlib's encoding (TOS_W_EXITCODE, TOS_W_SIGNALED). A
*  program that called exit() has its code; one that was stopped from
*  outside died of a signal -- the one kill() sent, SIGINT for Ctrl+C, and
*  for a fault the signal a Unix would have raised for that exception.
*
*  NO SIGNAL HANDLERS. A signal here only ever ends a program: kill() is an
*  abort with a number attached. Signals whose default action is to do
*  nothing are accepted and do nothing; the stop signals are refused, since
*  nothing can stop a task and resume it later.
*
*  PROCESS GROUPS AND SESSIONS (v0.10). A shell on a terminal needs to end
*  a whole pipeline when Ctrl+C is typed, and nothing else: not itself, not
*  a program it left running beside it. So every program is in a process
*  group, and every group in a session, the POSIX model minus everything
*  that stops and resumes:
*
*    - A program the kernel starts leads a group and a session of its own.
*      Every other one is born into its parent's, unless spawnv() says
*      otherwise: TOS_SPAWN_PGROUP puts it into another group of the same
*      session (pgid 0: a new one, led by itself), TOS_SPAWN_SETSID makes it
*      the leader of a new session, with the pty on its fd 0 as that
*      session's terminal (pty_make_ctty()) -- if no other live session
*      has that terminal already, which TIOCSCTTY asks too. Both before it runs -- a
*      setpgid() after spawnv() would race the child, since spawnv()
*      returns with it running.
*    - setpgid(), setsid() and getpgid() as POSIX has them; getsid() is not
*      a call of its own.
*    - kill(0, sig) signals the caller's group, kill(-g, sig) group g.
*      kill(-1, ...), "everybody", is refused: there is one user and the
*      kernel's own tasks have no procs, so it would mean "every program",
*      which no program here has a reason to ask for.
*    - waitpid(0, ...) waits for a child in the caller's group, waitpid(-g,
*      ...) for one in group g -- the group a child was in when it ended.
*    - A terminal ends its foreground group for Ctrl+C (pty.c, tty.c), and
*      its session's leader and foreground group when it hangs up
*      (sysproc_signal_group(), sysproc_signal_leader()).
*
*  Fields of another task's proc are read with interrupts off, as
*  everything here; pgid and sid are written only by their own task or by
*  a parent before the child runs.
*/
#include <system.h>
#include <string.h>
#include <mm.h>
#include <fat.h>
#include <exec.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>

/* The texts the task manager keeps for an abort (taskmgr_task_error()), as
*  written elsewhere: the exception names are isrs.c's table, and the
*  shell's Ctrl+C is main.c's run_wait(). */
extern char *exception_messages[];
#define SYSPROC_EXCEPTIONS  32
#define SYSPROC_CTRL_C      "Interrupted with Ctrl+C"

/* Signal numbers beyond the ones abi.h names, newlib's (sys/signal.h). */
#define SYSPROC_SIGURG     16
#define SYSPROC_SIGSTOP    17
#define SYSPROC_SIGTSTP    18
#define SYSPROC_SIGCONT    19
#define SYSPROC_SIGCHLD    20
#define SYSPROC_SIGTTIN    21
#define SYSPROC_SIGTTOU    22
#define SYSPROC_SIGWINCH   28
#define SYSPROC_NSIG       32

/* The longest one wait in waitpid() lasts. A child's end wakes the parent
*  at once; this only bounds a wait whose wake went somewhere else. */
#define SYSPROC_WAIT_MS  1000

/* What this file knows about a task slot, beyond what its proc says.
*
*  The first four are a child spawnv() started and has not seen end yet.
*  waitpid() has to know whether there is a child to wait for at all --
*  ECHILD, rather than waiting for ever. pending says so without asking
*  how far the child's end has got: it is set when spawnv() hands out the
*  pid and cleared in the same critical section that writes the exit
*  record, and proc_release() takes the proc out of the table in that same
*  section too (sysproc_task_ending()), so a child is always in at least
*  one of the places sysproc_has_child() looks.
*
*  kill_sig and kill_gen are kill()'s: which signal ended the task, for the
*  status its parent is given. Keyed by the generation, like everything that
*  outlives the task it describes.
*
*  later_sig and later_gen are a signal a terminal sent the task's own
*  group from inside the task's own system call -- see
*  sysproc_signal_group() -- kept until sysproc_signal_deliver() ends the
*  task with it. */
typedef struct
{
	int      parent;
	uint32_t parent_gen;
	uint32_t gen;
	int      pending;

	int      kill_sig;
	uint32_t kill_gen;

	int      later_sig;
	uint32_t later_gen;
} sysproc_slot;

/* Read and written with interrupts off: the releasing task and the parent
*  are different tasks. */
static sysproc_slot slots[MAX_TASKS];

static unsigned long sysproc_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void sysproc_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* ------------------------------------------------------------------ */
/* Exit records                                                        */
/* ------------------------------------------------------------------ */

/* A record at the end of the parent's exits[], dropping the oldest when
*  they are full. Not ready yet: the child's descriptors are still open
*  (sysproc_task_gone() makes it ready). Interrupts off. exits[] is kept in
*  order of arrival with the used entries first, so that waitpid(-1) hands
*  out the oldest. */
static void exitrec_push(proc *parent, int pid, uint32_t gen, int status,
                         int pgid)
{
	int n;
	int i;

	for (n = 0; n < PROC_EXITREC_MAX && parent->exits[n].used; n++)
		;

	if (n == PROC_EXITREC_MAX)
	{
		for (i = 1; i < PROC_EXITREC_MAX; i++)
			parent->exits[i - 1] = parent->exits[i];
		n = PROC_EXITREC_MAX - 1;
	}

	parent->exits[n].pid    = pid;
	parent->exits[n].gen    = gen;
	parent->exits[n].status = status;
	parent->exits[n].pgid   = pgid;
	parent->exits[n].used   = 1;
	parent->exits[n].ready  = 0;
}

/* Entry i out of exits[], the ones behind it moved up. Interrupts off. */
static void exitrec_remove(proc *self, int i)
{
	int j;

	for (j = i + 1; j < PROC_EXITREC_MAX; j++)
		self->exits[j - 1] = self->exits[j];
	memset(&self->exits[PROC_EXITREC_MAX - 1], 0, sizeof(proc_exitrec));
}

/* Whether a child pid in group pgid is one waitpid() was asked about:
*  wpid -1 for any pid, wgrp 0 for any group. */
static int wait_match(int wpid, int wgrp, int pid, int pgid)
{
	if (wpid >= 0 && pid != wpid) return 0;
	if (wgrp > 0 && pgid != wgrp) return 0;
	return 1;
}

/* Takes the oldest ready record for pid (-1: for any child) in group grp
*  (0: any) out of exits[]. Interrupts off. 1 and *out filled in, or 0. */
static int exitrec_take(proc *self, int pid, int grp, proc_exitrec *out)
{
	int i;

	for (i = 0; i < PROC_EXITREC_MAX && self->exits[i].used; i++)
	{
		if (!self->exits[i].ready) continue;
		if (!wait_match(pid, grp, self->exits[i].pid, self->exits[i].pgid))
			continue;

		*out = self->exits[i];
		exitrec_remove(self, i);
		return 1;
	}
	return 0;
}

/* Every record for pid, ready or not, gone. Interrupts off. */
static void exitrec_drop(proc *self, int pid)
{
	int i;

	i = 0;
	while (i < PROC_EXITREC_MAX && self->exits[i].used)
	{
		if (self->exits[i].pid == pid)
			exitrec_remove(self, i);
		else
			i++;
	}
}

/* Is there a record for pid (-1: for any child) that is not ready yet --
*  a child that has ended and is still closing its descriptors? Interrupts
*  off. */
static int exitrec_closing(proc *self, int pid, int grp)
{
	int i;

	for (i = 0; i < PROC_EXITREC_MAX && self->exits[i].used; i++)
	{
		if (self->exits[i].ready) continue;
		if (wait_match(pid, grp, self->exits[i].pid, self->exits[i].pgid))
			return 1;
	}
	return 0;
}

/* Makes the record of the child pid in generation gen ready. 1 when there
*  was one; 0 when it was dropped meanwhile -- exits[] overflowed, or
*  spawnv() gave the slot to a new child of the same parent. Interrupts
*  off. */
static int exitrec_ready(proc *self, int pid, uint32_t gen)
{
	int i;

	for (i = 0; i < PROC_EXITREC_MAX && self->exits[i].used; i++)
	{
		if (self->exits[i].pid != pid || self->exits[i].gen != gen)
			continue;
		self->exits[i].ready = 1;
		return 1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* spawnv()                                                            */
/* ------------------------------------------------------------------ */

/* Everything spawnv() copies in from the caller, in one allocation: three
*  kilobytes, which is not something for a 4 KiB kernel stack. The strings
*  of argv and envp share TOS_ARG_MAX, as they share ARG_MAX on Unix. */
typedef struct
{
	const char    *argv[TOS_ARGV_MAX + 1];
	const char    *envp[TOS_ARGV_MAX + 1];
	char           strings[TOS_ARG_MAX];
	tos_spawn_opts opts;
} spawn_args;

/* Copies the NULL terminated vector at user address uvec into out[], the
*  strings into b->strings from *used on. *count is how many there were.
*  E2BIG past TOS_ARGV_MAX entries or TOS_ARG_MAX bytes, EFAULT for a
*  pointer that does not lead to a whole string. */
static int spawn_copy_vec(uint32_t uvec, const char **out, int *count,
                          spawn_args *b, uint32_t *used)
{
	uint32_t uptr;
	uint32_t room;
	int len;
	int n;

	for (n = 0; ; n++)
	{
		if (copy_from_user(&uptr, uvec + (uint32_t)n * 4, 4) != 0)
			return -TOS_EFAULT;
		if (uptr == 0) break;
		if (n >= TOS_ARGV_MAX) return -TOS_E2BIG;

		room = TOS_ARG_MAX - *used;
		len  = user_string_len(uptr, (int)room);
		if (len < 0)
		{
			/* No terminator in the room that is left: too long if all of
			*  that room can be read, a bad pointer if the string runs into
			*  something that cannot. */
			if (user_range_ok(uptr, 1, 0) && user_range_ok(uptr, room, 0))
				return -TOS_E2BIG;
			return -TOS_EFAULT;
		}

		if (copy_from_user(b->strings + *used, uptr, (uint32_t)len) != 0)
			return -TOS_EFAULT;
		b->strings[*used + (uint32_t)len] = '\0';

		out[n] = b->strings + *used;
		*used += (uint32_t)len + 1;
	}

	out[n] = 0;
	*count = n;
	return 0;
}

/* Why exec_spawn_vec() failed, as an errno. exec.c names the failures it
*  can (exec_last_errno()); for the rest the file decides: not there is
*  ENOENT, there but not loadable is ENOEXEC. */
static int spawn_errno(const char *path)
{
	uint32_t size;
	int e;

	e = exec_last_errno();
	if (e != 0) return -e;

	if (fat_mounted() && fat_size(path, &size) == 0) return -TOS_ENOEXEC;
	return -TOS_ENOENT;
}

/* An existing group the child is to join has to be one of the caller's
*  session, as for setpgid(); a new group or a new session is anybody's.
*  Checked again by nobody: between here and the child's first instruction
*  the group could empty, and the child then founds it anew under the old
*  number, which is harmless. */
static int spawn_group_ok(proc *self, const tos_spawn_opts *o)
{
	unsigned long irq;
	int ok;

	if (!(o->flags & TOS_SPAWN_PGROUP) || o->pgid == 0) return 1;

	irq = sysproc_irq_save();
	ok = sysproc_pgrp_alive(o->pgid, self->sid);
	sysproc_irq_restore(irq);
	return ok;
}

/* spawnv(path, argv, envp, tos_spawn_opts *opts) -> pid
*
*  argv NULL, or empty, gives the program its own file name as argv[0];
*  envp NULL gives it the default environment and an empty envp none at
*  all. opts NULL inherits 0, 1 and 2. The child runs at normal priority,
*  whatever the parent's, and it is running when the call returns.
*
*  opts->flags: TOS_SPAWN_PGROUP puts the child into group opts->pgid (0:
*  a new one it leads), TOS_SPAWN_SETSID makes it lead a new session whose
*  controlling terminal is the pty it gets as fd 0, if it is one. Never
*  both. See the head of this file. */
int sys_spawnv(struct regs *r)
{
	unsigned long irq;
	spawn_args *b;
	tos_spawn_opts *opts;
	const char *const *argv;
	const char *const *envp;
	uint32_t uargv;
	uint32_t uenvp;
	uint32_t uopts;
	uint32_t used;
	char *path;
	proc *self;
	proc *child;
	int32_t fd;
	int argc;
	int envc;
	int rc;
	int pid;
	int i;

	uargv = (uint32_t)r->ecx;
	uenvp = (uint32_t)r->edx;
	uopts = (uint32_t)r->esi;

	self = proc_self();
	if (self == 0) return -TOS_ENOMEM;

	rc = proc_path(self, 0, (uint32_t)r->ebx, &path);
	if (rc != 0) return rc;

	/* A kill waits from here until the child runs. b is on the heap and
	*  known only to this function, and between exec_spawn_vec() and
	*  taskmgr_task_start() the child is built and suspended: a parent
	*  killed in there -- Ctrl+C in the middle of a spawn -- would leave
	*  the buffer allocated and the child suspended for good, holding its
	*  slot, its memory and a reference on every descriptor it inherited.
	*  The loader's own stretch nests inside this one. */
	task_nokill_begin();

	b = (spawn_args *)malloc(sizeof(spawn_args));
	if (b == 0)
	{
		task_nokill_end();
		return -TOS_ENOMEM;
	}

	used = 0;
	argc = 0;
	envc = 0;
	rc   = 0;
	opts = 0;

	if (uargv != 0) rc = spawn_copy_vec(uargv, b->argv, &argc, b, &used);
	if (rc == 0 && uenvp != 0)
		rc = spawn_copy_vec(uenvp, b->envp, &envc, b, &used);

	/* The options are checked here rather than left to proc_create():
	*  a descriptor that is not open is cheaper to refuse before the image
	*  is loaded than after. */
	if (rc == 0 && uopts != 0)
	{
		/* The first 16 bytes are every program's; pgid and the word after
		*  it exist only for a caller that sets TOS_SPAWN_PGROUP, since a
		*  program built before v0.10 passes the short struct and reading
		*  past it could fault at the end of its stack. */
		memset(&b->opts, 0, sizeof(b->opts));
		if (copy_from_user(&b->opts, uopts,
		                   __builtin_offsetof(tos_spawn_opts, pgid)) != 0)
			rc = -TOS_EFAULT;
		else if ((b->opts.flags & TOS_SPAWN_PGROUP) &&
		         copy_from_user(&b->opts.pgid,
		                        uopts + __builtin_offsetof(tos_spawn_opts, pgid),
		                        sizeof(b->opts) -
		                        __builtin_offsetof(tos_spawn_opts, pgid)) != 0)
			rc = -TOS_EFAULT;
		else if ((b->opts.flags & ~(uint32_t)TOS_SPAWN_ALL) != 0 ||
		         (b->opts.flags & TOS_SPAWN_ALL) == TOS_SPAWN_ALL ||
		         ((b->opts.flags & TOS_SPAWN_PGROUP) &&
		          (b->opts.pgid < 0 || b->opts.pgid >= MAX_TASKS)))
			rc = -TOS_EINVAL;
		else if (!spawn_group_ok(self, &b->opts))
			rc = -TOS_EPERM;
		else
		{
			opts = &b->opts;
			/* fd_in, fd_out and fd_err are three consecutive fields. */
			for (i = 0; i < 3; i++)
			{
				fd = (&opts->fd_in)[i];
				if (fd >= 0 && proc_file(self, (int)fd) == 0) rc = -TOS_EBADF;
			}
		}
	}

	if (rc != 0)
	{
		free(b);
		task_nokill_end();
		return rc;
	}

	argv = (argc > 0) ? (const char *const *)b->argv : 0;
	envp = (uenvp != 0) ? (const char *const *)b->envp : 0;

	pid = exec_spawn_vec(path, argv, argc, envp, envc, opts,
	                     TASK_PRIORITY_NORMAL);
	free(b);

	if (pid < 0)
	{
		task_nokill_end();
		return spawn_errno(path);
	}

	/* The new session's terminal, while the child is still suspended:
	*  the first thing a login shell does may be to ask who is in front. */
	if (opts != 0 && (opts->flags & TOS_SPAWN_SETSID))
	{
		irq = sysproc_irq_save();
		child = proc_of(pid);
		if (child != 0) pty_make_ctty(child->fd[0], pid, pid);
		sysproc_irq_restore(irq);
	}

	irq = sysproc_irq_save();
	slots[pid].parent     = self->pid;
	slots[pid].parent_gen = self->gen;
	slots[pid].gen        = taskmgr_task_gen(pid);
	slots[pid].pending    = 1;
	slots[pid].kill_sig   = 0;

	/* A record the caller never collected for an earlier child in the
	*  same slot would now answer waitpid() for this one. On Unix the pid
	*  could not have been reused while that record was there; here the
	*  slot was, and the old answer goes. */
	exitrec_drop(self, pid);
	sysproc_irq_restore(irq);

	/* The resolver needs nothing here: dns.c keeps its owner's generation
	*  and so tells this program from one that died in the slot before in
	*  the middle of a lookup. The screen is left to its own sweep, which
	*  notices a dead owner by itself -- the shell's own program start does
	*  the same. */
	taskmgr_task_start(pid);

	task_nokill_end();
	return pid;
}

/* ------------------------------------------------------------------ */
/* The end of a child                                                  */
/* ------------------------------------------------------------------ */

/* The signal a Unix raises for exception number n. */
static int sysproc_exception_signal(int n)
{
	switch (n)
	{
	case 0:  return TOS_SIGFPE;     /* Division By Zero             */
	case 1:  return TOS_SIGTRAP;    /* Debug                        */
	case 3:  return TOS_SIGTRAP;    /* Breakpoint                   */
	case 6:  return TOS_SIGILL;     /* Invalid Opcode               */
	case 7:  return TOS_SIGFPE;     /* No Coprocessor               */
	case 9:  return TOS_SIGFPE;     /* Coprocessor Segment Overrun  */
	case 16: return TOS_SIGFPE;     /* x87 Floating-Point Error     */
	case 19: return TOS_SIGFPE;     /* SIMD Floating-Point          */
	default: return TOS_SIGSEGV;    /* page faults, protection, ... */
	}
}

/* The signal behind an abort, from the words the task manager kept. A
*  reason nobody here knows -- the loader giving up, "taskmgr -k" -- is
*  SIGKILL: the task was ended from outside and did not choose to be. */
static int sysproc_abort_signal(const char *why)
{
	int i;

	if (strcmp(why, SYSPROC_CTRL_C) == 0) return TOS_SIGINT;

	for (i = 0; i < SYSPROC_EXCEPTIONS; i++)
		if (strcmp(why, exception_messages[i]) == 0)
			return sysproc_exception_signal(i);

	return TOS_SIGKILL;
}

/* How the program behind p ended, as waitpid() reports it. */
static int sysproc_status(proc *p)
{
	unsigned long irq;
	int sig;

	if (p->exit_wstatus >= 0) return p->exit_wstatus;

	irq = sysproc_irq_save();
	sig = (slots[p->pid].kill_sig > 0 && slots[p->pid].kill_gen == p->gen)
	      ? slots[p->pid].kill_sig : 0;
	sysproc_irq_restore(irq);
	if (sig > 0) return TOS_W_SIGNALED(sig);

	/* The words are the slot's current occupant's, so only if that is
	*  still this program -- which it is, see taskmgr_task_error(). */
	if (taskmgr_task_gen(p->pid) != p->gen)
		return TOS_W_SIGNALED(TOS_SIGKILL);

	return TOS_W_SIGNALED(sysproc_abort_signal(taskmgr_task_error(p->pid)));
}

/* The parent of the program behind p, if it is still there. Interrupts
*  off. */
static proc *sysproc_parent_of(proc *p)
{
	proc *parent;

	parent = (p->parent >= 0) ? proc_of(p->parent) : 0;
	if (parent != 0 && parent->gen != p->parent_gen) parent = 0;
	return parent;
}

/* proc.c, from proc_release(), with interrupts off and in the step that
*  takes p out of the table: the program behind p is ending. Its status is
*  fixed now, while the slot's words (taskmgr_task_error()) are still its
*  own, and its parent gets a record that is not ready yet. */
void sysproc_task_ending(proc *p)
{
	unsigned long irq;
	proc *parent;
	int status;

	status = sysproc_status(p);

	irq = sysproc_irq_save();

	if (slots[p->pid].gen == p->gen) slots[p->pid].pending = 0;
	if (slots[p->pid].kill_gen == p->gen) slots[p->pid].kill_sig = 0;

	parent = sysproc_parent_of(p);
	if (parent != 0) exitrec_push(parent, p->pid, p->gen, status, p->pgid);

	sysproc_irq_restore(irq);
}

/* proc.c, from proc_release(), once the program behind p has no
*  descriptor left: its record becomes one waitpid() hands out, and the
*  parent hears of it. */
void sysproc_task_gone(proc *p)
{
	const void *chan;
	unsigned long irq;
	proc *parent;

	chan = 0;

	irq = sysproc_irq_save();

	parent = sysproc_parent_of(p);
	if (parent != 0 && exitrec_ready(parent, p->pid, p->gen))
		chan = &parent->exits;

	sysproc_irq_restore(irq);

	/* After the parent's proc may be gone again: a wake only compares
	*  addresses. */
	if (chan != 0) task_wake(chan);
}

/* Whether self has a child -- pid, or any for -1, in group grp or any for
*  0 -- that has not ended yet, or has ended and is still closing its
*  descriptors. Interrupts off. */
static int sysproc_has_child(proc *self, int pid, int grp)
{
	sysproc_slot *s;
	proc *c;
	int first;
	int last;
	int i;

	/* Ended, recorded, and not ready for waitpid() yet. */
	if (exitrec_closing(self, pid, grp)) return 1;

	first = (pid >= 0) ? pid : 0;
	last  = (pid >= 0) ? pid : MAX_TASKS - 1;

	for (i = first; i <= last && i < MAX_TASKS; i++)
	{
		if (i == self->pid) continue;

		/* Started by spawnv(), not recorded yet. A group is a proc's,
		*  and between spawnv() and the record the child always has one,
		*  so a question about a group is answered below. */
		s = &slots[i];
		if (grp == 0 && s->pending && s->parent == self->pid &&
		    s->parent_gen == self->gen && s->gen == taskmgr_task_gen(i))
			return 1;

		/* Any other running child: a proc that names self as its
		*  parent. The spawn call that started children without a slot
		*  is retired, so this asks nothing of how the child was started
		*  and costs nothing to keep. */
		c = proc_of(i);
		if (c != 0 && c->parent == self->pid && c->parent_gen == self->gen &&
		    (grp == 0 || c->pgid == grp))
			return 1;
	}
	return 0;
}

/* waitpid(pid, int *status, options) -> pid, 0 with WNOHANG and nothing
*  yet, -TOS_ECHILD when there is nothing to wait for.
*
*  pid > 0 waits for that child, -1 for any, 0 for any in the caller's
*  process group, below -1 for any in group -pid. */
int sys_waitpid(struct regs *r)
{
	proc_exitrec rec;
	unsigned long irq;
	uint32_t ustatus;
	proc *self;
	int want;
	int grp;
	int opts;

	want    = (int)r->ebx;
	ustatus = (uint32_t)r->ecx;
	opts    = (int)r->edx;

	if (opts & ~TOS_WNOHANG) return -TOS_EINVAL;
	if (want >= MAX_TASKS || want <= -MAX_TASKS) return -TOS_ECHILD;

	if (ustatus != 0 && !user_range_ok(ustatus, sizeof(int32_t), 1))
		return -TOS_EFAULT;

	self = proc_self();
	if (self == 0) return -TOS_ECHILD;

	/* Which children: want a pid or -1, grp a group or 0. */
	grp = 0;
	if (want == 0)
	{
		grp  = self->pgid;
		want = -1;
	}
	else if (want < -1)
	{
		grp  = -want;
		want = -1;
	}

	for (;;)
	{
		irq = sysproc_irq_save();

		if (exitrec_take(self, want, grp, &rec))
		{
			sysproc_irq_restore(irq);
			if (ustatus != 0)
				copy_to_user(ustatus, &rec.status, sizeof(int32_t));
			return rec.pid;
		}

		if (!sysproc_has_child(self, want, grp))
		{
			sysproc_irq_restore(irq);
			return -TOS_ECHILD;
		}

		if (opts & TOS_WNOHANG)
		{
			sysproc_irq_restore(irq);
			return 0;
		}

		task_wait(&self->exits, SYSPROC_WAIT_MS);
		sysproc_irq_restore(irq);
	}
}

/* ------------------------------------------------------------------ */
/* kill()                                                              */
/* ------------------------------------------------------------------ */

/* "Killed by signal N", for "ps" -- the words the task manager keeps. */
static void sysproc_kill_words(char *out, int sig)
{
	char digits[4];
	int n;

	strcpy(out, "Killed by signal ");
	n = 0;
	do
	{
		digits[n++] = (char)('0' + sig % 10);
		sig /= 10;
	}
	while (sig > 0 && n < 3);

	out += strlen(out);
	while (n > 0) *out++ = digits[--n];
	*out = '\0';
}

/* Whether the program behind p still runs: it may have ended and not
*  been released yet. Interrupts off. */
static int sysproc_alive(const proc *p)
{
	int state;

	state = taskmgr_task_state(p->pid);
	return state != TASK_STATE_EXITED && state != TASK_STATE_ABORTED &&
	       state != TASK_STATE_NULL;
}

/* Signals whose default action is to do nothing: accepted, and ignored. */
static int sysproc_sig_ignored(int sig)
{
	return sig == 0 || sig == SYSPROC_SIGCHLD || sig == SYSPROC_SIGURG ||
	       sig == SYSPROC_SIGWINCH || sig == SYSPROC_SIGCONT;
}

/* Ends the program behind p with sig, unless the signal is one that does
*  nothing. Interrupts off, and they stay off from the caller's look at p
*  to here, so that the task looked at is the one aborted -- the slot
*  cannot change hands in between. The abort only changes states, which is
*  why the exception handler may call it from an interrupt. Not for the
*  calling task: see sysproc_signal_group() in proc.h. */
static void sysproc_signal_one(proc *p, int sig, const char *why)
{
	if (sysproc_sig_ignored(sig)) return;

	slots[p->pid].kill_sig = sig;
	slots[p->pid].kill_gen = p->gen;
	taskmgr_task_kill(p->pid, sig, why);
}

int sysproc_pgrp_alive(int pgid, int sid)
{
	proc *p;
	int i;

	if (pgid <= 0) return 0;
	for (i = 0; i < MAX_TASKS; i++)
	{
		p = proc_of(i);
		if (p == 0 || p->pgid != pgid || !sysproc_alive(p)) continue;
		if (sid >= 0 && p->sid != sid) continue;
		return 1;
	}
	return 0;
}

int sysproc_session_alive(int sid)
{
	proc *p;
	int i;

	if (sid <= 0) return 0;
	for (i = 0; i < MAX_TASKS; i++)
	{
		p = proc_of(i);
		if (p != 0 && p->sid == sid && sysproc_alive(p)) return 1;
	}
	return 0;
}

int sysproc_id_in_use(int id)
{
	proc *p;
	int i;

	if (id <= 0) return 0;
	for (i = 0; i < MAX_TASKS; i++)
	{
		p = proc_of(i);
		if (p == 0 || !sysproc_alive(p)) continue;
		if (p->pgid == id || p->sid == id) return 1;
	}
	return 0;
}

int sysproc_signal_group(int pgid, int sid, int sig, int self_later)
{
	char why[32];
	proc *p;
	int self;
	int n;
	int i;

	if (pgid <= 0) return 0;
	sysproc_kill_words(why, sig);
	self = taskmgr_get_currpid();

	n = 0;
	for (i = 0; i < MAX_TASKS; i++)
	{
		p = proc_of(i);
		if (p == 0 || p->pgid != pgid || !sysproc_alive(p)) continue;
		if (sid >= 0 && p->sid != sid) continue;
		if ((self_later & SYSPROC_SIG_SPARE_LEADER) && p->pid == p->sid)
			continue;
		n++;
		if (i != self)
			sysproc_signal_one(p, sig, why);
		else if ((self_later & SYSPROC_SIG_LATER) && !sysproc_sig_ignored(sig))
		{
			slots[i].later_sig = sig;
			slots[i].later_gen = p->gen;
		}
	}
	return n;
}

int sysproc_signal_leader(int sid, int sig)
{
	char why[32];
	proc *p;

	p = proc_of(sid);
	if (p == 0 || p->sid != sid || !sysproc_alive(p)) return 0;
	if (sid == taskmgr_get_currpid()) return 1;

	sysproc_kill_words(why, sig);
	sysproc_signal_one(p, sig, why);
	return 1;
}

/* A program that signalled itself has nothing to return to. Its time is
*  already taken (taskmgr_task_abort()), so the next tick switches away for
*  good. */
static void sysproc_end_self(proc *self, int sig, const char *why)
{
	unsigned long irq;

	irq = sysproc_irq_save();
	sysproc_signal_one(self, sig, why);
	sysproc_irq_restore(irq);

	for (;;)
		__asm__ __volatile__ ("sti; hlt");
}

void sysproc_signal_deliver(void)
{
	unsigned long irq;
	char why[32];
	proc *self;
	int sig;

	self = proc_self();
	if (self == 0) return;

	irq = sysproc_irq_save();
	sig = 0;
	if (slots[self->pid].later_sig > 0 &&
	    slots[self->pid].later_gen == self->gen)
		sig = slots[self->pid].later_sig;
	slots[self->pid].later_sig = 0;
	sysproc_irq_restore(irq);

	if (sig == 0) return;
	sysproc_kill_words(why, sig);
	sysproc_end_self(self, sig, why);
}

/* kill(pid, sig). Ends a program with a signal -- any program with a proc,
*  which is every ring 3 program; the shell and the kernel's own tasks have
*  none and cannot be named. sig 0 only asks whether pid is there. pid 0
*  is the caller's process group, below -1 the group -pid; -1 is refused
*  (see the head of this file). A group that takes the caller with it ends
*  the others first. */
int sys_kill(struct regs *r)
{
	unsigned long irq;
	char why[32];
	proc *self;
	proc *p;
	int pid;
	int sig;
	int grp;
	int n;

	pid = (int)r->ebx;
	sig = (int)r->ecx;

	if (sig < 0 || sig >= SYSPROC_NSIG) return -TOS_EINVAL;
	if (pid == -1) return -TOS_EINVAL;
	if (pid >= MAX_TASKS || pid <= -MAX_TASKS) return -TOS_ESRCH;

	/* Nothing is ever stopped, so nothing can be continued -- see the head
	*  of this file. */
	if (sig == SYSPROC_SIGSTOP || sig == SYSPROC_SIGTSTP ||
	    sig == SYSPROC_SIGTTIN || sig == SYSPROC_SIGTTOU)
		return -TOS_EINVAL;

	self = proc_self();
	if (self == 0) return -TOS_ESRCH;

	sysproc_kill_words(why, sig);

	if (pid <= 0)
	{
		grp = (pid == 0) ? self->pgid : -pid;

		irq = sysproc_irq_save();
		n = sysproc_signal_group(grp, -1, sig, 0);
		sysproc_irq_restore(irq);

		if (n == 0) return -TOS_ESRCH;
		if (self->pgid == grp && !sysproc_sig_ignored(sig))
			sysproc_end_self(self, sig, why);
		return 0;
	}

	irq = sysproc_irq_save();

	p = proc_of(pid);
	if (p == 0)
	{
		sysproc_irq_restore(irq);
		return -TOS_ESRCH;
	}

	/* A program that has ended but not been released yet is there to be
	*  asked about, but has nothing left to end. */
	if (sysproc_sig_ignored(sig) || !sysproc_alive(p))
	{
		sysproc_irq_restore(irq);
		return 0;
	}

	if (p == self)
	{
		sysproc_irq_restore(irq);
		sysproc_end_self(self, sig, why);
	}

	sysproc_signal_one(p, sig, why);
	sysproc_irq_restore(irq);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Process groups and sessions                                         */
/* ------------------------------------------------------------------ */

/* setpgid(pid or 0, pgid or 0): the caller, or a child of it, into group
*  pgid of the caller's session -- a new one when pgid is the program's own
*  pid. A session leader stays where it is. */
int sys_setpgid(struct regs *r)
{
	unsigned long irq;
	proc *self;
	proc *p;
	int pid;
	int pgid;
	int rc;

	self = proc_self();
	if (self == 0) return -TOS_ESRCH;

	pid  = (int)r->ebx;
	pgid = (int)r->ecx;
	if (pid < 0 || pgid < 0) return -TOS_EINVAL;
	if (pid >= MAX_TASKS || pgid >= MAX_TASKS) return -TOS_ESRCH;
	if (pid == 0) pid = self->pid;
	if (pgid == 0) pgid = pid;

	irq = sysproc_irq_save();

	p = proc_of(pid);
	if (p == 0 || (p != self && !(p->parent == self->pid &&
	                              p->parent_gen == self->gen)))
		rc = -TOS_ESRCH;
	else if (p->sid != self->sid || p->pid == p->sid)
		rc = -TOS_EPERM;
	else if (pgid != p->pid && !sysproc_pgrp_alive(pgid, self->sid))
		rc = -TOS_EPERM;
	else if (pgid == p->pid && sysproc_pgrp_alive(pgid, -1) &&
	         !sysproc_pgrp_alive(pgid, self->sid))
		/* The program's own number as a group that is already there --
		*  and in another session. Not possible while a group's id is never
		*  handed out as a pid again (sysproc_id_in_use()), and refused
		*  here as well, so that the rule "a group of the caller's session"
		*  does not hang on that alone. */
		rc = -TOS_EPERM;
	else
	{
		p->pgid = pgid;
		rc = 0;
	}

	sysproc_irq_restore(irq);
	return rc;
}

/* setsid() -> the new session's id, the caller's pid. Refused to a group
*  leader, whose group would otherwise be left in a session it no longer
*  leads -- which is why a program the kernel starts, leader of everything
*  it has, cannot, and why a server starts its logins with
*  TOS_SPAWN_SETSID instead. */
int sys_setsid(struct regs *r)
{
	unsigned long irq;
	proc *self;
	int rc;

	(void)r;
	self = proc_self();
	if (self == 0) return -TOS_ESRCH;

	irq = sysproc_irq_save();
	if (self->pgid == self->pid || sysproc_pgrp_alive(self->pid, -1))
		rc = -TOS_EPERM;
	else
	{
		self->sid  = self->pid;
		self->pgid = self->pid;
		rc = self->pid;
	}
	sysproc_irq_restore(irq);
	return rc;
}

/* getpgid(pid or 0) -> its process group. */
int sys_getpgid(struct regs *r)
{
	unsigned long irq;
	proc *self;
	proc *p;
	int pid;
	int rc;

	self = proc_self();
	if (self == 0) return -TOS_ESRCH;

	pid = (int)r->ebx;
	if (pid == 0) return self->pgid;
	if (pid < 0) return -TOS_EINVAL;
	if (pid >= MAX_TASKS) return -TOS_ESRCH;

	irq = sysproc_irq_save();
	p = proc_of(pid);
	rc = (p != 0) ? p->pgid : -TOS_ESRCH;
	sysproc_irq_restore(irq);
	return rc;
}

/* ------------------------------------------------------------------ */
/* getppid() and time                                                  */
/* ------------------------------------------------------------------ */

/* getppid() -- the parent while it still runs, else 0. A Unix would answer
*  1, the process that adopts orphans; there is no such process here, and 0
*  is what a program started by the kernel shell gets anyway. */
int sys_getppid(struct regs *r)
{
	unsigned long irq;
	proc *p;
	proc *parent;
	int answer;

	(void)r;

	p = proc_self();
	if (p == 0 || p->parent < 0) return 0;

	irq = sysproc_irq_save();
	parent = proc_of(p->parent);
	answer = (parent != 0 && parent->gen == p->parent_gen) ? p->parent : 0;
	sysproc_irq_restore(irq);

	return answer;
}

/* clock_gettime(clock, tos_timespec *out). Millisecond resolution: that is
*  what the timer ticks at, and claiming nanoseconds would be inventing
*  digits. */
int sys_clock_gettime(struct regs *r)
{
	tos_timespec ts;
	uint32_t out;
	int64_t ms;

	out = (uint32_t)r->ecx;

	switch ((int)r->ebx)
	{
	case TOS_CLOCK_REALTIME:  ms = clock_realtime_ms();     break;
	case TOS_CLOCK_MONOTONIC: ms = (int64_t)timer_ms64();   break;
	default:                  return -TOS_EINVAL;
	}

	if (!user_range_ok(out, sizeof(ts), 1)) return -TOS_EFAULT;

	memset(&ts, 0, sizeof(ts));
	ts.sec  = ms / 1000;
	ts.nsec = (int32_t)(ms % 1000) * 1000000;
	copy_to_user(out, &ts, sizeof(ts));
	return 0;
}

/* nanosleep(const tos_timespec *req, tos_timespec *rem). Rounded up to the
*  next millisecond, the timer's resolution -- never down, which would let a
*  program that sleeps "a little" not sleep at all. There are no signals to
*  cut a sleep short, so rem is always zero. */
#define NANOSLEEP_CHUNK_MS  60000

int sys_nanosleep(struct regs *r)
{
	tos_timespec req;
	tos_timespec zero;
	uint32_t urem;
	int64_t ms;
	int chunk;

	if (copy_from_user(&req, (uint32_t)r->ebx, sizeof(req)) != 0)
		return -TOS_EFAULT;
	if (req.sec < 0 || req.nsec < 0 || req.nsec > 999999999)
		return -TOS_EINVAL;

	urem = (uint32_t)r->ecx;
	if (urem != 0 && !user_range_ok(urem, sizeof(zero), 1))
		return -TOS_EFAULT;

	ms = req.sec * 1000 + ((int64_t)req.nsec + 999999) / 1000000;

	/* sleep() caps one wait at ten minutes; a longer request is a series
	*  of shorter ones. */
	while (ms > 0)
	{
		chunk = ms > NANOSLEEP_CHUNK_MS ? NANOSLEEP_CHUNK_MS : (int)ms;
		sleep(chunk);
		ms -= chunk;
	}

	if (urem != 0)
	{
		memset(&zero, 0, sizeof(zero));
		copy_to_user(urem, &zero, sizeof(zero));
	}
	return 0;
}
