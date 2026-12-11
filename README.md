# TomatOS

A 32-bit x86 hobby kernel (Multiboot 1) — preemptive scheduler, VGA text
console, PS/2 and USB keyboards with a German or US layout, PIT timer, CMOS
clock, physical frame allocator, kernel heap, paging, ring 3 with system
calls, per-task address spaces, loadable programs, an ATA driver with a
FAT12/16/32 filesystem that reads and writes long file names, a framebuffer
console in whatever mode the display will take, its own GRUB-free boot chain
that starts from a USB stick, and a small shell. Programs see a POSIX subset —
file descriptors, processes and process groups, pipes, terminals and
pseudo-terminals, TCP sockets that connect and listen, `poll()` — through
newlib, a complete C library, and can put up windows of their own on a
desktop that runs in ring 3. An SSH client and server of its own, with SFTP,
reach it from other machines. Originally written between 2006 and 2011, ported
to a current Linux toolchain in 2026.

**v0.9 made the system a set of files.** The commands that used to be built
into the kernel shell are programs in `/BIN`, and so are the desktop's apps;
the fonts, pictures and texts are files under `/SHARE`; the settings —
host name, time zone, keyboard, language, network — are `/ETC/SYSTEM.CFG`.
A machine whose boot medium the kernel cannot read still gets all of it,
because stage 2 hands the kernel a copy of the whole volume as a RAM disk.
An update can replace `/BIN` and `/SHARE` without touching a line in `/ETC`.

**v0.10 brought SSH, and with it a real terminal.** `ssh`, `sftp` and
`sshkeygen` log into other machines, and `sshd` lets them log in here — by
key or by password, with a shell, a command, or SFTP and `scp` — on an SSH
implementation of its own built on BearSSL and Monocypher (*SSH* below).
What a remote shell needs came first: TCP can listen and accept, the kernel
has pipes, pseudo-terminals, process groups and sessions, `/BIN/SH.ELF` is a
shell in ring 3 with pipelines, redirections, history and completion, and
the desktop's Terminal is a program that emulates an xterm on a
pseudo-terminal, arrows and all.

## Requirements

No cross toolchain is needed — the system GCC produces the required 32-bit
code with `-m32`.

```sh
sudo pacman -S --needed nasm qemu-system-x86 grub libisoburn mtools curl
```

`nasm` builds the boot chain and the interrupt stubs, `mtools` writes the FAT
volumes the run targets attach, and `curl` fetches newlib on the first build
(see below). `grub` and `libisoburn` are only needed for `make iso`. The
smoke test additionally wants Python 3, OpenSSL and `fsck.fat` from
dosfstools.

The complete list, with the reason for every package, is
`tools/docker/packages.txt`. It is written for Ubuntu 24.04 and read by two
places: the build container in `tools/docker/Dockerfile` and the CI workflow
in `.github/workflows/build.yml`, so the container and CI cannot drift apart.
On a machine without the toolchain — a Mac, for instance — the container is
the build:

```sh
docker build --platform linux/amd64 -t tomatos-build3 tools/docker
docker run --rm --platform linux/amd64 -v "$PWD":/src -w /src tomatos-build3 make -j8 bootdisk
```

It is `linux/amd64` on an ARM Mac too, because the Makefile wants the x86
`gcc-multilib`, which has no arm64 build. Ubuntu 24.04's own mtools cannot
reserve as many sectors as the boot chain needs, so `tools/docker/mtools.sh`
builds a newer, pinned release: always in the container, and on the CI runner
only when the installed one fails that very test.

## Building

```sh
make
```

The result is `build/kernel.elf` and one `build/<name>.elf` per program. All
intermediate files go to `build/`, and `make clean` removes them.

**The first build downloads newlib.** The programs' C library is not in the
repository: `tools/build-newlib.sh` fetches newlib 4.6.0.20260123 from
sourceware (or its kernel.org mirror), checks the tarball's SHA-256 against
the one pinned in `mk/newlib.mk` *before* unpacking it, and builds it with the
host's `gcc -m32` into `build/newlib/install`, which takes about a minute.
Every later `make` asks the script again, and it compares a description of
what it would build — release, checksum, options, flags, compiler version —
with the one written next to the installed library, rather than comparing
timestamps. That is what lets CI restore the library from its cache onto a
fresh checkout, where every source file is newer than anything restored,
without rebuilding it on every run. Without a network,
`make NEWLIB_TARBALL=/path/to/newlib-4.6.0.20260123.tar.gz` uses a copy on
disk and holds it to the same checksum.

### The smoke test

```sh
make bootdisk
tools/smoke-test.py
```

`tools/smoke-test.py` boots `build/tomatos_boot.img` in a headless QEMU, reads
the console back through the serial port, types at the shell through QEMU's
monitor, and asserts on what comes back. CI runs exactly this command and
publishes an image only after it has passed, because an image that was built
but never booted is a guess. The checks that belong to one part of the system
live in `tools/smoke_steps/`, one file per part, and the test reads them in
name order: the test programs run there and have to print `OK`, `fetch` saves
a page with `-o` and is stopped with a key, and `wdemo` puts up a window,
crashes on purpose and leaves the desktop running. Once QEMU has quit, mtools
reads back what the guest wrote — a long name the kernel created has to be a
long name to a tool that knows nothing of TomatOS — and the last step hands
the whole volume to `fsck.fat -n`.

`--boot usb` boots the same image a second way: as a USB stick behind an
xHCI controller and with no IDE disk, which is how a ThinkPad T430 boots it.
The kernel cannot reach that stick and runs on the RAM disk stage 2 loaded,
so this run is the one that proves a machine like that has every file —
and that the stick comes back unchanged. CI runs both, `--boot ide` (the
default) first.

## Running under QEMU

```sh
make run
```

QEMU loads the Multiboot ELF directly via `-kernel`, with no bootloader
involved — the fastest way to try a change. Quit with `Ctrl-C` in the
terminal. That path has no framebuffer, so it ends at the shell prompt;
`make run-bootdisk` boots the way a real machine does and ends in the
desktop (see *A desktop in ring 3* below).

`make run` hands the kernel the volume twice: as the IDE disk, which the
kernel mounts, and as a RAM disk through `-initrd`, which it then gives back
(see *Booting without GRUB*). `make run RAMDISK=only` leaves the disk out, so
the kernel runs from the RAM disk as a machine that cannot read its own
medium does — and nothing written survives the session. `make run-usbboot`
boots the boot image from a USB stick behind xHCI, the way a T430 does.

The kernel shell keeps only what has to be in the kernel: `help`, `cd` and
`pwd`, `taskmgr`, the self-tests `mem`, `page` and `user`, `reboot` and
`exit`. Everything else is a program in `/BIN` — `ls`, `ps`, `df`,
`ifconfig`, `ping`, `lsusb`, `sysconf`, `date`, the desktop `gui` and the
rest (see *Programs* below). `help` lists both. `taskmgr` without an
argument prints its own syntax, and `mem -t` / `page -t` run self-tests.
[docs/commands.md](docs/commands.md) says which program each former
built-in became and what was removed.

### Memory layout

The kernel is a **higher-half kernel**: linked for virtual `0xC0100000`,
loaded at physical `0x00100000`. All usable RAM is mapped as one contiguous
block from `KERNEL_VIRTUAL_BASE` (`0xC0000000`) upward, so physical and
virtual addresses differ by a constant offset. `V2P()` and `P2V()` in
`src/include/vmm.h` convert between the two, and every place where a
physical address meets a pointer goes through them — page table entries,
frames from the allocator, the multiboot info from the bootloader, and
memory mapped hardware such as the VGA buffer.

The lower 3 GiB are unmapped, which is where user space will live once
there is any. Two consequences today: a null pointer dereference raises a
page fault naming the offending address, instead of quietly reading the
real-mode interrupt vector table; and the kernel's own code is mapped
read-only, enforced by `CR0.WP` — without that bit the CPU ignores
read-only page table entries in ring 0.

`page -f` triggers a null pointer write on purpose to demonstrate the fault
handler; it kills the calling task, and the system carries on.

### Ring 3 and system calls

`user` starts a task that runs in **ring 3** and can only reach the kernel
through `int 0x80` — call number in `eax`, arguments in `ebx`, `ecx`, `edx`,
`esi` and `edi`, result in `eax`. `user -t` exercises the call path and the
argument guards. Which calls there are, and what they answer, is in *The C
library and the system calls* below.

Vector `0x80` is the only IDT gate with DPL 3; every exception and IRQ
vector stays DPL 0, so user code cannot fake a page fault or a timer
interrupt. It is a *trap* gate rather than an interrupt gate, because an
interrupt gate clears `IF`, and a call that sleeps would then wait forever
for a timer tick that can never arrive.

Each task owns a kernel stack; the TSS points `esp0` at the current one, so
the CPU has somewhere to switch to when a ring 3 task traps into the kernel.
User stacks sit below the kernel window with an unmapped guard page beneath
each, and are zeroed on allocation — the frame allocator hands out dirty
memory and ring 3 must not see what the previous owner left there.

### Address spaces

Every ring 3 task owns a page directory. Its upper quarter — entries 768 and
up, everything from `KERNEL_VIRTUAL_BASE` — is **shared**: the same page
tables, not copies. That is what lets an interrupt or a system call be taken
in any task's address space, since kernel code, kernel data and the task's
kernel stack stay mapped across a `CR3` load. The lower three quarters are
private, so two tasks can hold the same virtual address with different
contents and neither can reach the other's.

`user -i` demonstrates it: two ring 3 tasks write different values to one
address, each reads back only its own, and the kernel confirms the two
spaces resolve that address to different physical frames.

Pointer arguments from ring 3 are resolved in the caller's own directory —
a system call does not change `CR3` — and must carry `PAGE_USER` in both the
directory and the table entry, since the effective rights are the AND of the
two. Being mapped is not the question; being permitted is.

Sharing happens at directory-entry granularity, which has one consequence
worth knowing: a kernel mapping inside an existing page table shows up in
every address space at once, but one that needs a **new** page table would
only land in whichever directory is active. All RAM is mapped up front by
`vmm_init()`, so this does not arise today — but anything added later that
maps a fresh kernel range has to happen before the first task space exists.

### Display

The QEMU package on Arch ships without graphical display backends
(`-display help` reports only `none`; `qemu-ui-gtk` and friends are separate
packages). The `run` targets therefore use QEMU's built-in VNC server and
launch a client automatically once the port is up. The server binds to
`127.0.0.1` only — without that, the running VM would be reachable from the
network without a password.

A client is required, for example `sudo pacman -S tigervnc`. The build looks
for `vncviewer`, `gvncviewer`, `vinagre`, `xtightvncviewer` and `krdc`.

```sh
make run VNC_CLIENT=gvncviewer   # different client
make run VNC_DISPLAY=3           # different display number (port 5903)
make run VNC=0                   # no VNC
```

Alternatively, `sudo pacman -S qemu-ui-gtk` adds a native window; then
`make run VNC=0 QEMUFLAGS="-m 32 -k de -display gtk"` is enough.

### Keyboard layout

The kernel carries two layouts, German (`de`, the default) and US (`us`),
and the `keyboard` setting in `/ETC/SYSTEM.CFG` picks one; `sysconf keyboard
us` switches for the session. The layout is the kernel's, not QEMU's, so
`make run` starts QEMU with `-k de` to match. Without it, QEMU translates via
the keysym under Wayland and assumes the US layout — the minus key would then
arrive as `ß`. With `keyboard = us`:

```sh
make run QEMU_KEYMAP=en-us
```

Each layout is written down once, by scancode, in `keymap.c`; the USB driver
turns a HID usage into the scancode of the same key first, so a PS/2 keyboard
and a USB one type the same. With `de`, AltGr types what is printed on the
front of the German keys — `@ \ { } [ ] ~ | µ ²` — and the key left of Y types
`< > |`. Ctrl with a letter types the control codes 1 to 26; **Ctrl+C** stops
what the shell is running — a program, `ping`, a name lookup — and at the
prompt abandons the line.

### UTM on a Mac

`build/tomatos_boot.img` — `make bootdisk`, or the artefact of the GitHub
workflow — boots in UTM as an emulated (not virtualised) x86_64 machine, the
same configuration the smoke test boots in CI:

- System: architecture x86_64, machine `pc` (i440FX), 64 MB of memory or more.
- Drive: the image as an IDE disk.
- Display: the emulated card **VGA**, which is QEMU's std VGA — the card stage
  2's mode negotiation was tested against.
- QEMU arguments: `-global VGA.xres=1920 -global VGA.yres=1080`. Without
  them the card's EDID asks for 1280x800, stage 2 honours it, and the desktop
  comes up smaller than designed.
- **Use local time for base clock: off.** The kernel reads the CMOS clock as
  UTC and converts it to the `timezone` setting itself, so a clock already
  in local time comes out an hour or two ahead.

## All targets

| Command | Effect |
|---|---|
| `make` | Build the kernel to `build/kernel.elf` and the programs to `build/*.elf` |
| `make user` | Build the ring 3 programs only |
| `make newlib` | Download, check and build newlib into `build/newlib/install`, and nothing else (every build does this first when it has to) |
| `make run` | Boot directly in QEMU (fastest test cycle); `RAMDISK=only` leaves the disk out and runs from the RAM disk |
| `make disk` | Build the 32 MB FAT16 hard disk `build/tomatos_disk.img` |
| `make iso` | BIOS-bootable `build/tomatos.iso` via GRUB 2 |
| `make run-iso` | Boot that ISO in QEMU |
| `make bootdisk` | Build `build/tomatos_boot.img` — the same FAT16 volume plus TomatOS' own boot chain, with no GRUB anywhere |
| `make run-bootdisk` | Boot that image in QEMU as a hard disk, starting at stage 1 |
| `make run-usbboot` | Boot that image from a USB stick behind xHCI with no IDE disk, as a T430 does: everything from the boot RAM disk |
| `make floppy` | Place the kernel into a copy of the GRUB Legacy floppy image (see note) |
| `make run-floppy` | Boot that floppy image in QEMU (see note) |
| `make debug` | Start QEMU halted with a GDB stub on port 1234 |
| `make usb DEV=/dev/sdX` | Write the ISO to a USB stick (asks first) |
| `make usb-boot DEV=/dev/sdX` | Write `build/tomatos_boot.img` to a USB stick — the one for real hardware, see [docs/booting-from-usb.md](docs/booting-from-usb.md) |
| `make assets` | Regenerate the faces and pictures under `sysroot/SHARE` and the few compiled-in ones with `tools/gen-assets.py` (Python 3 and Pillow; not part of a normal build, the output is committed). `PREVIEW=dir` also writes contact sheets |
| `make trust-anchors` | Fetch `sysroot/SHARE/TLS/CACERTS.PEM`, the pinned Mozilla root store (needs the network) |
| `make clean` | Remove `build/` |
| `make help` | This list |

### The GRUB Legacy floppy

