# Files and directories

A TomatOS program reaches the disk the way a POSIX program does: it opens a
path, reads, writes and seeks the descriptor it gets, and lists directories
with `getdents()`. Underneath there is one FAT volume (FAT12, FAT16 or
FAT32) and one driver, `src/fs/fat.c`. This file describes what a program
sees of that, and why it behaves the way it does.

Descriptors in general (sharing, `dup()`, close-on-exec, what a spawned
program inherits) are in [processes.md](processes.md). Sockets are in
[sockets.md](sockets.md), windows in [windows.md](windows.md). Which C
library functions exist on top of these calls is in [libc.md](libc.md).

The calls are numbers 40 to 59 in `abi/tomatos/abi.h`. The kernel side is
`src/kernel/sysfile.c` (files and directories), `src/kernel/proc.c` (the
descriptor table, paths, `read`/`write`/`lseek`/`fstat` for every kind of
descriptor) and `src/fs/fat.c`. A newlib program calls `open()`, `read()`,
`opendir()` and the rest through libtomatos (`user/lib/tomatos/syscalls.c`,
`file.c`, `dirent.c`), which turn the kernel's negative answers into `errno`.
A program that wants the kernel's answer unfiltered includes
`<tomatos/sys.h>` and calls `tos_open()`, `tos_getdents()` and so on, which
return `-TOS_Exxx` and set no `errno`.

## Paths

A path is absolute or relative to the working directory. Before FAT sees
it, the kernel normalises it (`proc_path()` in `src/kernel/proc.c`): `.` is
dropped, `..` removes the component before it, doubled slashes collapse, and
`..` at the root stays at the root. This is purely lexical, because there
are no symbolic links that could make `a/b/..` mean anything other than `a`.
`realpath()` in libtomatos works the same way, so the name it returns is
exactly the file the kernel would open.

| Limit | Value | Error |
|---|---|---|
| Whole path, with terminator | 1024 bytes (`TOS_PATH_MAX`) | `ENAMETOOLONG` |
| One component | 255 bytes (`TOS_NAME_MAX`) | `ENAMETOOLONG` |
| Empty path | | `ENOENT` |
| Pointer the program cannot read | | `EFAULT` |

There is one volume and `/` is its root. There is no `/dev` or `/tmp`. The
volume the system ships is laid out like this, every name upper-case 8.3:

| Directory | What | Whose |
|---|---|---|
| `/BIN` | the programs, under their 8.3 names (`HELLO.ELF`) | the system's |
| `/SHARE` | `DOCS`, `FONTS`, `IMAGES`, `LANG/EN`, `LANG/DE`, `APPS`, `TLS`: what ships with the programs | the system's; an update replaces it |
| `/ETC` | `SYSTEM.CFG`, `DESKTOP.CFG`, optionally `TLS/CACERTS.PEM` | the user's; an update never touches it |

[configuration.md](configuration.md) describes `/ETC`,
[graphics.md](graphics.md) the fonts, pictures and texts, and
[desktop.md](desktop.md) the app files. The volume may be the disk itself or
the boot RAM disk, a copy in memory whose changes are lost at reboot; `df`
says which ([booting-from-usb.md](booting-from-usb.md)).

The Terminal runs a program in `/BIN` by its name, long or short, in any
case and with or without `.elf`, and any other program by its path — from
the root when it starts with `/`, otherwise from the shell's working
directory (`/fstest/mytool.elf`, or `fstest/mytool` from `/`, which gets
`.ELF` added).

**The working directory.** `chdir()` checks that the directory exists and
is one, then stores the normalised path in the process. Nothing is held
open. A directory that is somebody's working directory can therefore still
be renamed or removed, and that program's relative paths then fail with
`ENOENT`, as they do on Unix for a removed working directory. `getcwd()`
returns the stored string, so it never contains `.` or `..`. A spawned
program inherits its parent's working directory. A program started from the
Terminal starts in the shell's working directory, which `cd` changes and
`pwd` prints.

## Opening a file

`open()` takes `O_RDONLY`, `O_WRONLY` or `O_RDWR`, and any of `O_CREAT`,
`O_EXCL`, `O_TRUNC`, `O_APPEND`, `O_DIRECTORY`, `O_CLOEXEC` and
`O_NONBLOCK`. Some of them behave in ways worth knowing:

- **The mode is ignored**, for `open()` and for `mkdir()`. FAT has no owner
  and no permission bits, only a read-only attribute. A file created
  read-only could not be written through the descriptor that created it.
  POSIX allows that, but most programs do not expect it, so every file is
  created writable.
