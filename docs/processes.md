# Processes, descriptors, the terminal and time

This file is for people who write or port a program that starts other
programs, waits for them, reads the keyboard, waits on several descriptors
at once, or measures time. It describes what the kernel does and why.
Files are in [files.md](files.md), sockets in [sockets.md](sockets.md),
windows in [windows.md](windows.md), and the C library on top of all of it
in [libc.md](libc.md).

The sources are `src/include/proc.h` and `src/kernel/proc.c` (the process
and its descriptors), `src/kernel/sysproc.c` (spawnv, waitpid, kill, the
clocks), `src/kernel/exec.c` (loading a program, its argv and environment),
`src/kernel/tty.c` (the terminal's line discipline), `src/kernel/pipe.c`
and `src/kernel/pty.c` (pipes and pseudo-terminals, v0.10),
`src/kernel/syspoll.c` (poll) and `src/kernel/timer.c` (the clocks). The
shell and the Terminal built on them are in [terminal.md](terminal.md). The numbers are in `abi/tomatos/abi.h`:
descriptor calls 56 to 59, processes and time 64 to 69.

## A process

Every program started by the kernel gets a `struct proc` (`src/include/proc.h`):

- a pid, which is the task's slot number, and a generation that tells this
  program apart from an earlier one in the same slot;
- its parent's pid and generation (`-1` when the Terminal's shell started
  it);
- its process group and session (see "Process groups and sessions");
- a table of 32 descriptors (`TOS_OPEN_MAX`);
- the working directory as a string (see [files.md](files.md));
- up to eight exit records of its children (see "waitpid" below);
- the region where its windows' pixel buffers are mapped.

The kernel shell, which runs the Terminal's commands, is a kernel task and
has no `proc`. A program it starts gets the console on 0, 1 and 2 and the
shell's working directory, which `cd` sets and which starts at `/`.

## Descriptors

A descriptor is an index into the process's table. Each entry points at an
**open file description** (a `kfile` in `proc.h`). The description holds
the kind of thing that is open (file, directory, console, socket or
window), the access mode and the `O_APPEND` and `O_NONBLOCK` flags, the
position, and a reference count. Close-on-exec is the only flag that
belongs to the descriptor itself rather than to the description.

This is the POSIX model, and it has the POSIX consequences:

- `dup()`, `dup2()`, `dup3()` and `fcntl(F_DUPFD)` make another descriptor
  for the same description. Both share the position and the
  `O_APPEND`/`O_NONBLOCK` flags. Setting `O_NONBLOCK` through one of them
  sets it for the other.
- A spawned program inherits descriptions, not copies. A parent and child
  writing to one inherited file share one position, so their output is
  interleaved, not overwritten.
- Two separate `open()` calls of one file make two descriptions with a
  position each. They still see each other's writes at once (see
  [files.md](files.md)).
- A description is released when its last descriptor is closed, in any
  program. Only then does a socket send its FIN or a window close.

The kernel's descriptor call is `dup(fd, newfd, fdflags)`: `newfd` of -1
means the lowest free number, otherwise `newfd` is closed first if open.
libtomatos builds `dup()`, `dup2()` and `dup3()` on it. `dup2(fd, fd)`
checks `fd` and returns it. `dup3(fd, fd, ...)` is `EINVAL`, as on
Linux.

`fcntl()` knows `F_DUPFD`, `F_DUPFD_CLOEXEC`, `F_GETFD`, `F_SETFD`,
`F_GETFL` and `F_SETFL`. `F_GETFL` returns the access mode and flags.
`F_SETFL` changes only `O_APPEND` and `O_NONBLOCK` and ignores the rest.
`ioctl(FIONBIO)` sets or clears `O_NONBLOCK` on any kind of descriptor.
Other `ioctl()` requests go to the kind and are `ENOTTY` where the kind has
none.

At most 256 descriptions are open in the whole system (`KFILE_MAX`).
Beyond that, `open()`, `socket()` and the rest fail with `ENFILE`.

When a program ends, however it ends, the kernel releases its `proc` in
this order: the exit record goes to the parent, the terminal settings go
back to the defaults if this program set them, its windows close, and then
every descriptor is closed.

