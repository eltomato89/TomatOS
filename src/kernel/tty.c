/* TomatOS - the console's line discipline
*  Desc: What a program reads from the console descriptor: a line the user
*        has finished editing, or the keys themselves, as termios says.
*
*  Until v0.8 a program read the console one key at a time (getch) and
*  did its own editing -- the legacy library's readline() echoes, handles
*  Backspace and stops at Enter. Software written for POSIX expects the
*  terminal to do that: read(0, ...) returns a whole line, already edited,
*  and a program that wants the keys as they come says so with tcsetattr().
*  This file is that terminal, for the one console there is.
*
*  CANONICAL MODE (ICANON, the default). Keys are collected into the line
*  being edited and echoed as they are typed, through putch() -- the same
*  path everything printed takes, so the serial log and the desktop's
*  Terminal see the echo too. Backspace (VERASE) takes the last character
*  back, Ctrl+U (VKILL) the whole line, Ctrl+W (VWERASE) the last word.
*  Enter ends the line and makes it readable, newline included; Ctrl+D
*  (VEOF) makes it readable without one, and at the start of a line that
*  is a read of 0 bytes -- the end of input. A read returns at most one
*  line; what it did not take stays for the next.
*
*  RAW MODE (ICANON off). Every key is readable at once, and VMIN and VTIME
*  decide when a read returns, as POSIX describes them: VMIN bytes, or VTIME
*  tenths of a second since the read began (VMIN 0) or since the last byte
*  (VMIN > 0), whichever the pair asks for.
*
*  ENTER IS CARRIAGE RETURN. Both keyboards type '\n' for Enter, and a real
*  terminal types '\r', which ICRNL -- on by default -- turns into '\n'. So
*  the key is taken as '\r' here before anything else looks at it: in
*  canonical mode nothing changes, and a program that switches ICRNL off,
*  as cfmakeraw() does, sees '\r' for Enter, which is what ported software
*  that reads raw keys is written for. Ctrl+J types the same byte as Enter
*  on these keyboards and so arrives as '\r' too.
*
*  CTRL+C. With ISIG on it is what it always was: the request to stop the
*  program the shell is running. A reader that comes across the key notes
*  it for the shell (console_interrupt_note()), throws away the line being
*  edited and goes on reading, and the shell aborts the program. With ISIG
*  off it is byte 3, and kb.c is told so (console_set_isig()) that neither
*  the shell nor the Terminal's queue takes it away first.
*
*  WHO OWNS THE SETTINGS. There is one console, so there is one set, and it
*  belongs to the last program that changed it. When that program ends --
*  however it ends -- the settings go back to the defaults
*  (tty_task_gone()), so a program that crashes in raw mode does not leave
*  the next one without echo and the shell without Ctrl+C. A parent whose
*  child changed them sets its own again, which is what a Unix shell does
*  after every job too. The line being edited belongs to the last program
*  that read, and goes when it does.
*
*  WHEN KEYS ARE TAKEN. The keyboard holds one key (and the Terminal's
*  queue 64), so keys are only pulled in here when somebody reads, polls or
*  asks how much there is -- the same moments getch() used to take them.
*  Every piece of state below is changed with interrupts off, one key or
*  one erased character at a time, so a second reader -- a parent and its
*  child both reading the console -- sees a consistent line between any two
*  steps, and the longest the echo holds interrupts off is a few characters
*  (one "\b \b" erase is three, each about 90 microseconds on the serial
*  mirror).
*
*  OUTPUT is not processed here. The console turns '\n' into a new line on
*  its own, as ONLCR asks, and OPOST and ONLCR are reported but cannot be
*  switched off. Tabs are erased as one column, which is right after a
*  prompt that ends on a multiple of eight and close enough otherwise.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <fbcon.h>
#include <proc.h>
#include <uaccess.h>
#include <tty.h>

/* What the line discipline holds: the line being edited, or in raw mode the
*  keys not read yet. Linux keeps four kilobytes; a line on this console is
*  a command or an answer, and half a kilobyte is six lines of a 1920 pixel
*  wide screen. A canonical line keeps one byte free for its newline. */
#define TTY_BUF_MAX   512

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
*  character, which is ^H because that is what Backspace types on both
*  keyboards -- not ^? as on a PC running Linux. VSTART, VSTOP and VSUSP
*  have their usual values and do nothing: there is no flow control and
*  there are no jobs. */
#define TTY_DEFAULT_MODE                                                  \
{                                                                         \
	TOS_ICRNL,                                                            \
	TOS_OPOST | TOS_ONLCR,                                                \
	TOS_CS8 | TOS_CREAD,                                                  \
	TOS_ISIG | TOS_ICANON | TOS_ECHO | TOS_ECHOE | TOS_ECHOK | TOS_IEXTEN, \
	{                                                                     \
		[TOS_VINTR]   = 3,                                                \
		[TOS_VQUIT]   = 28,                                               \
		[TOS_VERASE]  = 8,                                                \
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

static const tos_termios tty_default = TTY_DEFAULT_MODE;
static tos_termios       tty_mode    = TTY_DEFAULT_MODE;

/* The program that last changed tty_mode, and the one that last read. -1
*  for nobody. */
static int tty_setter = -1;
static int tty_reader = -1;

static unsigned char tty_buf[TTY_BUF_MAX];
static int tty_len;        /* bytes in tty_buf                                */
static int tty_done;       /* canonical: tty_buf is a finished line, readable */
static int tty_rubouts;    /* characters Ctrl+U or Ctrl+W still has to erase  */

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

static void tty_echo(unsigned char c)
{
	if (c == '\n' || c == '\t' || (c >= 32 && c != 127))
	{
		putch(c);
		return;
	}

	putch('^');
	putch(c == 127 ? (unsigned char)'?' : (unsigned char)(c + 64));
}

/* Takes the last character off the line, and off the screen when the echo
*  put it there. */
static void tty_rubout(void)
{
	unsigned char c;
	int w;

	if (tty_len == 0) return;
	c = tty_buf[--tty_len];

	if ((tty_mode.lflag & (TOS_ECHO | TOS_ECHOE)) != (TOS_ECHO | TOS_ECHOE))
		return;

	for (w = tty_width(c); w > 0; w--)
	{
		putch('\b');
		putch(' ');
		putch('\b');
	}
}

/* How many characters Ctrl+W takes: the blanks at the end of the line and
*  the word in front of them. */
static int tty_word_len(void)
{
	int i;

	i = tty_len;
	while (i > 0 && (tty_buf[i - 1] == ' ' || tty_buf[i - 1] == '\t')) i--;
	while (i > 0 && tty_buf[i - 1] != ' ' && tty_buf[i - 1] != '\t') i--;
	return tty_len - i;
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

static void tty_canonical(unsigned char c)
{
	const tos_termios *t;

	t = &tty_mode;

	if (c == t->cc[TOS_VERASE])
	{
		tty_rubout();
		return;
	}

	if (c == t->cc[TOS_VKILL])
	{
		/* Erased on the screen one character per step (tty_step()), so a
		*  long line does not hold interrupts off for all of its echo. */
		if ((t->lflag & (TOS_ECHO | TOS_ECHOE)) == (TOS_ECHO | TOS_ECHOE))
		{
			tty_rubouts = tty_len;
			return;
		}
		tty_len = 0;
		if ((t->lflag & (TOS_ECHO | TOS_ECHOK)) == (TOS_ECHO | TOS_ECHOK))
		{
			tty_echo(c);
			putch('\n');
		}
		return;
	}

	if ((t->lflag & TOS_IEXTEN) && c == t->cc[TOS_VWERASE])
	{
		tty_rubouts = tty_word_len();
		return;
	}

	if (c == t->cc[TOS_VEOF])
	{
		tty_done = 1;
		return;
	}

	if (c == '\n' || (t->cc[TOS_VEOL] != 0 && c == t->cc[TOS_VEOL]))
	{
		/* Always room: an ordinary character stops one byte short. */
		tty_buf[tty_len++] = c;
		if (t->lflag & TOS_ECHO)
			tty_echo(c);
		else if (c == '\n' && (t->lflag & TOS_ECHONL))
			putch('\n');
		tty_done = 1;
		return;
	}

	/* A full line takes nothing more but its end: the user sees the echo
	*  stop and can still erase, or press Enter. */
	if (tty_len >= TTY_BUF_MAX - 1) return;

	tty_buf[tty_len++] = c;
	if (t->lflag & TOS_ECHO) tty_echo(c);
}

static void tty_raw(unsigned char c)
{
	if (tty_len >= TTY_BUF_MAX) return;

	tty_buf[tty_len++] = c;
	if (tty_mode.lflag & TOS_ECHO) tty_echo(c);
}

/* One key, as the input flags and the local modes say. */
static void tty_input(unsigned char c)
{
	const tos_termios *t;

	t = &tty_mode;

	/* Enter: see the head of this file. */
	if (c == '\n') c = '\r';

	if (t->iflag & TOS_ISTRIP) c &= 0x7F;

	if (c == '\r')
	{
		if (t->iflag & TOS_IGNCR) return;
		if (t->iflag & TOS_ICRNL) c = '\n';
	}

	if ((t->lflag & TOS_ISIG) &&
	    (c == t->cc[TOS_VINTR] || c == t->cc[TOS_VQUIT]))
	{
		/* Not echoed: the shell prints ^C when it stops the program. */
		if (!(t->lflag & TOS_NOFLSH))
		{
			tty_len     = 0;
			tty_done    = 0;
			tty_rubouts = 0;
		}
		console_interrupt_note();
		return;
	}

	if (t->lflag & TOS_ICANON)
		tty_canonical(c);
	else
		tty_raw(c);
}

/* One step, interrupts off: one character of an erase still under way, or
*  one key taken and handled. 1 when something happened. A finished line
*  that has not been read, or a full raw buffer, takes no more keys: they
*  wait on the keyboard, where a Ctrl+C is still visible to the shell. */
static int tty_step(void)
{
	unsigned char c;

	if (tty_rubouts > 0)
	{
		tty_rubouts--;
		tty_rubout();
		return 1;
	}

	if (tty_mode.lflag & TOS_ICANON)
	{
		if (tty_done) return 0;
	}
	else if (tty_len >= TTY_BUF_MAX)
	{
		return 0;
	}

	c = getchn();
	if (c == 0) return 0;

	tty_input(c);
	return 1;
}

/* Everything the keyboard has for the caller, one step per critical
*  section. */
static void tty_pump(void)
{
	unsigned long irq;
	int did;

	do
	{
		irq = tty_irq_save();
		did = tty_step();
		tty_irq_restore(irq);
	}
	while (did);
}

/* Bytes a read can have now, interrupts off; -1 when there is nothing to
*  read yet. In canonical mode 0 is the end of input. */
static int tty_avail(void)
{
	if (tty_mode.lflag & TOS_ICANON) return tty_done ? tty_len : -1;
	return tty_len > 0 ? tty_len : -1;
}

/* Up to max bytes off the front, interrupts off. A canonical line that has
*  been read to its end is finished with -- including the empty one Ctrl+D
*  makes, which is taken by a read of 0. */
static int tty_take(unsigned char *dst, int max)
{
	int n;
	int i;

	n = tty_len < max ? tty_len : max;
	if (n > 0) memcpy(dst, tty_buf, (size_t)n);

	for (i = n; i < tty_len; i++)
		tty_buf[i - n] = tty_buf[i];
	tty_len -= n;

	if (tty_len == 0) tty_done = 0;
	return n;
}

/* ------------------------------------------------------------------ */
/* The descriptor's operations                                         */
/* ------------------------------------------------------------------ */

/* read(): one line in canonical mode, VMIN and VTIME in raw mode, EAGAIN
*  instead of waiting with O_NONBLOCK. The decision is made with interrupts
*  off, after one more step: a key that arrived between the pump and the
*  cli must not be slept through -- that is the lost wakeup system.h warns
*  about, and the step is the test it asks for. */
int tty_read(kfile *f, void *ubuf, uint32_t len)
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
		tty_pump();

		irq = tty_irq_save();
		tty_reader = taskmgr_get_currpid();

		if (tty_step())
		{
			tty_irq_restore(irq);
			continue;
		}

		now   = (uint32_t)timer_ms64();
		avail = tty_avail();
		take  = 0;
		wait  = TTY_WAIT_MS;

		/* For VTIME between bytes: the clock starts again whenever more
		*  has arrived. */
		if (avail > seen)
		{
			seen  = avail;
			quiet = now;
		}

		if (tty_mode.lflag & TOS_ICANON)
		{
			take = (avail >= 0);
		}
		else
		{
			vmin  = tty_mode.cc[TOS_VMIN];
			vtime = tty_mode.cc[TOS_VTIME] * 100;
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

		/* Not waiting: what there is, or EAGAIN when there is nothing --
		*  whatever VMIN and VTIME say, as on Linux. The end of input in
		*  canonical mode is something, a read of 0. */
		if (f->flags & TOS_O_NONBLOCK)
		{
			if ((tty_mode.lflag & TOS_ICANON) ? avail < 0 : avail <= 0)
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

				n = tty_take(chunk, (int)step);
				tty_irq_restore(irq);

				if (n <= 0) return (int)done;
				copy_to_user((uint32_t)ubuf + done, chunk, (uint32_t)n);
				done += (uint32_t)n;
				if (done >= goal) return (int)done;

				/* Another reader -- a parent and its child on one
				*  console -- may have taken bytes meanwhile. Go on only
				*  with what is still readable: in canonical mode not
				*  into the next line, which is still being edited, and
				*  not past an end of input, which is a read of its own.
				*  Short then, and what this one has is what it gets. */
				irq = tty_irq_save();
				if (tty_avail() <= 0)
				{
					tty_irq_restore(irq);
					return (int)done;
				}
			}
		}

		if (wait > TTY_WAIT_MS) wait = TTY_WAIT_MS;
		if (wait < 1) wait = 1;

		task_wait(console_wait_channel(), wait);
		tty_irq_restore(irq);
	}
}

/* The console's size in characters. Text mode does not export its numbers,
*  and they have not changed since the PC. */
static void tty_winsize(tos_winsize *ws)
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

/* ioctl(): termios, the window size, and how much there is to read.
*  FIONBIO is proc.c's, the same for every kind. The argument is a user
*  address nobody has checked yet. */
int tty_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	tos_termios t;
	tos_winsize ws;
	unsigned long irq;
	int32_t n;
	int avail;

	(void)f;

	switch (request)
	{
	case TOS_TCGETS:
		if (!user_range_ok(arg, sizeof(t), 1)) return -TOS_EFAULT;
		irq = tty_irq_save();
		t = tty_mode;
		tty_irq_restore(irq);
		copy_to_user(arg, &t, sizeof(t));
		return 0;

	case TOS_TCSETS:
	case TOS_TCSETSW:
	case TOS_TCSETSF:
		if (copy_from_user(&t, arg, sizeof(t)) != 0) return -TOS_EFAULT;

		irq = tty_irq_save();

		/* TCSETSF also throws away what was typed and not read, on the
		*  keyboard as well as here. TCSETSW would wait for the output to
		*  drain, and output is never held back on this console. */
		if (request == TOS_TCSETSF)
		{
			tty_len     = 0;
			tty_done    = 0;
			tty_rubouts = 0;
			while (getchn() != 0)
				;
		}

		/* Into or out of canonical mode, what is in the buffer stops being
		*  a finished line: in raw mode all of it is readable anyway, and
		*  in canonical mode it is the start of the next one. */
		if ((t.lflag ^ tty_mode.lflag) & TOS_ICANON) tty_done = 0;

		tty_mode   = t;
		tty_setter = taskmgr_get_currpid();
		console_set_isig((t.lflag & TOS_ISIG) != 0);

		tty_irq_restore(irq);

		/* A reader waiting under the old settings looks again now. */
		task_wake(console_wait_channel());
		return 0;

	case TOS_TIOCGWINSZ:
		if (!user_range_ok(arg, sizeof(ws), 1)) return -TOS_EFAULT;
		tty_winsize(&ws);
		copy_to_user(arg, &ws, sizeof(ws));
		return 0;

	case TOS_FIONREAD:
		if (!user_range_ok(arg, sizeof(n), 1)) return -TOS_EFAULT;
		tty_pump();
		irq = tty_irq_save();
		avail = tty_avail();
		tty_irq_restore(irq);
		n = avail > 0 ? avail : 0;
		copy_to_user(arg, &n, sizeof(n));
		return 0;
	}

	return -TOS_ENOTTY;
}

