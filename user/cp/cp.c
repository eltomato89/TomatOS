/* TomatOS - cp: copy files
*  Desc: read() on one side, write() on the other, and a buffer between them
*        that is nowhere near as large as the files it moves.
*
*      cp SOURCE DEST            copy SOURCE to the new file DEST
*      cp SOURCE... DIRECTORY    copy each SOURCE into DIRECTORY, under its
*                                own name
*
*  Since v0.8 it is a newlib program on the POSIX calls, so both sides take
*  long names, subdirectories and paths relative to the working directory,
*  and each file is opened once and moved through a descriptor.
*
*  ------------------------------------------------------------------------
*  Why the file is never held
*  ------------------------------------------------------------------------
*  A file is as large as the disk, and a copy that streams works for all of
*  them: CP_CHUNK bytes are read, written, and the buffer is used again. A
*  one megabyte file costs exactly the same four kilobytes of .bss as an
*  empty one.
*
*  A short read() is NORMAL -- the driver may stop at a cluster boundary, and
*  the last chunk of a file is short almost by definition. A short write() is
*  allowed too and means only "ask again for the rest"; a full volume is
*  ENOSPC. write_all() below is the one place that knows the difference.
*
*  ------------------------------------------------------------------------
*  The destination, which is where all the judgement is
*  ------------------------------------------------------------------------
*  AN EXISTING DESTINATION IS REFUSED, which is where this cp parts from the
*  POSIX one on purpose. "cp A B" is a request to have a copy of A; it is not
*  a request to lose B, and a mistyped destination is the ordinary way that
*  happens. The reader who did mean it says so with "rm B", which is a
*  command with its own name and its own report. The guard that counts is
*  O_CREAT | O_EXCL on the open: the kernel creates the file only if the name
*  is free, in one step, so nothing can slip in between a check and the
*  create.
*
*  THAT IS ALSO WHAT CATCHES A COPY ONTO ITSELF. Before the open, both names
*  are stat'ed and compared by inode -- on FAT, where the file's directory
*  entry sits -- so "cp a.txt ./A.TXT" and "cp /x/../a.txt a.txt" are told
*  they name one file, however differently they spell it. But that is the
*  message, not the guard: if the destination IS the source, then the
*  destination exists, and O_EXCL refuses it. A "cp A A" that got through
*  would read the file while truncating it.
*
*  A PARTIAL COPY IS REMOVED WHEN THE FAILURE IS ON THE DESTINATION SIDE, and
*  KEPT WHEN IT IS ON THE SOURCE SIDE. The two halves of that rule come from
*  the same question -- is the fragment worth anything? -- and get opposite
*  answers:
*
*    - The volume filled up, or a write failed. The source is sitting there
*      intact, so the fragment holds not one byte that cannot be had again,
*      and it is occupying room on a volume that has just proved it has none.
*      It goes, and the message says so.
*    - The source could not be read to the end -- a bad sector, or a file
*      whose directory entry claims more bytes than its cluster chain holds.
*      Now the fragment is the only readable part of something that may never
*      be readable again, and deleting it would be destroying a rescue. It
*      stays, and the message says exactly how much of it is real.
*
*  Note that fetch -o keeps ITS partial file for the second reason, not the
*  first: bytes that came off a network cannot be read again without another
*  transfer. The rule is the same rule; the sources differ.
*
*  Several sources are copied one after the other, and a failure stops only
*  its own copy: the next is attempted, every one gets a line saying what
*  became of it, and the exit status says whether all of them made it.
*
*  ------------------------------------------------------------------------
*  What is not copied
*  ------------------------------------------------------------------------
*  The bytes, and nothing else. FAT carries a timestamp and an attribute byte
*  per entry; the copy is a new file with the current time on it, which is
*  the truth about when it was made, and "cp" here is not "cp -p" pretending
*  to be it. Directories are not copied at all: there is no -r.
*/
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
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
*  weighs, and nothing here prints a double. cp is a boot module, and the
*  boot image's module area pays for every byte of every module. */

