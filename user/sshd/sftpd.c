/* TomatOS - sshd: the SFTP server
*  Desc: SFTP version 3 (draft-ietf-secsh-filexfer-02, the version OpenSSH
*        speaks), inside the session that asked for "subsystem sftp".
*
*  OpenSSH runs its SFTP server as a program of its own on the channel's
*  pipes; here it is a part of the session process, fed with the channel's
*  bytes and drained into it by session.c. That saves a process, two pipes
*  and a copy of every byte, and it is no less separate: a session process
*  serves one client and nothing else anyway.
*
*  WHAT IS THERE. Everything OpenSSH's sftp and scp (which speaks SFTP by
*  default since OpenSSH 9.0) send for their commands:
*
*    INIT/VERSION, REALPATH            the start; "." is "/"
*    OPEN, READ, WRITE, CLOSE          get, put; scp both ways
*    STAT, LSTAT, FSTAT                what a path is, its size and time
*    SETSTAT, FSETSTAT                 the size (truncate); permissions,
*                                      owners and times are accepted and
*                                      ignored -- FAT has no owners and no
*                                      permission bits beyond read-only,
*                                      and the C library has no utime()
*                                      yet, so "put -p" and "scp -p" work
*                                      without keeping the time
*    OPENDIR, READDIR                  ls, with OpenSSH's "ls -l" long names
*    MKDIR, RMDIR, REMOVE, RENAME      the rest of the commands
*    posix-rename@openssh.com          rename that replaces the target,
*                                      which sftp's "rename" prefers
*    statvfs@openssh.com               sftp's "df"
*    fsync@openssh.com                 "put -f"
*
*  READLINK and SYMLINK answer OP_UNSUPPORTED: FAT has no links. Every path
*  is taken from "/", where a session starts; a relative path is relative
*  to "/", and "." and ".." are resolved here, before the file system sees
*  the path, so ".." of "/" is "/".
*
*  LIMITS. Sixteen open handles at once, files and directories together. A
*  message may be at most SFTP_MSG_MAX bytes (a 32 KiB WRITE and its
*  header), which is what OpenSSH sends without the limits@openssh.com
*  extension -- not advertised, so OpenSSH keeps to its defaults. A READ
*  answers at most 32 KiB. A message is handled only when the output has
*  room for the largest answer, so a client that sends requests faster
*  than it reads answers -- OpenSSH keeps 64 reads in flight -- simply
*  waits for the channel's window, and memory stays at about 100 KiB per
*  SFTP session (one message in, two answers' worth out).
*/
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/abi.h>
#include <tomatos/sftp.h>

#include "sshd.h"

#define HANDLES    16
#define IN_MAX     (4 + SFTP_MSG_MAX)
#define OUT_MAX    (2 * (4 + SFTP_MSG_MAX))
/* Room an answer may need: a whole READ, or a READDIR batch. */
#define ANSWER_MAX (SFTP_CHUNK + 1024)
#define DIR_BATCH  64

typedef struct
{
	int      used;
	uint32_t gen;
	int      fd;                   /* a file, or -1                         */
	DIR     *dir;                  /* or a directory                        */
	char    *path;                 /* the directory's path, for stat()      */
} handle;

struct sftpd
{
	int           version;         /* 0 until INIT                          */
	unsigned char in[IN_MAX];
	size_t        inlen;
	unsigned char out[OUT_MAX];
	size_t        outlen, outpos;
	handle        h[HANDLES];
	uint32_t      gen;
};

/* ------------------------------------------------------------------ */
/* Reading a request                                                   */
/* ------------------------------------------------------------------ */

typedef struct
{
	const unsigned char *p;
	size_t               len;
	int                  err;
} rd;

static uint32_t rd_u32(rd *r)
{
	uint32_t v;

	if(r->err || r->len < 4)
	{
		r->err = 1;
		return 0;
	}
	v = ((uint32_t)r->p[0] << 24) | ((uint32_t)r->p[1] << 16) |
	    ((uint32_t)r->p[2] << 8) | r->p[3];
	r->p += 4;
	r->len -= 4;
	return v;
}

static uint64_t rd_u64(rd *r)
{
	uint64_t hi = rd_u32(r);

	return (hi << 32) | rd_u32(r);
}