- **`O_TRUNC` with `O_RDONLY` does nothing.** POSIX leaves the combination
  undefined. Doing nothing is the reading that destroys nothing.
- **`EMFILE` is checked before the file is touched.** If the program has
  no free descriptor, `open()` fails before `O_CREAT` creates the file or
  `O_TRUNC` empties it.
- **`O_APPEND` is atomic.** The end of the file is found and written to
  while the FAT lock is held once, so two programs appending to the same log
  never write over each other.
- **`O_NONBLOCK` is stored and changes nothing.** A file is always ready.
  `poll()` reports it readable and writable.

The errors `open()` and the other path calls give:

| Error | When |
|---|---|
| `ENOENT` | The name, or a directory on the way to it, does not exist. |
| `ENOTDIR` | A component on the way is a file, or `O_DIRECTORY` names a file. |
| `EISDIR` | A directory is opened for writing, or `O_CREAT` names an existing directory. |
| `EEXIST` | `O_CREAT \| O_EXCL` and the name exists (the root included). |
| `EINVAL` | `O_CREAT \| O_DIRECTORY` for a missing name (open cannot make directories); a new name with a forbidden character (see below); access mode 3. |
| `EACCES` | Writing, truncating or deleting a file that has FAT's read-only attribute. |
| `EBUSY` | The file is open and the call would remove or rename it (see below), or another task held the filesystem for more than 15 seconds. |
| `ENOSPC` | The volume is full, the directory is full, or no `~N` short name is left (see "Long names"). |
| `EFBIG` | A write past 4 GiB - 1, FAT's largest file. |
| `EROFS` | The volume has been latched read-only after a failed FAT update (see "What a crash leaves"). |
| `EMFILE` | The program already has 32 descriptors (`TOS_OPEN_MAX`). |
| `ENFILE` | The system already has 256 open file descriptions, or 128 different files open. |
| `ENODEV` | No FAT volume is mounted. |
| `EIO` | The device failed. |

## One file, many descriptors: open nodes

