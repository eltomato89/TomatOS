/* TomatOS - nltest
*  Desc: Proves that a program built against newlib starts, computes, prints
*        and exits the way a C program anywhere else does.
*
*  The newlib flavour (mk/newlib.mk) puts a whole C library between a
*  program and the kernel -- crt0, newlib, libtomatos.a -- and each layer has
*  ways to be wrong that compile and link without a word: a printf without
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
*  The file tests need open(), which the kernel does not offer yet; while
*  it answers ENOSYS they report themselves skipped, and they run once it
*  does.
*/
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
	*  GCC knows it is absurd, which is the point. */
	{
		volatile size_t absurd = 0xC0000000u;
		void *huge;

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

/* fopen, fprintf, fseek, fgets and a directory listing. Skipped, and said
*  so, while the kernel has no open(): that is the one failure this test
*  expects, and anything else is a real one. */
static void test_files(void)
{
	static const char *name = "/NLTEST.TXT";
	FILE *f;
	DIR *d;
	char line[64];
	int found = 0;

	f = fopen(name, "w+");
	if(f == 0 && errno == ENOSYS)
	{
		printf("nltest: files skipped (open: %s)\n", strerror(errno));
		return;
	}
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

	d = opendir("/");
	if(d == 0)
	{
		fail("opendir /", strerror(errno));
	}
	else
	{
		struct dirent *e;

		while((e = readdir(d)) != 0)
			if(strcasecmp(e->d_name, "NLTEST.TXT") == 0) found = 1;
		closedir(d);
		EXPECT(found);
	}

	EXPECT(remove(name) == 0);
	EXPECT(fopen(name, "r") == 0 && errno == ENOENT);
	printf("nltest: files OK\n");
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
	test_files();

	return failures ? 1 : 0;
}
