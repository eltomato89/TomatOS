/* TomatOS - sshd: one connection
*  Desc: "sshd -i": the key exchange, the login, and the channels of one
*        client, on the socket the listener installed as descriptor 0.
*
*  ------------------------------------------------------------------------
*  The login
*  ------------------------------------------------------------------------
*  One user may log in: the one /ETC/SSH/SSHD.CFG names ("tomatos" unless
*  it names another). Every program runs as root on TomatOS, so the name
*  decides nothing about what a login may do -- it is there because every
*  SSH client sends one, and a name that has to be right is one more thing
*  a stranger has to guess. Two methods:
*
*    publickey  a key listed in /ETC/SSH/AUTHKEYS (OpenSSH's authorized_keys
*               format: one key per line; a line with options in front is
*               not used at all, see key_authorized()),
*               with a valid signature over this session. A client asking
*               whether a key would do, without signing, is told so
*               (PK_OK) -- OpenSSH asks before it signs.
*    password   checked against the Argon2 hash "sshd -P" wrote into
*               SSHD.CFG. Offered only when there is one. Three wrong
*               passwords end the connection ("Too many authentication
*               failures"), as do ten failed attempts of any kind.
*
*  A login has a minute, and 20 seconds of it for the key exchange. The
*  listener is told once it has succeeded (tell_listener()), since it
*  limits the connections that have not. The hash is computed for a wrong user too, so
*  that how long the answer takes does not say whether the name was
*  right. The log says who logged in how, with the key's fingerprint --
*  never a password, never a whole key.
*
*  ------------------------------------------------------------------------
*  The channels
*  ------------------------------------------------------------------------
*  Only "session" channels, up to the library's four per connection. On
*  each, the client asks for some of:
*
*    pty-req        a pseudo-terminal of the given size, TERM and control
*                   characters (only the ones the line discipline has:
*                   VINTR, VQUIT, VERASE, VKILL, VEOF, VWERASE)
*    env            LANG and TERM are taken, everything else refused, as
*                   OpenSSH's AcceptEnv does by default
*    shell, exec    /BIN/SH.ELF, interactive or "sh -c COMMAND". With a
*                   pty it runs on the slave as a new session
*                   (TOS_SPAWN_SETSID), the pty its controlling terminal,
*                   and the master is relayed; without one over three
*                   pipes, stderr as the channel's extended data, in a
*                   process group of its own
*    subsystem sftp the SFTP server, in this process (sftpd.c)
*    window-change  TIOCSWINSZ on the master
*    signal         kill() of the job's process group
*
*  When the program ends, what it wrote is sent first, then exit-status
*  (or exit-signal), EOF and CLOSE, in that order -- OpenSSH's client
*  prints nothing it receives after the close. When the client closes the
*  channel first, the terminal is hung up -- closing the master sends
*  SIGHUP to the shell and the job in front -- or the job without a
*  terminal gets SIGHUP itself.
*
*  An end of the program is noticed by waitpid(WNOHANG), at least every
*  100 ms while one runs: there is no SIGCHLD. What it wrote before it
*  ended is all in the pipe or the pty by then, so once it has ended a read
*  that would wait means there is nothing more -- a program it left
*  running in the background (a window) and that still holds the pipe does
*  not keep the session open.
*/
#define _GNU_SOURCE 1         /* pipe2() */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/sys.h>

#include "sshd.h"

/* A connection that has not logged in holds one of the listener's few
*  places for it (sshd.c, admit()), so it gets little time: 20 seconds to
*  get through the version lines and the key exchange, which take a
*  fraction of a second, and 60 in all to log in -- time to type a
*  password, not to hold the place. OpenSSH gives 120 (LoginGraceTime) on
*  machines with a hundred places. */
#define KEX_SECONDS       20
#define LOGIN_SECONDS     60
#define PASSWORD_TRIES    3
#define AUTH_ATTEMPTS     10
#define RELAY_BUF         4096
#define CHILD_POLL_MS     100

#define TERM_MAX          48

typedef struct
{
	int   used;
	int   ch;                       /* the SSH channel                      */
	int   started;                  /* shell, exec or sftp is running       */
	int   pty;                      /* pty-req came                         */
	char  term[TERM_MAX];
	int   cols, rows;
	int   cc[NCCS];                 /* control characters asked for, or -1  */
	char  lang[32];

	int   pid, pgid;                /* the child, 0 when none               */
	int   exited, wstatus;
	int   master;                   /* the pty's master, or -1              */
	int   to_child;                 /* where the channel's data goes, or -1 */
	int   from[2];                  /* stdout (or the master), stderr       */

	unsigned char in[RELAY_BUF];    /* from the channel, not yet written    */
	int   inlen, inpos;
	unsigned char out[2][RELAY_BUF];/* from the child, not yet sent         */
	int   outlen[2], outpos[2];
	int   peer_eof;

	sftpd *sftp;
	int   done;                     /* our CLOSE is out                     */
} sess;

