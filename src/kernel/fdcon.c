/* TomatOS - the console as a descriptor
*  Desc: What a program's 0, 1 and 2 are when the shell started it.
*
*  Writing prints, through the same console every program has printed to
*  since the first ring 3 demo, which the serial port and the desktop's
*  Terminal mirror.
*  Everything about reading -- a whole edited line or raw keys, termios,
*  poll() -- is the line discipline's, in tty.c; this file only hands it
*  the calls.
*
*  There is no state per kfile: the console is one, and every program's 0,
*  1 and 2 lead to it. obj is unused. Its line discipline is the console's
*  instance of struct tty (tty_console()), the same code every pty's slave
*  runs on an instance of its own.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <proc.h>
#include <uaccess.h>
#include <tty.h>

/* What one hold of the console lock prints. A piece goes out through
*  puts(), which holds the lock for the whole of it, so two programs
*  printing at once do not write into the middle of each other's lines --
*  character by character they did, often enough to fail the smoke test.
*  But the lock is interrupts off, and a character mirrored to a serial
*  port at 115200 baud costs about 90 microseconds, so a piece is kept to
*  128 bytes rather than a whole write: a kilobyte would hold interrupts
*  off for most of a tenth of a second. */
#define FDCON_PIECE  128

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

static int con_read(kfile *f, void *ubuf, uint32_t len)
{
	return tty_read(tty_console(), f, ubuf, len);
}

static int con_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	return tty_ioctl(tty_console(), f, request, arg);
}

/* Output is never held back, so the console is always writable. */
static int con_poll(kfile *f, int events, const void **chan)
{
	return tty_poll(tty_console(), f, events, chan) | TOS_POLLOUT;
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
	con_ioctl,      /* ioctl    */
	con_poll,       /* poll     */
	0               /* release  */
};

kfile *fdcon_open(void)
{
	return kfile_new(KF_CONSOLE, &fdcon_ops, 0, TOS_O_RDWR);
}