## Starting a program: spawnv

There is no `fork()` and no `exec()`. A TomatOS process cannot copy itself,
and a program is started from a file by the kernel. The one call is:

```c
int tos_spawnv(const char *path, char *const argv[], char *const envp[],
               const tos_spawn_opts *opts);       /* -> pid or -TOS_Exxx */

typedef struct {
    int32_t  fd_in, fd_out, fd_err;  /* the caller's fd for the child's
                                        0, 1, 2, or -1 to inherit as is   */
    uint32_t flags;                  /* must be 0                         */
} tos_spawn_opts;
```

- **Descriptors.** The child inherits every descriptor that is not marked
  close-on-exec, at the same numbers. `opts` can install three of the
  caller's descriptors as the child's 0, 1 and 2. A descriptor that is not
  open is `EBADF`. `opts` of `NULL` inherits 0, 1 and 2 unchanged. The
  installed descriptor can be any kind: a file, the console, a socket.
- **Arguments.** `argv` of `NULL` or an empty vector gives the child one
  argument, the file's own name.
- **Environment.** `envp` of `NULL` gives the default environment (below).
  An empty `envp` gives none.
- **The child runs** at normal priority, and is already running when the
  call returns. It inherits the parent's working directory.
- **Limits.** At most 64 strings in `argv` and 64 in `envp`
  (`TOS_ARGV_MAX`), and at most 2048 bytes of strings together, each
  counted with its terminating null (`TOS_ARG_MAX`, which
  `sysconf(_SC_ARG_MAX)` reports). The pointer arrays do not count against
  the 2048 bytes: anything within these limits fits on the child's stack
  (below). Beyond them the answer is `E2BIG`. (The Terminal itself passes
  at most 16 arguments, `EXEC_ARGV_MAX`.)
- **Errors.** `ENOENT` when there is no such file, `ENOEXEC` when there is
  but it is not a program the loader accepts (no dynamic linking:
  `PT_INTERP` is refused), `EACCES` for a directory, `ENOMEM`, `EIO`,
  `EAGAIN` when there is no free task slot, `E2BIG` and `EFAULT` for the
  arguments, `EINVAL` for non-zero `flags`, `EBADF` for `opts`.

The program file is held open while it is being loaded, so it cannot be
deleted or replaced during that time (`EBUSY`). It is not held while the
program runs. There is no fallback: until v0.9 the kernel tried a boot
module of the same name when the file could not be opened, but programs
are no longer modules. On a machine whose disk the kernel cannot read,
`/BIN` is on the boot RAM disk like every other file
([booting-from-usb.md](booting-from-usb.md)).

### posix_spawn

libtomatos implements `posix_spawn()` and `posix_spawnp()` on `spawnv`
(`user/lib/tomatos/proc.c`). File actions are translated into the
kernel's terms, and what cannot be translated is refused with `ENOTSUP`
before anything is started, never ignored:

| File action | What happens |
|---|---|
| `adddup2(fd, 0..2)` | That descriptor becomes the child's 0, 1 or 2. Applied in order, so `dup2(p, 1)` then `dup2(1, 2)` gives the child `p` on both, as in a forked child. |
| `addopen(0..2, path, ...)` | The parent opens the file close-on-exec, passes it as the child's 0, 1 or 2, and closes it after the spawn. |
| `addclose(fd > 2)` | The descriptor is marked close-on-exec for the spawn and restored afterwards. |
| `adddup2` or `addopen` onto a descriptor above 2 | `ENOTSUP` (the kernel installs only 0 to 2). |
| `addclose` of 0, 1 or 2 | `ENOTSUP` (a child always has all three). |

`POSIX_SPAWN_SETPGROUP` puts the child into the attribute's group (0: a
new one it leads) before it runs, through spawnv's `TOS_SPAWN_PGROUP`. The
scheduler attributes are refused with `ENOTSUP`. The signal mask and
default attributes are accepted and change nothing, because there are no
signal handlers to reset.

`posix_spawnp()` searches `PATH` like `execvp()`. A name without a dot is
also tried upper-cased with `.ELF` behind it, so `posix_spawnp(..., "hello",
...)` finds `/BIN/HELLO.ELF`, as the Terminal does.