The floppy image in `bin/` carries GRUB Legacy 0.97 from 2011 and **no
longer boots the kernel** since the move to the higher half. It fails with
`Error 7: Loading below 1MB is not supported`, because that version derives
the load address from the ELF program header's *virtual* address, and
`0xC0100000` read as a signed value looks like it is below 1 MiB. GRUB 2 on
the ISO uses the physical address and loads the kernel correctly, as does
QEMU's `-kernel`.

### Programs

**Typing a command that is not built into the shell runs a program off the
disk.** `ls` is `/BIN/LS.ELF`, an ordinary ring 3 ELF in an address space of
its own — the shell spawns it, waits for it, and prints the prompt afterwards.
That is the mechanism the kernel/userland split rests on: moving a command out
of the kernel means writing it as a program and adding its name to
`USER_PROGS`, nothing else. `help` lists both categories and reads the second
one off `/BIN` rather than from a hardcoded list, so it cannot drift.

**Every program is a file, and only a file.** Until v0.8 the programs a
person types also travelled as multiboot modules, one each, because a
machine that cannot read its own boot medium had no other way to get them;
`exec` ran one by name. That covered programs and nothing else, and once
fonts, pictures, texts and settings became files too, the bootloader had to
bring the whole volume instead: stage 2, GRUB and `make run` all hand the
kernel one module named `ramdisk`, a copy of the volume, and a kernel that
cannot reach the real disk mounts the copy as `ram0` (see *Booting without
GRUB*). So a typed name always means `/BIN/NAME.ELF`, on whichever device
the volume came from, and the module table, `exec` and the module area are
gone.

```sh
make user      # builds build/hello.elf and every other program
make run       # attaches the disk image, and passes the RAM disk via -initrd
make run-iso   # GRUB passes the RAM disk with a module line
make bootdisk  # stage 2 reads the volume off the disk and passes it itself
```

`/BIN` holds every program in `USER_PROGS` — the Makefile's own list and
the `mk/*.mk` fragments that add to it: the commands, the desktop and its
apps, the test programs `fdtest`, `fstest`, `proctest`, `ttytest`,
`ptytest`, `socktest`, `listentest`, `sshtest`, `nltest` and `fputest`,
which print `OK` when every check held and run in every smoke test,
`termtest`, the Terminal's test picture, `gfxtest` for the font, picture and text files,
and `wdemo`, the program with a window of its own.

The commands are ordinary POSIX programs, and since they moved onto the file
descriptors they take long names, subdirectories and paths relative to the
working directory. Each one's header comment says what it does and why; in
short:

- `ls [PATH...]` lists the working directory, or each path — a directory as a
  listing, a file as a row of its own — sorted by name without regard to
  case, because FAT ignores case as well and a strict byte order would
  separate names the filesystem considers the same.
- `cat [FILE...]` prints each file in turn, or standard input until Ctrl+D
  (`-` names it too). On the console it lets printable ASCII, `\n` and `\t`
  through and shows everything else as a dot, and a trailer counts what was
  not shown: an ELF printed verbatim would walk the cursor back over the
  shell's screen. Anywhere else its output is the bytes, unchanged.
- `rm [-f] FILE...` removes each file and reports it with its size, the one
  number that tells the right `NOTE.TXT` from the wrong one. It does not ask
  first, and it has no `-r`.
- `cp SOURCE DEST` and `cp SOURCE... DIRECTORY` copy, and refuse a
  destination that exists. The guard is `O_CREAT | O_EXCL` on the open, so
  nothing can slip in between a check and the create, and it is also what
  stops a copy of a file onto itself however differently the two names are
  spelled.
- `sh` is the shell of the Terminal and of an SSH login: pipelines,
  redirections, `&&` and `||`, variables, a line editor with history and
  Tab completion ([docs/terminal.md](docs/terminal.md)). The kernel's own
  shell stays on the full-screen console, for when nothing else works.
- `ssh`, `sftp`, `sshkeygen` and `sshd` are in *SSH* below.
- `fetch [-i] [-k | -A FILE] [-o FILE] URL` is in *HTTPS* below. With `-o`
  it writes the body of a 200, and only of a 200, to a file that must not
  exist yet, and a key press stops a transfer in any phase but the name
  lookup.

The commands that left the kernel shell in v0.9 — `ps`, `df`, the network
and device commands, and the new `kill`, `mkdir`, `rmdir`, `mv`, `uname`,
`sysconf` and `date` — are in [docs/commands.md](docs/commands.md).

A program is a static ELF32 built separately from the kernel, against newlib
— see `user/` and *The C library and the system calls* below. Its entry point
is `crt0`, which calls `main(argc, argv, envp)` and passes the return value to
`exit()`, which runs the `atexit` handlers and flushes stdio, so a utility is
just a `main()`.

newlib's `printf` is the whole of C's, field widths and `%f` included. The
kernel's own is not, and two things about it are worth knowing: it has **no
field widths**, which is why the kernel's shell pads columns by hand, and it
skips a conversion it does not know silently — and because the skipped
argument is never fetched, *every later* `va_arg` reads from the wrong place.
`printf("%02x", v)` inside the kernel prints a piece of the format instead of
the number, and every conversion after it is one argument off.

Arguments live **on the user stack**, not in kernel memory. The loader writes
the strings, the `argv` and `envp` arrays, the pointers to them, `argc` and a
fake return address into the top of the program's stack and points `esp`
below them, which is exactly the frame a cdecl
`_start(int argc, char **argv, char **envp)` expects. A per-task argument
buffer in the kernel would have been 64 tasks' worth of `.bss` in a kernel
being actively shrunk.

The loader walks the `PT_LOAD` program headers page by page rather than
segment by segment, because segments are not page aligned: the tail of one
and the head of the next can share a page. It maps a segment read-only
unless `PF_W` is set, zeroes the `.bss` part beyond `p_filesz`, and refuses
anything that would land at or above `KERNEL_VIRTUAL_BASE`.

### What a program gets

Enough to port C code to, which is what a web browser needs first.

**A heap.** `brk` moves the end of a program's data, and newlib's `malloc`
sits on it through `sbrk()` in libtomatos: blocks 16-byte aligned, so SSE
code can use what it returns, and `NULL` when the kernel says no. The kernel
maps the pages at once — there is no demand paging — and keeps 2 MiB that no
program is given, so one that allocates until it is refused leaves the kernel
room to clean up after it.

**64 KiB of stack** with an unmapped guard page below it, where there used to
be one 4 KiB page. A TLS handshake alone keeps more than that on the stack.

**Its memory back when it ends.** A `reaper` task frees an exited program's
address space at once — stack, heap and page tables — instead of whenever its
task slot happened to be reused, which with heaps of tens of megabytes would
have been a leak in all but name. Pages a program maps without owning them
(the framebuffer, a window's pixels, the shell's demo pages) carry a software
bit, `PAGE_NOFREE`, that keeps them out of it, and a task that has exited can
no longer be started or suspended again.

**Floating point.** The kernel saves every task's x87 and SSE registers at
every switch — `FXSAVE`/`FXRSTOR`, eagerly: two instructions per switch and
no lazy fault path — so programs and newlib are built with
`-msse2 -mfpmath=sse` and a `double` is as safe as an `int`. The kernel
itself stays `-mgeneral-regs-only`, and the build fails if `objdump` finds a
single FPU or SSE instruction in `kernel.elf`: one would silently change the
registers of whichever program it interrupted. `fputest` runs two copies of
itself that fill every register, sleep, and check that nothing moved. There
is no AVX; that would need `XSAVE`.

**Random numbers.** `getrandom` hands out bytes from a ChaCha20 generator in
the kernel; `getentropy()` reads it, and newlib's `arc4random()` seeds itself
from that. The generator is seeded from `RDRAND` where the processor has it
and from the timing of timer, keyboard, mouse and network interrupts
everywhere. TCP's initial sequence numbers and DNS query IDs come from it as
well. Under QEMU without `RDRAND` that is jitter entropy: good enough for
session keys in a hobby system, not a certified generator.

**A faster screen** on real hardware: the framebuffer is mapped
write-combining through the PAT (entry 1 reprogrammed from write-through)
where the processor has one, and uncached as before where it does not. Under
QEMU's TCG that changes nothing; on a real graphics card it is several times
the blit rate.

**A C library**, all of newlib, and the POSIX calls under it: files and
directories, processes, a terminal, sockets and windows. The next sections are
an overview of each, and the files in `docs/` have the details.

### The C library and the system calls

Every program is built against **newlib 4.6**: stdio with `FILE *` and
`printf("%f")`, `malloc`, libm, `qsort`, `strftime` with time zones, wide
characters, `setjmp` — the parts of a C library ported code reaches for
first. newlib suits a system like this one because its generic `i686-elf`
target leaves the operating system out entirely: wherever it needs one, it
calls a function with the plain POSIX name — `read`, `write`, `sbrk`,
`gettimeofday` — and expects somebody else to define it. That somebody is
`libtomatos`:

```
your program     main(), compiled against newlib's headers
crt0             user/lib/crt/crt0.c: _start, environ, constructors, exit()
newlib           libc.a and libm.a, built from source by tools/build-newlib.sh
libtomatos.a     user/lib/tomatos/: read(), open(), sbrk(), socket(), poll() ...
the kernel       int 0x80, numbers and structures in abi/tomatos/abi.h
```

libtomatos defines newlib's missing functions on the kernel's calls, and adds
the POSIX ones the generic target does not have: directories, `poll` and
`select`, `termios`, `posix_spawn`, sockets, `getaddrinfo` — and `twin`, the
small library for a window of one's own. Most of them are a single system
call, because the kernel's constants *are* newlib's — the `errno` values,
`O_*`, `S_IF*`, `CLOCK_*`, the wait status encoding — and Linux's where newlib
has none (sockets, `poll`, `termios`, the `ioctl` numbers). There is no
translation table to fall out of step, and `user/lib/tomatos/abi_check.c`
checks at compile time that the two sides agree. The headers newlib's target
lacks (`<sys/socket.h>`, `<netdb.h>`, `<poll.h>`, `<termios.h>` and a few
more) are in `user/libc-include/`.

TomatOS's own interfaces have their headers under `user/include/tomatos/`.
`sys.h` holds one inline `int 0x80` wrapper per call — `tos_open()`,
`tos_read()` and so on — which return the kernel's answer unchanged and set no
`errno`, for code that wants exactly that, as the test programs do, and for
the calls only the desktop makes. `twin.h` is the window library, `gfxlib.h`
the drawing library, `tk.h` the theme and app loop the desktop's apps share,
`conf.h` and `strtab.h` the readers for settings files and translated texts,
and `http.h` and `tls.h` the two libraries under `fetch`.

The contract with the kernel is **one header**, `abi/tomatos/abi.h`, which
the kernel and every program include, and which holds call numbers,
structures and constants and nothing else. Until v0.7 the kernel and the
programs each kept their own copy of every number and structure, in step by
hand. The reason was a good one — a program must never be able to include a
kernel header and reach kernel internals — and it still holds, since that
directory contains only the contract; what changed was the size of the
contract, some sixty calls and a dozen structures, and two hand-kept copies of
that many layouts are a mistake waiting for the day one side gains a field.
Everything in it is prefixed `TOS_`, so it never collides with newlib's names
for the same things.

**There is no `i686-elf-gcc`.** The host's `gcc -m32` builds newlib and the
programs, with three corrections in `mk/newlib.mk` and
`tools/build-newlib.sh`: the macros that announce Linux are undefined, because
newlib's headers believe them and change structure layouts; `-nostdinc`,
because glibc's headers describe the host; and the hardening defaults of
Ubuntu's gcc are switched off, because the stack protector reads its canary
from `%gs` and a TomatOS program has no `%gs`. Every function is a section of
its own and the linker drops what nothing calls, and the programs are
stripped — the symbol tables are a third of a small program's file, and
every byte on the volume is a byte stage 2 reads into the boot RAM disk.
`build/debug/<name>.elf` keeps the symbols for gdb. The small commands —
`hello`, `ls`, `cat`, `rm`, `cp` and most of those in `mk/cmds.mk` — print
with newlib's integer-only `iprintf()`, which leaves out the floating point
formatter and the 22 KB it costs.

#### Writing a program

A program is a directory under `user/`, and every `.c` file in it is part of
it:

```c
/* user/greet/greet.c */
#include <stdio.h>
#include <time.h>

int main(int argc, char **argv)
{
    time_t now = time(NULL);

    printf("Hello, %s. It is %s", argc > 1 ? argv[1] : "world", ctime(&now));
    return 0;
}
```

Its name goes into a list, either in the Makefile or from a fragment of its
own under `mk/`, which the Makefile reads in sorted order after its own
lists:

```make
# mk/greet.mk
USER_PROGS += greet
```

Then `make bootdisk` — or `make run`, which builds the disk it attaches — puts
it on the volume as `/BIN/GREET.ELF`, and `greet you` at the prompt prints the
local time, because every program's environment carries the `TZ` rule the
kernel's clock follows — the `timezone` setting. The name may be longer than
eight characters: the shell finds `/BIN/<name>.ELF` by its long name as
well, in any case. There is nothing more to do for a machine that cannot
read its own disk: the program is on the volume, and the volume reaches such
a machine as the boot RAM disk. A program that draws or speaks HTTPS names
the library it needs in `USER_LIBS_<name>`, as `mk/apps.mk` does for the
desktop and its apps and `mk/net.mk` for `fetch`.

What newlib and libtomatos support, what they do not — no `fork`, no signal
delivery, no threads, no locales but "C", no servers, pipes or links yet — the
compile flags and their reasons, and how to port a program are in
[docs/libc.md](docs/libc.md).

#### The system calls

A call is `int 0x80` with the number in `eax`, up to five arguments in `ebx`,
`ecx`, `edx`, `esi` and `edi`, and the result in `eax`. The numbers come in
blocks, one per part of the system, with room left in each so that a call
added later lands next to its relatives:

| Numbers | What | Described in |
|---|---|---|
| 40–59 | files, directories and descriptors (60 reserved for `pipe`) | [docs/files.md](docs/files.md), [docs/processes.md](docs/processes.md) |
| 64–69 | processes and time | [docs/processes.md](docs/processes.md) |
| 70–75 | carried over from v0.7: exit, getpid, brk, getrandom, sysinfo, fsinfo | `abi/tomatos/abi.h` |
| 80–88 | sockets and the name lookup (89–91 reserved for servers, 92–95 for UDP) | [docs/sockets.md](docs/sockets.md) |
| 96–101 | windows for programs | [docs/windows.md](docs/windows.md) |
| 102–106 | carried over from v0.7: the screen, the input and the console mirror, for the desktop | *A desktop in ring 3* below |

