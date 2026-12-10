/* TomatOS - fputest
*  Desc: Proves that a program's FPU and SSE registers survive task switches.
*
*  The kernel saves the x87 and SSE state of a task when it leaves the
*  processor and restores it when it comes back (FXSAVE and FXRSTOR in
*  schedule(), src/kernel/tasks.c). Nothing would notice if that broke -- a
*  register that changes under a program does not fault, it is simply wrong
*  -- so this program looks.
*
*  Two copies run at once: the first starts the second (as "fputest child")
*  with posix_spawn(), and each fills every XMM register, the x87 stack, the
*  rounding mode in MXCSR and the x87 control word with values of its own,
*  sleeps -- which hands the processor to the other copy, which is doing the
*  same with different values -- and then reads everything back. Any value
*  that changed is a register that was not saved, restored, or kept apart.
*
*  A second test does ordinary arithmetic in double (which this build
*  compiles to SSE2) and long double (which stays on the x87) across sleeps,
*  and compares the result with the same computation done without sleeping.
*
*  Each copy prints "fputest: OK" or the first thing that went wrong, and the
*  first waits for the second and fails if it did.
*
*  ------------------------------------------------------------------------
*  Why the sleeps are raw system calls, and not usleep()
*  ------------------------------------------------------------------------
*  This program links newlib like every other, and newlib and libtomatos
*  are compiled with SSE2 for floating point like everything else. That is
*  the hazard this test has to be built around: if anything of the C
*  library ran between "the registers were loaded" and "the registers were
*  read back", a changed register could be the library's doing as easily as
*  the kernel's, and an unchanged one would prove nothing about the kernel
*  either.
*
*    - In the register test the load, the sleep and the read are ONE piece
*      of assembly, and the sleep is the int 0x80 itself, issued from inside
*      it. Between the last load and the first store there is no
*      instruction of this program or its library at all -- only the kernel
*      and, while it sleeps, the other copy.
*    - In the arithmetic test the sleep is tos_nanosleep() from
*      <tomatos/sys.h>, an inline int 0x80 that clobbers memory and nothing
*      else. The compiler may therefore keep d in an XMM register and x on
*      the x87 stack across it, and that is the point. usleep() would be a
*      call into the library, and the i386 calling convention makes every
*      XMM register and the whole x87 stack the caller's to save: both
*      values would be stored to memory before the call and loaded after
*      it, and the test would quietly become a test of memory.
*
*  Everything else -- printf, posix_spawn(), waitpid() -- runs before the
*  registers are loaded or after they have been read back, where it cannot
*  get in the way.
*/
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <tomatos/sys.h>

/* Where the build puts this program (USER_DISK_PROGS in the Makefile). */
#define SELF         "/BIN/FPUTEST.ELF"

#define ROUNDS       40      /* sleeps per copy                          */
#define SLEEP_MS      3      /* long enough to lose the processor        */

extern char **environ;

/* What the register test puts in and reads back. */
typedef struct
{
	unsigned int  xmm[8][4];     /* xmm0 .. xmm7                             */
	unsigned int  mxcsr;
	unsigned short fcw;
	unsigned short pad;
	double        st[3];         /* the top three of the x87 stack           */
} fpu_regs;

static fpu_regs put __attribute__((aligned(16)));
static fpu_regs got __attribute__((aligned(16)));

/* Values of this copy's own: everything depends on the seed, which is the
*  pid, so the two copies never put the same thing anywhere. */
static void fill(fpu_regs *r, unsigned int seed)
{
	int i;
	int j;

	for(i = 0; i < 8; i++)
		for(j = 0; j < 4; j++)
			r->xmm[i][j] = seed * 0x9E3779B1u + (unsigned int)(i * 4 + j) * 0x01000193u;

	/* Round toward zero (bits 13-14 = 11) instead of the default nearest,
	*  exception masks as usual. The other copy keeps the default, so a
	*  shared MXCSR shows up as a different rounding mode. */
	r->mxcsr = (seed & 1) ? 0x7F80u : 0x1F80u;

	/* x87: round down (bits 10-11 = 01) for odd seeds, nearest otherwise,
	*  double precision, all exceptions masked. */
	r->fcw = (unsigned short)((seed & 1) ? 0x067Fu : 0x027Fu);

	r->st[0] = 1.0 + seed;
	r->st[1] = 1000.0 + seed * 3;
	r->st[2] = -7.0 - seed;
}