static ssh_conn   *conn;
static sshd_config cfg;
static char        who[32];         /* "10.0.2.2:51234"                     */
static char        conn_env[80];    /* SSH_CONNECTION's value               */
static sess        S[SSH_MAX_CHANNELS];
static int         password_fails, auth_fails;

/* ------------------------------------------------------------------ */
/* Ending                                                              */
/* ------------------------------------------------------------------ */

static void hang_up(sess *s)
{
	if(s->master >= 0)
	{
		/* The pty hangs up: SIGHUP to the session leader -- the shell --
		*  and the group in front. */
		close(s->master);
	}
	else if(s->pid > 0 && !s->exited)
		kill(-s->pgid, SIGHUP);
	if(s->to_child >= 0 && s->to_child != s->master) close(s->to_child);
	if(s->from[0] >= 0 && s->from[0] != s->master) close(s->from[0]);
	if(s->from[1] >= 0) close(s->from[1]);
	s->master = s->to_child = s->from[0] = s->from[1] = -1;
	if(s->sftp) sftpd_free(s->sftp);
	s->sftp = 0;
}

static void sess_free(sess *s)
{
	hang_up(s);
	if(s->pid > 0 && !s->exited) waitpid(s->pid, 0, WNOHANG);
	memset(s, 0, sizeof(*s));
}

/* ------------------------------------------------------------------ */
/* The login                                                           */
/* ------------------------------------------------------------------ */

/* 1 when key is one of the lines of /ETC/SSH/AUTHKEYS. Read afresh for
*  every attempt, so that a key added meanwhile counts at once.
*
*  A LINE WITH OPTIONS IS NOT USED. OpenSSH's authorized_keys lets a line
*  start with options -- from="10.0.0.0/8", command="backup", restrict,
*  no-pty, cert-authority, expiry-time= -- and every one of them narrows
*  what the key may do. sshd implements none of them. Taking such a line
*  as a plain key would give the key everything the options were written
*  to deny: a key meant for one backup command from one address would get
*  a shell from anywhere. So a line whose key does not stand at its start
*  is skipped, and when it holds the key being offered the log says why
*  the login was refused -- failing closed, and saying so. */
static int key_authorized(const ssh_pubkey *key)
{
	char line[2048];
	ssh_pubkey k;
	FILE *f = fopen(SSHD_AUTHKEYS, "r");
	int found = 0, no = 0;

	if(f == 0) return 0;
	while(!found && fgets(line, sizeof(line), f))
	{
		char *p = line;
		const char *type;
		size_t tlen;

		no++;
		while(*p == ' ' || *p == '\t') p++;
		if(*p == '#' || *p == '\n' || *p == '\r' || *p == 0) continue;
		if(ssh_pubkey_parse(p, &k, 0) != 0 || !ssh_pubkey_equal(&k, key))
			continue;
		type = ssh_pubkey_type_name(&k);
		tlen = strlen(type);
		if(strncmp(p, type, tlen) != 0 || (p[tlen] != ' ' && p[tlen] != '\t'))
		{
			sshd_log("%s: the key is on line %d of %s, which has options; "
			         "sshd obeys none, so that line is not used", who, no,
			         SSHD_AUTHKEYS);
			continue;
		}
		found = 1;
	}
	fclose(f);
	return found;
}

static const char *methods(void)
{
	return cfg.password[0] ? "publickey,password" : "publickey";
}

/* The DISCONNECT for a login that has had its chances. */
static void too_many(void)
{
	sshd_log("%s: too many authentication failures, disconnected", who);
	ssh_disconnect(conn, "Too many authentication failures");
}

