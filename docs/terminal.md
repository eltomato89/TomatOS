# The Terminal and the shell

This file is for people who use the Terminal, write a program that runs in
it, or start a shell on a pseudo-terminal of their own -- an SSH server,
for example. The kernel's side -- pipes, pseudo-terminals, process groups
-- is in [processes.md](processes.md).

Since v0.10 the desktop's Terminal is a program, `/BIN/TERM.ELF`
(`user/term`), with a shell of its own, `/BIN/SH.ELF` (`user/sh`), on a
pseudo-terminal. Until then it was a view of the kernel's console, and its
shell was the kernel shell. That view is still there, as **Console
Messages** in the tomato menu: it shows what the kernel and the programs
started at the console print.

## The pieces

```
  keys -> desktop -> Terminal window -> pty master ==> pty slave -> sh
                                                                 \-> jobs
  screen <- Terminal window <- pty master <== pty slave <- sh, jobs
```

- The **desktop** hands the keys to the window in front. Characters come
  as they are; the arrows, Home, End, Page Up and Down, Insert, Delete and
  F1 to F12 come as `TOS_KEY_*` codes with the modifiers held
  (`abi/tomatos/abi.h`), from the PS/2 keyboard and from a USB one alike.
  The console never sees those keys.
- The **Terminal** opens a pty (`openpty()`), starts `sh` on the slave as
  a new session (`spawnv` with `TOS_SPAWN_SETSID`, so the pty is the
  session's terminal before `sh` runs), turns keys into bytes for the
  master and draws what comes out of it.
- The **pty** runs the same line discipline as the console: echo, line
  editing, Ctrl+C. Its size is the window's.
- **sh** runs each command line as one or more jobs, each in a process
  group of its own that is the terminal's foreground group while it runs.

## Using the Terminal

- The dock's last icon, past the separator, brings the Terminal to the
  front, or starts one. **New Terminal Window** in the tomato menu starts
  another; each window is a pty and a shell of its own.
- The window can be zoomed (the green button). The screen follows, and the
  shell is told the new size (`TIOCSWINSZ`).
- **Shift+Page Up** and **Shift+Page Down** page through the last 1000
  lines that scrolled off the top. Any other key goes back to the bottom.
- **Tab** is the shell's (completion), not the desktop's way to the next
  window: the Terminal's window is made with `TOS_WIN_F_KEYS`. Click
  another window, or use the dock, to leave it. **Escape** goes to the
  Terminal too (vi, less); **Ctrl+Shift+Backspace** is the desktop's,
  and goes back to the full-screen console. Ctrl+Backspace sends ^H.
- Ctrl+C ends the job in front, Ctrl+D on an empty line ends the shell,
  and the window closes when the shell ends.

## sh

### Command lines

| | |
|---|---|
| `a b c` | run program `a` with the arguments `b` and `c` |
| `a ; b` | `a`, then `b` |
| `a && b` | `b` if `a` succeeded (status 0) |
| `a \|\| b` | `b` if `a` failed |
| `a \| b \| c` | a pipeline: each one's output is the next one's input |
| `< f` | read standard input from `f` |
| `> f`, `>> f` | write standard output to `f`, truncated or appended |
| `2> f`, `2>> f` | the same for standard error |
| `2>&1` | standard error where standard output goes |
| `'...'` | exactly as typed |
| `"..."` | as typed, but with `$` expanded; `\"`, `\$`, `\\` inside |
| `\x` | the character `x` itself |
| `$NAME`, `${NAME}` | a variable's value; nothing if it is not set |
| `$?` | the status of the last command |
| `$$` | the shell's pid |
| `~` | `$HOME`, or `/` |
| `# ...` | a comment, to the end of the line |

A program is looked for in every directory of `$PATH` (`/BIN` when it is
not set), as `NAME` and then as `NAME.ELF`, so `ls` runs `/BIN/LS.ELF`. A
name with a `/` is used as it is.

The status of a command is its exit code, `128 + n` when signal `n` ended
it (130 for Ctrl+C), 127 when it was not found and 126 when it could not be
started.

The whole line is checked before anything in it runs, so a mistake at its
end does not leave its beginning done.

### Builtins

| | |
|---|---|
| `cd [dir]` | change the working directory (`$HOME` or `/` without one) |
| `pwd` | print it |
| `echo [-n] words` | print the words |
| `export [NAME=value]...` | set variables; with nothing, print them all |
| `unset NAME...` | remove variables |
| `type name...` | say whether a name is a builtin or which file it runs |
| `exit [n]` | end the shell with status `n`, or `$?` |
| `help` | a summary of this section |

There is one kind of variable, the environment: every variable is passed
to every program.

A builtin in a pipeline runs in the shell. One with something to its
right (`export | cat`) runs last, once the programs of the pipeline are
running, so that what reads its output is there to read it.

### The line editor

On a terminal, `sh` reads lines with its own editor:

| Key | |
|---|---|
| Left, Right, Ctrl+B, Ctrl+F | move one character |
| Home, End, Ctrl+A, Ctrl+E | the start or end of the line |
| Up, Down, Ctrl+P, Ctrl+N | the last 32 lines |
| Backspace, Delete, Ctrl+D | delete before or under the cursor |
| Ctrl+K, Ctrl+U | delete to the end, or to the start |
| Ctrl+W | delete the word before the cursor |
| Tab | complete a command name or a path, as far as the choices agree; list them when they agree no further |
| Ctrl+C | drop the line |
| Ctrl+D on an empty line | end the shell |

It draws with nothing but characters, backspaces and spaces, so it works
on the console too (`sh` typed at the console's prompt), where the
Emacs-style keys stand in for the arrows the console does not deliver.

### Jobs

Each pipeline runs in a process group of its own (`spawnv` with
`TOS_SPAWN_PGROUP`), and the shell makes it the terminal's foreground
group until the job ends. Ctrl+C typed meanwhile ends the whole pipeline,
and only it. At the console the same works through the kernel shell, which
ends the console's foreground group instead of `sh`.

A signal on TomatOS only ever ends a program, so `sh` cannot catch or
ignore Ctrl+C. A pty therefore never ends its session's leader on
Ctrl+C -- the shell the Terminal or `sshd` started, which is what a Unix
shell ignoring `SIGINT` amounts to -- and that shell keeps `ISIG` on
throughout; it learns that it is the leader with `tcgetsid()`. A shell
that is not, one started from another shell, keeps `ISIG` off whenever
its own group is in front and turns it on only once the job's group is
(unless the job has set the terminal up itself by then). Either way
Ctrl+C between jobs is the editor's "drop the line", never the end of
the shell. A program of a pipeline that ends
before the next one is started takes the job's group with it; the next
one then founds the group anew, and the terminal goes to that.

A job that puts up a window -- `calc`, `files /` -- runs beside the shell:
the prompt comes back as soon as the window is there, as at the console.

`&` is refused, with the reason: a job cannot be stopped and brought back
on TomatOS, so a background job could never become the foreground again.
Programs with a window run beside the shell by themselves.

### Other ways to run it

- `sh -c 'commands'` runs the commands and exits with their status.
- `sh FILE` runs the lines of a file.
- `sh` with a standard input that is not a terminal reads lines from it
  without the editor and without job control.

### Not there

Wildcards, field splitting of a variable's value, `if`/`while`/`for`,
functions, aliases, here-documents, `$(...)` and backquotes, and the
background jobs above.

## The screen

The Terminal sets `TERM=xterm-256color` and understands what that promises
and what programs use:

- cursor movement and addressing: `CUU CUD CUF CUB CNL CPL CHA VPA CUP HVP`,
  `IND RI NEL`, save and restore (`DECSC DECRC`, `CSI s`, `CSI u`);
- erasing: `ED` (with 3 for the scrollback), `EL`, `ECH`;
- inserting and deleting: `IL DL ICH DCH`, insert mode (`IRM`);
- scroll regions (`DECSTBM`), `SU SD`, origin mode (`DECOM`);
- `SGR`: bold, underline, reverse, the 16 colours, the 256 colours
  (`38;5;n`, `48;5;n`) and direct colours rounded to the nearest of the
  256 (`38;2;r;g;b`);
- modes: application cursor keys (`?1`), autowrap (`?7`), the cursor
  shown or hidden (`?25`), the alternate screen (`?1049`, `?1047`, `?47`);
- answers to `DA`, `DA2`, `DSR 5` and `DSR 6` (the cursor's position) and
  the size in characters (`CSI 18 t`);
- `OSC 0` and `OSC 2` set the window's title. Any other `OSC`, `DCS`,
  `APC` or `PM` string is read to its end and ignored.

Text is UTF-8 drawn with the console's 8x16 CP437 font: a character CP437
has is drawn as itself, any other as `?`. A byte that is not valid UTF-8 is
taken as CP437, which is what the console and the keyboard use -- so an
umlaut typed into the Terminal is the CP437 byte, as at the console.

Keys are sent as xterm sends them: Return as CR, Backspace as DEL (`^?`,
the pty's erase character), the arrows as `ESC [ A` (`ESC O A` in
application mode), Home and End as `ESC [ H` and `ESC [ F`, Insert, Delete,
Page Up and Page Down as `ESC [ 2 ~`, `3`, `5` and `6`, F1-F4 as `ESC O P`
to `S` and F5-F12 as `ESC [ 15 ~` to `24 ~`. With Shift, Alt or Ctrl held
the modifier is added in the `1;m` form (`ESC [ 1 ; 5 C` is Ctrl+Right).

## For the smoke test: term -l

`term -l` also writes what the shell's side prints -- the printable
characters and the line ends, without the escape sequences -- to its own
standard output, the console, which the kernel copies to COM1. The desktop
starts its first Terminal with `-l` when it is told to open one (`gui -t`,
or `terminal = yes` in `/ETC/DESKTOP.CFG`), which is how the smoke test
sees what the shell in the window says.

## Starting a shell on a pty of your own

What the Terminal does, for an SSH server or anything else that holds the
master:

```c
#include <pty.h>
#include <tomatos/sys.h>

int master, slave, pid;
struct winsize ws = { 24, 80, 0, 0 };
tos_spawn_opts o = { 0 };
char *argv[] = { "sh", 0 };

openpty(&master, &slave, 0, 0, &ws);
fcntl(master, F_SETFD, FD_CLOEXEC);      /* the shell must not hold it */
o.fd_in = o.fd_out = o.fd_err = slave;
o.flags = TOS_SPAWN_SETSID;              /* a session, the pty its terminal */
pid = tos_spawnv("/BIN/SH.ELF", argv, environ, &o);
close(slave);
/* write what is typed to master, read what to show from it; close it to
   hang up, which ends the session with SIGHUP */
```

The tests are `ptytest` (pipes, ptys, groups, Ctrl+C, the hang-up) at the
console, the `sh` steps in `tools/smoke_steps/term.py`, and every step the
smoke test types into the Terminal.
