/* TomatOS - ptytest: pipes, pseudo-terminals and process groups, from ring 3
*  Desc: Every promise docs/terminal.md makes about a pipe and a pty, checked
*        against the kernel's own answers -- no keys needed, so it runs at
*        the console like any command.
*
*    pipe      bytes through, the end of input once the writer is gone,
*              EPIPE once the reader is, O_NONBLOCK's EAGAIN both ways,
*              poll(), and a child's output read until it ends
*    pty       slave to master through ONLCR, master to slave through the
*              line discipline (echo, Backspace as ^?), raw mode with ISIG
*              off, TIOCSWINSZ on the master seen on the slave, EAGAIN, a
*              raw buffer filled to the end and then ended as a line
*    groups    getpgid(), a child put into a group of its own by spawnv(),
*              kill() of the whole group, waitpid() of the group
*    Ctrl+C    a child started as a session on the pty (TOS_SPAWN_SETSID) is
*              the terminal's foreground group; with VINTR 0 (disabled) a
*              NUL byte ends nobody; VINTR written to the master is echoed
*              as ^C but spares it, the session's leader (a shell, which
*              cannot ignore SIGINT here); a job the leader puts into a
*              group of its own and in front is ended with SIGINT, also
*              one that never reads, by Ctrl+C after Enter
*    TIOCGSID  the slave names the leader's session, the console none
*    hang-up   closing the master ends the session's leader with SIGHUP; the
*              slave reads the end of input and fails writes with EIO
*
*  The children are this program again: "ptytest child" reads its terminal
*  until it is ended, "ptytest spin" computes until it is, "ptytest echo"
*  prints one line and exits, and "ptytest lead MODE" is a session leader
*  standing in for a shell: it runs "ptytest MODE" as a job in front and
*  exits with 100 + the signal that ended it. Prints
*  "ptytest: OK", or a "ptytest: FAIL" line per check that did not hold.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

#define SELF  "/BIN/PTYTEST.ELF"

static int failures;
static volatile unsigned spins;

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("ptytest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static void nap(int ms)
{
	tos_timespec ts;

	ts.sec = 0;
	ts.nsec = ms * 1000000;
	tos_nanosleep(&ts, 0);
}

/* Everything readable on fd within ms, into buf; the count. */
static int drain(int fd, char *buf, int size, int ms)
{
	tos_pollfd pfd;
	int have;
	int n;

	have = 0;
	for (;;)
	{
		pfd.fd = fd;
		pfd.events = TOS_POLLIN;
		pfd.revents = 0;
		if (tos_poll(&pfd, 1, ms) <= 0) break;
		if (have >= size - 1) break;
		n = tos_read(fd, buf + have, (uint32_t)(size - 1 - have));
		if (n <= 0) break;
		have += n;
		ms = 50;
	}
	buf[have] = '\0';
	return have;
}

static int spawn(const char *mode, int fd, uint32_t flags)
{
	char *argv[3];
	tos_spawn_opts o;

	argv[0] = "ptytest";
	argv[1] = (char *)mode;
	argv[2] = 0;
	memset(&o, 0, sizeof(o));
	o.fd_in  = fd;
	o.fd_out = fd;
	o.fd_err = fd;
	o.flags  = flags;
	o.pgid   = 0;
	return tos_spawnv(SELF, argv, 0, &o);
}

static int signal_of(int status)
{
	return status & 0x7f;
}

static int exit_of(int status)
{
	return (status >> 8) & 0xff;
}

/* spawn() with a second word: "ptytest lead child". */
static int spawn2(const char *mode, const char *arg, int fd, uint32_t flags)
{
	char *argv[4];
	tos_spawn_opts o;

	argv[0] = "ptytest";
	argv[1] = (char *)mode;
	argv[2] = (char *)arg;
	argv[3] = 0;
	memset(&o, 0, sizeof(o));
	o.fd_in  = fd;
	o.fd_out = fd;
	o.fd_err = fd;
	o.flags  = flags;
	o.pgid   = 0;
	return tos_spawnv(SELF, argv, 0, &o);
}

