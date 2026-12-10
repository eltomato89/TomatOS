/* TomatOS - nltest
*  Desc: Proves that a program built against newlib starts, computes, prints
*        and exits the way a C program anywhere else does.
*
*  Every program has a whole C library between it and the kernel -- crt0,
*  newlib, libtomatos.a (mk/newlib.mk) -- and each layer has ways to be
*  wrong that compile and link without a word: a printf without
*  floating point support prints "%f" literally, a malloc on a misaligned
*  break faults on the first SSE store, a localtime() without its TZ rule is
*  an hour out, a missing .init_array KEEP drops every constructor, and an
*  exit() that skips the atexit handlers loses the last unflushed line.
*  This program touches each of those on purpose and says which one broke.
*
*  It prints "nltest: pi=3.141593" early -- the first thing that needs the
*  maths library, the float formatter and stdout all at once -- and
*  "nltest: OK" last, from an atexit handler, so the line that says
*  everything passed is also the proof that exit() runs the handlers in the
*  right order and flushes stdio afterwards. tools/smoke_steps/libc.py waits
*  for both.
*
*  Some tests need kernel calls that are part of v0.8 but may not be
*  written yet -- open() and stat(), poll(), spawnv(). While one answers
*  ENOSYS its test says "skipped" and why, and passes; once the call is
*  there, the test runs. Any other error is a failure.
*/
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netdb.h>
#include <poll.h>
#include <setjmp.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;

static void fail(const char *what, const char *got)
{
	printf("nltest: FAIL %s (got \"%s\")\n", what, got);
	failures++;
}

