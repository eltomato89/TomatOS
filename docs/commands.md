# The shell's commands

Until v0.9 the kernel shell had about twenty commands built in, each one a few
hundred lines in `src/kernel/main.c` that went straight to the driver it
reported on. In v0.9 almost all of them became programs in `/BIN`. They are
typed exactly as before, because a word the shell does not know is looked up
as `/BIN/WORD.ELF`. They read what the kernel knows through `kinfo()` and
change it through `kctl()` (`abi/tomatos/abi.h`, kinds 1–15, operations 1–4
for the machine and 16–20 for the settings), and they print with newlib's
`printf`, field widths included.

## What the kernel shell still does

| Command | What it does |
|---|---|
| `help` | the built-ins, then every program in `/BIN` |
| `cd [DIR]`, `pwd` | the shell's working directory (new; see below) |
| `taskmgr -l/-k/-s/-r PID` | list, kill, suspend and resume tasks, kernel tasks included |
| `mem [-t]` | the heap and the frame allocator; `-t` tests the heap |
| `page [-t\|-f]` | the page tables; `-t` tests mapping, `-f` faults on purpose |
| `user [-t\|-i]` | the hand-built ring 3 demo; `-t` the system calls, `-i` isolation |
| `reboot`, `exit` | |

These stay because a program cannot do them. The self-tests look at the
kernel from the inside: `mem -t` allocates from the kernel heap and
`user` builds a ring 3 task by hand. `taskmgr` can stop a kernel task, and
`kill` cannot. They now live in `src/kernel/selftest.c`. Starting and
waiting for programs, `help`, and `cd`/`pwd` live in `src/kernel/shell.c`,
and `main.c` keeps the banner and the loop.

**`cd`** is new. The shell keeps a working directory, which starts at
`/`. `cd` checks that the directory exists before changing to it, and `cd`
on its own goes back to `/`. Every program the shell starts begins in that
directory (`proc_set_cwd()`), so `cd /bin` followed by `ls` lists `/bin`.
A typed word with a slash in it, such as `bin/hello`, is taken relative to
that directory unless it starts with `/`.

## What moved to `/BIN`

| Program | Was | Reads / calls |
|---|---|---|
| `ps` | `ps` (the task manager's own list) | `kinfo(TASK)`: now with parent, CPU time and memory |
| `kill [-SIG] PID…` | new | `kill()`; programs only, a kernel task is pointed at `taskmgr -k` |
| `df` | `df` | `fsinfo()`, `kinfo(BLOCK)`, `kinfo(MEM)` |
| `lspci` | `lspci` | `kinfo(PCI)` |
| `lsusb` | `lsusb` | `kinfo(USB_HC)`, `kinfo(USB_DEV)` |
| `ifconfig` | `ifconfig` | `kinfo(NETIF)`, `kinfo(DHCP)`; `ifconfig IP MASK GW [DNS]`, `ifconfig dhcp`, `ifconfig off` through `kctl(NET_SET)` |
| `dhcp [-f]` | `dhcp` | `kctl(DHCP)`, then `kinfo(DHCP)` until it is bound |
| `arp` | `arp` | `kinfo(ARP)` |
| `netstat` | `netstat` | `kinfo(TCP)`, `kinfo(NETSTAT)` |
| `ping [-c N] HOST` | `ping` | `icmp_echo()`, one request per call; Ctrl+C stops it |
| `nslookup [NAME\|-f]` | `nslookup` | `resolve4()`, `kinfo(DNS)`, `kctl(DNS_FLUSH)` |
| `mouse` | `mouse -i` | `kinfo(MOUSE)` |
| `gfx` | `gfx` | `fb_map()` and libgfx |
| `mkdir`, `rmdir`, `mv` | new | `mkdir()`, `rmdir()`, `rename()` |
| `uname [-a…]` | new | `kinfo(SYSTEM)`, or `"tomatos"` and `sysinfo()` without it |
| `sysconf [KEY [VALUE]]`, `-w`, `-r` | new | `kinfo(SYSTEM)`, `/ETC/SYSTEM.CFG`, `kctl()` for the settings ([configuration.md](configuration.md)) |
| `date [-u] [+FORMAT]` | new | `time()` and `localtime()` in the zone of the settings |

A few things behave differently:

- **`df`** names the device the volume is on, either `hd0` or the boot RAM
  disk `ram0`. On the RAM disk it says that **changes are lost at reboot**,
  both under the volume and in the device's own row. Before, nothing
  warned about this.
- **`dhcp`** no longer drives the client itself. The DHCP task in
  `src/net/netcfg.c` drives it. `kctl(DHCP)` starts the exchange and
  returns, and the program then reads `kinfo(DHCP)` until the state is no
  longer "asking". The old rule about whether the shell or the task gets
  the reply is gone, because only the task ever does.
- **`gfx`** takes the screen the way the desktop does. While the desktop
  has the screen, `fb_map()` answers EBUSY and `gfx` says "the desktop has
  the screen". It draws only on a framebuffer: a machine that booted in
  text mode has nothing to draw on, and `gfx` says so.
- **`ps`** lists kernel tasks and programs in one table. The `KIND` column
  tells them apart.

## What was removed, and why

- **`exec`** ran a boot module by name, or a program by path. Programs
  are no longer boot modules: on a machine that cannot read its boot
  medium they come from the boot RAM disk like every other file
  ([booting-from-usb.md](booting-from-usb.md)), and a path is typed as it
  is, `bin/hello` or `/bin/hello.elf`.
- **`start`** started a test task that slept forever. All it proved was
  that a task could be created, and every program start now proves that.
- **The mode 13h demo in `gfx`**, along with `gfx -t` and `gfx -i`, and
  the kernel's two drawing layers `src/video/vgadraw.c` and
  `src/video/fbdraw.c` and their 8×8 font `font8x8.c`. Nothing else drew
  through them: the console, the status bar and the panic screen use
  `fbcon.c` and `font8x16.c`. `src/video/vga.c`, which switched to mode
  13h, has gone too, now that nothing calls it.
- **The live view in `mouse`**, along with `mouse -t` and `mouse -b W H`.
  All three emptied the mouse driver's queue to watch the events. While
  the desktop runs, that queue belongs to the desktop, so a program cannot
  take it. What can be read without taking anything is in `kinfo(MOUSE)`:
  the source, the position, the buttons and the packet count. A count that
  stays still while the mouse moves answers most questions about a mouse.
- **`ifconfig -q`**, the view of the card's receive ring. That was the
  driver's internals, not the interface. Its one useful number, the frames
  dropped for lack of room, is now counted in the `dropped` figure on
  `ifconfig`'s packet row, together with the frames the protocols
  rejected.
- **`nslookup -c`**. `nslookup` on its own shows the cache.