/* How much moves at a time. The number of CALLS, not the number of bytes,
*  is what a large file pays for, and four kilobytes is the page the kernel
*  copies through anyway. */
#define CP_CHUNK   4096

/* Exit statuses, as in ls, cat, fetch and rm: 0 means every destination
*  holds a complete copy, 1 means one does not, 2 means the command line was
*  wrong and nothing was attempted. */
#define CP_OK      0
#define CP_FAILED  1
#define CP_USAGE   2

/* At file scope, i.e. in .bss: it costs nothing in the file on disk -- the
*  loader zeroes the difference between p_filesz and p_memsz -- and only this
*  task ever reaches it. */
static char cp_buf[CP_CHUNK];


/* --- Saying what went wrong ---------------------------------------------- */

static void usage(void)
{
	iprintf("Syntax: cp SOURCE DEST\n");
	iprintf("        cp SOURCE... DIRECTORY\n");
	iprintf("          SOURCE      the file to copy\n");
	iprintf("          DEST        the name to copy it to; it must not exist\n");
	iprintf("          DIRECTORY   copy each SOURCE into it, under its own name\n");
	iprintf("        An existing DEST is refused rather than overwritten --\n");
	iprintf("        \"rm DEST\" first if that is what was meant.\n");
}

/* The sentence is the C library's, from errno, and goes to stderr; stdout is
*  flushed first, so that a message never overtakes the report of a copy
*  made before it. "path" names the file the call was about, so a message
*  reads the same whichever side of the copy produced it.
*
*  A few codes get a second sentence, for what the first cannot say on this
*  machine. */
static void explain(const char *path, int err)
{
	fflush(stdout);
	fiprintf(stderr, "cp: %s: %s\n", path, strerror(err));

	switch(err)
	{
		case ENODEV:
			/* What the kernel answers for any path while nothing is
			*  mounted -- and booting without a disk is a NORMAL state on
			*  this machine, not a fault. */
			fiprintf(stderr, "    No filesystem is mounted. Either no disk was found or\n");
			fiprintf(stderr, "    nothing on it could be read -- booting without a disk is\n");
			fiprintf(stderr, "    a normal case here, not a fault. \"df\" shows what the\n");
			fiprintf(stderr, "    drivers did find.\n");
			break;

		case ENOSPC:
			fiprintf(stderr, "    \"df\" shows how much room is left.\n");
			break;

		case EEXIST:
			fiprintf(stderr, "    cp will not overwrite it -- \"rm %s\" first, or\n",
			         path);
			fiprintf(stderr, "    copy to another name.\n");
			break;

		case ENOSYS:
			/* The program is a file on a disk, and the kernel booting it
			*  may be older than the calls compiled into it. */
			fiprintf(stderr, "    This kernel has no such system call: the program on\n");
			fiprintf(stderr, "    disk is newer than the kernel running it -- rebuild\n");
			fiprintf(stderr, "    and copy both.\n");
			break;
	}
}

/* One statement about a directory, true whichever side of the copy ran into
*  it. */
static void say_directory(const char *path)
{
	fflush(stdout);
	fiprintf(stderr, "cp: %s is a directory, not a file.\n", path);
	fiprintf(stderr, "    cp copies files -- it will not read a directory and it\n");
	fiprintf(stderr, "    will not write over one. Copying what is inside a\n");
	fiprintf(stderr, "    directory is a recursion this program does not have.\n");
}


/* --- Names --------------------------------------------------------------- */

