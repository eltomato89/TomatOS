/* TomatOS - rmdir: remove empty directories
*  Desc: rmdir() on each name.
*
*      rmdir DIR...       remove each DIR, which has to be empty
*
*  Only empty ones, as everywhere: emptying a directory means removing
*  what is in it, one name at a time, with rm -- there is no recursion that
*  could take more than was typed.
*/
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int status;
	int i;

	if (argc < 2 || argv[1][0] == '-')
	{
		iprintf("Syntax: rmdir DIR...\n");
		iprintf("          remove each DIR; it has to be empty\n");
		return 2;
	}

	status = 0;
	for (i = 1; i < argc; i++)
	{
		if (rmdir(argv[i]) == 0)
		{
			iprintf("rmdir: removed %s\n", argv[i]);
			continue;
		}
		status = 1;
		fiprintf(stderr, "rmdir: %s: %s\n", argv[i], strerror(errno));
		if (errno == ENOTEMPTY || errno == EEXIST)
			fiprintf(stderr, "       It is not empty: \"ls %s\" shows what is in it.\n",
			         argv[i]);
		else if (errno == EBUSY)
			fiprintf(stderr, "       It is in use -- somebody's working directory, or open.\n");
	}
	return status;
}
