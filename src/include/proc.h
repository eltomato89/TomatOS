/* TomatOS - processes: descriptors, working directory, parent
*  Desc: What a ring 3 program owns beyond its address space and its slot.
*
*  The task manager (tasks.c) knows tasks: a slot, a state, a stack, an
*  address space. That is enough to run a program and not enough to run a
*  POSIX one, which also has a table of open files, a working directory and
*  a parent that may want to know how it ended. This is that, one struct
*  proc per ring 3 task, kept beside the task table rather than inside it:
*  kernel tasks have none, and the task manager stays the one file that
*  schedules.
*
*  WHO OWNS WHAT
*
*    struct proc     one per program, created by the loader (exec.c) before
*                    the program first runs, released when it ends. Found by
*                    pid, and checked against the slot's GENERATION
*                    (taskmgr_task_gen()), because pids are slot numbers and
*                    are handed out again.
*    kfile           one per OPEN FILE DESCRIPTION -- what open(), socket()
*                    or win_create() made. Several descriptors, in one
*                    process (dup) or in several (a child inherits its
*                    parent's), may point at the same kfile and share its
*                    offset and flags; refs counts them.
*    kfile_ops       what a kind of kfile can do. One table per kind, owned
*                    by the file that implements the kind: sysfile.c for
*                    files and directories, fdcon.c for the console,
*                    syssock.c for sockets, syswin.c for windows, pipe.c
*                    for pipes, pty.c for both ends of a pseudo-terminal.
*
*  RULES every kind follows -- written down here because each kind lives in
*  a file of its own and all of them meet in the same table:
*
*    1. A process is single threaded, so only its own task changes its
*       descriptor table, and only from inside its own system calls. The one
*       exception is the release when it ends, which claims the whole proc
*       first (proc_release()).
*    2. refs changes with interrupts off: two processes sharing a kfile can
*       close it at the same moment from two tasks.
*    3. release() may run in ANOTHER task than the one that opened the file
*       -- the reaper, cleaning up after a program that was aborted -- and
*       then in the kernel's address space. It must not touch user memory,
*       and it must not map or unmap pages in any address space but the
*       CURRENT one. It may sleep (take the FAT lock, wait for the network).
*       Which task it runs in says nothing about how the program ended --
*       a spawn that reuses a dead program's slot releases it in the
*       spawning program -- so a kind that ends differently after an abort
*       asks f->aborted.
*    4. poll() never blocks. It answers the TOS_POLL* bits that are true
*       right now and stores a WAIT CHANNEL in *chan: the address that
*       somebody passes to task_wake() when the answer may have changed.
*       The address must stay valid while the kfile is open. A kind whose
*       answer never changes (a file is always readable) stores 0.
*    5. read(), write(), getdents() and ioctl() get user addresses that are
*       already checked for the length given (writable where data goes
*       out) and copy straight to or from them -- the active address space
*       is the caller's.
*    6. Handlers keep their locals small: the kernel stack is 4 KiB and the
*       build refuses any function with a frame over KSTACK_FRAME_MAX (see
*       the Makefile). A path goes into the proc's scratch buffers, which
*       proc_path() fills, never onto the stack.
*    7. A call that waits tests its condition with interrupts off and then
*       blocks in task_wait() or task_wait_any(), and whatever changes the
*       condition calls task_wake() on the channel poll() reports (rule 4).
*       Tested with interrupts on, a wake can land between the test and the
*       block and is lost.
*    8. Every call from 40 up answers -TOS_Exxx on failure, never a bare -1:
*       libtomatos negates the result into errno and nothing else.
*/
#ifndef __PROC_H
#define __PROC_H

#include <stdint.h>
#include <tomatos/abi.h>

/* The kinds of open file. */
#define KF_FILE      1
#define KF_DIR       2
#define KF_CONSOLE   3
#define KF_SOCKET    4
#define KF_WINDOW    5
#define KF_PIPE      6
#define KF_PTY       7      /* either end; pty.c tells them apart     */

typedef struct kfile kfile;