static const unsigned char *rd_string(rd *r, size_t *n)
{
	const unsigned char *p;
	uint32_t len = rd_u32(r);

	if(r->err || len > r->len)
	{
		r->err = 1;
		*n = 0;
		return (const unsigned char *)"";
	}
	p = r->p;
	r->p += len;
	r->len -= len;
	*n = len;
	return p;
}

/* The attributes a client sends (OPEN, MKDIR, SETSTAT). */
typedef struct
{
	uint32_t flags;
	uint64_t size;
} attrs;

static void rd_attrs(rd *r, attrs *a)
{
	uint32_t n, i;
	size_t len;

	a->flags = rd_u32(r);
	a->size = 0;
	if(a->flags & SSH_FILEXFER_ATTR_SIZE) a->size = rd_u64(r);
	if(a->flags & SSH_FILEXFER_ATTR_UIDGID) { rd_u32(r); rd_u32(r); }
	if(a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) rd_u32(r);
	if(a->flags & SSH_FILEXFER_ATTR_ACMODTIME) { rd_u32(r); rd_u32(r); }
	if(a->flags & SSH_FILEXFER_ATTR_EXTENDED)
	{
		n = rd_u32(r);
		for(i = 0; i < n && !r->err; i++)
		{
			rd_string(r, &len);
			rd_string(r, &len);
		}
	}
}

/* A path from the client, made absolute and canonical: "." and ".."
*  resolved, doubled slashes dropped. 0, or -1 when it is too long or
*  holds a NUL. */
static int rd_path(rd *r, char *out)
{
	const unsigned char *p;
	size_t n, i, o;

	p = rd_string(r, &n);
	if(r->err || n + 2 >= TOS_PATH_MAX || memchr(p, 0, n)) return -1;

	i = 0;
	out[0] = '/';
	o = 1;
	while(i < n)
	{
		size_t start, len;

		while(i < n && p[i] == '/') i++;
		start = i;
		while(i < n && p[i] != '/') i++;
		len = i - start;
		if(len == 0 || (len == 1 && p[start] == '.')) continue;
		if(len == 2 && p[start] == '.' && p[start + 1] == '.')
		{
			/* Back to the slash before the last component; "/" stays. */
			size_t k = o - 1;

			while(k > 0 && out[k] != '/') k--;
			o = k == 0 ? 1 : k;
			continue;
		}
		if(o > 1) out[o++] = '/';
		memcpy(out + o, p + start, len);
		o += len;
	}
	out[o] = 0;
	return 0;
}

/* ------------------------------------------------------------------ */
/* Writing an answer                                                   */
/* ------------------------------------------------------------------ */

static void w_u8(sftpd *s, uint8_t v)
{
	if(s->outlen < OUT_MAX) s->out[s->outlen++] = v;
}

static void w_u32(sftpd *s, uint32_t v)
{
	w_u8(s, (uint8_t)(v >> 24));
	w_u8(s, (uint8_t)(v >> 16));
	w_u8(s, (uint8_t)(v >> 8));
	w_u8(s, (uint8_t)v);
}

static void w_u64(sftpd *s, uint64_t v)
{
	w_u32(s, (uint32_t)(v >> 32));
	w_u32(s, (uint32_t)v);
}

static void w_bytes(sftpd *s, const void *p, size_t n)
{
	if(n > OUT_MAX - s->outlen) n = OUT_MAX - s->outlen;
	memcpy(s->out + s->outlen, p, n);
	s->outlen += n;
}

static void w_string(sftpd *s, const void *p, size_t n)
{
	w_u32(s, (uint32_t)n);
	w_bytes(s, p, n);
}

static void w_cstring(sftpd *s, const char *str)
{
	w_string(s, str, strlen(str));
}

/* An answer is begun with its length left open and ended by filling it. */
static size_t begin(sftpd *s, uint8_t type)
{
	size_t at = s->outlen;

	w_u32(s, 0);
	w_u8(s, type);
	return at;
}

static void end(sftpd *s, size_t at)
{
	uint32_t n = (uint32_t)(s->outlen - at - 4);

	s->out[at]     = (unsigned char)(n >> 24);
	s->out[at + 1] = (unsigned char)(n >> 16);
	s->out[at + 2] = (unsigned char)(n >> 8);
	s->out[at + 3] = (unsigned char)n;
}