/* The last component of path, the name a copy into a directory gets:
*  "/docs/a.txt" gives "a.txt", "a.txt/" gives "a.txt" too. Stored in out.
*  Returns 1, or 0 for a path that has no last component -- "/", which is a
*  directory -- or -1 for one too long for out. */
static int last_name(const char *path, char *out, size_t size)
{
	const char *end = path + strlen(path);
	const char *start;
	size_t len;

	while(end > path && end[-1] == '/') end--;
	start = end;
	while(start > path && start[-1] != '/') start--;

	len = (size_t)(end - start);
	if(len == 0) return 0;
	if(len + 1 > size) return -1;

	memcpy(out, start, len);
	out[len] = '\0';
	return 1;
}

/* dir + "/" + name into out, without doubling the slash after "/" itself.
*  Returns 0 when it does not fit. By hand rather than with snprintf(),
*  which is the floating point printf again (see above). */
static int join(char *out, size_t size, const char *dir, const char *name)
{
	size_t dl = strlen(dir);
	size_t nl = strlen(name);
	size_t sep = (dl > 0 && dir[dl - 1] == '/') ? 0 : 1;

	if(dl + sep + nl + 1 > size) return 0;

	memcpy(out, dir, dl);
	if(sep) out[dl] = '/';
	memcpy(out + dl + sep, name, nl + 1);
	return 1;
}


/* --- Moving the bytes ---------------------------------------------------- */

/* Writes the first "len" bytes of cp_buf to fd, advancing *copied by every
*  byte the filesystem actually took.
*
*  write() may take less than it was offered, and that is not an error: it
*  means "ask again for the rest". So this asks again, and only -1 is a
*  failure -- ENOSPC for a full volume. Getting that distinction the wrong
*  way round is the whole reason this function exists: treating a short
*  count as failure would abandon a copy that was going perfectly well, and
*  treating it as success would report bytes as copied that are not on the
*  disk. A return of 0 for a non-empty request is not something POSIX lets
*  write() answer; it is taken as the volume refusing more, rather than
*  asked again forever.
*
*  Returns 0 when everything was written, -1 when it was not; in the second
*  case the reason has already been printed. */
static int write_all(int fd, const char *dst, int len, unsigned long *copied)
{
	int done;
	int n;

	done = 0;

	while(done < len)
	{
		n = (int)write(fd, cp_buf + done, (size_t)(len - done));

		if(n < 0)
		{
			int err = errno;

			fflush(stdout);
			fiprintf(stderr, "cp: writing %s failed after %lu bytes:\n", dst,
			         *copied);
			explain(dst, err);
			return -1;
		}

		if(n == 0)
		{
			/* Said with the number, because "the disk is full" and "the
			*  disk is full and the copy stops at byte 8192" are different
			*  pieces of news and only the second one can be acted on. */
			fflush(stdout);
			fiprintf(stderr, "cp: %s: the volume took nothing more after %lu bytes.\n",
			         dst, *copied);
			return -1;
		}

		*copied += (unsigned long)n;
		done += n;
	}

	return 0;
}

/* Removes a destination that was created and could not be filled. Only called
*  for a failure on the destination side -- see the header for why a source
*  side failure keeps its fragment instead. */
static void discard(const char *src, const char *dst, unsigned long copied)
{
	int err;

	if(unlink(dst) == 0)
	{
		fiprintf(stderr, "    %s has been removed again, so the copy left nothing\n",
		         dst);
		fiprintf(stderr, "    behind and %s is untouched.\n", src);
		return;
	}

	err = errno;
	fiprintf(stderr, "    %s could NOT be removed again and holds an incomplete\n", dst);
	fiprintf(stderr, "    copy of %lu bytes:\n", copied);
	explain(dst, err);
}