A result of zero or more is success, and a negative one is `-errno`, with
newlib's values — so libtomatos turns it into `errno` and `-1` with a
negation and nothing else. The calls carried over from v0.7 have new numbers
for exactly that reason: they used to answer private error codes, and now
every call a program makes follows one convention. Every call below 40 —
the v0.7 set, including the files by path and offset and the network
handles in a table of the kernel's own — is **retired**. Those numbers
answer -1, which was ENOSYS to the programs that used them, and are never
given to another call, because a v0.7 program making one would then have
its arguments read as something else.

### Processes and the terminal

**There is no `fork()` and no `exec()`.** A TomatOS process cannot copy
itself; a program is started from a file by the kernel, with
`spawnv(path, argv, envp, opts)`. That is all `posix_spawn()` needs, so
libtomatos builds `posix_spawn()` and `posix_spawnp()` on it, and
`posix_spawnp()` also finds `hello` as `/BIN/HELLO.ELF`, as the shell does.
The child inherits every descriptor not marked close-on-exec, at the same
numbers, and the spawn can install three of the parent's descriptors as its
0, 1 and 2 — which is exactly what the file actions `adddup2` and `addopen`
on 0 to 2 ask for. Anything the kernel cannot do is refused with `ENOTSUP`
before anything is started, never quietly ignored.

**Descriptors follow the POSIX model.** A program has up to 32. Each points at
an open file description, which holds the position and the flags, so `dup()`
and inheritance share a position — a parent and a child writing to one file
interleave rather than overwrite — and two separate `open()` calls do not. A
description goes away with its last descriptor, in whichever program that is:
only then does a socket send its FIN or a window close.

**`waitpid()` takes an exit record, not a zombie.** When a program ends,
however it ends, the kernel writes a record into its parent and wakes it;
nothing of the child stays in the task table. A parent keeps the last eight,
so one that never waits loses old answers and nothing else. The status uses
newlib's encoding: `exit(n)` is `WIFEXITED` with `n`, and a program that ended
otherwise is `WIFSIGNALED` — `SIGINT` for Ctrl+C in the Terminal, `SIGSEGV`
for a page fault, `SIGFPE` for a division by zero, and for `kill()` the signal
it was sent. **`kill()` ends a program** — or since v0.10 a whole process
group, `kill(-pgid, sig)` — and that is all a signal does here:
nothing is delivered asynchronously, no handler runs on behalf of another
program, and no call is interrupted, so there is no `EINTR`.

**A program starts with an environment.** Arguments and environment are on
its stack, as above, and a program the shell starts gets `PATH=/BIN`,
`HOME=/`, `TERM=tomatos` (`xterm-256color` in the Terminal), and `TZ` and
`LANG` from the settings — the very
TZ string the kernel's own clock follows, so `localtime()` in a program and
the desktop's menu bar agree. crt0 asks the kernel for `TZ` and `LANG` when
a program was started without them.

**The console is a terminal** with a line discipline, `src/kernel/tty.c`. In
canonical mode, the default, a line is edited before a program sees it —
Backspace, Ctrl+U, Ctrl+W, and Ctrl+D for the end of the file — and echoed.
`tcsetattr()` and `cfmakeraw()` switch to raw mode, where `VMIN` and `VTIME`
decide when `read()` returns, as POSIX describes them; that is how `fetch`
sees a single key press while it waits. Enter is taken as the carriage return
a real terminal sends and turned into `'\n'` by `ICRNL`, so a program that
switches `ICRNL` off sees `'\r'` for Enter, as ported software that reads raw
keys expects. The console's settings go back to the defaults when the
program that changed them ends, however it ends — a program that crashes in
raw mode cannot leave the next one without echo and the shell without
Ctrl+C.

**Since v0.10 the console is one terminal of many.** Each pseudo-terminal —
`openpty()`, a master for the program that plays the screen and a slave for
the programs that run on it — has a line discipline of its own, the same
code as the console's. The Terminal and `sshd` run `sh` on one. A shell
puts each job into a **process group** of its own and makes it the
terminal's foreground group, so Ctrl+C ends the job and not the shell, and
closing the master hangs the session up. **Pipes** (`pipe()`, a 4 KiB ring)
connect the jobs of a pipeline.

**`poll()` waits on any mix** of files, the console, sockets and windows, up
to 64 at once, and `select()` is built on it. It needed one thing the rest of
the kernel does not. Everywhere else a waiter tests its condition with
interrupts off and then blocks, so no wake can fall in between; `poll()` asks
sockets, which sit behind a lock that may sleep, so it has to ask with
interrupts on. It reads a global count of wakes first, asks every descriptor,
and blocks only if the count has not moved since — any wake in between sends
it round again.

**Two clocks**, both in milliseconds: `CLOCK_MONOTONIC`, the time since boot,
which never steps, and `CLOCK_REALTIME`, read from the RTC once and then
carried forward by the timer tick, because reading the RTC on every call would
be slow and would give a clock that moves once a second. The two are compared
at most once a minute and re-based only when they are more than two seconds
apart.

All of it, with the limits and the reasons, is in
[docs/processes.md](docs/processes.md).

### Disk and filesystem

`src/drivers/block/ata.c` talks to ATA/IDE drives with programmed I/O and LBA28 — no DMA,
no PCI enumeration, no interrupt handler; the driver polls and masks the
drive's interrupt. On top of it `src/fs/blockdev.c` presents a sector, whatever the hardware,
and `src/fs/fat.c` reads and writes FAT12, FAT16 and FAT32 volumes, long
names and subdirectories included.

`make disk` builds a 32 MB FAT16 image with mtools from the staging tree —
the programs and everything under `sysroot/` — and the run targets attach it
as a hard disk. `df` shows what was mounted and from which device. The
volume is laid out for updates:

```
/BIN      the programs
/SHARE    what ships with them: DOCS, FONTS, IMAGES, LANG/EN and LANG/DE,
          APPS, TLS -- replaced whole by an update
/ETC      the user's settings, which an update never touches
```

Every name on it is upper-case 8.3, so a volume written by the build reads
the same under any FAT driver.

Two details worth knowing about FAT. The type follows from the **data
cluster count** (below 4085 is FAT12, below 65525 FAT16), never from the
type string in the boot sector — that field is advisory and often wrong. And
the root directory of FAT12/16 is a fixed area behind the FATs, not part of
the cluster chain, unlike every subdirectory.

### Files, directories and long names

A program reaches the disk the way a POSIX program does: it opens a path,
reads, writes and seeks the descriptor it gets, lists a directory with
`opendir()` and `readdir()`, and has `mkdir()`, `rmdir()`, `rename()`,
`unlink()`, `ftruncate()`, `fsync()` and `stat()`. A path is up to 1024 bytes,
absolute or relative to the program's **working directory**, and the kernel
normalises it before FAT sees it — `.` dropped, `..` taking the component
before it — which is purely lexical, because there are no symbolic links that
could make `a/b/..` mean anything other than `a`. The working directory is a
string kept with the process, not something held open; a spawned program
inherits it, and one started by the shell starts in the shell's own, which
`cd` sets.

**Long names are read and written.** At the system call interface a name is
UTF-8, on the disk it is UTF-16, and `fat.c` converts both ways. Lookups
ignore case and creation keeps it: `Readme.TXT` opens `README.txt`, and a file
keeps the spelling it was created with. A name that is valid 8.3 and in one
case per part — `hello.c`, `README.TXT` — is stored as an 8.3 entry alone,
with the two bits Windows NT keeps in that entry to say which part is lower
case, because a long name costs at least one more directory entry and the
root directory of FAT12 and FAT16 cannot grow. Every other name gets its long
name entries and an 8.3 alias built the way Windows builds one, so
`Ein langer Name.txt` is also `EINLAN~1.TXT`, and a lookup matches either.
The judge of all that is not our own tests: the smoke test has mtools read
back a long name the kernel wrote, and then hands the volume to `fsck.fat`.

**Every open file is one node.** All opens of the same file share one node in
`fat.c`, found by where the file's directory entry sits on the disk, and the
node holds the size and the first cluster — so a write through one descriptor
is visible at once through every other, in every program, and in `stat()`,
and no cached size can disagree with what somebody has just written. The node
also remembers the cluster the last access reached. Before it did, every read
or write at position *p* walked the cluster chain from the start to *p*, so
reading a file of *n* clusters front to back cost about *n*²/2 lookups — and
the program loader, which reads a program in pieces, paid that on every
start. Sequential I/O now costs one lookup per cluster. The same key is why an
open file cannot be removed or renamed (`EBUSY`): were its entry deleted, the
next file created in that directory could take its place, and the open node
would then write into somebody else's entry.

**Timestamps.** FAT keeps local time with no zone, to two seconds. The kernel
stamps a file with its own local time, in the zone of the `timezone`
setting, and `stat()` converts the stamp back to UTC with the same rule, so
`localtime(&st.st_mtime)` in a program shows what the desktop's clock showed
when the file was written. `st_ctime` is the creation time: FAT keeps no
status-change time, and of the three times it does keep, the creation time
is the one that would otherwise be lost.

There is no journal. What protects the volume is the order of the writes —
the directory entry is the commit point (see *Writing to the disk*), and a new
name's long entries go out before its 8.3 entry — so a power cut leaves at
worst clusters that belong to nobody, long name entries with no 8.3 entry
behind them, which every driver ignores, or a file with two names after an
interrupted rename, never one with none.
[docs/files.md](docs/files.md) has the rest: every flag and error, what
`stat()` reports field by field, how `rename()` maps onto FAT, and the limits.

### A desktop in ring 3

TomatOS boots into a desktop modelled on macOS: a slim translucent **menu
bar** along the top — the tomato menu, the frontmost app's name and its File,
Edit, Window and Help menus, and on the right the keyboard layout, the network
and the clock — a **dock** along the bottom, and windows with traffic lights,
rounded corners and soft shadows, under a pointer drawn after the Mac's. The
menus are real dropdowns; the network one says which card there is and what
address it has, the clock opens the Clock.

The apps are the ones a small machine can honestly offer:

| App | What it does |
|---|---|
| Files | The startup disk as a list, into its subfolders and with long names — back and forward, a sidebar of places, folders first and then names in order regardless of case, size and kind (by the last extension), a status bar with the count and the free space. Read only. |
| Calculator | The four operations, ±, %, operator precedence, nine digits, keyboard and mouse. |
| Clock | The time with seconds, the date, the time zone, the uptime. |
| Activity | Memory, tasks, uptime, the pointer, and the programs using the most memory. |
| Welcome | How the desktop works. It is the window the desktop opens with. |
| About TomatOS | Version, processor (from `cpuid`), memory, screen, startup disk, network. |
| Terminal | An xterm-like terminal with `sh` on a pseudo-terminal: colours, cursor addressing, the arrows and F-keys, 1000 lines of scrollback, as many windows as you like. The icon at the right-hand end of the dock; the console's own output is *Console Messages* in the tomato menu. |

The desktop is `gui`, `/BIN/GUI.ELF`, and since v0.9 **every app is a
program of its own** — `files`, `calc`, `clock`, `activity`, `about`,
`welcome`, and since v0.10 `term`, in `/BIN` — with a window from the kernel like any other
program's, drawn with `libtk` (`user/lib/tk`, `<tomatos/tk.h>`), the theme
and event loop they share with the desktop. An app that crashes takes only
its own window with it, each can be typed in the Terminal like a command,
and a new one needs no change to the desktop: the dock is the `dock` line of
`/ETC/DESKTOP.CFG`, and each app's name, icon and place are in
`/SHARE/APPS/<ID>.APP`. Until v0.8 they were all compiled into `gui`, which
carried every font and picture besides. [docs/desktop.md](docs/desktop.md)
has the files, the dock and how to add an app.

The shell starts the desktop by itself once it is up, if the console is on a
framebuffer — or whatever the `autostart` setting names instead.
**Ctrl+Shift+Backspace** (or *Return to Console* in the tomato menu) ends it
and every app with it, and gives the console back with its scrollback intact; `gui` at the
prompt starts it again, `gui -l de` starts it and its apps in German and
`gui -t` with the Terminal open. Tab brings the next window forward; Escape belongs to the window in front
(until v0.10 it left the desktop, which took it from vi over ssh). Text
mode never starts it, so `make run` and a shift-held boot go straight to the
prompt, and so does `nogui` on the kernel command line — the ISO's GRUB menu
has a second entry with it.

Any program can put up a window of its own on it, and the desktop shows
it through four more calls that only the holder of the
screen may make — see *Windows for programs* below.

The kernel's part is three calls for the screen and the input, plus one the
menu bar's network item, Activity and About read the machine's figures with
(beside `kinfo()`, the call the v0.9 commands read the kernel with), all
from `<tomatos/sys.h>`:

```
tos_fb_map(&info)          take the screen; address, geometry and pixel format
tos_fb_unmap()             give it back, the kernel repaints its console
tos_input(&ev, ms)         the next keyboard or mouse event, blocking
tos_sysinfo_get(&si, n)    memory, heap, tasks, network, version
```

The clock in the menu bar needs no call of its own any more: it is `time()`
and `localtime_r()` from the C library, with the `TZ` rule every program's
environment carries.

**`tos_fb_map` is the first call here that puts hardware into a ring 3 address
space.** What comes back is a window onto the graphics card: writes change the
monitor immediately, there is no clipping and no compositing, and a program
holding it can draw anywhere. That is the point. What it must not be able to
do is reach anything else, and the guard that matters is that the physical
range has to lie **above the RAM the frame allocator knows about** — a
"framebuffer" overlapping RAM would put kernel memory into a user half with
`PAGE_USER` set. The caching flags are deliberately identical to the kernel's
own mapping of the same frames, because two mappings of one device with
different cacheability is architecturally undefined.

It is an **ownership transfer**, not just a mapping. The kernel's console is on
that screen too, so `fbcon_suspend()` takes it and `fbcon_resume()` gives it
back with a full repaint; a second caller gets `EBUSY`. The console keeps
its shadow buffer up to date while suspended, so everything printed meanwhile
appears in order afterwards — verified by counting colours in a screenshot:
during a suspension the image contains exactly the three colours the other
program drew and zero console pixels, despite 120 lines being printed.

**Releasing on death is not optional.** A program that crashes must not leave a
screen nobody repaints, so the release happens on a normal exit, on a page
fault, on `taskmgr -k` and on pid reuse — all four confirmed on screen, with
the console and its full boot log back each time.

Keyboard and mouse share **one** event queue, because a program with a pointer
and a keyboard has to wait for whichever comes first, and when the desktop was
written this kernel could not wait on two things at once. `poll()` can now;
the desktop still waits in `tos_input()`, which the kernel also wakes when a
program's window has something to report.

#### The shell runs beside the desktop

*Since v0.10 the Terminal runs `sh` on a pseudo-terminal
([docs/terminal.md](docs/terminal.md)). What follows is how the kernel's
shell still runs beside the desktop, and what the tomato menu's* Console
Messages *shows.*

The shell waits for a program it started — 30 seconds at most, then it goes
back to its prompt and leaves the program running — **except for one that
takes the screen or puts up a window**: from the moment the desktop has the
framebuffer, the shell stops waiting for it, prints its prompt and goes on
reading. Not from the keyboard, which is the desktop's, but from the
desktop's **Terminal**:

```
tos_con_read(&pos, buf, len)   what the console printed after pos
tos_con_write(keys, len)       keys for the console; the screen's owner only
```

Everything the console prints also goes into a 32 KiB ring as a byte stream —
the text in CP437, `\n \r \b \t`, colours as `ESC [ fg ; bg m`, a cleared
screen as `ESC [ 2 J ESC [ H` — and the Terminal is a small emulator for
exactly that: an 80-column grid with its own wrapping, the console's sixteen
colours, its 8x16 font, 1000 lines of scrollback and a scroll bar. It reads
from the start of the ring when it opens, so the first look shows the boot.
Its keys go to the console with `tos_con_write`, into a queue that the
console's `getch()` reads instead of the keyboard while somebody else has the
screen; the shell echoes them, and the echo comes back through the stream.

When the desktop ends, the console's reader is handed a Ctrl+R, and the
shell prints its prompt and the half-typed line again on the console. `gfx`,
which takes the screen itself, says "the desktop has the screen" while the
desktop has it.

#### Redrawing is the whole problem

Moving a window exposes what was behind it, and that — not drawing — is what a
window system is about. `gui` keeps no saved pixels of the scene anywhere, not
even under the pointer: for each damage rectangle it sets a clip window and
repaints the *entire* scene into it — wallpaper, desktop icon, windows bottom
to top, the dock, the menu bar, an open menu, the dock's tooltip, the pointer.
Every painter asks first whether its box meets the clip at all, so a damage
rectangle the size of the pointer costs the pointer and whatever is under it,
not a screen. The exposed area is repaired without anything having to know it
was exposed.

**Damage rectangles are not an optimisation here, they are the difference
between usable and not.** Measured in the slowest place this runs — QEMU
interpreting x86 inside a Docker container on an Apple-silicon Mac — a copy
of the whole 1920x1080 screen takes 10 to 12 ms and a repaint of all of it
17 to 32 ms, depending on how busy the host is, while the cheapest real frame — the pointer moved and
nothing else — is 3332 bytes. One session of opening, dragging, zooming and
typing came to 185 frames and 13 MB copied in 150 ms, where flushing the whole
screen every frame would have moved 1.5 GB. Damage is coalesced until the
event queue runs dry or a 16 ms budget expires, so a drag burst becomes frames
rather than one blit per mouse packet.

What a change damages is a window's whole *footprint* — the frame plus the
reach of its shadow on every side — or the shadow leaves a ghost on every
move. Hit testing walks the Z order **top down** and stops at the first window
containing the point, and raising happens *after* the hit is decided — raising
first would change the answer. Raising damages two footprints, not one: the
window coming forward, and the one that *was* in front, which does not move
but is drawn differently once it is no longer active. A screenshot caught
exactly that bug in the first version, as half a title bar in the old colour,
and caught it again in this one when opening a window from the dock asked who
had the focus only after the new window was already on top — the old one kept
its coloured traffic lights everywhere outside the new window's shadow.

The back buffer is 8.3 MB of `.bss`, and so is a second one holding the
wallpaper already scaled to the screen, with the menu bar's tint baked in;
repainting the desktop under a damage rectangle is then a row copy. That is
right rather than merely available: `exec.c` allocates a frame per page and
zeroes everything past `p_filesz`, so it costs nothing on disk and arrives
already cleared. QEMU gets 64 MB by default for this reason.

#### Pixels, in integer arithmetic

This was written when user programs had no floating point at all, and it
stays integer arithmetic because that is still the fast way per pixel. The canvas is always
XRGB8888 whatever the screen is — one pixel format for every blending routine
— and `gfx_blit()` is a plain copy on a 32-bit screen and converts row by row
on a 15, 16 or 24 bit one. Blending does red and blue in one register and
green in another and divides by 255 as `(x + 1 + (x >> 8)) >> 8`. Rounded
rectangles are anti-aliased from corner coverage supersampled 8x8 and cached
per radius; circles — traffic lights, calculator keys, the dock's dots — are
rounded rectangles with the radius at half the width. Shadows are the product
of two smoothstep ramps and are never painted under the window that casts
them. Pictures are premultiplied ARGB.

The **Calculator** gets the same treatment and is better for it: numbers are a
decimal mantissa in a 64-bit integer and a power of ten, so 0.1 + 0.2 is 0.3
and not 0.30000000000000004, and 1/3 shows 0.333333333. 64-bit division is a
call into libgcc; when this was written libgcc was not linked and a
shift-and-subtract helper did it, and now that every program links libgcc,
`/` and `%` are what they look like.

#### Faces and pictures are generated once, and shipped as files

The text is **Inter 4.0** (SIL Open Font License 1.1, the licence is in
`/SHARE/FONTS/LICENSE.TXT`) in eight faces from 11 to 48 pixels, rendered to
8-bit coverage at eight times the size and box-filtered down — which is what
macOS's unhinted rendering looks like; rendering at the final size with
FreeType's hinting snaps the capitals a pixel taller and the text reads as
Windows. Glyph advances are kept in 1/64 pixel, so spacing does not drift
along a line. Text is UTF-8, Latin-1 plus the dashes, quotes, arrows and the
ellipsis a long file name is cut short with.

The pointer, the dock icons, the tomato, the drive, the file icons, the
traffic-light glyphs and the wallpaper are all drawn by
`tools/gen-assets.py` from shapes in code — nothing is copied from anywhere.
The output is committed, so building needs neither Python nor Pillow; `make
assets` regenerates it (it downloads the pinned Inter release once, checked
by SHA-256) and `make assets PREVIEW=dir` also writes contact sheets to look
at.

**Since v0.9 the faces and the larger pictures are files**, `/SHARE/FONTS/*.TFN`
and `/SHARE/IMAGES/*.BMP`, rather than C arrays linked into every program
that draws. As arrays they were some 350 KB of the desktop's 500, and with
the apps about to become programs of their own each would have carried
another copy; as files a program pays for a face when it draws with it, and
an update replaces them without rebuilding anything. Only what a program
must draw with no volume at all stays compiled into libgfx — the pointer,
the window-chrome masks, the 16 px file icons — and a face that is missing
or broken falls back to an 8x8 bitmap font scaled to its size, so a broken
install still draws, and says which file it could not use.
[docs/graphics.md](docs/graphics.md) has the file formats, every check the
loader makes and the fallbacks.

#### Two languages, and room for more

Every string the desktop and its apps show is a line in a text file,
`/SHARE/LANG/EN/<DOMAIN>.TXT` and `/SHARE/LANG/DE/<DOMAIN>.TXT`, and so are
the date (`Wed 9 Dec 21:52` against `Mi. 9. Dez. 21:52`), the decimal
separator and digit grouping (`1,234.5` against `1.234,5`), and the size units
(`37 bytes` against `37 Byte`). A language is a directory of files rather than
a column of C. English is also compiled in, generated from the English files
at build time, so a program always has its words even with no file at all;
another language is read from its file, one key overriding one text, and a
translation whose `printf` conversions differ from the English text's is
refused rather than allowed to crash the program. The language is the
`language` setting, `LANG` in the environment, or `gui -l de` for the desktop
and every app it starts — with the Mac's own German words, *Ablage*, *Im Dock
ablegen*, *Einsetzen*. No layout assumes a width: every menu title, menu and
button is measured in the language it is drawn in, and windows whose height
depends on their text size themselves to it.

#### The mode is negotiated, not chosen

The same binary lands at 1920x1080 on one machine and 640x480 on another.
`vbe_res_table` in `boot/vbe.inc` ranks six sizes and stage 2 takes the highest
the card actually reports; the Multiboot header asks GRUB for the same. Nothing
matches on a VBE *mode number* — the enumeration compares the width and height
the card reports, so 1920x1080 not being a standard VESA mode costs nothing,
and a size the card does not offer is simply never scored.

Tested by starving the card: 16 MB gives 1920x1080x32, 4 MB gives
1920x1080x**16** (resolution beats depth, which is how the ranking is meant to
work), 2 MB gives 1024x768, 1 MB gives 800x600, and a Cirrus card — a different
vgabios entirely — lands on 1280x1024. None failed.

**1600x1200 is deliberately absent** although it is a standard VESA mode and
belongs there by pixel count: 1200 exceeds `FBCON_MAX_HEIGHT`, so the console
would size itself to 67 rows on a screen with room for 75 and leave the bottom
128 lines holding whatever the BIOS left. The assembler refuses the row, which
is how that was caught rather than remembered. 1600x900 takes its place.

The ranking is by pixel count, and the file says where that is the wrong
question: a 16:9 panel whose card stops short of 1920x1080 would drop to
1280x1024, a 5:4 mode a widescreen monitor stretches. 1600x900 exists for that.
What cannot be fixed by any ordering is a card offering only 5:4 modes — the
shape of the monitor is not in the VBE information at all.

**What the card offers and what the panel can show are different lists**, and
on a laptop that difference is the whole problem: an Intel VBIOS advertises
1920x1080 because the machine has VGA and DisplayPort outputs that can drive
it, while the internal panel is 1366x768 and cannot. `4F02h` succeeds, the
kernel boots perfectly, and the screen is black. So stage 2 reads the
display's EDID with `int 10h AX=4F15h` and refuses modes larger than the
preferred timing it reports. Measured: with QEMU's std VGA and 16 MB of video
memory the boot lands at **1280x800**, the EDID's own size, and the same
machine with `edid=off` lands at 1920x1080 — the pre-EDID behaviour, which is
also what a card with no EDID still gets. That is why every run target now
passes `-global VGA.xres=1920 -global VGA.yres=1080` (`QEMU_XRES`/`QEMU_YRES`
to change them): QEMU's EDID then *prefers* 1920x1080, and the boot lands
there through the same filter a real panel goes through.

That is not enough by itself, because a machine whose panel is dark is exactly
the machine most likely to be lying about its EDID. **Holding either shift key
while the machine powers on** makes stage 2 skip the mode set entirely and
hand the kernel an 80x25 text screen. It is sampled from the BIOS shift-state
byte at `0040:0017` before the kernel is even read, so it catches a key held
before the power button; it beeps, because the speaker is the only channel
left when the panel shows nothing; and the banner advertises it, because the
day it is needed there is nothing on the screen to read.

`FBCON_MAX_WIDTH`/`HEIGHT` in `src/include/fbcon.h` is the single place the
ceiling is written down, and its comment names the four things that have to
agree: the bootloader's table, the Multiboot request, the console's shadow
buffer, and the window system's back buffer. If one falls behind, the failure
is quiet — the console uses the top-left corner of a larger screen and the rest
keeps whatever was on it.

#### Where windows go

Each app has a home on the screen, the `place` line of its `.APP` file,
given in thousandths of the free space around it — the Clock top left, the
Calculator to the right, Activity bottom right, Files and Welcome in the
middle — so that at 1920x1080 a handful of
windows spread out instead of stacking, and on a smaller screen they still
land inside it. A window that would cover another exactly steps down and
right. After that the Terminal opens where it was closed, as on a Mac; an
app is a new program each time and starts at its home again. Zoom fills
the space between the menu bar and the dock; windows can be dragged behind
the dock but never above the menu bar. The layout was checked at 1920x1080,
1280x800 and 1024x768.

**A framebuffer needs a loader that supplies one.** `make run` does not, so
it boots to the prompt; the desktop is `make run-bootdisk` or `make run-iso`.

#### Windows for programs

For a long time the only program that could draw was the one holding the
whole screen, and the only windows were the ones compiled into it. Now any
program can have a window of its own on the desktop. The desktop still
decides where the window goes, what is in front and who gets the keys — and
no program can take it down by crashing.

**A window is memory shared by two address spaces.** The program gets a
buffer of zeroed frames, one `uint32_t` per pixel in XRGB8888, and draws into
it whenever it likes; the desktop maps the same frames read-only. When the
program says which rectangle changed, the desktop learns it from the kernel,
copies that rectangle out of its own mapping onto the screen, and posts
`TOS_EV_FRAME` once the picture is there — the program's cue to draw the next
one. So nothing is copied in the kernel, only notices and events cross, and
the desktop keeps no copy of the picture: the program's buffer *is* the
picture, and the desktop repaints from it whenever that part of the screen
needs repainting. A program that waits for `TOS_EV_FRAME` never draws faster
than the desktop can show, and a busy desktop slows it down instead of
collecting pictures nobody will see. Keys, mouse buttons, focus, the close
button and the frame notice come back through a descriptor, which the
program reads and can `poll()` together with everything else. The close
button is a request, not an order: a program with unsaved work may ask first.

`twin`, in libtomatos with its header in `<tomatos/twin.h>`, is the small
layer a program uses for that — `twin_open()`, `twin_damage()`,
`twin_next_event()`, which waits in `poll()` — with no heap and no `errno`.
`wdemo` is the example: type `wdemo` in the Terminal, or choose *New Demo
Window* from the File menu. The Terminal gets its prompt back as soon as the
window exists, so typing it twice gives two. `c` in the window makes it write
through a null pointer on purpose.

**Why a crash cannot take the desktop with it.** Either side can die at any
moment — a page fault, `kill()`, Ctrl+C — and the cleanup then runs in
another task, the reaper, in the kernel's address space. Editing a dead
task's page tables from there would write into a page directory the reaper
may free a moment later, so the rule is that **a task maps and unmaps pages
only in its own address space**. Every mapping is recorded with the task and
the space it lives in, the frames are reference-counted, and they go back to
the memory manager with the last reference, whoever drops it. The desktop's
own mapping stays valid until the desktop takes it down, and nothing in the
desktop ever pointed into the program, so it cannot tell a crash from a quit
and does not need to: the window closes, and the desktop carries on. It works
the other way round too. When the desktop ends, the windows and their
programs live on, every program is told that nobody shows its window, and the
next desktop takes them over.

A window may ask to be dark, to have a zoom button or to have no title
(`TOS_WIN_F_DARK`, `ZOOM`, `NO_TITLE`, through `twin_open_flags()`); the
kernel only passes the wishes on and the desktop decides what to make of
them — which is all the Calculator and Files needed to leave the desktop and
become programs. There are at most 16 windows with 16 MiB of pixels between
them. A program's window is in the dock only when it is
an app listed in `/ETC/DESKTOP.CFG`; every window is in the Window menu.
[docs/windows.md](docs/windows.md) has the calls, the events, the desktop's
side and a minimal program.

### USB

`lsusb` enumerates what is on the bus. The stack is in two files on purpose,
and the split is the point rather than tidiness: roughly two thirds of USB is
the same whatever silicon is underneath — resetting a port, giving a device an
address, reading its descriptors, working out what it is — and only the bottom
third, moving bytes to an endpoint, is controller specific. There are four
incompatible ways to do that, and this kernel drives the simplest: **UHCI**,
whose registers are in I/O space and whose data structures are three small
things.