typedef struct
{
	/* Bytes moved, 0 at the end, or -TOS_E*. NULL: the kind cannot. */
	int  (*read)(kfile *f, void *ubuf, uint32_t len);
	int  (*write)(kfile *f, const void *ubuf, uint32_t len);
	/* *off in, the new position out. NULL: TOS_ESPIPE. */
	int  (*lseek)(kfile *f, int64_t *off, int whence);
	/* Fills a KERNEL structure; proc.c copies it out. */
	int  (*stat)(kfile *f, tos_stat *st);
	int  (*getdents)(kfile *f, void *ubuf, uint32_t len);
	int  (*truncate)(kfile *f, uint32_t len);
	int  (*fsync)(kfile *f);
	int  (*ioctl)(kfile *f, uint32_t request, uint32_t arg);
	/* Rule 4 above. NULL: always readable and writable. */
	int  (*poll)(kfile *f, int events, const void **chan);
	/* The last reference is gone. Rule 3 above. */
	void (*release)(kfile *f);
} kfile_ops;

struct kfile
{
	int              refs;
	int              kind;      /* KF_*                                  */
	uint32_t         flags;     /* TOS_O_ACCMODE bits, TOS_O_APPEND,
	                               TOS_O_NONBLOCK                        */
	int64_t          pos;       /* the shared offset, where there is one */
	const kfile_ops *ops;
	void            *obj;       /* the kind's own object                 */

	/* Set just before release() when the last reference went with a
	*  program that was aborted -- a fault, kill(), Ctrl+C -- rather than
	*  closed or exited (proc_release()). 0 for every other last close. */
	int              aborted;
};

/* Descriptor flags, per descriptor rather than per kfile. */
#define PROC_FD_CLOEXEC  TOS_FD_CLOEXEC

/* What a parent learns about a child that ended, for waitpid(). Written by
*  sysproc_task_ending() into the PARENT's proc when the child's proc is
*  claimed for release, and made ready by sysproc_task_gone() once the
*  child's descriptors are closed. Until then waitpid() does not hand it
*  out, but knows from it that there is a child to wait for. */
typedef struct
{
	int      pid;
	uint32_t gen;
	int      status;            /* TOS_W_EXITCODE() or TOS_W_SIGNALED()  */
	int      pgid;              /* its process group, for waitpid(0 / -g) */
	int      used;
	int      ready;             /* the child's descriptors are closed    */
} proc_exitrec;

#define PROC_EXITREC_MAX  8

/* The window area in a program's address space, in granules of 4 MiB -- see
*  syswin.c. Between the framebuffer window and the user stacks. */
#define PROC_WIN_BASE     0xB1000000u
#define PROC_WIN_GRANULE  0x00400000u
#define PROC_WIN_GRANULES 58

typedef struct proc
{
	int          pid;
	uint32_t     gen;           /* the slot's generation at creation     */
	int          parent;        /* -1: started by the kernel (the shell) */
	uint32_t     parent_gen;

	/* The process group and the session (sysproc.c, docs/processes.md).
	*  A program the kernel starts leads both; every other one is born
	*  into its parent's, unless spawnv() was told otherwise. Read by
	*  other tasks with interrupts off, written only by the task itself
	*  (setpgid(), setsid()) or by its parent before it runs. */
	int          pgid;
	int          sid;

	kfile       *fd[TOS_OPEN_MAX];
	uint8_t      fdflags[TOS_OPEN_MAX];

	char         cwd[TOS_PATH_MAX];      /* absolute, normalised, no
	                                        trailing slash but for "/"    */
	char         scratch[2][TOS_PATH_MAX];

	proc_exitrec exits[PROC_EXITREC_MAX];

	/* How the program ended, when it said so itself: TOS_W_EXITCODE() of
	*  the value it passed to exit(), set by sys_exit() just before the
	*  release -- which runs before the task manager records the status,
	*  so sysproc_task_ending() could not find it there. -1 for a program
	*  that was aborted (a fault, Ctrl+C, kill()); for those the task
	*  manager's abort reason is already recorded when the reaper
	*  releases the proc. */
	int          exit_wstatus;

	uint64_t     winmap;        /* granules of the window area in use    */
} proc;

/* --- processes ------------------------------------------------------------ */