/* Copies the file src to the new file dst. Returns CP_OK or CP_FAILED; every
*  failure has been explained by the time it returns. */
static int copy_one(const char *src, const char *dst)
{
	struct stat s_st;
	struct stat d_st;
	unsigned long copied;
	int failed;
	int got;
	int in;
	int out;

	/* The source is asked for first: it is the one call that establishes
	*  the source exists and is a file, so a mistyped name is reported
	*  before a destination has been created for it. Its size is also what
	*  the copy is checked against at the end. */
	if(stat(src, &s_st) != 0)
	{
		explain(src, errno);
		return CP_FAILED;
	}
	if(S_ISDIR(s_st.st_mode))
	{
		say_directory(src);
		return CP_FAILED;
	}

	/* The destination must not exist. O_EXCL below is the guard that
	*  counts; this check is here for the better message -- the same file,
	*  a directory, or a file with a size, which is the number that tells a
	*  reader whether the file they are about to be refused is one they had
	*  forgotten about. */
	if(stat(dst, &d_st) == 0)
	{
		fflush(stdout);
		/* st_ino is 16 bits here and only a hint (see __tomatos_ino() in
		*  libtomatos), so the size and the time have to agree as well
		*  before two names are called one file. */
		if(d_st.st_dev == s_st.st_dev && d_st.st_ino == s_st.st_ino &&
		   d_st.st_size == s_st.st_size && d_st.st_mtime == s_st.st_mtime)
		{
			fiprintf(stderr, "cp: %s and %s are the same file.\n", src, dst);
			fiprintf(stderr, "    Nothing was copied and nothing was touched.\n");
		}
		else if(S_ISDIR(d_st.st_mode))
			say_directory(dst);
		else
		{
			fiprintf(stderr, "cp: %s is already there (%ld bytes).\n", dst,
			         (long)d_st.st_size);
			fiprintf(stderr, "    cp will not overwrite it: \"cp %s %s\" is a request\n",
			         src, dst);
			fiprintf(stderr, "    for a copy of %s, not a request to lose %s.\n",
			         src, dst);
			fiprintf(stderr, "    Remove it with \"rm %s\" if that is what was meant.\n",
			         dst);
		}
		return CP_FAILED;
	}
	if(errno != ENOENT)
	{
		explain(dst, errno);
		return CP_FAILED;
	}

	in = open(src, O_RDONLY);
	if(in < 0)
	{
		explain(src, errno);
		return CP_FAILED;
	}

	out = open(dst, O_WRONLY | O_CREAT | O_EXCL, 0644);
	if(out < 0)
	{
		explain(dst, errno);
		close(in);
		return CP_FAILED;
	}

	copied = 0;
	failed = 0;

	for(;;)
	{
		got = (int)read(in, cp_buf, sizeof(cp_buf));

		if(got < 0)
		{
			int err = errno;

			/* Source side: the fragment stays. See the header. */
			fflush(stdout);
			fiprintf(stderr, "cp: reading %s failed after %lu bytes:\n", src,
			         copied);
			explain(src, err);
			failed = 1;
			break;
		}

		if(got == 0) break;

		if(write_all(out, dst, got, &copied) != 0)
		{
			/* Destination side: the fragment is worth nothing -- the source
			*  is intact -- and it may be sitting on a volume that has just
			*  run out of room. It goes. */
			close(out);
			close(in);
			discard(src, dst, copied);
			return CP_FAILED;
		}
	}

	close(in);

	/* close() is where a file system may report what it could not write
	*  back, so it is a destination-side failure like any other. */
	if(close(out) != 0)
	{
		explain(dst, errno);
		discard(src, dst, copied);
		return CP_FAILED;
	}

	if(failed)
	{
		fiprintf(stderr, "    %s holds the first %lu bytes of %s and is INCOMPLETE.\n",
		         dst, copied, src);
		fiprintf(stderr, "    It is kept: the source is what failed, so this may be the\n");
		fiprintf(stderr, "    only readable part of it left.\n");
		return CP_FAILED;
	}

	/* "A program that says written is not a program that wrote." The loop
	*  reports what the calls returned; this is what the filesystem says is
	*  there afterwards. A destination whose size disagrees with the bytes
	*  that were written means the volume is not doing what it said, which
	*  is worth an alarm rather than a cheerful summary. */
	if(stat(dst, &d_st) != 0)
	{
		int err = errno;

		fflush(stdout);
		fiprintf(stderr, "cp: %s cannot be found after copying %lu bytes into it:\n",
		         dst, copied);
		explain(dst, err);
		return CP_FAILED;
	}

	if((unsigned long)d_st.st_size != copied)
	{
		fflush(stdout);
		fiprintf(stderr, "cp: %s is %ld bytes after %lu were written to it. Something\n",
		         dst, (long)d_st.st_size, copied);
		fiprintf(stderr, "    is wrong with this volume -- do not trust the copy.\n");
		return CP_FAILED;
	}

	/* The source ended earlier than its directory entry said it would. On a
	*  damaged volume the cluster chain and the recorded size need not
	*  agree, and the chain is the one holding the bytes -- so what has been
	*  copied is everything there was to copy, and the reader is told. */
	if(copied < (unsigned long)s_st.st_size)
	{
		fflush(stdout);
		fiprintf(stderr, "cp: %s says it is %ld bytes but only %lu could be read.\n",
		         src, (long)s_st.st_size, copied);
		fiprintf(stderr, "    %s holds every byte that was there, which is less than\n",
		         dst);
		fiprintf(stderr, "    the source claims to hold. The volume is damaged.\n");
		return CP_FAILED;
	}

	iprintf("cp: copied %lu bytes from %s to %s\n", copied, src, dst);

	if(copied == 0)
		iprintf("    (%s is empty; %s is an empty file too.)\n", src, dst);

	return CP_OK;
}