/* waitpid() for at most tenths/10 seconds; 0 if pid is still running. */
static int wait_limited(int pid, int *status, int tenths)
{
	int got = 0;
	int n;

	for (n = 0; n < tenths && got == 0; n++)
	{
		got = tos_waitpid(pid, status, TOS_WNOHANG);
		if (got == 0) nap(100);
	}
	return got;
}

/* ------------------------------------------------------------------ */

static void test_pipe(void)
{
	int32_t p[2];
	tos_pollfd pfd;
	char buf[64];
	static char big[512];
	int status;
	int total;
	int pid;
	int rc;
	int n;

	rc = tos_pipe(p, 0);
	check(rc == 0, "pipe()", rc);
	if (rc != 0) return;

	n = tos_write(p[1], "xyz", 3);
	check(n == 3, "a write into a pipe", n);
	n = tos_read(p[0], buf, sizeof(buf));
	check(n == 3 && memcmp(buf, "xyz", 3) == 0, "the bytes out of it", n);

	pfd.fd = p[0];
	pfd.events = TOS_POLLIN;
	pfd.revents = 0;
	rc = tos_poll(&pfd, 1, 0);
	check(rc == 0, "poll() of an empty pipe", pfd.revents);

	tos_close(p[1]);
	rc = tos_poll(&pfd, 1, 0);
	check(rc == 1 && (pfd.revents & TOS_POLLHUP), "POLLHUP without a writer",
	      pfd.revents);
	n = tos_read(p[0], buf, sizeof(buf));
	check(n == 0, "the end of input without a writer", n);
	tos_close(p[0]);

	rc = tos_pipe(p, 0);
	tos_close(p[0]);
	n = tos_write(p[1], "x", 1);
	check(n == -TOS_EPIPE, "EPIPE without a reader", n);
	tos_close(p[1]);

	rc = tos_pipe(p, TOS_O_NONBLOCK);
	check(rc == 0, "pipe(O_NONBLOCK)", rc);
	n = tos_read(p[0], buf, sizeof(buf));
	check(n == -TOS_EAGAIN, "EAGAIN from an empty pipe", n);
	memset(big, 'b', sizeof(big));
	total = 0;
	while ((n = tos_write(p[1], big, sizeof(big))) > 0) total += n;
	check(n == -TOS_EAGAIN && total == 4096, "a full pipe holds 4 KiB",
	      total);
	tos_close(p[0]);
	tos_close(p[1]);

	/* A child's output, until it ends. Close-on-exec, so that the child
	*  holds the write end only as its fd 1 and the end of input comes
	*  when it exits. */
	rc = tos_pipe(p, TOS_O_CLOEXEC);
	{
		char *argv[3];
		tos_spawn_opts o;

		argv[0] = "ptytest";
		argv[1] = "echo";
		argv[2] = 0;
		memset(&o, 0, sizeof(o));
		o.fd_in = -1;
		o.fd_out = p[1];
		o.fd_err = -1;
		pid = tos_spawnv(SELF, argv, 0, &o);
	}
	check(pid > 0, "a child writing into a pipe", pid);
	tos_close(p[1]);
	total = 0;
	while ((n = tos_read(p[0], buf + total, sizeof(buf) - 1 - total)) > 0)
		total += n;
	buf[total] = '\0';
	check(n == 0 && strcmp(buf, "piped\n") == 0,
	      "its output, and the end of input when it ended", total);
	tos_close(p[0]);
	if (pid > 0) tos_waitpid(pid, &status, 0);

	if (failures == 0) printf("ptytest: pipe ok\n");
}

/* ------------------------------------------------------------------ */

