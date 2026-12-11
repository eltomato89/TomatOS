/* TomatOS - sftp: copy files to and from another machine over SSH
*  Desc: The SFTP client, on the SSH library (tomatos/ssh.h) and the
*        protocol's numbers in tomatos/sftp.h. docs/ssh.md is the guide.
*
*      sftp [-v] [-P port] [-i key] [-b batchfile] [-o option=value]
*           [user@]host
*
*  Connecting and logging in are ssh's own (tomatos/sshcli.h): the same
*  known hosts in /ETC/SSH/KNOWNHST, the same question about a new host
*  key, the same key and password prompt. Then "subsystem sftp" on a
*  session channel, and the commands:
*
*    ls [-l] [path]       cd path       pwd       lcd path      lpwd
*    get remote [local]   put local [remote]      mkdir path    rmdir path
*    rm path              rename old new          help          quit, exit
*
*  With -b the commands come from a file, each echoed after "sftp> " as
*  OpenSSH's sftp does; the first that fails ends the run with status 1,
*  unless it starts with "-". -b also means BatchMode: nothing is asked,
*  so the login has to work with the key.
*
*  ONE REQUEST AT A TIME. A get or put waits for each 32 KiB block's
*  answer before it asks for the next. OpenSSH's client keeps 64 in
*  flight, which matters across an ocean; between a machine and its
*  neighbour, or QEMU and its host, a round trip is a millisecond or two
*  and the simple loop is nearly as fast.
*/
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/abi.h>
#include <tomatos/sftp.h>
#include <tomatos/ssh.h>
#include <tomatos/sshcli.h>

#define REQUEST_SECONDS 120
#define LS_MAX          1024

static sshcli    opt;
static ssh_conn *conn;
static int       chan;
static char      rcwd[TOS_PATH_MAX] = "/";
static uint32_t  next_id = 1;

/* One message being built, and the last one received. */
static unsigned char obuf[SFTP_MSG_MAX + 4];
static size_t        olen;
static unsigned char ibuf[SFTP_MSG_MAX + 4];
static size_t        ilen;
static unsigned char msg[SFTP_MSG_MAX];
static size_t        msglen;

static void fatal(const char *what)
{
	fprintf(stderr, "sftp: %s\n", what);
	ssh_close(conn);
	exit(1);
}

/* ------------------------------------------------------------------ */
/* Messages                                                            */
/* ------------------------------------------------------------------ */

static void w_u8(uint8_t v)
{
	if(olen < sizeof(obuf)) obuf[olen++] = v;
}

static void w_u32(uint32_t v)
{
	w_u8((uint8_t)(v >> 24));
	w_u8((uint8_t)(v >> 16));
	w_u8((uint8_t)(v >> 8));
	w_u8((uint8_t)v);
}

static void w_u64(uint64_t v)
{
	w_u32((uint32_t)(v >> 32));
	w_u32((uint32_t)v);
}

static void w_string(const void *p, size_t n)
{
	w_u32((uint32_t)n);
	if(n > sizeof(obuf) - olen) n = sizeof(obuf) - olen;
	memcpy(obuf + olen, p, n);
	olen += n;
}

static void w_cstring(const char *s)
{
	w_string(s, strlen(s));
}

/* A request: its type and a new id; send() fills in the length. */
static uint32_t begin(uint8_t type)
{
	uint32_t id = next_id++;

	olen = 0;
	w_u32(0);
	w_u8(type);
	w_u32(id);
	return id;
}

static void send_msg(void)
{
	size_t done = 0;
	int rc;

	obuf[0] = (unsigned char)((olen - 4) >> 24);
	obuf[1] = (unsigned char)((olen - 4) >> 16);
	obuf[2] = (unsigned char)((olen - 4) >> 8);
	obuf[3] = (unsigned char)(olen - 4);
	opt.deadline = time(0) + REQUEST_SECONDS;
	while(done < olen)
	{
		rc = ssh_write(conn, chan, obuf + done, olen - done, 0);
		if(rc > 0) done += (size_t)rc;
		else if(rc == SSH_AGAIN) sshcli_wait(&opt, conn, "sending to the server");
		else fatal("the connection ended");
	}
}

