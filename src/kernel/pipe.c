/* TomatOS - pipes
*  Desc: pipe(): two descriptors and four kilobytes between them.
*
*  A shell's "ls /BIN | cat" is two programs and one pipe: ls writes into
*  one end, cat reads from the other, and neither knows the other is there.
*  This is that pipe, a ring of PIPE_SIZE bytes in the kernel's heap with a
*  read end and a write end, each an open file description of its own
*  (KF_PIPE), passed to children like any descriptor.
*
*  THE RULES are POSIX's, as Linux keeps them:
*
*    - A read returns what is there, up to what was asked for, and waits
*      only when nothing is. Once every write end is closed and the ring
*      is empty, a read returns 0: the end of input, which is how cat knows
*      ls has finished.
*    - A write waits for room. A write of at most PIPE_ATOMIC bytes goes in
*      whole or not at all, so two programs writing lines into one pipe do
*      not cut into each other's; a longer one goes in as room appears.
*    - A write with no read end left fails with EPIPE. Unix also sends the
*      writer SIGPIPE, which by default ends it; there are no signal
*      handlers on TomatOS to ignore it with (docs/processes.md), so a
*      server writing into a pipe whose reader went away would be killed
*      with no way to say it does not want to be. EPIPE alone is what a
*      Unix program that ignores SIGPIPE sees, and every program here
*      reports it like any failed write.
*    - O_NONBLOCK: EAGAIN instead of waiting, at either end.
*    - poll(): the read end is readable when there are bytes or no writer
*      (POLLHUP too, then); the write end is writable when there is room,
*      and reports POLLERR once nobody reads.
*
*  WAITING. One channel per pipe, its address, for everything: a byte
*  written, a byte read, an end closed. A reader and a writer of the same
*  pipe never wait for the same thing at the same time, and a wake that
*  was meant for the other side costs one more look. Every test is made
*  with interrupts off and the wait entered before they come back on
*  (proc.h, rule 7), and poll() is told the same address.
*
*  The bytes are copied through a stack buffer -- out of the ring with
*  interrupts off, to the program with them on -- as tty.c does: the ring
*  is touched only inside a cli, and user memory only outside one.
*/
#include <system.h>
#include <string.h>
#include <mm.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>

#define PIPE_SIZE     4096

/* Writes of up to this many bytes are atomic, and so the stack buffer is
*  this big: such a write is copied in from the program at once and goes
*  into the ring in one step. POSIX asks for at least 512 (_POSIX_PIPE_BUF),
*  and the frame stays well inside the kernel's 768 byte limit. */
#define PIPE_ATOMIC   512

/* The backstop of every wait; a pipe's own wake ends one at once. */
#define PIPE_WAIT_MS  500

typedef struct
{
	unsigned char buf[PIPE_SIZE];
	uint32_t      head;       /* bytes ever read: the next read is here  */
	uint32_t      tail;       /* bytes ever written                      */
	int           readers;    /* open read ends (kfiles, not descriptors) */
	int           writers;
} kpipe;

static unsigned long pipe_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void pipe_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

static uint32_t pipe_used(const kpipe *p)
{
	return p->tail - p->head;
}

/* ------------------------------------------------------------------ */
/* The read end                                                        */
/* ------------------------------------------------------------------ */

static int pipe_read(kfile *f, void *ubuf, uint32_t len)
{
	unsigned char chunk[PIPE_ATOMIC];
	unsigned long irq;
	kpipe *p;
	uint32_t done;
	uint32_t n;
	uint32_t i;

	p = (kpipe *)f->obj;
	done = 0;

	for (;;)
	{
		irq = pipe_irq_save();

		n = pipe_used(p);
		if (n > 0)
		{
			if (n > len - done) n = len - done;
			if (n > PIPE_ATOMIC) n = PIPE_ATOMIC;
			for (i = 0; i < n; i++)
				chunk[i] = p->buf[(p->head + i) % PIPE_SIZE];
			p->head += n;
			pipe_irq_restore(irq);

			task_wake(p);
			copy_to_user((uint32_t)ubuf + done, chunk, n);
			done += n;
			if (done >= len) return (int)done;
			continue;
		}

		/* Nothing there. What has been read is the answer; otherwise the
		*  end of input, EAGAIN, or a wait for a writer. */
		if (done > 0 || p->writers == 0)
		{
			pipe_irq_restore(irq);
			return (int)done;
		}
		if (f->flags & TOS_O_NONBLOCK)
		{
			pipe_irq_restore(irq);
			return -TOS_EAGAIN;
		}

		task_wait(p, PIPE_WAIT_MS);
		pipe_irq_restore(irq);
	}
}

