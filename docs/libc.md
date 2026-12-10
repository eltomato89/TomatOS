# The C library: newlib on TomatOS

Every TomatOS program is built against a real C library: newlib, with
TomatOS's own system layer, `libtomatos`, underneath it. A program has
`printf` with floating point, `malloc`, `<math.h>`, `strftime` with time
zones, `qsort`, `FILE *`, and the POSIX calls for files, directories,
`poll`, terminals, processes and TCP sockets. This file covers how the
library is built and linked, what it supports and what it does not, and how
to port a program to it.

There is one way to build a program, and adding one is adding its name to
a list (see "Writing a program" below).

## The pieces

```
your program            main(), compiled against newlib's headers
   |
crt0                    user/lib/crt/crt0.c: _start, environ, constructors, exit()
newlib                  libc.a and libm.a, release 4.6.0.20260123, built from source
libtomatos.a            user/lib/tomatos/: read(), open(), sbrk(), socket() ...
   |
the kernel              system calls 40-106, abi/tomatos/abi.h
```

- **newlib** is the C library proper: stdio, stdlib, string, math, time,
  locale "C", wide characters. Its generic `i686-elf` target leaves the
  operating system out. Wherever it needs one, it calls a function with the
  plain POSIX name (`read`, `write`, `sbrk`, `gettimeofday` ...) and expects
  someone else to define it.
- **libtomatos** defines those functions on the kernel's v0.8 system calls.
  It also adds the POSIX functions newlib's generic target does not have:
  directories, `poll`/`select`, `termios`, `posix_spawn`, sockets,
  `getaddrinfo`. Most functions are one kernel call, because the kernel's
  constants are newlib's (`user/lib/tomatos/abi_check.c` proves it at
  compile time).
- **crt0** is the program's entry point. It sets up `environ`, runs the
  constructors, calls `main`, and passes its return value to `exit()`.
- **user/libc-include** holds the headers newlib's generic target lacks:
  `<sys/socket.h>`, `<netinet/in.h>`, `<netinet/tcp.h>`, `<arpa/inet.h>`,
  `<netdb.h>`, `<poll.h>`, `<sys/poll.h>`, `<sys/ioctl.h>`, `<termios.h>`
  (through `<sys/termios.h>`), `<sys/uio.h>`, `<sys/utsname.h>`,
  `<sys/statvfs.h>` and `<sys/dirent.h>`. Two more, `<time.h>` and
  `<stdio.h>`, include newlib's own header and add what it leaves out:
  `clock_gettime` with `CLOCK_MONOTONIC`, and `getline`.

## How newlib is built

newlib is not in the repository. `tools/build-newlib.sh` builds it into
`build/newlib/install`, and `make` runs the script before anything that
needs the library:

1. It downloads `newlib-4.6.0.20260123.tar.gz` from sourceware, or from
   mirrors.kernel.org if that fails.
2. It checks the tarball's SHA-256 against the one pinned in `mk/newlib.mk`
   **before** unpacking it. A wrong or truncated download stops the build.
3. It configures for `--target=i686-elf` with the host's `gcc -m32` as the
   cross compiler, builds and installs. This takes about a minute.
4. Last, it writes `build/newlib/install/TOMATOS-KEY`, a description of what
   was built: release, checksum, options, flags and compiler version.

On every later `make`, the script compares that key with what it would
build now. If they match, it returns at once. This test uses content, not
timestamps, so a library restored from a CI cache with old timestamps is
not rebuilt. A changed flag or a new compiler is rebuilt. `make newlib`
builds only the library.

Without network, pass a copy of the tarball:

```
make NEWLIB_TARBALL=/path/to/newlib-4.6.0.20260123.tar.gz bootdisk
```

It is held to the same checksum. `third_party/newlib/TOMATOS.txt` explains
where the release comes from, why newlib was chosen over musl and picolibc,
and the reason for every configure option. Raising the version means
changing the two lines in `mk/newlib.mk` and that file.

