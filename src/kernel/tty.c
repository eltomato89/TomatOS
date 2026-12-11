/* TomatOS - the line discipline
*  Desc: What a program reads from a terminal: a line the user has finished
*        editing, or the keys themselves, as termios says. One struct tty
*        per terminal -- the console, and every pseudo-terminal (pty.c).
*
*  Until v0.8 a program read the console one key at a time (getch) and
*  did its own editing -- the legacy library's readline() echoes, handles
*  Backspace and stops at Enter. Software written for POSIX expects the
*  terminal to do that: read(0, ...) returns a whole line, already edited,
*  and a program that wants the keys as they come says so with tcsetattr().
*  This file is that terminal. Since v0.10 it is an object (tty.h): the
*  console is one instance, each pty's slave another, and where a key
*  comes from and where its echo goes is the instance's own (tty_ops).
*
*  CANONICAL MODE (ICANON, the default). Keys are collected into the line
*  being edited and echoed as they are typed, through the instance's out()
*  -- on the console putch(), the same path everything printed takes, so
*  the serial log and the desktop's Console view see the echo too; on a pty
*  the master's side, where the terminal emulator reads it. Backspace
*  (VERASE) takes the last character back, Ctrl+U (VKILL) the whole line,
*  Ctrl+W (VWERASE) the last word. Enter ends the line and makes it
*  readable, newline included; Ctrl+D (VEOF) makes it readable without one,
*  and at the start of a line that is a read of 0 bytes -- the end of
*  input. A read returns at most one line; what it did not take stays for
*  the next.
*
*  RAW MODE (ICANON off). Every key is readable at once, and VMIN and VTIME
*  decide when a read returns, as POSIX describes them: VMIN bytes, or VTIME
*  tenths of a second since the read began (VMIN 0) or since the last byte
*  (VMIN > 0), whichever the pair asks for.
*
*  ENTER IS CARRIAGE RETURN. Both keyboards type '\n' for Enter, and a real
*  terminal types '\r', which ICRNL -- on by default -- turns into '\n'. So
*  on the console the key is taken as '\r' here before anything else looks
*  at it: in canonical mode nothing changes, and a program that switches
*  ICRNL off, as cfmakeraw() does, sees '\r' for Enter, which is what
*  ported software that reads raw keys is written for. Ctrl+J types the
*  same byte as Enter on these keyboards and so arrives as '\r' too. A pty
*  takes its bytes as the master wrote them: a terminal emulator sends '\r'
*  for Enter itself, and an SSH client sends what the far keyboard typed.
*
*  CTRL+C. With ISIG on, VINTR and VQUIT go to the instance's sig(). On the
*  console that is what it always was: the request to stop the program the
*  kernel shell is running. A reader that comes across the key notes it for
*  the shell (console_interrupt_note()), throws away the line being edited
*  and goes on reading, and the shell aborts the program. On a pty it ends
*  the terminal's foreground process group, with SIGINT or SIGQUIT, and is
*  echoed as ^C first (ECHOCTL) so that the user sees where it struck; it
*  is looked at when the master writes it, not when the queue behind an
*  unread line gets to it (tty_sigchar(), pty.c's master_write()). With
*  ISIG off it is byte 3, and on the console kb.c is told so
*  (console_set_isig()) that neither the shell nor the Terminal's queue
*  takes it away first.
*
*  WHO OWNS THE SETTINGS -- on the console. There is one console, so there
*  is one set, and it belongs to the last program that changed it. When
*  that program ends -- however it ends -- the settings go back to the
*  defaults (tty_task_gone()), so a program that crashes in raw mode does
*  not leave the next one without echo and the shell without Ctrl+C. A
*  parent whose child changed them sets its own again, which is what a Unix
*  shell does after every job too. The line being edited belongs to the
*  last program that read, and goes when it does. A pty is a terminal of
*  the Unix kind instead: its settings are the terminal's and outlive the
*  program that made them, and the shell on it sets its own before every
*  prompt anyway (user/sh).
*
*  WHEN KEYS ARE TAKEN. The keyboard holds one key (and the Terminal's
*  queue 64), so on the console keys are only pulled in here when somebody
*  reads, polls or asks how much there is -- the same moments getch() used
*  to take them. A pty pushes its master's bytes through at once
*  (tty_pump() from pty.c), so that the echo appears as the user types and
*  not when the program gets round to reading. Every piece of state below
*  is changed with interrupts off, one key or one erased character at a
*  time, so a second reader -- a parent and its child both reading the
*  console -- sees a consistent line between any two steps, and the longest
*  the echo holds interrupts off is a few characters (one "\b \b" erase is
*  three, each about 90 microseconds on the serial mirror).
*
*  OUTPUT is not processed here. The console turns '\n' into a new line on
*  its own, as ONLCR asks, and OPOST and ONLCR are reported but cannot be
*  switched off; a pty does its output processing where it queues bytes
*  for the master, echo included (pty.c). Tabs are erased as one column,
*  which is right after a prompt that ends on a multiple of eight and close
*  enough otherwise.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <fbcon.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>
#include <tty.h>

/* Bytes handed out per turn: copied out of the buffer with interrupts off,
*  then to the program with them on. A read takes as many turns as it needs
*  -- the chunk is a stack buffer, not a limit on what one read returns. */
#define TTY_CHUNK     128