/* A raw buffer filled to the last byte, then canonical mode, then Enter:
*  the line discipline once wrote that newline one byte past its buffer,
*  over its own count. The line ends without it now -- 512 bytes, all of
*  them the ones written -- and the next line is an ordinary one. t is the
*  canonical mode to go back to. */
static void test_full_line(int m, int s, const tos_termios *t)
{
	static char big[600];
	tos_termios raw;
	char buf[64];
	int bad;
	int n;
	int i;

	raw = *t;
	raw.lflag &= ~(uint32_t)(TOS_ICANON | TOS_ECHO);
	raw.cc[TOS_VMIN] = 1;
	raw.cc[TOS_VTIME] = 0;
	tos_ioctl(s, TOS_TCSETS, &raw);

	memset(big, 'r', 512);
	n = tos_write(m, big, 512);
	check(n == 512, "512 bytes into a raw pty", n);

	tos_ioctl(s, TOS_TCSETS, (void *)t);
	tos_write(m, "\r", 1);

	memset(big, 0, sizeof(big));
	n = tos_read(s, big, sizeof(big));
	bad = 0;
	for (i = 0; i < n && i < (int)sizeof(big); i++)
		if (big[i] != 'r') bad++;
	check(n == 512 && bad == 0,
	      "a full raw buffer, canonical, Enter: the 512 bytes", n);

	tos_write(m, "ok\r", 3);
	n = tos_read(s, buf, sizeof(buf));
	check(n == 3 && memcmp(buf, "ok\n", 3) == 0,
	      "and the line after it is an ordinary one", n);
	drain(m, big, sizeof(big), 200);
}

static void test_pty_io(int m, int s)
{
	tos_termios t;
	tos_termios raw;
	tos_winsize ws;
	char buf[64];
	int before;
	int rc;
	int n;

	before = failures;

	n = tos_write(s, "hi\n", 3);
	check(n == 3, "a write to the slave", n);
	n = drain(m, buf, sizeof(buf), 500);
	check(n == 4 && strcmp(buf, "hi\r\n") == 0,
	      "the master reads it through ONLCR", n);

	/* The keys a, b, Backspace (^?, a pty's VERASE), c, Enter. */
	n = tos_write(m, "ab\x7f" "c\r", 5);
	check(n == 5, "a write to the master", n);
	n = tos_read(s, buf, sizeof(buf) - 1);
	check(n == 3 && memcmp(buf, "ac\n", 3) == 0,
	      "the slave reads the edited line", n);
	n = drain(m, buf, sizeof(buf), 500);
	check(strcmp(buf, "ab\b \bc\r\n") == 0, "the echo comes back", n);

	rc = tos_ioctl(s, TOS_TCGETS, &t);
	check(rc == 0 && (t.lflag & TOS_ICANON) && t.cc[TOS_VERASE] == 127,
	      "TCGETS on the slave: canonical, erase ^?", rc);
	raw = t;
	raw.lflag &= ~(uint32_t)(TOS_ICANON | TOS_ECHO | TOS_ISIG);
	raw.cc[TOS_VMIN] = 1;
	raw.cc[TOS_VTIME] = 0;
	rc = tos_ioctl(s, TOS_TCSETS, &raw);
	tos_write(m, "\x03q", 2);
	n = tos_read(s, buf, sizeof(buf));
	check(n == 2 && buf[0] == 3 && buf[1] == 'q',
	      "raw with ISIG off: Ctrl+C is a byte", n);
	tos_ioctl(s, TOS_TCSETS, &t);

	test_full_line(m, s, &t);

	ws.cols = 100;
	ws.rows = 30;
	ws.xpixel = 0;
	ws.ypixel = 0;
	rc = tos_ioctl(m, TOS_TIOCSWINSZ, &ws);
	check(rc == 0, "TIOCSWINSZ on the master", rc);
	memset(&ws, 0, sizeof(ws));
	rc = tos_ioctl(s, TOS_TIOCGWINSZ, &ws);
	check(rc == 0 && ws.cols == 100 && ws.rows == 30,
	      "TIOCGWINSZ on the slave", ws.cols);

	tos_fcntl(m, TOS_F_SETFL, TOS_O_NONBLOCK);
	n = tos_read(m, buf, sizeof(buf));
	check(n == -TOS_EAGAIN, "EAGAIN from a master with nothing to read", n);
	tos_fcntl(m, TOS_F_SETFL, 0);

	if (failures == before) printf("ptytest: pty ok\n");
}

/* ------------------------------------------------------------------ */