static int pipe_r_poll(kfile *f, int events, const void **chan)
{
	unsigned long irq;
	kpipe *p;
	int mask;

	(void)events;
	p = (kpipe *)f->obj;
	*chan = p;

	irq = pipe_irq_save();
	mask = 0;
	if (pipe_used(p) > 0) mask |= TOS_POLLIN;
	if (p->writers == 0) mask |= TOS_POLLIN | TOS_POLLHUP;
	pipe_irq_restore(irq);
	return mask;
}

/* ------------------------------------------------------------------ */
/* The write end                                                       */
/* ------------------------------------------------------------------ */

static int pipe_write(kfile *f, const void *ubuf, uint32_t len)
{
	unsigned char chunk[PIPE_ATOMIC];
	unsigned long irq;
	kpipe *p;
	uint32_t done;
	uint32_t k;
	uint32_t off;
	uint32_t room;
	uint32_t n;
	uint32_t i;
	int atomic;

	p = (kpipe *)f->obj;
	atomic = (len <= PIPE_ATOMIC);
	done = 0;

	while (done < len)
	{
		k = len - done;
		if (k > PIPE_ATOMIC) k = PIPE_ATOMIC;
		copy_from_user(chunk, (uint32_t)ubuf + done, k);

		off = 0;
		while (off < k)
		{
			irq = pipe_irq_save();

			if (p->readers == 0)
			{
				pipe_irq_restore(irq);
				done += off;
				return done > 0 ? (int)done : -TOS_EPIPE;
			}

			room = PIPE_SIZE - pipe_used(p);
			n = k - off;
			if (atomic ? room >= n : room > 0)
			{
				if (n > room) n = room;
				for (i = 0; i < n; i++)
					p->buf[(p->tail + i) % PIPE_SIZE] = chunk[off + i];
				p->tail += n;
				pipe_irq_restore(irq);
				task_wake(p);
				off += n;
				continue;
			}

			if (f->flags & TOS_O_NONBLOCK)
			{
				pipe_irq_restore(irq);
				done += off;
				return done > 0 ? (int)done : -TOS_EAGAIN;
			}

			task_wait(p, PIPE_WAIT_MS);
			pipe_irq_restore(irq);
		}

		done += k;
	}

	return (int)done;
}

/* Writable when an atomic write would go in -- POSIX's "at least
*  PIPE_BUF bytes" -- or, with no reader left, writable in the sense that
*  the write will not wait: it fails at once, which POLLERR says. */
static int pipe_w_poll(kfile *f, int events, const void **chan)
{
	unsigned long irq;
	kpipe *p;
	int mask;

	(void)events;
	p = (kpipe *)f->obj;
	*chan = p;

	irq = pipe_irq_save();
	mask = 0;
	if (p->readers == 0)
		mask |= TOS_POLLOUT | TOS_POLLERR;
	else if (PIPE_SIZE - pipe_used(p) >= PIPE_ATOMIC)
		mask |= TOS_POLLOUT;
	pipe_irq_restore(irq);
	return mask;
}

/* ------------------------------------------------------------------ */
/* Both ends                                                           */
/* ------------------------------------------------------------------ */

static int pipe_stat(kfile *f, tos_stat *st)
{
	(void)f;
	st->mode    = TOS_S_IFIFO | 0600;
	st->blksize = PIPE_ATOMIC;
	return 0;
}

/* FIONREAD on the read end: how much a read would get now. */
static int pipe_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	unsigned long irq;
	int32_t n;

	if (request != TOS_FIONREAD) return -TOS_ENOTTY;
	if (!user_range_ok(arg, sizeof(n), 1)) return -TOS_EFAULT;

	irq = pipe_irq_save();
	n = (int32_t)pipe_used((kpipe *)f->obj);
	pipe_irq_restore(irq);
	copy_to_user(arg, &n, sizeof(n));
	return 0;
}

