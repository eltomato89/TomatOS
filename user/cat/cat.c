/* TomatOS - cat: print files
*  Desc: The shell's "cat", moved out of the kernel and into a ring 3 program,
*        and since v0.8 a newlib program on the POSIX calls.
*
*  This was printfile()/fs_cat() in src/kernel/main.c, then a ring 3 program
*  on the legacy calls, which saw 8.3 names only and named the file and the
*  offset on every read. Now it opens each file once and reads it front to
*  back through a descriptor, so a long name, a subdirectory and a path
*  relative to the working directory all work, and it does what cat does
*  elsewhere:
*
*      cat FILE...        each FILE in turn
*      cat                standard input, until Ctrl+D; "-" names it too
*
*  A file that cannot be read is reported and the next one is printed
*  anyway; the exit status says that something was missing. That is the
*  POSIX rule, and it answers the question the one-file-at-a-time cat used
*  to avoid -- what happens when the third of five fails -- in the only way
*  a reader can check: every failure has its own line.
*
*  ------------------------------------------------------------------------
*  Why the file is streamed
*  ------------------------------------------------------------------------
*  A file can be any size, so it is never held. The loop below moves
*  CAT_CHUNK bytes at a time, and a one megabyte file costs the same four
*  kilobytes as an empty one. A short read is NORMAL and is not an error:
*  the driver may stop at a cluster boundary, and the last chunk of a file
*  is short almost by definition. Only zero (the end) and -1 (an error)
*  mean anything.
*
*  ------------------------------------------------------------------------
*  A binary file on the console, which is the case that decides the design
*  ------------------------------------------------------------------------
*  The console acts on the control characters it is handed: 0x08 walks the
*  cursor backwards over text that is already there, 0x0D throws it to the
*  left margin so the next line overwrites the last one, 0x09 jumps it to a
*  tab stop. An ELF is full of such bytes. Printed verbatim, "cat
*  /BIN/LS.ELF" would not print a file, it would scribble over the shell's
*  screen -- and there is no "reset" to type afterwards.
*
*  So when standard output is the console, three kinds of byte get through
*  untouched and nothing else:
*
*    - printable ASCII, 0x20 to 0x7E, the only range where a byte means the
*      same thing in every VGA font and every code page;
*    - '\n', because that is what makes a text file readable at all;
*    - '\t', whose effect on the cursor is forwards and bounded.
*
*  '\r' is dropped rather than replaced: DOS text files end every line with
*  CR LF, and turning the CR into a visible mark would decorate the end of
*  every single line of an ordinary file. The LF that follows does the work.
*  Everything else becomes CAT_REPLACEMENT.
*
*  Substituting is friendlier than printing raw, and it is also a statement
*  about the file that is not true: the bytes on the disk are not dots. That
*  lie is repaired by the trailer, which is the reason the trailer is not
*  decoration. It says how many bytes were shown and how many of them were
*  not printable, so "42 not printable" out of 42 bytes is a file that is not
*  text, and 0 out of 42 is a file that is exactly what it appeared to be.
*  Nothing is hidden -- what is not shown is counted.
*
*  When standard output is NOT the console -- a program that started cat
*  with its output in a file, through posix_spawn() -- nothing of this
*  applies. Nobody's screen is at stake, and a copy has to be the bytes, so
*  cat is then the plain concatenation it is everywhere else: every byte
*  through unchanged, and no trailer.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------
*  iprintf and fiprintf, not printf and fprintf
*  ------------------------------------------------------------------------
*  newlib's integer-only printf, which takes everything printf does except
*  %e, %f and %g. The full one carries the floating point formatter and its
*  big-number arithmetic: about 22 KB, half of what a program this size
*  weighs, and nothing here prints a double. cat is a boot module, and the
*  boot image's module area pays for every byte of every module. */

/* How much is read at a time. The number of calls, not the number of bytes,
*  is what a large file pays for, and four kilobytes is the page the kernel
*  copies through anyway. */
#define CAT_CHUNK        4096

/* The range that is let through to the console, and what everything else is
*  shown as. */
#define CAT_FIRST_PRINT  0x20
#define CAT_LAST_PRINT   0x7E
#define CAT_REPLACEMENT  '.'

/* Exit statuses, as in ls: 0 means every file was printed whole, 1 means one
*  was not, 2 means the command line was wrong and nothing was read. */
#define CAT_OK           0
#define CAT_FAILED       1
#define CAT_USAGE        2

/* At file scope, in .bss: it costs nothing in the file on disk, the loader
*  zeroes it, and four kilobytes are a sixteenth of the user stack that
*  nothing else needs to share. */
static char in_buf[CAT_CHUNK];

/* Whether the console's cursor sits at the left margin, so the trailer can
*  start on a line of its own without a blank line after a file that already
*  ended in a newline. Across files, because the next file continues the
*  same screen. */
static int at_margin = 1;


/* --- Saying what went wrong ---------------------------------------------- */

static void usage(void)
{
	iprintf("Syntax: cat [FILE...]\n");
	iprintf("          FILE   print that file; several are printed in turn\n");
	iprintf("          -      standard input, which is also what cat reads\n");
	iprintf("                 without a FILE; Ctrl+D at the start of a line\n");
	iprintf("                 ends it\n");
}