static void test_groups(void)
{
	int status;
	int pid;
	int got;
	int before;

	before = failures;

	check(tos_getpgid(0) > 0, "getpgid(0)", tos_getpgid(0));

	pid = spawn("child", -1, TOS_SPAWN_PGROUP);
	check(pid > 0, "a child in a group of its own", pid);
	if (pid <= 0) return;
	check(tos_getpgid(pid) == pid, "it leads its group", tos_getpgid(pid));
	check(tos_getpgid(0) != pid, "the parent is not in it", tos_getpgid(0));

	got = tos_kill(-pid, TOS_SIGTERM);
	check(got == 0, "kill() of the group", got);
	got = tos_waitpid(-pid, &status, 0);
	check(got == pid && signal_of(status) == TOS_SIGTERM,
	      "waitpid() of the group: ended by SIGTERM", status);

	got = tos_kill(-pid, TOS_SIGTERM);
	check(got == -TOS_ESRCH, "an empty group", got);

	if (failures == before) printf("ptytest: groups ok\n");
}

/* ------------------------------------------------------------------ */

static void test_session(void)
{
	tos_termios t;
	tos_termios off;
	tos_winsize ws;
	int32_t fds[2];
	char buf[64];
	int status;
	int pgrp;
	int pid;
	int got;
	int n;
	int before;

	before = failures;

	ws.cols = 80;
	ws.rows = 24;
	ws.xpixel = 0;
	ws.ypixel = 0;
	got = tos_openpty(fds, &ws);
	check(got == 0, "openpty()", got);
	if (got != 0) return;
	tos_fcntl(fds[0], TOS_F_SETFD, TOS_FD_CLOEXEC);

	test_pty_io(fds[0], fds[1]);

	/* Ctrl+C. */
	pid = spawn("child", fds[1], TOS_SPAWN_SETSID);
	check(pid > 0, "a session on the pty", pid);
	if (pid <= 0) return;
	pgrp = 0;
	got = tos_ioctl(fds[0], TOS_TIOCGPGRP, &pgrp);
	check(got == 0 && pgrp == pid, "it is the terminal's foreground group",
	      pgrp);
	nap(100);

	/* VINTR 0 is "no interrupt character" (_POSIX_VDISABLE), not NUL. */
	got = tos_ioctl(fds[0], TOS_TCGETS, &t);
	check(got == 0, "TCGETS on the master", got);
	off = t;
	off.cc[TOS_VINTR] = 0;
	tos_ioctl(fds[0], TOS_TCSETS, &off);
	tos_write(fds[0], "\0", 1);
	nap(200);
	got = tos_waitpid(pid, &status, TOS_WNOHANG);
	check(got == 0, "with VINTR 0 a NUL byte ends nobody", got);
	tos_ioctl(fds[0], TOS_TCSETS, &t);
	if (got == 0) printf("ptytest: vdisable ok\n");

	got = -1;
	check(tos_ioctl(fds[1], TOS_TIOCGSID, &got) == 0 && got == pid,
	      "TIOCGSID names the leader's session", got);
	/* fd 0 is the console when this is typed there, which is no
	*  session's terminal; in the Terminal it is a pty with a session. */
	n = tos_ioctl(0, TOS_TIOCGSID, &got);
	check(n == -TOS_ENOTTY || (n == 0 && got > 0),
	      "TIOCGSID on fd 0: ENOTTY for the console, else a session", n);

	/* The leader in front: Ctrl+C is echoed and the line thrown away,
	*  but the leader stays -- it is the Terminal's or sshd's shell. */
	tos_write(fds[0], "x\x03", 2);
	nap(300);
	got = tos_waitpid(pid, &status, TOS_WNOHANG);
	check(got == 0, "Ctrl+C spares the session's leader", got);
	n = drain(fds[0], buf, sizeof(buf), 500);
	check(n >= 3 && strstr(buf, "^C") != 0, "the terminal echoes ^C", n);
	if (got == 0)
	{
		tos_kill(pid, TOS_SIGKILL);
		tos_waitpid(pid, &status, 0);
		printf("ptytest: leader spared ok\n");
	}

	/* A job of the leader's, in front: Ctrl+C ends it with SIGINT. */
	pid = spawn2("lead", "child", fds[1], TOS_SPAWN_SETSID);
	check(pid > 0, "a leader with a job", pid);
	if (pid > 0)
	{
		nap(300);
		tos_write(fds[0], "x\x03", 2);
		got = wait_limited(pid, &status, 30);
		check(got == pid && exit_of(status) == 100 + TOS_SIGINT,
		      "Ctrl+C ends the job in front with SIGINT", status);
		if (got == pid && exit_of(status) == 100 + TOS_SIGINT)
			printf("ptytest: ctrl+c ok\n");
		drain(fds[0], buf, sizeof(buf), 200);
	}

	/* Ctrl+C for a program that does not read: Enter, and then it computes
	*  for ever. The finished line nobody reads used to hold the ^C behind
	*  it in the pty's queue. Waited for with a limit, so that a kernel
	*  that loses the key fails the check instead of hanging the test. */
	pid = spawn2("lead", "spin", fds[1], TOS_SPAWN_SETSID);
	check(pid > 0, "a job that never reads", pid);
	if (pid > 0)
	{
		nap(300);
		tos_write(fds[0], "line\r", 5);
		tos_write(fds[0], "\x03", 1);
		got = wait_limited(pid, &status, 30);
		check(got == pid && exit_of(status) == 100 + TOS_SIGINT,
		      "Ctrl+C ends a program that does not read", status);
		if (got == 0)
		{
			/* The job is in the leader's session and ends with it
			*  at the hang-up below at the latest. */
			tos_kill(pid, TOS_SIGKILL);
			tos_waitpid(pid, &status, 0);
		}
		else if (got == pid && exit_of(status) == 100 + TOS_SIGINT)
			printf("ptytest: busy ctrl+c ok\n");
		drain(fds[0], buf, sizeof(buf), 200);
	}

	/* The hang-up. */
	pid = spawn("child", fds[1], TOS_SPAWN_SETSID);
	check(pid > 0, "a second session on the pty", pid);
	nap(100);
	tos_close(fds[0]);
	got = tos_waitpid(pid, &status, 0);
	check(got == pid && signal_of(status) == TOS_SIGHUP,
	      "closing the master ends the session with SIGHUP", status);
	n = tos_read(fds[1], buf, sizeof(buf));
	check(n == 0, "the slave reads the end of input after the hang-up", n);
	n = tos_write(fds[1], "x", 1);
	check(n == -TOS_EIO, "and fails a write with EIO", n);
	tos_close(fds[1]);

	if (failures == before) printf("ptytest: hang-up ok\n");
}

