/* TomatOS - pseudo-terminals
*  Desc: openpty(): a terminal whose keyboard and screen are a program.
*
*  The desktop's Terminal and an SSH login both need what the console has
*  -- a line discipline with echo and line editing, Ctrl+C for the job in
*  front, termios for the programs that want raw keys -- for a shell that
*  is not on the console. A pseudo-terminal is that: a pair of descriptors.
*  The SLAVE is the terminal the shell and its programs have as 0, 1 and 2;
*  the MASTER is held by the program that plays keyboard and screen.
*
*      master write  ->  in[]   -> line discipline (tty.c) -> slave read
*      slave write   ->  output processing (ONLCR) -> out[] -> master read
*                        echo, from the line discipline, -^
*
*  The line discipline is tty.c's, on an instance of its own (struct tty is
*  the first member here), so a pty edits lines, echoes and turns Ctrl+C
*  into a signal exactly as the console does; tty.h says which four
*  operations differ, and this file fills them in. Two queues around it:
*
*    in[]    PTY_IN_SIZE bytes the master wrote that the line discipline has
*            not taken yet. They are pushed through at once (tty_pump()), so
*            the echo comes back while the user types; what does not fit --
*            a finished line nobody has read, a full raw buffer -- waits
*            here, and a master that writes more than both hold waits, or
*            gets EAGAIN. A terminal emulator writes with O_NONBLOCK and
*            keeps the rest, so that it can go on reading the output in the
*            meantime: two programs each waiting for the other to read is a
*            deadlock no kernel can untie. Ctrl+C and Ctrl+\ never wait
*            here: they are acted on as the master writes them (see
*            master_write()).
*    out[]   PTY_OUT_SIZE bytes for the master: what the slave wrote, after
*            OPOST and ONLCR ('\n' becomes "\r\n", as a terminal needs), and
*            the echo. A slave writer waits for room; echo that finds no
*            room is dropped, since the line discipline cannot wait.
*
*  ONE CHANNEL, the pty's address, for every wait at either end and for the
*  line discipline's readers: a byte in either queue, room in either, an
*  end closed. Every waiter re-tests its own condition, so a wake meant for
*  the other side costs one more look and nothing else.
*
*  THE ENDS GOING AWAY.
*
*    The slave's last descriptor closed: the shell and everything it
*    started are gone. The master reads what is left, then the end of input
*    (0; Linux says EIO, which every emulator treats the same), and a write
*    fails with EIO. The terminal is no session's any more.
*    The master's last descriptor closed: a HANG-UP. The terminal's session
*    leader and its foreground group get SIGHUP -- on TomatOS that ends
*    them -- and every reader of the slave sees the end of input from then
*    on, every writer EIO. Programs the shell left running beside it -- one
*    with a window of its own (user/sh) -- are in neither and carry on;
*    Linux does the same, and leaves the rest to the shell's own SIGHUP
*    handler, which TomatOS has no signals to run.
*  The memory goes with the second of the two.
*
*  JOB CONTROL. A session leader makes the slave its controlling terminal
*  with TIOCSCTTY (or spawnv()'s TOS_SPAWN_SETSID does it before the
*  program runs, pty_make_ctty()); from then on the shell names the group
*  in front with TIOCSPGRP, and VINTR and VQUIT typed into the terminal end
*  that group (sysproc_signal_group()). See docs/terminal.md.
*
*  No names: nothing on the volume stands for a pty, and there is no
*  /dev/tty to open one again. A program gets its terminal by inheriting
*  it, which is how every program on a pty gets one anyway.
*/
#include <system.h>
#include <string.h>
#include <mm.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>
#include <tty.h>

#define PTY_OUT_SIZE  4096
#define PTY_IN_SIZE   1024

/* Pseudo-terminals at once: each is some six kilobytes of kernel heap. A
*  window per Terminal, a login or two over SSH -- sixteen is plenty, and it
*  stops a program that opens them in a loop. */
#define PTY_MAX         16

/* Bytes through the stack per step: copied from or to the program with
*  interrupts on, into or out of a queue with them off. */
#define PTY_CHUNK      256

/* The backstop of every wait; the pty's own wake ends one at once. */
#define PTY_WAIT_MS    500