A machine built in the last decade has **xHCI and nothing else**, so `lsusb`
says so rather than reporting "no USB": the kernel walks the PCI bus for
class 0C:03 and lists every controller it finds, driven or not, and `lsusb`
names an xHCI and says whose limit that is. That
distinction — no USB hardware versus USB this driver cannot speak — is what a
person actually needs.

Three things about UHCI decided the driver:

**The controller reads its own data structures by DMA**, so they live at
physical addresses, their alignment is enforced by hardware (the low bits of
every link pointer are flags, so an unaligned structure is a *different*
address), and the controller may be walking a list while it is being built. A
transfer is therefore assembled completely while nothing points at it and
published with **one naturally aligned 32-bit store** — indivisible against a
PCI master's read, so the controller sees either the old terminator or the
finished chain and never a third state.

**Three answers are not errors.** A short packet is how a device says "that is
all", and a control transfer's data stage depends on it. A NAK is how an idle
keyboard says it has nothing — 1136 empty polls returned 0 in testing, and a
driver treating that as failure reports a broken keyboard on every machine. A
STALL is how a device says it does not know a request, and enumeration
deliberately provokes one.

**It polls rather than using its interrupt**, and for a reason found by
measuring: QEMU puts the UHCI on IRQ 11 — the same line as the network card —
and `irq_install_handler()` keeps one handler per line, so installing there
would silently unhook the NIC. Fixing that properly needs a shared-interrupt
chain in `irq.c`.

Enumeration has one step that is almost always got subtly wrong, and the
reason is worth recording. Reading the device descriptor needs endpoint 0's
packet size, which is *in* the device descriptor. The answer is to ask for only
the first 8 bytes — 8 is the smallest legal packet size, so every device can
move it, and the field sits at offset 7. The lazy versions work perfectly on
every device whose packet size really is 8, which is every low-speed keyboard
and mouse: exactly the hardware one tests with.

`uhci_frames()` exists because a controller that was configured and never
started looks identical from every other angle. `lsusb` prints it as a *rate*,
because a rate has an expected value: a UHCI frame is one millisecond by
definition, so a live controller reads 1000/s and no other number.

**`make run` attaches the controller and no devices.** `USB=hid` plugs in a
keyboard and a mouse, and is not the default because QEMU then routes input to
them — and with no HID driver yet, the machine boots, shows a prompt, and
cannot be typed at. That was tried rather than assumed.

#### HID: the same keys, a different bus

`USB=hid` attaches a USB keyboard and mouse, and they work. The proof is
blunt: QEMU routes input to the most recently attached device of a kind, so
with a USB keyboard present the PS/2 one gets nothing — and before the class
driver existed, that configuration booted to a prompt that could not be typed
at. Now `lsusb` typed on the USB keyboard reaches the shell.

Nothing above the drivers learns which bus a keypress came from.
`kb_inject()` and `mouse_inject()` deliver into the same slot and the same
queue the PS/2 handlers fill, so `getch()`, the shell, the console a
program reads and the window system are all unchanged. That was the promise at the top of
`mouse.h` from the day it was written, and this is it being cashed in.

Three things about HID are not what the PS/2 equivalent taught:

**A keyboard report is a state, not an event.** Eight bytes: modifiers, a
reserved byte, and six slots naming the keys *currently held*. A press is a
usage that is in the new report and not the old one, so the previous report
has to be kept — and slot order is meaningless, so it is set membership rather
than position. All six slots holding `0x01` is not six keys but the device
saying too many are down to report, and storing that as the previous state
would make every still-held key look newly pressed afterwards: a burst of
characters on release.

**Auto-repeat does not exist.** A PS/2 keyboard repeats in hardware; a USB one
just keeps saying the key is held. Without repeat implemented in the driver, a
held backspace deletes one character and the two keyboards on one machine
behave visibly differently.

**Y is already the right way up.** A HID boot mouse reports screen
orientation, positive down; a PS/2 mouse counts up and is flipped in its
driver. `mouse_inject()` therefore takes screen orientation, and its comment
says so, because doing the flip in both places is a pointer that moves the
wrong way from code that looks identical.

Usage IDs are not scancodes — a different alphabet with the shift state in its
own byte — so the layout is a second table, and it must produce the *same*
characters as `kb.c` does for the same physical keys. That correspondence is
testable without hardware and was: 82 usages compared against the PS/2 tables
in both shift states, all equal, with the divergences (keypad `/`, the key
next to left shift) documented rather than smoothed over.

#### Two things the block layer broke, and the fixes

Both were found by the agent doing the conversion rather than by a failure,
which is the useful order.

**The write ordering had lost its guarantee.** The whole "a leak is one `fsck`
away, a cross-link cannot be repaired" argument depends on an earlier write
being *on the medium* before a later one is issued. Against ATA that held for
free — `ata.c` ends every write with a cache flush command — and nothing in
`fat.c` said so, because nothing had to. It stopped holding the moment a device
could acknowledge a write it has not finished, which is exactly what a stick
does.

`blk_ops` gained a `flush`, and it **may be null** — that is the honest answer
for a driver whose writes already land, and ATA's is null with a comment naming
the line in `ata.c` that makes it true. USB sends SCSI SYNCHRONIZE CACHE. A
device that *refuses* the command gets the same answer as a null flush, because
this CDB is zeros apart from the opcode: there is no field a device that
implements it could find illegal, so ILLEGAL REQUEST here can only mean "not
that command", whichever code a firmware picks. A refusal with no valid sense
data is an error — a device that will not say why it said no has not
established it had nothing to do. Refusals are remembered per *unit*, not per
interface, because the command is addressed to a LUN and two cards in one
reader are different media.

The flushes went where the ordering argument names a transition, not per
sector: zeros and the allocation mark before the link, data and chain before
the directory entry, the directory entry before releasing a chain, backup FAT
copies before the primary. **A failed flush stops short of the dangerous
step**, every time — never link, never commit, never release — so what is left
is always a leak and never a cross-link. On ATA the flush has nothing to do and
answers immediately, so a hard disk pays for none of it.

**And `fat.c` had no re-entrancy guard.** Against ATA that was survivable for a
reason nobody had written down: ATA never yields, it is a bounded spin, so two
tasks in the file needed an unlucky preemption. USB waits with `sleep()`, which
*blocks the task*, so the scheduler runs something else in the middle of every
sector operation. There are 24 call sites in `syscall.c` and 16 in `main.c`.

The lock is taken with interrupts off rather than with `xchg`, and that
deliberately differs from the DNS lock in `syscall.c`: that one writes the flag
and the owner in two stores, so a task preempted between them holds a lock
whose owner still reads as the previous release's value — and a sweep would
find that stale pid dead and break a lock just legitimately taken. On one CPU
`cli` makes the pair indivisible. A dead owner's lock is broken, and unlike the
DNS sweep this one also **drops both sector caches**: a task that died between
editing `fat_buf` and writing it out leaves a buffer that no longer describes
the disk, and the next task would write that abandoned edit back as current.

Two public functions called two others, which a plain flag would have
deadlocked on at the first `fat_create()`. The fix is a shell-and-body split
rather than a recursion count, on the grounds that a depth counter buys the
right to be careless about which functions are entry points — and that
carelessness is what created the calls.

**An honest limit:** a control kernel built without either fix ran the same
concurrent workloads and also came out clean, so the tests prove the lock costs
nothing and breaks nothing, not that the race bites today. `usbmsc.c` carries
its own per-bus transport lock, which removes the crudest form. What remains
are the multi-step windows the lock exists for, and none of those was made to
fail on demand.

#### Mass storage: a stick is just another disk

TomatOS mounts a USB stick and runs programs off it. `ls` loaded from
`/BIN/LS.ELF` on the stick lists the stick, and `cat /note.txt` reads a file
written on the host. With a boot RAM disk present, though, only the stick
the machine booted from is mounted — same serial, label and size — and the
copy in memory is given back; any other FAT volume would hide the system
just booted (see *Booting without GRUB*).

The piece that made that possible is not the driver but a **block layer**.
`fat.c` used to call `ata_read()` by name, which was honest while ATA was the
only way to reach a sector; a stick is reached through four layers that have
nothing in common with an IDE controller. `blockdev.h` is the join, and
`fat_mount()` keeps its signature — 0..3 still mean exactly the ATA drives they
always did.

**Device numbers are stable rather than packed**, and that is a decision: a
scheme that moved everything down to the first free slot would renumber a hard
disk because somebody plugged a stick in, and `mount 1` would mean different
things on two boots of one machine.

Three things in the transport decided the driver. **A command failure is not a
transport failure** — status 1 means the device rejected the command, which is
often the expected answer (no medium in the slot), and the way to find out why
is a REQUEST SENSE, itself another full three-phase command. **The residue
field** says how much of the promised transfer did not happen, and there are
two accounts of the same number — what the controller moved and what the device
processed — so the smaller wins and the untouched tail of the buffer is zeroed,
because otherwise a short read serves the previous sector's data. **SCSI is big
endian** where USB is little endian, and `READ CAPACITY` returns the *last* LBA
rather than the count: being off by one there is a filesystem that reads one
sector past the end.

A sector size that is not 512 is **refused rather than translated**, and the
reasoning is worth keeping: writing a 512-byte sector into a 4096-byte block is
a read-modify-write, which needs a second copy of the medium and opens a torn
write per operation, and a half-translation that reads but cannot write is a
filesystem that mounts and then fails at the first directory update. The unit
stays visible with the reason attached, so the stick does not merely fail to
appear.

The proof is a byte comparison, not an absence of errors: sectors 0, 1, the
cluster boundary at 4095/4096, and the very last sector 32767 all read
identical to the same offsets of the image file on the host, including
multi-sector reads that cross both a cluster and a transfer boundary. After
writing, the host image differs from a pristine copy in *exactly* the sectors
written and nothing else.

Deliberately absent: hubs (so one device per root port — QEMU inserts a hub of
its own once a second device is attached unless the ports are named),
isochronous transfers, and anything about USB 3, whose bus is electrically
separate and reachable only through xHCI.

### The mouse

`mouse` shows what the kernel knows about the pointer: which kind of mouse
has reported, where the pointer is, the buttons and the packet count — a
count that stays still while the mouse moves answers most questions. Until
v0.9 it was a live view in the kernel shell that took the driver's event
queue; while the desktop runs that queue is the desktop's, so the program
reads `kinfo(MOUSE)` instead and takes nothing away.

The interface in `src/include/mouse.h` deliberately says nothing about PS/2 —
no ports, no scancodes, no packet format. A USB HID driver is meant to fill the
same queue later, and everything above it should keep working without learning
that anything changed.

Three details in the device get implementations wrong, and one thing about the
controller cannot be worked out by reading anything:

**The byte stream can desynchronise.** There is no framing, so a lost or
spurious byte shifts every packet after it and the pointer flies off. Bit 3 of
the first byte is always set and is the only anchor — but it is not enough on
its own: a misaligned byte that happens to have it set (a dy of 8 to 15) slips
through, so a half-collected packet older than 50 ms is also treated as debris.
Tested by stealing one byte out of the live stream, which is exactly what a
lost interrupt looks like: two resyncs, then fifteen consecutive movements
decoded exactly.

**dx and dy are 9-bit signed**, with the sign bit in the flags byte rather than
the data byte. Treating them as signed chars works until somebody moves the
mouse quickly, and then the pointer jumps backwards.

**Y counts up and screens count down.** Inverting it in one place is the
difference between a pointer that works and one that works in half the code.

**And the one that had to be found by testing:** the 8042 answers "read
configuration" by setting the *keyboard* output flag, so it raises IRQ 1. The
keyboard handler then reads the byte and the mouse's bring-up never sees it —
the first run reported "no mouse" on a machine that has one. IRQ 1 is masked
across that step now, and every failure path restores the configuration byte,
because a driver that gives up and leaves the keyboard switched off has done
more damage than the mouse it did not find.

Overflow keeps the buttons and discards the movement: an overflowed data byte
is the movement modulo 512 with the true size known only to be at least 256, so
using it is not using a value but inventing one. The buttons in the same packet
did not overflow.

### Faster copies

`memcpy` and `memset` were byte loops from 2011. They are `rep movsl`/`rep
stosl` with an aligned destination now, which matters for a GUI blitting a
3 MB back buffer, and already mattered for console scrolling, the ELF loader
and the network stack:

| | before | after | |
|---|---|---|---|
| `memcpy`, 3 MB | 1.00 ms | 0.27 ms | 3.8× |
| `memset`, 3 MB | 0.81 ms | 0.09 ms | 8.7× |

The choice of inline assembly over a C `uint32_t` loop was made from the
generated code, not from taste: GCC 16 at `-O1` compiles the C version to a
six-instruction body with no unrolling — the byte loop with a quarter of the
iterations. There is also a hazard peculiar to a freestanding kernel, which
inline assembly removes: a C copy loop is exactly the shape
`-ftree-loop-distribute-patterns` rewrites into a call to `memcpy`, so `memcpy`
would compile into a call to itself.

Measurement settled the alignment question too. Aligning the destination or the
source costs the same; what costs 2.5× is the two sides being *mutually*
misaligned, which neither choice can fix. The destination is aligned anyway,
for the case RAM benchmarks do not contain — a copy *into* the framebuffer,
where a split store can break a write-combining burst apart and a split load
cannot.

### Graphics

`gfx` draws a demonstration picture and gives the screen back at the first
key. It is an ordinary program since v0.9: it takes the framebuffer with
`tos_fb_map()`, exactly as the desktop does, draws with libgfx, and so
answers "the desktop has the screen" while the desktop holds it.

There used to be a second path. A machine that booted in text mode was
switched to VGA mode 13h — 320x200, 256 palette entries, reached at run time
by programming the VGA registers — and the kernel drew into that through a
drawing layer of its own, with another for the framebuffer beside it. Both
layers, their 8x8 font, the mode switch in `src/video/vga.c` and the shell's
`gfx -t` and `gfx -i` are gone. Mode 13h was a one-way trip on a machine
already in a VBE mode, it was the only thing in the kernel that drew besides
the console, and a text-mode boot is now simply a machine with no screen to
draw on, which `gfx` says.

The framebuffer itself is established by stage 2 *before the kernel starts*,
and cannot be entered later: VBE is a real mode BIOS interface and is out of
reach once the kernel is in protected mode. See *The mode is negotiated, not
chosen*.

### Booting without GRUB

`make bootdisk` builds `build/tomatos_boot.img`, which carries its own boot
chain — no GRUB involved. `make run-bootdisk` boots it as a hard disk, and
`make usb-boot DEV=/dev/sdX` writes it to a stick that a real machine will
start from. [docs/booting-from-usb.md](docs/booting-from-usb.md) is the
procedure for that, written for a ThinkPad T430.

```
LBA    0        stage 1, sharing the boot sector with the FAT16 BPB
LBA    1 .. 16  stage 2
LBA   17 ..1039 the kernel, as a flat image
LBA 1040 ..     the FAT16 filesystem: /BIN, /SHARE, /ETC
```