static void status(sftpd *s, uint32_t id, uint32_t code, const char *msg)
{
	size_t at = begin(s, SSH_FXP_STATUS);

	w_u32(s, id);
	w_u32(s, code);
	w_cstring(s, msg);
	w_cstring(s, "");                         /* language tag */
	end(s, at);
}

static void status_errno(sftpd *s, uint32_t id, int e)
{
	switch(e)
	{
	case ENOENT:
	case ENOTDIR:
		status(s, id, SSH_FX_NO_SUCH_FILE, "No such file");
		break;
	case EACCES:
	case EPERM:
	case EROFS:
		status(s, id, SSH_FX_PERMISSION_DENIED, "Permission denied");
		break;
	default:
		status(s, id, SSH_FX_FAILURE, strerror(e));
		break;
	}
}

static void status_ok(sftpd *s, uint32_t id, int rc)
{
	if(rc == 0) status(s, id, SSH_FX_OK, "Success");
	else status_errno(s, id, errno);
}

/* What stat() says, as SFTP's attributes. FAT has no owners: 0 and 0,
*  which OpenSSH's "ls -l" shows as the long name says, "root". */
static void w_attrs(sftpd *s, const struct stat *st)
{
	w_u32(s, SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_UIDGID |
	         SSH_FILEXFER_ATTR_PERMISSIONS | SSH_FILEXFER_ATTR_ACMODTIME);
	w_u64(s, (uint64_t)(unsigned long)st->st_size);
	w_u32(s, 0);
	w_u32(s, 0);
	w_u32(s, (uint32_t)st->st_mode);
	w_u32(s, (uint32_t)(st->st_atime ? st->st_atime : st->st_mtime));
	w_u32(s, (uint32_t)st->st_mtime);
}

/* "-rw-r--r--    1 root     root        12345 Dec 11 10:00 NAME", the
*  shape of OpenSSH's long names, which its sftp prints for "ls -l". */
static void longname(char *out, size_t cap, const char *name,
                     const struct stat *st)
{
	char mode[11], date[16];
	struct tm tm;
	time_t now = time(0), t = st->st_mtime;
	int i;
	static const char rwx[] = "rwxrwxrwx";

	mode[0] = S_ISDIR(st->st_mode) ? 'd' : '-';
	for(i = 0; i < 9; i++)
		mode[1 + i] = (st->st_mode & (0400 >> i)) ? rwx[i] : '-';
	mode[10] = 0;
	localtime_r(&t, &tm);
	if(t > now - 182L * 86400 && t < now + 86400)
		strftime(date, sizeof(date), "%b %e %H:%M", &tm);
	else
		strftime(date, sizeof(date), "%b %e  %Y", &tm);
	snprintf(out, cap, "%s    1 %-8s %-8s %8lu %s %s", mode, "root", "root",
	         (unsigned long)st->st_size, date, name);
}

/* ------------------------------------------------------------------ */
/* Handles                                                             */
/* ------------------------------------------------------------------ */

/* A handle on the wire is four bytes: the slot and its generation, so a
*  handle that was closed is not mistaken for the next one in its slot. */
static void w_handle(sftpd *s, uint32_t id, int slot)
{
	unsigned char b[4];
	size_t at = begin(s, SSH_FXP_HANDLE);
	uint32_t v = ((uint32_t)slot << 24) | (s->h[slot].gen & 0xffffff);

	b[0] = (unsigned char)(v >> 24);
	b[1] = (unsigned char)(v >> 16);
	b[2] = (unsigned char)(v >> 8);
	b[3] = (unsigned char)v;
	w_u32(s, id);
	w_string(s, b, 4);
	end(s, at);
}

static int new_handle(sftpd *s)
{
	int i;

	for(i = 0; i < HANDLES; i++)
		if(!s->h[i].used)
		{
			memset(&s->h[i], 0, sizeof(s->h[i]));
			s->h[i].used = 1;
			s->h[i].gen = ++s->gen;
			s->h[i].fd = -1;
			return i;
		}
	return -1;
}

