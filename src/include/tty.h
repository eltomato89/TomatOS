/* TomatOS - terminals
*  Desc: The line discipline (tty.c) as an object: one for the console, one
*        for every pseudo-terminal (pty.c). What it needs from the keyboard
*        (kb.c), and what it gives the descriptors (fdcon.c, pty.c).
*
*  Until v0.10 there was one terminal, the console, and its line
*  discipline was a set of globals in tty.c. A pseudo-terminal is a second
*  terminal of exactly the same kind -- canonical lines, echo, Ctrl+C,
*  termios -- whose keys come from a program (the desktop's Terminal, an
*  SSH server) instead of a keyboard, and whose echo goes back to that
*  program instead of onto the screen. So the state moved into struct tty,
*  and the two things that differ -- where a key comes from and where its
*  echo goes -- became a small table of operations each kind fills in.
*
*  WHAT EACH KIND PROVIDES
*
*    in()     the next byte of input, or -1. The console takes a key off
*             the keyboard (getchn()); a pty takes a byte its master wrote.
*    out()    one byte of echo. The console prints it (putch()); a pty puts
*             it, after its output processing, where the master reads.
*    sig()    VINTR or VQUIT was typed with ISIG on. The console notes it
*             for the kernel shell, which stops the program it runs (its
*             Ctrl+C path has not changed); a pty ends its foreground
*             process group (sysproc_signal_group()).
*    isig()   ISIG was switched; the console tells kb.c (console_set_isig()).
*
*  All four are called with interrupts off and must not wait: the line
*  discipline changes its state one key at a time inside a cli, which is
*  what lets two readers share a terminal safely (tty.c says more).
*
*  Kept out of system.h on purpose: nothing but these files has any
*  business with the line discipline, and a program's view of it is
*  termios, in abi/tomatos/abi.h.
*/
#ifndef __TTY_H
#define __TTY_H

#include <stdint.h>
#include <proc.h>

/* --- kb.c ----------------------------------------------------------------- */

/* The next key for a console reader, from whichever keyboard is the
*  console's for the caller, without waiting; 0 when there is none. */
extern unsigned char getchn(void);

/* The channel woken whenever a key may have become available to a console
*  reader, from either keyboard, and whenever the screen changes hands. One
*  address for the life of the system, so poll() can wait on it. */
extern const void *console_wait_channel(void);

/* termios's ISIG, for the keyboard: 1, Ctrl+C is the console's request to
*  stop the running program and is never handed to a reader; 0, it is a key
*  like any other and nobody else takes it. tty.c sets it, and kb.c acts on
*  it where the keys arrive. */
extern void console_set_isig(int on);

/* --- the line discipline (tty.c) ------------------------------------------ */

/* What the line discipline holds: the line being edited, or in raw mode the
*  keys not read yet. Linux keeps four kilobytes; a line on this console is
*  a command or an answer, and half a kilobyte is six lines of a 1920 pixel
*  wide screen. A canonical line keeps one byte free for its newline --
*  except one that raw mode filled before the switch to canonical, which
*  tty.c ends without it. Nothing ever writes buf[TTY_BUF_MAX]. */
#define TTY_BUF_MAX   512

typedef struct tty tty;

typedef struct
{
	int  (*in)(tty *t);
	void (*out)(tty *t, unsigned char c);
	void (*sig)(tty *t, int sig);
	void (*isig)(tty *t, int on);
} tty_ops;

struct tty
{
	const tty_ops *ops;
	const void    *chan;      /* readers wait here; 0: the console's     */
	int            console;   /* the one console: the rules in tty.c     */
	void          *obj;       /* the kind's own object (the pty)          */

	tos_termios    mode;
	unsigned char  buf[TTY_BUF_MAX];
	int            len;       /* bytes in buf                             */
	int            done;      /* canonical: buf is a finished line        */
	int            rubouts;   /* characters Ctrl+U or Ctrl+W still erase  */

	/* The console only: the program that last changed mode and the one
	*  that last read, -1 for nobody -- see "WHO OWNS THE SETTINGS". */
	int            setter;
	int            reader;