Stage 2 and the kernel live in the volume's **reserved sectors**, the area a
FAT filesystem sets aside before its first FAT. So the boot chain finds the
kernel without a FAT reader in assembly — loading the RAM disk below reads the
BPB and scans one FAT for its last used entry, and follows no chain — and the
filesystem stays perfectly ordinary. `boot/layout.inc` is the single source of
truth for those numbers; the Makefile reads them out of it rather than
repeating them.

The boot sector also carries an **MBR partition table** at offset 446 — one
active entry, type 0x0e, starting at LBA 0 and spanning the volume. It buys
nothing that the boot chain itself needs, and it is there because many BIOSes
only offer a USB stick in the boot menu at all when it has one: that table is
what tells them to treat the stick as a hard disk rather than as a floppy or
as nothing. The awkward part, said plainly, is that the FAT boot sector *is*
the MBR here, so the partition starts at LBA 0 and contains the very sector
that describes it. `fdisk` reads the entry and prints it; `partx` and `blkid`
decline to look for a partition table on anything whose first sector is a
filesystem. Nothing in the boot path consults either.

**Stage 2 also loads the volume itself**, as the boot RAM disk. On the
machine this boot chain is aimed at, the kernel cannot read the stick it
booted from: `ata.c` speaks legacy IDE ports and a stick is not that, and the
USB mass storage driver reaches the bus through UHCI, which Panther Point and
everything since dropped in favour of EHCI and xHCI. The BIOS has no such
problem — int 13h is how stage 1 and stage 2 got there in the first place —
so `s2_load_ramdisk` reads sector 0, both FATs, the root directory and the
data area up to the last cluster in use, a few megabytes, and hands them over
as one Multiboot module named `ramdisk` at physical `0x200000`. GRUB's ISO
(`module /boot/ramdisk.img ramdisk`) and `make run` (`-initrd`) deliver the
same compact image, cut by `tools/fat-extent.sh`.

