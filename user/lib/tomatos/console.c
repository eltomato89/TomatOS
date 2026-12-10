/* TomatOS - libtomatos, the console
*  Desc: Standard input, output and error, on the calls the kernel has today.
*
*  Until the kernel keeps file descriptors, 0, 1 and 2 are not descriptors
*  of anything: they are this file's names for the keyboard and the screen.
*  Output goes through SYS_WRITE, input comes from SYS_GETCH one key at a
*  time and is edited into lines here, because nothing below does it.
*
*  newlib's stdio sits on top: printf() fills stdout's buffer, and the
*  buffer reaches write() below a line at a time (stdout is line buffered
*  because isatty(1) says it is a terminal), so a program's output is one
*  system call per line, not per character.
*/
#include <string.h>

#include "tomatos.h"

/* Which of the three a program has closed. Closing stdout and then writing
*  to it is an error everywhere else and stays one here -- EBADF, not output
*  that appears anyway. */
static unsigned console_closed;

int __tomatos_console_is_fd(int fd)
{
	return fd >= 0 && fd <= 2 && !(console_closed & (1u << fd));
}

int __tomatos_console_close(int fd)
{
	if(!__tomatos_console_is_fd(fd)) return __tomatos_fail(EBADF);
	console_closed |= 1u << fd;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

/* SYS_WRITE takes a NUL-terminated string of at most 1023 characters and
*  refuses anything longer outright (src/kernel/syscall.c). write() takes a
*  byte count and any bytes at all. So the bytes are copied into a buffer of
*  that size, terminated, and handed over a piece at a time.
*
*  A NUL byte cannot be passed at all -- it would end the string -- and is
*  dropped. It still counts as written: the console has no glyph for it, and
*  a write() that answered "short" over a byte nobody can see would have the
*  caller retry it forever.
*
*  1024 bytes of stack is fine for a program; the kernel's 4 KiB stacks are
*  not involved. */
#define CONSOLE_CHUNK 1023

int __tomatos_console_write(const void *buf, size_t len)
{
	const unsigned char *p = buf;
	char chunk[CONSOLE_CHUNK + 1];
	size_t done = 0;

	while(done < len)
	{
		size_t before = done;
		size_t n = 0;
		int r;

		while(done < len && n < CONSOLE_CHUNK)
		{
			if(p[done] != '\0') chunk[n++] = (char)p[done];
			done++;
		}
		if(n == 0) continue;

		chunk[n] = '\0';
		r = sys_write(chunk);
		if(r < 0)
		{
			/* Nothing at all went out: say why. Some of it did: say how
			*  much, and let the next call find out what is wrong. */
			if(before == 0) return __tomatos_sysfail(r);
			return (int)before;
		}
	}

	return (int)len;
}

/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

/* What a terminal in canonical mode does, done here because the kernel's
*  console does not: keys are collected into a line, echoed as they are
*  typed, Backspace takes the last one back, and only Enter hands the line
*  over -- with its '\n', which is how fgets() and every line-reading loop
*  know a line has ended. The line is kept here, so a read() of fewer bytes
*  than the line has gets the start and the next read() the rest, without
*  waiting for another key.
*
*  Ctrl+D is end of file, as on a Unix terminal: on an empty line read()
*  answers 0, and a loop "while(fgets(...))" ends; in the middle of a line it
*  hands over what has been typed so far, without a '\n'. Ctrl+C never
*  arrives here at all -- the kernel gives it to the shell, which stops the
*  program (sys_getch() in src/kernel/syscall.c).
*
*  The rules for the other keys are the legacy readline()'s in
*  user/lib/lib.c, so the two kinds of program feel the same at the prompt:
*  Enter is '\n' or '\r', Backspace is '\b' or 0x7F and is echoed as "\b \b"
*  (the console's '\b' only moves the cursor), other control keys are
*  dropped -- except Tab, which a C program may well want -- and the CP437
*  bytes from 0x80 up are ordinary characters. A full line takes no more
*  keys but keeps taking Backspace and Enter. */
#define LINE_MAX_BYTES 1024

#define KEY_CTRL_D 4

static char line[LINE_MAX_BYTES];
static size_t line_len;
static size_t line_pos;

/* Reads keys until a line is complete. Answers its length, 0 for Ctrl+D on
*  an empty line. */
static size_t edit_line(void)
{
	size_t len = 0;

	for(;;)
	{
		int c = sys_getch();

		/* Blocks until a key comes; a non-positive answer should not
		*  happen and is treated as no key, as readline() does. */
		if(c <= 0) continue;

		if(c == '\n' || c == '\r')
		{
			line[len++] = '\n';   /* there is always room: see below */
			sys_putch('\n');
			return len;
		}

		if(c == KEY_CTRL_D) return len;

		if(c == '\b' || c == 0x7F)
		{
			if(len > 0)
			{
				len--;
				sys_write("\b \b");
			}
			continue;
		}

		if(c < 0x20 && c != '\t') continue;

		/* -1 keeps a byte for the '\n' that Enter appends. */
		if(len + 1 >= sizeof line) continue;

		line[len++] = (char)c;
		sys_putch(c);
	}
}

int __tomatos_console_read(void *buf, size_t len)
{
	size_t n;

	if(len == 0) return 0;

	if(line_pos == line_len)
	{
		line_pos = 0;
		line_len = edit_line();
		if(line_len == 0) return 0;   /* Ctrl+D: end of file */
	}

	n = line_len - line_pos;
	if(n > len) n = len;
	memcpy(buf, line + line_pos, n);
	line_pos += n;
	return (int)n;
}
