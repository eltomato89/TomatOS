/* TomatOS - files and directories as descriptors
*  Desc: open, stat, mkdir, rmdir, unlink, rename, chdir, and the kfile
*        kinds KF_FILE and KF_DIR on top of the FAT driver's open nodes.
*
*  Everything that knows about the disk is in fat.c. What is here is the
*  translation: a path from the program goes through proc_path(), which
*  makes it absolute against the working directory and takes "." and ".."
*  out of it, and then to the FAT call of the same name; an open file is a
*  kfile whose object is a fat_node, and the descriptor calls in proc.c
*  reach it through the two operation tables further down.
*
*  THE POSITION lives in the kfile and not in the node. Two descriptors from
*  one open() share it, as POSIX says (dup, a child that inherited the
*  descriptor); two open() calls of the same file have a position each but
*  share the node, so the second one sees what the first one wrote, at once.
*  For a directory the position is the number of the directory entry the
*  next getdents() looks at, which is what makes telldir() and seekdir() a
*  matter of lseek().
*
*  The FAT driver answers in -TOS_E* already, so most calls here hand its
*  answer straight back. Nothing is cached at this level: every call takes
*  the FAT lock, and the kernel shell and the program loader see the same
*  files a program does.
*
*  A KILL WAITS wherever a node reference lives in a local only. open()
*  takes the node before there is a descriptor for it -- and with O_TRUNC
*  holds it through a truncation that writes the FAT for every cluster --
*  and stat() and chdir() borrow the node of an open file for the length of
*  the call (fat_node_use() in fat.c), across the disk reads a directory's
*  size takes. A program killed in there -- Ctrl+C, kill() -- never runs
*  again, the reference is never given back, and the file stays EBUSY for
*  every rename and delete until the next boot. Those calls are
*  task_nokill_begin()/_end() stretches (system.h): from before the node is
*  taken until it sits in the descriptor table or has been put back. The
*  calls that only name a path -- mkdir, rmdir, unlink, rename -- hold no
*  reference, and a kill in them leaves the FAT lock to fat_lock_reap().
*/
#include <system.h>
#include <string.h>
#include <fat.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>

/* The permission bits stat() reports. FAT has one permission, the read
*  only attribute, so every file and directory reads as rwxr-xr-x - the
*  answer Linux gives for a FAT volume mounted with its default umask -
*  and a read only one without the three w bits. x on a file says nothing
*  about whether it is a program; neither does anything else on FAT. */
#define FILE_MODE_BITS  0755
#define FILE_WRITE_BITS 0222

/* Positions are byte offsets in a file and entry numbers in a directory,
*  and the FAT driver counts both in 32 bits: a position past that is past
*  the end of anything. */
#define FILE_POS_MAX    0xFFFFFFFFLL

static void file_fill_stat(const fat_stat *fs, tos_stat *st)
{
	st->ino     = fs->ino;
	st->mode    = (fs->is_dir ? TOS_S_IFDIR : TOS_S_IFREG) | FILE_MODE_BITS;
	if (fs->read_only) st->mode &= ~(uint32_t)FILE_WRITE_BITS;
	st->nlink   = 1;
	st->blksize = fs->blksize;
	st->size    = fs->size;
	st->blocks  = fs->blocks;
	st->atime   = fs->atime;
	st->mtime   = fs->mtime;
	st->ctime   = fs->ctime;
	st->ctime_nsec = fs->ctime_nsec;
}

/* ------------------------------------------------------------------ */
/* KF_FILE                                                             */
/* ------------------------------------------------------------------ */

static int file_read(kfile *f, void *ubuf, uint32_t len)
{
	int r;

	if (f->pos >= FILE_POS_MAX) return 0;

	/* Straight into the user buffer: proc.c checked it for len bytes, and
	*  the copy runs in the caller's address space (rule 5 in proc.h). */
	r = fat_node_read((fat_node *)f->obj, (uint32_t)f->pos, len, ubuf);
	if (r > 0) f->pos += r;
	return r;
}

/* O_APPEND is decided inside the FAT lock, by fat_node_write(): the end of
*  the file is read and written to in one hold, so two programs appending
*  to the same log never write over each other. The position then follows
*  the write, as it does on every Unix. */
static int file_write(kfile *f, const void *ubuf, uint32_t len)
{
	uint32_t off;
	int r;

	if (f->pos > FILE_POS_MAX && !(f->flags & TOS_O_APPEND))
		return -TOS_EFBIG;
	off = (uint32_t)f->pos;

	r = fat_node_write((fat_node *)f->obj, &off, len, ubuf,
	                   (f->flags & TOS_O_APPEND) != 0);
	if (r >= 0) f->pos = (int64_t)off + r;
	return r;
}

