# v0.8: POSIX subset, a C library, windows for programs

This is the working document for the milestone. It describes the contract
that the four parallel work streams build against, which files each stream
owns, and the rules every new piece of kernel code follows. When the
milestone is finished, the parts worth keeping move into the user-facing
docs (`docs/libc.md`, the README) and this file goes.

## What the milestone adds

- **Kernel file descriptors.** Every ring 3 program gets a `struct proc`
  (`src/include/proc.h`) holding a table of up to 32 descriptors, a working
  directory and its parent. A descriptor points at a `kfile`: an open file,
  a directory, the console, a socket or a window. Each kind brings its own
  `kfile_ops`.
- **System calls 40 to 101** with POSIX semantics. They return `-errno`
  instead of the legacy calls' private codes.
- **newlib** as the C library, with `libtomatos` underneath it turning the
  calls into `open()`, `read()`, `printf()`, `socket()`, `poll()` and the
  rest.
- **Long file names** (VFAT), `mkdir`, `rmdir` and `rename` in the FAT
  driver.
- **Windows for programs.** Pixel buffers are shared between a program and
  the desktop, and events flow back to the program, so a separate program
  can have a window, and when it crashes the desktop stays up.

## The contract: `abi/tomatos/abi.h`

One header, included by the kernel and by user space (both builds get
`-I abi`). It holds call numbers, structures and constants, and nothing
else. Its header comment covers the conventions: register use,
`-TOS_Exxx` results, path and I/O limits, and fixed layouts. The values are
newlib's wherever newlib has the constant, and Linux's where it has none.

| Numbers | Part | Implemented in |
|---|---|---|
| 40–59 | files and descriptors | `proc.c` (shared calls), `sysfile.c`, `syspoll.c` |
| 60 | reserved: `pipe` | |
| 64–69 | processes and time | `sysproc.c` |
| 80–88 | sockets | `syssock.c` |
| 89–91 | reserved: `bind`, `listen`, `accept` (the SSH milestone) | |
| 70–75 | carried over: exit, getpid, brk, getrandom, sysinfo, fsinfo | `syscall.c` (adapters on the legacy handlers) |
| 96–101 | windows | `syswin.c` |
| 102–106 | carried over: framebuffer, input, console mirror (the desktop) | `syscall.c` (adapters) |

Raw wrappers for user space are in `user/include/tomatos/sys.h`. They are
named `tos_open()`, `tos_read()` and so on, return the kernel's answer
unchanged, and set no errno.

**Changing the ABI after C0b:** make one small commit on `eltomato89/posix`
that touches only `abi.h` (and `sys.h` if a wrapper changes), then rebase
onto it. Never change the ABI as part of a stream's own commits. A layout
only ever grows at its end.

## What is already there (C0b)

- `proc.c`:
  - the process table;
  - creation by the loader, with inheritance and the 0/1/2 remapping that
    `spawnv` will use;
  - release on exit and from the reaper;
  - path normalisation into the proc's scratch buffers (`proc_path()`);
  - the calls every kind shares: close, read, write, lseek, fstat,
    getdents, ftruncate, fsync, getcwd, dup, fcntl, ioctl (`FIONBIO`
    itself).
- `fdcon.c`: the console as a descriptor. Writing prints; reading takes one
  key, and `O_NONBLOCK` gives `EAGAIN`.
- `sysproc.c`: `getppid`, `clock_gettime` (`REALTIME`, `MONOTONIC`) and
  `nanosleep` are implemented.
- `exec.c`: `exec_spawn_vec()`. It takes argv, envp and remapping options;
  if the file is missing it falls back to the boot module of the same name.
  The stack is laid out as `_start(argc, argv, envp)`. A program the shell
  starts gets a default environment.
- `timer.c`: `timer_ms64()`, `clock_realtime_ms()` and
  `clock_local_to_epoch()`, the last one for FAT time stamps.
- `tasks.c`:
  - slot generations (`taskmgr_task_gen()`);
  - `task_wait_any()`, which waits on up to four channels;
  - `task_wake_count()` for `poll()`;
  - the `proc_slot_recycled()` hook.
- `uaccess.h`: `user_range_ok()`, `copy_to_user()`, `copy_from_user()` and
  `copy_string_from_user()` are exported from `syscall.c`.
- Every other call number from 40 up already has a table entry. It points
  at a stub in its stream's file that answers `-TOS_ENOSYS`, so a stream
  fills in its own file and never touches the table.
- `fdtest` (on the disk only) and `tools/smoke_steps/core.py`.

## Who owns which files

Each stream works in its own worktree off `eltomato89/posix`. A stream
edits only its own files. A change somewhere else is either small and
mentioned in the stream's report, or it goes through me.

