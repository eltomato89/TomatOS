/* TomatOS - sshd: the SSH server
*  Desc: Lets another machine log into this one: a shell on a
*        pseudo-terminal, a command, or SFTP. docs/ssh.md is the guide.
*
*      sshd            start the server in the background, and return
*      sshd -D         the server, in the foreground (how the boot runs it)
*      sshd -d         the same, saying more about every connection
*      sshd -P         set the login password (asked twice, not shown)
*      sshd -i         one connection on descriptor 0 (the server's own)
*
*  ------------------------------------------------------------------------
*  One process per connection
*  ------------------------------------------------------------------------
*  The server proper -- the listener -- is small and does nothing but
*  accept: every connection it accepts is handed to a new process, "sshd
*  -i", with the socket as its descriptor 0, and the listener goes back to
*  waiting. That is inetd's shape and OpenSSH's (which re-executes itself
*  per connection since 9.8), and on TomatOS it is the only shape there
*  is: no fork(), so a process cannot become two halfway through, and
*  spawnv() starting the program afresh with a descriptor installed is
*  exactly what is needed. It also means that a session that crashes, or
*  that a hostile client drives into a corner, takes nothing but itself
*  down; the listener holds no secret beyond the host key and parses no
*  byte any client sends.
*
*  At most SSHD_SESSIONS connections are served at once, and at most
*  SSHD_PREAUTH of them not logged in yet (admit() says why, and what
*  happens when one address crowds the others out). A connection that
*  finds no place waits up to two seconds for one, in the listener's hands
*  and without holding the listener up; then it is told so in one line
*  ("too many sessions") and closed: leaving it unaccepted would fill the
*  backlog and leave the person at the other end waiting for a timeout
*  instead. Each session tells the listener through a pipe when its
*  client has logged in, and the pipe's end says the session is over --
*  there is no SIGCHLD to say when.
*
*  Sizes, for the 64 MiB a TomatOS machine may have: a session is its own
*  process with the connection (about 110 KiB of packet buffers), 64 KiB
*  per channel, 36 KiB of TCP buffers in the kernel, and the shell it
*  starts; four of them take well under 4 MiB together.
*
*  ------------------------------------------------------------------------
*  At boot
*  ------------------------------------------------------------------------
*  "sshd = on" in /ETC/SYSTEM.CFG makes the kernel start "sshd -D" before
*  the desktop (src/kernel/shell.c, run_sshd()). It is started like every
*  program the kernel starts -- a session of its own, the console on 0, 1
*  and 2 -- never waited for, and never reads the console: it only writes
*  its short lines there, which the serial port carries too. It then waits
*  for the network to have an address (DHCP may take a few seconds; after
*  two minutes it listens all the same, on whatever address comes later),
*  makes the host key if there is none, and listens.
*
*  The host key is /ETC/SSH/HOSTKEY, an Ed25519 key in OpenSSH's format,
*  made the first time the server starts -- which on the boot RAM disk
*  (a USB stick the kernel cannot reach) is every boot, since nothing
*  written there survives; the log says so, so that the "host key has
*  changed" warning on the client is not a surprise. Making it waits for
*  the kernel's random generator to be seeded (getentropy() does that by
*  itself).
*/
#define _GNU_SOURCE 1         /* pipe2() */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/sys.h>
#include <tomatos/sshcli.h>

#include "sshd.h"

#define SSHD_SESSIONS   4
#define SSHD_PREAUTH    2               /* of them not logged in yet     */
#define SSHD_BACKLOG    4
/* How long the server waits for the network's address before listening
*  without knowing it. */
#define ADDRESS_WAIT_S  120

int sshd_debug;

extern char **environ;

/* ------------------------------------------------------------------ */
/* The log                                                             */
/* ------------------------------------------------------------------ */