```c
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

extern char **environ;

/* Run a program with its standard output in a file, and report how it
*  ended. */
int run_to_file(const char *prog, char *const argv[], const char *out)
{
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int status, err;

    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out,
                                     O_WRONLY | O_CREAT | O_TRUNC, 0644);
    err = posix_spawnp(&pid, prog, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (err != 0) {                       /* posix_spawn returns the error */
        fprintf(stderr, "%s: %s\n", prog, strerror(err));
        return -1;
    }

    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    if (WIFEXITED(status))
        printf("%s: exit code %d\n", prog, WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        printf("%s: ended by signal %d\n", prog, WTERMSIG(status));
    return 0;
}
```

`fork()` and `execve()` fail with `ENOSYS`, and so does `system()`, which
newlib builds on them.

## The environment and the stack a program starts with

The default environment comes from `config_default_env()` in
`src/kernel/config.c`; with the shipped settings it is:

```
PATH=/BIN
HOME=/
TZ=CET-1CEST,M3.5.0,M10.5.0/3
TERM=tomatos
LANG=en
```

`TZ` and `LANG` are `timezone` and `language` from `/ETC/SYSTEM.CFG`
([configuration.md](configuration.md)). `TZ` is the rule the kernel's own
clock follows, so `localtime()` in a program and the desktop's clock agree.
Programs started from the Terminal get this environment. newlib's `crt0`
(`user/lib/crt/crt0.c`) falls back to `PATH`, `HOME` and `TERM` when `envp`
is empty, and fills in a missing `TZ` or `LANG` from kinfo(`TOS_KI_SYSTEM`),
so `getenv("TZ")` answers the same in every program, however it was
started.

The kernel puts `argc`, `argv` and `envp` on the program's stack the way a
C function receives them: a fake return address, `argc`, the `argv`
pointer, the `envp` pointer, then the two pointer arrays with their `NULL`
terminators, then the strings. `_start` is therefore an ordinary C function
with `main()`'s signature. The block sits at the top of the stack's topmost
page, and at least 1 KiB of that page is left for the program
(`EXEC_STACK_MIN_FREE`), with the fifteen pages of the stack below it. The
largest block the limits above allow is 2600 bytes and always fits; the
build checks that. `esp + 4` is 16-byte aligned.

## Waiting for a child: waitpid

When a program ends, however it ends, the kernel writes an **exit record**
into its parent's `proc` and wakes the parent. There are no zombies in the
task table: the record is all that is left of the child, and `waitpid()`
takes it.

- `waitpid(pid, &status, 0)` waits for that child; `-1` waits for any
  child, `0` for any child in the caller's process group, and `-g` for any
  child in group `g` (the group the child was in when it ended).
- `WNOHANG` is the only option (anything else is `EINVAL`). It returns 0
  when the child is still running.
- `ECHILD` when the caller has no child that is running or has a record.
- Each parent keeps **eight** records (`PROC_EXITREC_MAX`). When a ninth
  child ends before the parent asked, the oldest record is dropped, and
  `waitpid()` for that child then answers `ECHILD`. A parent that never
  calls `waitpid()` loses nothing but old answers.
- A record for a parent that has already ended goes nowhere. Its children
  keep running, and `getppid()` answers 0 for them (there is no `init`).

The status uses newlib's encoding, so `WIFEXITED()`, `WEXITSTATUS()`,
`WIFSIGNALED()` and `WTERMSIG()` work:

