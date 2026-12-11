/* TomatOS - proctest: processes and time, from ring 3
*  Desc: spawnv(), waitpid(), kill(), getppid() and the clocks, by a program
*        that starts copies of itself.
*
*  Run without arguments it is the parent: it spawns itself with a word in
*  argv[1] that says what the child is to do -- exit with 7, sleep, fault,
*  write to a file it never closes -- and checks what waitpid() reports
*  about each, and that a file the child left open is closed by the time
*  waitpid() answers. It also checks the errors spawnv() and waitpid() give
*  when there is nothing to start or nothing to wait for, and that
*  nanosleep() sleeps as long as it was asked to.
*
*  Uses newlib for printf and the string functions, and talks to the
*  kernel through tomatos/sys.h directly rather than through posix_spawn()
*  and waitpid(), so every result is the raw -TOS_Exxx, with no errno in
*  between, and can be compared exactly. Prints "proctest: OK" at the end,
*  or "proctest: FAIL ..." for every check that does not hold.
*
*  The children that fault make the kernel print "Task N aborted: ..." on
*  the console. That is expected: it is the fault handler saying what it
*  did, and the point of the test is what the parent hears about it.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

/* Where the build puts this program (USER_DISK_PROGS, mk/proc.mk). */
#define SELF       "/BIN/PROCTEST.ELF"

/* What the exiting child returns, and the variable it is given. */
#define CHILD_CODE   7
#define CHILD_ENV    "PROCTEST=yes"

/* The file the writing child gets as its stdout, what it writes there, the
*  name the parent renames it to, and how many more descriptors on it the
*  child holds -- each one more file to close after the parent could have
*  been told too early, which makes the window an early report leaves
*  wider. Not certain to be hit: a parent woken early runs only at the next
*  tick, and the child may be done closing by then. */
#define OUT_PATH     "/proctest.out"
#define OUT_MOVED    "/proctest.mov"
#define OUT_TEXT     "written by the child, never closed\n"
#define OUT_HOLD     24

/* nanosleep(): how long, how many tries, and how much late is still fine on
*  an emulated machine that is busy with other things. Early is never fine. */
#define SLEEP_MS      200
#define SLEEP_TRIES     5
#define SLEEP_SLACK    30