Every file or directory that somebody has open is one **node** in
`src/fs/fat.c`. The node is found by where the file's 8.3 directory entry
sits on the disk. All opens of the same file share one node, and so do the
path-based calls (`stat()`, `unlink()`, the shell's commands) while the file
is open. The node holds the size, the first cluster and the attributes, so a
write through one descriptor is visible at once through every other
descriptor, in every program, and in `stat()`. No cached size can disagree
with what another caller has just written.

The **position** is not in the node. Each `open()` has its own position.
Descriptors made from one `open()` by `dup()`, or inherited by a spawned
program, share one position, as on Unix (see [processes.md](processes.md)).

**Why sequential I/O became O(n).** Before v0.8, every read or write at
position *p* walked the file's cluster chain from its first cluster to the
cluster holding *p*. Reading a file of *n* clusters front to back therefore
cost about *n*·*n*/2 FAT lookups, and the program loader, which reads a
program in pieces, paid that on every start. The node now keeps a cursor:
the index and number of the cluster the last access reached. The next
access continues from there, so reading or writing front to back costs one
FAT lookup per cluster. The cursor is only a cache. A seek backwards resets
it to the first cluster, and there is one cursor per node, so two
descriptors working at different places in the same file keep resetting
each other's walk. Random access backwards still costs a walk from the
start.

**Why an open file cannot be removed (`EBUSY`).** A node is keyed by the
place of its directory entry. If the entry were deleted while the file is
open, the next file created in that directory could take the same place,
and the open node would then write into somebody else's entry. So the
kernel refuses:

- `unlink()` or `rename()` of a file that is open anywhere,
- `rmdir()` of a directory that is open anywhere (a program in the middle
  of `opendir()`/`readdir()` holds it open),
- `rename()` that would replace a target that is open,
- `rmdir()` or `rename()` of the root, and replacing the root.

A program file is held open while it is being loaded, so deleting or
replacing it fails with `EBUSY` during that time. Once the program runs,
its file is no longer held.

POSIX lets a program unlink a file it still has open and keep using it.
Temporary files are often made that way. TomatOS does not support that
yet. The node has room for a deferred delete (unlink now, release the
clusters at the last close), which SFTP will need. Nothing sets it yet.

## Reading and writing

- One call moves at most 64 KiB (`TOS_IO_MAX`). A short count is a normal
  answer, and newlib's stdio loops on it like any POSIX code.
- `read()` at or past the end returns 0.
- `write()` returns the number of bytes that were committed to the file.
  It never returns 0 for a non-zero length: if nothing could be written,
  the answer is an error (`ENOSPC`, `EFBIG`, `EIO` ...).
- Writing past the end of the file first fills the gap with zeros.
- Every cluster is zero-filled before it becomes part of a file, so a new
  or extended file never shows data from a deleted one.
- `ftruncate()` works in both directions. Shrinking releases the clusters
  past the new end. Growing fills with zeros. The position stays where it
  was. `truncate()` in libtomatos opens the file and calls `ftruncate()`.
- `read()` on a write-only descriptor and `write()` on a read-only one fail
  with `EBADF`. Either on a directory fails with `EISDIR`.
- Only one task works inside the FAT driver at a time. A program's call
  waits while another program's call is in progress.

newlib's `off_t` is 32 bits and signed. A position or size past 2 GiB is
`EOVERFLOW` in `lseek()` and `stat()` from libtomatos, even though the
kernel and FAT go up to 4 GiB - 1.

**`fsync()`.** The driver's sector caches are write-through: when `write()`
returns, every sector it changed has been handed to the device. `fsync()`
then asks the device to put what it holds onto the medium. That matters on
a USB stick, which acknowledges a write when it has the data, not when the
flash has it. An ATA disk flushes after every write anyway, so there
`fsync()` costs nothing.

## Directories

**Listing.** A directory is opened with `open(path, O_RDONLY |
O_DIRECTORY)` (or `opendir()`), and `getdents()` fills a buffer with packed
records, as many as fit:

```c
typedef struct {
    uint32_t ino;       /* as st_ino                                 */
    uint16_t reclen;    /* this record's length, a multiple of 4     */
    uint8_t  type;      /* TOS_DT_DIR or TOS_DT_REG                  */
    uint8_t  namelen;   /* strlen(name)                              */
    char     name[];    /* UTF-8, NUL-terminated                     */
} tos_dirent;           /* header: TOS_DIRENT_HEADER, 8 bytes        */
```

- `.` and `..` are **not** listed (`fat_node_readdir()` in
  `src/include/fat.h`), although FAT stores them in every directory but the
  root. Code that skips them works unchanged. Code that expects to find
  them does not.
- The position only moves past an entry once its record is in the buffer.
  A buffer too small for the next record ends the call there. A buffer too
  small for even one record is `EINVAL`, as on Linux.
- The position of a directory descriptor is an entry number. `lseek()` to
  0 starts again (`rewinddir()` does that). `SEEK_END` treats the end as
  0, because the number of entries is only known by reading them all.
- Hidden and system entries are listed. Long name entries without their
  8.3 entry are ignored.
- `getdents()` on a file is `ENOTDIR`.

libtomatos builds `opendir()`, `readdir()`, `readdir_r()`, `rewinddir()`,
`fdopendir()`, `dirfd()`, `scandir()` and `alphasort()` on this.
`readdir()` fills `d_type`, so a listing does not need a `stat()` per
entry to tell directories from files.

**`mkdir()`** needs the parent to exist (`ENOENT`) and the name to be free
(`EEXIST`). The mode is ignored.

**`rmdir()`** needs the directory to be empty (`ENOTEMPTY`) and not open
anywhere (`EBUSY`). The root cannot be removed (`EBUSY`), nor can `.` or
`..` (`EINVAL`), and a file is `ENOTDIR`.

**`unlink()`** removes files only. A directory is `EISDIR`, a read-only
file `EACCES`, an open one `EBUSY`.

**`rename()`** follows POSIX where FAT allows it:

| Case | Result |
|---|---|
| New name in the same directory that fits into the old name's slots, in the sector of its 8.3 entry | Rewritten in place, one sector write. |
| Only the case changes (`readme.txt` to `README.txt`) | Allowed, in place. |
| File over an existing file | Replaces it atomically. The target keeps its spelling (see below). |
| Directory over an empty directory | Replaces it. A non-empty target is `ENOTEMPTY`. |
| Directory over a file | `ENOTDIR` |
| File over a directory | `EISDIR` |
| Target has the read-only attribute | `EACCES` |
| Source or target is open | `EBUSY` |
| Directory into its own subtree | `EINVAL` (it would be cut off from the root) |
| `.` or `..` as either name | `EINVAL` |

When a file replaces another, the target's own 8.3 entry is pointed at the
moved file's clusters. That is one sector write, so it is atomic. A side
effect is that the target name keeps the spelling it had: `rename("new",
"Old.txt")` over an existing `OLD.TXT` leaves the name `OLD.TXT`, because
the long name entries carry a checksum of the 8.3 entry they belong to and
are not rewritten.

## Long names

VFAT long names are read and written. At the system call interface names
are UTF-8. On the disk they are UTF-16, and `fat.c` converts in both
directions.

- **Case-insensitive, case-preserving.** `Readme.TXT` opens `README.txt`.
  A name is created with the spelling it was given, and lookups compare
  without case. Case folding covers ASCII, Latin-1, Latin Extended-A, basic
  Greek and Cyrillic. Outside those ranges names compare exactly.
- **Both forms match.** A lookup matches the long name and the 8.3 alias,
  so `EINLAN~1.TXT` finds `Ein langer Name.txt`, as on Windows.
- **No long name for one-case 8.3 names.** A name that is valid 8.3 and in
  one case per part (`hello.c`, `README.TXT`, `readme.TXT`) is stored as an
  8.3 entry only. Two bits Windows NT keeps in the entry's reserved byte
  (`NTRES_LOWER_BASE`, `NTRES_LOWER_EXT`) record which part is lower case.
  That saves the extra entries a long name costs (at least one), which
  matters in a FAT12/16 root directory that cannot grow.
- **Every other name** gets long name entries (one per 13 UTF-16
  characters) plus a generated 8.3 alias. The alias is built the way
  Windows builds it: spaces and leading dots are dropped, the base is the
  part before the first dot (at most 8 characters), the extension the part
  after the last dot (at most 3), everything is upper-cased, and characters
  8.3 cannot hold become `_`. Then the lowest free `~N` from `~1` to
  `~999999` is appended. A name that lost nothing but its case
  (`Readme.txt` becomes `README.TXT`) gets no `~N` unless the alias is
  already taken.
- **Forbidden characters.** Control characters below 0x20, `" * / : < > ?
  \ |`, and a trailing dot or space are refused with `EINVAL`. So is
  creating, removing or renaming `.` or `..`.
- **Encoding.** A component that is valid UTF-8 is converted as UTF-8. One
  that is not is taken as Latin-1, so bytes from an 8-bit program still
  make a name. An unpaired surrogate on the disk reads as U+FFFD.
- **255 bytes, not 255 characters.** FAT allows 255 UTF-16 characters per
  name. The kernel's limit is `TOS_NAME_MAX`, 255 bytes of UTF-8, so a name
  in Cyrillic or Greek can have about 127 characters here.
- **`ENOSPC` without a full disk.** A directory holds at most 65536
  entries. The root directory of FAT12 and FAT16 is a fixed area behind the
  FATs, sized when the volume was formatted, and cannot grow, so it can be
  full while the volume has space ("the root directory is full"). Long names use
  several entries each. FAT32's root is an ordinary cluster chain and grows
  like any directory. `ENOSPC` also comes back if all `~1` to `~999999`
  aliases for a basis are taken.

## What `stat()` reports

`stat()` and `fstat()` fill a `tos_stat` (88 bytes, 64-bit sizes and
times). libtomatos copies it into newlib's smaller `struct stat`.

| Field | Value |
|---|---|
| `st_mode` | `S_IFREG` or `S_IFDIR` with `0755`. The read-only attribute removes the three write bits. `x` on a file says nothing about whether it is a program. |
| `st_ino` | Where the 8.3 entry sits: sector number shifted left by 4, plus the entry's index in the sector. The root is 1. Unique on volumes up to 128 GiB. It changes when a rename moves the entry. newlib's `st_ino` is 16 bits, so a newlib program sees only the low bits. Do not use it to decide that two paths are one file. |
| `st_nlink` | 1. FAT has no hard links, and `link()` fails with `EMLINK`. |
| `st_size` | The file's size. For a directory, the length of its cluster chain in bytes (for a FAT12/16 root, the size of the root area). |
| `st_blksize` | The cluster size, the unit in which the file grows. A good buffer size. |
| `st_blocks` | Space allocated, in 512-byte units. |
| `st_mtime` | Last write. FAT stores it with 2-second resolution. |
| `st_atime` | FAT keeps only a date, so this is midnight of that day. It is updated when a write is committed, not when the file is read. |
| `st_ctime` | The **creation** time, exact to the second. FAT keeps no status-change time, and of the three times it has, the creation time is the one that would otherwise be lost. An entry with no creation time reports its `st_mtime`. |
| `st_uid`, `st_gid`, `st_dev`, `st_rdev` | 0 |

Other descriptors answer `fstat()` too: the console is `S_IFCHR | 0620`, a
socket `S_IFSOCK | 0777`, a window `S_IFCHR | 0600`.

### Timestamps and time zones

FAT stores local time with no zone. The kernel stamps files with its own
local time, in the zone `timezone` in `/ETC/SYSTEM.CFG` names -- Central
European Time with EU summer time unless it says otherwise
([configuration.md](configuration.md), `src/kernel/tz.c`). `stat()`
converts the stamp back to UTC seconds with the same rule. The hour that
happens twice in October is read as standard time.

Every program gets the same zone in `TZ` by default (see
[processes.md](processes.md)), so `localtime(&st.st_mtime)` shows the time
the desktop's clock showed when the file was written. A program that sets a
different `TZ` changes only how it prints times, not how files are stamped.
A volume written by a machine in another zone reads off by the difference,
and FAT has no field that could say so.

If the CMOS clock reads a date outside 1980 to 2107, which FAT cannot
represent, files are stamped with zeros and `stat()` reports 0 for those
times.

## What a crash leaves

FAT has no journal, and TomatOS will not add one. All the protection there
is comes from the order in which the driver writes. The authority is the
comment at the top of `src/fs/fat.c` (rules 1 to 7, and `fat_sync()`
below it). In short:

1. Every sector write goes through the cache that holds that sector, so
   the cache never describes a sector that is no longer on the disk.
2. Every change to the allocation table goes to every FAT copy, the
   backups first and the primary last.
3. A cluster is marked used before anything is written into it, and is
   zero-filled before it is linked into a chain.
4. **The directory entry is the commit point.** A file that grows gets its
   data, then its chain, then its directory entry (the new size). A file
   that shrinks or is deleted gets its directory entry changed first, and
   its clusters are released after.
5. A new name's long entries are written first and its 8.3 entry last.
   Removing a name marks the 8.3 entry deleted first and the long entries
   after.
6. `mkdir()` prepares the new directory's cluster (zeros, `.`, `..`)
   before it writes the parent's entry. `rmdir()` removes the entry before
   it releases the cluster.
7. A `rename()` that cannot be done in place creates the new name first,
   then fixes `..` of a moved directory, then removes the old name.

What a power cut can leave behind, then:

- A file at its old size or shorter, never one whose size reaches past its
  chain, and never two files sharing a cluster. At worst some clusters are
  marked used and belong to nobody. `fsck.fat` reclaims those.
- Long name entries with no 8.3 entry behind them. Their checksum matches
  nothing, and every driver ignores them.
- A file with two names after an interrupted rename, never one with none.
  `fsck.fat` reports that as a cross link and drops one name.

These rules are about **consistency**, not durability. They promise that
whatever survives is consistent. They do not promise that the last write
survived. The driver flushes the device (`fat_sync()`) only at the points
the rules name, never at the end of an operation. A program that needs its
data on the medium calls `fsync()`. If a flush fails, the driver stops
before the step that depended on it, so the result is again a file at its
old extent.

If a FAT update fails part way through the copies, they are known to
disagree and the driver cannot tell how far the damage reaches. The volume
is then latched read-only, and every write fails with `EROFS` until it is
mounted again.

## Known limits

- `open()` and `mkdir()` ignore the mode. Every file is created writable.
- An open file cannot be unlinked or renamed (`EBUSY`). There is no
  deferred delete yet.
- `getdents()` and `readdir()` do not list `.` and `..`.
- There are no symbolic or hard links. `link()` fails with `EMLINK`, and
  `lstat()` is `stat()`.
- One FAT volume. No mount points, no `/dev`, no `/tmp`.
- File positions and sizes past 2 GiB are `EOVERFLOW` for newlib programs.
  FAT's own limit is 4 GiB - 1 (`EFBIG`).
- 128 files open system-wide, 256 open file descriptions, 32 descriptors
  per program.
- Timestamps follow the kernel's zone, the `timezone` setting, not the
  program's `TZ`.
- FAT's read-only attribute is the only permission. Every program runs as
  root, and `access()` answers from the owner's bits in `st_mode`: `W_OK`
  fails with `EACCES` for a read-only file, as writing it would.
