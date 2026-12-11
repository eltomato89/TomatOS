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
*  At most SSHD_SESSIONS connections are served at once. A fifth is
*  accepted and told so in one line ("too many sessions") before it is
*  closed: leaving it unaccepted would fill the backlog and leave the
*  person at the other end waiting for a timeout instead. The children are
*  reaped with waitpid(WNOHANG) every time poll() comes back, at least
*  once a second; there is no SIGCHLD to say when.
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
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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

static int pids[SSHD_SESSIONS];

/* Forgets the session processes that have ended; the number still running. */
static int reap(void)
{
	int i, n, st, running = 0;

	for(i = 0; i < SSHD_SESSIONS; i++)
	{
		if(pids[i] <= 0) continue;
		n = waitpid(pids[i], &st, WNOHANG);
		if(n == pids[i] || (n < 0 && errno == ECHILD))
		{
			sshd_dbg("session process %d ended", pids[i]);
			pids[i] = 0;
		}
		else
			running++;
	}
	return running;
}

static int serve(void)
{
	sshd_config cfg;
	struct sockaddr_in peer;
	struct pollfd p;
	socklen_t len;
	tos_spawn_opts o;
	char *argv[4], who[32], ip[INET_ADDRSTRLEN];
	uint32_t addr;
	int lfd, c, i, n, pid;

	if(sshd_config_read(&cfg) != 0)
		sshd_log("cannot read %s: %s -- the defaults apply", SSHD_CONFIG,
		         strerror(errno));
	if(host_key() != 0) return 1;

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
		reap();
		p.fd = lfd;
		p.events = POLLIN;
		p.revents = 0;
		if(poll(&p, 1, 1000) <= 0) continue;

		len = sizeof(peer);
		c = accept4(lfd, (struct sockaddr *)&peer, &len, SOCK_CLOEXEC);
		if(c < 0) continue;
		endpoint(&peer, who, sizeof(who));

		/* All four taken may mean one has just said goodbye and is still
		*  wiping its keys and closing its socket: a client that logs in
		*  again right after logging out (scripts do) would be refused for
		*  a process a few milliseconds from its end. Two seconds' grace
		*  before saying no. */
		for(n = 0; reap() == SSHD_SESSIONS && n < 20; n++)
			poll(0, 0, 100);
		for(i = 0; i < SSHD_SESSIONS && pids[i] > 0; i++)
			;
		if(i == SSHD_SESSIONS)
		{
			static const char full[] = "Too many sessions on this TomatOS, try again later\r\n";

			sshd_log("%s refused: %d sessions already", who, SSHD_SESSIONS);
			send(c, full, sizeof(full) - 1, MSG_NOSIGNAL);
			close(c);
			continue;
		}

		argv[0] = "sshd";
		argv[1] = "-i";
		argv[2] = sshd_debug ? "-d" : 0;
		argv[3] = 0;
		memset(&o, 0, sizeof(o));
		o.fd_in  = c;
		o.fd_out = -1;
		o.fd_err = -1;
		o.flags  = TOS_SPAWN_PGROUP;          /* a group of its own */
		o.pgid   = 0;
		pid = tos_spawnv(SSHD_SELF, argv, environ, &o);
		close(c);
		if(pid < 0)
		{
			sshd_log("%s: cannot start a session: %s", who, strerror(-pid));
			continue;
		}
		/* Task slots are reused at once. A session that ended while its
		*  record was not ready yet -- it was still closing its socket --
		*  and whose pid the new one got has had that record dropped by the
		*  kernel (sysproc.c, exitrec_drop()): waitpid() will never report
		*  it. The pid is the new session's now, so an older entry with it
		*  is gone, and must not hold a place for ever. */
		for(n = 0; n < SSHD_SESSIONS; n++)
			if(pids[n] == pid) pids[n] = 0;
		pids[i] = pid;
		sshd_dbg("%s: session process %d", who, pid);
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
