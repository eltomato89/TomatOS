/* TomatOS - the console as a terminal
*  Desc: What the console descriptor's line discipline (tty.c) needs from the
*        keyboard (kb.c), and what it gives the descriptor (fdcon.c).
*
*  Three files and one console. kb.c knows where keys come from -- the
*  physical keyboard, or the queue the desktop's Terminal fills while the
*  desktop has the screen -- and hands them out one at a time through
*  getchn(), whichever of the two is the caller's. tty.c turns those keys
*  into what a program reads: a whole edited line, or raw bytes, as termios
*  says. fdcon.c is the descriptor every program finds as 0, 1 and 2, and
*  passes reading, ioctl() and poll() on to tty.c.
*
*  Kept out of system.h on purpose: nothing but these three files has any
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
*  like any other and nobody else takes it. tty.c sets it; the legacy
*  SYS_GETCH and SYS_PEEKCH ask it. */
extern void console_set_isig(int on);
extern int  console_isig(void);

/* --- tty.c ---------------------------------------------------------------- */

/* The console descriptor's read, ioctl and poll operations (proc.h's
*  kfile_ops, with the same rules). */
extern int tty_read(kfile *f, void *ubuf, uint32_t len);
extern int tty_ioctl(kfile *f, uint32_t request, uint32_t arg);
extern int tty_poll(kfile *f, int events, const void **chan);

#endif
