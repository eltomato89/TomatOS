/* TomatOS - the console as a descriptor
*  Desc: What a program's 0, 1 and 2 are when the shell started it.
*
*  The first version, and deliberately a thin one: writing prints, reading
*  takes one key. The line discipline -- echo, backspace, a whole line per
*  read, raw mode on request -- is tty.c's, and it replaces the read side
*  here when it arrives. What does not change is where the bytes go: the
*  same console every program has printed to since SYS_WRITE, which the
*  desktop's Terminal mirrors.
*
*  There is no state per kfile: the console is one, and every program's 0,
*  1 and 2 lead to it. obj is unused.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <proc.h>
#include <uaccess.h>

/* kb.c has the non-blocking read; system.h only declares the waiting one.
*  Same local declaration as in syscall.c. */
extern unsigned char getchn(void);

/* The same piece size as SYS_WRITE's, for the same reason: the console
*  lock is interrupts off, and a piece is what it is held for. */
#define FDCON_PIECE  128

/* One key. Ctrl+C is not a key a program gets -- it is the shell's request
*  to stop the program (see sys_getch() in syscall.c) -- and Ctrl+R is the
*  shell's redraw. */
static int con_read(kfile *f, void *ubuf, uint32_t len)
{
	unsigned char c;

	(void)len;

	if (f->flags & TOS_O_NONBLOCK)
	{
		c = getchn();
		if (c == CON_KEY_INTR) { console_interrupt_note(); c = 0; }
		if (c == CON_KEY_REDRAW) c = 0;
		if (c == 0) return -TOS_EAGAIN;
	}
	else
	{
		for (;;)
		{
			c = getch();
			if (c == CON_KEY_INTR) { console_interrupt_note(); continue; }
			if (c == CON_KEY_REDRAW) continue;
			break;
		}
	}

	*(volatile unsigned char *)ubuf = c;
	return 1;
}

/* Bytes, not a string: a NUL in the middle is skipped rather than ending
*  the output, since puts() underneath stops at one. */
static int con_write(kfile *f, const void *ubuf, uint32_t len)
{
	char piece[FDCON_PIECE + 1];
	const volatile char *src;
	uint32_t done;
	int n;

	(void)f;

	src = (const volatile char *)ubuf;
	done = 0;

	while (done < len)
	{
		n = 0;
		while (done < len && n < FDCON_PIECE)
		{
			if (src[done] != '\0') piece[n++] = src[done];
			done++;
		}
		piece[n] = '\0';
		if (n > 0) puts(piece);
	}

	return (int)len;
}

static int con_stat(kfile *f, tos_stat *st)
{
	(void)f;
	st->mode    = TOS_S_IFCHR | 0620;
	st->blksize = FDCON_PIECE;
	return 0;
}

static const kfile_ops fdcon_ops =
{
	con_read,       /* read     */
	con_write,      /* write    */
	0,              /* lseek    */
	con_stat,       /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	0,              /* ioctl    */
	0,              /* poll     */
	0               /* release  */
};

kfile *fdcon_open(void)
{
	return kfile_new(KF_CONSOLE, &fdcon_ops, 0, TOS_O_RDWR);
}