/* The next whole message into msg, its type returned. What the server
*  says on stderr (it should say nothing) is shown. */
static int recv_msg(void)
{
	unsigned char err[256];
	uint32_t n;
	int rc;

	opt.deadline = time(0) + REQUEST_SECONDS;
	for(;;)
	{
		if(ilen >= 4)
		{
			n = ((uint32_t)ibuf[0] << 24) | ((uint32_t)ibuf[1] << 16) |
			    ((uint32_t)ibuf[2] << 8) | ibuf[3];
			if(n < 1 || n > SFTP_MSG_MAX) fatal("the server sent a broken message");
			if(ilen >= 4 + n)
			{
				memcpy(msg, ibuf + 4, n);
				msglen = n;
				memmove(ibuf, ibuf + 4 + n, ilen - 4 - n);
				ilen -= 4 + n;
				return msg[0];
			}
		}
		while((rc = ssh_read(conn, chan, err, sizeof(err), 1)) > 0)
			fwrite(err, 1, (size_t)rc, stderr);
		rc = ssh_read(conn, chan, ibuf + ilen, sizeof(ibuf) - ilen, 0);
		if(rc > 0) ilen += (size_t)rc;
		else if(rc == SSH_AGAIN) sshcli_wait(&opt, conn, "waiting for the server");
		else fatal("the connection ended");
	}
}

typedef struct
{
	const unsigned char *p;
	size_t               len;
	int                  err;
} rd;

static uint32_t rd_u32(rd *r)
{
	uint32_t v;

	if(r->err || r->len < 4) { r->err = 1; return 0; }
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

	if(r->err || len > r->len) { r->err = 1; *n = 0; return (const unsigned char *)""; }
	p = r->p;
	r->p += len;
	r->len -= len;
	*n = len;
	return p;
}

/* A string as text, cut at cap - 1. */
static void rd_text(rd *r, char *out, size_t cap)
{
	size_t n;
	const unsigned char *p = rd_string(r, &n);

	if(n >= cap) n = cap - 1;
	memcpy(out, p, n);
	out[n] = 0;
}

typedef struct
{
	uint32_t flags;
	uint64_t size;
	uint32_t perm;
	uint32_t mtime;
} attrs;

static void rd_attrs(rd *r, attrs *a)
{
	uint32_t n, i;
	size_t len;

	memset(a, 0, sizeof(*a));
	a->flags = rd_u32(r);
	if(a->flags & SSH_FILEXFER_ATTR_SIZE) a->size = rd_u64(r);
	if(a->flags & SSH_FILEXFER_ATTR_UIDGID) { rd_u32(r); rd_u32(r); }
	if(a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) a->perm = rd_u32(r);
	if(a->flags & SSH_FILEXFER_ATTR_ACMODTIME) { rd_u32(r); a->mtime = rd_u32(r); }
	if(a->flags & SSH_FILEXFER_ATTR_EXTENDED)
	{
		n = rd_u32(r);
		for(i = 0; i < n && !r->err; i++) { rd_string(r, &len); rd_string(r, &len); }
	}
}

/* The answer to request id: its type, with r positioned behind the id. */
static int answer(uint32_t id, rd *r)
{
	int type = recv_msg();

	r->p = msg + 1;
	r->len = msglen - 1;
	r->err = 0;
	if(rd_u32(r) != id || r->err) fatal("the server answered out of order");
	return type;
}

/* For a STATUS answer: the code, and the message printed for an error
*  (with what, the path, in front). */
static int status_of(rd *r, const char *what)
{
	char text[256];
	uint32_t code = rd_u32(r);

	rd_text(r, text, sizeof(text));
	ssh_printable(text, 0);                  /* the server's words */
	if(code != SSH_FX_OK && code != SSH_FX_EOF && what)
		fprintf(stderr, "%s: %s\n", what, text[0] ? text : "failed");
	return (int)code;
}