	/* Job control, such as there is (docs/processes.md). sid is the
	*  session this is the controlling terminal of, 0 for none; pgrp the
	*  foreground process group, 0 for none. On the console pgrp is a
	*  courtesy for a shell that runs there, set by whoever asks and
	*  forgotten when that program ends (pgrp_setter).
	*
	*  Both are pids, which are slot numbers and come round again, so each
	*  is kept with the generation its slot had when it was set (sid_gen,
	*  pgrp_gen). A slot whose number is a live group's or session's id is
	*  not handed out (tasks.c), so while the group or session lives the
	*  generation stays; once the slot has a new program, the number means
	*  something else and the terminal's is read as none -- tty_session()
	*  and tty_foreground(), which everything goes through. */
	int            sid;
	int            pgrp;
	int            pgrp_setter;
	uint32_t       sid_gen;
	uint32_t       pgrp_gen;

	tos_winsize    ws;        /* a pty's size; the console works its out  */
	int            hungup;    /* the master is gone: reads end, writes fail */
};

/* A terminal with the defaults of a pty: as the console's, but Backspace
*  is DEL (^?), which is what an xterm sends and what xterm-256color's
*  terminfo says, and VINTR is echoed as ^C (ECHOCTL), as on Linux. */
extern void tty_init(tty *t, const tty_ops *ops, const void *chan, void *obj);

/* The console's. */
extern tty *tty_console(void);

/* The session t is the controlling terminal of, and its foreground group;
*  0 for none, and 0 too when the number was set for a program whose slot
*  has since gone to another one (see struct tty). Interrupts off. */
extern int  tty_session(tty *t);
extern int  tty_foreground(tty *t);

/* Makes t session sid's controlling terminal with group pgrp in front,
*  both of them live. Interrupts off. */
extern void tty_set_ctty(tty *t, int sid, int pgrp);

/* The descriptor operations, for any terminal. read() and ioctl() follow
*  proc.h's rules; poll() answers POLLIN and POLLHUP only -- whether a write
*  can go ahead is the kind's own business, and the kind adds POLLOUT. */
extern int  tty_read(tty *t, kfile *f, void *ubuf, uint32_t len);
extern int  tty_ioctl(tty *t, kfile *f, uint32_t request, uint32_t arg);
extern int  tty_poll(tty *t, kfile *f, int events, const void **chan);

/* Takes every byte in() has for t through the line discipline, now. A pty
*  calls it when its master writes, so that the echo appears whether or not
*  anybody reads the slave yet. Interrupts on, outside any
*  task_nokill_begin() stretch: a signal that hit the caller's own group
*  ends the caller here (sysproc_signal_deliver()). */
extern void tty_pump(tty *t);

/* Interrupts off. Whether byte c, written into t's master, is VINTR or
*  VQUIT under t's settings now -- the signal, or 0 -- and, the second,
*  acting on it: echo, the line thrown away unless NOFLSH, the signal to
*  the foreground group. A pty asks before it queues a byte, so that Ctrl+C
*  reaches a program that is not reading: behind a finished line nobody
*  has read, or a full raw buffer, the queue does not move, and a ^C
*  waiting in it would wait as long as the program it was meant to stop.
*  The terminal sees the key when it arrives, as on Linux. */
extern int  tty_sigchar(tty *t, unsigned char c);
extern void tty_sigchar_take(tty *t, unsigned char c);

/* The master is gone: every reader ends with the end of input. */
extern void tty_hangup(tty *t);

/* The console's foreground process group, if one has been set and still
*  has a member; 0 otherwise. The kernel shell asks it when Ctrl+C is
*  typed, so that a shell running on the console loses its job and not
*  itself. Interrupts off. */
extern int  tty_console_fg(void);

/* Whether pid has made the console its own: changed its settings or named
*  its foreground group, as a shell or an editor does. The kernel shell
*  waits for such a program without a time limit -- it is what the user is
*  doing at the console, not a command that might hang. Interrupts off. */
extern int  tty_console_claimed(int pid);

#endif