/* Loads everything, sleeps through the kernel, stores everything. The sleep
*  is the system call itself, nanosleep() with the request in ebx and no
*  remainder in ecx, issued from inside this block -- see the header for why
*  it may not be anything else. */
static void load_sleep_store(const fpu_regs *in, fpu_regs *out, int ms)
{
	tos_timespec req;
	int ret = TOS_SYS_NANOSLEEP;
	int rem = 0;

	req.sec      = 0;
	req.nsec     = ms * 1000000;
	req.reserved = 0;

	/* Every operand is pinned to a register of its own: with the system
	*  call's registers taken, there are not enough left for the compiler
	*  to choose. ecx is an input the kernel may change, hence "+c". */
	__asm__ __volatile__ (
		"movdqa   0(%2), %%xmm0\n\t"
		"movdqa  16(%2), %%xmm1\n\t"
		"movdqa  32(%2), %%xmm2\n\t"
		"movdqa  48(%2), %%xmm3\n\t"
		"movdqa  64(%2), %%xmm4\n\t"
		"movdqa  80(%2), %%xmm5\n\t"
		"movdqa  96(%2), %%xmm6\n\t"
		"movdqa 112(%2), %%xmm7\n\t"
		"ldmxcsr 128(%2)\n\t"
		"fninit\n\t"
		"fldcw   132(%2)\n\t"
		"fldl    152(%2)\n\t"          /* st[2] -> becomes st(2) */
		"fldl    144(%2)\n\t"          /* st[1] -> st(1)          */
		"fldl    136(%2)\n\t"          /* st[0] -> st(0)          */
		"int     $0x80\n\t"            /* nanosleep(&req, 0)      */
		"movdqa  %%xmm0,   0(%3)\n\t"
		"movdqa  %%xmm1,  16(%3)\n\t"
		"movdqa  %%xmm2,  32(%3)\n\t"
		"movdqa  %%xmm3,  48(%3)\n\t"
		"movdqa  %%xmm4,  64(%3)\n\t"
		"movdqa  %%xmm5,  80(%3)\n\t"
		"movdqa  %%xmm6,  96(%3)\n\t"
		"movdqa  %%xmm7, 112(%3)\n\t"
		"stmxcsr 128(%3)\n\t"
		"fnstcw  132(%3)\n\t"
		"fstpl   136(%3)\n\t"
		"fstpl   144(%3)\n\t"
		"fstpl   152(%3)\n\t"
		"fninit\n\t"
		"ldmxcsr 128(%2)\n\t"          /* back to what this copy uses */
		: "+a" (ret), "+c" (rem)
		: "S" (in), "D" (out), "b" (&req)
		: "edx", "memory",
		  "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
		  "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");

	(void)ret;
	(void)rem;
}

/* The first difference, described, or 0 if there is none. */
static const char *compare(const fpu_regs *a, const fpu_regs *b)
{
	int i;
	int j;

	for(i = 0; i < 8; i++)
		for(j = 0; j < 4; j++)
			if(a->xmm[i][j] != b->xmm[i][j])
				return "an XMM register changed";

	if((a->mxcsr & 0xFFC0u) != (b->mxcsr & 0xFFC0u))
		return "MXCSR changed";
	if((a->fcw & 0x0F3Fu) != (b->fcw & 0x0F3Fu))
		return "the x87 control word changed";

	for(i = 0; i < 3; i++)
		if(a->st[i] != b->st[i])
			return "an x87 register changed";

	return 0;
}

/* A sleep the compiler can see through: inline, one int 0x80, and nothing
*  clobbered but memory -- see the header. always_inline, because a call
*  to it would be exactly the spill this is here to avoid. */
static __inline__ __attribute__((always_inline)) void nap(int ms)
{
	tos_timespec req;

	req.sec      = 0;
	req.nsec     = ms * 1000000;
	req.reserved = 0;
	tos_nanosleep(&req, 0);
}