### The host compiler as a cross compiler

There is no `i686-elf-gcc`. The host's gcc with `-m32` builds newlib and
the programs, and that needs three corrections, all in the script and in
`USER_CFLAGS` in the Makefile:

- `-U__linux__ -U__linux -Ulinux -U__gnu_linux__ -U__unix__ -U__unix
  -Uunix`. The host gcc announces Linux, and newlib's headers believe it:
  they switch on 64-bit file offsets that the generic target does not
  implement, change `jmp_buf`, and expect a per-thread `_reent`. newlib and
  every program must be built with the same list.
- `-nostdinc`, then GCC's own include directory. Otherwise glibc's
  `/usr/include/stdc-predef.h` is pre-included into every file.
- Ubuntu's hardening defaults are turned off with `-fno-stack-protector
  -U_FORTIFY_SOURCE -fcf-protection=none -fno-stack-clash-protection`. The
  stack protector reads its canary from `%gs`, and a TomatOS program has no
  `%gs`.

This has been tested with GCC 13.3 (Ubuntu 24.04, the CI and the build
container) and GCC 16.2 (Arch Linux). Both build newlib and the programs
without a warning.

## Writing a program

A program lives in `user/<name>/` and is listed by name in `USER_PROGS`,
in a Makefile fragment of its own or in the Makefile's list:

```make
# mk/myprog.mk
USER_PROGS += myprog
```

Nothing else is needed: it goes into `/BIN` on the volume, and a machine
that cannot read its boot medium gets it with the rest of the volume, as
the boot RAM disk ([booting-from-usb.md](booting-from-usb.md)).

Every `.c` file in `user/myprog/` is compiled, and the program is linked:

```
crt0.o  your objects  [USER_LIBS_myprog]  --start-group libtomatos.a libc.a libm.a libgcc.a --end-group
```

`USER_LIBS_myprog` is empty unless the fragment sets it to one of the
libraries `mk/gfx.mk`, `mk/apps.mk` and `mk/net.mk` build, such as
`$(LIBGFX_A)`, or `$(LIBTK_A) $(LIBGFX_A)` for a desktop app.

The link uses `user/user.ld` and `--gc-sections`, so only what is called
ends up in the program. The program is then stripped like every other one.
`build/debug/myprog.elf` keeps the symbols for debugging.

`main` may take `(void)`, `(argc, argv)` or `(argc, argv, envp)`.
Returning from it is `exit()` with that value, which runs the `atexit`
handlers and flushes stdio.

### Compile flags

`USER_CFLAGS` in the Makefile holds the flags, and the comment above it
gives the reason for each. In short: `-std=gnu11 -O1 -Wall`, SSE2
for floating point, one section per function, no `-ffreestanding`. With a
hosted C library, the compiler may treat `printf` and `memcpy` as what the
standard says they are. Headers are searched in this order:

1. `abi/`: the kernel's `<tomatos/abi.h>`.
2. `user/include/`: TomatOS's own headers, all under `tomatos/`.
   `<tomatos/sys.h>` has the raw kernel calls (`tos_open()` and so on),
   which return `-errno` and set no `errno`, for code that wants them;
   `<tomatos/twin.h>` is the window library ([windows.md](windows.md)),
   `conf.h` and `strtab.h` read settings and translated texts
   ([configuration.md](configuration.md), [graphics.md](graphics.md)),
   and `gfxlib.h`, `tk.h`, `http.h` and `tls.h` go with the libraries in
   `mk/gfx.mk`, `mk/apps.mk` and `mk/net.mk`.
3. `user/libc-include/`: the additions listed above.
4. newlib's headers.
5. GCC's own headers (`stddef.h`, `stdarg.h`, intrinsics).

The first two hold nothing but a `tomatos/` directory, so no header of the
C library's can be found there instead of the real one.

### Sizes

The figures are with GCC 13.3, stripped:

| Program | Size |
|---|---|
| `printf("Hello, world!\n")` (which gcc turns into `puts`) | 17 KB |
| the same with `%s %d %f` | 45 KB |
| `nltest`, which uses most of the library | 138 KB |

The floating point formatter is most of the difference. Every byte in
`/BIN` is also a byte stage 2 reads into the boot RAM disk on every boot
from a stick, and the build refuses an image whose RAM disk passes 8 MiB,
so size still matters.

The formatter comes with any `printf` that GCC does not turn into `puts`,
`%f` or not: newlib's `vfprintf` is one function. A program that prints no
floating point can call newlib's integer-only `iprintf()`, `fiprintf()` and
`sniprintf()` instead. They take every other conversion, `%lld` included,
and leave about 22 KB out. The small commands (`hello`, `ls`, `cat`, `rm`,
`cp`, `ps`, `df` and most of the others) do; `hello` is 25 KB that way.

## What is supported

| Area | What there is |
|---|---|
| stdio | everything, on descriptors; `stdout` is line-buffered on the console, `stderr` unbuffered; `fmemopen`, `open_memstream`, `getline` |
| stdlib | `malloc` (16-byte aligned, so SSE-safe), `qsort`, `strtod` (hex too), `getenv`/`setenv`, `atexit`, `rand` |
| string, ctype, wchar | all of newlib's, locale "C" |
| math | `libm`, double, float and long double |
| time | `time`, `gettimeofday`, `clock_gettime` (`CLOCK_REALTIME`, `CLOCK_MONOTONIC`; millisecond resolution), `nanosleep`, `sleep`, `usleep`, `clock` (`CLOCKS_PER_SEC` is 1000), `localtime` and `strftime` with the TZ rule, `mktime` |
| files | `open`, `read`, `write`, `lseek`, `close`, `stat`/`fstat`/`lstat`, `unlink`, `rename`, `mkdir`, `rmdir`, `chdir`, `getcwd`, `ftruncate`, `truncate`, `fsync`, `access`, `realpath`, `statvfs` |
| descriptors | `dup`, `dup2`, `dup3`, `fcntl` (`F_DUPFD`, `F_GETFD`/`F_SETFD`, `F_GETFL`/`F_SETFL` with `O_APPEND`, `O_NONBLOCK`), `ioctl`, `readv`, `writev`, `isatty` |
| directories | `opendir`, `fdopendir`, `readdir` (with `d_type`), `readdir_r`, `rewinddir`, `closedir`, `dirfd`, `scandir`, `alphasort` |
| waiting | `poll`; `select` and `pselect` built on it |
| terminal | `tcgetattr`, `tcsetattr`, `cfmakeraw`, the speed functions, `TIOCGWINSZ` |
| processes | `posix_spawn`, `posix_spawnp` (PATH search, which also finds `NAME.ELF`), `waitpid`, `wait`, `getpid`, `getppid`, `kill`, `uname`, `sysconf` |
| network | TCP clients: `socket`, `connect`, `send`, `recv`, `shutdown`, socket options, `getsockname`, `getpeername`; `getaddrinfo` (numeric or one DNS answer), `getnameinfo` (numeric), `gethostbyname`, `inet_pton`/`ntop`/`aton`/`addr`/`ntoa` |
| other | `getentropy` and `arc4random` (the kernel's ChaCha20), `setjmp`/`longjmp`, constructors and destructors |

All of these reach the kernel's v0.8 calls; `nltest` exercises the file,
`poll`, `posix_spawn` and socket paths in the smoke test. How the kernel
side behaves is in [files.md](files.md), [processes.md](processes.md),
[sockets.md](sockets.md) and [windows.md](windows.md).

## What is not supported

- **`fork` and the `exec` family.** A TomatOS process is started by the
  kernel from a file; it is never copied from its parent. `fork()` and
  `execve()` fail with `ENOSYS`. So does `system()`, which newlib builds on
  them. `popen()` does not exist at all. Use `posix_spawn`/`posix_spawnp`. Its file actions can
  set the child's 0, 1 and 2 (`adddup2`, `addopen`) and close anything
  above 2 (`addclose`). Anything else is refused with `ENOTSUP`, never
  ignored.
- **Signals.** Nothing delivers a signal asynchronously. `signal()` and
  `raise()` work within a program, because newlib implements them in user
  space. `kill()` ends the target program, the caller itself included,
  and its parent's `waitpid()` sees `WIFSIGNALED` with that signal; no
  handler runs. `abort()` works. There is no `sigaction`, and `sigprocmask` accepts any mask and
  changes nothing.
- **Threads.** There are no pthreads, and newlib is built without its
  locking. Thread-local variables (`__thread`, `_Thread_local`) are refused
  by the linker script: a program has no `%gs` to find them with, and a
  silent wrong answer would be worse.
- **Locales.** Only "C". `setlocale` accepts nothing else, and the
  multibyte functions handle ASCII.
- **What newlib's generic target leaves out**, which libtomatos does not
  replace: `regex`, `glob`, `fnmatch`, `wordexp`, `popen`,
  `basename`/`dirname`, `posix_memalign`, `timegm`, and `getpwnam` and the
  rest of the user database. (`getopt` and `getopt_long` are there.) A port that needs one of
  these brings its own copy for now.
- **Network:** no servers (`bind`, `listen`, `accept` are `ENOSYS`), no UDP,
  no IPv6, no Unix domain sockets, no `socketpair`, no pipes (`pipe()` is
  `ENOSYS`).
- **Files:** no symbolic or hard links (`link()` is `EMLINK`), no
  permissions or owners (everything belongs to uid 0), no `mmap`. `off_t` is
  32 bits in newlib, so a file over 2 GiB cannot be seeked past that point
  (`EOVERFLOW`).

## Porting a program

1. Add `mk/<name>.mk` with `USER_PROGS += <name>`, and put the
   sources in `user/<name>/`. If the program has its own `config.h`, start
   from the Linux one and turn off what is listed above.
2. Replace `fork()` followed by `exec*()` with `posix_spawnp()`, and
   `system()` with `posix_spawnp()` plus `waitpid()`.
3. Remove signal handlers that are only there for `SIGPIPE`, `SIGCHLD` or
   `SIGWINCH`. None of these is ever delivered. Pass `MSG_NOSIGNAL` to
   `send()` if the code expects it.
4. File names are FAT names: case-insensitive, at most 255 characters,
   paths at most 1024 bytes. There is no `/tmp` or `/dev`; `/ETC` holds
   the system's settings and `/SHARE` what ships with it
   ([configuration.md](configuration.md)). `HOME` is `/`.
5. Time: `time_t` is 64 bits, `clock_gettime` has millisecond resolution,
   and the zone comes from `TZ`. The shell sets it from the `timezone`
   setting, the rule the kernel's clock follows, and crt0 asks the kernel
   for it when a program was started without one.
6. Check sizes with `size build/debug/<name>.elf`. If a program is larger
   than expected, `ld --print-gc-sections` shows what was dropped, and a
   map file (`-Map`) shows what was kept and why.

`user/nltest/nltest.c` exercises most of the above and is the place to
look for working examples. It runs in every smoke test
(`tools/smoke_steps/libc.py`) and must end with `nltest: OK`.

## The build container and CI

`tools/docker/Dockerfile` is the build environment: Ubuntu 24.04 with the
packages from `tools/docker/packages.txt`, and mtools from
`tools/docker/mtools.sh`.

```
docker build --platform linux/amd64 -t tomatos-build3 tools/docker
docker run --rm --platform linux/amd64 -v "$PWD":/src -w /src tomatos-build3 make -j8 bootdisk
```

`.github/workflows/build.yml` installs the same package list and runs the
same mtools script, so the container and CI cannot drift apart. CI caches
`build/newlib/install`. The cache key covers `mk/newlib.mk`,
`tools/build-newlib.sh` and the gcc version, so a normal run does not
rebuild newlib.