static handle *rd_handle(sftpd *s, rd *r)
{
	size_t n;
	const unsigned char *p = rd_string(r, &n);
	uint32_t v;
	int slot;

	if(r->err || n != 4) return 0;
	v = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	    ((uint32_t)p[2] << 8) | p[3];
	slot = (int)(v >> 24);
	if(slot >= HANDLES || !s->h[slot].used ||
	   (s->h[slot].gen & 0xffffff) != (v & 0xffffff))
		return 0;
	return &s->h[slot];
}

static void close_handle(handle *h)
{
	if(h->fd >= 0) close(h->fd);
	if(h->dir) closedir(h->dir);
	free(h->path);
	memset(h, 0, sizeof(*h));
}

/* ------------------------------------------------------------------ */
/* The requests                                                        */
/* ------------------------------------------------------------------ */

static void do_open(sftpd *s, uint32_t id, rd *r)
{
	char path[TOS_PATH_MAX];
	struct stat st;
	uint32_t pf;
	attrs a;
	int flags, slot, fd;

	if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
	pf = rd_u32(r);
	rd_attrs(r, &a);
	if(r->err) { status(s, id, SSH_FX_BAD_MESSAGE, "bad message"); return; }

	if((pf & SSH_FXF_READ) && (pf & SSH_FXF_WRITE)) flags = O_RDWR;
	else if(pf & SSH_FXF_WRITE) flags = O_WRONLY;
	else flags = O_RDONLY;
	if(pf & SSH_FXF_APPEND) flags |= O_APPEND;
	if(pf & SSH_FXF_CREAT)  flags |= O_CREAT;
	if(pf & SSH_FXF_TRUNC)  flags |= O_TRUNC;
	if(pf & SSH_FXF_EXCL)   flags |= O_EXCL;

	if(stat(path, &st) == 0 && S_ISDIR(st.st_mode))
	{
		status(s, id, SSH_FX_FAILURE, "Is a directory");
		return;
	}
	slot = new_handle(s);
	if(slot < 0) { status(s, id, SSH_FX_FAILURE, "Too many open files"); return; }
	fd = open(path, flags | O_CLOEXEC, 0644);
	if(fd < 0)
	{
		status_errno(s, id, errno);
		s->h[slot].used = 0;
		return;
	}
	s->h[slot].fd = fd;
	w_handle(s, id, slot);
}

static void do_read(sftpd *s, uint32_t id, rd *r)
{
	handle *h = rd_handle(s, r);
	uint64_t off = rd_u64(r);
	uint32_t len = rd_u32(r);
	size_t at, lenat;
	ssize_t n;

	if(r->err || h == 0 || h->fd < 0) { status(s, id, SSH_FX_FAILURE, "bad handle"); return; }
	if(len > SFTP_CHUNK) len = SFTP_CHUNK;
	if(off > 0x7fffffffULL || lseek(h->fd, (off_t)off, SEEK_SET) < 0)
	{
		status(s, id, SSH_FX_EOF, "End of file");
		return;
	}
	/* Straight into the answer: DATA, id, then the string's length is
	*  filled in once read() has said how much there was. */
	at = begin(s, SSH_FXP_DATA);
	w_u32(s, id);
	lenat = s->outlen;
	w_u32(s, 0);
	n = read(h->fd, s->out + s->outlen, len);
	if(n <= 0)
	{
		int e = errno;

		s->outlen = at;
		if(n == 0) status(s, id, SSH_FX_EOF, "End of file");
		else status_errno(s, id, e);
		return;
	}
	s->outlen += (size_t)n;
	s->out[lenat]     = (unsigned char)(n >> 24);
	s->out[lenat + 1] = (unsigned char)(n >> 16);
	s->out[lenat + 2] = (unsigned char)(n >> 8);
	s->out[lenat + 3] = (unsigned char)n;
	end(s, at);
}

static void do_write(sftpd *s, uint32_t id, rd *r)
{
	handle *h = rd_handle(s, r);
	uint64_t off = rd_u64(r);
	size_t n, done = 0;
	const unsigned char *p = rd_string(r, &n);

	if(r->err || h == 0 || h->fd < 0) { status(s, id, SSH_FX_FAILURE, "bad handle"); return; }
	if(off > 0x7fffffffULL || lseek(h->fd, (off_t)off, SEEK_SET) < 0)
	{
		status(s, id, SSH_FX_FAILURE, "File too large");
		return;
	}
	while(done < n)
	{
		ssize_t w = write(h->fd, p + done, n - done);

		if(w <= 0)
		{
			status_errno(s, id, w < 0 ? errno : ENOSPC);
			return;
		}
		done += (size_t)w;
	}
	status(s, id, SSH_FX_OK, "Success");
}