Until v0.8 only the programs made that trip, seven of them as modules out of
a module area in the reserved sectors; once fonts, pictures, texts and
settings became files, a module table could no longer carry what a machine
needs, and the whole volume has to. The kernel (`src/fs/ramdisk.c`) registers
the copy as block device `ram0`, then probes every disk it can reach. One
with the same serial, label and size *is* the boot medium — it is mounted and
the copy's memory goes back (`Boot RAM disk: hd0 is the boot volume -- N KiB
given back`). Without one the kernel mounts `ram0`, everything works, and
**changes are lost at reboot**, which the boot log and `df` both say. Stage 2
refuses a volume that is not FAT16 or would not fit rather than truncate it,
and the build refuses an image whose copy would exceed 8 MiB, because every
sector of it is a BIOS read from a slow stick.
[docs/booting-from-usb.md](docs/booting-from-usb.md) has the limits, the
messages and what to do about each.

The handover is deliberately identical to GRUB's: `eax = 0x2BADB002` and `ebx`
pointing at a multiboot info structure that stage 2 fills in itself — memory
map from `int 15h/E820`, the RAM disk module, and the framebuffer fields from
VBE. Both boot paths therefore remain available, and the kernel cannot tell
them apart.

**The reason for doing this at all:** stage 2 runs in real mode, where
`int 0x10` is available. That is the only place a VBE mode such as 1024x768
can be set — from protected mode it is unreachable without a v86 monitor.
The kernel cannot establish a high resolution mode by itself, so whoever
boots it has to.

### The framebuffer console

Booted from `make run-bootdisk`, stage 2 establishes a VBE mode — whichever
one the negotiation above settles on, 1920x1080 under the run targets' QEMU
flags — and the console renders text into it: **240x67 characters** at that
size, against the 80x25 of text mode. The boot's `Framebuffer:` line
reports the mode and the mapping.

Three things make it work:

The framebuffer is **not reachable when the first line is printed**. Paging is
on from `start.asm`, but its boot directory maps only the low 4 MiB, and a
card's framebuffer sits far outside the direct mapping — QEMU puts it at
`0xFD000000`. So the console writes into a **shadow buffer** in `.bss` from
the very first character and paints the whole thing once `vmm_map_mmio()` can
map the memory. Nothing said during early boot is lost, which is exactly when
losing it would hurt.

The page tables for that MMIO window are created **while `vmm_init()` runs**,
before any address space exists. The kernel half is shared between address
spaces at page *directory entry* granularity, so a mapping needing a fresh
page table would otherwise live only in whichever directory was active — and
the console would fault the moment the scheduler switched tasks.

**Scrolling re-rasterises from the shadow buffer** rather than moving pixels,
and only where cells actually differ. That last clause has a trap in it, and
it bit: the comparison is only valid while the screen shows what the shadow
buffer says, and the cursor is the one thing painted over a cell *without*
being recorded there. So its cell compared equal, was skipped as already
correct, and the underline stayed behind — one mark per scroll, accumulating
along the bottom row for as long as the machine ran. The cursor is taken off
the screen before the comparison now. Measured: 0.27 ms against 1.16 ms for a
pixel move at 1024x768x32 — and the real margin is wider, because moving
pixels means *reading* an uncached framebuffer. The framebuffer is never read.

### Writing to the disk

FAT is no longer read only. `fetch -o page.txt example.com` keeps what it
downloaded, `cp` copies and `rm` removes — all three are ring 3 programs in
`/BIN`. They started out on four system calls that mirrored the read side: a
path, an offset and a length, and no file descriptor anywhere. Those calls
are retired; since v0.8 the programs open a descriptor and write through it,
and the driver underneath gained directories, renames and long names (see
*Files, directories and long names*). What follows is about the driver, and
it holds for all of that.

**This is the first code in the kernel that can destroy data.** Everything
before it was additive: a wrong packet is dropped, a wrong pixel overwritten,
a wrong page faults. A wrong sector write takes a file with it. One sentence
decided nearly every design question in `src/fs/fat.c`:

> A leak is one `fsck -r` away; a cross-link cannot be repaired without losing
> a file.

So the ordering always falls the same way. **Deleting** writes the `0xE5`
first and frees the chain afterwards — accepting that a crash in between
leaves clusters belonging to no file. The other order would leave a live
directory entry pointing at clusters the next `create` hands out, and then two
files describe the same sectors. **Shrinking** is the mirror: the directory
entry first, then the release, because an entry claiming a size the chain no
longer backs sends a reader off the end. **Growing** commits last: data, then
chain, then entry. And a cluster is marked used before anything is written
into it, and zeroed before it is linked. The operations that came later follow
the same rule: a new name's long entries are written before its 8.3 entry,
`mkdir` prepares the new directory's cluster before the parent's entry points
at it, and a `rename` that cannot be done in place creates the new name
before it removes the old one — so an interruption leaves a file with two
names, never one with none. The comment near the top of `src/fs/fat.c`
numbers the rules one by one.

**Both FAT copies** are written, backups first and the primary last, because
the primary is what every reader uses — a failure part way then leaves the
volume behaving as it did before rather than half committed. The count comes
from the BPB rather than being assumed to be two. The one window that cannot
be closed is between two sector writes; when it happens the driver latches the
volume read-only until remount rather than piling more changes onto
bookkeeping it knows is inconsistent.

**FAT12's split entries** are the most error-prone thing in the file: a 12-bit
entry can straddle a sector boundary, so writing one is a read-modify-write of
two sectors in which the neighbouring entry sharing those bytes has to come
through untouched. It is tested in both sharing directions, with a *different
file's* chain as the neighbour that must survive, and mutation-tested —
widening either nibble mask produces about thirty failures.

The arbiter is not our own tests. `fsck.vfat -n` reports **clean, exit 0** on
volumes this driver wrote, with the FAT copies byte identical, and it was
confirmed that it does detect a deliberately introduced mismatch, so "clean"
means something. Under 120 injected write failures there were zero cross-links
and zero out-of-range clusters; the only residues were unreferenced clusters,
which is the benign side of the trade above. Every smoke test now ends the
same way: once QEMU has quit, the volume the guest created, wrote, renamed
and deleted on goes to `fsck.fat -n`.

Timestamps are written only when the CMOS clock reads plausibly. A zero date
is legal and every tool renders it; a *wrong* one is worse than none, because
nothing flags it — and on a machine with a flat battery it would be every file
it ever writes.

### Waiting instead of polling

Everything that waited in this kernel used to poll: sleep a few milliseconds,
look again, sleep again. It was written down as a shortcoming in five places —
the network system calls, the receive queue's drain task, `getch()`, and the
ping, DHCP and DNS loops in the shell — and it cost what it looked like it
cost.

`task_wait(channel, timeout_ms)` and `task_wake(channel)` replace it. A channel
is any address, usually of the thing being waited on; nothing is read through
it. The gain is not subtle:

| | before | after |
|---|---|---|
| `dhcp` | 105 ms | **4 ms** |
| `nslookup`, warm ARP | 50–100 ms | **3 ms** |
| `fetch` from the gateway | 78 ms | **31 ms** |
| `ping example.com` | 20 ms | **14 ms** |

**The race this had to survive** is the lost wakeup: a task tests its
condition, finds it false, and before it blocks the interrupt that would have
woken it arrives and wakes nobody. Two things close it, and both live in the
calling idiom rather than in the implementation — the condition is tested with
interrupts off, and it is tested *again* after every wake. A wake landing in
the window where the task is marked blocked but still running is then not lost;
it costs one more turn around the loop. A caller that tests once and believes
the wake will hang, rarely, and only under load.

Three things in the scheduler were less obvious than the mechanism:

**Blocking has to actually give up the CPU.** `schedule()` re-elected only when
a slice ran out, so a task blocking in the first millisecond of the console's
twenty would have sat in its halt loop for the other nineteen. It now
re-elects whenever the current task is not `RUNNING`, which covers BLOCKED,
SUSPENDED, ABORTED and EXITED in one test.

**A blocked task is dispatched when nothing else is runnable**, which sounds
like the one thing a scheduler must not do. It is safe because a blocked task
is parked in `task_wait()`'s halt loop, which re-tests its own state before
every `hlt` — so dispatching one puts the CPU straight back to halted. It is
also necessary: `sys_exit()` and the fault handler both get a dying task off
the CPU by calling `schedule()` until a *different* context comes out, and a
shell that waits for the program it spawned is very often the only other task
and is blocked. Measured with the pass disabled, every program that ran to
completion printed `No runnable task left - CPU HALT`.

**`sti; hlt` is atomic as a pair** — `sti` holds interrupt recognition off for
exactly one instruction — so "halted with interrupts disabled", the one state
from which only a reset returns, is unreachable by construction rather than by
luck.

#### The bug this uncovered

A general protection fault in the interrupt stub, roughly one per eighty
thousand timer ticks, at `pop %fs` restoring a context that was not one.

`irq_handler()` had a `cli`/`sti` pair around its call to `schedule()`. The
`cli` was redundant — an interrupt gate has already cleared IF. The `sti` was
the bug: `schedule()` commits the election before it returns, so
`current_task` already names the *incoming* task while the CPU is still on the
*outgoing* task's kernel stack, and stays that way until the stub reloads
`esp` a few instructions later. Enabling interrupts inside that window, and
then writing the EOI so the PIC may deliver again, let a tick that had become
pending during the handler arrive exactly there. It pushed its frame onto the
outgoing task's stack and called `schedule()` again, which filed the *outgoing*
task's registers as the *incoming* task's context. That context was then a
pointer into a stack whose owner kept using it, so ordinary calls overwrote it,
and the next dispatch of it faulted.

The window is old. What changed is that a task used to hold its slice for up to
twenty ticks, so most ticks re-elected the same task and the window did not
matter; a blocked task is descheduled on the very next tick, so nearly every
tick now changes `current_task`. Same latent race, an order of magnitude more
likely to land on the case that corrupts.

Both halves are fixed: the `sti` is gone, and `schedule()` also detects being
entered nested and hands the frame back untouched, so a window like this one
cannot corrupt anything if it is ever reopened. `SCHED_DEBUG` in `tasks.c`
traces turned-away nested elections and validates every frame before it is
restored, writing to QEMU's debug port rather than the console — which belongs
to whoever was interrupted, and anything that scrolls loses the record.

### Networking

`ping` works, in both directions. The run targets attach an **RTL8139** to
QEMU's user mode network, which needs neither root nor a TAP device — QEMU
emulates a small network in userspace behind a NAT. The addresses in it are
fixed:

| Address | |
|---|---|
| `10.0.2.15` | the guest |
| `10.0.2.2` | gateway — answers ARP and ICMP echo |
| `10.0.2.3` | DNS forwarder |
| `255.255.255.0` | netmask |

There is a DHCP client, and the address is not typed in at all: unless the
`network` setting in `/ETC/SYSTEM.CFG` says `static` (with the four addresses)
or `off`, a kernel task asks for one the moment the boot hands over — without
holding up the boot or the desktop — and says what it got in one line on the
console:

```
DHCP: 10.0.2.15 from 10.0.2.2, lease 86400 s (1 d)
```

So `ping 10.0.2.2` works straight after boot. The same task renews the lease
at half its length, and on a network that does not answer it says why once and
then asks again quietly — after 30 s, 1, 2 and 4 minutes, then every 5 — which
is what makes a cable plugged in after boot work without a word typed.

`dhcp` asks again, now, and prints what the lease says once it is bound.
`ifconfig 10.0.2.15 255.255.255.0 10.0.2.2` still works and still wins: from
then on the background task leaves the interface alone, `dhcp -f` is what
replaces typed numbers with a lease again, and `ifconfig` without arguments
shows which of the two the address came from. Both are programs since v0.9,
and so are `ping`, `nslookup`, `arp`, `netstat` and `lspci`: they read the
kernel's tables with `kinfo()` and change the interface with `kctl()`, the
same path the boot takes ([docs/commands.md](docs/commands.md)).

The lease also names a DNS server, so names work:

```
nslookup example.com
ping example.com
```

`ping` takes a name or an address. `nslookup` alone shows the cache; `-f`
empties it.

And with TCP there is something to fetch:

```
fetch https://example.com/
fetch 10.0.2.2 /index.html 8080
```

`fetch` is **not a shell command** — it is `/BIN/FETCH.ELF`, a ring 3 program
that opens the connection itself through a socket, and speaks HTTPS (see
*HTTPS* below). `netstat` shows what is open.

`lspci` lists what the bus enumeration found — the command to run when the
card is not detected. `arp` shows the cache, `ifconfig` without arguments the
interface and its counters.

`make run NET=0` runs without a card. That is a normal state, not a failure:
the stack reports why it is down instead of showing zeros. `make run
NETDUMP=1` writes every frame to `build/net.pcap`, readable with Wireshark or
`tcpdump -r` — that capture is the arbiter when a packet leaves the kernel and
nothing answers, since it shows whether the frame reached the wire at all and
whether its byte order is what you think it is.

Five layers, and a few decisions worth knowing about:

**PCI enumeration walks from bus 0 through the bridges** rather than sweeping
all 256 buses — 163 configuration reads instead of 65536 on a two-bus machine,
and it never asks a chipset about buses it does not implement. Configuration
space is dword addressed, so a 16-bit access reads the containing dword and
shifts; a 16-bit *write* is read-modify-write, because writing a whole dword
to the command register would clear the status register sharing it.

**Everything the card sees is a physical address.** The RTL8139 does not go
through the MMU. Its buffers come from the frame allocator, which hands out
physical addresses directly, and every kernel access to them goes through
`P2V()`. The receive ring is 32 KiB plus the 16 bytes the hardware demands and
1536 bytes of slack, with `RCR.WRAP` left clear — the card then runs a frame
past the end of the ring into that slack instead of splitting it, which is why
the read path has no wrap case at all. `CAPR` carries its documented 16-byte
offset; getting that wrong is the classic driver that receives exactly one
packet and then goes quiet.

**ARP entries expire after 120 s**, an unanswered request after 3 s, and
requests for one address are rate limited to one per second. The contract is
that the caller retries, so without that limit a polling loop turns into a
broadcast storm. Every ARP packet on the wire is learned from, but an
overheard one never evicts a valid entry.

**IP addresses are in host byte order everywhere outside a packed header.**
Conversion happens once per field, at the header boundary. Fragments are
dropped rather than silently mishandled — `DF` alone passes, it is a sender's
instruction and not a fragment marker. The ICMP checksum spans the whole
message, IP's only its own header.

The protocol work runs **in the card's interrupt handler**, which holds only
because every path from it is short and finite: no printing, no allocation, no
waiting. A receive queue drained by a task would be the better structure and
is noted as such in `net.c`; it needs a task and an overflow policy, and
neither belongs in the same change as the first packet that works.

#### The receive queue

Every protocol added after the first ping ran inside the card's interrupt
handler, and that held only because each path was short and finite. It stopped
being true: a DHCP option walk, a DNS name with compression pointers and a TCP
state machine are not short in the sense that argument needed — and a bug in
any of them is a hung *machine*, not a hung process, because the handler runs
with the whole system waiting.

So `net_receive()` now checks the frame is addressed to us, copies it into a
queue and returns. `net_queue_drain()` does the protocol work afterwards, in a
task, with interrupts on.

The queue is a **byte ring with length-prefixed frames**, 32 KB from the heap.
An array of 1518-byte slots would be nine tenths padding for what actually
arrives — acknowledgements, ARP replies and DNS answers are 60 to 100 bytes —
and the same memory holds 21 full frames *or* some five hundred small ones.
Both indices are free-running byte counters and occupancy is their unsigned
difference, the idiom `tcp.c` already uses for its rings, so there is no
full/empty ambiguity and no wasted byte. A record that runs past the end is
split rather than skipped: skipping needs a marker, and a marker is a length
that is not a length, which every reader would then have to know about.

**Neither side masks interrupts on the common path.** The interrupt writes the
head and the frame; the task writes the tail. Neither writes the other's, each
reads the other's exactly once into a local, and every stale read is
conservative. Publication order is length, bytes, then head. The drop counter
is two counters, one per context, summed by `net_rx_dropped()` — for exactly
the same reason.

**Overflow drops the newest** and counts it separately in `net_rx_overrun()`.
Dropping the oldest would mean the interrupt moving the *consumer's* index,
which would cost the whole lock-free argument; and losing the tail of a burst
is what wire loss looks like anyway, which is what TCP is built to handle.

Two things this cost, and what was done about them:

**The boot.** Starting the drain task inside `net_init()` strands the machine.
`network_init()` runs on the boot stack before the console task exists, and
`schedule()` saves no context while `current_task < 0` — so the first tick
after any task becomes runnable throws the boot away. The machine came up with
a working network and no shell. The task is created there but made runnable
later, at the first moment there is a current task to switch away from.

**Latency.** A ping's round trip went from 0 ms to 34 ms, and no sleep interval
fixes that: a task holds its slice even while sleeping, so the gap between
drains is the sum of the other tasks' slices. The answer is not to poll faster
but to notice that a task waiting for a packet may as well take it out of the
queue itself — `net_queue_drain()` is written for task context and refuses
re-entry, so the ping, DHCP, DNS and system-call wait loops all call it. Back
to 0 ms on the local network, and 20 ms to a host on the internet, which is
the network rather than the machine. The drain task stays: it handles what
nobody is waiting for.

One thing the queue does **not** remove is concurrency. It changes which kind:
the receive path can no longer preempt a send half way through, but the drain
task can still be preempted by the timer while another task is inside
`ip_send()`. That turned up a real defect — `ip_tx_busy` was tested and set in
two separate steps, which was safe against an interrupt (it runs to completion
and clears the flag before the interrupted instruction resumes) and is not safe
against another task, which can be preempted mid-packet. It is taken under
`cli` now, for two instructions rather than for the whole packet.

#### UDP and DHCP

The point of the DHCP client is that a machine on an unfamiliar network can
find its own address. Three things about it are worth knowing, because each is
a case that fails silently rather than loudly.

**The UDP checksum covers a pseudo header that never appears on the wire** —
source address, destination address, protocol and length — and the length is in
it twice, once there and once in the real header. Summing only the visible
bytes produces a datagram that looks correct in a hex dump and is discarded by
every peer. UDP also allows a checksum of zero, meaning "not computed", so a
computed zero has to go out as `0xFFFF` and an incoming zero must be *accepted*
rather than rejected.

**The whole exchange happens before the machine has an address.** Requests go
out from `0.0.0.0` to `255.255.255.255`, and the answers arrive addressed to a
machine that is not us yet. `ip_receive()` drops anything not addressed to us —
correctly, and that is exactly what would drop the replies. So while
`net_ip()` is still zero the receive path accepts any destination, and stops
the instant `net_configure()` runs. Two things bound that: the ethernet layer
above it already discards frames addressed to neither our MAC nor broadcast, so
a unicast reaching it was sent to *this card*; and ICMP was deliberately not
widened, so a broadcast ping is still heard and ignored rather than answered.

Sending had a defect the same work uncovered: a limited broadcast from a
machine that *does* have an address is off-subnet by definition, so it was
routed to the gateway and would have gone to the router's MAC — a broadcast
delivered to one station. It is short-circuited before the subnet test now,
which is what a lease renewal after expiry needs.

**The option field is a walk, not a struct**, over type/length/value triples
that came off the wire and that nothing has vouched for. Each read is bounded
before it happens, and a bad length *stops* the walk rather than skipping the
option — once a length is wrong there is no way to know where the next option
begins. It was fuzzed with 500,000 random option areas under ASan, each copied
into an exact-size allocation so the redzone sits immediately after the last
legal byte.

Retransmission is 1 s, 2 s, 4 s, 8 s and then give up. Sub-second is useless
anywhere but loopback — a relay agent, or a switch running spanning tree on a
port that just came up, takes longer — and a flat retry would put fifteen
broadcasts on a segment that has already shown nobody is listening.

**One task drives the client.** The exchange in `dhcp.c` is one state, one
transaction id, one mailbox, and the DHCP task in `src/net/netcfg.c` is the
only thing that ever polls it. Until v0.9 the shell's `dhcp` drove the same
exchange from its own loop, and two pollers taking turns needed a rule about
who wins and a counter to tell the task to step aside. The `dhcp` program
instead asks — `kctl(TOS_KC_DHCP)` starts an exchange before it returns, so
`kinfo(DHCP)` already says *asking* — and then watches until the state moves
on, which cannot mistake an older lease for this one. `ifconfig` abandons any
exchange in flight, writes its numbers and marks them as typed, all under
the network lock, so a late ACK cannot put the leased address back over a
typed one.

Renewing is the whole exchange again, from DISCOVER, rather than RFC 2131's
unicast REQUEST to the server that granted the lease. The address stays
configured throughout — `net_configure()` only runs on an ACK — and so do the
DNS server and the lease's numbers, which a new exchange used to zero the moment
it started. A lease that runs out without being renewed is said once and the
address is kept, as it always was; the same back-off as on a network with no
server takes over from there.

#### DNS

The resolver is small except for one function, and that function is the reason
this is not just filling in a struct.

**A name on the wire is not a string.** It is length-prefixed labels ending in
a zero byte — and a label whose top two bits are set is not a label at all but
a **pointer** to an earlier offset in the same message. That is what keeps a
reply with several answers small, and it means the decoder follows offsets that
arrived from the network. A pointer to itself, or two pointing at each other,
is an infinite loop **inside an interrupt handler**, which on this kernel is a
hung machine rather than a hung process.

The bound is arithmetic rather than a counter, which is what makes it
trustworthy. A pointer target must be strictly *before* the pointer itself, and
also strictly before the *previous* target. The second rule is the load-bearing
one: going backwards is not enough, because a pointer at 300→100 whose labels
run forward into a pointer at 400→200 whose labels run forward to 300 again is
a cycle in which every jump goes backwards. With targets strictly decreasing
and all below the 512-byte message limit, there can be at most 512 of them —
termination follows from the arithmetic and not from the data being friendly.
It refuses no legal message either, since a compressor can only point at a name
it has already emitted. A jump cap bounds the *work* on top of that.

That claim was checked by mutation: remove either rule alone and the tests
still pass, because another catches it; remove all three and the test **hangs**
— so the suite genuinely exercises the case.

**A CNAME chain is the ordinary case**, not an exception. Each pass looks for
an A record whose owner is the name currently being chased, and only follows a
CNAME if there is none — taking any A record in the message would mean
accepting an address for a name nobody asked about. The reported TTL is the
minimum along the chain.

**A truncated reply is reported, not used.** The TC bit means the answer did
not fit and the protocol wants the query repeated over TCP; the resolver does
not speak DNS over TCP, and what arrived is the beginning of an answer rather
than a short one.

Matching a reply uses the id, the ephemeral source port, the server address and
the echoed question. The id and the port are drawn from the kernel's random
generator, and they come to roughly 30 bits an off-path forger has to guess —
the code says so plainly rather than implying more.

#### TCP

Everything else in this stack is a message: an ARP request, an echo, a DHCP
offer, a DNS answer. Losing one means asking again. TCP is different in kind,
and that is why it is the largest piece here: the two ends have to agree on
what has arrived, keep agreeing while packets go missing, and take the
connection down in a way that survives the last message being lost.

**Sequence numbers wrap**, and that shapes every comparison. A 32-bit counter
passes 4 GB and starts again, so `a > b` is wrong; it is written
`(int32_t)(a - b) > 0`, which holds as long as the two are less than 2 GB
apart — and they always are, because a window is at most 64 KB. A plain `>`
is a bug that hides for hours of transfer and then corrupts a stream. That the
implementation contains none was established three ways: a mechanical audit of
all 76 lines containing a relational operator, a reference test whose cases are
built so the true ordering is known independently (and which asserts that 1024
of its 4800 cases are ones a plain `<` gets wrong, so it cannot pass for the
wrong reason), and mutation testing — 20 of 21 mutants caught, the survivor
provably equivalent.

**Closing is not one event.** Each side closes its own direction, so a
half-open connection is normal — it is exactly what an HTTP client does after
sending its request. The side that closes first then waits in `TIME_WAIT`,
because its final acknowledgement may have been lost and the peer may resend a
FIN that would otherwise reach a machine which has forgotten the connection.
`netstat` says so under the table, because a connection sitting there looks
stuck and is not.

Three bugs from this work are worth recording, because each was invisible to a
test that looked reasonable:

**One byte too many at the end of every stream.** `rcv_nxt` is the end of the
*sequence space* and is advanced by the peer's FIN, since a FIN occupies a
sequence number without being data. Computing the readable amount from it
handed out one stale byte from the ring — after the FIN, and only then. Split
into `rcv_end` (end of the data) and `rcv_nxt` (end of the sequence space):
what talks to the peer uses one, what talks to the caller uses the other.

**A FIN refused by our own closed window.** A stream whose last byte exactly
fills the receive buffer leaves the window at zero, and RFC 793's literal
acceptability test then rejects the bare FIN as a one-octet segment against a
shut window — adding a full retransmission timeout to the end of every such
response.

**Acknowledgements thrown away as being for bytes we had not sent.** The
control block was updated *after* `ip_send()` returned. On a virtual link the
peer answers in a tenth of a millisecond, so the card's interrupt runs
*inside* that call, and the acknowledgement was judged against a `snd_nxt`
that still described the state before the segment. It was the only
acknowledgement those bytes would ever get, so the data was retransmitted and
every connection ended in a RST instead of a clean close. The control block is
now brought up to date before the segment leaves.

The third one is the interesting one: **the host test harness could not
produce it**, because a scripted peer answers *between* calls into the module
while a real card answers *inside* one. The harness gained a hook that fires
the interrupt from within `ip_send()`, and that is where a third of its fuzz
traffic now goes.

Deliberately absent: passive open (this connects, it does not listen), out of
order reassembly, Nagle, delayed acknowledgement, window scaling, selective
acknowledgement, urgent data, congestion control beyond a retransmission timer,
DHCP's RENEWING and REBINDING states (a lease is renewed by asking again from
the start), RELEASE, DECLINE, AAAA and everything but A records,
reverse lookups, and any form of fragment reassembly.

#### Sockets

A program reaches TCP through **BSD sockets**, and a socket is a descriptor
like any other: `read()`, `write()`, `close()`, `poll()`, `dup()` and
inheritance by a spawned program work on it unchanged. The constants are
Linux's and the kernel's address structure is `struct sockaddr_in` byte for
byte, so libtomatos mostly passes `socket()`, `connect()`, `send()`,
`recv()`, `shutdown()` and the socket options straight through. They replaced
a set of network calls of the kernel's own — small handles into a table, with
an option bit for not waiting — which are retired.

A socket blocks by default, the simplest shape for a program that does one
thing at a time. A program with an event loop makes it non-blocking
(`SOCK_NONBLOCK`, `O_NONBLOCK` or `FIONBIO`) and from then on `connect()`
answers `EINPROGRESS` as soon as the SYN is out, `send()` and `recv()` take and
give what they can and answer `EAGAIN` for the rest, and `poll()` says when to
try again: `POLLOUT` once a connect has finished either way, with the outcome
in `SO_ERROR`. That is how `fetch` waits for the server and for a key press
at once. The name lookup is the exception. `getaddrinfo()` returns a numeric
address or the first IPv4 address the kernel's resolver finds, and that
lookup **blocks**, up to about ten seconds when nobody answers; a program that
must not block resolves before it starts waiting on anything else.

**How a socket closes says what happened.** `close()` of the last descriptor
sends a FIN and returns; the kernel finishes the close on its own, through
the retransmissions, the peer's FIN and `TIME_WAIT`. A program that exits
without closing gets the same graceful close, so it can write its answer and
exit. A program that is *aborted* — a fault, `kill()`, Ctrl+C — has its
connections reset instead, because a FIN would tell the peer the transfer
went well when it was cut off. A `close()` that leaves data unread in the
receive buffer resets as well: the peer is sending into a connection nobody
will read, and a FIN would tell it the transfer went fine.

Three changes underneath made calls that do not wait possible:

- **TCP's timers run without a caller.** Retransmissions and the timeouts of
  a close used to run only inside a network call, so a program that stopped
  calling froze its own connections. The task that drains the receive queue
  now runs them, every 50 ms while a connection or a lookup is in flight.
- **One lock for the whole stack.** Two tasks in network code could already
  corrupt TCP's shared segment buffer, and with the drain task in there as
  well it would have become routine. Every public entry takes a sleeping,
  recursive lock keyed on the task, which is taken over from a task that
  died holding it. The resolver belongs to one task at a time.
- **Closing does not wait.** It used to wait for the peer's FIN, which cost
  two seconds and a reset against every server that keeps connections open.

There are eight connections in the whole system, each with a 32 KiB receive
buffer — still below 64 KiB, so still no window scaling — and a 4 KiB send
buffer. These are client sockets: `bind()`, `listen()` and `accept()` answer
`ENOSYS`, their numbers reserved for the SSH work, and there is no UDP and no
IPv6. [docs/sockets.md](docs/sockets.md) has every call, error and option,
and what `poll()` reports in each state.

### HTTPS

```
fetch https://en.wikipedia.org/wiki/Operating_system
fetch -o /PAGE.HTM https://example.com/
fetch http://github.com/          # 301, followed to https://
```

TLS is **BearSSL 0.6**, vendored unmodified in `third_party/bearssl` —
`TOMATOS.txt` there says where it came from and how it is configured — and
built as an archive. It suits a system like this one exactly: it allocates
nothing, needs five functions from the C library, and does no I/O of its own.
The caller moves records between the engine and the socket, which is what
lets `user/lib/tls/tls.c` drive it over a non-blocking socket, so a handshake
never holds a program inside a system call.

What is offered is chosen for what servers pick today rather than taken
whole: TLS 1.2, ECDHE with RSA or ECDSA certificates, ChaCha20-Poly1305 and
AES-GCM, X25519 and the NIST curves. That keeps the TLS code near 100 KB. Not
offered: TLS 1.3 (BearSSL has none, and servers still speak 1.2), CBC suites,
static RSA key exchange.

**The certificate is checked.** The chain has to end in one of Mozilla's root
certificates, every signature on the way has to verify, every certificate has
to be inside its dates, and the first has to name the host. The roots are
files since v0.9: `/SHARE/TLS/CACERTS.PEM` is curl's copy of Mozilla's list,
113 roots, which `make trust-anchors` (`tools/gen-trust-anchors.py`)
downloads and holds to a pinned SHA-256, and `/ETC/TLS/CACERTS.PEM`, if
there is one, adds roots of the user's own — a company's CA, a test server.
Compiled into every program that spoke TLS they were 6300 lines of generated
C, and an update of Mozilla's list meant rebuilding the programs; as files an
update replaces one, and the user's file is never touched. A program reads
them on its first checked connection; `fetch -A FILE` trusts the roots in
FILE alone. [docs/configuration.md](docs/configuration.md) has the details.
A failure is said in words
("the certificate has expired", "issued for a different name", "not signed by
any authority this machine trusts") and nothing from that server is shown.
Not checked: revocation, since BearSSL has no OCSP. The dates need the clock,
and a clock that is not set is reported as exactly that.

`-k` turns the check off. It is there for test servers with a certificate of
their own making, and each time it is used `fetch` says that anybody on the
way could read and change the page.

The HTTP side is `user/lib/http/http.c`: URLs, including resolving a relative
`Location:` against the page it came from; an HTTP/1.1 request; and a
response parser that takes bytes however they arrive and removes chunked
transfer coding. It is driven by a step function that never waits, so the
same code can run inside a desktop program's event loop. `fetch` is a thin
command line around it now: it follows up to five redirects and prints each
hop, and a key stops it in any phase but the name lookup, which only Ctrl+C
ends. `fetch HOST [PATH] [PORT]` still works and still means plain HTTP.

### SSH

TomatOS speaks SSH in both directions, on an implementation of its own:
`user/lib/ssh`, a non-blocking state machine in the style of the TLS
code, on BearSSL (key exchange, AES-GCM, hashes, RSA and ECDSA host keys)
and Monocypher (Ed25519, ChaCha20-Poly1305 the way OpenSSH builds it,
Argon2) — both vendored unmodified under `third_party/`.

```
ssh [-p PORT] [-i KEY] user@host [command]   a shell or a command elsewhere
sftp [-P PORT] [-b FILE] user@host           files, interactively or batched
sshkeygen                                    an Ed25519 key in /ETC/SSH
sshd                                         the server (sshd = on starts it at boot)
sshd -P                                      the server's login password
```

It negotiates `curve25519-sha256`, `ssh-ed25519` and
`chacha20-poly1305@openssh.com` with current OpenSSH, has the strict key
exchange that closes the Terrapin attack, and rekeys after a gigabyte or an
hour. The server takes keys from `/ETC/SSH/AUTHKEYS` and a password kept as
an Argon2 hash, gives a login `sh` on a pseudo-terminal, runs commands with
their exit status, and serves SFTP, which OpenSSH's `sftp` and `scp` use.
Under QEMU:

```sh
make run HOSTFWD=2222              # forwards 127.0.0.1:2222 to the guest's port 22
ssh -p 2222 tomatos@127.0.0.1      # after sshd = on, and your key in AUTHKEYS
```

The smoke test checks it against the OpenSSH of the build machine in both
directions: the guest's `ssh` and `sftp` against an `sshd` the test starts
on the host, and the host's `ssh`, `sftp` and `scp` against the guest's
`sshd`. Every program here runs with every right, so any program can read
the keys in `/ETC/SSH`; the server is off until the settings say otherwise,
and is meant for a network you trust. All of it — setup, files,
algorithms, limits — is in [docs/ssh.md](docs/ssh.md).

### What is in the kernel, and what is not

A standing question in this project: what actually gets compiled into the
kernel, and what could live outside it. Two things make the question
answerable rather than rhetorical — there is a filesystem to put programs on,
and there are system calls for them to work through.

The `.bss` went from **341 KB to 67 KB**, and almost all of that was one array:

**Kernel stacks are allocated per task.** `task_kernel_stacks[64][4096]` was
256 KB reserved from boot on a machine that runs five tasks. A stack now comes
from the frame allocator when a task is created. Two properties decide whether
that works. It has to be page aligned, because the saved `struct regs` is
carved out of the top and read as 32-bit words — which rules `malloc` out, and
would in any case put a neighbouring heap header directly under the stack, the
one thing an overflow must not reach quietly. And it has to be visible in
**every** address space, because an interrupt can arrive while any task is
running: that is a page-table question, not an address one. `vmm_init()` maps
all usable RAM before any space exists and `vmm_create_space()` copies
directory *entries*, so every space walks into the same kernel page tables and
a stack allocation can never need a new one.

Freeing is the part that bites. `taskmgr_task_abort()` runs **on the stack of
the task it is aborting**, and the task keeps running until the next tick
elects somebody else — so nothing is freed there. The only real release is
slot recycling, and a stack that is still live is parked rather than freed, the
same answer `task_space_release()` already gives for an address space still
loaded in CR3.

Allocating separately also made a **guard page** possible, which a static array
could not have: the page below each stack is unmapped, so a kernel stack
overflow faults instead of silently eating the next task's saved registers. On
x86-32 a ring 0 fault does not switch stacks, so the machine triple-faults and
resets — still far better than corrupting a page table and continuing.

**`ls` and `cat` were the first commands to become programs**, `/BIN/LS.ELF`
and `/BIN/CAT.ELF`. They were pure filesystem formatting, and a handful of
file calls did everything they needed — the path-and-offset calls then,
`opendir()`, `readdir()`, `stat()` and `read()` on a descriptor since v0.8.
The immediate saving was small — what left was largely balanced by the
machinery that arrived — but that machinery is a one-off, and the next
command to leave subtracts cleanly.

**In v0.9 almost all of the rest followed.** The argument that kept `ps`,
`df`, `lspci`, `lsusb`, `mouse` and the network commands in the kernel was
that they read kernel tables no system call exported, and that inventing one
per command would export the internals. The answer was one call that exports
*records*, not internals: `kinfo(kind, index, buf, len)` copies one entry of
one table — a task, a block device, a PCI function, an ARP entry, the lease
— in a layout fixed in `abi/tomatos/abi.h`, and `kctl()` does the few things
a program may ask for — reboot, ask DHCP again, set the addresses, change a
setting. `icmp_echo()` is one ping. With those three, each command became a
program that prints with newlib's `printf`, field widths included.

**What deliberately stays.** `page` walks page tables, `mem` drives the
allocators and `user` is a ring 3 self-test wearing a command's clothes:
they test the kernel from the inside, and a program cannot. `taskmgr` stays
because it can stop a kernel task, which `kill` must not; `cd` because the
working directory is the shell's own. [docs/commands.md](docs/commands.md)
lists every command that moved.

Smaller items in the same pass:

- The framebuffer console's shadow buffer was dimensioned for 1280×1024, a
  mode **this bootloader cannot produce** — `vbe_res_table` in `boot/vbe.inc`
  tops out at 1024×768. The constants derive from that now: 8 KB less, and 20
  percent off every scroll, which moved whole rows of the old width.
- `start.asm` had 4088 bytes of pure alignment padding between the boot stack
  and the page directory. Same footprint, stack half again as large.
- The DJGPP `stdarg.h` and the 30 unused headers under `src/include/sys/` are
  gone, replaced by seven lines over GCC's own builtins. That immediately
  exposed a bug the old macros hid: `va_arg(argptr, char)` in the kernel's
  `printf`. Nothing smaller than an `int` survives the trip through `...`, so
  there was no `char` on the stack to fetch — the old header rounded every size
  up to `sizeof(int)` and made it look correct.
- `src/math.c` was dead, and its `pow()` was wrong: `pow(2,3)` returned 4.

## On real hardware

There are two ways onto a stick, and **`make usb-boot` is the one that
matters**:

```sh
make bootdisk
make usb-boot DEV=/dev/sdX
```

That writes `build/tomatos_boot.img` — TomatOS' own boot chain, the flat
kernel and the FAT16 volume with every file — with no GRUB anywhere.
[docs/booting-from-usb.md](docs/booting-from-usb.md) is the full procedure:
which BIOS settings a ThinkPad T430 needs and why, which port to use, what a
successful boot looks like line by line, and what to do about each way it can
fail. Read it before plugging anything in.

`make usb DEV=/dev/sdX` writes the **GRUB ISO** instead, which also boots via
legacy BIOS/CSM. It is the older path and is kept because having two
independent bootloaders reach the same kernel is a check on the handover.

Both refuse to write to the wrong thing, but not equally hard. The ISO target
shows the device and asks for `yes`. `tools/usb-boot.sh`, behind `usb-boot`,
runs six checks *before* it asks anything — whole disk, removable, on the USB
bus, nothing mounted — because the prompt is the weakest defence in the list:
somebody who has decided to type `yes` will type `yes`. The `removable` check
in particular is not overridable, and `sdc` and `sda` differ by one keystroke.

On UEFI-only machines without CSM the screen stays black: stage 1 is a
512 byte MBR boot sector that the firmware never looks at, and there is no EFI
stub. Set `UEFI/Legacy Boot` to `Legacy Only` — the document above says why
`Both` is worse than either.

## Debugging

```sh
make debug           # terminal 1 — QEMU waits, halted
gdb build/kernel.elf # terminal 2
(gdb) target remote :1234
(gdb) break kernel
(gdb) continue
```

Since the kernel is linked as ELF, GDB has all symbols available.

## Layout

```
src/            kernel sources, grouped by subsystem
  kernel/         entry, tasks, syscalls, interrupts, the low level bits
  mm/             physical frames, paging, the heap
  fs/             the block device layer and FAT
  net/            the IPv4 stack: ip, udp, tcp, dhcp, dns
  video/          text console, framebuffer console and its font
  drivers/        one directory per bus: block, input, bus, usb, net
  include/        own headers, deliberately flat -- see below
