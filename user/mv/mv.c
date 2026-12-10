/* TomatOS - mv: move or rename
*  Desc: rename(), and into a directory when the target is one.
*
*      mv FROM TO         rename FROM to TO
*      mv FROM... DIR     move each FROM into DIR, keeping its name
*
*  A rename on FAT rewrites directory entries and moves no data, so it is
*  as quick for a big file as for a small one. It never replaces a file
*  that is there already: the kernel refuses, and so this refuses, rather
*  than losing the file the target named. rm it first if that is meant.
*/
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int move(const char *from, const char *to)
{
	struct stat st;

	if (stat(to, &st) == 0 && !S_ISDIR(st.st_mode))
	{
		fiprintf(stderr, "mv: %s is already there -- mv does not replace a file.\n", to);
		return 1;
	}
	if (rename(from, to) == 0)
	{
		iprintf("mv: %s -> %s\n", from, to);
		return 0;
	}
	fiprintf(stderr, "mv: %s -> %s: %s\n", from, to, strerror(errno));
	return 1;
}

int main(int argc, char **argv)
{
	struct stat st;
	const char *base;
	char *path;
	int into;
	int status;
	int i;

	if (argc < 3 || argv[1][0] == '-')
	{
		iprintf("Syntax: mv FROM TO\n");
		iprintf("        mv FROM... DIR\n");
		iprintf("          rename FROM, or move each FROM into DIR. An existing\n");
		iprintf("          file is never replaced.\n");
		return 2;
	}

	into = (stat(argv[argc - 1], &st) == 0 && S_ISDIR(st.st_mode));
	if (!into && argc > 3)
	{
		fiprintf(stderr, "mv: %s is not a directory, so only one thing can go there.\n",
		         argv[argc - 1]);
		return 2;
	}
	if (!into) return move(argv[1], argv[2]);

	status = 0;
	for (i = 1; i < argc - 1; i++)
	{
		base = strrchr(argv[i], '/');
		base = base ? base + 1 : argv[i];
		path = malloc(strlen(argv[argc - 1]) + strlen(base) + 2);
		if (path == 0)
		{
			fiprintf(stderr, "mv: out of memory\n");
			return 1;
		}
		siprintf(path, "%s/%s", argv[argc - 1], base);
		status |= move(argv[i], path);
		free(path);
	}
	return status;
}