int main(int argc, char **argv)
{
	char buf[16];

	if (argc > 1 && strcmp(argv[1], "child") == 0)
	{
		/* Read the terminal until something ends this program. */
		for (;;)
			if (tos_read(0, buf, sizeof(buf)) <= 0) nap(50);
	}
	if (argc > 2 && strcmp(argv[1], "lead") == 0)
	{
		/* A session leader doing what sh does with a job: a group of
		*  its own, in front, waited for. The exit status says how it
		*  ended: 100 + the signal, or 99 if it was not one. */
		int pid;
		int status;

		pid = spawn(argv[2], 0, TOS_SPAWN_PGROUP);
		if (pid <= 0) return 98;
		if (tos_ioctl(0, TOS_TIOCSPGRP, &pid) != 0) return 97;
		if (tos_waitpid(pid, &status, 0) != pid) return 96;
		return signal_of(status) != 0 ? 100 + signal_of(status) : 99;
	}
	if (argc > 1 && strcmp(argv[1], "spin") == 0)
	{
		/* Never reads: only a signal ends this. */
		for (;;)
			spins++;
	}
	if (argc > 1 && strcmp(argv[1], "echo") == 0)
	{
		tos_write(1, "piped\n", 6);
		return 0;
	}

	test_pipe();
	test_groups();
	test_session();

	if (failures != 0)
	{
		printf("ptytest: %d checks failed\n", failures);
		return 1;
	}
	printf("ptytest: OK\n");
	return 0;
}