static void do_stat(sftpd *s, uint32_t id, rd *r, int by_handle)
{
	char path[TOS_PATH_MAX];
	struct stat st;
	handle *h = 0;
	size_t at;
	int rc;

	if(by_handle)
	{
		h = rd_handle(s, r);
		if(h == 0) { status(s, id, SSH_FX_FAILURE, "bad handle"); return; }
		rc = h->fd >= 0 ? fstat(h->fd, &st) : stat(h->path, &st);
	}
	else
	{
		if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
		rc = stat(path, &st);
	}
	if(rc != 0) { status_errno(s, id, errno); return; }
	at = begin(s, SSH_FXP_ATTRS);
	w_u32(s, id);
	w_attrs(s, &st);
	end(s, at);
}

static void do_setstat(sftpd *s, uint32_t id, rd *r, int by_handle)
{
	char path[TOS_PATH_MAX];
	handle *h = 0;
	attrs a;
	int rc = 0;

	if(by_handle)
	{
		h = rd_handle(s, r);
		if(h == 0) { status(s, id, SSH_FX_FAILURE, "bad handle"); return; }
	}
	else if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
	rd_attrs(r, &a);
	if(r->err) { status(s, id, SSH_FX_BAD_MESSAGE, "bad message"); return; }
	/* The size is the one attribute FAT can be given. */
	if(a.flags & SSH_FILEXFER_ATTR_SIZE)
	{
		if(a.size > 0x7fffffffULL) { status(s, id, SSH_FX_FAILURE, "File too large"); return; }
		if(by_handle)
			rc = h->fd >= 0 ? ftruncate(h->fd, (off_t)a.size) : (errno = EISDIR, -1);
		else
			rc = truncate(path, (off_t)a.size);
	}
	status_ok(s, id, rc);
}

static void do_opendir(sftpd *s, uint32_t id, rd *r)
{
	char path[TOS_PATH_MAX];
	DIR *d;
	int slot;

	if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
	slot = new_handle(s);
	if(slot < 0) { status(s, id, SSH_FX_FAILURE, "Too many open files"); return; }
	d = opendir(path);
	if(d == 0)
	{
		status_errno(s, id, errno);
		s->h[slot].used = 0;
		return;
	}
	s->h[slot].dir = d;
	s->h[slot].path = strdup(path);
	if(s->h[slot].path == 0)
	{
		close_handle(&s->h[slot]);
		status(s, id, SSH_FX_FAILURE, "Out of memory");
		return;
	}
	w_handle(s, id, slot);
}

static void do_readdir(sftpd *s, uint32_t id, rd *r)
{
	handle *h = rd_handle(s, r);
	char full[TOS_PATH_MAX], ln[TOS_NAME_MAX + 80];
	struct dirent *e;
	struct stat st;
	size_t at, countat, start;
	uint32_t count = 0;

	if(h == 0 || h->dir == 0) { status(s, id, SSH_FX_FAILURE, "bad handle"); return; }
	start = s->outlen;
	at = begin(s, SSH_FXP_NAME);
	w_u32(s, id);
	countat = s->outlen;
	w_u32(s, 0);
	/* As many as fit into one answer comfortably; the client asks again
	*  until EOF. Each entry is at most a name, a long name and 32 bytes. */
	while(count < DIR_BATCH && s->outlen - start < ANSWER_MAX - 2 * (TOS_NAME_MAX + 120))
	{
		e = readdir(h->dir);
		if(e == 0) break;
		snprintf(full, sizeof(full), "%s%s%s", h->path,
		         strcmp(h->path, "/") ? "/" : "", e->d_name);
		if(stat(full, &st) != 0)
		{
			memset(&st, 0, sizeof(st));
			st.st_mode = (e->d_type == DT_DIR ? S_IFDIR | 0755 : S_IFREG | 0644);
		}
		longname(ln, sizeof(ln), e->d_name, &st);
		w_cstring(s, e->d_name);
		w_cstring(s, ln);
		w_attrs(s, &st);
		count++;
	}
	if(count == 0)
	{
		s->outlen = start;
		status(s, id, SSH_FX_EOF, "End of file");
		return;
	}
	s->out[countat]     = (unsigned char)(count >> 24);
	s->out[countat + 1] = (unsigned char)(count >> 16);
	s->out[countat + 2] = (unsigned char)(count >> 8);
	s->out[countat + 3] = (unsigned char)count;
	end(s, at);
}

