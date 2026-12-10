/* TomatOS - rm: remove files
*  Desc: The first program on this machine that destroys something.
*
*  Everything else in /BIN reads: ls walks a directory, cat prints a file,
*  fetch pulls a page down a wire. A mistake in any of them costs a screen of
*  output and the time it took. A mistake here costs the file, and there is no
*  undelete on this system -- the FAT driver marks the directory entries free
*  and releases the cluster chain, and the moment anything else is written
*  those clusters are somebody else's. So the interesting part of this
*  program is not the one system call it makes; it is what it does around it.
*
*      rm FILE...         remove each FILE
*      rm -f FILE...      the same, and a FILE that is not there is no error
*
*  Since v0.8 it is a newlib program on the POSIX calls: unlink() and stat()
*  on long names, in subdirectories, and relative to the working directory.
*
*  ------------------------------------------------------------------------
*  Why it does not ask "are you sure?"
*  ------------------------------------------------------------------------
*  A prompt was written, tried and taken out again. Three reasons, in the
*  order they mattered:
*
*    1. A prompt that appears EVERY time is a prompt nobody reads. It trains
*       the hand to answer before the eye has finished the line, and the one
*       time it matters the answer has already been given. That is not a
*       theory about users, it is what "rm -f" exists for on every system that
*       shipped the prompt: people turn it off, and then the guard is gone for
*       the dangerous cases too.
*    2. There is little here for a prompt to protect against. There are no
*       wildcards -- the shell does no globbing, so "rm *" removes a file
*       literally named "*" or nothing at all -- and no recursion. Every
*       removal is a name a human typed, in full, in the command they are
*       looking at. A prompt would ask them to confirm what they had just
*       finished typing.
*    3. The protection a prompt pretends to offer is better spent on being
*       exact BEFORE the call and honest AFTER it. Which is what this does:
*       the name is stat'ed first, so it is known to be a file and its size
*       is known; and it is stat'ed again afterwards, so "removed" is a fact
*       that was checked rather than an assumption that the call worked.
*
*  What replaces the prompt is the report. "rm: removed /DOCS/NOTE.TXT (412
*  bytes)" names what went, and the size is what makes it useful -- it is the
*  one number that says whether the file that vanished was the file that was
*  meant. Nothing else on the screen could tell the difference between the
*  right NOTE.TXT and the wrong one.
*
*  ------------------------------------------------------------------------
*  The cases, and what each of them is
*  ------------------------------------------------------------------------
*    no argument       Not a removal of nothing -- a command that was not
*                      finished. Usage, exit 2, nothing touched. (With -f,
*                      POSIX says nothing at all and exit 0, and so does this.)
*    several names     Each one is removed or refused on its own, with a line
*                      of its own, and a failure does not stop the rest. The
*                      one-name-per-run rm refused this because of what a loop
*                      would have to promise about a failure halfway down the
*                      list; the answer POSIX gives -- go on, report each,
*                      exit 1 -- is one a reader can check, because every name
*                      gets a line that says what became of it.
*    -f                No prompt to suppress, because nothing prompts; what it
*                      does here is what it does everywhere else: a name that
*                      is not there is skipped without a word.
*    -r, other options Refused, exit 2. There is no recursion: removing a
*                      directory means removing what is inside it.
*    no such file      An error, exit 1, unless -f. Not "already gone, nothing
*                      to do": the overwhelmingly likely cause of a name that
*                      is not there is a typo, and that wants saying.
*    a directory       Refused before anything is touched, with the reason.
*    it is there       Removed, reported with its size.
*/
#include <errno.h>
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
*  weighs, and nothing here prints a double. rm is a boot module, and the
*  boot image's module area pays for every byte of every module. */

/* Exit statuses, as in ls, cat and fetch: 0 means every file named is gone,
*  1 means at least one is not, 2 means the command line was wrong and
*  nothing was attempted. The distinction matters more here than anywhere
*  else -- 2 is the status that promises the disk was not touched. */
#define RM_OK      0
#define RM_FAILED  1
#define RM_USAGE   2


static void usage(void)
{
	iprintf("Syntax: rm [-f] FILE...\n");
	iprintf("          FILE   remove that file. There is no undelete.\n");
	iprintf("          -f     a FILE that is not there is no error\n");
	iprintf("        Nothing prompts, and directories are refused: there\n");
	iprintf("        is no -r.\n");
}

