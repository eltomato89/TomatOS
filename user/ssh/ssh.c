/* TomatOS - ssh: log into another machine, or run a command there
*  Desc: The SSH client, on the SSH library (user/lib/ssh, tomatos/ssh.h).
*        docs/ssh.md is the guide.
*
*      ssh [-v] [-t|-T] [-p port] [-i key] [-l user] [-o option=value]
*          [user@]host [command ...]
*
*  What it does, in order:
*
*    1. Finds the host (a dotted quad as it is, a name through the
*       resolver) and connects, without waiting longer than 30 seconds.
*    2. The key exchange. The server's host key is looked up in
*       /ETC/SSH/KNOWNHST: a key that is there goes through; a key that is
*       not is shown with its fingerprint and the person is asked; a key
*       that is DIFFERENT from the one there is refused, loudly, whatever
*       the options say -- that is the case known_hosts exists for.
*    3. Authentication: the Ed25519 key in /ETC/SSH/ID_ED25519 (or -i)
*       first, then, if the server offers them, keyboard-interactive and
*       password with a prompt that does not echo.
*    4. A session: with a command, the command and its output; without one,
*       a shell on a pseudo-terminal of the console's size, the console in
*       raw mode so every key goes to the other side. "~." at the start of a
*       line ends the connection from this side, "~?" lists the others.
*    5. Exits with the remote command's exit status, 255 when it could not
*       get that far (as OpenSSH's ssh does).
*
*  Options (-o, the OpenSSH names, case as written here):
*    StrictHostKeyChecking=ask|yes|accept-new|no
*        ask (the default) asks about an unknown key; yes refuses it;
*        accept-new and no add it without asking. A changed key is refused
*        in every case.
*    UserKnownHostsFile=path   instead of /ETC/SSH/KNOWNHST
*    BatchMode=yes             never ask anything (host key, password)
*    Ciphers=, HostKeyAlgorithms=, KexAlgorithms=
*                              preference lists (docs/ssh.md has the names)
*    RekeyLimit=bytes [seconds]
*                              rekey sooner than after 1 GiB and one hour;
*                              bytes may end in K, M or G
*    Port=, User=, IdentityFile=   the same as -p, -l, -i
*/
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/ssh.h>

#define KEY_DEFAULT    "/ETC/SSH/ID_ED25519"
#define KNOWN_DEFAULT  "/ETC/SSH/KNOWNHST"

#define STRICT_ASK     0
#define STRICT_YES     1
#define STRICT_NEW     2

/* How long the steps before the session may take. */
#define CONNECT_SECONDS  30
#define LOGIN_SECONDS    120

static struct
{
	const char *host;
	int         port;
	const char *user;
	const char *identity;
	int         identity_given;
	const char *known_hosts;
	int         strict;
	int         batch;
	int         verbose;
	int         tty;               /* -1 automatic, 0 -T, 1 -t */
	const char *ciphers;
	const char *hostkey_algs;
	const char *kex_algs;
	unsigned long rekey_bytes;
	unsigned long rekey_seconds;
	char       *command;
} opt;

static struct termios saved_tty;
static int raw_mode;

static void restore_tty(void)
{
	if(raw_mode)
	{
		tcsetattr(0, TCSANOW, &saved_tty);
		raw_mode = 0;
	}
}

static void usage(void)
{
	fprintf(stderr,
	        "usage: ssh [-v] [-t|-T] [-p port] [-i key] [-l user] [-o option=value]\n"
	        "           [user@]host [command ...]\n");
	exit(255);
}

static void die(const char *what, int err)
{
	restore_tty();
	fprintf(stderr, "ssh: %s: %s\n", what, ssh_strerror(err));
	exit(255);
}

/* ------------------------------------------------------------------ */
/* Asking the person                                                   */
/* ------------------------------------------------------------------ */