static void do_realpath(sftpd *s, uint32_t id, rd *r)
{
	char path[TOS_PATH_MAX];
	size_t at;

	if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
	at = begin(s, SSH_FXP_NAME);
	w_u32(s, id);
	w_u32(s, 1);
	w_cstring(s, path);
	w_cstring(s, path);
	w_u32(s, 0);                              /* no attributes */
	end(s, at);
}

static void do_rename(sftpd *s, uint32_t id, rd *r, int posix)
{
	char from[TOS_PATH_MAX], to[TOS_PATH_MAX];
	struct stat st;

	if(rd_path(r, from) != 0 || rd_path(r, to) != 0)
	{
		status(s, id, SSH_FX_BAD_MESSAGE, "bad path");
		return;
	}
	/* Version 3's RENAME does not replace a file that is there (OpenSSH's
	*  server refuses too); posix-rename@openssh.com does. */
	if(!posix && stat(to, &st) == 0)
	{
		status(s, id, SSH_FX_FAILURE, "File exists");
		return;
	}
	status_ok(s, id, rename(from, to));
}

static void do_statvfs(sftpd *s, uint32_t id, rd *r)
{
	char path[TOS_PATH_MAX];
	struct statvfs v;
	size_t at;

	if(rd_path(r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); return; }
	if(statvfs(path, &v) != 0) { status_errno(s, id, errno); return; }
	at = begin(s, SSH_FXP_EXTENDED_REPLY);
	w_u32(s, id);
	w_u64(s, v.f_bsize);
	w_u64(s, v.f_frsize);
	w_u64(s, v.f_blocks);
	w_u64(s, v.f_bfree);
	w_u64(s, v.f_bavail);
	w_u64(s, v.f_files);
	w_u64(s, v.f_ffree);
	w_u64(s, v.f_favail);
	w_u64(s, v.f_fsid);
	w_u64(s, v.f_flag);
	w_u64(s, v.f_namemax);
	end(s, at);
}

static void do_extended(sftpd *s, uint32_t id, rd *r)
{
	size_t n;
	const unsigned char *name = rd_string(r, &n);
	handle *h;

#define IS(x) (n == sizeof(x) - 1 && memcmp(name, x, n) == 0)
	if(IS("posix-rename@openssh.com")) do_rename(s, id, r, 1);
	else if(IS("statvfs@openssh.com")) do_statvfs(s, id, r);
	else if(IS("fsync@openssh.com"))
	{
		h = rd_handle(s, r);
		if(h == 0 || h->fd < 0) status(s, id, SSH_FX_FAILURE, "bad handle");
		else status_ok(s, id, fsync(h->fd));
	}
	else
		status(s, id, SSH_FX_OP_UNSUPPORTED, "Operation unsupported");
#undef IS
}