int main(int argc, char **argv)
{
	char name[NAME_MAX + 1];
	char target[PATH_MAX];
	struct stat st;
	const char *dir;
	int into_dir;
	int first;
	int count;
	int status;
	int i;

	/* There are no options, so anything shaped like one is a mistake, and
	*  it is asked BEFORE anything is counted: "cp -r A B" is somebody
	*  reaching for an option, and "one source and one destination, 3 were
	*  given" would be counting a flag as a file name and answering a
	*  question nobody asked. A long name may begin with a dash, though, so
	*  "--" ends the options the way it does everywhere. */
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
		fiprintf(stderr, "cp: \"%s\" looks like an option; there are none.\n",
		         argv[i]);
		usage();
		return CP_USAGE;
	}

	count = argc - first;
	if(count < 2)
	{
		if(count < 1) fiprintf(stderr, "cp: no files given.\n");
		else          fiprintf(stderr, "cp: no destination given.\n");
		usage();
		return CP_USAGE;
	}

	/* The last operand decides the form: an existing directory takes the
	*  sources under their own names, anything else is the one destination
	*  of one source. With more than one source it has to be a directory --
	*  copying three files to one name could only keep the last. */
	dir = argv[argc - 1];
	into_dir = (stat(dir, &st) == 0 && S_ISDIR(st.st_mode));

	if(!into_dir && count > 2)
	{
		fiprintf(stderr, "cp: %s is not a directory, and %d files cannot all be\n",
		         dir, count - 1);
		fiprintf(stderr, "    copied to one name.\n");
		usage();
		return CP_USAGE;
	}

	if(!into_dir) return copy_one(argv[first], dir);

	status = CP_OK;
	for(i = first; i < argc - 1; i++)
	{
		switch(last_name(argv[i], name, sizeof(name)))
		{
			case 0:
				say_directory(argv[i]);
				status = CP_FAILED;
				continue;

			case -1:
				explain(argv[i], ENAMETOOLONG);
				status = CP_FAILED;
				continue;
		}

		if(!join(target, sizeof(target), dir, name))
		{
			explain(argv[i], ENAMETOOLONG);
			status = CP_FAILED;
			continue;
		}

		if(copy_one(argv[i], target) != CP_OK) status = CP_FAILED;
	}

	return status;
}