/* The sentence is the C library's, from errno, and goes to stderr. stdout is
*  flushed first and, on the console, brought back to the margin, so that a
*  message never lands in the middle of a line of the file or ahead of text
*  printed before it.
*
*  ENODEV gets a second sentence. It is what the kernel answers for any path
*  while nothing is mounted, and booting without a disk is a NORMAL state on
*  this machine, so "No such device" alone would read like a fault. */
static void explain(const char *path, int err, int filtering)
{
	fflush(stdout);
	if(filtering && !at_margin)
	{
		putchar('\n');
		fflush(stdout);
		at_margin = 1;
	}

	fiprintf(stderr, "cat: %s: %s\n", path, strerror(err));

	if(err == ENODEV)
	{
		fiprintf(stderr, "     No filesystem is mounted. Either no disk was found or\n");
		fiprintf(stderr, "     nothing on it could be read -- booting without a disk is\n");
		fiprintf(stderr, "     a normal case here, not a fault. \"df\" shows what the\n");
		fiprintf(stderr, "     drivers did find.\n");
	}
}


/* --- Printing ------------------------------------------------------------ */

/* One chunk onto the console, through the filter in the header. Returns how
*  many of its bytes were not shown as themselves. */
static unsigned long show(const char *buf, int len)
{
	unsigned long hidden = 0;
	unsigned char c;
	int i;

	for(i = 0; i < len; i++)
	{
		c = (unsigned char)buf[i];

		if(c == '\n')
		{
			putchar(c);
			at_margin = 1;
		}
		else if(c == '\t')
		{
			putchar(c);
			at_margin = 0;
		}
		else if(c == '\r')
		{
			/* CR LF line ends: swallowed, the LF does the work. It is
			*  still counted -- it is a byte that was not shown. */
			hidden++;
		}
		else if(c >= CAT_FIRST_PRINT && c <= CAT_LAST_PRINT)
		{
			putchar(c);
			at_margin = 0;
		}
		else
		{
			putchar(CAT_REPLACEMENT);
			at_margin = 0;
			hidden++;
		}
	}

	return hidden;
}

/* Prints one open descriptor to the end. "name" is what messages call it;
*  "size" is what fstat() said the file holds, or -1 for standard input,
*  which has no size to compare against. Returns CAT_OK or CAT_FAILED. */
static int print_fd(int fd, const char *name, long size, int filtering)
{
	unsigned long shown;
	unsigned long hidden;
	int got;

	shown = 0;
	hidden = 0;

	for(;;)
	{
		got = (int)read(fd, in_buf, sizeof(in_buf));

		if(got < 0)
		{
			/* A directory ends here too, with EISDIR, before a byte of it
			*  is shown -- open() accepts one, read() does not. */
			explain(name, errno, filtering);
			if(shown != 0)
				fiprintf(stderr, "     Only its first %lu bytes could be read.\n",
				         shown);
			return CAT_FAILED;
		}

		if(got == 0) break;

		if(filtering)
			hidden += show(in_buf, got);
		else if(fwrite(in_buf, 1, (size_t)got, stdout) != (size_t)got)
		{
			explain("standard output", errno, filtering);
			return CAT_FAILED;
		}

		shown += (unsigned long)got;
	}

	if(!filtering) return CAT_OK;

	/* The trailer, on a line of its own: a file whose last line has no
	*  newline would otherwise have it glued to its end. */
	if(!at_margin) putchar('\n');
	at_margin = 1;

	if(size == 0 && shown == 0)
	{
		/* Not an error -- an empty file is a perfectly good file. Printing
		*  nothing at all would leave the question of whether cat ran. */
		iprintf("[%s: empty, 0 bytes]\n", name);
		return CAT_OK;
	}

	/* "x of y": a file that ends earlier than its directory entry says it
	*  should is a damaged volume -- the cluster chain and the recorded size
	*  disagree, and the chain holds the bytes. The trailer reports the
	*  disagreement rather than hiding it. */
	if(size >= 0)
		iprintf("[%s: %lu of %ld bytes shown", name, shown, size);
	else
		iprintf("[%s: %lu bytes shown", name, shown);

	if(hidden != 0) iprintf(", %lu not printable", hidden);

	iprintf("]\n");
	return CAT_OK;
}

/* One operand, by name. */
static int print_path(const char *path, int filtering)
{
	struct stat st;
	int status;
	int fd;

	fd = open(path, O_RDONLY);
	if(fd < 0)
	{
		explain(path, errno, filtering);
		return CAT_FAILED;
	}

	if(fstat(fd, &st) != 0) st.st_size = -1;

	status = print_fd(fd, path, (long)st.st_size, filtering);
	close(fd);
	return status;
}

int main(int argc, char **argv)
{
	int filtering;
	int first;
	int status;
	int i;

	/* There are no options, so anything shaped like one is a mistake.
	*  Options come before the first file, as POSIX utilities read them, and
	*  a long name may begin with a dash, so "--" ends them the way it does
	*  everywhere; "-" alone is standard input, not an option. */
	first = argc;
	for(i = 1; i < argc; i++)
	{
		if(strcmp(argv[i], "--") == 0)
		{
			first = i + 1;
			break;
		}
		if(argv[i][0] != '-' || argv[i][1] == '\0')
		{
			first = i;
			break;
		}
		fiprintf(stderr, "cat: \"%s\" looks like an option; there are none.\n",
		         argv[i]);
		usage();
		return CAT_USAGE;
	}

	filtering = isatty(1);

	if(first >= argc)
		return print_fd(0, "standard input", -1, filtering);

	status = CAT_OK;
	for(i = first; i < argc; i++)
	{
		if(strcmp(argv[i], "-") == 0)
		{
			if(print_fd(0, "standard input", -1, filtering) != CAT_OK)
				status = CAT_FAILED;
		}
		else if(print_path(argv[i], filtering) != CAT_OK)
			status = CAT_FAILED;
	}

	return status;
}