/* The sentence is the C library's, from errno, and goes to stderr; stdout is
*  flushed first, so that a message never overtakes the report of a file
*  removed before it.
*
*  ENODEV gets a second sentence. It is what the kernel answers for any path
*  while nothing is mounted, and booting without a disk is a NORMAL state on
*  this machine, so "No such device" alone would read like a fault. */
static void explain(const char *path, int err)
{
	fflush(stdout);
	fiprintf(stderr, "rm: %s: %s\n", path, strerror(err));

	switch(err)
	{
		case ENODEV:
			fiprintf(stderr, "    No filesystem is mounted. Either no disk was found or\n");
			fiprintf(stderr, "    nothing on it could be read -- booting without a disk is\n");
			fiprintf(stderr, "    a normal case here, not a fault. \"df\" shows what the\n");
			fiprintf(stderr, "    drivers did find.\n");
			break;

		case EBUSY:
			/* The FAT driver will not take away a file that is open -- its
			*  clusters would be handed out again under a reader's feet. */
			fiprintf(stderr, "    A program has it open. Nothing was removed.\n");
			break;

		case ENOSYS:
			/* The program is a file on a disk, and the kernel booting it
			*  may be older than the calls compiled into it. Worth naming,
			*  because everything else about the machine looks healthy. */
			fiprintf(stderr, "    This kernel has no such system call: the program on\n");
			fiprintf(stderr, "    disk is newer than the kernel running it -- rebuild\n");
			fiprintf(stderr, "    and copy both.\n");
			break;
	}
}

/* Removes one name. Returns RM_OK when it is gone (or, with -f, was never
*  there), RM_FAILED when it is still there; the reason has been printed. */
static int remove_one(const char *path, int force)
{
	struct stat st;
	struct stat after;

	/* Asked first, and it does two jobs. It establishes that the name is a
	*  FILE, so a directory or a typo is reported before anything is
	*  destroyed rather than as a code coming back out of the removal. And
	*  it takes the size, which is the only detail the report afterwards can
	*  offer that would let a reader notice they removed the wrong NOTE.TXT.
	*  Neither is possible after the fact: once the entry is gone there is
	*  nothing left to ask. */
	if(stat(path, &st) != 0)
	{
		int err = errno;

		if(force && err == ENOENT) return RM_OK;

		explain(path, err);
		if(err == ENOENT)
			fiprintf(stderr, "    Nothing was removed. \"ls\" lists what there is.\n");
		return RM_FAILED;
	}

	if(S_ISDIR(st.st_mode))
	{
		fflush(stdout);
		fiprintf(stderr, "rm: %s is a directory, not a file.\n", path);
		fiprintf(stderr, "    rm removes files. Removing a directory means removing\n");
		fiprintf(stderr, "    everything inside it, which is a recursion this program\n");
		fiprintf(stderr, "    does not have.\n");
		return RM_FAILED;
	}

	if(unlink(path) != 0)
	{
		/* The file was there a moment ago and is still there now. Whatever
		*  the code says, the state of the disk is the news. */
		explain(path, errno);
		fiprintf(stderr, "    %s was NOT removed.\n", path);
		return RM_FAILED;
	}

	/* "A program that says removed is not a program that removed." The call
	*  returned 0, which is the kernel's account of what it did; this is the
	*  filesystem's. It costs one directory walk and it is the difference
	*  between reporting a return value and reporting a fact.
	*
	*  A file that survives its own successful removal means the directory
	*  entry and the disk disagree, which is worth an alarm rather than a
	*  shrug: everything written to this volume afterwards is at risk. */
	if(stat(path, &after) == 0)
	{
		fflush(stdout);
		fiprintf(stderr, "rm: %s IS STILL THERE (%ld bytes) after the kernel reported\n",
		         path, (long)after.st_size);
		fiprintf(stderr, "    it removed. Something is wrong with this volume -- do not\n");
		fiprintf(stderr, "    write to it until you know what.\n");
		return RM_FAILED;
	}

	iprintf("rm: removed %s (%ld bytes)\n", path, (long)st.st_size);
	return RM_OK;
}

int main(int argc, char **argv)
{
	int force;
	int first;
	int status;
	int i;

	/* Options first, the way POSIX utilities read them: up to the first
	*  operand, or to "--", which lets a long name that begins with a dash
	*  be removed with "rm -- -x". -f is the one option; anything else is
	*  refused before anything is touched, -r with the reason. */
	force = 0;
	first = argc;
	for(i = 1; i < argc; i++)
	{
		const char *a = argv[i];

		if(strcmp(a, "--") == 0)
		{
			first = i + 1;
			break;
		}
		if(a[0] != '-' || a[1] == '\0')
		{
			first = i;
			break;
		}
		if(strcmp(a, "-f") == 0)
		{
			force = 1;
			continue;
		}

		if(strcmp(a, "-r") == 0 || strcmp(a, "-R") == 0)
			fiprintf(stderr, "rm: there is no %s: directories are refused, not recursed into.\n",
			         a);
		else
			fiprintf(stderr, "rm: \"%s\" is not an option rm has.\n", a);
		usage();
		return RM_USAGE;
	}

	if(first >= argc)
	{
		if(force) return RM_OK;

		fiprintf(stderr, "rm: no file given.\n");
		usage();
		return RM_USAGE;
	}

	status = RM_OK;
	for(i = first; i < argc; i++)
	{
		if(remove_one(argv[i], force) != RM_OK) status = RM_FAILED;
	}

	return status;
}