typedef struct
{
	tty           t;              /* the slave's line discipline: first   */
	unsigned char out[PTY_OUT_SIZE];
	uint32_t      out_head;       /* bytes ever read by the master        */
	uint32_t      out_tail;       /* bytes ever queued for it             */
	unsigned char in[PTY_IN_SIZE];
	uint32_t      in_head;        /* bytes ever taken by the line discipline */
	uint32_t      in_tail;        /* bytes ever written by the master     */
	int           master_open;    /* its kfile is alive                   */
	int           slave_open;
} pty;

static int pty_count;

static unsigned long pty_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void pty_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

static uint32_t out_room(const pty *p)
{
	return PTY_OUT_SIZE - (p->out_tail - p->out_head);
}

/* One byte for the master, through OPOST and ONLCR. Interrupts off. What
*  does not fit is dropped -- only echo gets here without having made sure
*  of room first -- and so is everything once nobody reads. */
static void pty_put(pty *p, unsigned char c)
{
	uint32_t of;

	if (!p->master_open) return;

	of = p->t.mode.oflag;
	if (c == '\n' && (of & TOS_OPOST) && (of & TOS_ONLCR))
	{
		if (out_room(p) < 2) return;
		p->out[p->out_tail++ % PTY_OUT_SIZE] = '\r';
	}
	if (out_room(p) < 1) return;
	p->out[p->out_tail++ % PTY_OUT_SIZE] = c;
}

/* ------------------------------------------------------------------ */
/* The line discipline's operations (tty.h)                            */
/* ------------------------------------------------------------------ */

static int pty_in(tty *t)
{
	pty *p = (pty *)t->obj;

	if (p->in_head == p->in_tail) return -1;
	return p->in[p->in_head++ % PTY_IN_SIZE];
}

static void pty_out(tty *t, unsigned char c)
{
	pty_put((pty *)t->obj, c);
}

/* Ctrl+C or Ctrl+\ typed into the terminal: the group in front ends --
*  its members in the terminal's own session, and only while both numbers
*  still mean what they meant when they were set (tty_foreground(),
*  tty_session()). Never the session's leader, though: that is the shell
*  the Terminal or sshd started, which cannot ignore SIGINT the way a Unix
*  shell does (SYSPROC_SIG_SPARE_LEADER in proc.h). A hang-up still ends
*  it (master_release()). */
static void pty_sig(tty *t, int sig)
{
	int fg;

	fg = tty_foreground(t);
	if (fg > 0)
		sysproc_signal_group(fg, tty_session(t), sig,
		                     SYSPROC_SIG_LATER | SYSPROC_SIG_SPARE_LEADER);
}

static void pty_isig(tty *t, int on)
{
	(void)t;
	(void)on;
}

static const tty_ops pty_tty_ops = { pty_in, pty_out, pty_sig, pty_isig };

/* ------------------------------------------------------------------ */
/* The slave                                                           */
/* ------------------------------------------------------------------ */

static int slave_read(kfile *f, void *ubuf, uint32_t len)
{
	pty *p = (pty *)f->obj;

	return tty_read(&p->t, f, ubuf, len);
}

static int slave_write(kfile *f, const void *ubuf, uint32_t len)
{
	unsigned char chunk[PTY_CHUNK];
	unsigned long irq;
	pty *p;
	uint32_t done;
	uint32_t off;
	uint32_t k;
	int moved;

	p = (pty *)f->obj;
	done = 0;

	while (done < len)
	{
		k = len - done;
		if (k > PTY_CHUNK) k = PTY_CHUNK;
		copy_from_user(chunk, (uint32_t)ubuf + done, k);

		off = 0;
		while (off < k)
		{
			irq = pty_irq_save();

			if (p->t.hungup || !p->master_open)
			{
				pty_irq_restore(irq);
				done += off;
				return done > 0 ? (int)done : -TOS_EIO;
			}

			/* Two bytes of room for every byte, the worst ONLCR makes. */
			moved = 0;
			while (off < k && out_room(p) >= 2)
			{
				pty_put(p, chunk[off++]);
				moved = 1;
			}

			if (off < k && !moved)
			{
				if (f->flags & TOS_O_NONBLOCK)
				{
					pty_irq_restore(irq);
					done += off;
					return done > 0 ? (int)done : -TOS_EAGAIN;
				}
				task_wait(p, PTY_WAIT_MS);
			}
			pty_irq_restore(irq);

			if (moved) task_wake(p);
		}

		done += k;
	}

	return (int)done;
}

static int slave_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	pty *p = (pty *)f->obj;

	return tty_ioctl(&p->t, f, request, arg);
}

