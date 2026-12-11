/* TomatOS - fdtest: the descriptor layer of v0.8, from ring 3
*  Desc: Exercises the calls proc.c answers for every kind of descriptor --
*        write, dup, fcntl, fstat, getcwd, close -- on the console that every
*        program starts with as 0, 1 and 2, plus the clocks.
*
*  It runs before there are files, sockets or windows behind the new calls,
*  so it tests what the kernel skeleton itself promises: that a program
*  finds 0, 1 and 2 open, that a descriptor is a reference that dup() can
*  share and close() can drop, that a bad pointer is TOS_EFAULT and not a
*  crash, and that a number without a handler is TOS_ENOSYS.
*
*  Uses newlib for printf and the string functions, and talks to the
*  kernel through tomatos/sys.h directly rather than through the C
*  library's open() and write(), so every result is the raw -TOS_Exxx, with
*  no errno in between, and can be compared exactly. Prints "fdtest: OK" at
*  the end, which is what the smoke test looks for, or "fdtest: FAIL ..."
*  and exits with 1 at the first check that does not hold.
*
*  printf goes to the same console as the raw writes below, through stdout,
*  which is line buffered there: every line printed here ends in a newline,
*  so each is out before the next raw write and the two never interleave.
*
*  Lives on the disk only (USER_DISK_PROGS in mk/core.mk), never in the
*  boot modules.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

/* An address in the kernel's half: never a user address, on any machine. */
#define KERNEL_ADDR  0xC0001000u

