/* TomatOS - fstest: files and directories of v0.8, from ring 3
*  Desc: Exercises open, read, write, lseek, ftruncate, stat, getdents,
*        mkdir, rmdir, unlink, rename and chdir on the FAT volume, long file
*        names included, and checks that reading a file front to back costs
*        time in proportion to its length.
*
*  Everything happens under /fstest, which is emptied first, so the test can
*  run twice on one disk. Four files are LEFT there on purpose, for the steps
*  that come after it (tools/smoke_steps/files.py): "Notizen.txt", which the
*  commands ls, cat, cp and rm work on next, "Ein langer Name.txt", which
*  the smoke test reads back on the host with mtools once the guest is gone
*  - the proof that a long name written here is a long name to every other
*  system as well - and the two Word lock file names, "~$Report.docx" and
*  "~$Reports.docx", whose 8.3 names mtools then checks are not the same.
*
*  Uses newlib for printf and the string functions, and talks to the
*  kernel through tomatos/sys.h directly rather than through the C
*  library's open() and read(), so every result is the raw -TOS_Exxx, with
*  no errno and no stdio buffer in between, and can be compared exactly --
*  and so the timing check below times the kernel and the driver, not a
*  library's buffering. Prints "fstest: OK" at the end, which is what the
*  smoke test looks for, or "fstest: FAIL ..." for every check that does
*  not hold.
*
*  Lives on the disk only (USER_DISK_PROGS in mk/files.mk).
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

#define DIR_TOP      "/fstest"

#define LONG_NAME    "Ein langer Name.txt"
#define LONG_TEXT    "Ein langer Name, von fstest geschrieben.\n"
#define NOTES_NAME   "Notizen.txt"
#define NOTES_TEXT   "fstest was here\n"

/* Two names with one basis, "~$REPORT.DOC", that has a '~' of its own. */
#define LOCK_NAME_1  "~$Report.docx"
#define LOCK_NAME_2  "~$Reports.docx"
#define LOCK_ALIAS_1 "~$REPO~1.DOC"
#define LOCK_ALIAS_2 "~$REPO~2.DOC"

/* The file the timing check reads: 512 KiB, in reads of 8 KiB. */
#define BIG_SIZE     (512u * 1024u)
#define BIG_CHUNK    8192u
#define BIG_CHUNKS   (BIG_SIZE / BIG_CHUNK)

static int failures;