/* poll(): always writable; readable when a read would not wait -- a
*  finished line or the end of input in canonical mode, a byte in raw mode.
*  Keys are pulled in only when the caller asks about reading: a program
*  that polls its output must not have the keys the user types for somebody
*  else echoed and kept here. */
int tty_poll(kfile *f, int events, const void **chan)
{
	unsigned long irq;
	int mask;

	(void)f;

	mask = TOS_POLLOUT;
	*chan = console_wait_channel();

	if (!(events & TOS_POLLIN)) return mask;

	tty_pump();

	irq = tty_irq_save();
	tty_reader = taskmgr_get_currpid();
	if (tty_avail() >= 0) mask |= TOS_POLLIN;
	tty_irq_restore(irq);

	return mask;
}

/* The program behind pid has ended. Its settings go, and so does the line
*  it was typing -- see the head of this file. */
void tty_task_gone(int pid)
{
	unsigned long irq;

	irq = tty_irq_save();

	if (pid == tty_reader)
	{
		tty_len     = 0;
		tty_done    = 0;
		tty_rubouts = 0;
		tty_reader  = -1;
	}

	if (pid == tty_setter)
	{
		tty_mode   = tty_default;
		tty_setter = -1;
		console_set_isig(1);
	}

	tty_irq_restore(irq);
}