/* A line from the console (fd 0, which is the console here: there is no
*  /dev/tty to go round a redirected input). Without echo for a secret.
*  Returns the length, or -1 at the end of input. */
static int ask(const char *prompt, char *buf, size_t cap, int secret)
{
	struct termios t, old;
	int have = tcgetattr(0, &old) == 0;
	size_t n = 0;
	char ch;

	fputs(prompt, stderr);
	fflush(stderr);
	if(secret && have)
	{
		t = old;
		t.c_lflag &= ~(tcflag_t)ECHO;
		tcsetattr(0, TCSANOW, &t);
	}
	for(;;)
	{
		ssize_t r = read(0, &ch, 1);

		if(r <= 0)
		{
			if(n == 0)
			{
				if(secret && have) tcsetattr(0, TCSANOW, &old);
				return -1;
			}
			break;
		}
		if(ch == '\n' || ch == '\r') break;
		if(n + 1 < cap) buf[n++] = ch;
	}
	buf[n] = 0;
	if(secret && have)
	{
		tcsetattr(0, TCSANOW, &old);
		fputs("\n", stderr);
	}
	return (int)n;
}

/* known_hosts writes "[host]:port" for a port other than 22; a person
*  reads it the same way. */
static void host_label(char *out, size_t cap)
{
	if(opt.port == 22) snprintf(out, cap, "%s", opt.host);
	else snprintf(out, cap, "[%s]:%d", opt.host, opt.port);
}

static int check_host_key(void *arg, const ssh_pubkey *key)
{
	char fp[SSH_FINGERPRINT_LEN], label[300], answer[16];
	int line = 0, rc;
	const char *type = ssh_pubkey_short_name(key);

	(void)arg;
	ssh_pubkey_fingerprint(key, fp, sizeof(fp));
	host_label(label, sizeof(label));
	if(opt.verbose)
		fprintf(stderr, "ssh: server host key: %s %s\n",
		        ssh_pubkey_type_name(key), fp);

	switch(ssh_known_host(opt.known_hosts, opt.host, opt.port, key, &line))
	{
	case SSH_HOST_KNOWN:
		if(opt.verbose)
			fprintf(stderr, "ssh: host '%s' is known and matches the %s host key\n",
			        label, type);
		return 0;

	case SSH_HOST_CHANGED:
		fprintf(stderr,
		        "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@\n"
		        "@    WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!     @\n"
		        "@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@@\n"
		        "IT IS POSSIBLE THAT SOMEONE IS DOING SOMETHING NASTY!\n"
		        "Someone could be eavesdropping on you right now "
		        "(man-in-the-middle attack)!\n"
		        "It is also possible that a host key has just been changed.\n"
		        "The fingerprint for the %s key sent by the remote host is\n"
		        "%s.\n"
		        "Offending %s key in %s:%d\n"
		        "Remove that line if the change is expected.\n"
		        "Host key for %s has changed and you have requested strict "
		        "checking.\n",
		        type, fp, type, opt.known_hosts, line, label);
		return -1;

	default:
		break;
	}

	if(opt.strict == STRICT_YES || (opt.strict == STRICT_ASK && opt.batch))
	{
		fprintf(stderr, "No %s host key is known for %s and you have "
		        "requested strict checking.\n", type, label);
		return -1;
	}
	if(opt.strict == STRICT_ASK)
	{
		fprintf(stderr, "The authenticity of host '%s' can't be established.\n"
		        "%s key fingerprint is %s.\n", label, type, fp);
		rc = ask("Are you sure you want to continue connecting (yes/no)? ",
		         answer, sizeof(answer), 0);
		for(;;)
		{
			if(rc < 0 || strcasecmp(answer, "no") == 0) return -1;
			if(strcasecmp(answer, "yes") == 0) break;
			rc = ask("Please type 'yes' or 'no': ", answer, sizeof(answer), 0);
		}
	}
	rc = ssh_known_host_add(opt.known_hosts, opt.host, opt.port, key);
	if(rc != 0)
		fprintf(stderr, "ssh: could not add the host key to %s: %s\n",
		        opt.known_hosts, ssh_strerror(rc));
	else
		fprintf(stderr, "Warning: Permanently added '%s' (%s) to the list of "
		        "known hosts.\n", label, type);
	return 0;
}

/* A banner is the server's text, shown before the login. Control
*  characters other than line ends are dropped: they are the server's to
*  send, not to have interpreted by this console. */
static void show_banner(void *arg, const char *text)
{
	(void)arg;
	for(; *text; text++)
		if((unsigned char)*text >= 32 || *text == '\n' || *text == '\t')
			fputc(*text, stderr);
	fflush(stderr);
}