/* Formats with snprintf and compares: the formatter is the part of a C
*  library with the most configuration switches (newlib's io-long-long,
*  io-c99-formats, floating point), and every switch is a way for one
*  conversion to come out as nothing. */
#define EXPECT_FMT(want, ...)                                       \
	do {                                                        \
		char buf_[128];                                     \
		snprintf(buf_, sizeof buf_, __VA_ARGS__);           \
		if(strcmp(buf_, (want)) != 0) fail(#__VA_ARGS__, buf_); \
	} while(0)

#define EXPECT(cond)                                                \
	do {                                                        \
		if(!(cond)) fail(#cond, "false");                   \
	} while(0)

/* For the calls that may not be in the kernel yet: true, and a line saying
*  so, if the last call failed with ENOSYS. */
static int skipped(const char *what)
{
	if(errno != ENOSYS) return 0;
	printf("nltest: %s skipped (%s)\n", what, strerror(errno));
	return 1;
}

/* ------------------------------------------------------------------ */
/* Constructors, destructors and atexit                                */
/* ------------------------------------------------------------------ */

/* Set by a constructor, i.e. by crt0's __libc_init_array() walking
*  .init_array before main(). If user.ld lost the KEEP or the bracketing
*  symbols, this stays 0. */
static int constructed;

__attribute__((constructor))
static void nltest_constructor(void)
{
	constructed = 1;
}

/* atexit() handlers run in reverse order of registration. Each appends its
*  letter; the one registered first runs last, sees all three, and is the
*  one that prints the verdict. */
static char exit_order[8];

static void at_exit_append(char c)
{
	size_t n = strlen(exit_order);
	if(n + 1 < sizeof exit_order) exit_order[n] = c;
}

static void at_exit_c(void) { at_exit_append('c'); }
static void at_exit_b(void) { at_exit_append('b'); }

static void at_exit_verdict(void)
{
	at_exit_append('a');
	if(strcmp(exit_order, "cba") != 0) fail("atexit order", exit_order);

	/* No newline at the end of the last line would be lost if exit() did
	*  not flush stdout after the handlers; this one has one, but stdout is
	*  line buffered only because isatty(1) said so, and that is checked
	*  too, below. */
	if(failures == 0) printf("nltest: OK\n");
	else              printf("nltest: FAILED (%d)\n", failures);
}

/* ------------------------------------------------------------------ */
/* The tests                                                           */
/* ------------------------------------------------------------------ */

static void test_printf(void)
{
	/* The pi line is printed with printf itself, not snprintf: it is the
	*  one the smoke test reads, so it proves the whole path to the
	*  console. atan() comes from libm and is not constant-folded, because
	*  the argument is volatile. */
	volatile double one = 1.0;
	double pi = 4.0 * atan(one);

	printf("nltest: pi=%f\n", pi);

	EXPECT_FMT("3.141593", "%f", pi);
	EXPECT_FMT("-9223372036854775807", "%lld", -9223372036854775807LL);
	EXPECT_FMT("18446744073709551615", "%llu", 18446744073709551615ULL);
	EXPECT_FMT("4294967295", "%zu", (size_t)UINT32_MAX);
	EXPECT_FMT("-56", "%hhd", (signed char)200);
	EXPECT_FMT("200", "%hhu", (unsigned char)200);
	EXPECT_FMT("-3", "%td", (ptrdiff_t)-3);
	EXPECT_FMT("12345678901", "%jd", (intmax_t)12345678901LL);
	EXPECT_FMT("1.5e+300", "%g", 1.5e300);
	EXPECT_FMT("0x1.8p+1", "%a", 3.0);
	EXPECT_FMT("  -0042|", "%7.4d|", -42);
	EXPECT_FMT("ff 0XFF 0377", "%x %#X %#o", 255u, 255u, 255u);
	EXPECT_FMT("abc  |", "%-5s|", "abc");

	/* snprintf answers the length it WOULD have written, and truncates
	*  with a terminator. The text is behind a volatile pointer so that GCC
	*  does not see the truncation coming and warn about the very thing
	*  being tested. */
	{
		const char *volatile text = "truncated";
		char small[6];
		int n = snprintf(small, sizeof small, "%s", text);

		EXPECT(n == 9);
		EXPECT(strcmp(small, "trunc") == 0);
	}
}

static void test_numbers(void)
{
	char *end;

	EXPECT(strtod("2.5e3", &end) == 2500.0 && *end == '\0');
	EXPECT(strtod("0x1.8p1", 0) == 3.0);
	EXPECT(strtod("-inf", 0) == -INFINITY);
	EXPECT(isnan(strtod("nan", 0)));
	EXPECT(strtol("-0x7fffffff", 0, 16) == -0x7fffffffL);
	EXPECT(strtoull("18446744073709551615", 0, 10) == 18446744073709551615ULL);
	EXPECT(atoi("  42abc") == 42);

	/* The maths library, through the SSE2 path and the x87 one. */
	EXPECT(fabs(sqrt(2.0) * sqrt(2.0) - 2.0) < 1e-15);
	EXPECT(fabs(exp(log(10.0)) - 10.0) < 1e-12);
	EXPECT(fabs(sin(M_PI / 6) - 0.5) < 1e-15);
	EXPECT(fabsl(sqrtl(2.0L) * sqrtl(2.0L) - 2.0L) < 1e-18L);
}

static int compare_ints(const void *a, const void *b)
{
	int x = *(const int *)a;
	int y = *(const int *)b;

	return (x > y) - (x < y);
}

static void test_qsort(void)
{
	int v[64];
	unsigned seed = 12345;
	int i, sorted = 1;

	for(i = 0; i < 64; i++)
	{
		seed = seed * 1103515245u + 12345u;
		v[i] = (int)(seed >> 8) - (1 << 22);
	}
	qsort(v, 64, sizeof v[0], compare_ints);
	for(i = 1; i < 64; i++)
		if(v[i - 1] > v[i]) sorted = 0;
	EXPECT(sorted);

	{
		int key = v[17];
		int *hit = bsearch(&key, v, 64, sizeof v[0], compare_ints);

		EXPECT(hit != 0 && *hit == key);
	}
}

/* A few thousand allocations of random sizes, a third of them freed again
*  at random, every block filled with a pattern of its own and checked
*  before it is freed. A heap that hands out overlapping blocks shows up as
*  a pattern overwritten; one whose break handling is off shows up as a
*  fault. Every pointer must be 16-byte aligned -- newlib is built with
*  MALLOC_ALIGNMENT=16 for the SSE2 code in these programs. */
#define STRESS_SLOTS  256
#define STRESS_ROUNDS 4000

static void test_malloc(void)
{
	static unsigned char *slot[STRESS_SLOTS];
	static size_t size[STRESS_SLOTS];
	unsigned seed = 2026;
	int round, i, misaligned = 0, corrupt = 0, refused = 0;

	for(round = 0; round < STRESS_ROUNDS; round++)
	{
		size_t n;

		seed = seed * 1664525u + 1013904223u;
		i = (int)((seed >> 16) % STRESS_SLOTS);

		if(slot[i] != 0)
		{
			size_t k;

			for(k = 0; k < size[i]; k++)
				if(slot[i][k] != (unsigned char)(i + k)) corrupt++;
			free(slot[i]);
			slot[i] = 0;
			continue;
		}

		/* Mostly small, sometimes a page or several. */
		n = (seed & 0x700) == 0x700 ? (seed >> 8) % 40000 : (seed >> 8) % 300;
		slot[i] = malloc(n);
		if(slot[i] == 0)
		{
			refused++;
			continue;
		}
		if(((uintptr_t)slot[i] & 15) != 0) misaligned++;
		size[i] = n;
		{
			size_t k;

			for(k = 0; k < n; k++) slot[i][k] = (unsigned char)(i + k);
		}
	}

	for(i = 0; i < STRESS_SLOTS; i++) free(slot[i]);

	EXPECT(misaligned == 0);
	EXPECT(corrupt == 0);
	EXPECT(refused == 0);

	/* realloc keeps the contents while it moves them. */
	{
		char *p = malloc(16);
		int ok;

		strcpy(p, "realloc keeps");
		p = realloc(p, 100000);
		ok = p != 0 && strcmp(p, "realloc keeps") == 0;
		EXPECT(ok);
		free(p);
	}

	/* More than the address space below the framebuffer window: the
	*  kernel refuses the break, sbrk() reports ENOMEM, malloc() 0. The
	*  size is volatile for the same reason as the snprintf text above --
	*  GCC knows it is absurd, which is the point. The pointer is volatile
	*  too: a malloc() whose result is only compared with 0 and freed may
	*  be removed altogether, and GCC 15 does that and calls it non-null. */
	{
		volatile size_t absurd = 0xC0000000u;
		void *volatile huge;

		errno = 0;
		huge = malloc(absurd);
		EXPECT(huge == 0 && errno == ENOMEM);
		free(huge);
	}
}

static void test_time(void)
{
	/* Two fixed instants, one in winter and one in summer, through
	*  localtime() with the TZ crt0 provides when the shell passes no
	*  environment. 1700000000 is 2023-11-14 22:13:20 UTC; 1688000000 is
	*  2023-06-29 00:53:20 UTC. */
	time_t winter = 1700000000;
	time_t summer = 1688000000;
	struct tm tm;
	char buf[64];
	const char *tz = getenv("TZ");
	time_t now;

	EXPECT(tz != 0 && strcmp(tz, "CET-1CEST,M3.5.0,M10.5.0/3") == 0);

	localtime_r(&winter, &tm);
	strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %Z", &tm);
	if(strcmp(buf, "2023-11-14 23:13:20 CET") != 0) fail("localtime, winter", buf);

	localtime_r(&summer, &tm);
	strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %Z", &tm);
	if(strcmp(buf, "2023-06-29 02:53:20 CEST") != 0) fail("localtime, summer", buf);

	/* mktime() goes the other way, from the local fields. */
	EXPECT(mktime(&tm) == summer);

	/* The kernel's clock, through gettimeofday(): the RTC QEMU and any
	*  real machine of this century provides is later than 2020. */
	now = time(0);
	EXPECT(now > 1577836800);
	localtime_r(&now, &tm);
	strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S %Z", &tm);
	printf("nltest: now %s\n", buf);
}

static void test_strings(void)
{
	char buf[32];

	EXPECT(strcmp(strerror(ENOENT), "No such file or directory") == 0);
	EXPECT(strcmp(strerror(ENOSYS), "Function not implemented") == 0);
	EXPECT(strlen("hello") == 5);
	EXPECT(memcmp(memset(buf, 'x', 4), "xxxx", 4) == 0);
	EXPECT(strstr("a needle in a haystack", "needle") != 0);
	EXPECT(strcasecmp("TomatOS", "tomatos") == 0);
	{
		char *dup = strdup("copied");
		int ok = dup != 0 && strcmp(dup, "copied") == 0;

		EXPECT(ok);
		free(dup);
	}
	{
		char text[] = "a,b,,c";
		char *save, *tok;
		int count = 0;

		for(tok = strtok_r(text, ",", &save); tok; tok = strtok_r(0, ",", &save))
			count++;
		EXPECT(count == 3);
	}
}

static jmp_buf jump;

static void jump_back(int value)
{
	longjmp(jump, value);
}

static void test_misc(void)
{
	volatile int passes = 0;
	unsigned char a[16], b[16];

	if(setjmp(jump) < 3)
	{
		passes++;
		jump_back(passes);
	}
	EXPECT(passes == 3);

	EXPECT(constructed == 1);
	EXPECT(isatty(1) == 1);
	EXPECT(getpid() > 0);

	/* Two draws from the kernel's generator are not the same 16 bytes. */
	EXPECT(getentropy(a, sizeof a) == 0 && getentropy(b, sizeof b) == 0);
	EXPECT(memcmp(a, b, sizeof a) != 0);
	EXPECT(getentropy(a, 257) == -1 && errno == EIO);
}

/* fopen, fprintf, fseek, fgets, stat, a directory listing, mkdir and
*  rmdir, realpath. */
static void test_files(void)
{
	static const char *name = "/NLTEST.TXT";
	FILE *f;
	DIR *d;
	char line[64];
	char *path;
	struct stat st;
	int found = 0;

	f = fopen(name, "w+");
	if(f == 0 && skipped("files")) return;
	if(f == 0)
	{
		fail("fopen", strerror(errno));
		return;
	}

	fprintf(f, "first line\nsecond %d\n", 2);
	EXPECT(fseek(f, 0, SEEK_SET) == 0);
	EXPECT(fgets(line, sizeof line, f) != 0 && strcmp(line, "first line\n") == 0);
	EXPECT(fgets(line, sizeof line, f) != 0 && strcmp(line, "second 2\n") == 0);
	EXPECT(fgets(line, sizeof line, f) == 0 && feof(f));
	EXPECT(fseek(f, 0, SEEK_END) == 0 && ftell(f) == 20);
	EXPECT(fclose(f) == 0);

	EXPECT(stat(name, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 20);
	EXPECT(access(name, R_OK | W_OK) == 0);

	path = realpath("//./NLTEST.TXT", 0);
	EXPECT(path != 0 && strcasecmp(path, name) == 0);
	free(path);

	d = opendir("/");
	if(d == 0)
	{
		fail("opendir /", strerror(errno));
	}
	else
	{
		struct dirent *e;

		errno = 0;
		while((e = readdir(d)) != 0)
			if(strcasecmp(e->d_name, "NLTEST.TXT") == 0) found = 1;
		EXPECT(errno == 0);
		closedir(d);
		EXPECT(found);
	}

	EXPECT(remove(name) == 0);
	EXPECT(fopen(name, "r") == 0 && errno == ENOENT);
	EXPECT(stat(name, &st) == -1 && errno == ENOENT);

	EXPECT(mkdir("/NLTDIR", 0755) == 0);
	EXPECT(stat("/NLTDIR", &st) == 0 && S_ISDIR(st.st_mode));
	EXPECT(rmdir("/NLTDIR") == 0);
	printf("nltest: files OK\n");
}

/* The POSIX calls libtomatos adds to newlib: the clocks, descriptors, the
*  working directory, the system. */
static void test_posix(void)
{
	struct timespec a, b, res;
	struct utsname u;
	char cwd[PATH_MAX];
	const char text[] = "dup\n";
	char data[] = "one\ntwo\n";
	char *buf = 0;
	size_t size = 0;
	FILE *mem;
	int fd;

	/* Monotonic: never backwards, and a 20 ms sleep is at least 20 ms on
	*  it -- the clock and nanosleep() checking each other. */
	EXPECT(clock_gettime(CLOCK_MONOTONIC, &a) == 0);
	EXPECT(usleep(20000) == 0);
	EXPECT(clock_gettime(CLOCK_MONOTONIC, &b) == 0);
	EXPECT((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000 >= 20);
	EXPECT(clock_getres(CLOCK_REALTIME, &res) == 0 && res.tv_sec == 0 && res.tv_nsec > 0);
	EXPECT(clock_gettime(CLOCK_REALTIME, &a) == 0 && a.tv_sec > 1577836800);
	EXPECT(clock_gettime(99, &a) == -1 && errno == EINVAL);

	/* Descriptors: a dup writes where 1 writes, dup2 lands where it is
	*  told, close-on-exec sticks, the console cannot seek. */
	fd = dup(1);
	EXPECT(fd > 2);
	EXPECT(write(fd, text, 0) == 0);
	EXPECT(close(fd) == 0);
	EXPECT(close(fd) == -1 && errno == EBADF);
	EXPECT(dup2(1, 20) == 20);
	EXPECT(fcntl(20, F_SETFD, FD_CLOEXEC) == 0 && fcntl(20, F_GETFD) == FD_CLOEXEC);
	EXPECT(close(20) == 0);
	EXPECT(lseek(1, 0, SEEK_CUR) == -1 && errno == ESPIPE);
	EXPECT(write(31, text, 1) == -1 && errno == EBADF);
	EXPECT(isatty(31) == 0 && errno == EBADF);

	EXPECT(getcwd(cwd, sizeof cwd) == cwd && cwd[0] == '/');
	EXPECT(getcwd(cwd, 1) == 0 && errno == ERANGE);

	EXPECT(uname(&u) == 0 && strcmp(u.sysname, "TomatOS") == 0 && u.release[0] != 0);
	EXPECT(sysconf(_SC_PAGESIZE) == 4096 && sysconf(_SC_OPEN_MAX) >= 32);
	EXPECT(getuid() == 0 && getppid() >= 0);

	/* getline(), declared by the overlay, on a memory stream. */
	mem = fmemopen(data, sizeof data - 1, "r");
	EXPECT(mem != 0);
	if(mem != 0)
	{
		EXPECT(getline(&buf, &size, mem) == 4 && strcmp(buf, "one\n") == 0);
		EXPECT(getline(&buf, &size, mem) == 4 && strcmp(buf, "two\n") == 0);
		EXPECT(getline(&buf, &size, mem) == -1);
		fclose(mem);
		free(buf);
	}
}

/* Addresses as text and getaddrinfo() on numbers need no network; poll()
*  and select() need the kernel's poll(). */
static void test_net(void)
{
	struct in_addr in;
	struct addrinfo hints, *ai = 0;
	char text[INET_ADDRSTRLEN];
	struct pollfd p;
	struct timeval tv = { 0, 0 };
	fd_set wr;
	int r;

	EXPECT(inet_pton(AF_INET, "10.0.2.15", &in) == 1 && in.s_addr == htonl(0x0a00020f));
	EXPECT(inet_pton(AF_INET, "10.0.2.256", &in) == 0);
	EXPECT(inet_pton(AF_INET, "010.0.2.1", &in) == 0);
	EXPECT(inet_aton("0x7f.1", &in) == 1 && in.s_addr == htonl(0x7f000001));
	EXPECT(inet_addr("bogus") == INADDR_NONE);
	in.s_addr = htonl(0xc0a80001);
	EXPECT(inet_ntop(AF_INET, &in, text, sizeof text) == text &&
	       strcmp(text, "192.168.0.1") == 0);
	EXPECT(strcmp(inet_ntoa(in), "192.168.0.1") == 0);

	memset(&hints, 0, sizeof hints);
	hints.ai_family = AF_INET;
	hints.ai_flags  = AI_NUMERICHOST;
	r = getaddrinfo("93.184.216.34", "https", &hints, &ai);
	EXPECT(r == 0 && ai != 0);
	if(r == 0 && ai != 0)
	{
		const struct sockaddr_in *sin = (const struct sockaddr_in *)ai->ai_addr;

		EXPECT(ai->ai_socktype == SOCK_STREAM && ai->ai_protocol == IPPROTO_TCP);
		EXPECT(sin->sin_family == AF_INET && sin->sin_port == htons(443));
		EXPECT(sin->sin_addr.s_addr == htonl(0x5db8d822));
		freeaddrinfo(ai);
	}
	EXPECT(getaddrinfo("example.com", "80", &hints, &ai) == EAI_NONAME);
	EXPECT(getaddrinfo("1.2.3.4", "nonsense", 0, &ai) == EAI_SERVICE);
	EXPECT(strcmp(gai_strerror(EAI_NONAME), "Name or service not known") == 0);

	/* The console is always writable. */
	p.fd = 1;
	p.events = POLLOUT;
	p.revents = 0;
	r = poll(&p, 1, 0);
	if(r < 0 && skipped("poll")) return;
	EXPECT(r == 1 && (p.revents & POLLOUT));

	FD_ZERO(&wr);
	FD_SET(1, &wr);
	EXPECT(select(2, 0, &wr, 0, &tv) == 1 && FD_ISSET(1, &wr));
}

/* Starts the hello module through PATH search and waits for it. hello
*  always ends with exit(42) (HELLO_EXIT_STATUS in user/hello), so that a
*  status that made it through is told apart from a zero nobody set. */
#define HELLO_STATUS  42

static void test_spawn(void)
{
	char *argv[] = { "hello", 0 };
	pid_t pid;
	int r, status = -1;

	r = posix_spawnp(&pid, "hello", 0, 0, argv, environ);
	if(r != 0)
	{
		errno = r;
		if(skipped("spawn")) return;
		fail("posix_spawnp hello", strerror(r));
		return;
	}
	EXPECT(waitpid(pid, &status, 0) == pid);
	EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == HELLO_STATUS);
}

int main(void)
{
	atexit(at_exit_verdict);
	atexit(at_exit_b);
	atexit(at_exit_c);

	test_printf();
	test_numbers();
	test_qsort();
	test_malloc();
	test_time();
	test_strings();
	test_misc();
	test_posix();
	test_net();
	test_files();
	test_spawn();

	return failures ? 1 : 0;
}