static void on_auth(ssh_request *r)
{
	ssh_pubkey key;
	char pw[256], fp[SSH_FINGERPRINT_LEN];
	int user_ok = strcmp(r->user, cfg.user) == 0;
	int rc, has_sig, ok;

	/* The name is the client's to choose, and it goes into the log, which
	*  is somebody's terminal (the console, or the Terminal sshd was typed
	*  into): control characters in it become '?' there. r->user itself
	*  stays as sent, for the comparison above. */
	char user[sizeof(r->user)];

	strcpy(user, r->user);
	ssh_printable(user, 0);

	if(strcmp(r->service, "ssh-connection") != 0)
	{
		ssh_auth_reply(conn, SSH_AUTH_FAIL, methods());
		return;
	}

	if(strcmp(r->name, "publickey") == 0)
	{
		rc = ssh_request_publickey(conn, r, &key, &has_sig);
		/* The file is read whether the user is right or not, so that the
		*  answer takes as long for a wrong name as for a wrong key. */
		ok = rc == 0 && key_authorized(&key);
		ok = ok && user_ok;
		if(ok && !has_sig)
		{
			ssh_auth_reply(conn, SSH_AUTH_PK_OK, 0);
			return;
		}
		if(ok)
		{
			ssh_pubkey_fingerprint(&key, fp, sizeof(fp));
			sshd_log("%s: %s logged in with key %s %s", who, user,
			         ssh_pubkey_short_name(&key), fp);
			ssh_auth_reply(conn, SSH_AUTH_OK, 0);
			return;
		}
		if(rc == 0 && has_sig)
			sshd_dbg("%s: key for %s not in %s", who, user, SSHD_AUTHKEYS);
		else if(rc != 0)
			sshd_dbg("%s: publickey for %s: %s", who, user, ssh_strerror(rc));
		auth_fails++;
	}
	else if(strcmp(r->name, "password") == 0 && cfg.password[0])
	{
		rc = ssh_request_password(conn, r, pw, sizeof(pw));
		/* Checked whether the user is right or not: the time it takes is
		*  the same either way. */
		ok = rc == 0 && ssh_password_check(pw, cfg.password) == 0 && user_ok;
		ssh_wipe(pw, sizeof(pw));            /* not a memset() it may drop */
		if(ok)
		{
			sshd_log("%s: %s logged in with a password", who, user);
			ssh_auth_reply(conn, SSH_AUTH_OK, 0);
			return;
		}
		password_fails++;
		auth_fails++;
		sshd_log("%s: wrong password for %s (%d of %d)", who, user,
		         password_fails, PASSWORD_TRIES);
	}
	else if(strcmp(r->name, "none") != 0)
		auth_fails++;

	ssh_auth_reply(conn, SSH_AUTH_FAIL, methods());
	if(password_fails >= PASSWORD_TRIES || auth_fails >= AUTH_ATTEMPTS)
		too_many();
}

/* ------------------------------------------------------------------ */
/* Starting what a channel runs                                        */
/* ------------------------------------------------------------------ */