/* Readable as the line discipline says; writable while there is room for
*  the master and somebody to read it. A hang-up is POLLHUP, which POSIX
*  says excludes POLLOUT. */
static int slave_poll(kfile *f, int events, const void **chan)
{
	unsigned long irq;
	pty *p;
	int mask;

	p = (pty *)f->obj;
	mask = tty_poll(&p->t, f, events, chan);

	irq = pty_irq_save();
	if (!p->t.hungup && p->master_open && out_room(p) >= 2)
		mask |= TOS_POLLOUT;
	pty_irq_restore(irq);
	return mask;
}

static int pty_stat(kfile *f, tos_stat *st)
{
	(void)f;
	st->mode    = TOS_S_IFCHR | 0620;
	st->blksize = PTY_CHUNK;
	return 0;
}

/* The second end to go frees the pty. Interrupts off. */
static int pty_both_gone(pty *p)
{
	if (p->master_open || p->slave_open) return 0;
	pty_count--;
	return 1;
}

static void slave_release(kfile *f)
{
	unsigned long irq;
	pty *p;
	int gone;

	p = (pty *)f->obj;

	irq = pty_irq_save();
	p->slave_open = 0;
	p->t.sid  = 0;
	p->t.pgrp = 0;
	gone = pty_both_gone(p);
	pty_irq_restore(irq);

	if (gone)
		free(p);
	else
		task_wake(p);
}

/* ------------------------------------------------------------------ */
/* The master                                                          */
/* ------------------------------------------------------------------ */

static int master_read(kfile *f, void *ubuf, uint32_t len)
{
	unsigned char chunk[PTY_CHUNK];
	unsigned long irq;
	pty *p;
	uint32_t done;
	uint32_t n;
	uint32_t i;

	p = (pty *)f->obj;
	done = 0;

	for (;;)
	{
		irq = pty_irq_save();

		n = p->out_tail - p->out_head;
		if (n > 0)
		{
			if (n > len - done) n = len - done;
			if (n > PTY_CHUNK) n = PTY_CHUNK;
			for (i = 0; i < n; i++)
				chunk[i] = p->out[(p->out_head + i) % PTY_OUT_SIZE];
			p->out_head += n;
			pty_irq_restore(irq);

			task_wake(p);
			copy_to_user((uint32_t)ubuf + done, chunk, n);
			done += n;
			if (done >= len) return (int)done;
			continue;
		}

		if (done > 0 || !p->slave_open)
		{
			pty_irq_restore(irq);
			return (int)done;
		}
		if (f->flags & TOS_O_NONBLOCK)
		{
			pty_irq_restore(irq);
			return -TOS_EAGAIN;
		}

		task_wait(p, PTY_WAIT_MS);
		pty_irq_restore(irq);
	}
}

/* The keys. Each piece goes into in[] and straight on through the line
*  discipline, so that echo happens now; only what the line discipline
*  cannot take yet stays queued.
*
*  Except Ctrl+C and Ctrl+\ (VINTR, VQUIT with ISIG): those are acted on
*  as they arrive and never queued. The queue stops moving behind a
*  finished line nobody has read, or a full raw buffer -- and that is
*  exactly the program that needs a Ctrl+C: one that took Enter and then
*  went off computing, or never reads at all. Queued, the ^C would wait
*  for that program to read, which it never does. So a piece ends before a
*  signal character; the character goes to tty_sigchar_take(), which
*  echoes it and ends the group, and what was still queued is thrown away
*  with the line unless NOFLSH says to keep it, as POSIX has it for the
*  input queue. The settings asked about are the ones at the moment of the
*  write: a key belongs to the terminal as it is when the key is typed,
*  which is also when Linux looks at it. */
static int master_write(kfile *f, const void *ubuf, uint32_t len)
{
	unsigned char chunk[PTY_CHUNK];
	unsigned long irq;
	pty *p;
	uint32_t done;
	uint32_t room;
	uint32_t off;
	uint32_t k;
	uint32_t n;
	uint32_t i;

	p = (pty *)f->obj;
	done = 0;

	while (done < len)
	{
		k = len - done;
		if (k > PTY_CHUNK) k = PTY_CHUNK;
		copy_from_user(chunk, (uint32_t)ubuf + done, k);

		off = 0;
		while (off < k)
		{
			irq = pty_irq_save();

			if (!p->slave_open)
			{
				pty_irq_restore(irq);
				done += off;
				return done > 0 ? (int)done : -TOS_EIO;
			}

			if (tty_sigchar(&p->t, chunk[off]))
			{
				if (!(p->t.mode.lflag & TOS_NOFLSH))
					p->in_head = p->in_tail;
				tty_sigchar_take(&p->t, chunk[off]);
				off++;
				pty_irq_restore(irq);

				/* For whatever NOFLSH kept, and for a ^C that hit the
				*  writer's own group (tty_pump() ends it then). */
				tty_pump(&p->t);
				task_wake(p);
				continue;
			}

			/* Up to the next signal character, as much as fits. */
			room = PTY_IN_SIZE - (p->in_tail - p->in_head);
			n = 0;
			while (off + n < k && n < room &&
			       !tty_sigchar(&p->t, chunk[off + n]))
				n++;
			if (n > 0)
			{
				for (i = 0; i < n; i++)
					p->in[(p->in_tail + i) % PTY_IN_SIZE] = chunk[off + i];
				p->in_tail += n;
				off += n;
				pty_irq_restore(irq);

				tty_pump(&p->t);
				task_wake(p);
				continue;
			}

			if (f->flags & TOS_O_NONBLOCK)
			{
				pty_irq_restore(irq);
				done += off;
				return done > 0 ? (int)done : -TOS_EAGAIN;
			}
			task_wait(p, PTY_WAIT_MS);
			pty_irq_restore(irq);
		}

		done += k;
	}

	return (int)done;
}