static int kbd_prompt(void *arg, const char *name, const char *instruction,
                      const char *prompt, int echo, char *answer, size_t cap)
{
	(void)arg;
	if(opt.batch) return -1;
	if(name[0]) fprintf(stderr, "%s\n", name);
	if(instruction[0]) fprintf(stderr, "%s\n", instruction);
	return ask(prompt, answer, cap, !echo) < 0 ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* Waiting                                                             */
/* ------------------------------------------------------------------ */

static time_t deadline;

/* Waits for the socket as long as the connection says, at most a second,
*  and fails the program once the deadline has passed. */
static void wait_conn(ssh_conn *c, const char *what)
{
	struct pollfd p;

	if(time(0) > deadline)
	{
		restore_tty();
		fprintf(stderr, "ssh: timed out %s\n", what);
		exit(255);
	}
	p.fd = ssh_socket(c);
	p.events = (short)ssh_wants(c);
	p.revents = 0;
	poll(&p, 1, 1000);
}

#define WAIT(c, call, what) \
	while((rc = (call)) == SSH_AGAIN) wait_conn(c, what)

/* ------------------------------------------------------------------ */
/* Connecting                                                          */
/* ------------------------------------------------------------------ */

static int connect_to(void)
{
	struct sockaddr_in to;
	struct addrinfo hints, *found;
	struct pollfd p;
	socklen_t len;
	int s, err, rc;

	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port   = htons((unsigned short)opt.port);
	if(inet_pton(AF_INET, opt.host, &to.sin_addr) != 1)
	{
		memset(&hints, 0, sizeof(hints));
		hints.ai_family   = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		rc = getaddrinfo(opt.host, 0, &hints, &found);
		if(rc != 0)
		{
			fprintf(stderr, "ssh: Could not resolve hostname %s: %s\n",
			        opt.host, gai_strerror(rc));
			exit(255);
		}
		to.sin_addr = ((struct sockaddr_in *)(void *)found->ai_addr)->sin_addr;
		freeaddrinfo(found);
	}

	s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
	if(s < 0) die("socket", -errno);
	if(connect(s, (struct sockaddr *)&to, sizeof(to)) != 0 && errno != EINPROGRESS)
		goto failed;

	p.fd = s;
	p.events = POLLOUT;
	p.revents = 0;
	rc = poll(&p, 1, CONNECT_SECONDS * 1000);
	if(rc == 0)
	{
		errno = ETIMEDOUT;
		goto failed;
	}
	err = 0;
	len = sizeof(err);
	if(getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) != 0) err = errno;
	if(err != 0)
	{
		errno = err;
		goto failed;
	}
	return s;

failed:
	err = errno;
	fprintf(stderr, "ssh: connect to host %s port %d: %s\n", opt.host,
	        opt.port, ssh_strerror(-err));
	exit(255);
}

/* ------------------------------------------------------------------ */
/* Logging in                                                          */
/* ------------------------------------------------------------------ */

static int has_method(ssh_conn *c, const char *m)
{
	const char *list = ssh_auth_methods(c);
	size_t n = strlen(m);

	while(*list)
	{
		const char *end = strchr(list, ',');
		size_t len = end ? (size_t)(end - list) : strlen(list);

		if(len == n && strncmp(list, m, n) == 0) return 1;
		if(!end) break;
		list = end + 1;
	}
	return 0;
}

