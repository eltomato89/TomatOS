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
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/ssh.h>
#include <tomatos/sshcli.h>

/* Connecting, the host key and the login are sftp's too, and live in the
*  library (tomatos/sshcli.h, user/lib/ssh/cli.c); what is left here is
*  the session. */
static sshcli opt;
static int    tty;                     /* -1 automatic, 0 -T, 1 -t */
static char  *command;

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

#define WAIT(c, call, what) \
	while((rc = (call)) == SSH_AGAIN) sshcli_wait(&opt, c, what)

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
*  other. Returns 1 when the connection is to end.
*
*  What was typed (buf, n bytes) is copied into outbuf, which holds n + 1:
*  a "~" held back at the end of one read comes out in front of the first
*  byte of the next, so a read can grow by one. This used to be done in
*  place, which wrote that "~" over a byte not yet looked at, and past the
*  end of the buffer when the read had filled it. */
static int esc_line_start = 1, esc_pending;

static int escape(const char *buf, int n, char *outbuf, int *out)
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
			if(ch != '~') outbuf[o++] = '~';
			outbuf[o++] = ch;
		}
		else if(esc_line_start && ch == '~')
		{
			esc_pending = 1;
			continue;
		}
		else
			outbuf[o++] = ch;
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
	char buf[4096], inbuf[4096 + 1], typed[4096], sig[32];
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

	use_pty = tty == 1 || (tty == -1 && command == 0 && is_tty);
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
	run_ticket = command ? ssh_channel_exec(c, ch, command)
	                         : ssh_channel_shell(c, ch);
	if(run_ticket < 0) die(command ? "exec request" : "shell request", run_ticket);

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
		        command ? "the command" : "a shell");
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
			n = (int)read(0, typed, sizeof(typed));
			if(n <= 0)
			{
				stdin_eof = 1;
				ssh_channel_eof(c, ch);
			}
			else if(raw_mode && escape(typed, n, inbuf, &inlen))
			{
				by_escape = 1;
				break;
			}
			else if(!raw_mode)
			{
				memcpy(inbuf, typed, (size_t)n);
				inlen = n;
			}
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

int main(int argc, char **argv)
{
	ssh_conn *c;
	char desc[200];
	int i, status;
	size_t len;

	sshcli_init(&opt, "ssh");
	opt.cleanup = restore_tty;
	tty = -1;

	for(i = 1; i < argc && argv[i][0] == '-'; i++)
	{
		const char *a = argv[i];
		const char *val;

		if(a[1] == 0 || a[2] != 0) usage();
		switch(a[1])
		{
		case 'v': opt.verbose = 1; continue;
		case 't': tty = 1; continue;
		case 'T': tty = 0; continue;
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
		case 'o': if(sshcli_option(&opt, val) != 0) exit(255); break;
		}
	}
	if(i >= argc) usage();
	if(opt.port <= 0 || opt.port > 65535) usage();
	sshcli_target(&opt, argv[i]);
	i++;

	/* The command: the remaining words, joined by blanks, as OpenSSH
	*  does -- the remote shell splits them again. */
	if(i < argc)
	{
		int k;

		for(len = 0, k = i; k < argc; k++) len += strlen(argv[k]) + 1;
		command = malloc(len);
		if(command == 0) die("command", SSH_E_NOMEM);
		command[0] = 0;
		for(k = i; k < argc; k++)
		{
			if(k > i) strcat(command, " ");
			strcat(command, argv[k]);
		}
	}

	c = sshcli_connect(&opt);
	if(c == 0) return 255;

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