| How the child ended | Status |
|---|---|
| `exit(n)` or return from `main` | exited, code `n & 0xff` |
| `kill(pid, sig)` | signaled, `sig` |
| Ctrl+C in the Terminal | signaled, `SIGINT` |
| Division by zero, FPU and SIMD faults | signaled, `SIGFPE` |
| Invalid opcode | signaled, `SIGILL` |
| Debug and breakpoint exceptions | signaled, `SIGTRAP` |
| Page fault, protection fault, any other exception | signaled, `SIGSEGV` |
| Ended from outside for another reason (the loader, the shell's kill command) | signaled, `SIGKILL` |

## kill and signals

`kill(pid, sig)` ends another program. It is an abort with a number
attached, not a signal delivery:

- A signal whose default action is to do nothing is accepted and does
  nothing: `0`, `SIGCHLD`, `SIGURG`, `SIGWINCH`, `SIGCONT`.
- The stop signals (`SIGSTOP`, `SIGTSTP`, `SIGTTIN`, `SIGTTOU`) are
  `EINVAL`, because nothing can stop a task and resume it later.
- Every other signal ends the program ("Killed by signal N"), and its
  parent sees `WIFSIGNALED` with that signal.
- `pid` 0 signals every program in the caller's process group, `-g` every
  program in group `g` (`ESRCH` when it is empty); the caller, if it is in
  the group, is ended last. `-1` ("everybody") is `EINVAL`. A pid with no
  program in it, or a kernel task, is `ESRCH`. A program that has already
  ended answers 0.
- There is no permission check: any program can end any other.
- `kill()` of the caller itself does not return.

newlib implements `signal()` and `raise()` inside the program. `raise()` of
a signal with no handler installed calls `kill()` on the program itself,
which ends it, so `abort()` works. Nothing ever interrupts a program
asynchronously, there is no `sigaction()`, and `sigprocmask()` accepts any
mask and changes nothing. A program with a `SIGINT` handler does not get
Ctrl+C. To read Ctrl+C itself, a program switches `ISIG` off (below).

## The terminal

Descriptors 0, 1 and 2 of a program started from the Terminal are the
console (`src/kernel/fdcon.c`). Its input goes through a line discipline
in `src/kernel/tty.c`, set with `tcgetattr()` and `tcsetattr()` (the
`TCGETS` and `TCSETS*` ioctls, with Linux's numbers and `struct termios`
layout).

### Canonical mode (the default)

Input is edited a line at a time, with echo. `read()` returns at most one
line, and what it did not take stays for the next `read()`. A line holds at
most 511 characters plus its newline. When the line is full, further keys
are not echoed.

| Key | Default | Effect |
|---|---|---|
| `VERASE` | Backspace, `^H` (8) | Erases one character. Not `^?` as on a PC running Linux, because both keyboards type `^H`. |
| `VKILL` | `^U` | Erases the line. |
| `VWERASE` | `^W` | Erases a word (needs `IEXTEN`, on by default). |
| `VEOF` | `^D` | Ends the line without a newline. At the start of a line, `read()` returns 0: end of file. |
| `VINTR` | `^C` | With `ISIG`: interrupts the program (below). |

**Enter is carriage return.** Both keyboards type `'\n'` for Enter, but a
real terminal types `'\r'`. So the key is taken as `'\r'` before anything
else looks at it, and `ICRNL` (on by default) turns it into `'\n'`. In
canonical mode nothing changes. A program that switches `ICRNL` off, as
`cfmakeraw()` does, sees `'\r'` for Enter, which is what ported software
that reads raw keys expects. Ctrl+J arrives as `'\r'` too.

### Raw mode

With `ICANON` off, every key can be read at once, and `VMIN` and `VTIME`
decide when `read()` returns, as POSIX describes them:

| `VMIN` | `VTIME` | `read()` returns |
|---|---|---|
| 0 | 0 | at once, with what is there (possibly 0 bytes) |
| 0 | > 0 | when a byte arrives, or `VTIME` tenths of a second after the call began (0 bytes) |
| > 0 | 0 | when `VMIN` bytes are there (or as many as the read asked for, if fewer) |
| > 0 | > 0 | when `VMIN` bytes are there, or `VTIME` tenths after the last byte once the first has arrived |

With `O_NONBLOCK` on the descriptor, a `read()` that would wait fails with
`EAGAIN` instead.

```c
#include <stdio.h>
#include <termios.h>
#include <unistd.h>

int main(void)
{
    struct termios saved, raw;
    unsigned char c;
    ssize_t n;

    if (tcgetattr(0, &saved) != 0) {
        perror("tcgetattr");
        return 1;
    }
    raw = saved;
    cfmakeraw(&raw);          /* no echo, no line editing, no Ctrl+C */
    raw.c_cc[VMIN]  = 0;      /* return after VTIME even with nothing */
    raw.c_cc[VTIME] = 10;     /* tenths of a second                  */
    tcsetattr(0, TCSAFLUSH, &raw);

    for (;;) {
        n = read(0, &c, 1);
        if (n < 0)
            break;
        if (n == 0) {
            printf("(a second without a key)\r\n");
            continue;
        }
        if (c == 'q')
            break;
        printf("byte %d\r\n", c);       /* Enter is 13, Backspace 8, Ctrl+C 3 */
    }

    tcsetattr(0, TCSANOW, &saved);
    return 0;
}
```

The console does not process output. A `'\n'` always starts a new line, so
`OPOST` and `ONLCR` are reported as set and cannot be switched off. The
`"\r\n"` above is for portability, not because TomatOS needs it.

On the console, arrow keys and other keys without a byte of their own
deliver nothing, in either mode. In the Terminal they arrive as the
escape sequences xterm sends (see [terminal.md](terminal.md)): the
Terminal turns the keys the desktop gives its window into bytes for the
pty.

### Ctrl+C

With `ISIG` on (the default), Ctrl+C is a request to stop the program the
Terminal is running. A program reading the console notes the key for the
shell, drops the line being edited (unless `NOFLSH`), and keeps reading.
The shell then ends the program, whose parent sees `SIGINT`. Ctrl+C works
even if the program never reads the console: a Ctrl+C typed into the
Terminal throws away the keys queued in front of it, as a Unix terminal
discards its type-ahead on an interrupt, so the shell finds it at once.

Ctrl+C ends only the program the shell started -- unless a program on
the console has named a foreground process group (`tcsetpgrp()`, as
`/BIN/SH.ELF` does for each job). Then the kernel shell ends that group
instead, and goes on waiting for the program it started. On a
pseudo-terminal Ctrl+C always ends the foreground group, except for the
session's leader (see "Process groups and sessions").

With `ISIG` off, Ctrl+C is the byte 3, and neither the shell nor the
Terminal's queue takes it first.

### Who owns the settings

There is one console, so there is one set of settings. It belongs to the
last program that changed it. When that program ends, however it ends, the
settings go back to the defaults. A program that crashes in raw mode
therefore cannot leave the next one without echo and the shell without
Ctrl+C. A parent whose child changed the settings sets its own again after
the child ends, as a Unix shell does after every job. The line being edited
belongs to the last program that read, and is dropped when it ends.

Keys are taken from the keyboard only when somebody reads, polls or asks
`FIONREAD`. The keyboard itself holds one key, and the Terminal's queue 64.

### The other terminal requests

- `TIOCGWINSZ` gives the console's columns and rows (80 by 25 in text
  mode). The pixel fields are 0.
