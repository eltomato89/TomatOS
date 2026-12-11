# Configuration

Since v0.9 the settings of a TomatOS machine are files on its volume rather
than constants in the kernel. Two places matter:

| Where | Whose | What happens on an update |
|---|---|---|
| `/SHARE/...` | the system's | replaced |
| `/ETC/...` | the user's | never touched |

This page covers `/ETC/SYSTEM.CFG` (read by the kernel), the SSH server's
`/ETC/SSH/SSHD.CFG`, the time zone, the keyboard layouts and the TLS root
certificates. `/ETC/DESKTOP.CFG` belongs
to the desktop and is described with it.

## /ETC/SYSTEM.CFG

One setting per line, `key = value`. A line starting with `#` is a comment,
blank lines are ignored, spaces around the key and the value do not count,
keys are compared without regard to case, and when a key is given twice
the last line wins. The file may be at most 4 KiB.

| Key | Default | Meaning |
|---|---|---|
| `hostname` | `tomatos` | The machine's name (`uname -n`). Letters, digits, `-` and `.`, at most 31 characters. |
| `timezone` | `CET-1CEST,M3.5.0,M10.5.0/3` | A POSIX TZ string, see below. |
| `keyboard` | `de` | The layout: `de` or `us`. |
| `language` | `en` | The language of the programs' texts, 2 to 7 letters (`en`, `de`). A program without texts in that language uses English. |
| `autostart` | `gui` | The command line started before the first prompt when the machine has a framebuffer to put a desktop on; `none` for nothing. `nogui` on the kernel command line still wins. |
| `network` | `dhcp` | `dhcp`, `static` or `off`. |
| `address` | | With `network = static`: this machine's address. Required; without it the kernel uses DHCP and says so. |
| `netmask` | | With `network = static`. Required, and a run of ones followed by zeros; without a usable one the kernel uses DHCP and says so. |
| `gateway` | | With `network = static`. |
| `dns` | | With `network = static`: the name server. |
| `sshd` | `off` | `on` starts the SSH server, `/BIN/SSHD.ELF -D`, at boot, in the background, with or without a desktop. It waits for the network's address itself and logs to the console. Its own settings are in `/ETC/SSH/SSHD.CFG`, below; [ssh.md](ssh.md) says how to set it up. |

The image ships the file with every value at its default, as comments
explain, so a volume with the shipped file and one without boot alike.

### When it is read

The kernel reads the file once at boot, right after it has chosen the
volume (`config_load()` in `src/kernel/config.c`), and prints one line:

    Settings: /ETC/SYSTEM.CFG -- host tomatos, keyboard de, zone CET-1CEST,M3.5.0,M10.5.0/3

`sysconf -r` (kctl `TOS_KC_CONFIG_RELOAD`) reads it again: every setting
goes back to what the file says, or to its default where the file says
nothing. `network`, the addresses, `autostart` and `sshd` mean something
only at boot; reading them again changes nothing until the next one. (A
server wanted now is started by typing `sshd`.)

### When something is wrong

Nothing in the file can stop the boot. What goes wrong costs at most the
line:

- A line that is not `key = value`, a key nobody knows, or a value that does
  not fit its key prints `config: line N: ...` on the console, and that key
  keeps its default (or what an earlier line set).
- A missing file prints `Settings: no /ETC/SYSTEM.CFG -- the defaults`.
- A file larger than 4 KiB, a directory of that name, or a file that cannot
  be read prints one `config:` line and the defaults stand.
- `network = static` without an `address` falls back to DHCP with a line,
  and so does one without a usable `netmask`
  (`Network: /ETC/SYSTEM.CFG has no usable netmask -- asking DHCP instead`).

### The environment

A program started without an environment of its own -- everything the
shell starts -- gets `PATH=/BIN`, `HOME=/`, `TERM=tomatos`, and `TZ` and
`LANG` from the settings as they are at that moment. A program whose parent
handed over an environment without `TZ` or `LANG` gets them filled in by
its startup code (`crt0.c`) from kinfo(`TOS_KI_SYSTEM`). A program keeps
the environment it started with: the desktop's Terminal, started before a
`sysconf timezone ...`, passes the old `TZ` on to what it starts.

### sysconf

    sysconf                     what is in force, and what the file says
    sysconf KEY VALUE           change one setting now, until the reboot
    sysconf -w KEY VALUE        the same, and write it into the file
    sysconf -r                  read the file again

`hostname`, `timezone`, `keyboard` and `language` change at once (kctl
`TOS_KC_HOSTNAME` .. `TOS_KC_LANGUAGE`). The other keys are only read at
boot and need `-w`. VALUE is the rest of the command line, so
`sysconf -w autostart gui -t` needs no quotes.

