/* TomatOS - fputest
*  Desc: Proves that a program's FPU and SSE registers survive task switches.
*
*  The kernel saves the x87 and SSE state of a task when it leaves the
*  processor and restores it when it comes back (FXSAVE and FXRSTOR in
*  schedule(), src/kernel/tasks.c). Nothing would notice if that broke -- a
*  register that changes under a program does not fault, it is simply wrong
*  -- so this program looks.
*
*  Two copies run at once: the first starts the second (as "fputest child"),
*  and each fills every XMM register, the x87 stack, the rounding mode in
*  MXCSR and the x87 control word with values of its own, sleeps -- which
*  hands the processor to the other copy, which is doing the same with
*  different values -- and then reads everything back. Any value that
*  changed is a register that was not saved, restored, or kept apart. The
*  load, the sleep and the read are ONE piece of assembly, so the compiler
*  cannot keep anything of its own in those registers in between.
*
*  A second test does ordinary arithmetic in double (which this build
*  compiles to SSE2) and long double (which stays on the x87) across sleeps,
*  and compares the result with the same computation done without sleeping.
*
*  Each copy prints "fputest: OK" or the first thing that went wrong.
*/
#include "lib.h"

#define ROUNDS       40      /* sleeps per copy                          */
#define SLEEP_MS      3      /* long enough to lose the processor        */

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
*  is the system call itself, issued from inside this block. */
static void load_sleep_store(const fpu_regs *in, fpu_regs *out, int ms)
{
	int ret = SYS_SLEEP;

	/* Every operand is pinned to a register of its own: with the frame
	*  pointer kept and the system call's registers taken, there are not
	*  enough left for the compiler to choose. */
	__asm__ __volatile__ (
		"movdqa   0(%1), %%xmm0\n\t"
		"movdqa  16(%1), %%xmm1\n\t"
		"movdqa  32(%1), %%xmm2\n\t"
		"movdqa  48(%1), %%xmm3\n\t"
		"movdqa  64(%1), %%xmm4\n\t"
		"movdqa  80(%1), %%xmm5\n\t"
		"movdqa  96(%1), %%xmm6\n\t"
		"movdqa 112(%1), %%xmm7\n\t"
		"ldmxcsr 128(%1)\n\t"
		"fninit\n\t"
		"fldcw   132(%1)\n\t"
		"fldl    152(%1)\n\t"          /* st[2] -> becomes st(2) */
		"fldl    144(%1)\n\t"          /* st[1] -> st(1)          */
		"fldl    136(%1)\n\t"          /* st[0] -> st(0)          */
		"int     $0x80\n\t"               /* SYS_SLEEP, ms in ebx    */
		"movdqa  %%xmm0,   0(%2)\n\t"
		"movdqa  %%xmm1,  16(%2)\n\t"
		"movdqa  %%xmm2,  32(%2)\n\t"
		"movdqa  %%xmm3,  48(%2)\n\t"
		"movdqa  %%xmm4,  64(%2)\n\t"
		"movdqa  %%xmm5,  80(%2)\n\t"
		"movdqa  %%xmm6,  96(%2)\n\t"
		"movdqa  %%xmm7, 112(%2)\n\t"
		"stmxcsr 128(%2)\n\t"
		"fnstcw  132(%2)\n\t"
		"fstpl   136(%2)\n\t"
		"fstpl   144(%2)\n\t"
		"fstpl   152(%2)\n\t"
		"fninit\n\t"
		"ldmxcsr 128(%1)\n\t"          /* back to what this copy uses */
		: "+a" (ret)
		: "S" (in), "D" (out), "b" (ms)
		: "ecx", "edx", "memory",
		  "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
		  "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");

	(void)ret;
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
			sys_sleep(SLEEP_MS);
	}

	*d_out = d;
	*x_out = x;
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
	int child;
	int pid;
	int i;

	child = (argc > 1 && strcmp(argv[1], "child") == 0);
	who   = child ? "child " : "";
	seed  = (unsigned int)sys_getpid() * 2u + (child ? 1u : 0u);

	if(!child)
	{
		pid = sys_spawn("/BIN/FPUTEST.ELF", "child", 5);
		if(pid < 0)
			printf("fputest: could not start a second copy (%d) -- testing alone\n", pid);
	}

	fill(&put, seed);

	for(i = 0; i < ROUNDS; i++)
	{
		memset(&got, 0, sizeof(got));
		load_sleep_store(&put, &got, SLEEP_MS);

		why = compare(&put, &got);
		if(why != 0)
		{
			printf("fputest: %sFAILED after %d task switches: %s\n", who, i, why);
			return 1;
		}
	}

	compute(0, &d_ref, &x_ref);
	compute(1, &d_run, &x_run);

	if(d_ref != d_run)
	{
		printf("fputest: %sFAILED: SSE2 arithmetic gave a different result across sleeps\n", who);
		return 1;
	}

	if(x_ref != x_run)
	{
		printf("fputest: %sFAILED: x87 arithmetic gave a different result across sleeps\n", who);
		return 1;
	}

	printf("fputest: OK %s(%d register round trips, %d sleeps of arithmetic)\n",
	       who, ROUNDS, ROUNDS);

	/* The first copy waits a little, so the second has finished printing
	*  when the shell's prompt comes back. */
	if(!child)
		sys_sleep(200);

	return 0;
}