static void nonblock(int fd)
{
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

/* The environment of the shell: the system's TZ and LANG, and what a login
*  on Unix has. */
static int build_env(sess *s, char **env, char store[][96], int max)
{
	const char *tz = getenv("TZ"), *lang = getenv("LANG");
	int n = 0;

	snprintf(store[n], 96, "PATH=/BIN");                       env[n] = store[n]; n++;
	snprintf(store[n], 96, "HOME=/");                          env[n] = store[n]; n++;
	snprintf(store[n], 96, "USER=%s", cfg.user);               env[n] = store[n]; n++;
	snprintf(store[n], 96, "LOGNAME=%s", cfg.user);            env[n] = store[n]; n++;
	snprintf(store[n], 96, "SHELL=%s", SSHD_SHELL);            env[n] = store[n]; n++;
	snprintf(store[n], 96, "TERM=%s", s->term[0] ? s->term : "dumb");
	env[n] = store[n]; n++;
	if(s->lang[0]) lang = s->lang;
	if(lang) { snprintf(store[n], 96, "LANG=%s", lang); env[n] = store[n]; n++; }
	if(tz)   { snprintf(store[n], 96, "TZ=%s", tz);     env[n] = store[n]; n++; }
	snprintf(store[n], 96, "SSH_CONNECTION=%s", conn_env);     env[n] = store[n]; n++;
	if(n >= max) n = max - 1;
	env[n] = 0;
	return n;
}

/* The shell (command 0) or "sh -c command", on a pty when one was asked
*  for. 0, or -1 when it could not be started. */
static int start_child(sess *s, const char *command)
{
	char *argv[4], *env[12], store[11][96];
	tos_spawn_opts o;
	struct winsize ws;
	struct termios t;
	int in[2] = { -1, -1 }, out[2] = { -1, -1 }, err[2] = { -1, -1 };
	int m = -1, sl = -1, pid, i;

	argv[0] = "sh";
	argv[1] = command ? "-c" : 0;
	argv[2] = (char *)command;
	argv[3] = 0;
	build_env(s, env, store, 12);
	memset(&o, 0, sizeof(o));

	if(s->pty)
	{
		memset(&ws, 0, sizeof(ws));
		ws.ws_col = (unsigned short)(s->cols > 0 && s->cols < 1000 ? s->cols : 80);
		ws.ws_row = (unsigned short)(s->rows > 0 && s->rows < 1000 ? s->rows : 24);
		if(openpty(&m, &sl, 0, 0, &ws) != 0)
		{
			sshd_log("%s: no pseudo-terminal: %s", who, strerror(errno));
			return -1;
		}
		if(tcgetattr(sl, &t) == 0)
		{
			for(i = 0; i < NCCS; i++)
				if(s->cc[i] >= 0) t.c_cc[i] = (cc_t)s->cc[i];
			tcsetattr(sl, TCSANOW, &t);
		}
		fcntl(m, F_SETFD, FD_CLOEXEC);
		fcntl(sl, F_SETFD, FD_CLOEXEC);
		o.fd_in = o.fd_out = o.fd_err = sl;
		o.flags = TOS_SPAWN_SETSID;
		pid = tos_spawnv(SSHD_SHELL, argv, env, &o);
		close(sl);
		if(pid < 0)
		{
			close(m);
			sshd_log("%s: cannot start %s: %s", who, SSHD_SHELL, strerror(-pid));
			return -1;
		}
		nonblock(m);
		s->master = s->to_child = s->from[0] = m;
		s->from[1] = -1;
	}
	else
	{
		if(pipe2(in, O_CLOEXEC) != 0 || pipe2(out, O_CLOEXEC) != 0 ||
		   pipe2(err, O_CLOEXEC) != 0)
		{
			sshd_log("%s: no pipes: %s", who, strerror(errno));
			goto fail;
		}
		o.fd_in  = in[0];
		o.fd_out = out[1];
		o.fd_err = err[1];
		o.flags  = TOS_SPAWN_PGROUP;      /* its own group, for SIGHUP  */
		o.pgid   = 0;
		pid = tos_spawnv(SSHD_SHELL, argv, env, &o);
		if(pid < 0)
		{
			sshd_log("%s: cannot start %s: %s", who, SSHD_SHELL, strerror(-pid));
			goto fail;
		}
		close(in[0]);
		close(out[1]);
		close(err[1]);
		nonblock(in[1]);
		nonblock(out[0]);
		nonblock(err[0]);
		s->master   = -1;
		s->to_child = in[1];
		s->from[0]  = out[0];
		s->from[1]  = err[0];
	}
	s->pid = s->pgid = pid;
	sshd_dbg("%s: channel %d: %s%s%s (pid %d)%s", who, s->ch,
	         command ? "sh -c " : "a shell", command ? command : "", "",
	         pid, s->pty ? " on a pty" : "");
	return 0;

fail:
	for(i = 0; i < 2; i++)
	{
		if(in[i] >= 0) close(in[i]);
		if(out[i] >= 0) close(out[i]);
		if(err[i] >= 0) close(err[i]);
	}
	return -1;
}

/* ------------------------------------------------------------------ */
/* Requests                                                            */
/* ------------------------------------------------------------------ */

static sess *by_channel(int ch)
{
	int i;

	for(i = 0; i < SSH_MAX_CHANNELS; i++)
		if(S[i].used && !S[i].done && S[i].ch == ch) return &S[i];
	return 0;
}

/* A string field of a request into out (NUL-terminated), 0 or -1. */
static int get_string(const unsigned char **p, size_t *len, char *out, size_t cap)
{
	uint32_t n;

	if(*len < 4) return -1;
	n = ((uint32_t)(*p)[0] << 24) | ((uint32_t)(*p)[1] << 16) |
	    ((uint32_t)(*p)[2] << 8) | (*p)[3];
	if(n > *len - 4) return -1;
	if(out)
	{
		if(n >= cap || memchr(*p + 4, 0, n)) return -1;
		memcpy(out, *p + 4, n);
		out[n] = 0;
	}
	*p += 4 + n;
	*len -= 4 + n;
	return 0;
}

static int get_u32(const unsigned char **p, size_t *len, uint32_t *v)
{
	if(*len < 4) return -1;
	*v = ((uint32_t)(*p)[0] << 24) | ((uint32_t)(*p)[1] << 16) |
	     ((uint32_t)(*p)[2] << 8) | (*p)[3];
	*p += 4;
	*len -= 4;
	return 0;
}

/* RFC 4254 section 8: the encoded terminal modes. Only the control
*  characters the line discipline has are taken; the flags stay as the
*  pty starts (canonical, echo, ICRNL, OPOST). */
static void pty_modes(sess *s, const unsigned char *p, size_t len)
{
	static const struct { int op, cc; } map[] = {
		{ 1, VINTR }, { 2, VQUIT }, { 3, VERASE }, { 4, VKILL },
		{ 5, VEOF },  { 13, VWERASE } };
	size_t i;

	while(len >= 1 && p[0] != 0 && p[0] < 160)
	{
		uint32_t v;
		int op = p[0];

		p++;
		len--;
		if(get_u32(&p, &len, &v) != 0) return;
		for(i = 0; i < sizeof(map) / sizeof(map[0]); i++)
			if(map[i].op == op && v < 256 && v != 255)
				s->cc[map[i].cc] = (int)v;
	}
}

static int signal_number(const char *name)
{
	static const struct { const char *n; int sig; } t[] = {
		{ "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT },
		{ "KILL", SIGKILL }, { "TERM", SIGTERM }, { "USR1", SIGUSR1 },
		{ "USR2", SIGUSR2 }, { "ABRT", SIGABRT }, { "ALRM", SIGALRM } };
	size_t i;

	for(i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		if(strcmp(t[i].n, name) == 0) return t[i].sig;
	return 0;
}

static const char *signal_name(int sig)
{
	switch(sig)
	{
	case SIGHUP:  return "HUP";
	case SIGINT:  return "INT";
	case SIGQUIT: return "QUIT";
	case SIGILL:  return "ILL";
	case SIGTRAP: return "TRAP";
	case SIGABRT: return "ABRT";
	case SIGFPE:  return "FPE";
	case SIGKILL: return "KILL";
	case SIGSEGV: return "SEGV";
	case SIGPIPE: return "PIPE";
	case SIGALRM: return "ALRM";
	case SIGTERM: return "TERM";
	case SIGUSR1: return "USR1";
	case SIGUSR2: return "USR2";
	default:      return "KILL";
	}
}

static void on_channel_open(ssh_request *r)
{
	int i, n, ch;

	if(strcmp(r->name, "session") != 0)
	{
		sshd_dbg("%s: refused a \"%s\" channel", who, ssh_printable(r->name, 0));
		ssh_request_reply(conn, 0);
		return;
	}
	for(i = 0; i < SSH_MAX_CHANNELS && S[i].used; i++)
		;
	if(i == SSH_MAX_CHANNELS)
	{
		ssh_request_reply(conn, 0);
		return;
	}
	ch = ssh_request_reply(conn, 1);
	if(ch < 0) return;
	/* A channel we closed whose number the library has given out again:
	*  the client's CLOSE for it came, and pump() has not seen that yet. */
	for(n = 0; n < SSH_MAX_CHANNELS; n++)
		if(S[n].used && S[n].done && S[n].ch == ch) sess_free(&S[n]);
	memset(&S[i], 0, sizeof(S[i]));
	S[i].used = 1;
	S[i].ch = ch;
	S[i].master = S[i].to_child = S[i].from[0] = S[i].from[1] = -1;
	for(ch = 0; ch < NCCS; ch++) S[i].cc[ch] = -1;
}

static void on_channel_request(ssh_request *r)
{
	sess *s = by_channel(r->channel);
	const unsigned char *p = r->data;
	size_t len = r->len;
	char name[64], value[96], *cmd;
	uint32_t cols, rows, v;
	struct winsize ws;
	int ok = 0;

	if(s == 0 || s->done)
	{
		ssh_request_reply(conn, 0);
		return;
	}

	if(strcmp(r->name, "pty-req") == 0)
	{
		if(!s->started && get_string(&p, &len, s->term, sizeof(s->term)) == 0 &&
		   get_u32(&p, &len, &cols) == 0 && get_u32(&p, &len, &rows) == 0 &&
		   get_u32(&p, &len, &v) == 0 && get_u32(&p, &len, &v) == 0)
		{
			s->pty = 1;
			s->cols = (int)cols;
			s->rows = (int)rows;
			if(len >= 4)
			{
				uint32_t n;

				get_u32(&p, &len, &n);
				if(n <= len) pty_modes(s, p, n);
			}
			ok = 1;
		}
	}
	else if(strcmp(r->name, "env") == 0)
	{
		if(get_string(&p, &len, name, sizeof(name)) == 0 &&
		   get_string(&p, &len, value, sizeof(value)) == 0)
		{
			if(strcmp(name, "LANG") == 0 && strlen(value) < sizeof(s->lang))
			{
				strcpy(s->lang, value);
				ok = 1;
			}
			else if(strcmp(name, "TERM") == 0 && strlen(value) < sizeof(s->term))
			{
				strcpy(s->term, value);
				ok = 1;
			}
		}
	}
	else if(strcmp(r->name, "shell") == 0 && !s->started)
	{
		ok = start_child(s, 0) == 0;
		s->started = 1;
		if(ok) sshd_log("%s: shell%s", who, s->pty ? " on a pty" : "");
	}
	else if(strcmp(r->name, "exec") == 0 && !s->started)
	{
		/* The command as one string; it may be long, up to what spawnv()
		*  takes (2 KiB of arguments and environment together). */
		uint32_t n;

		if(get_u32(&p, &len, &n) == 0 && n <= len && n < 1800 &&
		   memchr(p, 0, n) == 0 && (cmd = malloc(n + 1)) != 0)
		{
			memcpy(cmd, p, n);
			cmd[n] = 0;
			ok = start_child(s, cmd) == 0;
			if(ok) sshd_dbg("%s: exec %s", who, ssh_printable(cmd, 0));
			free(cmd);
		}
		s->started = 1;
	}
	else if(strcmp(r->name, "subsystem") == 0 && !s->started)
	{
		if(get_string(&p, &len, name, sizeof(name)) == 0 &&
		   strcmp(name, "sftp") == 0)
		{
			s->sftp = sftpd_new();
			ok = s->sftp != 0;
			if(ok) sshd_log("%s: sftp", who);
		}
		s->started = 1;
	}
	else if(strcmp(r->name, "window-change") == 0)
	{
		if(get_u32(&p, &len, &cols) == 0 && get_u32(&p, &len, &rows) == 0)
		{
			s->cols = (int)cols;
			s->rows = (int)rows;
			if(s->master >= 0 && cols > 0 && rows > 0 && cols < 1000 && rows < 1000)
			{
				memset(&ws, 0, sizeof(ws));
				ws.ws_col = (unsigned short)cols;
				ws.ws_row = (unsigned short)rows;
				ioctl(s->master, TIOCSWINSZ, &ws);
			}
			ok = 1;
		}
	}
	else if(strcmp(r->name, "signal") == 0)
	{
		int sig;

		if(get_string(&p, &len, name, sizeof(name)) == 0 &&
		   (sig = signal_number(name)) != 0 && s->pid > 0 && !s->exited)
		{
			kill(-s->pgid, sig);
			ok = 1;
		}
	}
	/* Anything else -- x11-req, auth-agent-req@openssh.com, keepalives --
	*  is refused, which is the answer a client expects for what a server
	*  does not do. */
	ssh_request_reply(conn, ok);
}

static void on_request(ssh_request *r)
{
	switch(r->kind)
	{
	case SSH_REQ_AUTH:          on_auth(r); break;
	case SSH_REQ_CHANNEL_OPEN:  on_channel_open(r); break;
	case SSH_REQ_CHANNEL:       on_channel_request(r); break;
	default:                    ssh_request_reply(conn, 0); break;
	}
}

/* ------------------------------------------------------------------ */
/* Moving bytes                                                        */
/* ------------------------------------------------------------------ */

/* The program's end, told to the client: exit-status (or exit-signal),
*  EOF, CLOSE. */
static void finish(sess *s)
{
	unsigned char b[64];
	const char *name;
	size_t n;

	if(s->pid > 0)
	{
		if(WIFSIGNALED(s->wstatus))
		{
			name = signal_name(WTERMSIG(s->wstatus));
			n = strlen(name);
			b[0] = 0; b[1] = 0; b[2] = 0; b[3] = (unsigned char)n;
			memcpy(b + 4, name, n);
			b[4 + n] = 0;                                 /* core dumped */
			memset(b + 5 + n, 0, 8);                      /* message, lang */
			ssh_channel_request(conn, s->ch, "exit-signal", 0, b, 13 + n);
			sshd_dbg("%s: channel %d: killed by SIG%s", who, s->ch, name);
		}
		else
		{
			ssh_channel_exit_status(conn, s->ch, (uint32_t)WEXITSTATUS(s->wstatus));
			sshd_dbg("%s: channel %d: exit status %d", who, s->ch,
			         WEXITSTATUS(s->wstatus));
		}
	}
	else
		ssh_channel_exit_status(conn, s->ch, 0);
	ssh_channel_eof(conn, s->ch);
	ssh_channel_close(conn, s->ch);
	s->done = 1;
	hang_up(s);
}

static void pump_sftp(sess *s, int st)
{
	const unsigned char *o;
	size_t room, len;
	int n;

	for(;;)
	{
		int moved = 0;

		room = sftpd_room(s->sftp);
		if(room > sizeof(s->in)) room = sizeof(s->in);
		if(room > 0)
		{
			n = ssh_read(conn, s->ch, s->in, room, 0);
			if(n > 0)
			{
				sftpd_input(s->sftp, s->in, (size_t)n);
				moved = 1;
			}
			else if(n == 0)
				s->peer_eof = 1;
		}
		if(sftpd_run(s->sftp) != 0)
		{
			sshd_log("%s: sftp: the client broke the protocol", who);
			finish(s);
			return;
		}
		o = sftpd_output(s->sftp, &len);
		if(len > 0)
		{
			n = ssh_write(conn, s->ch, o, len, 0);
			if(n > 0)
			{
				sftpd_sent(s->sftp, (size_t)n);
				moved = 1;
			}
		}
		if(!moved) break;
	}
	(void)st;
	/* The client is done (EOF) and every answer is out. */
	o = sftpd_output(s->sftp, &len);
	if(s->peer_eof && len == 0) finish(s);
}

static void pump_child(sess *s)
{
	int k, n;

	/* The channel's data into the program. */
	if(s->inlen == 0 && !s->peer_eof)
	{
		n = ssh_read(conn, s->ch, s->in, sizeof(s->in), 0);
		if(n > 0)
		{
			s->inlen = n;
			s->inpos = 0;
		}
		else if(n == 0)
		{
			/* EOF: the end of the command's input. A terminal has no
			*  such thing -- the shell on it reads until "exit". */
			s->peer_eof = 1;
			if(s->master < 0 && s->to_child >= 0)
			{
				close(s->to_child);
				s->to_child = -1;
			}
		}
	}
	if(s->inlen > 0)
	{
		if(s->to_child < 0)
			s->inlen = 0;
		else
		{
			n = (int)write(s->to_child, s->in + s->inpos, (size_t)(s->inlen - s->inpos));
			if(n > 0)
			{
				s->inpos += n;
				if(s->inpos >= s->inlen) s->inlen = s->inpos = 0;
			}
			else if(n < 0 && errno != EAGAIN)
				s->inlen = s->inpos = 0;       /* nobody reads: dropped */
		}
	}
	/* Extended data from the client means nothing to a program. */
	{
		unsigned char junk[256];

		while(ssh_read(conn, s->ch, junk, sizeof(junk), 1) > 0)
			;
	}

	if(s->pid > 0 && !s->exited && waitpid(s->pid, &s->wstatus, WNOHANG) == s->pid)
		s->exited = 1;

	/* The program's output into the channel. */
	for(k = 0; k < 2; k++)
	{
		for(;;)
		{
			if(s->outlen[k] == 0 && s->from[k] >= 0)
			{
				n = (int)read(s->from[k], s->out[k], RELAY_BUF);
				if(n > 0)
				{
					s->outlen[k] = n;
					s->outpos[k] = 0;
				}
				else if(n == 0 || errno != EAGAIN || s->exited)
				{
					/* The end, or -- the program having ended -- all
					*  there will be. */
					if(s->from[k] != s->master) close(s->from[k]);
					s->from[k] = -1;
				}
			}
			if(s->outlen[k] == 0) break;
			n = ssh_write(conn, s->ch, s->out[k] + s->outpos[k],
			              (size_t)(s->outlen[k] - s->outpos[k]), k);
			if(n == SSH_AGAIN) break;
			if(n < 0)
			{
				s->outlen[k] = 0;                /* the channel is gone */
				break;
			}
			s->outpos[k] += n;
			if(s->outpos[k] >= s->outlen[k]) s->outlen[k] = s->outpos[k] = 0;
		}
	}

	if(s->exited && s->from[0] < 0 && s->from[1] < 0 &&
	   s->outlen[0] == 0 && s->outlen[1] == 0)
		finish(s);
}

static void pump(sess *s)
{
	int st = ssh_channel_state(conn, s->ch);

	if(s->done)
	{
		/* Our CLOSE is out; the library lets the number go once the
		*  client's comes. */
		if(st == 0 || (st & SSH_CH_PEER_CLOSE)) sess_free(s);
		return;
	}
	if(st & SSH_CH_PEER_CLOSE)
	{
		/* The client closed first: hang up, then close our side. */
		sshd_dbg("%s: channel %d closed by the client", who, s->ch);
		hang_up(s);
		ssh_channel_close(conn, s->ch);
		sess_free(s);
		return;
	}
	if(s->sftp) pump_sftp(s, st);
	else if(s->pid > 0) pump_child(s);
	else if(s->started) finish(s);            /* refused, or failed to start */
}

/* What to poll for besides the socket. */
static int poll_set(struct pollfd *p, int max, int *child_running)
{
	int i, k, n = 0;

	*child_running = 0;
	for(i = 0; i < SSH_MAX_CHANNELS; i++)
	{
		sess *s = &S[i];

		if(!s->used || s->done || s->sftp) continue;
		if(s->pid > 0 && !s->exited) *child_running = 1;
		if(s->to_child >= 0 && s->inlen > 0 && n < max)
		{
			p[n].fd = s->to_child;
			p[n].events = POLLOUT;
			p[n].revents = 0;
			n++;
		}
		for(k = 0; k < 2; k++)
			if(s->from[k] >= 0 && s->outlen[k] == 0 && n < max)
			{
				p[n].fd = s->from[k];
				p[n].events = POLLIN;
				p[n].revents = 0;
				n++;
			}
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* The connection                                                      */
/* ------------------------------------------------------------------ */

/* The listener gave this process the write end of a pipe as descriptor
*  1, and is told on it once the client has logged in: one byte, 'A'
*  (sshd.c, read_status()). Closing it says the session is over, a moment
*  before the process is, so that the place is free for a client that
*  connects again at once. "sshd -i" started another way has something
*  else on 1, or nothing, and is told nothing: only a pipe is written to. */
static int listener_pipe(void)
{
	struct stat st;

	return fstat(1, &st) == 0 && S_ISFIFO(st.st_mode);
}

static void tell_listener(int logged_in)
{
	if(!listener_pipe()) return;
	if(logged_in)
		write(1, "A", 1);
	else
		close(1);
}

static void addresses(void)
{
	struct sockaddr_in peer, me;
	socklen_t len;
	char a[INET_ADDRSTRLEN], b[INET_ADDRSTRLEN];

	memset(&peer, 0, sizeof(peer));
	memset(&me, 0, sizeof(me));
	len = sizeof(peer);
	getpeername(0, (struct sockaddr *)&peer, &len);
	len = sizeof(me);
	getsockname(0, (struct sockaddr *)&me, &len);
	inet_ntop(AF_INET, &peer.sin_addr, a, sizeof(a));
	inet_ntop(AF_INET, &me.sin_addr, b, sizeof(b));
	snprintf(who, sizeof(who), "%s:%u", a, (unsigned)ntohs(peer.sin_port));
	snprintf(conn_env, sizeof(conn_env), "%s %u %s %u", a,
	         (unsigned)ntohs(peer.sin_port), b, (unsigned)ntohs(me.sin_port));
}

int sshd_session(int debug)
{
	static ssh_privkey key;
	ssh_config sc;
	ssh_request r;
	struct pollfd p[1 + 3 * SSH_MAX_CHANNELS];
	time_t deadline, kex_deadline;
	size_t idlen;
	char desc[200];
	int rc, n, i, running, logged = 0;

	(void)debug;
	addresses();
	if(sshd_config_read(&cfg) != 0) return 1;
	rc = ssh_key_load(SSHD_HOSTKEY, &key);
	if(rc != 0)
	{
		sshd_log("%s: no host key (%s): %s", who, SSHD_HOSTKEY, ssh_strerror(rc));
		return 1;
	}
	nonblock(0);

	memset(&sc, 0, sizeof(sc));
	sc.role = SSH_ROLE_SERVER;
	sc.host_key = &key;
	conn = ssh_open(0, &sc, &rc);
	if(conn == 0)
	{
		sshd_log("%s: %s", who, ssh_strerror(rc));
		return 1;
	}
	sshd_log("connection from %s", who);
	kex_deadline = time(0) + KEX_SECONDS;
	deadline = time(0) + LOGIN_SECONDS;

	for(;;)
	{
		rc = ssh_step(conn);
		while(rc == 0 && (n = ssh_request_next(conn, &r)) == 1)
			on_request(&r);
		if(rc == 0) rc = ssh_step(conn);
		if(rc < 0) break;

		if(!ssh_authenticated(conn))
		{
			ssh_session_id(conn, &idlen);
			if(idlen == 0 && time(0) > kex_deadline)
			{
				sshd_log("%s: no key exchange within %d seconds, disconnected",
				         who, KEX_SECONDS);
				ssh_disconnect(conn, "Key exchange grace time exceeded");
				break;
			}
			if(time(0) > deadline)
			{
				sshd_log("%s: no login within %d seconds, disconnected", who,
				         LOGIN_SECONDS);
				ssh_disconnect(conn, "Login grace time exceeded");
				break;
			}
		}
		else if(!logged)
		{
			logged = 1;
			tell_listener(1);
			if(sshd_debug)
			{
				ssh_describe(conn, desc, sizeof(desc));
				sshd_dbg("%s: %s, %s", who, ssh_peer_version(conn), desc);
			}
		}

		for(i = 0; i < SSH_MAX_CHANNELS; i++)
			if(S[i].used) pump(&S[i]);

		p[0].fd = 0;
		p[0].events = (short)ssh_wants(conn);
		p[0].revents = 0;
		n = poll_set(p + 1, 3 * SSH_MAX_CHANNELS, &running);
		/* Without SIGCHLD, a running program is looked at every 100 ms;
		*  an SFTP session's answers that wait for the window, every 100
		*  ms as well. Otherwise the socket and the descriptors say when. */
		for(i = 0; i < SSH_MAX_CHANNELS; i++)
			if(S[i].used && S[i].sftp) running = 1;
		poll(p, (nfds_t)(1 + n), running ? CHILD_POLL_MS : 1000);
	}

	tell_listener(0);                         /* the place is free */
	if(rc == SSH_E_DISCONNECT || rc == SSH_E_CLOSED)
		sshd_log("%s: closed%s", who, logged ? "" : " before logging in");
	else
		sshd_log("%s: ended: %s", who, ssh_strerror(rc));
	for(i = 0; i < SSH_MAX_CHANNELS; i++)
		if(S[i].used) sess_free(&S[i]);
	ssh_close(conn);
	ssh_key_wipe(&key);
	return 0;
}