/* The longest one wait lasts. A key wakes the reader at once; this is the
*  backstop the waiting idiom in system.h asks for, and the step at which a
*  reader notices settings changed under it. */
#define TTY_WAIT_MS   200

/* TIOCGWINSZ in text mode, where scrn.c's own numbers are not exported. */
#define TTY_TEXT_COLS  80
#define TTY_TEXT_ROWS  25

/* What a terminal of this kind is: Linux's defaults, but for the erase
*  character, which is ^H on the console because that is what Backspace
*  types on both keyboards -- not ^? as on a PC running Linux. VSTART,
*  VSTOP and VSUSP have their usual values and do nothing: there is no flow
*  control and nothing can be stopped. */
#define TTY_DEFAULT_MODE(lflag_extra, erase)                              \
{                                                                         \
	TOS_ICRNL,                                                            \
	TOS_OPOST | TOS_ONLCR,                                                \
	TOS_CS8 | TOS_CREAD,                                                  \
	TOS_ISIG | TOS_ICANON | TOS_ECHO | TOS_ECHOE | TOS_ECHOK | TOS_IEXTEN \
	| (lflag_extra),                                                      \
	{                                                                     \
		[TOS_VINTR]   = 3,                                                \
		[TOS_VQUIT]   = 28,                                               \
		[TOS_VERASE]  = (erase),                                          \
		[TOS_VKILL]   = 21,                                               \
		[TOS_VEOF]    = 4,                                                \
		[TOS_VTIME]   = 0,                                                \
		[TOS_VMIN]    = 1,                                                \
		[TOS_VSTART]  = 17,                                               \
		[TOS_VSTOP]   = 19,                                               \
		[TOS_VSUSP]   = 26,                                               \
		[TOS_VWERASE] = 23                                                \
	},                                                                    \
	38400,                                                                \
	38400                                                                 \
}

static const tos_termios tty_con_default = TTY_DEFAULT_MODE(0, 8);
static const tos_termios tty_pty_default = TTY_DEFAULT_MODE(TOS_ECHOCTL, 127);

/* ------------------------------------------------------------------ */
/* The console as an instance                                          */
/* ------------------------------------------------------------------ */

static int con_in(tty *t)
{
	unsigned char c;

	(void)t;
	c = getchn();
	return c == 0 ? -1 : (int)c;
}

static void con_out(tty *t, unsigned char c)
{
	(void)t;
	putch(c);
}

/* Both VINTR and VQUIT stop the program the shell runs, as Ctrl+C always
*  did; the shell (run_wait() in shell.c) decides whom that hits. */
static void con_sig(tty *t, int sig)
{
	(void)t;
	(void)sig;
	console_interrupt_note();
}

static void con_isig(tty *t, int on)
{
	(void)t;
	console_set_isig(on);
}

static const tty_ops tty_con_ops = { con_in, con_out, con_sig, con_isig };

static tty tty_con =
{
	&tty_con_ops,
	0,                         /* chan: console_wait_channel(), see below */
	1,                         /* console */
	0,                         /* obj     */
	TTY_DEFAULT_MODE(0, 8),
	{ 0 },
	0, 0, 0,
	-1, -1,                    /* setter, reader */
	0, 0, -1,                  /* sid, pgrp, pgrp_setter */
	0, 0,                      /* sid_gen, pgrp_gen */
	{ 0, 0, 0, 0 },
	0
};