abi/            the system call contract the kernel and the programs share:
                tomatos/abi.h, numbers, structures and constants only
user/           ring 3 programs, one directory each
  include/        tomatos/: the headers for TomatOS's own interfaces --
                  sys.h (the raw calls), twin.h, gfxlib.h, tk.h, conf.h,
                  strtab.h, http.h, tls.h
  libc-include/   the POSIX headers newlib's generic target lacks:
                  sockets, netdb, poll, termios, ioctl and a few more
  lib/            what programs link besides newlib
    crt/            crt0, every program's entry point
    tomatos/        libtomatos: newlib's system calls, the POSIX functions
                    newlib has none of, twin for a window of one's own, and
                    the readers for settings and text files
    gfx*.c          libgfx, the drawing library, and the loaders for the
                    face and picture files
    tk/             libtk, the theme and app loop the desktop's apps share
    http/           URLs, the HTTP request and the response parser
    tls/            BearSSL driven without waiting, and the root
                    certificates read from /SHARE/TLS and /ETC/TLS
  gui/            the desktop: window manager, menus, dock, desktop icons,
                  starting the apps, and the Terminal with its copy of the
                  console's font
  user.ld         the programs' linker script
linker.ld       linker script, loads at 1 MiB
mk/             make fragments, one per part of the system: its programs,
                the libraries only they link, and newlib
boot/           the GRUB-free boot chain: stage 1, stage 2, VBE, layout
tools/          scripts the Makefile invokes that are too long to be recipes
  docker/         the build container, and the package list CI installs too
  smoke_steps/    the smoke test's checks, one file per part of the system
docs/           prose that does not belong in this file
third_party/    code by others, unmodified: BearSSL; for newlib, which the
                build downloads, only the notes on how it is configured
sysroot/        static contents of the disk image, named as they appear on it:
                /SHARE (fonts, pictures, texts, apps, TLS roots) and /ETC
bin/            the original GRUB Legacy floppy image (template, never modified)
legacy/         the 2011 Windows toolchain (DJGPP, VFD) and its batch files
```

`src/include/` stays flat while the implementations are grouped, which is
deliberate. A header is an interface, so that one directory is the list of
what the kernel offers; the grouping of the `.c` files says who wrote a thing,
not who may call it. It also keeps every `#include` in the tree to a bare name
resolved through a single `-I`, so moving a source between subsystems — which
this layout invites — touches no source at all. The restructuring itself was
verified that way: all seven user programs came out byte-identical, and the
kernel differed only by 40 bytes of alignment padding from the changed link
order, with the same symbols and the same `.text`, `.rodata` and `.data`.

Sources are UTF-8 with LF. The kernel is built with `-std=gnu89`; under newer
standards the implicit declarations of the original code become hard errors.
The programs are new code or ported code, and are built with `-std=gnu11`.
