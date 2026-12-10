/* TomatOS - Program startup for the newlib flavour
*  Desc: _start: the environment, the constructors, main(), exit().
*
*  A program built with USER_FLAVOR_<name> := newlib links this first (see
*  mk/newlib.mk), then itself, then libtomatos.a and newlib. The legacy
*  programs have their own _start in user/lib/lib.c and never see this file.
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
*  The fourth word is new. Kernels before the environment existed build only
*  the first three and put the argv array itself straight after them, so the
*  word where envp belongs is argv[0], the program's name. That case is
*  recognised exactly rather than guessed at: envp would then be the very
*  same pointer as argv[0], which a real environment array never is -- it
*  points at pointers, argv[0] at characters. Either way, a missing or empty
*  environment gets the default one below, so getenv("TZ") answers the same
*  on every kernel.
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
#include <unistd.h>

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
*  TZ is the rule the kernel's clock follows (TIMEZONE_* in src/kernel/
*  timer.c): Central European Time, one hour east of UTC, and summer time
*  from the last Sunday of March at 02:00 to the last Sunday of October at
*  03:00. The kernel's own clock is in local time already, but localtime()
*  in newlib works from a UTC epoch (see gettimeofday() in libtomatos) and
*  needs the rule to get back. Without it the C library would believe it was
*  in UTC and every time a program printed would be an hour or two off. */
static char env_path[] = "PATH=/BIN";
static char env_home[] = "HOME=/";
static char env_tz[]   = "TZ=CET-1CEST,M3.5.0,M10.5.0/3";
static char env_term[] = "TERM=tomatos";

static char *default_env[] = { env_path, env_home, env_tz, env_term, 0 };

__attribute__((force_align_arg_pointer, noreturn, used))
void _start(int argc, char **argv, char **envp)
{
	/* See the top of the file: on a kernel without the environment, this
	*  slot holds argv[0]. */
	if(argc > 0 && (void *)envp == (void *)argv[0]) envp = 0;

	environ = (envp != 0 && envp[0] != 0) ? envp : default_env;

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