- `FIONREAD` gives the number of bytes a `read()` would return now.
- `TCSETSF` (`tcsetattr(..., TCSAFLUSH, ...)`) also discards the line and
  the keys waiting on the keyboard. `TCSETSW` is the same as `TCSETS`,
  because output is never held back.
- The speeds are stored and returned. The console is not a serial line.
  `VSTART`, `VSTOP` and `VSUSP` have their usual values and do nothing:
  there is no flow control, and a job cannot be stopped.
- `TIOCGPGRP` and `TIOCSPGRP` read and name the foreground process group.
  On the console anybody may name one, and it lasts as long as the program
  that named it; on a pty only a member of the terminal's session may.
  `TIOCSCTTY` makes a pty the caller's session's terminal, and
  `TIOCGSID` (`tcgetsid()`) says whose it is -- `ENOTTY` on the console,
  which is no session's.

## Pipes

`pipe()` (and `pipe2()` with `O_NONBLOCK` and `O_CLOEXEC`) makes a pipe with
a buffer of 4 KiB (`src/kernel/pipe.c`):

- A read returns what is there, up to the size asked, and waits while the
  pipe is empty. It returns 0, the end of input, once every write end is
  closed.
- A write of up to 512 bytes (`PIPE_BUF`) is never split. A longer one
  goes in pieces as room appears. A write with no read end left fails
  with `EPIPE`. There is no `SIGPIPE`: a signal can only end a program
  here, and a server would be ended by a client going away.