static int handle_message(sftpd *s, const unsigned char *p, size_t len)
{
	char path[TOS_PATH_MAX];
	rd r;
	uint8_t type;
	uint32_t id;
	size_t at;
	handle *h;
	attrs a;

	r.p = p + 1;
	r.len = len - 1;
	r.err = 0;
	type = p[0];

	if(type == SSH_FXP_INIT)
	{
		/* The client's version; the answer is 3 whatever it says (a
		*  version 3 client is what every OpenSSH is), and the extensions
		*  this server has. */
		rd_u32(&r);
		s->version = SFTP_VERSION;
		at = begin(s, SSH_FXP_VERSION);
		w_u32(s, SFTP_VERSION);
		w_cstring(s, "posix-rename@openssh.com");
		w_cstring(s, "1");
		w_cstring(s, "statvfs@openssh.com");
		w_cstring(s, "2");
		w_cstring(s, "fsync@openssh.com");
		w_cstring(s, "1");
		end(s, at);
		return 0;
	}
	if(s->version == 0) return -1;            /* nothing before INIT */

	id = rd_u32(&r);
	if(r.err) return -1;

	switch(type)
	{
	case SSH_FXP_OPEN:     do_open(s, id, &r); break;
	case SSH_FXP_CLOSE:
		h = rd_handle(s, &r);
		if(h == 0) status(s, id, SSH_FX_FAILURE, "bad handle");
		else
		{
			close_handle(h);
			status(s, id, SSH_FX_OK, "Success");
		}
		break;
	case SSH_FXP_READ:     do_read(s, id, &r); break;
	case SSH_FXP_WRITE:    do_write(s, id, &r); break;
	case SSH_FXP_LSTAT:
	case SSH_FXP_STAT:     do_stat(s, id, &r, 0); break;
	case SSH_FXP_FSTAT:    do_stat(s, id, &r, 1); break;
	case SSH_FXP_SETSTAT:  do_setstat(s, id, &r, 0); break;
	case SSH_FXP_FSETSTAT: do_setstat(s, id, &r, 1); break;
	case SSH_FXP_OPENDIR:  do_opendir(s, id, &r); break;
	case SSH_FXP_READDIR:  do_readdir(s, id, &r); break;
	case SSH_FXP_REMOVE:
		if(rd_path(&r, path) != 0) status(s, id, SSH_FX_BAD_MESSAGE, "bad path");
		else status_ok(s, id, unlink(path));
		break;
	case SSH_FXP_MKDIR:
		if(rd_path(&r, path) != 0) { status(s, id, SSH_FX_BAD_MESSAGE, "bad path"); break; }
		rd_attrs(&r, &a);
		status_ok(s, id, mkdir(path, 0755));
		break;
	case SSH_FXP_RMDIR:
		if(rd_path(&r, path) != 0) status(s, id, SSH_FX_BAD_MESSAGE, "bad path");
		else status_ok(s, id, rmdir(path));
		break;
	case SSH_FXP_REALPATH: do_realpath(s, id, &r); break;
	case SSH_FXP_RENAME:   do_rename(s, id, &r, 0); break;
	case SSH_FXP_EXTENDED: do_extended(s, id, &r); break;
	default:
		/* READLINK, SYMLINK, and whatever a later version adds. */
		status(s, id, SSH_FX_OP_UNSUPPORTED, "Operation unsupported");
		break;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* The session's side                                                  */
/* ------------------------------------------------------------------ */

sftpd *sftpd_new(void)
{
	return calloc(1, sizeof(sftpd));
}

void sftpd_free(sftpd *s)
{
	int i;

	if(s == 0) return;
	for(i = 0; i < HANDLES; i++)
		if(s->h[i].used) close_handle(&s->h[i]);
	free(s);
}

size_t sftpd_room(sftpd *s)
{
	return IN_MAX - s->inlen;
}

void sftpd_input(sftpd *s, const void *p, size_t len)
{
	if(len > IN_MAX - s->inlen) len = IN_MAX - s->inlen;
	memcpy(s->in + s->inlen, p, len);
	s->inlen += len;
}

int sftpd_run(sftpd *s)
{
	uint32_t n;

	for(;;)
	{
		if(s->inlen < 4) return 0;
		n = ((uint32_t)s->in[0] << 24) | ((uint32_t)s->in[1] << 16) |
		    ((uint32_t)s->in[2] << 8) | s->in[3];
		if(n < 1 || n > SFTP_MSG_MAX) return -1;
		if(s->inlen < 4 + (size_t)n) return 0;

		/* Room for the largest answer first: sent bytes moved out of
		*  the way, and if that is not enough, the message waits. */
		if(s->outpos > 0)
		{
			memmove(s->out, s->out + s->outpos, s->outlen - s->outpos);
			s->outlen -= s->outpos;
			s->outpos = 0;
		}
		if(OUT_MAX - s->outlen < ANSWER_MAX) return 0;

		if(handle_message(s, s->in + 4, n) != 0) return -1;
		memmove(s->in, s->in + 4 + n, s->inlen - 4 - n);
		s->inlen -= 4 + n;
	}
}

const unsigned char *sftpd_output(sftpd *s, size_t *len)
{
	*len = s->outlen - s->outpos;
	return s->out + s->outpos;
}

void sftpd_sent(sftpd *s, size_t n)
{
	s->outpos += n;
	if(s->outpos >= s->outlen) s->outlen = s->outpos = 0;
}