static int file_lseek(kfile *f, int64_t *off, int whence)
{
	return kfile_seek_to(f, off, whence,
	                     (int64_t)fat_node_size((fat_node *)f->obj));
}

static int file_stat(kfile *f, tos_stat *st)
{
	fat_stat fs;
	int r;

	r = fat_node_stat((fat_node *)f->obj, &fs);
	if (r < 0) return r;

	file_fill_stat(&fs, st);
	return 0;
}

/* Both directions: shrinking releases the clusters past the new end,
*  growing fills with zeros. The position is left where it was, past the
*  end or not, as POSIX says. */
static int file_truncate(kfile *f, uint32_t len)
{
	return fat_node_truncate((fat_node *)f->obj, len);
}

/* Every write is on its way to the device when write() returns - nothing
*  is held back at this level - so what is left to ask for is that the
*  device puts it on the medium. */
static int file_fsync(kfile *f)
{
	(void)f;
	return fat_flush();
}

/* May run in the reaper (rule 3): fat_node_put() takes the FAT lock, may
*  sleep for it, and never fails. */
static void file_release(kfile *f)
{
	fat_node_put((fat_node *)f->obj);
	f->obj = 0;
}

/* ------------------------------------------------------------------ */
/* KF_DIR                                                              */
/* ------------------------------------------------------------------ */

/* lseek() on a directory moves the entry number. SEEK_END has no size to
*  count from - a directory's length in entries is only known by reading
*  it - and answers as if the end were 0, which no program has a use for
*  and every program survives. */
static int dir_lseek(kfile *f, int64_t *off, int whence)
{
	return kfile_seek_to(f, off, whence, 0);
}

/* As many records as fit into len bytes, one name at a time.
*
*  The position is only advanced past a name once its record is in the
*  buffer, so a buffer too small for the next name leaves it for the next
*  call; a buffer too small for even one is EINVAL, as on Linux. The name
*  is put together in the proc's scratch buffer: 256 bytes is a third of the
*  stack budget, and no path is in use while a directory is read. */
static int dir_getdents(kfile *f, void *ubuf, uint32_t len)
{
	proc *p;
	fat_dirent ent;
	tos_dirent *d;
	char *name;
	uint32_t pos;
	uint32_t used = 0;
	uint32_t namelen;
	uint32_t reclen;
	uint32_t i;
	int r;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;
	name = p->scratch[0];

	for (;;)
	{
		if (f->pos >= FILE_POS_MAX) break;
		pos = (uint32_t)f->pos;

		r = fat_node_readdir((fat_node *)f->obj, &pos, &ent, name,
		                     TOS_NAME_MAX + 1);
		if (r < 0) return used ? (int)used : r;
		if (r > 0) break;

		namelen = (uint32_t)strlen(name);
		reclen = (TOS_DIRENT_HEADER + namelen + 1 + 3) & ~3u;
		if (used + reclen > len)
		{
			if (used == 0) return -TOS_EINVAL;
			break;
		}

		d = (tos_dirent *)((uint8_t *)ubuf + used);
		d->ino     = ent.ino;
		d->reclen  = (uint16_t)reclen;
		d->type    = ent.is_dir ? TOS_DT_DIR : TOS_DT_REG;
		d->namelen = (uint8_t)namelen;
		memcpy(d->name, name, namelen + 1);
		for (i = TOS_DIRENT_HEADER + namelen + 1; i < reclen; i++)
			((uint8_t *)d)[i] = 0;

		used  += reclen;
		f->pos = pos;
	}

	return (int)used;
}

/* read() and write() stay NULL for a directory: proc.c answers EISDIR for
*  a KF_DIR then. truncate stays NULL too, which is EINVAL - what
*  ftruncate() on a directory is. */
static const kfile_ops file_ops =
{
	file_read,
	file_write,
	file_lseek,
	file_stat,
	0,                  /* getdents: proc.c answers ENOTDIR */
	file_truncate,
	file_fsync,
	0,                  /* ioctl */
	0,                  /* poll: a file is always ready */
	file_release
};

static const kfile_ops dir_ops =
{
	0,
	0,
	dir_lseek,
	file_stat,
	dir_getdents,
	0,
	file_fsync,
	0,
	0,
	file_release
};

/* ------------------------------------------------------------------ */
/* The path calls                                                      */
/* ------------------------------------------------------------------ */

/* Is there a free descriptor? Asked BEFORE the file is opened, because
*  opening can already change it - O_TRUNC empties it, O_CREAT makes it -
*  and an open() that fails with EMFILE must not have done either. The
*  answer cannot go stale before proc_fd_install(): only the process's own
*  task changes its table (rule 1 in proc.h). */
static int file_fd_free(proc *p)
{
	int i;

	for (i = 0; i < TOS_OPEN_MAX; i++)
	{
		if (p->fd[i] == 0) return 1;
	}
	return 0;
}