- `O_NONBLOCK` turns both waits into `EAGAIN`. `poll()` reports `POLLIN`,
  `POLLOUT` (512 bytes of room), `POLLHUP` on the read end without writers
  and `POLLERR` on the write end without readers. `fstat()` says `S_IFIFO`.

## Pseudo-terminals

`openpty()` makes a pair: the **master**, which a terminal emulator or an
SSH server holds, and the **slave**, which is the terminal of the program
on it (`src/kernel/pty.c`). Each slave is a terminal of its own with the
line discipline of the console (`src/kernel/tty.c` keeps one `struct tty`
per terminal), so termios, Ctrl+C and poll work on it exactly as on the
console. Up to 16 pairs exist at once.

- Bytes written to the master are what was typed: they go through the
  slave's line discipline, with echo, editing and Ctrl+C.
- Bytes written to the slave, and the echo, come out of the master, with
  `OPOST`/`ONLCR` (a line end is CR LF).
- A pty starts in canonical mode with `ECHOCTL` on (Ctrl+C is echoed as
  `^C`) and `VERASE` = 127, which is what a terminal sends for Backspace.
- `TIOCSWINSZ` on the master (or the slave) sets the size, which
  `TIOCGWINSZ` on the slave reads. The default is 80 by 24.
- When every descriptor of the slave is closed, the master reads the end
  of input. When the master is closed, the terminal **hangs up**: the
  session's leader and the foreground group get `SIGHUP`, and the slave
  reads the end of input and fails writes with `EIO`.

## Process groups and sessions

Every program is in a process group, and every group in a session, as on
Unix, so that Ctrl+C ends a whole pipeline and nothing else:

- A program the kernel starts leads a group and a session of its own. Any
  other is born into its parent's.
- `spawnv` with `TOS_SPAWN_PGROUP` puts the child into group `opts.pgid`
  of the caller's session (0: a new group the child leads), and
  `TOS_SPAWN_SETSID` makes the child the leader of a new session whose
  controlling terminal is the pty it gets as descriptor 0 -- unless that
  pty is already the terminal of another session with a running member,
  which keeps it; the new session then has no controlling terminal, as
  with `TIOCSCTTY`'s `EPERM`. Both happen before the child runs its first
  instruction.
- `setpgid()`, `getpgid()` and `setsid()` work as in POSIX. `setsid()` is
  refused to a group leader -- which every program the kernel starts is,
  so a server starts its logins with `TOS_SPAWN_SETSID` instead.
- A pty that is a session's terminal has a foreground group
  (`tcsetpgrp()`). Ctrl+C (`VINTR`) typed into it ends that group with
  `SIGINT`, Ctrl+\ (`VQUIT`) with `SIGQUIT`, as soon as the key is
  written into the pty -- also when the program in front is not reading.
  The session's leader is spared: it is the shell a Terminal or `sshd`
  started, and since no program can ignore a signal here, this is how it
  survives a Ctrl+C typed while it is in front. A hang-up still ends it.
- A pid that is the id of a group or a session with a running member is
  not given to a new program, as POSIX requires: a pipeline whose first
  program has ended is still the group Ctrl+C goes to. Only when every
  free task slot is such a pid does `spawnv` fail with `EAGAIN`.

Because a signal only ends a program, there is no job control beyond
this: nothing can be stopped, so there is no background job to bring back,
and no `SIGTTIN` or `SIGTTOU`.

## Waiting on several descriptors: poll

`poll(fds, n, timeout_ms)` asks every descriptor's kind what is true about
it now, writes the answers into `revents`, and returns how many
descriptors have one. If none has, it waits for something that may change
an answer, and asks again. `select()` and `pselect()` in libtomatos are
built on it (`user/lib/tomatos/poll.c`).

- At most 64 entries (`TOS_POLL_MAX`), else `EINVAL`.
- Timeout in milliseconds: -1, or any other negative value, waits for
  ever, as on Linux. 0 does not wait.
- A negative `fd` is skipped. A descriptor that is not open reports
  `POLLNVAL`.