| Stream | Owns |
|---|---|
| **A** files, FAT, long names | `src/fs/fat.c`, `src/include/fat.h`, `src/kernel/sysfile.c`, the `image_*` part of `exec.c`, `user/fstest/`, `mk/files.mk`, `tools/smoke_steps/files.py` |
| **B** console, poll, processes, sockets | `src/kernel/fdcon.c`, `tty.c`, `syspoll.c`, `sysproc.c`, `syssock.c`, `src/drivers/input/kb.c`, the network part of `syscall.c` (moves into `syssock.c`), `user/{proctest,ttytest,socktest}/`, `mk/proc.mk`, `tools/smoke_steps/proc.py` |
| **C** newlib, crt0, libtomatos (merged) | `tools/build-newlib.sh`, `mk/newlib.mk`, the flavour switch and link rule in the `Makefile`, `user/user.ld`, `user/lib/crt/`, `user/lib/tomatos/`, `user/libc-include/`, `third_party/newlib/`, `tools/docker/`, `.github/workflows/build.yml`, `user/nltest/`, `tools/smoke_steps/libc.py`, `docs/libc.md` |
| **D** windows | `src/kernel/syswin.c`, `sys_input()` in `syscall.c`, `run_wait()` in `main.c`, `user/gui/`, `user/lib/gfx*`, `mk/gfx.mk`, `user/lib/tomatos/twin.c`, `user/wdemo/`, `mk/win.mk`, `tools/smoke_steps/win.py` |

The core (`proc.c`, `proc.h`, `tasks.c`, `abi.h`, `sysimpl.h`, `uaccess.h`,
the syscall table) stays with me. If a stream needs something there, it
asks.

## Rules for new kernel code

The six rules at the top of `src/include/proc.h` apply to every kind of
descriptor: single-threaded tables, refs changed with interrupts off,
`release()` in a foreign task, `poll()` never blocks, user buffers already
checked, small stack frames. In addition:

- **The kernel stack is 4 KiB.** The build fails if any function's frame
  is over `KSTACK_FRAME_MAX` (768 bytes). Put buffers on the heap or in the
  proc's scratch space.
- **Only map or unmap in the current address space.** The reaper drops
  references; it never unmaps pages in a dead task's space. Frames are freed
  by whoever drops the last reference.
- **Wait with the condition tested while interrupts are off.** Use
  `task_wait()`/`task_wait_any()`, and make sure whatever changes the
  condition calls `task_wake()` on the channel that `poll()` reports.
- **Errors are `-TOS_Exxx`**, never a bare -1, in every call from 40 up.
- **Keep the repo's comment style:** say *why*, in full sentences, at the
  place where a reader would ask.

## Open items for the cleanup (E)

Collected from the streams' reports, so that nothing gets lost:

- **twin.c.** Move it from `user/lib/twin/` into `user/lib/tomatos/`; that
  directory's wildcard adds it to libtomatos.a.
- **twin waits by polling.** twin's event wait is a non-blocking read with
  10 ms sleeps because it was written before `poll()` existed; its poll
  path is written but untested. poll() is in since stream B: switch over.
- **Windows, not covered by the smoke test.** The smoke test can only send
  keys, so mouse clicks into a client window, the close button and the
  File menu's "New Demo Window" are untested there. Test them by hand in
  QEMU, together with desktop + two wdemo + fetch at once (the 64 MB case).

- **Stream B's decisions to keep or revisit:**
  - close() and a normal exit close sockets gracefully; only an aborted
    program's connections are reset.
  - There are no send or receive timeouts.
  - Each parent keeps eight exit records and drops the oldest when full.
  - There is one set of terminal settings, owned by the last program that
    changed them.
  - VT100 arrow keys in raw mode are missing: kb.c delivers nothing for
    those keys.
  - A Ctrl+C typed with ISIG off and never read could reach the next
    program as an interrupt.

- **Found while writing the docs (not fixed yet):**
  - A ninth client window is never shown: `user/gui/clients.c:224-229,325`
    only take a window from the NEW notice, and `src/kernel/syswin.c:1428`
    clears it once reported.
  - `access(W_OK)` answers 0 for a read-only file
    (`user/lib/tomatos/file.c:134`).
  - `sysconf(_SC_ARG_MAX)` says 16384, but the kernel limit is 2048
    (`user/lib/tomatos/proc.c:477`). exec.c also counts the pointer arrays
    against the 2048.
  - Stale text: `docs/libc.md:179-196` (ENOSYS, kill fallback),
    `src/kernel/syssock.c:48` (TCP_RCV_BUF is 32768),
    `user/include/tomatos/sys.h:14` ("three calls"), and the twin.h error
    list.

- **Found while retiring the legacy calls (branch `eltomato89/posix-legacy`):**
  - Programs the shell starts never call `dns_release_task()`, unlike
    `spawn`/`spawnv`. `main.c:3097` and `main.c:3704` can therefore inherit
    a held resolver until it times out after 5 s; `dns.c:1708` checks the
    owner's state, not its generation.
  - `sock_release` resets only when it runs in a kernel task
    (`syssock.c:858`). A program whose slot is reused before the reaper
    ran gets its connections closed gracefully instead of reset.
  - `fat_read`, `fat_create`, `fat_write`, `fat_truncate` and
    `fat_writable` have no kernel callers left.
  - `run_path()` in `main.c` still limits a typed command to 8 characters.
  - Stale comments: `fat.c:489` (`sysnet_dns_take`), `syscall.c:177`
    (the 20 is now 50), and `tools/smoke-test.py:213` (long names).

## How a stream finishes

1. Rebase onto the current `eltomato89/posix`.
2. Run a clean Docker build (`make clean && make -j8 bootdisk`) with no
   warnings.
3. Run the full smoke test, including `fsck.fat -n` on the image (the build
   image after stream C has dosfstools; until then install it in the
   container).
4. Report back with the kernel and module sizes the stream added, and
   anything it changed outside its own files.

I merge the streams locally in the order they finish. Nothing is pushed
without the user's approval.