/* A request that answers with a STATUS: 0 for OK, -1 otherwise. */
static int simple(uint32_t id, const char *what)
{
	rd r;

	if(answer(id, &r) != SSH_FXP_STATUS) fatal("the server answered nonsense");
	return status_of(&r, what) == SSH_FX_OK ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

/* A remote path from what was typed: as it is when absolute, else under
*  the remote working directory.
*
*  rcwd is what the server said REALPATH was, and realpath_of() takes only
*  answers that leave room for the '/' put behind them -- but this is the
*  place that writes into out, so it does its own sums too, in signed
*  arithmetic: with size_t, a working directory one byte longer than
*  planned made "room" wrap round to four billion and the memcpy() below
*  run off the end of the caller's stack buffer, which is a server writing
*  into this program's stack. */
static void remote_path(const char *typed, char *out)
{
	long c = 0, t = (long)strlen(typed), room;

	if(typed[0] != '/')
	{
		c = (long)strlen(rcwd);
		if(c > TOS_PATH_MAX - 2) c = TOS_PATH_MAX - 2;
		memcpy(out, rcwd, (size_t)c);
		if(c == 0 || out[c - 1] != '/') out[c++] = '/';
	}
	/* A path longer than a path can be is cut; the server refuses it. */
	room = TOS_PATH_MAX - 1 - c;
	if(t > room) t = room;
	if(t < 0) t = 0;
	memcpy(out + c, typed, (size_t)t);
	out[c + t] = 0;
}

static const char *base_name(const char *p)
{
	const char *s = strrchr(p, '/');

	return s ? s + 1 : p;
}

static int do_stat(const char *path, attrs *a, const char *what)
{
	uint32_t id = begin(SSH_FXP_STAT);
	rd r;
	int type;

	w_cstring(path);
	send_msg();
	type = answer(id, &r);
	if(type == SSH_FXP_ATTRS)
	{
		rd_attrs(&r, a);
		return 0;
	}
	if(type == SSH_FXP_STATUS) status_of(&r, what);
	return -1;
}

/* REALPATH, the server's idea of the path.
*
*  What comes back becomes the working directory, and every relative path
*  is built on it (remote_path()), so it is checked as the thing it is
*  about to become: absolute, not empty, short enough that a '/' and a
*  name still fit in TOS_PATH_MAX, and nothing in it that is not a
*  printable character -- it is shown by pwd and in every message, and a
*  server has no business putting escape sequences on this terminal. A
*  real path on a real server passes all four; an answer that does not is
*  refused rather than cut, since a cut path is a different directory. */
static int realpath_of(const char *path, char *out)
{
	uint32_t id = begin(SSH_FXP_REALPATH);
	const unsigned char *p;
	size_t n, i;
	rd r;
	int type;

	w_cstring(path);
	send_msg();
	type = answer(id, &r);
	if(type == SSH_FXP_NAME && rd_u32(&r) >= 1)
	{
		p = rd_string(&r, &n);
		if(r.err) return -1;
		if(n == 0 || n > TOS_PATH_MAX - 2 || p[0] != '/')
		{
			fprintf(stderr, "%s: the server answered with an unusable path\n", path);
			return -1;
		}
		for(i = 0; i < n; i++)
			if(p[i] < 32 || p[i] == 127)
			{
				fprintf(stderr, "%s: the server answered with a path that "
				        "cannot be shown\n", path);
				return -1;
			}
		memcpy(out, p, n);
		out[n] = 0;
		return 0;
	}
	if(type == SSH_FXP_STATUS) status_of(&r, path);
	return -1;
}

/* OPEN or OPENDIR: the handle into h (at most 256 bytes), its length. */
static int open_handle(uint8_t type, const char *path, uint32_t pflags,
                       unsigned char *h, size_t *hlen)
{
	uint32_t id = begin(type);
	const unsigned char *p;
	rd r;
	int t;

	w_cstring(path);
	if(type == SSH_FXP_OPEN)
	{
		w_u32(pflags);
		if(pflags & SSH_FXF_CREAT)
		{
			w_u32(SSH_FILEXFER_ATTR_PERMISSIONS);
			w_u32(0644);
		}
		else
			w_u32(0);
	}
	send_msg();
	t = answer(id, &r);
	if(t == SSH_FXP_HANDLE)
	{
		p = rd_string(&r, hlen);
		if(r.err || *hlen > 256) fatal("the server sent a broken handle");
		memcpy(h, p, *hlen);
		return 0;
	}
	if(t == SSH_FXP_STATUS) status_of(&r, path);
	return -1;
}

static void close_handle(const unsigned char *h, size_t hlen)
{
	uint32_t id = begin(SSH_FXP_CLOSE);

	w_string(h, hlen);
	send_msg();
	simple(id, 0);
}

/* ------------------------------------------------------------------ */
/* The commands                                                        */
/* ------------------------------------------------------------------ */

typedef struct
{
	char *name;
	char *longname;
} entry;

static int by_name(const void *a, const void *b)
{
	return strcmp(((const entry *)a)->name, ((const entry *)b)->name);
}

static int cmd_ls(int argc, char **argv)
{
	char path[TOS_PATH_MAX], name[TOS_NAME_MAX + 1], ln[512];
	unsigned char h[256];
	size_t hlen;
	entry *list;
	int n = 0, i, longform = 0, a = 1, type, rc = 0;
	uint32_t id, count, k;
	attrs at;
	rd r;

	if(a < argc && strcmp(argv[a], "-l") == 0) { longform = 1; a++; }
	remote_path(a < argc ? argv[a] : ".", path);
	if(open_handle(SSH_FXP_OPENDIR, path, 0, h, &hlen) != 0)
	{
		/* Not a directory: one file, as ls does. */
		if(do_stat(path, &at, 0) == 0)
		{
			printf("%s\n", a < argc ? argv[a] : path);
			return 0;
		}
		return -1;
	}
	list = malloc(LS_MAX * sizeof(entry));
	if(list == 0) fatal("out of memory");
	for(;;)
	{
		id = begin(SSH_FXP_READDIR);
		w_string(h, hlen);
		send_msg();
		type = answer(id, &r);
		if(type == SSH_FXP_STATUS)
		{
			if(status_of(&r, path) != SSH_FX_EOF) rc = -1;
			break;
		}
		if(type != SSH_FXP_NAME) fatal("the server answered nonsense");
		count = rd_u32(&r);
		for(k = 0; k < count && !r.err; k++)
		{
			/* Names are only printed here, so they are made printable:
			*  a file name on the server may hold anything but '/'. */
			rd_text(&r, name, sizeof(name));
			rd_text(&r, ln, sizeof(ln));
			ssh_printable(name, 0);
			ssh_printable(ln, 0);
			rd_attrs(&r, &at);
			if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0 || n >= LS_MAX)
				continue;
			list[n].name = strdup(name);
			list[n].longname = strdup(ln);
			if(list[n].name && list[n].longname) n++;
		}
		if(r.err) fatal("the server sent a broken listing");
	}
	close_handle(h, hlen);
	qsort(list, (size_t)n, sizeof(entry), by_name);
	for(i = 0; i < n; i++)
	{
		printf("%s\n", longform ? list[i].longname : list[i].name);
		free(list[i].name);
		free(list[i].longname);
	}
	free(list);
	return rc;
}

