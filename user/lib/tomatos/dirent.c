/* TomatOS - libtomatos, directories
*  Desc: opendir(), readdir(), rewinddir(), closedir().
*
*  Reading a directory needs a descriptor for it, and the kernel has no
*  descriptors yet; until it does, opendir() fails with ENOSYS like open()
*  and the rest of these have nothing to act on. The structure behind DIR
*  is declared here, and only here, because no program may look inside it
*  (<sys/dirent.h> in user/libc-include keeps it opaque).
*/
#include <dirent.h>
#include <stdlib.h>

#include "tomatos.h"

struct __tomatos_dir
{
	int           fd;
	struct dirent entry;     /* what readdir() hands out, overwritten each call */
};

DIR *opendir(const char *path)
{
	(void)path;
	__tomatos_fail(ENOSYS);
	return 0;
}

struct dirent *readdir(DIR *dir)
{
	(void)dir;
	__tomatos_fail(EBADF);
	return 0;
}

void rewinddir(DIR *dir)
{
	(void)dir;
}

int closedir(DIR *dir)
{
	if(dir == 0) return __tomatos_fail(EBADF);
	free(dir);
	return 0;
}