/* open(path, flags, mode) -> fd
*
*  mode is not used. FAT has no owner and no permission bits beyond read
*  only, and a file created read only could not be written through the
*  descriptor that created it - which POSIX allows and most programs never
*  expect - so every file is created writable. */
int sys_file_open(struct regs *r)
{
	proc *p;
	fat_node *n;
	kfile *f;
	char *path;
	uint32_t flags;
	uint32_t acc;
	int how = 0;
	int dir;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	flags = (uint32_t)r->ecx;
	acc = flags & TOS_O_ACCMODE;
	if (acc == TOS_O_ACCMODE) return -TOS_EINVAL;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	if (!file_fd_free(p)) return -TOS_EMFILE;

	if (acc != TOS_O_RDONLY)       how |= FAT_OPEN_WRITE;
	if (flags & TOS_O_CREAT)       how |= FAT_OPEN_CREATE;
	if (flags & TOS_O_EXCL)        how |= FAT_OPEN_EXCL;
	if (flags & TOS_O_DIRECTORY)   how |= FAT_OPEN_DIR;
	/* O_TRUNC on a descriptor that cannot write is undefined in POSIX;
	*  here it does nothing, which is the reading that destroys nothing. */
	if ((flags & TOS_O_TRUNC) && acc != TOS_O_RDONLY)
		how |= FAT_OPEN_TRUNC;

	/* From the node to the descriptor: see the head of this file. */
	task_nokill_begin();

	rc = fat_open_node(path, how, &n);
	if (rc < 0)
	{
		task_nokill_end();
		return rc;
	}

	dir = fat_node_is_dir(n);
	f = kfile_new(dir ? KF_DIR : KF_FILE, dir ? &dir_ops : &file_ops, n,
	              flags & (TOS_O_ACCMODE | TOS_O_APPEND | TOS_O_NONBLOCK));
	if (f == 0)
	{
		fat_node_put(n);
		task_nokill_end();
		return -TOS_ENFILE;
	}

	rc = proc_fd_install(p, f, 0,
	                     (flags & TOS_O_CLOEXEC) ? PROC_FD_CLOEXEC : 0);
	if (rc < 0) kfile_put(f);

	task_nokill_end();
	return rc;
}

/* stat(path, tos_stat *out) */
int sys_file_stat(struct regs *r)
{
	tos_stat st;
	fat_stat fs;
	proc *p;
	char *path;
	uint32_t out;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	out = (uint32_t)r->ecx;
	if (!user_range_ok(out, sizeof(st), 1)) return -TOS_EFAULT;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	/* fat_stat_path() borrows the node of an open file: see the head of
	*  this file. */
	task_nokill_begin();
	rc = fat_stat_path(path, &fs);
	task_nokill_end();
	if (rc < 0) return rc;

	memset(&st, 0, sizeof(st));
	file_fill_stat(&fs, &st);

	copy_to_user(out, &st, sizeof(st));
	return 0;
}

/* mkdir(path, mode) -- mode is not used, for open()'s reason. */
int sys_file_mkdir(struct regs *r)
{
	proc *p;
	char *path;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	return fat_mkdir(path);
}

/* rmdir(path) */
int sys_file_rmdir(struct regs *r)
{
	proc *p;
	char *path;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	return fat_rmdir(path);
}

/* unlink(path) -- EBUSY while the file is open anywhere; see fat.h. */
int sys_file_unlink(struct regs *r)
{
	proc *p;
	char *path;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	return fat_delete(path);
}

/* rename(old, new) -- the two paths in the two scratch buffers. */
int sys_file_rename(struct regs *r)
{
	proc *p;
	char *from;
	char *to;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &from);
	if (rc < 0) return rc;
	rc = proc_path(p, 1, (uint32_t)r->ecx, &to);
	if (rc < 0) return rc;

	return fat_rename(from, to);
}

/* chdir(path)
*
*  The directory has to exist now; nothing holds it open afterwards, so it
*  can still be renamed or removed while it is somebody's working directory,
*  and relative paths then fail with ENOENT - which is what a Unix does for
*  a removed working directory too. What is stored is proc_path()'s
*  normalised form, so getcwd() never answers with a "." or "..". */
int sys_file_chdir(struct regs *r)
{
	fat_stat fs;
	proc *p;
	char *path;
	int rc;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	rc = proc_path(p, 0, (uint32_t)r->ebx, &path);
	if (rc < 0) return rc;

	/* As in stat(). */
	task_nokill_begin();
	rc = fat_stat_path(path, &fs);
	task_nokill_end();
	if (rc < 0) return rc;
	if (!fs.is_dir) return -TOS_ENOTDIR;

	strcpy(p->cwd, path);
	return 0;
}