static int cmd_cd(int argc, char **argv)
{
	char path[TOS_PATH_MAX], real[TOS_PATH_MAX];
	attrs a;

	remote_path(argc > 1 ? argv[1] : "/", path);
	if(realpath_of(path, real) != 0 || do_stat(real, &a, real) != 0) return -1;
	if((a.flags & SSH_FILEXFER_ATTR_PERMISSIONS) && !S_ISDIR(a.perm))
	{
		fprintf(stderr, "Can't change directory: \"%s\" is not a directory\n", real);
		return -1;
	}
	strcpy(rcwd, real);
	return 0;
}

static int cmd_get(int argc, char **argv)
{
	char path[TOS_PATH_MAX];
	const char *local;
	unsigned char h[256];
	size_t hlen, n;
	const unsigned char *data;
	uint64_t off = 0;
	uint32_t id;
	int fd, type, rc = 0;
	rd r;

	if(argc < 2) { fprintf(stderr, "get: which file?\n"); return -1; }
	remote_path(argv[1], path);
	local = argc > 2 ? argv[2] : base_name(path);
	if(open_handle(SSH_FXP_OPEN, path, SSH_FXF_READ, h, &hlen) != 0) return -1;
	fd = open(local, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if(fd < 0)
	{
		fprintf(stderr, "%s: %s\n", local, strerror(errno));
		close_handle(h, hlen);
		return -1;
	}
	printf("Fetching %s to %s\n", path, local);
	for(;;)
	{
		id = begin(SSH_FXP_READ);
		w_string(h, hlen);
		w_u64(off);
		w_u32(SFTP_CHUNK);
		send_msg();
		type = answer(id, &r);
		if(type == SSH_FXP_STATUS)
		{
			if(status_of(&r, path) != SSH_FX_EOF) rc = -1;
			break;
		}
		if(type != SSH_FXP_DATA) fatal("the server answered nonsense");
		data = rd_string(&r, &n);
		if(r.err || n == 0) fatal("the server sent broken data");
		if(write(fd, data, n) != (ssize_t)n)
		{
			fprintf(stderr, "%s: %s\n", local, strerror(errno));
			rc = -1;
			break;
		}
		off += n;
	}
	if(close(fd) != 0 && rc == 0)
	{
		fprintf(stderr, "%s: %s\n", local, strerror(errno));
		rc = -1;
	}
	close_handle(h, hlen);
	if(rc == 0) printf("%lu bytes\n", (unsigned long)off);
	return rc;
}

static int cmd_put(int argc, char **argv)
{
	char path[TOS_PATH_MAX];
	static unsigned char block[SFTP_CHUNK];
	unsigned char h[256];
	size_t hlen;
	uint64_t off = 0;
	uint32_t id;
	ssize_t n;
	int fd, rc = 0;

	if(argc < 2) { fprintf(stderr, "put: which file?\n"); return -1; }
	fd = open(argv[1], O_RDONLY);
	if(fd < 0)
	{
		fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
		return -1;
	}
	remote_path(argc > 2 ? argv[2] : base_name(argv[1]), path);
	if(open_handle(SSH_FXP_OPEN, path, SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC,
	               h, &hlen) != 0)
	{
		close(fd);
		return -1;
	}
	printf("Uploading %s to %s\n", argv[1], path);
	while((n = read(fd, block, sizeof(block))) > 0)
	{
		id = begin(SSH_FXP_WRITE);
		w_string(h, hlen);
		w_u64(off);
		w_string(block, (size_t)n);
		send_msg();
		if(simple(id, path) != 0) { rc = -1; break; }
		off += (uint64_t)n;
	}
	if(n < 0)
	{
		fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
		rc = -1;
	}
	close(fd);
	close_handle(h, hlen);
	if(rc == 0) printf("%lu bytes\n", (unsigned long)off);
	return rc;
}

/* mkdir, rmdir, rm: one path, one STATUS. */
static int path_op(int argc, char **argv, uint8_t type)
{
	char path[TOS_PATH_MAX];
	uint32_t id;

	if(argc < 2) { fprintf(stderr, "%s: which path?\n", argv[0]); return -1; }
	remote_path(argv[1], path);
	id = begin(type);
	w_cstring(path);
	if(type == SSH_FXP_MKDIR) w_u32(0);
	send_msg();
	return simple(id, path);
}

static int cmd_rename(int argc, char **argv)
{
	char from[TOS_PATH_MAX], to[TOS_PATH_MAX];
	uint32_t id;

	if(argc < 3) { fprintf(stderr, "rename: old and new name?\n"); return -1; }
	remote_path(argv[1], from);
	remote_path(argv[2], to);
	id = begin(SSH_FXP_RENAME);
	w_cstring(from);
	w_cstring(to);
	send_msg();
	return simple(id, from);
}

static void help(void)
{
	printf("ls [-l] [path]       list a remote directory\n"
	       "cd path              change the remote directory\n"
	       "pwd                  show the remote directory\n"
	       "lcd path             change the local directory\n"
	       "lpwd                 show the local directory\n"
	       "get remote [local]   copy a file from the remote machine\n"
	       "put local [remote]   copy a file to the remote machine\n"
	       "mkdir path           make a remote directory\n"
	       "rmdir path           remove a remote directory\n"
	       "rm path              remove a remote file\n"
	       "rename old new       rename a remote file\n"
	       "quit, exit, bye      end the session\n");
}

/* Words of a line: blanks separate, "..." keeps blanks. At most max. */
static int split(char *line, char **argv, int max)
{
	int n = 0;
	char *p = line, *o;

	while(*p && n < max)
	{
		while(*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if(*p == 0) break;
		argv[n++] = o = p;
		while(*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
		{
			if(*p == '"')
			{
				p++;
				while(*p && *p != '"') *o++ = *p++;
				if(*p == '"') p++;
			}
			else
				*o++ = *p++;
		}
		if(*p) p++;
		*o = 0;
	}
	return n;
}

/* One command line: 0, -1 when it failed, 1 to quit. */
static int run(char *line)
{
	char *argv[8], buf[TOS_PATH_MAX];
	int argc = split(line, argv, 8);

	if(argc == 0 || argv[0][0] == '#') return 0;
	if(!strcmp(argv[0], "quit") || !strcmp(argv[0], "exit") || !strcmp(argv[0], "bye"))
		return 1;
	if(!strcmp(argv[0], "ls") || !strcmp(argv[0], "dir")) return cmd_ls(argc, argv);
	if(!strcmp(argv[0], "cd")) return cmd_cd(argc, argv);
	if(!strcmp(argv[0], "pwd"))
	{
		printf("Remote working directory: %s\n", rcwd);
		return 0;
	}
	if(!strcmp(argv[0], "lcd"))
	{
		if(chdir(argc > 1 ? argv[1] : "/") != 0)
		{
			fprintf(stderr, "lcd: %s: %s\n", argc > 1 ? argv[1] : "/", strerror(errno));
			return -1;
		}
		return 0;
	}
	if(!strcmp(argv[0], "lpwd"))
	{
		printf("Local working directory: %s\n", getcwd(buf, sizeof(buf)) ? buf : "?");
		return 0;
	}
	if(!strcmp(argv[0], "get")) return cmd_get(argc, argv);
	if(!strcmp(argv[0], "put")) return cmd_put(argc, argv);
	if(!strcmp(argv[0], "mkdir")) return path_op(argc, argv, SSH_FXP_MKDIR);
	if(!strcmp(argv[0], "rmdir")) return path_op(argc, argv, SSH_FXP_RMDIR);
	if(!strcmp(argv[0], "rm")) return path_op(argc, argv, SSH_FXP_REMOVE);
	if(!strcmp(argv[0], "rename")) return cmd_rename(argc, argv);
	if(!strcmp(argv[0], "help") || !strcmp(argv[0], "?"))
	{
		help();
		return 0;
	}
	fprintf(stderr, "Invalid command: %s (\"help\" lists them)\n", argv[0]);
	return -1;
}

/* ------------------------------------------------------------------ */
/* The start                                                           */
/* ------------------------------------------------------------------ */

static void start_sftp(void)
{
	char home[TOS_PATH_MAX];
	int rc, ticket, type;

	chan = ssh_channel_open(conn, "session", 0, 0);
	if(chan < 0) fatal("cannot open a session");
	while((rc = ssh_channel_ready(conn, chan)) == SSH_AGAIN)
		sshcli_wait(&opt, conn, "opening a session");
	if(rc != 0) fatal("the server refused a session");
	ticket = ssh_channel_subsystem(conn, chan, "sftp");
	if(ticket < 0) fatal("cannot ask for the sftp subsystem");
	while((rc = ssh_channel_result(conn, chan, ticket)) == SSH_AGAIN)
		sshcli_wait(&opt, conn, "starting sftp");
	if(rc != 0) fatal("the server has no sftp subsystem");

	olen = 0;
	w_u32(0);
	w_u8(SSH_FXP_INIT);
	w_u32(SFTP_VERSION);
	send_msg();
	type = recv_msg();
	if(type != SSH_FXP_VERSION) fatal("the server does not speak SFTP");
	if(opt.verbose && msglen >= 5)
		fprintf(stderr, "sftp: server speaks SFTP version %u\n",
		        ((unsigned)msg[1] << 24) | ((unsigned)msg[2] << 16) |
		        ((unsigned)msg[3] << 8) | msg[4]);
	if(realpath_of(".", home) == 0) strcpy(rcwd, home);
}

static void usage(void)
{
	fprintf(stderr, "usage: sftp [-v] [-P port] [-i key] [-b batchfile] "
	        "[-o option=value] [user@]host\n");
	exit(1);
}

int main(int argc, char **argv)
{
	char line[1024];
	const char *batch = 0;
	FILE *in = stdin;
	int i, rc, failed = 0;

	sshcli_init(&opt, "sftp");
	for(i = 1; i < argc && argv[i][0] == '-'; i++)
	{
		const char *a = argv[i], *val;

		if(a[1] == 0 || a[2] != 0) usage();
		if(a[1] == 'v') { opt.verbose = 1; continue; }
		if(i + 1 >= argc) usage();
		val = argv[++i];
		switch(a[1])
		{
		case 'P': opt.port = atoi(val); break;
		case 'i': opt.identity = val; opt.identity_given = 1; break;
		case 'b': batch = val; break;
		case 'o': if(sshcli_option(&opt, val) != 0) exit(1); break;
		default: usage();
		}
	}
	if(i != argc - 1 || opt.port <= 0 || opt.port > 65535) usage();
	sshcli_target(&opt, argv[i]);

	if(batch)
	{
		in = fopen(batch, "r");
		if(in == 0)
		{
			fprintf(stderr, "sftp: %s: %s\n", batch, strerror(errno));
			return 1;
		}
		opt.batch = 1;                       /* as OpenSSH: never ask */
	}

	conn = sshcli_connect(&opt);
	if(conn == 0) return 255;
	start_sftp();
	if(!batch) printf("Connected to %s.\n", opt.host);

	for(;;)
	{
		int ignore = 0;
		char *cmd = line;

		if(!batch) { printf("sftp> "); fflush(stdout); }
		if(fgets(line, sizeof(line), in) == 0) break;
		if(batch)
		{
			line[strcspn(line, "\r\n")] = 0;
			if(line[0] == 0) continue;
			printf("sftp> %s\n", line);
			fflush(stdout);
		}
		if(cmd[0] == '-') { ignore = 1; cmd++; }
		rc = run(cmd);
		fflush(stdout);
		if(rc > 0) break;
		if(rc < 0 && batch && !ignore)
		{
			failed = 1;
			break;
		}
	}
	if(batch) fclose(in);
	ssh_channel_eof(conn, chan);
	ssh_channel_close(conn, chan);
	ssh_close(conn);
	return failed ? 1 : 0;
}