/* The calling program's proc, or 0 when the caller is a kernel task. A ring
*  3 task started without one (the shell's isolation demos build tasks by
*  hand) gets one here, on first use, with the console on 0, 1 and 2. */
extern proc *proc_self(void);

/* The proc of pid, if pid is alive and its proc belongs to this occupant of
*  the slot; else 0. Call with interrupts off and keep them off while using
*  the pointer: another task's proc is freed when that task is reaped. */
extern proc *proc_of(int pid);

/* Called by the loader for a task it has built and not yet started. The
*  parent is the calling task if it has a proc, else none. The child gets
*  the parent's working directory and every descriptor without
*  PROC_FD_CLOEXEC; opts (may be 0) remaps 0, 1 and 2. A parent without a
*  proc -- the kernel shell -- gives the console on 0, 1 and 2.
*  0, or -TOS_ENOMEM / -TOS_EBADF. */
extern int proc_create(int pid, const tos_spawn_opts *opts);

/* The program has ended, or its slot is about to be reused: close
*  everything, tell the parent, free the proc. Releases whatever proc the
*  slot holds at the moment of the call, without asking whether its
*  program has ended -- so only for a caller that owns the slot: the
*  program itself (sys_exit()), or the spawn that has picked the slot for
*  a new program (proc_slot_recycled()). The claim is made with interrupts
*  off, so a second call, or the reaper getting there first, finds nothing
*  and does nothing. */
extern void proc_release(int pid);

/* sys_exit(), for the calling program, before proc_release(): records
*  the status it passed so that the release can hand it to the parent. */
extern void proc_note_exit(int status);

/* The reaper's sweep: releases the proc of every task that has ended,
*  deciding that and claiming the proc in one step with interrupts off --
*  it owns no slot, and a proc it looked at a moment earlier may have been
*  released by its own program or replaced by a new program's since. */
extern void proc_reap_dead(void);

/* tasks.c, before a slot is given to a new task. */
extern void proc_slot_recycled(int slot);

/* --- descriptors ---------------------------------------------------------- */

/* A new open file description with one reference. 0 when out of memory. */
extern kfile *kfile_new(int kind, const kfile_ops *ops, void *obj,
                        uint32_t flags);
extern void   kfile_ref(kfile *f);
extern void   kfile_put(kfile *f);

/* lseek() for a kind with a position and a size: SEEK_SET, SEEK_CUR or
*  SEEK_END by *off; refuses a negative result. Sets f->pos and *off. */
extern int    kfile_seek_to(kfile *f, int64_t *off, int whence, int64_t size);

/* The kfile behind fd in p, or 0. */
extern kfile *proc_file(proc *p, int fd);

/* Installs f at the lowest free descriptor >= from and answers it, or
*  -TOS_EMFILE. Takes over the caller's reference. */
extern int    proc_fd_install(proc *p, kfile *f, int from, int fdflags);

/* --- paths ---------------------------------------------------------------- */

/* Reads the path at user address upath into p->scratch[which], makes it
*  absolute against the working directory and normalises it: no "." or
*  ".." left, no doubled or trailing slash. *out points at the result.
*  0, or -TOS_EFAULT / -TOS_ENAMETOOLONG / -TOS_ENOENT (an empty path). */
extern int proc_path(proc *p, int which, uint32_t upath, char **out);

/* The same for a path already in kernel memory, into p->scratch[which]. */
extern int proc_path_k(proc *p, int which, const char *path, char **out);

/* path made absolute against cwd and canonical, into out (TOS_PATH_MAX
*  bytes): what the kernel shell's "cd" and a relative program path need.
*  0, -TOS_ENOENT (empty) or -TOS_ENAMETOOLONG. */
extern int proc_path_join(const char *cwd, const char *path, char *out);

/* The working directory of a program that has not started yet, set by
*  the kernel shell after exec_spawn_path(). 0, -TOS_ESRCH or -TOS_EINVAL. */
extern int proc_set_cwd(int pid, const char *path);

/* --- the console ---------------------------------------------------------- */

/* A new kfile for the console, one reference (fdcon.c). */
extern kfile *fdcon_open(void);

