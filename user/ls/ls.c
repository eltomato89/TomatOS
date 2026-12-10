/* TomatOS - ls: list a directory
*  Desc: The shell's "ls", moved out of the kernel and into a ring 3 program,
*        and since v0.8 a newlib program on the POSIX calls.
*
*  This used to be listdir()/fs_list() in src/kernel/main.c, where it ran in the
*  shell's own task with the whole kernel in reach. Then it was a ring 3
*  program on four legacy system calls, which saw 8.3 names only, resolved
*  every path from the root, and could not keep a list. Now it has what a
*  listing program elsewhere has: opendir() and readdir() with long names,
*  stat(), a working directory to resolve a relative path against, and a
*  heap.
*
*      ls                  the working directory
*      ls PATH...          each PATH: a directory is listed, a file is shown
*                          as one row of its own
*
*  ------------------------------------------------------------------------
*  Why the listing is sorted now, and what bounds it
*  ------------------------------------------------------------------------
*  The old ls streamed: one entry fetched, printed and forgotten before the
*  next. It had to. There was no heap, so anything held had to fit a buffer
*  fixed at compile time, and any such buffer is a cap that a bigger
*  directory would quietly exceed. And sorting without holding the entries
*  would have cost one walk of the directory per line printed, on a call
*  that re-read the directory from its first sector for every single index.
*
*  Both reasons are gone. readdir() reads through an open directory, many
*  records per system call, so one pass costs one walk. And malloc() grows
*  with the program's break, so the list is as long as the directory is.
*  So this ls does what ls does everywhere: it reads the whole directory,
*  then prints it in order of name. The order ignores case, because FAT
*  does -- "readme.txt" and "README.TXT" are one name there, and a listing
*  that sorted every capital letter before every small one would separate
*  names the filesystem considers the same.
*
*  LS_MAX_ENTRIES below is NOT a capacity. A FAT directory holds at most
*  65536 slots of 32 bytes, and every name takes at least one of them, so
*  more names than that cannot come out of a healthy directory. They can
*  come out of one whose cluster chain loops back on itself, which would
*  otherwise grow the list until memory ran out. Reaching the bound is
*  reported as a failure with a non-zero exit status, never passed off as
*  the end of the listing.
*/
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------------
*  iprintf and fiprintf, not printf and fprintf
*  ------------------------------------------------------------------------
*  newlib's integer-only printf, which takes everything printf does except
*  %e, %f and %g. The full one carries the floating point formatter and its
*  big-number arithmetic: about 22 KB, half of what a program this size
*  weighs, and nothing here prints a double. ls is a boot module, and the
*  boot image's module area pays for every byte of every module. */

/* The size column holds ten digits, which is every value a 32-bit off_t can
*  take; the name goes last, so a long name never pushes a column out of
*  line. */
#define LS_SIZE_WIDTH    10

/* The guard against a looping directory -- see the header comment. */
#define LS_MAX_ENTRIES   65536

/* Exit statuses. main()'s return value becomes the status the kernel records
*  for the task, so it is the only thing a caller that did not read the screen
*  can go on: 0 means every listing is complete, 1 means one is not, and 2
*  means the command line was wrong and nothing was attempted. */
#define LS_OK            0
#define LS_FAILED        1
#define LS_USAGE         2

/* One row of a listing. The name is a copy: readdir() hands out one struct
*  that the next call overwrites. */
typedef struct
{
	char *name;
	off_t size;
	int   is_dir;
	int   size_known;
} ls_entry;


/* Says how to call this. Printed for anything that looks like an option,
*  because there are none. */
static void usage(void)
{
	iprintf("Syntax: ls [PATH...]\n");
	iprintf("          no argument   list the working directory\n");
	iprintf("          PATH          list that directory, or show that file;\n");
	iprintf("                        a PATH without a leading / starts at\n");
	iprintf("                        the working directory\n");
}

