/* TomatOS - hello: the first real user space program
*  Desc: A ring 3 program that is a genuinely separate binary.
*
*  Everything ring 3 has run so far were kernel routines copied into a user
*  page -- code that was compiled and linked as part of the kernel and just
*  happened to execute with CPL 3. This is the real thing: an ELF32
*  executable built on its own, with its own linker script and its own load
*  address, that the kernel maps into an address space of its own -- either
*  from a Multiboot module or from a file on the mounted volume.
*
*  It used to hand-roll its own decimal conversion, because the only header a
*  program got was the raw "int 0x80" wrappers; then it had the small legacy
*  library in user/lib. Now it is built against newlib (USER_FLAVOR_hello in
*  mk/cli.mk), and it is the C program it looks like: main() with arguments,
*  printf, getpid(), clock_gettime() and usleep(). What it demonstrates has
*  not changed:
*
*    - argv arrives where the calling convention says it is; the loader puts
*      it on the stack and crt0 hands it to main() untouched.
*    - The time a program sleeps is time the scheduler gives to everybody
*      else, and the clock says how much of it there was.
*    - main() may return: crt0 passes the value to exit(), which flushes
*      stdio and hands it to the kernel, and the shell prints it.
*/
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/* iprintf, not printf: newlib's printf without %e, %f and %g. The full one
*  carries the floating point formatter and its big-number arithmetic,
*  about 22 KB -- half of this program -- and hello prints no double. It is
*  a boot module, and the boot image's module area pays for every byte. */

/* Exit status handed to the kernel. Deliberately not 0 -- a distinctive
*  value proves the status actually travels from ring 3 through exit() into
*  the task's bookkeeping, which a 0 would not. */
#define HELLO_EXIT_STATUS  42

/* How the "still alive" line is drawn. */
#define TICK_COUNT         10
#define TICK_INTERVAL_MS   200

/* Milliseconds since boot. CLOCK_MONOTONIC is the kernel's tick counter: it
*  starts at zero when the machine does and is never set, so it is the one
*  clock a duration can be measured on. */
static long long uptime_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
	long long start_ms;
	long long end_ms;
	int i;

	iprintf("\nHello from user space! This is a real ELF with its own address space.\n");
	iprintf("  pid       : %d\n", (int)getpid());

	/* argv[0] is the program name and is always there, so argc is never 0.
	*  Printing the arguments back is the cheapest proof that the loader put
	*  them where the calling convention says they are. */
	iprintf("  argc      : %d\n", argc);
	for(i = 0; i < argc; i++)
	{
		iprintf("  argv[%d]   : %s\n", i, argv[i]);
	}

	start_ms = uptime_ms();
	iprintf("  uptime    : %lld ms since boot\n", start_ms);

	/* Something visibly alive: one dot every TICK_INTERVAL_MS. Each pause is
	*  a separate sleep, so the line grows in real time -- and while this
	*  task sleeps the scheduler is free to run everything else, which is the
	*  point of doing it this way rather than in a busy loop.
	*
	*  stdout is line buffered on the console, so a dot without a newline
	*  would sit in the buffer until the line was finished and all ten would
	*  appear at once at the end. The fflush() is what makes it a clock. */
	iprintf("  ticking   : ");
	for(i = 0; i < TICK_COUNT; i++)
	{
		putchar('.');
		fflush(stdout);
		usleep(TICK_INTERVAL_MS * 1000);
	}
	putchar('\n');

	/* The measured time is what the kernel actually granted, not what was
	*  asked for: sleeps round up to whole timer ticks and other tasks run in
	*  between, so this is always a little more than the nominal total. */
	end_ms = uptime_ms();
	iprintf("  slept     : %lld ms (asked for %d ms)\n",
	        end_ms - start_ms, TICK_COUNT * TICK_INTERVAL_MS);

	iprintf("Goodbye - exiting with status %d.\n", HELLO_EXIT_STATUS);

	/* Returning is enough: crt0 hands this to exit(). */
	return HELLO_EXIT_STATUS;
}
