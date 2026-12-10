/* TomatOS - Program startup
*  Desc: _start: the environment, the constructors, main(), exit().
*
*  Every program links this first, then itself, then libtomatos.a and
*  newlib (the link rule in the Makefile says why in that order).
*
*  ------------------------------------------------------------------------
*  What the kernel hands over
*  ------------------------------------------------------------------------
*  The loader does not call _start, it resumes a context it built by hand
*  (stack_build() in src/kernel/exec.c), and the stack it built is the one a
*  cdecl call would have left behind:
*
*      esp +  0   0          a fake return address, never returned through
*      esp +  4   argc
*      esp +  8   argv       -> argv[0] .. argv[argc - 1], then 0
*      esp + 12   envp       -> "NAME=value" strings, then 0; or 0
*
*  So _start is a plain C function with main()'s signature, and reads its
*  arguments correctly by construction -- the same trick lib.c's _start
*  explains at length.
*
*  The kernel always passes an environment: the caller's, or for a program
*  the shell starts, the default one config.c makes from /ETC/SYSTEM.CFG
*  (PATH, HOME, TZ, TERM, LANG). What is left -- an envp of 0 or an empty
*  one, or a parent that handed over an environment without TZ or LANG --
*  is filled in here, so that getenv("TZ") answers the same in every
*  program however it was started:
*
*    - no environment at all: the compiled default_env below;
*    - no TZ or no LANG: the setting the kernel has now, from
*      kinfo(TOS_KI_SYSTEM). One system call, made only when one is missing.
*
*  ------------------------------------------------------------------------
*  Alignment
*  ------------------------------------------------------------------------
*  GCC assumes a 16-byte aligned stack at every function entry, and SSE
*  spills (movaps) fault on anything less. The kernel aligns esp + 4 to 16
*  today, but nothing written down promises it, so _start realigns its own
*  frame with force_align_arg_pointer and everything it calls inherits a
*  stack the way GCC assumed. Nothing else in a program is entered from
*  outside GCC's own calling convention.
*/
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <tomatos/sys.h>

extern int main(int argc, char **argv, char **envp);

/* newlib's, in libc/misc/init.c and fini.c: they walk .preinit_array and
*  .init_array, and .fini_array backwards -- the tables user/user.ld
*  collects and brackets with __*_start and __*_end. No public header
*  declares them. */
extern void __libc_init_array(void);
extern void __libc_fini_array(void);

/* The environment a program gets when the shell passes none. Arrays rather
*  than string literals, because setenv() and putenv() are allowed to write
*  into an existing "NAME=value" when the new value fits, and a literal is
*  not something a program may write to -- that it would not fault here (the
*  image is one read-write segment, see user/user.ld) makes it worse, not
*  better.
*
*  TZ and LANG are not among them: they are the machine's settings, and
*  env_from_kernel() asks for them. TZ matters even though the kernel's own
*  clock is in local time already: localtime() in newlib works from a UTC
*  epoch (clock_gettime(CLOCK_REALTIME)) and needs the rule to get back.
*  Without it the C library would believe it was in UTC and every time a
*  program printed would be an hour or two off. */
static char env_path[] = "PATH=/BIN";
static char env_home[] = "HOME=/";
static char env_term[] = "TERM=tomatos";

static char *default_env[] = { env_path, env_home, env_term, 0 };

/* The rule the kernel's clock followed before there were settings, for a
*  kernel that cannot answer kinfo(SYSTEM). */
#define CRT0_TZ_FALLBACK "CET-1CEST,M3.5.0,M10.5.0/3"

/* setenv() copies; the record is only needed for the call. */
static void env_from_kernel(void)
{
	tos_ki_system sys;
	int have;

	if(getenv("TZ") != 0 && getenv("LANG") != 0) return;

	memset(&sys, 0, sizeof sys);
	have = tos_kinfo(TOS_KI_SYSTEM, 0, &sys, sizeof sys) > 0;
	sys.timezone[sizeof sys.timezone - 1] = '\0';
	sys.language[sizeof sys.language - 1] = '\0';

	if(getenv("TZ") == 0)
		setenv("TZ", have && sys.timezone[0] != '\0' ? sys.timezone
		                                             : CRT0_TZ_FALLBACK, 1);
	if(getenv("LANG") == 0 && have && sys.language[0] != '\0')
		setenv("LANG", sys.language, 1);
}

__attribute__((force_align_arg_pointer, noreturn, used))
void _start(int argc, char **argv, char **envp)
{
	environ = (envp != 0 && envp[0] != 0) ? envp : default_env;
	env_from_kernel();

	/* Registered first, so it runs last: exit() calls atexit handlers in
	*  the reverse order of registration, and the program's own handlers --
	*  registered from main() or from a constructor, all after this line --
	*  then run while the objects the destructors tear down still exist. */
	atexit(__libc_fini_array);
	__libc_init_array();

	/* exit(), not _exit(): it runs the atexit handlers and flushes stdio,
	*  and without that a program whose last printf had no newline would
	*  lose it. */
	exit(main(argc, argv, environ));
}

/* newlib is configured with _HAVE_INIT_FINI, the arrangement where crti.o
*  and crtn.o assemble an _init and an _fini function out of .init and .fini
*  section fragments; __libc_init_array() and __libc_fini_array() call them
*  around the arrays. TomatOS has no crti/crtn and GCC has not put anything
*  in .init or .fini for many years -- constructors go into .init_array --
*  so both are empty. They have to exist because newlib calls them. */
void _init(void)
{
}

void _fini(void)
{
}