static void login(ssh_conn *c)
{
	static ssh_privkey key;
	char password[256], prompt[300];
	int rc, have_key = 0, tries;

	rc = ssh_key_load(opt.identity, &key);
	if(rc == 0)
		have_key = 1;
	else if(opt.identity_given || rc != -ENOENT)
		fprintf(stderr, "ssh: not using key %s: %s\n", opt.identity,
		        ssh_strerror(rc));

	if(have_key)
	{
		if(opt.verbose)
			fprintf(stderr, "ssh: offering public key %s\n", opt.identity);
		WAIT(c, ssh_auth_publickey(c, opt.user, &key), "while logging in");
		ssh_key_wipe(&key);
	}
	else
		WAIT(c, ssh_auth_none(c, opt.user), "while logging in");
	if(rc == 0) return;
	if(rc != SSH_E_DENIED) die("authentication", rc);

	for(tries = 0; tries < 3 && !opt.batch; tries++)
	{
		if(has_method(c, "keyboard-interactive"))
		{
			WAIT(c, ssh_auth_kbdint(c, opt.user, kbd_prompt, 0), "while logging in");
		}
		else if(has_method(c, "password"))
		{
			snprintf(prompt, sizeof(prompt), "%s@%s's password: ", opt.user, opt.host);
			if(ask(prompt, password, sizeof(password), 1) < 0) break;
			WAIT(c, ssh_auth_password(c, opt.user, password), "while logging in");
			memset(password, 0, sizeof(password));
		}
		else
			break;
		if(rc == 0) return;
		if(rc != SSH_E_DENIED) die("authentication", rc);
		fprintf(stderr, "Permission denied, please try again.\n");
	}
	fprintf(stderr, "%s@%s: Permission denied (%s).\n", opt.user, opt.host,
	        ssh_auth_methods(c));
	ssh_close(c);
	exit(255);
}

/* ------------------------------------------------------------------ */
/* The session                                                         */
/* ------------------------------------------------------------------ */

static void write_all(int fd, const char *p, int n)
{
	while(n > 0)
	{
		ssize_t w = write(fd, p, (size_t)n);

		if(w <= 0)
		{
			if(w < 0 && errno == EINTR) continue;
			return;
		}
		p += w;
		n -= (int)w;
	}
}

/* The escape sequences, OpenSSH's: "~" at the start of a line and one
*  more character. Only with a terminal; without one "~." is data like any
*  other. Returns 1 when the connection is to end. */
static int esc_line_start = 1, esc_pending;

static int escape(char *buf, int n, int *out)
{
	int i, o = 0;

	for(i = 0; i < n; i++)
	{
		char ch = buf[i];

		if(esc_pending)
		{
			esc_pending = 0;
			if(ch == '.')
			{
				*out = o;
				return 1;
			}
			if(ch == '?')
			{
				fprintf(stderr, "\r\nSupported escape sequences:\r\n"
				        " ~.   terminate the connection\r\n"
				        " ~?   this message\r\n"
				        " ~~   send the escape character\r\n"
				        "(Escapes are only recognised after a newline.)\r\n");
				continue;
			}
			if(ch != '~') buf[o++] = '~';
			buf[o++] = ch;
		}
		else if(esc_line_start && ch == '~')
		{
			esc_pending = 1;
			continue;
		}
		else
			buf[o++] = ch;
		esc_line_start = (ch == '\r' || ch == '\n');
	}
	*out = o;
	return 0;
}

/* The terminal type for the other side. The console's own name,
*  "tomatos", means nothing to a remote terminfo database, and the console
*  draws text and nothing else; "dumb" says so. A TERM somebody set wins. */
static const char *remote_term(void)
{
	const char *t = getenv("TERM");

	if(t == 0 || t[0] == 0 || strcmp(t, "tomatos") == 0) return "dumb";
	return t;
}