static char     io[BIG_CHUNK];
static char     name[320];
static uint8_t  dents[1024] __attribute__((aligned(4)));

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("fstest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static int64_t now_ms(void)
{
	tos_timespec ts;

	tos_clock_gettime(TOS_CLOCK_MONOTONIC, &ts);
	return ts.sec * 1000 + ts.nsec / 1000000;
}

/* Creates path, or empties it, and writes text into it. */
static int put_file(const char *p, const char *text)
{
	int fd;
	int rc;

	fd = tos_open(p, TOS_O_WRONLY | TOS_O_CREAT | TOS_O_TRUNC, 0644);
	if (fd < 0) return fd;
	rc = tos_write(fd, text, (uint32_t)strlen(text));
	tos_close(fd);
	return rc;
}

/* Does path hold exactly text? */
static int file_is(const char *p, const char *text)
{
	int fd;
	int rc;
	uint32_t len = (uint32_t)strlen(text);

	fd = tos_open(p, TOS_O_RDONLY, 0);
	if (fd < 0) return 0;
	rc = tos_read(fd, io, sizeof(io));
	tos_close(fd);
	return rc == (int)len && memcmp(io, text, len) == 0;
}

static int64_t size_of(const char *p)
{
	tos_stat st;

	if (tos_path_stat(p, &st) != 0) return -1;
	return st.size;
}

static uint32_t ino_of(const char *p)
{
	tos_stat st;

	if (tos_path_stat(p, &st) != 0) return 0;
	return st.ino;
}

/* Removes everything under the directory p, depth first. One name per
*  listing, from the front each time: the recursion reuses dents, and a
*  directory that is being emptied has nothing to keep a place in. */
static void clear_dir(const char *p)
{
	char child[TOS_PATH_MAX];
	tos_dirent *d;
	int fd;
	int n;
	int rc;

	for (;;)
	{
		fd = tos_open(p, TOS_O_RDONLY | TOS_O_DIRECTORY, 0);
		if (fd < 0) return;
		n = tos_getdents(fd, dents, sizeof(dents));
		tos_close(fd);
		if (n <= 0) return;

		d = (tos_dirent *)dents;
		if (snprintf(child, sizeof(child), "%s/%s", p, d->name) >=
		    (int)sizeof(child))
		{
			printf("fstest: a name under %s is too long to remove\n", p);
			return;
		}
		if (d->type == TOS_DT_DIR)
		{
			clear_dir(child);
			rc = tos_rmdir(child);
		}
		else
		{
			rc = tos_unlink(child);
		}
		if (rc != 0)
		{
			printf("fstest: cannot remove %s (%d)\n", child, rc);
			return;
		}
	}
}

/* Looks for want in the directory p. Answers how many names the directory
*  holds; *type and *ino describe want, *type stays -1 when it is not there.
*  Every record is also checked for the things every record must be. */
static int find_in_dir(const char *p, const char *want, int *type,
                       uint32_t *ino, uint32_t bufsize)
{
	tos_dirent *d;
	int fd;
	int n;
	int at;
	int count = 0;

	*type = -1;
	*ino = 0;

	fd = tos_open(p, TOS_O_RDONLY | TOS_O_DIRECTORY, 0);
	check(fd >= 0, "open a directory to list it", fd);
	if (fd < 0) return -1;

	for (;;)
	{
		n = tos_getdents(fd, dents, bufsize);
		check(n >= 0, "getdents", n);
		if (n <= 0) break;

		for (at = 0; at < n; at += d->reclen)
		{
			d = (tos_dirent *)(dents + at);
			check(d->reclen % 4 == 0 && d->reclen >= TOS_DIRENT_HEADER + 4,
			      "a record length is a multiple of 4", d->reclen);
			check((int)strlen(d->name) == d->namelen,
			      "namelen matches the name", d->namelen);
			check(strcmp(d->name, ".") != 0 && strcmp(d->name, "..") != 0,
			      "getdents leaves out . and ..", at);
			check(d->ino != 0, "a record has an inode number", 0);
			if (strcmp(d->name, want) == 0)
			{
				*type = d->type;
				*ino = d->ino;
			}
			count++;
			if (d->reclen == 0) break;
		}
	}

	tos_close(fd);
	return count;
}

/* --- open, read, write, lseek, ftruncate, stat ------------------------- */

static void test_files(void)
{
	tos_timespec rt;
	tos_stat st;
	int64_t off;
	int64_t diff;
	int fd;
	int fd2;
	int rc;
	int i;

	fd = tos_open("a.txt", TOS_O_RDWR | TOS_O_CREAT, 0644);
	check(fd >= 3, "open(O_CREAT) a new file", fd);
	if (fd < 0) return;

	rc = tos_write(fd, "hello world", 11);
	check(rc == 11, "write 11 bytes", rc);

	off = 6;
	rc = tos_lseek(fd, &off, TOS_SEEK_SET);
	check(rc == 0 && off == 6, "lseek(SEEK_SET)", rc);
	memset(io, 0, 16);
	rc = tos_read(fd, io, 16);
	check(rc == 5 && memcmp(io, "world", 5) == 0, "read after lseek", rc);
	rc = tos_read(fd, io, 16);
	check(rc == 0, "read at the end is 0", rc);

	off = -5;
	rc = tos_lseek(fd, &off, TOS_SEEK_END);
	check(rc == 0 && off == 6, "lseek(SEEK_END)", (int)off);
	off = -7;
	rc = tos_lseek(fd, &off, TOS_SEEK_CUR);
	check(rc == -TOS_EINVAL, "lseek before the start", rc);

	/* A write past the end leaves a gap that reads as zeros. */
	off = 20;
	tos_lseek(fd, &off, TOS_SEEK_SET);
	rc = tos_write(fd, "X", 1);
	check(rc == 1, "write past the end", rc);
	off = 11;
	tos_lseek(fd, &off, TOS_SEEK_SET);
	memset(io, 0x55, 16);
	rc = tos_read(fd, io, 16);
	check(rc == 10, "read across the gap", rc);
	for (i = 0; i < 9; i++)
	{
		if (io[i] != 0) break;
	}
	check(i == 9 && io[9] == 'X', "the gap reads as zeros", i);

	rc = tos_fstat(fd, &st);
	check(rc == 0, "fstat", rc);
	check(st.size == 21, "fstat size", (int)st.size);
	check((st.mode & TOS_S_IFMT) == TOS_S_IFREG, "a file is S_IFREG",
	      (int)st.mode);
	check((st.mode & 0200) != 0, "a new file is writable", (int)st.mode);
	check(st.blksize >= 512 && st.blksize % 512 == 0,
	      "st_blksize is the cluster size", (int)st.blksize);
	check(st.blocks * 512 >= st.size, "st_blocks covers the size",
	      (int)st.blocks);

	/* FAT keeps local time in two second steps; stat() turns it into UTC
	*  the same way the clock does. */
	tos_clock_gettime(TOS_CLOCK_REALTIME, &rt);
	diff = st.mtime - rt.sec;
	check(diff >= -10 && diff <= 10, "mtime is now", (int)diff);
	diff = st.ctime - rt.sec;
	check(diff >= -10 && diff <= 10, "ctime is now", (int)diff);

	rc = tos_ftruncate(fd, 5000);
	check(rc == 0, "ftruncate grows", rc);
	check(size_of("a.txt") == 5000, "stat sees the new size", 0);
	off = 4000;
	tos_lseek(fd, &off, TOS_SEEK_SET);
	memset(io, 0x55, 100);
	rc = tos_read(fd, io, 100);
	check(rc == 100 && io[0] == 0 && io[99] == 0,
	      "the grown part reads as zeros", rc);

	rc = tos_ftruncate(fd, 3);
	check(rc == 0, "ftruncate shrinks", rc);
	rc = tos_fstat(fd, &st);
	check(rc == 0 && st.size == 3, "fstat after shrinking", (int)st.size);
	off = 0;
	tos_lseek(fd, &off, TOS_SEEK_SET);
	rc = tos_read(fd, io, 100);
	check(rc == 3 && memcmp(io, "hel", 3) == 0, "what is left", rc);
	tos_close(fd);

	fd = tos_open("a.txt", TOS_O_RDONLY, 0);
	check(fd >= 0, "open O_RDONLY", fd);
	rc = tos_write(fd, "x", 1);
	check(rc == -TOS_EBADF, "write on O_RDONLY", rc);
	rc = tos_ftruncate(fd, 0);
	check(rc == -TOS_EINVAL, "ftruncate on O_RDONLY", rc);
	rc = tos_getdents(fd, dents, sizeof(dents));
	check(rc == -TOS_ENOTDIR, "getdents on a file", rc);
	tos_close(fd);

	/* O_EXCL, O_TRUNC, O_APPEND */
	rc = tos_open("a.txt", TOS_O_WRONLY | TOS_O_CREAT | TOS_O_EXCL, 0644);
	check(rc == -TOS_EEXIST, "O_EXCL on an existing file", rc);
	rc = tos_open("none.txt", TOS_O_RDONLY, 0);
	check(rc == -TOS_ENOENT, "open a missing file", rc);

	fd = tos_open("a.txt", TOS_O_WRONLY | TOS_O_TRUNC, 0);
	check(fd >= 0, "open O_TRUNC", fd);
	check(size_of("a.txt") == 0, "O_TRUNC empties the file", 0);
	tos_write(fd, "abc", 3);
	tos_close(fd);

	fd = tos_open("a.txt", TOS_O_WRONLY | TOS_O_APPEND, 0);
	fd2 = tos_open("a.txt", TOS_O_RDWR | TOS_O_APPEND, 0);
	check(fd >= 0 && fd2 >= 0, "open O_APPEND twice", fd2);
	off = 0;
	tos_lseek(fd, &off, TOS_SEEK_SET);
	rc = tos_write(fd, "def", 3);
	check(rc == 3, "append through the first", rc);
	off = 0;
	rc = tos_lseek(fd, &off, TOS_SEEK_CUR);
	check(off == 6, "O_APPEND moves the position to the end", (int)off);
	rc = tos_write(fd2, "12", 2);
	check(rc == 2, "append through the second", rc);
	rc = tos_write(fd, "3", 1);
	check(rc == 1, "append through the first again", rc);
	tos_close(fd);
	tos_close(fd2);
	check(file_is("a.txt", "abcdef123"), "appends land at the end", 0);

	/* Directories as files, and files as directories. */
	rc = tos_open(DIR_TOP, TOS_O_WRONLY, 0);
	check(rc == -TOS_EISDIR, "a directory cannot be opened to write", rc);
	rc = tos_open("a.txt", TOS_O_RDONLY | TOS_O_DIRECTORY, 0);
	check(rc == -TOS_ENOTDIR, "O_DIRECTORY on a file", rc);
	fd = tos_open(DIR_TOP, TOS_O_RDONLY, 0);
	check(fd >= 0, "a directory opens to read", fd);
	rc = tos_read(fd, io, 10);
	check(rc == -TOS_EISDIR, "read() on a directory", rc);
	rc = tos_fstat(fd, &st);
	check(rc == 0 && (st.mode & TOS_S_IFMT) == TOS_S_IFDIR,
	      "fstat of a directory is S_IFDIR", (int)st.mode);
	tos_close(fd);

	rc = tos_path_stat("/", &st);
	check(rc == 0 && (st.mode & TOS_S_IFMT) == TOS_S_IFDIR,
	      "stat of the root", rc);
	rc = tos_path_stat("a.txt/x", &st);
	check(rc == -TOS_ENOTDIR, "a file in the middle of a path", rc);
	rc = tos_path_stat("nowhere/x", &st);
	check(rc == -TOS_ENOENT, "a missing directory in a path", rc);

	rc = tos_open("bad:name", TOS_O_WRONLY | TOS_O_CREAT, 0644);
	check(rc == -TOS_EINVAL, "a name with a colon", rc);
	rc = tos_open("trailing.", TOS_O_WRONLY | TOS_O_CREAT, 0644);
	check(rc == -TOS_EINVAL, "a name ending in a dot", rc);

	rc = tos_unlink("a.txt");
	check(rc == 0, "unlink", rc);
	check(size_of("a.txt") == -1, "unlink removed it", 0);
}

/* --- mkdir, rmdir, getdents, chdir ------------------------------------ */

static void test_dirs(void)
{
	char cwd[64];
	int64_t off;
	uint32_t ino;
	int type;
	int n;
	int fd;
	int rc;

	rc = tos_mkdir("d1", 0755);
	check(rc == 0, "mkdir", rc);
	rc = tos_mkdir("d1", 0755);
	check(rc == -TOS_EEXIST, "mkdir twice", rc);
	rc = tos_mkdir("d1/d2", 0755);
	check(rc == 0, "mkdir one level down", rc);
	rc = put_file("d1/d2/f", "f");
	check(rc == 1, "a file two levels down", rc);

	rc = tos_rmdir("d1");
	check(rc == -TOS_ENOTEMPTY, "rmdir of a directory with a directory", rc);
	rc = tos_rmdir("d1/d2");
	check(rc == -TOS_ENOTEMPTY, "rmdir of a directory with a file", rc);
	rc = tos_rmdir("d1/d2/f");
	check(rc == -TOS_ENOTDIR, "rmdir of a file", rc);
	rc = tos_unlink("d1/d2");
	check(rc == -TOS_EISDIR, "unlink of a directory", rc);

	fd = tos_open("d1/d2", TOS_O_RDONLY | TOS_O_DIRECTORY, 0);
	tos_unlink("d1/d2/f");
	rc = tos_rmdir("d1/d2");
	check(rc == -TOS_EBUSY, "rmdir of an open directory", rc);
	tos_close(fd);
	rc = tos_rmdir("d1/d2");
	check(rc == 0, "rmdir once it is empty and closed", rc);
	rc = tos_rmdir("d1");
	check(rc == 0, "rmdir the parent", rc);
	check(size_of("d1") == -1, "rmdir removed it", 0);

	/* getdents: three files and a directory, and nothing else. */
	put_file("one", "1");
	put_file("two", "22");
	put_file("three", "333");
	tos_mkdir("sub", 0755);

	n = find_in_dir(DIR_TOP, "three", &type, &ino, sizeof(dents));
	check(n == 4, "getdents finds four names", n);
	check(type == TOS_DT_REG, "a file is DT_REG", type);
	check(ino == ino_of("three"), "d_ino is st_ino", (int)ino);
	n = find_in_dir(DIR_TOP, "sub", &type, &ino, sizeof(dents));
	check(type == TOS_DT_DIR, "a directory is DT_DIR", type);

	/* One record per call, and a buffer too small for any. */
	n = find_in_dir(DIR_TOP, "one", &type, &ino, 16);
	check(n == 4 && type == TOS_DT_REG, "getdents one record at a time", n);
	tos_mkdir("lonely", 0755);
	put_file("lonely/a-rather-long-name", "x");
	fd = tos_open("lonely", TOS_O_RDONLY, 0);
	rc = tos_getdents(fd, dents, 16);
	check(rc == -TOS_EINVAL, "getdents into a buffer too small", rc);
	rc = tos_getdents(fd, dents, sizeof(dents));
	check(rc == 28, "the record is still there for a larger buffer", rc);
	rc = tos_getdents(fd, dents, sizeof(dents));
	check(rc == 0, "and then the end", rc);
	off = 0;
	rc = tos_lseek(fd, &off, TOS_SEEK_SET);
	rc = tos_getdents(fd, dents, sizeof(dents));
	check(rc == 28, "lseek to 0 starts the listing again", rc);
	tos_close(fd);
	tos_unlink("lonely/a-rather-long-name");
	rc = tos_rmdir("lonely");
	check(rc == 0, "rmdir after the listing", rc);

	/* chdir and relative paths. */
	rc = tos_chdir("sub");
	check(rc == 0, "chdir into a subdirectory", rc);
	rc = tos_getcwd(cwd, sizeof(cwd));
	check(rc > 0 && strcmp(cwd, DIR_TOP "/sub") == 0, "getcwd after chdir",
	      rc);
	rc = put_file("inner", "in");
	check(rc == 2, "a relative create", rc);
	rc = tos_chdir("..");
	check(rc == 0, "chdir ..", rc);
	rc = tos_getcwd(cwd, sizeof(cwd));
	check(rc > 0 && strcmp(cwd, DIR_TOP) == 0, "getcwd after chdir ..", rc);
	check(file_is("sub/inner", "in"), "the file is where it was made", 0);
	check(file_is("./sub/../sub/inner", "in"), "dots in a path", 0);
	rc = tos_chdir("one");
	check(rc == -TOS_ENOTDIR, "chdir into a file", rc);
	rc = tos_chdir("nowhere");
	check(rc == -TOS_ENOENT, "chdir into nothing", rc);
}

/* --- rename and unlink ------------------------------------------------ */

static void test_rename(void)
{
	uint32_t ino;
	int fd;
	int rc;

	ino = ino_of("one");
	rc = tos_rename("one", "uno");
	check(rc == 0, "rename in one directory", rc);
	check(size_of("one") == -1, "the old name is gone", 0);
	check(file_is("uno", "1"), "the new name has the contents", 0);
	check(ino_of("uno") == ino, "a rename in place keeps st_ino", 0);

	rc = tos_rename("uno", "sub/uno");
	check(rc == 0, "rename into another directory", rc);
	check(file_is("sub/uno", "1"), "the moved file has the contents", 0);
	check(size_of("uno") == -1, "and is gone from here", 0);

	rc = tos_rename("two", "three");
	check(rc == 0, "rename over an existing file", rc);
	check(file_is("three", "22"), "the target has the new contents", 0);
	check(size_of("two") == -1, "the source name is gone", 0);

	fd = tos_open("three", TOS_O_RDONLY, 0);
	rc = tos_rename("three", "four");
	check(rc == -TOS_EBUSY, "rename of an open file", rc);
	rc = tos_rename("sub/uno", "three");
	check(rc == -TOS_EBUSY, "rename over an open file", rc);
	rc = tos_unlink("three");
	check(rc == -TOS_EBUSY, "unlink of an open file", rc);
	tos_close(fd);
	rc = tos_unlink("three");
	check(rc == 0, "unlink once it is closed", rc);

	/* Directories: into their own subtree, over files and directories. */
	tos_mkdir("m", 0755);
	tos_mkdir("m/n", 0755);
	put_file("m/n/f", "deep");
	rc = tos_rename("m", "m/n/m");
	check(rc == -TOS_EINVAL, "a directory into its own subtree", rc);
	rc = tos_rename("m", "m");
	check(rc == 0, "a rename onto itself", rc);
	rc = tos_rename("m/n", "n2");
	check(rc == 0, "a directory into another directory", rc);
	check(file_is("n2/f", "deep"), "its contents moved with it", 0);
	rc = tos_rename("n2", "m/n");
	check(rc == 0, "and back", rc);

	tos_mkdir("e1", 0755);
	tos_mkdir("e2", 0755);
	put_file("plain", "p");
	rc = tos_rename("e1", "plain");
	check(rc == -TOS_ENOTDIR, "a directory over a file", rc);
	rc = tos_rename("plain", "e1");
	check(rc == -TOS_EISDIR, "a file over a directory", rc);
	rc = tos_rename("e1", "m");
	check(rc == -TOS_ENOTEMPTY, "a directory over a full one", rc);
	rc = tos_rename("m", "e2");
	check(rc == 0, "a directory over an empty one", rc);
	check(file_is("e2/n/f", "deep"), "the replacing directory is there", 0);
	check(size_of("m") == -1, "under its new name only", 0);
	rc = tos_rename("nothing", "x");
	check(rc == -TOS_ENOENT, "rename of nothing", rc);
}

/* --- long names ------------------------------------------------------- */

static void test_long_names(void)
{
	uint32_t ino;
	uint32_t ino1;
	int type;
	int rc;
	int i;

	rc = put_file(LONG_NAME, LONG_TEXT);
	check(rc == (int)strlen(LONG_TEXT), "create \"" LONG_NAME "\"", rc);
	find_in_dir(DIR_TOP, LONG_NAME, &type, &ino, sizeof(dents));
	check(type == TOS_DT_REG, "getdents shows the long name as written",
	      type);
	check(file_is("ein LANGER name.TXT", LONG_TEXT),
	      "a long name is found in any case", 0);
	rc = tos_open("EIN LANGER NAME.TXT",
	              TOS_O_WRONLY | TOS_O_CREAT | TOS_O_EXCL, 0644);
	check(rc == -TOS_EEXIST, "O_EXCL ignores the case of a long name", rc);
	check(ino_of("EINLAN~1.TXT") == ino, "the 8.3 alias finds it too", 0);

	/* Names in one case per part are 8.3 names with case bits. */
	put_file("lower.txt", "l");
	find_in_dir(DIR_TOP, "lower.txt", &type, &ino, sizeof(dents));
	check(type == TOS_DT_REG, "an 8.3 name in lower case keeps it", type);
	put_file("Mixed.TXT", "m");
	find_in_dir(DIR_TOP, "Mixed.TXT", &type, &ino, sizeof(dents));
	check(type == TOS_DT_REG, "a mixed case name keeps it", type);
	rc = tos_rename("lower.txt", "LoWeR.txt");
	check(rc == 0, "a rename that changes only the case", rc);
	find_in_dir(DIR_TOP, "LoWeR.txt", &type, &ino, sizeof(dents));
	check(type == TOS_DT_REG, "and the listing shows the new case", type);

	/* ~1, ~2, and the lowest free number taken again. */
	put_file("Langer Name eins.txt", "1");
	put_file("Langer Name zwei.txt", "2");
	ino1 = ino_of("LANGER~1.TXT");
	check(ino1 != 0 && ino1 == ino_of("Langer Name eins.txt"),
	      "the first gets ~1", (int)ino1);
	check(ino_of("LANGER~2.TXT") == ino_of("Langer Name zwei.txt"),
	      "the second gets ~2", 0);
	tos_unlink("Langer Name eins.txt");
	put_file("Langer Name drei.txt", "3");
	check(ino_of("LANGER~1.TXT") == ino_of("Langer Name drei.txt"),
	      "a free ~1 is taken again", 0);
	check(file_is("langer~2.txt", "2"), "~2 still reaches its file", 0);

	/* A basis with a '~' in it, as Word's lock files have. The tail is
	*  the last '~', not the first: read from the first, the existing ~1
	*  went unseen and the second name got ~1 as well. */
	rc = put_file(LOCK_NAME_1, "lock 1");
	check(rc == 6, "create \"" LOCK_NAME_1 "\"", rc);
	rc = put_file(LOCK_NAME_2, "lock 2");
	check(rc == 6, "create \"" LOCK_NAME_2 "\"", rc);
	check(file_is(LOCK_NAME_1, "lock 1") && file_is(LOCK_NAME_2, "lock 2"),
	      "both lock file names reach their own file", 0);
	ino1 = ino_of(LOCK_ALIAS_1);
	check(ino1 != 0 && ino1 == ino_of(LOCK_NAME_1),
	      "the first lock file is " LOCK_ALIAS_1, (int)ino1);
	ino = ino_of(LOCK_ALIAS_2);
	check(ino != 0 && ino == ino_of(LOCK_NAME_2),
	      "the second lock file is " LOCK_ALIAS_2, (int)ino);

	/* UTF-8, and case folding beyond ASCII. */
	rc = put_file("Gr\xc3\xb6\xc3\x9f" "e.txt", "utf8");
	check(rc == 4, "create a name with umlauts", rc);
	find_in_dir(DIR_TOP, "Gr\xc3\xb6\xc3\x9f" "e.txt", &type, &ino,
	            sizeof(dents));
	check(type == TOS_DT_REG, "the UTF-8 name comes back as written", type);
	check(file_is("GR\xc3\x96\xc3\x9f" "E.TXT", "utf8"),
	      "an umlaut is found in upper case", 0);

	/* 255 bytes is the longest a name may be, and several of them take
	*  21 entries each: across sectors and across clusters. */
	for (i = 0; i < 5; i++)
	{
		memset(name, 'L', 249);
		snprintf(name + 249, 7, "_%d.txt", i);
		check(strlen(name) == 255, "the name is 255 bytes", (int)strlen(name));
		rc = put_file(name, "long");
		check(rc == 4, "create a 255 byte name", rc);
	}
	for (i = 0; i < 5; i++)
	{
		memset(name, 'l', 249);
		snprintf(name + 249, 7, "_%d.TXT", i);
		check(file_is(name, "long"), "a 255 byte name is found again", i);
	}
	memset(name, 'L', 249);
	snprintf(name + 249, 7, "_%d.txt", 4);
	find_in_dir(DIR_TOP, name, &type, &ino, sizeof(dents));
	check(type == TOS_DT_REG, "getdents shows all 255 bytes", type);

	memset(name, 'L', 250);
	snprintf(name + 250, 7, "_9.txt");
	check(strlen(name) == 256, "the name is 256 bytes", (int)strlen(name));
	rc = tos_open(name, TOS_O_WRONLY | TOS_O_CREAT, 0644);
	check(rc == -TOS_ENAMETOOLONG, "a 256 byte name", rc);

	for (i = 0; i < 5; i++)
	{
		memset(name, 'L', 249);
		snprintf(name + 249, 7, "_%d.txt", i);
		rc = tos_unlink(name);
		check(rc == 0, "unlink a 255 byte name", rc);
	}
}

/* --- the fixed root directory ----------------------------------------- */

/* The i-th of the long names below, in name: "/RRR...RR07.tmp". */
static void root_name(int i)
{
	memset(name, 0, sizeof(name));
	name[0] = '/';
	memset(name + 1, 'R', 200);
	snprintf(name + 201, 10, "%02u.tmp", (unsigned)i % 100u);
}

/* The root of a FAT16 volume is a fixed 512 entries, and a name of 200
*  characters takes 17 of them, so it runs out after a few dozen. Every one
*  is removed again; the root is the one directory the other steps need. */
static void test_root_full(void)
{
	int made = 0;
	int rc = 0;
	int i;

	for (i = 0; i < 64; i++)
	{
		root_name(i);
		rc = put_file(name, "");
		if (rc < 0) break;
		made++;
	}
	check(rc == -TOS_ENOSPC, "a full root directory is ENOSPC", rc);
	check(made > 0, "the root took some long names first", made);

	for (i = 0; i < made; i++)
	{
		root_name(i);
		rc = tos_unlink(name);
		check(rc == 0, "remove a long name from the root", rc);
	}

	rc = put_file("/fstest.tmp", "x");
	check(rc == 1, "the root takes a file again", rc);
	tos_unlink("/fstest.tmp");
}

/* --- reading a file front to back is linear --------------------------- */

static void fill(uint32_t at)
{
	uint32_t i;

	for (i = 0; i < BIG_CHUNK; i += 4)
		*(uint32_t *)(io + i) = at + i;
}

static int filled(uint32_t at)
{
	uint32_t i;

	for (i = 0; i < BIG_CHUNK; i += 4)
	{
		if (*(uint32_t *)(io + i) != at + i) return 0;
	}
	return 1;
}

/* Times the first and the last quarter of writing and then of reading a
*  512 KiB file. Before open files kept their place in the cluster chain,
*  every read walked the chain from the front, and the last quarter cost
*  several times the first. The margins are generous - this runs emulated,
*  on whatever machine runs the emulator - and catch only that shape. */
static void test_timing(void)
{
	int64_t t0;
	int64_t first = 0;
	int64_t last = 0;
	uint32_t c;
	int fd;
	int rc;
	int ok = 1;

	fd = tos_open("big.bin", TOS_O_RDWR | TOS_O_CREAT | TOS_O_TRUNC, 0644);
	check(fd >= 0, "create big.bin", fd);
	if (fd < 0) return;

	t0 = now_ms();
	for (c = 0; c < BIG_CHUNKS; c++)
	{
		if (c == BIG_CHUNKS / 4) first = now_ms() - t0;
		if (c == BIG_CHUNKS * 3 / 4) t0 = now_ms();
		fill(c * BIG_CHUNK);
		rc = tos_write(fd, io, BIG_CHUNK);
		if (rc != (int)BIG_CHUNK)
		{
			check(0, "write 8 KiB", rc);
			break;
		}
	}
	last = now_ms() - t0;
	printf("fstest: wrote 512 KiB, first quarter %d ms, last quarter %d ms\n",
	       (int)first, (int)last);
	check(last <= first * 3 + 500, "writing stays linear", (int)last);
	check(size_of("big.bin") == BIG_SIZE, "big.bin is 512 KiB", 0);
	tos_close(fd);

	fd = tos_open("big.bin", TOS_O_RDONLY, 0);
	check(fd >= 0, "open big.bin", fd);
	if (fd < 0) return;

	t0 = now_ms();
	for (c = 0; c < BIG_CHUNKS; c++)
	{
		if (c == BIG_CHUNKS / 4) first = now_ms() - t0;
		if (c == BIG_CHUNKS * 3 / 4) t0 = now_ms();
		rc = tos_read(fd, io, BIG_CHUNK);
		if (rc != (int)BIG_CHUNK || !filled(c * BIG_CHUNK)) ok = 0;
	}
	last = now_ms() - t0;
	tos_close(fd);

	printf("fstest: read 512 KiB, first quarter %d ms, last quarter %d ms\n",
	       (int)first, (int)last);
	check(ok, "big.bin reads back what was written", 0);
	check(last <= first * 3 + 500, "reading stays linear", (int)last);

	rc = tos_unlink("big.bin");
	check(rc == 0, "unlink big.bin", rc);
}

int main(int argc, char **argv)
{
	tos_stat st;
	int rc;

	(void)argc;
	(void)argv;

	if (tos_path_stat(DIR_TOP, &st) == 0)
	{
		clear_dir(DIR_TOP);
		rc = tos_rmdir(DIR_TOP);
		check(rc == 0, "rmdir " DIR_TOP " from an earlier run", rc);
	}

	rc = tos_mkdir(DIR_TOP, 0755);
	check(rc == 0, "mkdir " DIR_TOP, rc);
	rc = tos_chdir(DIR_TOP);
	check(rc == 0, "chdir " DIR_TOP, rc);
	if (rc != 0)
	{
		printf("fstest: cannot work without %s\n", DIR_TOP);
		return 1;
	}

	test_files();
	test_dirs();
	test_rename();
	test_long_names();
	test_root_full();
	test_timing();

	/* What the next steps look at: clear everything else away. */
	tos_chdir("/");
	clear_dir(DIR_TOP);
	rc = put_file(DIR_TOP "/" LONG_NAME, LONG_TEXT);
	check(rc == (int)strlen(LONG_TEXT), "leave " LONG_NAME " behind", rc);
	rc = put_file(DIR_TOP "/" NOTES_NAME, NOTES_TEXT);
	check(rc == (int)strlen(NOTES_TEXT), "leave " NOTES_NAME " behind", rc);
	rc = put_file(DIR_TOP "/" LOCK_NAME_1, "lock 1");
	check(rc == 6, "leave " LOCK_NAME_1 " behind", rc);
	rc = put_file(DIR_TOP "/" LOCK_NAME_2, "lock 2");
	check(rc == 6, "leave " LOCK_NAME_2 " behind", rc);

	if (failures != 0)
	{
		printf("fstest: %d checks failed\n", failures);
		return 1;
	}

	printf("fstest: OK\n");
	return 0;
}
