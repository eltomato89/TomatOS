/* TomatOS - Loading programs
*  Desc: Turns a program file on the mounted volume into a running ring 3
*        task.
*
*  Every program is a file, in /BIN by convention. Until v0.9 a program could
*  also arrive as a multiboot module next to the kernel; the machine that
*  needed those now mounts the boot RAM disk (ramdisk.h) and finds the same
*  files there.
*
*  Loading means: parse the ELF32 headers, allocate a frame per page each
*  PT_LOAD segment needs, copy the file contents in, zero the part that is
*  .bss (p_memsz beyond p_filesz), and map it into the task's own address
*  space with PAGE_USER. Nothing is shared with the kernel or with another
*  program except the kernel quarter every space carries anyway.
*
*  On top of that the task gets its argument vector, built on its own user
*  stack rather than in kernel memory, in the layout a plain
*
*      void _start(int argc, char **argv)
*
*  finds at [esp+4] and [esp+8]. Every program is entered that way, whether
*  it was given arguments or not: without any, argc is 1 and argv[0] is the
*  program's name.
*/
#ifndef __EXEC_H
#define __EXEC_H

#include "typedefs.h"
#include <tomatos/abi.h>

/* Loads the ELF file at path from the mounted volume as a new ring 3 task
*  and returns its pid, or a negative value on failure, with the reason in
*  exec_last_error().
*
*  Nothing about the file is trusted: it may be a text file, a truncated
*  download or a 64-bit binary. Everything is checked before a single frame is allocated,
*  and a rejected file leaves neither a task nor an address space behind.
*
*  args is the rest of the command line as one string, or 0 when there is
*  none. It is split into words here - blanks and tabs separate, runs of them
*  count once, there is no quoting - and handed to the program as argv[1] and
*  up. argv[0] is always the last component of path. Arguments that would not
*  leave the program enough stack to run in are refused rather than
*  truncated, and the spawn fails.
*
*  The task comes back SUSPENDED. It runs when the caller
*  passes its pid to taskmgr_task_start(), which is what leaves room to look
*  at the task, or to take it back down, before it has executed anything. */
extern int exec_spawn_path(const char *path, const char *args, int prio);

/* A program by path with an argument vector and an environment in kernel
*  memory, and 0, 1 and 2 remapped per opts (may be 0) -- what spawnv()
*  calls. See exec.c. */
extern int exec_spawn_vec(const char *path, const char *const *argv, int argc,
                          const char *const *envp, int envc,
                          const tos_spawn_opts *opts, int prio);

/* Why the last exec_spawn_path() or exec_spawn_vec() failed, for the shell to
*  print. */
extern const char *exec_last_error(void);

/* The same as a positive TOS_E* number where the words name one -- E2BIG,
*  ENOMEM, EAGAIN (no task slot), EBADF -- and 0 where they do not, which
*  for spawnv() means ENOENT or ENOEXEC, depending on whether the file is
*  there. */
extern int exec_last_errno(void);

#endif