/* Arithmetic in both units, with or without a sleep every few steps. The
*  values are kept in registers by the compiler as it sees fit, which is the
*  point: this is what an ordinary program does. */
static void compute(int sleeping, double *d_out, long double *x_out)
{
	volatile double d_seed = 1.0;
	double d;
	long double x;
	int i;

	d = d_seed;
	x = (long double)d_seed;

	for(i = 1; i <= ROUNDS * 4; i++)
	{
		d = d * 1.000123 + 0.5 / (double)i;
		x = x * 1.000321L + 0.25L / (long double)i;

		if(sleeping && (i & 3) == 0)
			nap(SLEEP_MS);
	}

	*d_out = d;
	*x_out = x;
}

/* Starts the second copy. Returns its pid, or 0 if it could not be started
*  -- which is said, and the test goes on alone: one copy still proves its
*  registers survive the switches to everything else that runs. */
static pid_t start_child(void)
{
	char *argv[3];
	pid_t pid;
	int r;

	argv[0] = "fputest";
	argv[1] = "child";
	argv[2] = 0;

	r = posix_spawn(&pid, SELF, 0, 0, argv, environ);
	if(r != 0)
	{
		printf("fputest: could not start a second copy (%s) -- testing alone\n",
		       strerror(r));
		return 0;
	}
	return pid;
}

/* Waits for the second copy and says whether it passed. Its own line has
*  already said why if it did not. */
static int child_passed(pid_t pid)
{
	int status;

	if(waitpid(pid, &status, 0) != pid)
	{
		printf("fputest: FAILED: waitpid() for the second copy: %s\n",
		       strerror(errno));
		return 0;
	}

	if(WIFEXITED(status) && WEXITSTATUS(status) == 0) return 1;

	if(WIFSIGNALED(status))
		printf("fputest: FAILED: the second copy died of signal %d\n",
		       WTERMSIG(status));
	else
		printf("fputest: FAILED: the second copy exited with %d\n",
		       WEXITSTATUS(status));
	return 0;
}

int main(int argc, char **argv)
{
	const char *why;
	const char *who;
	double d_ref;
	double d_run;
	long double x_ref;
	long double x_run;
	unsigned int seed;
	pid_t child_pid;
	int child;
	int i;

	child = (argc > 1 && strcmp(argv[1], "child") == 0);
	who   = child ? "child " : "";
	seed  = (unsigned int)getpid() * 2u + (child ? 1u : 0u);

	child_pid = child ? 0 : start_child();

	fill(&put, seed);

	for(i = 0; i < ROUNDS; i++)
	{
		memset(&got, 0, sizeof(got));
		load_sleep_store(&put, &got, SLEEP_MS);

		why = compare(&put, &got);
		if(why != 0)
		{
			printf("fputest: %sFAILED after %d task switches: %s\n", who, i, why);
			if(child_pid > 0) waitpid(child_pid, 0, 0);
			return 1;
		}
	}

	compute(0, &d_ref, &x_ref);
	compute(1, &d_run, &x_run);

	if(d_ref != d_run)
	{
		printf("fputest: %sFAILED: SSE2 arithmetic gave a different result across sleeps\n", who);
		if(child_pid > 0) waitpid(child_pid, 0, 0);
		return 1;
	}

	if(x_ref != x_run)
	{
		printf("fputest: %sFAILED: x87 arithmetic gave a different result across sleeps\n", who);
		if(child_pid > 0) waitpid(child_pid, 0, 0);
		return 1;
	}

	printf("fputest: OK %s(%d register round trips, %d sleeps of arithmetic)\n",
	       who, ROUNDS, ROUNDS);

	/* The first copy waits for the second, so that the shell's prompt comes
	*  back after both have spoken, and so that a second copy that failed
	*  makes the whole run fail rather than only print a line. */
	if(child_pid > 0 && !child_passed(child_pid)) return 1;

	return 0;
}