- `POLLERR`, `POLLHUP` and `POLLNVAL` are reported whether asked for or
  not. Only `revents` is written. `fd` and `events` stay as the caller
  left them.
- There are no signals, so `poll()` never fails with `EINTR`.

What each kind reports:

| Kind | Readable (`POLLIN`) | Writable (`POLLOUT`) |
|---|---|---|
| File, directory | always | always |
| Console | a `read()` would not wait (in canonical mode: a whole line, or end of file) | always |
| Socket | see [sockets.md](sockets.md) | see [sockets.md](sockets.md) |
| Window | an event is waiting; `POLLHUP` once the window has closed | |

**Why poll needs a wake counter.** Everywhere else in the kernel, a waiter
tests its condition with interrupts off and then blocks, so no wake can
fall between the test and the sleep. `poll()` cannot do that: a socket's
state comes from the network stack, which is behind a lock that may sleep,
and sleeping with interrupts off would hang the machine. So the
descriptors are asked with interrupts on, and a wake arriving while they
are being asked would be lost. The kernel closes that window with a global
counter of wakes (`task_wake_count()` in `src/kernel/tasks.c`):

1. read the counter;
2. ask every descriptor, collecting the channels they wait on (up to four);
3. write the answers;
4. if nothing was ready, turn interrupts off and block only if the counter
   has not moved since step 1.

Any wake on any channel in between sends `poll()` round again. A wake that
had nothing to do with these descriptors costs one more round. A change
that wakes nobody, such as a TCP timer giving up, or a descriptor whose
channel did not fit into the four, is still seen within 50 ms
(`POLL_STEP_MS`), because no single wait lasts longer. A kernel developer
adding a new kind of descriptor must call `task_wake()` on the channel its
poll operation reports whenever its answer can change.

## Time

Two clocks, both counting milliseconds (`src/kernel/timer.c`):

- **`CLOCK_MONOTONIC`** is the time since boot. It never steps. Use it for
  timeouts and for measuring how long something took.
- **`CLOCK_REALTIME`** is seconds since 1970 UTC. The RTC is read once and
  then carried forward by the timer tick, because reading the RTC on every
  call would be slow and would give a clock that moves once a second. The
  tick and the RTC drift apart, so the kernel compares them at most once a
  minute and re-bases only when they differ by more than 2 seconds. The
  realtime clock can therefore jump by a few seconds, and only rarely. An
  RTC without a date gives 1970 plus the uptime.

`clock_gettime()` accepts these two clocks and nothing else (`EINVAL`), and
`clock_getres()` reports 1 ms. `gettimeofday()` and `time()` read the realtime
clock. `clock()` and `times()` count wall time since the program's first call.
Since v0.9 the kernel does charge each tick to the task it interrupted, and
`ps` shows that time through `kinfo(TOS_KI_TASK)`; `times()` does not use it
yet.

`nanosleep()` sleeps for at least the requested time, rounded up to whole
milliseconds. It is never interrupted, so `rem` is always zero. A request
with negative or out-of-range fields is `EINVAL`. `sleep()` and `usleep()`
are built on it. `clock_nanosleep()` with `TIMER_ABSTIME` works on
`CLOCK_MONOTONIC` only. On `CLOCK_REALTIME` it is `ENOTSUP`, because that
clock may be re-based during the sleep.

## Deliberately absent

- **`fork()` and `exec()`.** Use `posix_spawn()`. A process is started from
  a file, so there is nothing to copy and nothing to replace.
- **Signal delivery.** `kill()` ends a program, and that is all a signal
  does. No handlers run on behalf of another program, no system call is
  interrupted, and there is no `EINTR`.
- **Job control.** There are process groups and sessions, and Ctrl+C ends
  the group in front, but nothing can be stopped and resumed: stop
  signals are refused, and a shell has no background jobs.
- **Users.** Every program runs as user 0. `getuid()` and friends answer 0,
  and there is no permission check anywhere.
- **Threads.** One task per program, and newlib is built without locking.
  The descriptor table is only ever changed by the program's own task
  (rule 1 in `src/include/proc.h`), which is what lets the kernel change it
  without a lock.
- **`SIGPIPE`.** A write to a pipe nobody reads fails with `EPIPE`.