/* --- hooks into the parts that keep per-process state of their own -------- */

/* sysproc.c: the program behind p is ending. Its status is fixed and a
*  record that is not ready yet goes into the parent's exits[]. Called by
*  proc_release() with interrupts off, in the same step that takes p out of
*  the table, so that there is no moment in which the child is neither in
*  the table nor known to its parent -- and none in which its slot can be
*  given to a new program before the record is there. */
extern void sysproc_task_ending(proc *p);

/* sysproc.c: every descriptor of the program behind p is closed; the
*  record becomes one waitpid() hands out, and the parent is woken. Called
*  by proc_release() last, before p is freed. A parent that waited for the
*  child can then rename or delete a file the child had open, and finds a
*  socket the child held closed. */
extern void sysproc_task_gone(proc *p);

/* tty.c: undo terminal settings the program made. */
extern void tty_task_gone(int pid);

/* --- process groups and sessions (sysproc.c) ------------------------------ */

/* Whether a running program is in group pgid (and, sid >= 0, in session
*  sid); whether any is in session sid. Interrupts off. */
extern int  sysproc_pgrp_alive(int pgid, int sid);
extern int  sysproc_session_alive(int sid);

/* Whether id is the process group id or the session id of a running
*  program: a dead slot with that number is not handed out again
*  (find_free_slot() in tasks.c). Interrupts off. */
extern int  sysproc_id_in_use(int id);

/* Ends every program in group pgid -- or, for the second, the session
*  sid's leader -- with sig, as kill() would. sid >= 0 limits the first to
*  members of that session, which a terminal asks for: its foreground group
*  is one of its own session's, and a number that has since come to mean a
*  group somewhere else must not be hit; -1 is any session, kill()'s. For a terminal, which sends
*  them from inside its line discipline: interrupts off, and nothing waits.
*  The calling task is never one of them: it is in the middle of a system
*  call that may yet block, and a wait would make an aborted task runnable
*  again. kill() ends its caller itself, last. A terminal asks with
*  self_later 1 instead: the signal is kept for the caller, and
*  sysproc_signal_deliver() ends it once it is back where nothing is held
*  and nothing waits -- tty_pump() calls it. Without that a program that
*  read its own ^C, or wrote one into the master of the terminal it is in
*  front of, outlived its own Ctrl+C. Answers how many there were, the
*  caller included when it is one.
*
*  self_later is a set of bits: SYSPROC_SIG_LATER is the above, and
*  SYSPROC_SIG_SPARE_LEADER leaves the session's leader alone (it is not
*  counted either) -- what a pty asks for when Ctrl+C or Ctrl+\ is typed.
*  The leader of a pty's session is the shell the Terminal or sshd
*  started, and a Unix shell ignores SIGINT, which no program here can:
*  there are no handlers. Without this the shell had to keep ISIG off
*  whenever its own group was in front, and a job it started could read
*  the terminal's settings before the shell switched ISIG back on -- and
*  keep them, without Ctrl+C, for good. */
#define SYSPROC_SIG_LATER         1
#define SYSPROC_SIG_SPARE_LEADER  2
extern int  sysproc_signal_group(int pgid, int sid, int sig,
                                 int self_later);
extern int  sysproc_signal_leader(int sid, int sig);

/* Ends the caller with a signal sysproc_signal_group() kept for it, if
*  there is one; returns otherwise. Interrupts on, and not inside a
*  task_nokill_begin() stretch, whose kill would wait for an end that never
*  comes. */
extern void sysproc_signal_deliver(void);

/* --- pseudo-terminals ------------------------------------------------------ */

/* pty.c: if f is a pty's slave, it becomes session sid's controlling
*  terminal with pgrp in front -- spawnv()'s TOS_SPAWN_SETSID -- unless
*  another session that still has a member controls it, as for TIOCSCTTY;
*  the new session then has no controlling terminal. */
extern void pty_make_ctty(kfile *f, int sid, int pgrp);

/* syswin.c: anything window related the program held that is not a
*  descriptor -- in particular, being the desktop. */
extern void syswin_task_gone(int pid);

#endif