static void vlog(const char *fmt, va_list ap)
{
	char line[256];
	int n = snprintf(line, sizeof(line), "sshd: ");

	n += vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
	if(n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
	line[n++] = '\n';
	/* One write(), so that two sessions' lines never interleave. */
	write(2, line, (size_t)n);
}

void sshd_log(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vlog(fmt, ap);
	va_end(ap);
}

void sshd_dbg(const char *fmt, ...)
{
	va_list ap;

	if(!sshd_debug) return;
	va_start(ap, fmt);
	vlog(fmt, ap);
	va_end(ap);
}

/* ------------------------------------------------------------------ */
/* The settings: /ETC/SSH/SSHD.CFG                                     */
/* ------------------------------------------------------------------ */

static char *trim(char *s)
{
	char *e;

	while(*s == ' ' || *s == '\t') s++;
	e = s + strlen(s);
	while(e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
		*--e = 0;
	return s;
}

/* The same lines as /ETC/SYSTEM.CFG: "key = value", "#" comments. A line
*  that cannot be used is reported and costs that line only. */
int sshd_config_read(sshd_config *cfg)
{
	char buf[512], *key, *value, *eq;
	FILE *f;
	int line = 0;

	memset(cfg, 0, sizeof(*cfg));
	strcpy(cfg->user, SSHD_USER_DEFAULT);
	cfg->port = 22;

	f = fopen(SSHD_CONFIG, "r");
	if(f == 0) return errno == ENOENT ? 0 : -1;
	while(fgets(buf, sizeof(buf), f))
	{
		line++;
		key = trim(buf);
		if(*key == 0 || *key == '#') continue;
		eq = strchr(key, '=');
		if(eq == 0)
		{
			sshd_log("%s: line %d: no \"=\", ignored", SSHD_CONFIG, line);
			continue;
		}
		*eq = 0;
		value = trim(eq + 1);
		key = trim(key);
		if(strcmp(key, "user") == 0)
		{
			if(*value == 0 || strlen(value) >= sizeof(cfg->user))
				sshd_log("%s: line %d: not a user name, ignored", SSHD_CONFIG, line);
			else
				strcpy(cfg->user, value);
		}
		else if(strcmp(key, "port") == 0)
		{
			int p = atoi(value);

			if(p <= 0 || p > 65535)
				sshd_log("%s: line %d: not a port, ignored", SSHD_CONFIG, line);
			else
				cfg->port = p;
		}
		else if(strcmp(key, "password") == 0)
		{
			if(strcmp(value, "none") == 0)
				cfg->password[0] = 0;
			else if(strncmp(value, "$argon2", 7) != 0 ||
			        strlen(value) >= sizeof(cfg->password))
				sshd_log("%s: line %d: not a password hash (\"sshd -P\" "
				         "makes one), ignored", SSHD_CONFIG, line);
			else
				strcpy(cfg->password, value);
		}
		else
			sshd_log("%s: line %d: unknown setting \"%s\", ignored",
			         SSHD_CONFIG, line, key);
	}
	fclose(f);
	return 0;
}

/* sshd -P: a new password hash into the file. The file is rewritten with
*  every other line as it was -- comments included -- and the password
*  line replaced, or added at the end; through a temporary file and a
*  rename(), so that a machine that loses power meanwhile has the old file
*  or the new one, never half of one. */
static int set_password(void)
{
	char pw[256], again[256], hash[SSH_PASSWORD_HASH_MAX], buf[512];
	const char *tmp = SSHD_DIR "/SSHD.NEW";
	sshd_config cfg;
	FILE *in, *out;
	int rc, done = 0;

	if(sshd_config_read(&cfg) != 0)
	{
		fprintf(stderr, "sshd: %s: %s\n", SSHD_CONFIG, strerror(errno));
		return 1;
	}
	printf("A password for %s, the user who may log in over SSH.\n", cfg.user);
	/* Both buffers are wiped on every way out, with ssh_wipe(): a
	*  memset() of memory that is not read again may be dropped by the
	*  compiler, and the ways out that failed used to skip it. */
	if(sshcli_ask("New password: ", pw, sizeof(pw), 1) <= 0 ||
	   sshcli_ask("Again: ", again, sizeof(again), 1) < 0)
	{
		ssh_wipe(pw, sizeof(pw));
		ssh_wipe(again, sizeof(again));
		fprintf(stderr, "sshd: no password given, nothing changed\n");
		return 1;
	}
	rc = strcmp(pw, again);
	ssh_wipe(again, sizeof(again));
	if(rc != 0)
	{
		ssh_wipe(pw, sizeof(pw));
		fprintf(stderr, "sshd: the two did not match, nothing changed\n");
		return 1;
	}
	rc = ssh_password_hash(pw, hash, sizeof(hash));
	ssh_wipe(pw, sizeof(pw));
	if(rc < 0)
	{
		fprintf(stderr, "sshd: cannot hash the password: %s\n", ssh_strerror(rc));
		return 1;
	}

	mkdir(SSHD_DIR, 0755);
	out = fopen(tmp, "w");
	if(out == 0)
	{
		fprintf(stderr, "sshd: %s: %s\n", tmp, strerror(errno));
		return 1;
	}
	in = fopen(SSHD_CONFIG, "r");
	if(in)
	{
		while(fgets(buf, sizeof(buf), in))
		{
			char *k = buf;

			while(*k == ' ' || *k == '\t') k++;
			if(strncmp(k, "password", 8) == 0 &&
			   (k[8] == ' ' || k[8] == '\t' || k[8] == '='))
			{
				if(!done) fprintf(out, "password = %s\n", hash);
				done = 1;
				continue;
			}
			fputs(buf, out);
		}
		fclose(in);
	}
	else
		fprintf(out, "# TomatOS SSH server settings (docs/ssh.md)\n"
		             "user = %s\n", cfg.user);
	if(!done) fprintf(out, "password = %s\n", hash);
	if(fclose(out) != 0 || rename(tmp, SSHD_CONFIG) != 0)
	{
		fprintf(stderr, "sshd: cannot write %s: %s\n", SSHD_CONFIG, strerror(errno));
		unlink(tmp);
		return 1;
	}
	printf("sshd: password for %s set in %s\n", cfg.user, SSHD_CONFIG);
	return 0;
}

/* ------------------------------------------------------------------ */
/* The host key                                                        */
/* ------------------------------------------------------------------ */

/* 1 when the mounted volume is the boot RAM disk: what is written to it
*  is gone at the next boot. */
static int on_ram_disk(void)
{
	tos_ki_block b;
	uint32_t i;

	for(i = 0; i < 16; i++)
	{
		if(tos_kinfo(TOS_KI_BLOCK, i, &b, sizeof(b)) <= 0) break;
		if(b.flags & TOS_KI_BLK_MOUNTED) return (b.flags & TOS_KI_BLK_RAM) != 0;
	}
	return 0;
}

/* Loads the host key, making one first if there is none. Says its
*  fingerprint, which is what a person compares with the one their client
*  shows at the first login. 0 or -1. */
static int host_key(void)
{
	ssh_privkey k;
	char fp[SSH_FINGERPRINT_LEN], comment[96];
	struct utsname u;
	int rc;

	rc = ssh_key_load(SSHD_HOSTKEY, &k);
	if(rc == -ENOENT)
	{
		snprintf(comment, sizeof(comment), "root@%s",
		         uname(&u) == 0 ? u.nodename : "tomatos");
		mkdir(SSHD_DIR, 0755);
		/* getentropy() waits for the generator to be seeded. */
		rc = ssh_key_generate(&k, comment);
		if(rc == 0) rc = ssh_key_save(SSHD_HOSTKEY, &k);
		if(rc != 0)
		{
			sshd_log("cannot make a host key in %s: %s", SSHD_HOSTKEY,
			         ssh_strerror(rc));
			return -1;
		}
		ssh_pubkey_save(SSHD_HOSTPUB, &k.pub, comment);
		if(on_ram_disk())
			sshd_log("new host key in %s -- on the boot RAM disk, so a new "
			         "one every boot", SSHD_HOSTKEY);
		else
			sshd_log("new host key in %s", SSHD_HOSTKEY);
	}
	else if(rc != 0)
	{
		sshd_log("cannot read the host key %s: %s", SSHD_HOSTKEY, ssh_strerror(rc));
		return -1;
	}
	ssh_pubkey_fingerprint(&k.pub, fp, sizeof(fp));
	sshd_log("host key %s %s", ssh_pubkey_short_name(&k.pub), fp);
	ssh_key_wipe(&k);
	return 0;
}

/* ------------------------------------------------------------------ */
/* The listener                                                        */
/* ------------------------------------------------------------------ */

/* The interface's address once it has one; 0 after ADDRESS_WAIT_S, or at
*  once with no network card at all. */
static uint32_t wait_for_address(void)
{
	tos_ki_netif n;
	int waited;

	for(waited = 0; waited < ADDRESS_WAIT_S; waited++)
	{
		if(tos_kinfo(TOS_KI_NETIF, 0, &n, sizeof(n)) <= 0) return 0;
		if(n.ip != 0) return n.ip;
		sleep(1);
	}
	return 0;
}

static int open_listener(int port)
{
	struct sockaddr_in sa;
	int fd, one = 1;

	fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if(fd < 0) return -1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	memset(&sa, 0, sizeof(sa));
	sa.sin_family      = AF_INET;
	sa.sin_port        = htons((uint16_t)port);
	sa.sin_addr.s_addr = htonl(INADDR_ANY);
	if(bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	   listen(fd, SSHD_BACKLOG) != 0)
	{
		int e = errno;

		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static void endpoint(const struct sockaddr_in *sa, char *out, size_t cap)
{
	char ip[INET_ADDRSTRLEN];

	inet_ntop(AF_INET, &sa->sin_addr, ip, sizeof(ip));
	snprintf(out, cap, "%s:%u", ip, (unsigned)ntohs(sa->sin_port));
}

/* ------------------------------------------------------------------ */
/* The sessions the listener keeps track of                            */
/* ------------------------------------------------------------------ */

/* Each session process gets the write end of a pipe as its descriptor 1
*  -- its status line to the listener -- and the listener keeps the read
*  end (session.c, tell_listener()). The session writes one byte, 'A',
*  once its client has logged in; the end of the pipe, which comes when
*  the session closes it on its way out or when the process ends however
*  it ends, says the slot is free. That is what tells a connection that
*  has not logged in yet from one that has, which the limits below need,
*  and it frees a slot the moment the session is over rather than at the
*  next waitpid(). The processes' exit records are still collected, with
*  waitpid(-1, WNOHANG), only so that they do not pile up. */
typedef struct
{
	int      pid;                  /* 0: the slot is free                  */
	int      fd;                   /* the status pipe's read end           */
	int      authed;               /* the 'A' came                         */
	uint32_t ip;                   /* the client's address                 */
	long     since;                /* when it started, monotonic ms        */
} slot;

static slot slots[SSHD_SESSIONS];

static long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void slot_free(slot *s)
{
	if(s->fd >= 0) close(s->fd);
	memset(s, 0, sizeof(*s));
	s->fd = -1;
}

/* Reads what the sessions said: 'A' for logged in, the end for gone. */
static void read_status(void)
{
	char b[16];
	int i, k, n;

	for(i = 0; i < SSHD_SESSIONS; i++)
	{
		slot *s = &slots[i];

		if(s->pid == 0) continue;
		for(;;)
		{
			n = (int)read(s->fd, b, sizeof(b));
			if(n > 0)
			{
				for(k = 0; k < n; k++)
					if(b[k] == 'A') s->authed = 1;
				continue;
			}
			if(n < 0 && errno == EAGAIN) break;
			sshd_dbg("session process %d ended", s->pid);
			slot_free(s);
			break;
		}
	}
	/* The exit records, only so that they do not pile up. */
	while(waitpid(-1, &n, WNOHANG) > 0)
		;
}

/* A slot for a new connection from ip, or -1.
*
*  AT MOST SSHD_SESSIONS AT ONCE, AT MOST SSHD_PREAUTH OF THEM NOT LOGGED
*  IN. Connecting costs nothing and a connection that never logs in holds
*  a process and a TCP slot until the session's own deadlines end it
*  (session.c: 20 seconds for the key exchange, 60 to log in). Without a
*  separate limit, four such connections -- anybody's, from anywhere --
*  shut out the owner until they time out, and a script reconnecting
*  every minute does it for ever. With it, sessions that are logged in
*  always keep SSHD_SESSIONS - SSHD_PREAUTH places, and only the login
*  queue can be crowded.
*
*  ONE ADDRESS DOES NOT HOLD THE WHOLE QUEUE AGAINST ANOTHER. When the
*  queue is full and the newcomer's address has nothing in it, the oldest
*  connection of an address that holds more than one place is ended to
*  make room -- OpenSSH's MaxStartups drops at random; this is the same
*  idea, aimed at whoever is crowding. A flood from one address then
*  costs a person at another address nothing; one from several addresses
*  can still fill the queue, which is what a 64 MiB machine can afford.
*  Under QEMU every client is 10.0.2.2, and the rule simply never fires. */
static int admit(uint32_t ip, const char *who)
{
	int i, j, used = 0, pre = 0, mine = 0, victim = -1, count;

	for(i = 0; i < SSHD_SESSIONS; i++)
	{
		if(slots[i].pid == 0) continue;
		used++;
		if(!slots[i].authed)
		{
			pre++;
			if(slots[i].ip == ip) mine++;
		}
	}
	if(used < SSHD_SESSIONS && pre < SSHD_PREAUTH)
	{
		for(i = 0; slots[i].pid != 0; i++)
			;
		return i;
	}
	if(pre == 0 || mine > 0) return -1;

	for(i = 0; i < SSHD_SESSIONS; i++)
	{
		if(slots[i].pid == 0 || slots[i].authed) continue;
		for(count = 0, j = 0; j < SSHD_SESSIONS; j++)
			if(slots[j].pid != 0 && !slots[j].authed && slots[j].ip == slots[i].ip)
				count++;
		if(count > 1 && (victim < 0 || slots[i].since < slots[victim].since))
			victim = i;
	}
	if(victim < 0) return -1;
	sshd_log("%s: a connection not logged in (process %d) ended to make room",
	         who, slots[victim].pid);
	kill(slots[victim].pid, SIGTERM);
	slot_free(&slots[victim]);
	return victim;
}

/* Starts "sshd -i" for connection c in slot i. 0, or -1 (c is closed
*  either way). */
static int start_session(int c, int i, uint32_t ip, const char *who)
{
	tos_spawn_opts o;
	char *argv[4];
	int st[2], pid;

	if(pipe2(st, O_CLOEXEC) != 0)
	{
		sshd_log("%s: cannot start a session: %s", who, strerror(errno));
		close(c);
		return -1;
	}
	fcntl(st[0], F_SETFL, fcntl(st[0], F_GETFL) | O_NONBLOCK);

	argv[0] = "sshd";
	argv[1] = "-i";
	argv[2] = sshd_debug ? "-d" : 0;
	argv[3] = 0;
	memset(&o, 0, sizeof(o));
	o.fd_in  = c;
	o.fd_out = st[1];                     /* the status pipe        */
	o.fd_err = -1;
	o.flags  = TOS_SPAWN_PGROUP;          /* a group of its own     */
	o.pgid   = 0;
	pid = tos_spawnv(SSHD_SELF, argv, environ, &o);
	close(c);
	close(st[1]);
	if(pid < 0)
	{
		close(st[0]);
		sshd_log("%s: cannot start a session: %s", who, strerror(-pid));
		return -1;
	}
	slots[i].pid    = pid;
	slots[i].fd     = st[0];
	slots[i].authed = 0;
	slots[i].ip     = ip;
	slots[i].since  = now_ms();
	sshd_dbg("%s: session process %d", who, pid);
	return 0;
}

static void refuse(int c, const char *who, const char *why)
{
	static const char full[] = "Too many sessions on this TomatOS, try again later\r\n";

	sshd_log("%s refused: %s", who, why);
	send(c, full, sizeof(full) - 1, MSG_NOSIGNAL);
	close(c);
}

/* How long a connection that finds every place taken is kept waiting for
*  one. A client that logs in again right after logging out (scripts do)
*  arrives while the old session is still wiping its keys and closing its
*  socket; it would be refused for a process a few milliseconds from its
*  end. It waits in the listener's hands instead -- accepted, not yet
*  given a process -- while the listener goes on serving: the wait used
*  to be a sleep in the listener, two seconds of nobody being accepted or
*  refused, which a stream of connections turned into a lockout of its
*  own. One connection waits at a time; others meanwhile are refused at
*  once. */
#define GRACE_MS 2000

static int serve(void)
{
	sshd_config cfg;
	struct sockaddr_in peer;
	struct pollfd p[1 + SSHD_SESSIONS];
	socklen_t len;
	char who[32], pwho[32], ip[INET_ADDRSTRLEN];
	uint32_t addr, pip = 0;
	long pdeadline = 0, wait;
	int lfd, c, i, n, pending = -1;

	if(sshd_config_read(&cfg) != 0)
		sshd_log("cannot read %s: %s -- the defaults apply", SSHD_CONFIG,
		         strerror(errno));
	if(host_key() != 0) return 1;

	for(i = 0; i < SSHD_SESSIONS; i++) slot_free(&slots[i]);
	addr = wait_for_address();
	lfd = open_listener(cfg.port);
	if(lfd < 0)
	{
		sshd_log("cannot listen on port %d: %s", cfg.port, strerror(errno));
		return 1;
	}
	if(addr)
	{
		struct in_addr a;

		a.s_addr = htonl(addr);
		inet_ntop(AF_INET, &a, ip, sizeof(ip));
		sshd_log("listening on %s port %d, user %s%s", ip, cfg.port, cfg.user,
		         cfg.password[0] ? "" : ", keys only");
	}
	else
		sshd_log("listening on port %d (no address yet), user %s%s", cfg.port,
		         cfg.user, cfg.password[0] ? "" : ", keys only");

	for(;;)
	{
		p[0].fd = lfd;
		p[0].events = POLLIN;
		p[0].revents = 0;
		for(n = 1, i = 0; i < SSHD_SESSIONS; i++)
			if(slots[i].pid != 0)
			{
				p[n].fd = slots[i].fd;
				p[n].events = POLLIN;
				p[n].revents = 0;
				n++;
			}
		wait = 1000;
		if(pending >= 0)
		{
			wait = pdeadline - now_ms();
			if(wait < 0) wait = 0;
			if(wait > 100) wait = 100;
		}
		poll(p, (nfds_t)n, (int)wait);
		read_status();

		/* The waiting connection first: it came before anything new. */
		if(pending >= 0)
		{
			i = admit(pip, pwho);
			if(i >= 0)
			{
				start_session(pending, i, pip, pwho);
				pending = -1;
			}
			else if(now_ms() >= pdeadline)
			{
				refuse(pending, pwho, "every place taken");
				pending = -1;
			}
		}

		len = sizeof(peer);
		c = accept4(lfd, (struct sockaddr *)&peer, &len, SOCK_CLOEXEC);
		if(c < 0) continue;
		endpoint(&peer, who, sizeof(who));
		addr = ntohl(peer.sin_addr.s_addr);

		i = pending < 0 ? admit(addr, who) : -1;
		if(i >= 0)
			start_session(c, i, addr, who);
		else if(pending < 0)
		{
			pending = c;
			pip = addr;
			strcpy(pwho, who);
			pdeadline = now_ms() + GRACE_MS;
		}
		else
			refuse(c, who, "every place taken");
	}
}

/* "sshd" typed by hand: the server, in the background. The listener is
*  tried here first, so that a port that is taken -- an sshd already
*  running -- is said at once rather than by a background process. */
static int start_background(void)
{
	sshd_config cfg;
	tos_spawn_opts o;
	char *argv[3];
	int fd, pid;

	sshd_config_read(&cfg);
	fd = open_listener(cfg.port);
	if(fd < 0)
	{
		fprintf(stderr, "sshd: cannot listen on port %d: %s%s\n", cfg.port,
		        strerror(errno), errno == EADDRINUSE ? " (is sshd running?)" : "");
		return 1;
	}
	close(fd);

	argv[0] = "sshd";
	argv[1] = sshd_debug ? "-d" : "-D";
	argv[2] = 0;
	memset(&o, 0, sizeof(o));
	o.fd_in = o.fd_out = o.fd_err = -1;
	/* A group of its own, so that Ctrl+C for the shell's job in front does
	*  not reach it, nor a Terminal's hang-up. */
	o.flags = TOS_SPAWN_PGROUP;
	o.pgid  = 0;
	pid = tos_spawnv(SSHD_SELF, argv, environ, &o);
	if(pid < 0)
	{
		fprintf(stderr, "sshd: cannot start: %s\n", strerror(-pid));
		return 1;
	}
	printf("sshd: started in the background (pid %d); \"kill %d\" ends it\n",
	       pid, pid);
	return 0;
}

static void usage(void)
{
	fprintf(stderr,
	        "usage: sshd          start the SSH server in the background\n"
	        "       sshd -D       the server in the foreground\n"
	        "       sshd -d       the same, saying more\n"
	        "       sshd -P       set the login password\n");
	exit(2);
}

int main(int argc, char **argv)
{
	int i, mode = 0;

	for(i = 1; i < argc; i++)
	{
		if(strcmp(argv[i], "-d") == 0) sshd_debug = 1;
		else if(strcmp(argv[i], "-D") == 0 || strcmp(argv[i], "-i") == 0 ||
		        strcmp(argv[i], "-P") == 0)
		{
			if(mode) usage();
			mode = argv[i][1];
		}
		else
			usage();
	}

	switch(mode)
	{
	case 'i': return sshd_session(sshd_debug);
	case 'P': return set_password();
	case 'D': return serve();
	default:  return sshd_debug ? serve() : start_background();
	}
}
