/* TomatOS - mkdir: make directories
*  Desc: mkdir() on each name, relative to the working directory.
*
*      mkdir DIR...       make each DIR; its parent has to be there
*
*  There is no -p: a missing parent is reported, so a typo in the middle of
*  a path does not quietly become a tree of directories nobody wanted.
*/
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
	int status;
	int i;

	if (argc < 2 || argv[1][0] == '-')
	{
		iprintf("Syntax: mkdir DIR...\n");
		iprintf("          make each DIR; its parent has to exist already\n");
		return 2;
	}

	status = 0;
	for (i = 1; i < argc; i++)
	{
		if (mkdir(argv[i], 0777) == 0)
		{
			iprintf("mkdir: made %s\n", argv[i]);
			continue;
		}
		status = 1;
		fiprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
		if (errno == ENOENT)
			fiprintf(stderr, "       The directory it would go into is not there.\n");
	}
	return status;
}