tty *tty_console(void)
{
	return &tty_con;
}

/* The channel a reader of t waits on. The console's is kb.c's, which is a
*  function's answer rather than a constant the initialiser above could
*  hold. */
static const void *tty_chan(tty *t)
{
	return t->console ? console_wait_channel() : t->chan;
}

void tty_init(tty *t, const tty_ops *ops, const void *chan, void *obj)
{
	memset(t, 0, sizeof(*t));
	t->ops         = ops;
	t->chan        = chan;
	t->obj         = obj;
	t->mode        = tty_pty_default;
	t->setter      = -1;
	t->reader      = -1;
	t->pgrp_setter = -1;
}

int tty_session(tty *t)
{
	if (t->sid <= 0 || taskmgr_task_gen(t->sid) != t->sid_gen) return 0;
	return t->sid;
}

int tty_foreground(tty *t)
{
	if (t->pgrp <= 0 || taskmgr_task_gen(t->pgrp) != t->pgrp_gen) return 0;
	return t->pgrp;
}

void tty_set_ctty(tty *t, int sid, int pgrp)
{
	t->sid      = sid;
	t->sid_gen  = taskmgr_task_gen(sid);
	t->pgrp     = pgrp;
	t->pgrp_gen = taskmgr_task_gen(pgrp);
}

static unsigned long tty_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void tty_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* ------------------------------------------------------------------ */
/* Echo                                                                */
/* ------------------------------------------------------------------ */

/* Columns a character took when it was echoed: control characters are
*  shown as ^X, everything else -- the CP437 umlauts the German keymap
*  types included -- as itself. */
static int tty_width(unsigned char c)
{
	if (c == '\t') return 1;
	if (c < 32 || c == 127) return 2;
	return 1;
}

static void tty_echo(tty *t, unsigned char c)
{
	if (c == '\n' || c == '\t' || (c >= 32 && c != 127))
	{
		t->ops->out(t, c);
		return;
	}

	t->ops->out(t, '^');
	t->ops->out(t, c == 127 ? (unsigned char)'?' : (unsigned char)(c + 64));
}

/* Takes the last character off the line, and off the screen when the echo
*  put it there. */
static void tty_rubout(tty *t)
{
	unsigned char c;
	int w;

	if (t->len == 0) return;
	c = t->buf[--t->len];

	if ((t->mode.lflag & (TOS_ECHO | TOS_ECHOE)) != (TOS_ECHO | TOS_ECHOE))
		return;

	for (w = tty_width(c); w > 0; w--)
	{
		t->ops->out(t, '\b');
		t->ops->out(t, ' ');
		t->ops->out(t, '\b');
	}
}