static int failures;

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("proctest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static int64_t now_ms(int clock)
{
	tos_timespec ts;

	if (tos_clock_gettime(clock, &ts) != 0) return -1;
	return ts.sec * 1000 + ts.nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* The children                                                        */
/* ------------------------------------------------------------------ */

/* Exits with CHILD_CODE if it was started the way the parent says it
*  starts it: argv as given, the environment after argv's NULL, a parent. */
static int child_exit(int argc, char **argv)
{
	char **envp;
	int found;
	int i;

	if (argc != 3 || strcmp(argv[2], "seven") != 0) return 3;
	if (tos_getppid() <= 0) return 4;

	envp  = argv + argc + 1;
	found = 0;
	for (i = 0; envp[i] != 0; i++)
		if (strcmp(envp[i], CHILD_ENV) == 0) found = 1;
	if (!found) return 5;

	return CHILD_CODE;
}

static int child(int argc, char **argv)
{
	tos_timespec ts;

	if (strcmp(argv[1], "exit") == 0) return child_exit(argc, argv);

	if (strcmp(argv[1], "sleep") == 0)
	{
		ts.sec = 10;
		ts.nsec = 0;
		tos_nanosleep(&ts, 0);
		return 0;
	}

	if (strcmp(argv[1], "fault") == 0)
	{
		/* Through a pointer the compiler cannot see is null. A store to a
		*  literal 0 is undefined behaviour it may turn into a trap
		*  instruction of its own (GCC does from -O2), and the child would
		*  then die of SIGILL, not of the page fault being tested. */
		volatile int *volatile nowhere = 0;

		*nowhere = 1;
		return 0;
	}

	if (strcmp(argv[1], "ill") == 0)
	{
		__asm__ __volatile__ ("ud2");
		return 0;
	}

	if (strcmp(argv[1], "write") == 0 && argc == 3)
	{
		int i;

		for (i = 0; i < OUT_HOLD; i++)
		{
			if (tos_open(argv[2], TOS_O_RDONLY, 0) < 0) break;
		}
		tos_write(1, OUT_TEXT, (uint32_t)strlen(OUT_TEXT));

		/* Straight to the kernel: newlib's exit() would close stdout on
		*  the way, and the point is a child that closes nothing. */
		tos_exit(0);
	}

	return 2;
}

/* ------------------------------------------------------------------ */
/* The parent                                                          */
/* ------------------------------------------------------------------ */

/* Spawns this program with one word for the child, and no environment
*  beyond the default. */
static int spawn_child(const char *word)
{
	char *argv[3];

	argv[0] = "proctest";
	argv[1] = (char *)word;
	argv[2] = 0;
	return tos_spawnv(SELF, argv, 0, 0);
}

static void test_exit_code(void)
{
	char *argv[4];
	char *envp[2];
	int status;
	int pid;
	int rc;

	argv[0] = "proctest";
	argv[1] = "exit";
	argv[2] = "seven";
	argv[3] = 0;
	envp[0] = CHILD_ENV;
	envp[1] = 0;

	pid = tos_spawnv(SELF, argv, envp, 0);
	check(pid > 0, "spawnv() of a child", pid);
	if (pid <= 0) return;

	status = -1;
	rc = tos_waitpid(pid, &status, 0);
	check(rc == pid, "waitpid() answers the child's pid", rc);
	check(status == TOS_W_EXITCODE(CHILD_CODE),
	      "the child's exit code reaches the parent", status);

	rc = tos_waitpid(pid, &status, 0);
	check(rc == -TOS_ECHILD, "a second waitpid() for the same child", rc);

	rc = tos_waitpid(-1, &status, TOS_WNOHANG);
	check(rc == -TOS_ECHILD, "waitpid(-1, WNOHANG) without children", rc);
}

static void test_two_children(void)
{
	int status;
	int a;
	int b;
	int rc;
	int seen;
	int i;

	a = spawn_child("fault");
	b = spawn_child("ill");
	check(a > 0 && b > 0, "spawnv() of two children", a > 0 ? b : a);
	if (a <= 0 || b <= 0) return;

	seen = 0;
	for (i = 0; i < 2; i++)
	{
		status = -1;
		rc = tos_waitpid(-1, &status, 0);
		if (rc == a)
		{
			check((status & 0x7f) == TOS_SIGSEGV,
			      "a page fault is SIGSEGV", status);
			seen |= 1;
		}
		else if (rc == b)
		{
			check((status & 0x7f) == TOS_SIGILL,
			      "an invalid opcode is SIGILL", status);
			seen |= 2;
		}
		else
			check(0, "waitpid(-1) answers one of the children", rc);
	}
	check(seen == 3, "waitpid(-1) answers both children", seen);
}

static void test_kill(void)
{
	int status;
	int pid;
	int rc;

	pid = spawn_child("sleep");
	check(pid > 0, "spawnv() of a sleeping child", pid);
	if (pid <= 0) return;

	rc = tos_waitpid(pid, &status, TOS_WNOHANG);
	check(rc == 0, "waitpid(WNOHANG) while the child runs", rc);

	rc = tos_kill(pid, 0);
	check(rc == 0, "kill(pid, 0) finds the child", rc);

	rc = tos_kill(pid, TOS_SIGTERM);
	check(rc == 0, "kill(pid, SIGTERM)", rc);

	status = -1;
	rc = tos_waitpid(pid, &status, 0);
	check(rc == pid, "waitpid() after kill()", rc);
	check((status & 0x7f) == TOS_SIGTERM && (status & 0xff00) == 0,
	      "the child died of SIGTERM", status);

	rc = tos_kill(pid, 0);
	check(rc == -TOS_ESRCH, "kill(pid, 0) after the child is gone", rc);

	rc = tos_kill(TOS_OPEN_MAX * 100, 0);
	check(rc == -TOS_ESRCH, "kill() of a pid that cannot exist", rc);

	rc = tos_kill(-1, TOS_SIGKILL);
	check(rc == -TOS_EINVAL, "kill() of a process group", rc);

	rc = tos_kill(pid, 99);
	check(rc == -TOS_EINVAL, "kill() with a signal that does not exist", rc);
}

/* A child that writes to the file it was given as its stdout and exits
*  without closing it, as most programs do. Once waitpid() has answered,
*  the file is closed and can be renamed: the kernel tells the parent only
*  after the child's descriptors are gone, not before (EBUSY). */
static void test_closed_by_wait(void)
{
	tos_spawn_opts opts;
	char *argv[4];
	char buf[64];
	int status;
	int fd;
	int pid;
	int rc;

	tos_unlink(OUT_PATH);
	tos_unlink(OUT_MOVED);

	fd = tos_open(OUT_PATH, TOS_O_WRONLY | TOS_O_CREAT | TOS_O_TRUNC, 0644);
	check(fd >= 0, "create the child's stdout", fd);
	if (fd < 0) return;

	argv[0] = "proctest";
	argv[1] = "write";
	argv[2] = OUT_PATH;
	argv[3] = 0;
	opts.fd_in  = -1;
	opts.fd_out = fd;
	opts.fd_err = -1;
	opts.flags  = 0;

	pid = tos_spawnv(SELF, argv, 0, &opts);
	tos_close(fd);                  /* the child's are the only ones now */
	check(pid > 0, "spawnv() of a child with a file as stdout", pid);
	if (pid <= 0) return;

	status = -1;
	rc = tos_waitpid(pid, &status, 0);
	check(rc == pid && status == TOS_W_EXITCODE(0),
	      "waitpid() for the writing child", status);

	rc = tos_rename(OUT_PATH, OUT_MOVED);
	check(rc == 0, "a file the child never closed is closed after waitpid()",
	      rc);

	fd = tos_open(rc == 0 ? OUT_MOVED : OUT_PATH, TOS_O_RDONLY, 0);
	memset(buf, 0, sizeof(buf));
	rc = (fd >= 0) ? tos_read(fd, buf, sizeof(buf) - 1) : fd;
	if (fd >= 0) tos_close(fd);
	check(rc == (int)strlen(OUT_TEXT) && strcmp(buf, OUT_TEXT) == 0,
	      "the child's output is in the file", rc);

	tos_unlink(OUT_MOVED);
	tos_unlink(OUT_PATH);
}

static void test_spawn_errors(void)
{
	char *many[TOS_ARGV_MAX + 2];
	tos_spawn_opts opts;
	int status;
	int rc;
	int i;

	rc = tos_spawnv("/BIN/NOSUCH.ELF", 0, 0, 0);
	check(rc == -TOS_ENOENT, "spawnv() of a file that is not there", rc);

	rc = tos_spawnv("/SHARE/DOCS/MOTD.TXT", 0, 0, 0);
	check(rc == -TOS_ENOEXEC, "spawnv() of a text file", rc);

	opts.fd_in  = 20;
	opts.fd_out = -1;
	opts.fd_err = -1;
	opts.flags  = 0;
	rc = tos_spawnv(SELF, 0, 0, &opts);
	check(rc == -TOS_EBADF, "spawnv() handing over a closed descriptor", rc);

	/* Flags 1 and 2 are the process group and the session since v0.10
	*  (ptytest checks them); a bit beyond them is still refused, and so
	*  is asking for both at once. */
	opts.fd_in = -1;
	opts.flags = 0x80;
	opts.pgid  = 0;
	rc = tos_spawnv(SELF, 0, 0, &opts);
	check(rc == -TOS_EINVAL, "spawnv() with unknown flags", rc);

	opts.flags = TOS_SPAWN_PGROUP | TOS_SPAWN_SETSID;
	rc = tos_spawnv(SELF, 0, 0, &opts);
	check(rc == -TOS_EINVAL, "spawnv() with a group and a session", rc);
	opts.flags = 0;

	for (i = 0; i < TOS_ARGV_MAX + 1; i++) many[i] = "x";
	many[TOS_ARGV_MAX + 1] = 0;
	rc = tos_spawnv(SELF, many, 0, 0);
	check(rc == -TOS_E2BIG, "spawnv() with too many arguments", rc);

	rc = tos_spawnv((const char *)0xC0001000u, 0, 0, 0);
	check(rc == -TOS_EFAULT, "spawnv() with a kernel address", rc);

	rc = tos_waitpid(-1, &status, 0);
	check(rc == -TOS_ECHILD, "waitpid(-1) with no children", rc);

	rc = tos_waitpid(-1, &status, 0x100);
	check(rc == -TOS_EINVAL, "waitpid() with unknown options", rc);
}

static void test_time(void)
{
	tos_timespec req;
	int64_t real;
	int64_t a;
	int64_t b;
	int64_t best;
	int64_t worst_early;
	int i;

	/* The RTC, which QEMU sets from the host: some time after 2020. */
	real = now_ms(TOS_CLOCK_REALTIME);
	check(real / 1000 > 1577836800LL, "CLOCK_REALTIME is after 2020",
	      (int)(real / 1000));

	best = -1;
	worst_early = SLEEP_MS;
	for (i = 0; i < SLEEP_TRIES; i++)
	{
		req.sec  = 0;
		req.nsec = SLEEP_MS * 1000000;

		a = now_ms(TOS_CLOCK_MONOTONIC);
		tos_nanosleep(&req, 0);
		b = now_ms(TOS_CLOCK_MONOTONIC);

		if (best < 0 || b - a < best) best = b - a;
		if (b - a < worst_early) worst_early = b - a;
	}

	/* One millisecond of reading the clock either side of a tick. */
	check(worst_early >= SLEEP_MS - 1, "nanosleep() is never early",
	      (int)worst_early);
	check(best <= SLEEP_MS + SLEEP_SLACK, "nanosleep(200 ms) within 30 ms",
	      (int)best);
	printf("proctest: nanosleep(%d ms) took %d ms at best\n", SLEEP_MS,
	       (int)best);
}

int main(int argc, char **argv)
{
	int rc;

	if (argc >= 2) return child(argc, argv);

	rc = tos_getppid();
	check(rc == 0, "a program the shell started has no parent", rc);

	test_exit_code();
	test_two_children();
	test_kill();
	test_closed_by_wait();
	test_spawn_errors();
	test_time();

	if (failures != 0)
	{
		printf("proctest: %d checks failed\n", failures);
		return 1;
	}

	printf("proctest: OK\n");
	return 0;
}
