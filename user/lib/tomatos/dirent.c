/* TomatOS - libtomatos, directories
*  Desc: opendir(), readdir() and the rest of <dirent.h>, on getdents().
*
*  The kernel hands out a directory as a descriptor and its entries as
*  packed records (tos_dirent: an 8-byte header and the name), as many as
*  fit into the buffer it is given, the way Linux's getdents does. Reading
*  them one at a time is the library's job: a DIR holds the descriptor, a
*  buffer of records and the position in it, and readdir() unpacks the next
*  record into the struct dirent <sys/dirent.h> describes -- a copy, so the
*  kernel's layout and the program's can change independently.
*
*  The structure behind DIR is declared here and only here: no program may
*  look inside it (user/libc-include/sys/dirent.h keeps it opaque).
*/
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tomatos.h"

/* Enough for a few dozen typical entries per call, and for the longest
*  possible one (8 + 255 + 1, rounded to 4) many times over. */
#define DIR_BUF 2048

struct __tomatos_dir
{
	int           fd;
	uint32_t      len;          /* valid bytes in buf                      */
	uint32_t      pos;          /* the next record                         */
	struct dirent entry;        /* what readdir() hands out, overwritten   */
	unsigned char buf[DIR_BUF] __attribute__((aligned(4)));
};

DIR *fdopendir(int fd)
{
	DIR *dir;
	struct stat st;

	if(fstat(fd, &st) != 0) return 0;
	if(!S_ISDIR(st.st_mode))
	{
		errno = ENOTDIR;
		return 0;
	}

	dir = malloc(sizeof *dir);
	if(dir == 0) return 0;          /* malloc set ENOMEM */

	dir->fd  = fd;
	dir->len = 0;
	dir->pos = 0;
	return dir;
}

/* O_CLOEXEC: a directory being listed is nothing a spawned program should
*  inherit. */
DIR *opendir(const char *path)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR *dir;

	if(fd < 0) return 0;
	dir = fdopendir(fd);
	if(dir == 0)
	{
		int err = errno;

		close(fd);
		errno = err;
	}
	return dir;
}

/* 0 at the end of the directory with errno untouched, 0 with errno set on
*  an error -- the distinction POSIX makes and a careful caller checks. */
struct dirent *readdir(DIR *dir)
{
	const tos_dirent *rec;

	if(dir == 0)
	{
		errno = EBADF;
		return 0;
	}

	if(dir->pos >= dir->len)
	{
		int got = tos_getdents(dir->fd, dir->buf, sizeof dir->buf);

		if(got < 0)
		{
			errno = -got;
			return 0;
		}
		if(got == 0) return 0;
		dir->len = (uint32_t)got;
		dir->pos = 0;
	}

	rec = (const tos_dirent *)(dir->buf + dir->pos);

	/* A record that claims to run past the buffer, or to be shorter than
	*  its own header, is a kernel bug; stopping is better than reading
	*  whatever lies beyond. */
	if(rec->reclen < TOS_DIRENT_HEADER || dir->pos + rec->reclen > dir->len)
	{
		errno = EIO;
		dir->pos = dir->len;
		return 0;
	}
	dir->pos += rec->reclen;

	dir->entry.d_ino  = (ino_t)__tomatos_ino(rec->ino);
	dir->entry.d_type = rec->type;
	memcpy(dir->entry.d_name, rec->name, rec->namelen);
	dir->entry.d_name[rec->namelen] = '\0';
	return &dir->entry;
}

int readdir_r(DIR *restrict dir, struct dirent *restrict entry,
              struct dirent **restrict result)
{
	int saved = errno;
	struct dirent *e;

	errno = 0;
	e = readdir(dir);
	if(e == 0 && errno != 0)
	{
		int err = errno;

		errno = saved;
		*result = 0;
		return err;
	}
	errno = saved;
	if(e != 0) *entry = *e;
	*result = e != 0 ? entry : 0;
	return 0;
}

/* Back to the first entry: the kernel's position in a directory is a byte
*  offset like a file's, and 0 is the beginning. */
void rewinddir(DIR *dir)
{
	if(dir == 0) return;
	lseek(dir->fd, 0, SEEK_SET);
	dir->len = 0;
	dir->pos = 0;
}

int closedir(DIR *dir)
{
	int r;

	if(dir == 0) return __tomatos_fail(EBADF);
	r = close(dir->fd);
	free(dir);
	return r;
}

int dirfd(DIR *dir)
{
	if(dir == 0) return __tomatos_fail(EINVAL);
	return dir->fd;
}

int alphasort(const struct dirent **a, const struct dirent **b)
{
	return strcmp((*a)->d_name, (*b)->d_name);
}

/* Every entry the filter keeps, copied, in an array that grows by doubling,
*  sorted by compar if there is one. The caller frees each entry and then
*  the array. */
int scandir(const char *path, struct dirent ***list,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **))
{
	DIR *dir = opendir(path);
	struct dirent **v = 0;
	struct dirent *e;
	size_t n = 0, cap = 0;

	if(dir == 0) return -1;

	errno = 0;
	while((e = readdir(dir)) != 0)
	{
		struct dirent *copy;

		if(filter != 0 && !filter(e)) continue;
		if(n == cap)
		{
			struct dirent **bigger;

			cap = cap ? cap * 2 : 16;
			bigger = realloc(v, cap * sizeof *v);
			if(bigger == 0) goto fail;
			v = bigger;
		}
		copy = malloc(sizeof *copy);
		if(copy == 0) goto fail;
		*copy = *e;
		v[n++] = copy;
	}
	if(errno != 0) goto fail;

	closedir(dir);
	if(compar != 0 && n > 1)
		qsort(v, n, sizeof *v, (int (*)(const void *, const void *))compar);
	*list = v;
	return (int)n;

fail:
	{
		int err = errno;

		while(n > 0) free(v[--n]);
		free(v);
		closedir(dir);
		errno = err;
	}
	return -1;
}