/* How many characters Ctrl+W takes: the blanks at the end of the line and
*  the word in front of them. */
static int tty_word_len(tty *t)
{
	int i;

	i = t->len;
	while (i > 0 && (t->buf[i - 1] == ' ' || t->buf[i - 1] == '\t')) i--;
	while (i > 0 && t->buf[i - 1] != ' ' && t->buf[i - 1] != '\t') i--;
	return t->len - i;
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

/* Whether c is the special character cc[i]. A 0 there is POSIX's
*  _POSIX_VDISABLE: the function is switched off, and NUL is a byte like
*  any other -- not Ctrl+C, not Backspace, not the end of input. Without
*  this a program that disables VINTR by zeroing it, as many do, would have
*  every NUL end its own foreground group: Ctrl+Space types one, and an SSH
*  client passes it through. */
static int tty_cc(const tos_termios *m, int i, unsigned char c)
{
	return m->cc[i] != 0 && c == m->cc[i];
}

static void tty_canonical(tty *t, unsigned char c)
{
	const tos_termios *m;

	m = &t->mode;

	if (tty_cc(m, TOS_VERASE, c))
	{
		tty_rubout(t);
		return;
	}

	if (tty_cc(m, TOS_VKILL, c))
	{
		/* Erased on the screen one character per step (tty_step()), so a
		*  long line does not hold interrupts off for all of its echo. */
		if ((m->lflag & (TOS_ECHO | TOS_ECHOE)) == (TOS_ECHO | TOS_ECHOE))
		{
			t->rubouts = t->len;
			return;
		}
		t->len = 0;
		if ((m->lflag & (TOS_ECHO | TOS_ECHOK)) == (TOS_ECHO | TOS_ECHOK))
		{
			tty_echo(t, c);
			t->ops->out(t, '\n');
		}
		return;
	}

	if ((m->lflag & TOS_IEXTEN) && tty_cc(m, TOS_VWERASE, c))
	{
		t->rubouts = tty_word_len(t);
		return;
	}

	if (tty_cc(m, TOS_VEOF, c))
	{
		t->done = 1;
		return;
	}

	if (c == '\n' || tty_cc(m, TOS_VEOL, c))
	{
		/* Usually room: an ordinary character stops one byte short. But
		*  not always -- raw mode fills the buffer to the last byte, and a
		*  switch to canonical mode keeps what is there as the start of
		*  the next line (tty_ioctl()). A newline into a full buffer would
		*  land on len, the field behind buf, and from then on every take
		*  would copy past the end. So the line ends without its newline
		*  then: a read gets the 512 bytes that are there, which is what a
		*  line that long amounts to anyway. */
		if (t->len < TTY_BUF_MAX) t->buf[t->len++] = c;
		if (m->lflag & TOS_ECHO)
			tty_echo(t, c);
		else if (c == '\n' && (m->lflag & TOS_ECHONL))
			t->ops->out(t, '\n');
		t->done = 1;
		return;
	}

	/* A full line takes nothing more but its end: the user sees the echo
	*  stop and can still erase, or press Enter. */
	if (t->len >= TTY_BUF_MAX - 1) return;

	t->buf[t->len++] = c;
	if (m->lflag & TOS_ECHO) tty_echo(t, c);
}

static void tty_raw(tty *t, unsigned char c)
{
	if (t->len >= TTY_BUF_MAX) return;

	t->buf[t->len++] = c;
	if (t->mode.lflag & TOS_ECHO) tty_echo(t, c);
}

/* What the input flags make of a key before anything looks at it: Enter
*  on the console, ISTRIP, IGNCR and ICRNL. 0 when the key is to be thrown
*  away (IGNCR), 1 and *c the key as the rest of the line discipline sees
*  it otherwise. */
static int tty_translate(tty *t, unsigned char *c)
{
	const tos_termios *m;

	m = &t->mode;

	/* Enter: see the head of this file. */
	if (t->console && *c == '\n') *c = '\r';

	if (m->iflag & TOS_ISTRIP) *c &= 0x7F;

	if (*c == '\r')
	{
		if (m->iflag & TOS_IGNCR) return 0;
		if (m->iflag & TOS_ICRNL) *c = '\n';
	}
	return 1;
}

/* The signal a translated key stands for with ISIG on, 0 for none. */
static int tty_sig_of(const tos_termios *m, unsigned char c)
{
	if (!(m->lflag & TOS_ISIG)) return 0;
	if (tty_cc(m, TOS_VINTR, c)) return TOS_SIGINT;
	if (tty_cc(m, TOS_VQUIT, c)) return TOS_SIGQUIT;
	return 0;
}

/* VINTR or VQUIT, typed: echoed, the line thrown away, the signal sent. */
static void tty_signal(tty *t, unsigned char c, int sig)
{
	const tos_termios *m;

	m = &t->mode;

	/* On the console not echoed: the shell prints ^C when it stops the
	*  program. A pty says so itself, as Linux does. */
	if ((m->lflag & (TOS_ECHO | TOS_ECHOCTL)) == (TOS_ECHO | TOS_ECHOCTL))
		tty_echo(t, c);

	if (!(m->lflag & TOS_NOFLSH))
	{
		t->len     = 0;
		t->done    = 0;
		t->rubouts = 0;
	}
	t->ops->sig(t, sig);
}

/* One key, as the input flags and the local modes say. */
static void tty_input(tty *t, unsigned char c)
{
	int sig;

	if (!tty_translate(t, &c)) return;

	sig = tty_sig_of(&t->mode, c);
	if (sig != 0)
	{
		tty_signal(t, c, sig);
		return;
	}

	if (t->mode.lflag & TOS_ICANON)
		tty_canonical(t, c);
	else
		tty_raw(t, c);
}

int tty_sigchar(tty *t, unsigned char c)
{
	if (!tty_translate(t, &c)) return 0;
	return tty_sig_of(&t->mode, c);
}

void tty_sigchar_take(tty *t, unsigned char c)
{
	int sig;

	if (!tty_translate(t, &c)) return;
	sig = tty_sig_of(&t->mode, c);
	if (sig != 0) tty_signal(t, c, sig);
}

/* One step, interrupts off: one character of an erase still under way, or
*  one key taken and handled. 1 when something happened. A finished line
*  that has not been read, or a full raw buffer, takes no more keys: they
*  wait where they came from -- on the console's keyboard, where a Ctrl+C
*  is still visible to the shell, or in a pty's input queue. */
static int tty_step(tty *t)
{
	int c;

	if (t->rubouts > 0)
	{
		t->rubouts--;
		tty_rubout(t);
		return 1;
	}

	if (t->hungup) return 0;

	if (t->mode.lflag & TOS_ICANON)
	{
		if (t->done) return 0;
	}
	else if (t->len >= TTY_BUF_MAX)
	{
		return 0;
	}

	c = t->ops->in(t);
	if (c < 0) return 0;

	tty_input(t, (unsigned char)c);
	return 1;
}

/* Everything the input has for the caller, one step per critical
*  section. */
void tty_pump(tty *t)
{
	unsigned long irq;
	int did;

	do
	{
		irq = tty_irq_save();
		did = tty_step(t);
		tty_irq_restore(irq);
	}
	while (did);

	/* A VINTR among the keys may have hit the caller's own group -- a
	*  program that writes Ctrl+C into the master of the terminal it is in
	*  front of, or reads a ^C that was queued while ISIG was off. The
	*  others in the group are ended already; the caller could not be from
	*  inside the step (proc.h), and is here, where it waits for nothing. */
	sysproc_signal_deliver();
}

/* Bytes a read can have now, interrupts off; -1 when there is nothing to
*  read yet. In canonical mode 0 is the end of input. */
static int tty_avail(tty *t)
{
	if (t->mode.lflag & TOS_ICANON) return t->done ? t->len : -1;
	return t->len > 0 ? t->len : -1;
}

/* Up to max bytes off the front, interrupts off. A canonical line that has
*  been read to its end is finished with -- including the empty one Ctrl+D
*  makes, which is taken by a read of 0. */
static int tty_take(tty *t, unsigned char *dst, int max)
{
	int n;
	int i;

	n = t->len < max ? t->len : max;
	if (n > 0) memcpy(dst, t->buf, (size_t)n);

	for (i = n; i < t->len; i++)
		t->buf[i - n] = t->buf[i];
	t->len -= n;

	if (t->len == 0) t->done = 0;
	return n;
}

/* ------------------------------------------------------------------ */
/* The descriptor's operations                                         */
/* ------------------------------------------------------------------ */

/* read(): one line in canonical mode, VMIN and VTIME in raw mode, EAGAIN
*  instead of waiting with O_NONBLOCK, and the end of input once a pty's
*  master has gone. The decision is made with interrupts off, after one more
*  step: a key that arrived between the pump and the cli must not be slept
*  through -- that is the lost wakeup system.h warns about, and the step is
*  the test it asks for. */
int tty_read(tty *t, kfile *f, void *ubuf, uint32_t len)
{
	unsigned char chunk[TTY_CHUNK];
	unsigned long irq;
	uint32_t start;
	uint32_t quiet;
	uint32_t now;
	uint32_t want;
	uint32_t goal;
	uint32_t done;
	uint32_t step;
	int avail;
	int seen;
	int vmin;
	int vtime;
	int wait;
	int take;
	int n;

	/* Milliseconds whatever the timer's rate, in 32 bits: differences stay
	*  right across the wrap. */
	start = (uint32_t)timer_ms64();
	quiet = start;
	seen  = 0;

	for (;;)
	{
		tty_pump(t);

		irq = tty_irq_save();
		if (t->console) t->reader = taskmgr_get_currpid();

		if (tty_step(t))
		{
			tty_irq_restore(irq);
			continue;
		}

		now   = (uint32_t)timer_ms64();
		avail = tty_avail(t);
		take  = 0;
		wait  = TTY_WAIT_MS;

		/* For VTIME between bytes: the clock starts again whenever more
		*  has arrived. */
		if (avail > seen)
		{
			seen  = avail;
			quiet = now;
		}

		if (t->mode.lflag & TOS_ICANON)
		{
			take = (avail >= 0);
		}
		else
		{
			vmin  = t->mode.cc[TOS_VMIN];
			vtime = t->mode.cc[TOS_VTIME] * 100;
			want  = (uint32_t)vmin < len ? (uint32_t)vmin : len;

			if (avail > 0 && (uint32_t)avail >= want)
			{
				take = 1;
			}
			else if (vmin == 0)
			{
				/* VTIME 0: a poll. Otherwise a timer from the start of the
				*  read, for the first byte. */
				if (vtime == 0 || now - start >= (uint32_t)vtime)
					take = 1;
				else
					wait = vtime - (int)(now - start);
			}
			else if (vtime > 0 && avail > 0)
			{
				if (now - quiet >= (uint32_t)vtime)
					take = 1;
				else
					wait = vtime - (int)(now - quiet);
			}
		}

		/* A pty whose master is gone has nothing more coming: what is
		*  there is read, and after that every read is the end of input. */
		if (t->hungup && avail <= 0)
		{
			tty_irq_restore(irq);
			return 0;
		}

		/* Not waiting: what there is, or EAGAIN when there is nothing --
		*  whatever VMIN and VTIME say, as on Linux. The end of input in
		*  canonical mode is something, a read of 0. */
		if (f->flags & TOS_O_NONBLOCK)
		{
			if ((t->mode.lflag & TOS_ICANON) ? avail < 0 : avail <= 0)
			{
				tty_irq_restore(irq);
				return -TOS_EAGAIN;
			}
			take = 1;
		}

		if (take)
		{
			/* Everything that is there, up to len: a read decided on VMIN
			*  bytes must return at least VMIN of them, and a canonical line
			*  longer than one chunk is still one read. The chunk is what
			*  goes through the stack, TTY_CHUNK at a time, each taken with
			*  interrupts off and copied out with them on. 0 bytes is still
			*  one take -- it is what consumes the end of input. */
			goal = (avail > 0) ? (uint32_t)avail : 0;
			if (goal > len) goal = len;
			done = 0;

			for (;;)
			{
				step = goal - done;
				if (step > TTY_CHUNK) step = TTY_CHUNK;

				n = tty_take(t, chunk, (int)step);
				tty_irq_restore(irq);

				if (n <= 0) return (int)done;
				copy_to_user((uint32_t)ubuf + done, chunk, (uint32_t)n);
				done += (uint32_t)n;
				if (done >= goal) break;

				/* Another reader -- a parent and its child on one
				*  console -- may have taken bytes meanwhile. Go on only
				*  with what is still readable: in canonical mode not
				*  into the next line, which is still being edited, and
				*  not past an end of input, which is a read of its own.
				*  Short then, and what this one has is what it gets. */
				irq = tty_irq_save();
				if (tty_avail(t) <= 0)
				{
					tty_irq_restore(irq);
					break;
				}
			}

			/* Room in the line again: a pty's master may have bytes
			*  queued that could not go in, and a writer waiting for
			*  them to be taken. */
			if (!t->console)
			{
				tty_pump(t);
				task_wake(tty_chan(t));
			}
			return (int)done;
		}

		if (wait > TTY_WAIT_MS) wait = TTY_WAIT_MS;
		if (wait < 1) wait = 1;

		task_wait(tty_chan(t), wait);
		tty_irq_restore(irq);
	}
}

/* The console's size in characters. Text mode does not export its numbers,
*  and they have not changed since the PC. */
static void tty_con_winsize(tos_winsize *ws)
{
	memset(ws, 0, sizeof(*ws));
	if (fbcon_active())
	{
		ws->cols = (uint16_t)fbcon_cols();
		ws->rows = (uint16_t)fbcon_rows();
	}
	else
	{
		ws->cols = TTY_TEXT_COLS;
		ws->rows = TTY_TEXT_ROWS;
	}
}

/* TIOCSCTTY, TIOCGPGRP, TIOCSPGRP and TIOCGSID: which session a terminal belongs
*  to and which of its groups is in front. See docs/terminal.md for the
*  model, and sysproc.c for the groups themselves. */
static int tty_job_ioctl(tty *t, uint32_t request, uint32_t arg)
{
	unsigned long irq;
	int32_t pg;
	proc *p;
	int sid;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOTTY;

	switch (request)
	{
	case TOS_TIOCSCTTY:
		/* A session leader without a terminal takes this one, if nobody
		*  has it -- or if its old session is gone. The console is
		*  everybody's and nobody's: it is no session's controlling
		*  terminal, and a shell there uses TIOCSPGRP alone. */
		if (t->console) return -TOS_EPERM;
		irq = tty_irq_save();
		sid = tty_session(t);
		if (p->sid != p->pid)
			rc = -TOS_EPERM;
		else if (sid != 0 && sid != p->sid && sysproc_session_alive(sid))
			rc = -TOS_EPERM;
		else
		{
			tty_set_ctty(t, p->sid, p->pgid);
			rc = 0;
		}
		tty_irq_restore(irq);
		return rc;

	case TOS_TIOCGPGRP:
		if (!user_range_ok(arg, sizeof(pg), 1)) return -TOS_EFAULT;
		irq = tty_irq_save();
		if (t->console)
			pg = tty_console_fg();
		else
			pg = tty_foreground(t);
		/* Nobody in front of the console: whoever asks is, which is
		*  what a shell started by the kernel shell needs to hear. */
		if (pg == 0 && t->console) pg = p->pgid;
		tty_irq_restore(irq);
		copy_to_user(arg, &pg, sizeof(pg));
		return 0;

	case TOS_TIOCGSID:
		/* The console is no session's terminal (TIOCSCTTY above), and
		*  a pty nobody has taken yet is none either: ENOTTY, Linux's
		*  answer for both. */
		if (t->console) return -TOS_ENOTTY;
		if (!user_range_ok(arg, sizeof(pg), 1)) return -TOS_EFAULT;
		irq = tty_irq_save();
		pg = tty_session(t);
		tty_irq_restore(irq);
		if (pg == 0) return -TOS_ENOTTY;
		copy_to_user(arg, &pg, sizeof(pg));
		return 0;

	case TOS_TIOCSPGRP:
		if (copy_from_user(&pg, arg, sizeof(pg)) != 0) return -TOS_EFAULT;
		if (pg <= 0) return -TOS_EINVAL;
		irq = tty_irq_save();
		if (t->console)
		{
			/* Anybody's to set; it lasts as long as its setter. */
			if (!sysproc_pgrp_alive(pg, -1))
				rc = -TOS_EPERM;
			else
			{
				t->pgrp        = pg;
				t->pgrp_gen    = taskmgr_task_gen(pg);
				t->pgrp_setter = p->pid;
				rc = 0;
			}
		}
		else if ((sid = tty_session(t)) == 0 || sid != p->sid)
			rc = -TOS_ENOTTY;           /* not the caller's terminal */
		else if (!sysproc_pgrp_alive(pg, sid))
			rc = -TOS_EPERM;
		else
		{
			t->pgrp     = pg;
			t->pgrp_gen = taskmgr_task_gen(pg);
			rc = 0;
		}
		tty_irq_restore(irq);
		return rc;
	}

	return -TOS_ENOTTY;
}

/* ioctl(): termios, the window size, how much there is to read, and the
*  foreground group. FIONBIO is proc.c's, the same for every kind. The
*  argument is a user address nobody has checked yet. */
int tty_ioctl(tty *t, kfile *f, uint32_t request, uint32_t arg)
{
	tos_termios m;
	tos_winsize ws;
	unsigned long irq;
	int32_t n;
	int avail;

	(void)f;

	switch (request)
	{
	case TOS_TCGETS:
		if (!user_range_ok(arg, sizeof(m), 1)) return -TOS_EFAULT;
		irq = tty_irq_save();
		m = t->mode;
		tty_irq_restore(irq);
		copy_to_user(arg, &m, sizeof(m));
		return 0;

	case TOS_TCSETS:
	case TOS_TCSETSW:
	case TOS_TCSETSF:
		if (copy_from_user(&m, arg, sizeof(m)) != 0) return -TOS_EFAULT;

		irq = tty_irq_save();

		/* TCSETSF also throws away what was typed and not read, where it
		*  came from as well as here. TCSETSW would wait for the output to
		*  drain, and output is never held back on the console; a pty's
		*  is the master's to read whenever it likes, and waiting for it
		*  could be waiting for ever. */
		if (request == TOS_TCSETSF)
		{
			t->len     = 0;
			t->done    = 0;
			t->rubouts = 0;
			while (t->ops->in(t) >= 0)
				;
		}

		/* Into or out of canonical mode, what is in the buffer stops being
		*  a finished line: in raw mode all of it is readable anyway, and
		*  in canonical mode it is the start of the next one. */
		if ((m.lflag ^ t->mode.lflag) & TOS_ICANON) t->done = 0;

		t->mode = m;
		if (t->console) t->setter = taskmgr_get_currpid();
		t->ops->isig(t, (m.lflag & TOS_ISIG) != 0);

		tty_irq_restore(irq);

		/* A reader waiting under the old settings looks again now; on a
		*  pty bytes queued under them go through under the new ones. */
		if (!t->console) tty_pump(t);
		task_wake(tty_chan(t));
		return 0;

	case TOS_TIOCGWINSZ:
		if (!user_range_ok(arg, sizeof(ws), 1)) return -TOS_EFAULT;
		if (t->console)
			tty_con_winsize(&ws);
		else
		{
			irq = tty_irq_save();
			ws = t->ws;
			tty_irq_restore(irq);
		}
		copy_to_user(arg, &ws, sizeof(ws));
		return 0;

	case TOS_TIOCSWINSZ:
		/* The console's size is the screen's. */
		if (t->console) return -TOS_EINVAL;
		if (copy_from_user(&ws, arg, sizeof(ws)) != 0) return -TOS_EFAULT;
		irq = tty_irq_save();
		t->ws = ws;
		tty_irq_restore(irq);
		return 0;

	case TOS_FIONREAD:
		if (!user_range_ok(arg, sizeof(n), 1)) return -TOS_EFAULT;
		tty_pump(t);
		irq = tty_irq_save();
		avail = tty_avail(t);
		tty_irq_restore(irq);
		n = avail > 0 ? avail : 0;
		copy_to_user(arg, &n, sizeof(n));
		return 0;

	case TOS_TIOCSCTTY:
	case TOS_TIOCGPGRP:
	case TOS_TIOCSPGRP:
	case TOS_TIOCGSID:
		return tty_job_ioctl(t, request, arg);
	}

	return -TOS_ENOTTY;
}

/* poll(): readable when a read would not wait -- a finished line or the
*  end of input in canonical mode, a byte in raw mode, a hang-up. Keys are
*  pulled in only when the caller asks about reading: a program that polls
*  its output must not have the keys the user types for somebody else
*  echoed and kept here. */
int tty_poll(tty *t, kfile *f, int events, const void **chan)
{
	unsigned long irq;
	int mask;

	(void)f;

	mask = 0;
	*chan = tty_chan(t);

	if (t->hungup) mask |= TOS_POLLHUP;
	if (!(events & TOS_POLLIN)) return mask;

	tty_pump(t);

	irq = tty_irq_save();
	if (t->console) t->reader = taskmgr_get_currpid();
	if (tty_avail(t) >= 0 || t->hungup) mask |= TOS_POLLIN;
	tty_irq_restore(irq);

	return mask;
}

void tty_hangup(tty *t)
{
	unsigned long irq;

	irq = tty_irq_save();
	t->hungup = 1;
	tty_irq_restore(irq);
	task_wake(tty_chan(t));
}

int tty_console_fg(void)
{
	int pg;

	pg = tty_foreground(&tty_con);
	if (pg <= 0 || !sysproc_pgrp_alive(pg, -1)) return 0;
	return pg;
}

int tty_console_claimed(int pid)
{
	return pid > 0 && (tty_con.setter == pid || tty_con.pgrp_setter == pid);
}

/* The program behind pid has ended. On the console its settings go, and so
*  does the line it was typing, and a foreground group it named -- see the
*  head of this file. */
void tty_task_gone(int pid)
{
	unsigned long irq;
	tty *t;

	t = &tty_con;
	irq = tty_irq_save();

	if (pid == t->reader)
	{
		t->len     = 0;
		t->done    = 0;
		t->rubouts = 0;
		t->reader  = -1;
	}

	if (pid == t->setter)
	{
		t->mode   = tty_con_default;
		t->setter = -1;
		console_set_isig(1);
	}

	if (pid == t->pgrp_setter)
	{
		t->pgrp        = 0;
		t->pgrp_setter = -1;
	}

	tty_irq_restore(irq);
}