static int session(ssh_conn *c)
{
	char buf[4096], inbuf[4096], sig[32];
	struct pollfd p[2];
	struct winsize ws;
	struct termios t;
	int ch, rc, pty_ticket = -1, run_ticket, use_pty, stdin_eof = 0;
	int inlen = 0, inpos = 0, n, closed = 0, by_escape = 0, status, failing = 0;
	int is_tty = isatty(0);

	ch = ssh_channel_open(c, "session", 0, 0);
	if(ch < 0) die("open session", ch);
	WAIT(c, ssh_channel_ready(c, ch), "opening a session");
	if(rc != 0)
	{
		fprintf(stderr, "ssh: the server refused a session: %s\n",
		        ssh_peer_message(c));
		return 255;
	}

	use_pty = opt.tty == 1 || (opt.tty == -1 && opt.command == 0 && is_tty);
	if(use_pty)
	{
		int cols = 80, rows = 25, erase = -1;

		if(ioctl(0, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0)
		{
			cols = ws.ws_col;
			rows = ws.ws_row;
		}
		if(tcgetattr(0, &t) == 0) erase = t.c_cc[VERASE];
		pty_ticket = ssh_channel_pty(c, ch, remote_term(), cols, rows, erase);
		if(pty_ticket < 0) die("pty request", pty_ticket);
	}
	run_ticket = opt.command ? ssh_channel_exec(c, ch, opt.command)
	                         : ssh_channel_shell(c, ch);
	if(run_ticket < 0) die(opt.command ? "exec request" : "shell request", run_ticket);

	if(pty_ticket >= 0)
	{
		WAIT(c, ssh_channel_result(c, ch, pty_ticket), "requesting a terminal");
		if(rc != 0)
		{
			fprintf(stderr, "PTY allocation request failed on channel %d\n", ch);
			use_pty = 0;
		}
	}
	WAIT(c, ssh_channel_result(c, ch, run_ticket), "starting the command");
	if(rc != 0)
	{
		fprintf(stderr, "ssh: the server refused to run %s\n",
		        opt.command ? "the command" : "a shell");
		return 255;
	}

	/* Every key to the other side: its terminal does the editing, echo
	*  and Ctrl+C now. tcsetattr() is undone when ssh ends, by the kernel
	*  if not by restore_tty(). */
	if(use_pty && is_tty && tcgetattr(0, &saved_tty) == 0)
	{
		t = saved_tty;
		cfmakeraw(&t);
		t.c_cc[VMIN] = 1;
		t.c_cc[VTIME] = 0;
		if(tcsetattr(0, TCSANOW, &t) == 0) raw_mode = 1;
	}

	for(;;)
	{
		int got = 0, st, r0, r1, before;

		/* Everything there is, both streams, before looking at anything
		*  else: the output that came with the close is still output.
		*  Whether the channel is over is decided by its state BEFORE this
		*  pass: every ssh_read() moves the connection on, so reading
		*  stream 1 can bring in the data, the EOF and the close all at
		*  once -- after stream 0 was already found empty. Only a pass that
		*  started with the close already in and read nothing has seen
		*  everything. */
		before = ssh_channel_state(c, ch);
		while((r0 = ssh_read(c, ch, buf, sizeof(buf), 0)) > 0)
		{
			write_all(1, buf, r0);
			got = 1;
		}
		while((r1 = ssh_read(c, ch, buf, sizeof(buf), 1)) > 0)
		{
			write_all(2, buf, r1);
			got = 1;
		}
		st = ssh_channel_state(c, ch);
		if(!got)
		{
			if(before & SSH_CH_PEER_CLOSE) break;
			if(st & SSH_CH_PEER_CLOSE) continue;     /* one more pass */
			/* A dead connection likewise: what the pass that found it
			*  dead brought in is read by the next. */
			rc = (r0 < 0 && r0 != SSH_AGAIN) ? r0 : r1;
			if(rc < 0 && rc != SSH_AGAIN)
			{
				if(failing)
				{
					closed = 1;
					break;
				}
				failing = 1;
				continue;
			}
		}

		if(inpos < inlen && (st & SSH_CH_WRITABLE))
		{
			n = ssh_write(c, ch, inbuf + inpos, (size_t)(inlen - inpos), 0);
			if(n > 0) inpos += n;
			else if(n != SSH_AGAIN) break;
		}
		if(inpos >= inlen) inpos = inlen = 0;
		if(got) continue;

		p[0].fd = ssh_socket(c);
		p[0].events = (short)ssh_wants(c);
		p[0].revents = 0;
		p[1].fd = 0;
		p[1].events = (!stdin_eof && inlen == 0 && (st & SSH_CH_OPEN)) ? POLLIN : 0;
		p[1].revents = 0;
		if(poll(p, 2, 1000) < 0 && errno != EINTR) break;

		if(p[1].revents & (POLLIN | POLLHUP))
		{
			n = (int)read(0, inbuf, sizeof(inbuf));
			if(n <= 0)
			{
				stdin_eof = 1;
				ssh_channel_eof(c, ch);
			}
			else if(raw_mode && escape(inbuf, n, &inlen))
			{
				by_escape = 1;
				break;
			}
			else if(!raw_mode)
				inlen = n;
		}
	}
	restore_tty();

	if(by_escape)
	{
		fprintf(stderr, "\nConnection to %s closed.\n", opt.host);
		return 255;
	}
	status = ssh_channel_exit(c, ch, sig, sizeof(sig));
	if(status == -1)
	{
		fprintf(stderr, "ssh: remote command killed by signal %s\n", sig);
		status = 255;
	}
	else if(status < 0)
	{
		rc = ssh_step(c);
		if(closed || rc < 0)
			fprintf(stderr, "ssh: connection to %s closed: %s\n", opt.host,
			        rc == SSH_E_DISCONNECT ? ssh_peer_message(c) : ssh_strerror(rc));
		status = 255;
	}
	else if(use_pty)
		fprintf(stderr, "Connection to %s closed.\n", opt.host);
	return status;
}

/* ------------------------------------------------------------------ */
/* Arguments                                                           */
/* ------------------------------------------------------------------ */

static void set_option(const char *o)
{
	const char *eq = strchr(o, '=');
	char key[40];
	const char *v;
	size_t n;

	if(eq == 0) eq = strchr(o, ' ');
	if(eq == 0) usage();
	n = (size_t)(eq - o);
	if(n >= sizeof(key)) usage();
	memcpy(key, o, n);
	key[n] = 0;
	v = eq + 1;

	if(strcasecmp(key, "StrictHostKeyChecking") == 0)
	{
		if(strcasecmp(v, "yes") == 0) opt.strict = STRICT_YES;
		else if(strcasecmp(v, "ask") == 0) opt.strict = STRICT_ASK;
		else if(strcasecmp(v, "accept-new") == 0 || strcasecmp(v, "no") == 0 ||
		        strcasecmp(v, "off") == 0) opt.strict = STRICT_NEW;
		else usage();
	}
	else if(strcasecmp(key, "UserKnownHostsFile") == 0) opt.known_hosts = v;
	else if(strcasecmp(key, "BatchMode") == 0) opt.batch = strcasecmp(v, "yes") == 0;
	else if(strcasecmp(key, "Ciphers") == 0) opt.ciphers = v;
	else if(strcasecmp(key, "HostKeyAlgorithms") == 0) opt.hostkey_algs = v;
	else if(strcasecmp(key, "KexAlgorithms") == 0) opt.kex_algs = v;
	else if(strcasecmp(key, "RekeyLimit") == 0)
	{
		char *end;

		opt.rekey_bytes = strtoul(v, &end, 10);
		if(*end == 'K' || *end == 'k') opt.rekey_bytes <<= 10, end++;
		else if(*end == 'M' || *end == 'm') opt.rekey_bytes <<= 20, end++;
		else if(*end == 'G' || *end == 'g') opt.rekey_bytes <<= 30, end++;
		while(*end == ' ' || *end == ',') end++;
		if(*end) opt.rekey_seconds = strtoul(end, 0, 10);
	}
	else if(strcasecmp(key, "Port") == 0) opt.port = atoi(v);
	else if(strcasecmp(key, "User") == 0) opt.user = v;
	else if(strcasecmp(key, "IdentityFile") == 0)
	{
		opt.identity = v;
		opt.identity_given = 1;
	}
	else
	{
		fprintf(stderr, "ssh: unknown option %s\n", key);
		exit(255);
	}
}

/* The host key algorithms, the type known_hosts has for the host first:
*  a server with several keys then signs with the one that can be checked
*  (OpenSSH's ssh does the same). */
static const char *hostkey_order(void)
{
	switch(ssh_known_host_type(opt.known_hosts, opt.host, opt.port))
	{
	case SSH_KEY_ECDSA_P256:
		return "ecdsa-sha2-nistp256,ssh-ed25519,rsa-sha2-512,rsa-sha2-256";
	case SSH_KEY_RSA:
		return "rsa-sha2-512,rsa-sha2-256,ssh-ed25519,ecdsa-sha2-nistp256";
	default:
		return 0;
	}
}

int main(int argc, char **argv)
{
	ssh_config cfg;
	ssh_conn *c;
	char *at, desc[200];
	int i, rc, status;
	size_t len;

	opt.port = 22;
	opt.identity = KEY_DEFAULT;
	opt.known_hosts = KNOWN_DEFAULT;
	opt.strict = STRICT_ASK;
	opt.tty = -1;

	for(i = 1; i < argc && argv[i][0] == '-'; i++)
	{
		const char *a = argv[i];
		const char *val;

		if(a[1] == 0 || a[2] != 0) usage();
		switch(a[1])
		{
		case 'v': opt.verbose = 1; continue;
		case 't': opt.tty = 1; continue;
		case 'T': opt.tty = 0; continue;
		case 'p': case 'i': case 'l': case 'o': break;
		default: usage();
		}
		if(i + 1 >= argc) usage();
		val = argv[++i];
		switch(a[1])
		{
		case 'p': opt.port = atoi(val); break;
		case 'i': opt.identity = val; opt.identity_given = 1; break;
		case 'l': opt.user = val; break;
		case 'o': set_option(val); break;
		}
	}
	if(i >= argc) usage();
	if(opt.port <= 0 || opt.port > 65535) usage();

	at = strrchr(argv[i], '@');
	if(at)
	{
		*at = 0;
		if(opt.user == 0) opt.user = argv[i];
		opt.host = at + 1;
	}
	else
		opt.host = argv[i];
	if(opt.user == 0) opt.user = getenv("USER");
	if(opt.user == 0 || opt.user[0] == 0) opt.user = "root";
	i++;

	/* The command: the remaining words, joined by blanks, as OpenSSH
	*  does -- the remote shell splits them again. */
	if(i < argc)
	{
		int k;

		for(len = 0, k = i; k < argc; k++) len += strlen(argv[k]) + 1;
		opt.command = malloc(len);
		if(opt.command == 0) die("command", SSH_E_NOMEM);
		opt.command[0] = 0;
		for(k = i; k < argc; k++)
		{
			if(k > i) strcat(opt.command, " ");
			strcat(opt.command, argv[k]);
		}
	}

	memset(&cfg, 0, sizeof(cfg));
	cfg.role = SSH_ROLE_CLIENT;
	cfg.check_host_key = check_host_key;
	cfg.banner = show_banner;
	cfg.ciphers = opt.ciphers;
	cfg.kex_algs = opt.kex_algs;
	cfg.rekey_bytes = opt.rekey_bytes;
	cfg.rekey_seconds = opt.rekey_seconds;
	cfg.host_key_algs = opt.hostkey_algs ? opt.hostkey_algs : hostkey_order();

	deadline = time(0) + CONNECT_SECONDS;
	c = ssh_open(connect_to(), &cfg, &rc);
	if(c == 0) die("setup", rc);

	deadline = time(0) + LOGIN_SECONDS;
	WAIT(c, ssh_handshake(c), "during the key exchange");
	if(rc != 0)
	{
		if(rc == SSH_E_HOSTKEY)
			fprintf(stderr, "Host key verification failed.\n");
		else if(rc == SSH_E_DISCONNECT)
			fprintf(stderr, "ssh: disconnected by %s: %s\n", opt.host,
			        ssh_peer_message(c));
		else if(rc == SSH_E_NOALG)
			fprintf(stderr, "ssh: %s: %s\n", opt.host, ssh_peer_message(c));
		else
			fprintf(stderr, "ssh: key exchange with %s failed: %s\n", opt.host,
			        ssh_strerror(rc));
		ssh_close(c);
		return 255;
	}
	if(opt.verbose)
	{
		ssh_describe(c, desc, sizeof(desc));
		fprintf(stderr, "ssh: connected to %s, %s\n", ssh_peer_version(c), desc);
	}

	login(c);
	if(opt.verbose)
		fprintf(stderr, "ssh: authenticated to %s as %s\n", opt.host, opt.user);

	deadline = time(0) + LOGIN_SECONDS;
	status = session(c);
	if(opt.verbose)
	{
		ssh_describe(c, desc, sizeof(desc));
		fprintf(stderr, "ssh: closing, %s\n", desc);
	}
	ssh_close(c);
	if(opt.verbose) fprintf(stderr, "ssh: exit status %d\n", status);
	return status;
}