/* The last reference to one end. The other side hears of it at once --
*  a reader gets the end of input, a writer EPIPE -- and the ring goes
*  with the second end. Possibly in the reaper (proc.h, rule 3): nothing
*  here touches user memory. */
static void pipe_release(kfile *f)
{
	unsigned long irq;
	kpipe *p;
	int gone;

	p = (kpipe *)f->obj;

	irq = pipe_irq_save();
	if ((f->flags & TOS_O_ACCMODE) == TOS_O_RDONLY)
		p->readers--;
	else
		p->writers--;
	gone = (p->readers == 0 && p->writers == 0);
	pipe_irq_restore(irq);

	if (gone)
		free(p);
	else
		task_wake(p);
}

static const kfile_ops pipe_r_ops =
{
	pipe_read,      /* read     */
	0,              /* write    */
	0,              /* lseek    */
	pipe_stat,      /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	pipe_ioctl,     /* ioctl    */
	pipe_r_poll,    /* poll     */
	pipe_release    /* release  */
};

static const kfile_ops pipe_w_ops =
{
	0,              /* read     */
	pipe_write,     /* write    */
	0,              /* lseek    */
	pipe_stat,      /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	0,              /* ioctl    */
	pipe_w_poll,    /* poll     */
	pipe_release    /* release  */
};

/* pipe(int fds[2], flags) -- fds[0] the read end, fds[1] the write end.
*  flags: TOS_O_NONBLOCK for both ends, TOS_O_CLOEXEC for both
*  descriptors. */
int sys_pipe(struct regs *r)
{
	int32_t fds[2];
	uint32_t ufds;
	uint32_t flags;
	kfile *rf;
	kfile *wf;
	kpipe *p;
	proc *self;
	int fdflags;
	int a;
	int b;

	ufds  = (uint32_t)r->ebx;
	flags = (uint32_t)r->ecx;

	if (flags & ~(uint32_t)(TOS_O_NONBLOCK | TOS_O_CLOEXEC))
		return -TOS_EINVAL;
	if (!user_range_ok(ufds, sizeof(fds), 1)) return -TOS_EFAULT;

	self = proc_self();
	if (self == 0) return -TOS_ENOMEM;

	p = (kpipe *)malloc(sizeof(kpipe));
	if (p == 0) return -TOS_ENOMEM;
	memset(p, 0, sizeof(kpipe));
	p->readers = 1;
	p->writers = 1;

	fdflags = (flags & TOS_O_CLOEXEC) ? PROC_FD_CLOEXEC : 0;

	/* From the first kfile until both are in the table they are held by
	*  locals alone; a kill in between would leave them -- and the ring --
	*  taken for good (proc.c, "A KILL WAITS"). */
	task_nokill_begin();

	rf = kfile_new(KF_PIPE, &pipe_r_ops, p,
	               TOS_O_RDONLY | (flags & TOS_O_NONBLOCK));
	if (rf == 0)
	{
		free(p);
		task_nokill_end();
		return -TOS_ENFILE;
	}
	wf = kfile_new(KF_PIPE, &pipe_w_ops, p,
	               TOS_O_WRONLY | (flags & TOS_O_NONBLOCK));
	if (wf == 0)
	{
		p->writers = 0;
		kfile_put(rf);                 /* frees p */
		task_nokill_end();
		return -TOS_ENFILE;
	}

	a = proc_fd_install(self, rf, 0, fdflags);
	b = (a >= 0) ? proc_fd_install(self, wf, 0, fdflags) : a;
	if (a < 0 || b < 0)
	{
		if (a >= 0) self->fd[a] = 0;
		kfile_put(rf);
		kfile_put(wf);
		task_nokill_end();
		return -TOS_EMFILE;
	}
	task_nokill_end();

	fds[0] = a;
	fds[1] = b;
	copy_to_user(ufds, fds, sizeof(fds));
	return 0;
}