`-w` replaces the line that sets the key -- the last one, the one that
counts -- and keeps every other line, comment and blank line as it was;
a key the file does not set yet is added at the end. The new text is
written to `/ETC/SYSTEM.CFG.new` and renamed over the file, so a write that
fails half way leaves the old file whole. On a machine running from the
boot RAM disk (`ram0`) the change is lost at reboot like every other write.
The writer is `tos_conf_write()` in libtomatos (`tomatos/conf.h`).

## /ETC/SSH/SSHD.CFG

The SSH server's own settings, in the same `key = value` form, read by
`sshd` when it starts and again for every connection -- a change counts
from the next login, without a restart (only `port` needs one). A line
that cannot be used is reported as `sshd: /ETC/SSH/SSHD.CFG: line N: ...`
and costs that line.

| Key | Default | Meaning |
|---|---|---|
| `user` | `tomatos` | The one user name that may log in. Everything runs as root on TomatOS; the name is what the other machine's ssh sends. |
| `port` | `22` | The port the server listens on. |
| `password` | none | An Argon2 hash, written by `sshd -P`: `$argon2i$v=19$m=1024,t=3,p=1$salt$hash`. Without one, only keys in `/ETC/SSH/AUTHKEYS` log in. `none` is the same as no line. |

The image ships the file with the defaults and comments. `/ETC/SSH/`
holds the server's other files too -- `HOSTKEY`, `HOSTKEY.PUB`,
`AUTHKEYS` -- and the client's; [ssh.md](ssh.md) lists them.

## The time zone

One POSIX TZ string serves the kernel and the C library alike: the kernel
converts the RTC's UTC with it (`src/kernel/tz.c`) for the status bar, the
desktop's clock and the dates FAT writes, and newlib's `localtime()` reads
the same string from `TZ`. They cannot disagree about the hour.

    std offset [dst [offset] [,start[/time],end[/time]]]

- `std`, `dst`: the names, three or more letters, or `<...>` of letters,
  digits, `+` and `-` (`<+03>`).
- `offset`: `[+|-]hh[:mm[:ss]]`, what is added to local time to get UTC --
  so west of Greenwich is positive and Central Europe is `-1`. `dst`'s
  offset defaults to one hour less than `std`'s.
- `start`, `end`: when summer time starts and ends, in the local time in
  force just before. `Mm.w.d` is day `d` (0 = Sunday) of week `w` (5 = the
  last) of month `m`; `Jn` is day `n` of the year, 1 to 365, never counting
  29 February; `n` is day 0 to 365, counting it. `time` defaults to 02:00.
- A `dst` without rules gets the US rules (`M3.2.0,M11.1.0`), as in newlib.

Examples:

| Zone | String |
|---|---|
| Central Europe (default) | `CET-1CEST,M3.5.0,M10.5.0/3` |
| UK | `GMT0BST,M3.5.0/1,M10.5.0` |
| US Eastern | `EST5EDT,M3.2.0,M11.1.0` |
| India | `IST-5:30` |
| Sydney | `AEST-10AEDT,M10.1.0,M4.1.0/3` |
| UTC, or an RTC that keeps local time | `UTC0` |

A string the parser does not accept is refused whole: at boot with a
`config:` line, by `sysconf` with "the kernel does not take that value".

`date` prints the time in the zone; `date -u` in UTC; `date +FORMAT` with
`strftime()`'s format.

## Keyboards

`src/drivers/input/keymap.c` carries two layouts, each with a plain, a
Shift and an AltGr layer, in CP437:

- `de`, German QWERTZ, as the machine always had. AltGr gives
  `@ { [ ] } \ ~ | ²` and `µ`; CP437 has no euro sign and no superscript three.
- `us`, US QWERTY, with the ISO 102nd key as `\` and `|`. No AltGr layer.

AltGr wins over Ctrl, Ctrl over Shift; Ctrl+A..Z are the bytes 1..26. The
PS/2 driver hands the layout set-1 scancodes; the USB driver first turns
the HID usage ID into the scancode of the same key (`keymap_usage()`), so
both keyboards type the same thing. `keymap_select()` switches; `sysconf
keyboard us` does it from the shell.

## TLS roots

An HTTPS connection that checks the certificate (fetch without `-k`)
accepts only a chain that ends in one of these, read the first time a
program checks a certificate and kept for the rest of its run:

| File | What |
|---|---|
| `/SHARE/TLS/CACERTS.PEM` | Mozilla's root list as curl publishes it, shipped. `make trust-anchors` (`tools/gen-trust-anchors.py`) downloads the pinned copy and checks its SHA-256. |
| `/ETC/TLS/CACERTS.PEM` | Optional: roots of the user's own -- a company's CA, a test server's certificate. Added to the shipped ones. |

Both are PEM files with any number of `BEGIN CERTIFICATE` blocks; text
around the blocks is ignored. A missing shipped file, or a user's file that
exists but cannot be read, costs its roots and one line on stderr. With no
roots at all every checked connection fails with "not signed by any
authority this machine trusts".

`fetch -A FILE` checks against the roots in FILE alone, ignoring both files
above.