static int failures;

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("fdtest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static int say(int fd, const char *text)
{
	return tos_write(fd, text, (uint32_t)strlen(text));
}

static void test_console(void)
{
	tos_stat st;
	int64_t off;
	int rc;

	rc = say(1, "fdtest: write(1) reaches the console\n");
	check(rc == 37, "write(1) returns the length", rc);

	rc = say(2, "fdtest: write(2) too\n");
	check(rc == 21, "write(2) returns the length", rc);

	rc = tos_fstat(1, &st);
	check(rc == 0, "fstat(1)", rc);
	check((st.mode & TOS_S_IFMT) == TOS_S_IFCHR,
	      "fstat(1) is a character device", (int)st.mode);

	off = 0;
	rc = tos_lseek(1, &off, TOS_SEEK_SET);
	check(rc == -TOS_ESPIPE, "lseek on the console is ESPIPE", rc);

	rc = tos_lseek(1, (int64_t *)KERNEL_ADDR, TOS_SEEK_SET);
	check(rc == -TOS_EFAULT, "lseek with a kernel address", rc);

	rc = tos_write(1, "", 0);
	check(rc == 0, "a write of nothing is 0", rc);
}

static void test_bad_arguments(void)
{
	int rc;

	rc = tos_write(31, "x", 1);
	check(rc == -TOS_EBADF, "write to a closed descriptor", rc);

	rc = tos_write(99, "x", 1);
	check(rc == -TOS_EBADF, "write to descriptor 99", rc);

	rc = tos_close(-1);
	check(rc == -TOS_EBADF, "close(-1)", rc);

	rc = tos_write(1, (const void *)KERNEL_ADDR, 4);
	check(rc == -TOS_EFAULT, "write from a kernel address", rc);

	rc = tos_getcwd((char *)KERNEL_ADDR, 64);
	check(rc == -TOS_EFAULT, "getcwd into a kernel address", rc);

	rc = tos_syscall0(127);
	check(rc == -TOS_ENOSYS, "call 127 has no handler", rc);

	/* pipe() was a reserved number until v0.10; now it is a call, and it
	*  checks where it writes like any other (ptytest has the rest). */
	rc = tos_pipe((int32_t *)KERNEL_ADDR, 0);
	check(rc == -TOS_EFAULT, "pipe into a kernel address", rc);
}

static void test_dup(void)
{
	int fd;
	int rc;
	int i;
	int n;

	fd = tos_dup(1, -1, 0);
	check(fd == 3, "dup(1) takes the lowest free number", fd);
	if (fd >= 0)
	{
		rc = say(fd, "fdtest: through a dup\n");
		check(rc == 22, "write through the dup", rc);

		rc = tos_close(fd);
		check(rc == 0, "close the dup", rc);

		rc = tos_close(fd);
		check(rc == -TOS_EBADF, "close it a second time", rc);
	}

	/* The console still works after a dup of it was closed: the close
	*  dropped one reference, not the console. */
	rc = say(1, "fdtest: 1 still open\n");
	check(rc == 21, "write(1) after closing a dup", rc);

	fd = tos_dup(1, 10, TOS_FD_CLOEXEC);
	check(fd == 10, "dup2(1, 10)", fd);
	rc = tos_fcntl(10, TOS_F_GETFD, 0);
	check(rc == TOS_FD_CLOEXEC, "dup3 sets close-on-exec", rc);
	rc = tos_fcntl(10, TOS_F_SETFD, 0);
	check(rc == 0, "F_SETFD", rc);
	rc = tos_fcntl(10, TOS_F_GETFD, 0);
	check(rc == 0, "F_SETFD cleared it", rc);
	tos_close(10);

	fd = tos_fcntl(1, TOS_F_DUPFD, 5);
	check(fd == 5, "F_DUPFD from 5", fd);
	if (fd >= 0) tos_close(fd);

	rc = tos_dup(1, TOS_OPEN_MAX, 0);
	check(rc == -TOS_EBADF, "dup2 past the table", rc);

	/* Fill the table: 3 are open, so 29 more fit, and the 30th does not. */
	n = 0;
	for (i = 0; i < TOS_OPEN_MAX + 4; i++)
	{
		rc = tos_dup(1, -1, 0);
		if (rc < 0) break;
		n++;
	}
	check(n == TOS_OPEN_MAX - 3, "the table holds 32", n);
	check(rc == -TOS_EMFILE, "a full table is EMFILE", rc);
	for (i = 3; i < TOS_OPEN_MAX; i++)
		tos_close(i);

	fd = tos_dup(1, -1, 0);
	check(fd == 3, "the table is empty again", fd);
	if (fd >= 0) tos_close(fd);
}

static void test_flags(void)
{
	int rc;

	rc = tos_fcntl(1, TOS_F_GETFL, 0);
	check((rc & TOS_O_ACCMODE) == TOS_O_RDWR, "the console is O_RDWR", rc);

	rc = tos_fcntl(1, TOS_F_SETFL, TOS_O_NONBLOCK | TOS_O_WRONLY);
	check(rc == 0, "F_SETFL", rc);
	rc = tos_fcntl(1, TOS_F_GETFL, 0);
	check((rc & TOS_O_NONBLOCK) != 0, "F_SETFL set O_NONBLOCK", rc);
	check((rc & TOS_O_ACCMODE) == TOS_O_RDWR,
	      "F_SETFL leaves the access mode", rc);

	/* 0 and 1 are one open console: the flag shows on both. A key typed
	*  just now would be taken here, so either answer is accepted -- the
	*  point is that the read does not wait. */
	{
		char c;
		rc = tos_read(0, &c, 1);
		check(rc == -TOS_EAGAIN || rc == 1,
		      "a non-blocking read does not wait", rc);
	}

	rc = tos_fcntl(1, TOS_F_SETFL, 0);
	check(rc == 0, "F_SETFL back", rc);
	rc = tos_fcntl(0, TOS_F_GETFL, 0);
	check((rc & TOS_O_NONBLOCK) == 0, "O_NONBLOCK cleared", rc);
}

static void test_cwd(void)
{
	char buf[64];
	int rc;

	rc = tos_getcwd(buf, sizeof(buf));
	check(rc == 1 && buf[0] == '/' && buf[1] == '\0',
	      "the working directory starts at /", rc);

	rc = tos_getcwd(buf, 1);
	check(rc == -TOS_ERANGE, "getcwd into one byte", rc);
}

static void test_time(void)
{
	tos_timespec a;
	tos_timespec b;
	tos_timespec req;
	int64_t ms;
	int rc;

	rc = tos_clock_gettime(TOS_CLOCK_REALTIME, &a);
	check(rc == 0, "CLOCK_REALTIME", rc);
	/* 2023-11-14, well before this was written: an RTC that holds a date
	*  at all holds a later one. */
	check(a.sec > 1700000000, "the real time is after 2023", (int)a.sec);

	rc = tos_clock_gettime(TOS_CLOCK_MONOTONIC, &a);
	check(rc == 0, "CLOCK_MONOTONIC", rc);

	req.sec = 0;
	req.nsec = 50 * 1000 * 1000;
	req.reserved = 0;
	rc = tos_nanosleep(&req, 0);
	check(rc == 0, "nanosleep", rc);

	rc = tos_clock_gettime(TOS_CLOCK_MONOTONIC, &b);
	ms = (b.sec - a.sec) * 1000 + (b.nsec - a.nsec) / 1000000;
	check(ms >= 50 && ms < 1000, "nanosleep(50 ms) takes 50 ms", (int)ms);

	rc = tos_clock_gettime(99, &a);
	check(rc == -TOS_EINVAL, "an unknown clock", rc);

	req.nsec = 1000000000;
	rc = tos_nanosleep(&req, 0);
	check(rc == -TOS_EINVAL, "nanosleep with nsec out of range", rc);
}

int main(int argc, char **argv)
{
	int rc;

	(void)argc;
	(void)argv;

	test_console();
	test_bad_arguments();
	test_dup();
	test_flags();
	test_cwd();
	test_time();

	rc = tos_getppid();
	check(rc == 0, "a program the shell started has no parent", rc);

	if (failures != 0)
	{
		printf("fdtest: %d checks failed\n", failures);
		return 1;
	}

	printf("fdtest: OK\n");
	return 0;
}