/* Every error this program reports goes through here, so that "ls: /NOPE:
*  ..." reads the same whichever call produced it. The sentence is the C
*  library's, from errno, and goes to stderr; stdout is flushed first, so a
*  message never overtakes the rows printed before it.
*
*  ENODEV gets a second sentence. It is what the kernel answers for any path
*  while nothing is mounted, and booting without a disk is a NORMAL state on
*  this machine -- "make run" does exactly that -- so "No such device" alone
*  would read like a fault in a perfectly healthy system. */
static void explain(const char *path, int err)
{
	fflush(stdout);
	fiprintf(stderr, "ls: %s: %s\n", path, strerror(err));

	if(err == ENODEV)
	{
		fiprintf(stderr, "    No filesystem is mounted. Either no disk was found or\n");
		fiprintf(stderr, "    nothing on it could be read -- booting without a disk is\n");
		fiprintf(stderr, "    a normal case here, not a fault. \"df\" shows what the\n");
		fiprintf(stderr, "    drivers did find.\n");
	}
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

/* Names in the order a reader looks for them, capitals or not. */
static int by_name(const void *a, const void *b)
{
	const ls_entry *x = a;
	const ls_entry *y = b;

	return strcasecmp(x->name, y->name);
}

/* One row. A directory has no size of its own on FAT -- the kernel says 0
*  for one -- and a zero in the size column would read as an empty file, so
*  it gets a dash: "this column does not apply". The slash behind its name
*  is what marks it, as "ls -F" does elsewhere. A size that could not be
*  found out is a question mark, and the reason has gone to stderr. */
static void print_row(const char *name, int is_dir, int size_known, off_t size)
{
	if(is_dir)
		iprintf("  %*s  %s/\n", LS_SIZE_WIDTH, "-", name);
	else if(!size_known)
		iprintf("  %*s  %s\n", LS_SIZE_WIDTH, "?", name);
	else
		iprintf("  %*ld  %s\n", LS_SIZE_WIDTH, (long)size, name);
}

/* Reads the directory at path into a sorted array. *count is how many
*  entries there are. Returns the array (0 for an empty directory is fine,
*  with *count 0) and LS_OK, or LS_FAILED with the reason printed -- in which
*  case whatever was read is still handed back, so that the caller can show
*  it as the partial listing it is. */
static int read_dir(const char *path, ls_entry **out, int *count)
{
	char full[PATH_MAX];
	struct dirent *ent;
	struct stat st;
	ls_entry *list;
	ls_entry *bigger;
	DIR *dir;
	int cap;
	int n;
	int status;

	*out = 0;
	*count = 0;

	dir = opendir(path);
	if(dir == 0)
	{
		explain(path, errno);
		return LS_FAILED;
	}

	list = 0;
	cap = 0;
	n = 0;
	status = LS_OK;

	for(;;)
	{
		/* readdir() answers 0 both at the end and on an error, and says
		*  which by errno -- the distinction POSIX makes. */
		errno = 0;
		ent = readdir(dir);
		if(ent == 0)
		{
			if(errno != 0)
			{
				explain(path, errno);
				status = LS_FAILED;
			}
			break;
		}

		if(n == LS_MAX_ENTRIES)
		{
			fflush(stdout);
			fiprintf(stderr, "ls: %s: more than %d names -- a FAT directory\n",
			         path, LS_MAX_ENTRIES);
			fiprintf(stderr, "    cannot hold that many, so this one is damaged.\n");
			status = LS_FAILED;
			break;
		}

		if(n == cap)
		{
			cap = cap ? cap * 2 : 32;
			bigger = realloc(list, (size_t)cap * sizeof(*list));
			if(bigger == 0)
			{
				explain(path, ENOMEM);
				status = LS_FAILED;
				break;
			}
			list = bigger;
		}

		list[n].name = strdup(ent->d_name);
		if(list[n].name == 0)
		{
			explain(path, ENOMEM);
			status = LS_FAILED;
			break;
		}
		list[n].is_dir = (ent->d_type == DT_DIR);
		list[n].size = 0;
		list[n].size_known = 0;

		/* readdir() says what a name is but not how big: the size is in
		*  the directory entry, and only stat() reports it. A directory
		*  needs no size, so it is spared the call. */
		if(!list[n].is_dir)
		{
			if(!join(full, sizeof(full), path, ent->d_name))
			{
				explain(ent->d_name, ENAMETOOLONG);
				status = LS_FAILED;
			}
			else if(stat(full, &st) != 0)
			{
				explain(full, errno);
				status = LS_FAILED;
			}
			else
			{
				list[n].is_dir = S_ISDIR(st.st_mode);
				list[n].size = st.st_size;
				list[n].size_known = 1;
			}
		}

		n++;
	}

	closedir(dir);

	if(n > 1) qsort(list, (size_t)n, sizeof(*list), by_name);

	*out = list;
	*count = n;
	return status;
}

/* Lists one directory: a header, the rows, and the totals. The header names
*  the path the way it was asked for, or for the working directory the
*  absolute path getcwd() has for it. */
static int list_dir(const char *path, const char *shown)
{
	ls_entry *list;
	unsigned long long bytes;
	int status;
	int files;
	int dirs;
	int count;
	int i;

	status = read_dir(path, &list, &count);

	/* Not even the first entry: the reason has been printed, and a header
	*  over nothing would only make it look like an empty directory. */
	if(count == 0 && status != LS_OK)
	{
		free(list);
		return status;
	}

	iprintf("Directory of %s\n", shown);

	if(count == 0 && status == LS_OK)
	{
		/* Nothing in it, which is a perfectly good directory. FAT's "."
		*  and ".." are not entries readdir() reports, so a new
		*  subdirectory looks exactly like this. */
		iprintf("  (empty)\n");
		return LS_OK;
	}

	iprintf("  %*s  %s\n", LS_SIZE_WIDTH, "Size", "Name");

	bytes = 0;
	files = 0;
	dirs = 0;

	for(i = 0; i < count; i++)
	{
		print_row(list[i].name, list[i].is_dir, list[i].size_known,
		          list[i].size);

		if(list[i].is_dir)
			dirs++;
		else
		{
			files++;
			bytes += (unsigned long long)list[i].size;
		}

		free(list[i].name);
	}
	free(list);

	iprintf("  %d %s (%d %s, %d %s), %llu bytes\n",
	        count, count == 1 ? "entry" : "entries",
	        files, files == 1 ? "file" : "files",
	        dirs, dirs == 1 ? "directory" : "directories", bytes);

	if(status != LS_OK)
	{
		/* Said in as many words, because a truncated listing that looks
		*  complete is the worst thing this program could hand anybody. */
		iprintf("  THIS LISTING IS INCOMPLETE -- see the message above.\n");
	}

	return status;
}

/* One operand: a directory is listed, a file is one row with the name as it
*  was given -- what ls does with a file elsewhere, where "ls NAME" is also
*  the quickest way to ask whether NAME is there and how big it is. */
static int list_path(const char *path)
{
	struct stat st;

	if(stat(path, &st) != 0)
	{
		explain(path, errno);
		return LS_FAILED;
	}

	if(S_ISDIR(st.st_mode)) return list_dir(path, path);

	print_row(path, 0, 1, st.st_size);
	return LS_OK;
}

int main(int argc, char **argv)
{
	char cwd[PATH_MAX];
	int first;
	int status;
	int i;

	/* There are no options, so anything that looks like one is a mistake
	*  rather than a path. Options come before the first path, as POSIX
	*  utilities read them, and a long name may begin with a dash on FAT, so
	*  "--" ends them the way it does everywhere: "ls -- -x" lists "-x". */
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
		fiprintf(stderr, "ls: \"%s\" looks like an option; there are none.\n",
		         argv[i]);
		usage();
		return LS_USAGE;
	}

	if(first >= argc)
	{
		/* The working directory, which a program the shell starts has at
		*  "/". Asked for by name rather than as ".", so that the header
		*  and every message say where that is; if getcwd() cannot answer,
		*  "." is still the truth. */
		if(getcwd(cwd, sizeof(cwd)) == 0) strcpy(cwd, ".");
		return list_dir(cwd, cwd);
	}

	status = LS_OK;
	for(i = first; i < argc; i++)
	{
		/* A blank line between listings, as ls does elsewhere, so that the
		*  totals of one are not read as the header of the next. */
		if(i > first) iprintf("\n");

		if(list_path(argv[i]) != LS_OK) status = LS_FAILED;
	}

	return status;
}