/* The size, termios and the foreground group are the slave's, and a
*  master may read and set the first two as well -- a terminal emulator
*  sets the size when its window changes, an SSH server sets both from
*  what the client asked for. FIONREAD is what is waiting for the master. */
static int master_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	unsigned long irq;
	int32_t n;
	pty *p;

	p = (pty *)f->obj;

	switch (request)
	{
	case TOS_TCGETS:
	case TOS_TCSETS:
	case TOS_TCSETSW:
	case TOS_TCSETSF:
	case TOS_TIOCGWINSZ:
	case TOS_TIOCSWINSZ:
	case TOS_TIOCGPGRP:
		return tty_ioctl(&p->t, f, request, arg);

	case TOS_FIONREAD:
		if (!user_range_ok(arg, sizeof(n), 1)) return -TOS_EFAULT;
		irq = pty_irq_save();
		n = (int32_t)(p->out_tail - p->out_head);
		pty_irq_restore(irq);
		copy_to_user(arg, &n, sizeof(n));
		return 0;
	}

	return -TOS_ENOTTY;
}

static int master_poll(kfile *f, int events, const void **chan)
{
	unsigned long irq;
	pty *p;
	int mask;

	(void)events;
	p = (pty *)f->obj;
	*chan = p;

	irq = pty_irq_save();
	mask = 0;
	if (p->out_tail != p->out_head) mask |= TOS_POLLIN;
	if (!p->slave_open)
		mask |= TOS_POLLIN | TOS_POLLHUP;
	else if (p->in_tail - p->in_head < PTY_IN_SIZE)
		mask |= TOS_POLLOUT;
	pty_irq_restore(irq);
	return mask;
}

/* The hang-up; see the head of this file. */
static void master_release(kfile *f)
{
	unsigned long irq;
	pty *p;
	int gone;
	int sid;
	int fg;

	p = (pty *)f->obj;

	/* All of it in one critical section: once interrupts are back on the
	*  slave's last close may free p, so nothing touches it afterwards but
	*  the wake, which only compares the address. */
	irq = pty_irq_save();
	p->master_open = 0;
	p->t.hungup    = 1;
	sid = tty_session(&p->t);
	fg  = tty_foreground(&p->t);
	if (fg > 0 && sid > 0) sysproc_signal_group(fg, sid, TOS_SIGHUP, 0);
	if (sid > 0) sysproc_signal_leader(sid, TOS_SIGHUP);
	gone = pty_both_gone(p);
	pty_irq_restore(irq);

	if (gone)
		free(p);
	else
		task_wake(p);
}

static const kfile_ops pty_slave_ops =
{
	slave_read,     /* read     */
	slave_write,    /* write    */
	0,              /* lseek    */
	pty_stat,       /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	slave_ioctl,    /* ioctl    */
	slave_poll,     /* poll     */
	slave_release   /* release  */
};

static const kfile_ops pty_master_ops =
{
	master_read,    /* read     */
	master_write,   /* write    */
	0,              /* lseek    */
	pty_stat,       /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	master_ioctl,   /* ioctl    */
	master_poll,    /* poll     */
	master_release  /* release  */
};

/* The rule TIOCSCTTY has (tty.c): a terminal another session still
*  controls is not taken from it. Without it, spawnv(TOS_SPAWN_SETSID)
*  with the caller's own terminal as fd 0 -- a shell in a Terminal window
*  starting a program "as a session" -- stole that terminal: the shell's
*  Ctrl+C went to the new session, the shell's TIOCSPGRP failed with
*  ENOTTY, and the hang-up ended the wrong leader. The child is not refused
*  for it -- it is built and about to run, and a session without a
*  controlling terminal is an ordinary thing on Unix (a daemon's) -- it
*  simply leads a session that has none, as setsid() alone would leave it.
*  A terminal whose session is gone, or never had one (a fresh pty, which
*  is what a server passes), is taken as before. */
void pty_make_ctty(kfile *f, int sid, int pgrp)
{
	unsigned long irq;
	pty *p;
	int old;

	if (f == 0 || f->ops != &pty_slave_ops) return;
	p = (pty *)f->obj;

	irq = pty_irq_save();
	old = tty_session(&p->t);
	if (old == 0 || old == sid || !sysproc_session_alive(old))
		tty_set_ctty(&p->t, sid, pgrp);
	pty_irq_restore(irq);
}

/* openpty(int fds[2], const tos_winsize *ws or 0) -- fds[0] the master,
*  fds[1] the slave, both read and write, neither close-on-exec: a terminal
*  emulator marks its master so itself before it starts the shell, or the
*  shell would hold the master open and the hang-up would never come. */
int sys_openpty(struct regs *r)
{
	unsigned long irq;
	tos_winsize ws;
	int32_t fds[2];
	uint32_t ufds;
	uint32_t uws;
	kfile *mf;
	kfile *sf;
	proc *self;
	pty *p;
	int a;
	int b;

	ufds = (uint32_t)r->ebx;
	uws  = (uint32_t)r->ecx;

	if (!user_range_ok(ufds, sizeof(fds), 1)) return -TOS_EFAULT;
	memset(&ws, 0, sizeof(ws));
	if (uws != 0 && copy_from_user(&ws, uws, sizeof(ws)) != 0)
		return -TOS_EFAULT;

	self = proc_self();
	if (self == 0) return -TOS_ENOMEM;

	irq = pty_irq_save();
	if (pty_count >= PTY_MAX)
	{
		pty_irq_restore(irq);
		return -TOS_EAGAIN;
	}
	pty_count++;
	pty_irq_restore(irq);

	p = (pty *)malloc(sizeof(pty));
	if (p == 0)
	{
		irq = pty_irq_save();
		pty_count--;
		pty_irq_restore(irq);
		return -TOS_ENOMEM;
	}
	memset(p, 0, sizeof(pty));
	tty_init(&p->t, &pty_tty_ops, p, p);
	p->t.ws = ws;
	if (ws.cols == 0 || ws.rows == 0)
	{
		p->t.ws.cols = 80;
		p->t.ws.rows = 24;
	}
	p->master_open = 1;
	p->slave_open  = 1;

	/* As in sys_pipe(): the kfiles are held by locals alone until both
	*  are in the table. */
	task_nokill_begin();

	mf = kfile_new(KF_PTY, &pty_master_ops, p, TOS_O_RDWR);
	if (mf == 0)
	{
		irq = pty_irq_save();
		pty_count--;
		pty_irq_restore(irq);
		free(p);
		task_nokill_end();
		return -TOS_ENFILE;
	}
	sf = kfile_new(KF_PTY, &pty_slave_ops, p, TOS_O_RDWR);
	if (sf == 0)
	{
		p->slave_open = 0;
		kfile_put(mf);                 /* frees p */
		task_nokill_end();
		return -TOS_ENFILE;
	}

	a = proc_fd_install(self, mf, 0, 0);
	b = (a >= 0) ? proc_fd_install(self, sf, 0, 0) : a;
	if (a < 0 || b < 0)
	{
		if (a >= 0) self->fd[a] = 0;
		kfile_put(sf);
		kfile_put(mf);
		task_nokill_end();
		return -TOS_EMFILE;
	}
	task_nokill_end();

	fds[0] = a;
	fds[1] = b;
	copy_to_user(ufds, fds, sizeof(fds));
	return 0;
}
