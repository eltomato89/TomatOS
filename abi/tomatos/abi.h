/* TomatOS - the system call ABI from v0.8 on
*  Desc: Call numbers, structures and constants shared by the kernel and by
*        every user-space library that talks to it.
*
*  WHY ONE HEADER AND NOT TWO COPIES. Until v0.7 the kernel's
*  src/include/syscall.h and the programs' user/include/syscall.h each held
*  their own copy of every number and structure, kept in step by hand. The
*  reason was a good one -- a program must never be able to include a
*  kernel header and reach kernel internals -- and it still holds: this
*  directory contains nothing BUT the contract. What changed is the size of
*  the contract. The POSIX subset adds some sixty calls and a dozen
*  structures, and two hand-kept copies of that many layouts is a mistake
*  waiting for the day one side gains a field. So both sides include this
*  file (the kernel and the user builds each get -I abi). The calls before
*  v0.8, numbered 0..34, are retired, so the ABI starts at 40.
*
*  WHY EVERYTHING IS PREFIXED. The C library (newlib) defines O_RDONLY,
*  ENOENT, struct stat and the rest for itself, and a program includes both
*  its headers and, through libtomatos, this one. Unprefixed names here would
*  collide with them. The VALUES are newlib's own wherever newlib has the
*  constant -- errno, O_*, F_*, S_IF*, CLOCK_*, the wait status encoding --
*  so the library passes them through without a translation table, and
*  user/lib/tomatos/abi_check.c asserts at compile time that the two agree.
*  Where newlib has nothing (sockets, poll, termios, ioctl numbers) the
*  values are Linux's, because that is what ported code has been tested
*  against.
*
*  CONVENTIONS for every call:
*    - arguments in ebx, ecx, edx, esi, edi; the result in eax;
*    - a result >= 0 is success, a result < 0 is -TOS_Exxx;
*    - every call may fail with TOS_EFAULT (a pointer outside the caller's
*      memory), TOS_EBADF (a descriptor that is not open), TOS_EINVAL or
*      TOS_ENOSYS (a number that has no handler yet);
*    - paths are UTF-8, at most TOS_PATH_MAX bytes with the terminator,
*      absolute or relative to the caller's working directory;
*    - one read or write moves at most TOS_IO_MAX bytes, and a short count
*      is a normal answer, not an error.
*
*  A call that returns an address (brk) cannot use "negative is an error":
*  an address above 2 GiB is negative as an int. It follows Linux instead --
*  a result from -4095 to -1 is an error, anything else is the address --
*  and TOS_IS_ERR() tells the two apart.
*
*  A number below 40 belonged to a call before v0.8 and answers -1, the
*  "no such call" of the convention those calls had, so that a program old
*  enough to make one reads the answer it expects.
*
*  LAYOUTS are fixed: every field has a fixed width, nothing is padded by the
*  compiler, and a structure only ever grows at its end. Pointers inside
*  structures are 32-bit user addresses.
*/
#ifndef TOMATOS_ABI_H
#define TOMATOS_ABI_H

#include <stdint.h>

/* ===========================================================================
*  Call numbers
*
*  In blocks, one per part of the system, with room left in each so that a
*  call added later lands next to its relatives. The numbers below 40 are
*  those of the calls before v0.8, all retired, and are never given out
*  again: an old program calling one gets -1, its own ENOSYS, and not some
*  other call.
*  =========================================================================== */

/* Files and descriptors */
#define TOS_SYS_OPEN          40   /* open(path, flags, mode) -> fd             */
#define TOS_SYS_CLOSE         41   /* close(fd)                                 */
#define TOS_SYS_READ          42   /* read(fd, buf, len) -> bytes, 0 = end      */
#define TOS_SYS_WRITE         43   /* write(fd, buf, len) -> bytes              */
#define TOS_SYS_LSEEK         44   /* lseek(fd, int64_t *offset, whence)        */
#define TOS_SYS_FSTAT         45   /* fstat(fd, tos_stat *out)                  */
#define TOS_SYS_STAT          46   /* stat(path, tos_stat *out)                 */
#define TOS_SYS_GETDENTS      47   /* getdents(fd, buf, len) -> bytes, 0 = end  */
#define TOS_SYS_MKDIR         48   /* mkdir(path, mode)                         */
#define TOS_SYS_RMDIR         49   /* rmdir(path)                               */
#define TOS_SYS_UNLINK        50   /* unlink(path)                              */
#define TOS_SYS_RENAME        51   /* rename(old, new)                          */
#define TOS_SYS_FTRUNCATE     52   /* ftruncate(fd, length)                     */
#define TOS_SYS_FSYNC         53   /* fsync(fd)                                 */
#define TOS_SYS_CHDIR         54   /* chdir(path)                               */
#define TOS_SYS_GETCWD        55   /* getcwd(buf, size) -> length               */
#define TOS_SYS_DUP           56   /* dup(fd, newfd or -1, fd flags) -> fd      */
#define TOS_SYS_FCNTL         57   /* fcntl(fd, cmd, arg)                       */
#define TOS_SYS_IOCTL         58   /* ioctl(fd, request, arg)                   */
#define TOS_SYS_POLL          59   /* poll(tos_pollfd *, n, timeout_ms) -> ready */
#define TOS_SYS_PIPE          60   /* reserved: pipe(int fds[2])                */
/* 61 .. 63 reserved */

/* Processes and time */
#define TOS_SYS_SPAWNV        64   /* spawnv(path, argv, envp, tos_spawn_opts *) -> pid */
#define TOS_SYS_WAITPID       65   /* waitpid(pid, int *status, options) -> pid */
#define TOS_SYS_KILL          66   /* kill(pid, signal)                         */
#define TOS_SYS_GETPPID       67   /* getppid() -> pid, 0 for the kernel shell  */
#define TOS_SYS_CLOCK_GETTIME 68   /* clock_gettime(clock, tos_timespec *)      */
#define TOS_SYS_NANOSLEEP     69   /* nanosleep(const tos_timespec *, tos_timespec *rem) */
/* The system itself. The first six were calls before v0.8, numbered 0, 2,
*  30, 29, 28 and 10, and moved here so that every call a program makes
*  follows one convention -- see "Carried over" below. */
#define TOS_SYS_EXIT          70   /* exit(status) -- does not return           */
#define TOS_SYS_GETPID        71   /* getpid() -> pid                           */
#define TOS_SYS_BRK           72   /* brk(addr or 0) -> the break; TOS_IS_ERR() */
#define TOS_SYS_GETRANDOM     73   /* getrandom(buf, len) -> bytes, at most TOS_RANDOM_MAX */
#define TOS_SYS_SYSINFO       74   /* sysinfo(tos_sysinfo *, size) -> bytes     */
#define TOS_SYS_FSINFO        75   /* fsinfo(tos_fsinfo *)                      */
/* 76 .. 79 reserved */

/* Sockets */
#define TOS_SYS_SOCKET        80   /* socket(domain, type, protocol) -> fd      */
#define TOS_SYS_CONNECT       81   /* connect(fd, tos_sockaddr_in *, len)       */
#define TOS_SYS_SEND          82   /* send(fd, buf, len, flags) -> bytes        */
#define TOS_SYS_RECV          83   /* recv(fd, buf, len, flags) -> bytes, 0 = end */
#define TOS_SYS_SHUTDOWN      84   /* shutdown(fd, how)                         */
#define TOS_SYS_GETSOCKOPT    85   /* getsockopt(fd, level, name, void *, uint32_t *len) */
#define TOS_SYS_SETSOCKOPT    86   /* setsockopt(fd, level, name, const void *, len) */
#define TOS_SYS_SOCKNAME      87   /* sockname(fd, which, tos_sockaddr_in *, uint32_t *len) */
#define TOS_SYS_RESOLVE4      88   /* resolve4(name, uint32_t *addr) -- network order */
#define TOS_SYS_BIND          89   /* reserved for the SSH milestone            */
#define TOS_SYS_LISTEN        90   /* reserved                                  */
#define TOS_SYS_ACCEPT        91   /* reserved                                  */
/* 92 .. 95 reserved (UDP) */

/* Windows for programs */
#define TOS_SYS_WIN_CREATE    96   /* win_create(tos_win_create *, tos_win_info *) -> fd */
#define TOS_SYS_WIN_CTL       97   /* win_ctl(fd, op, arg)                      */
#define TOS_SYS_WM_POLL       98   /* wm_poll(tos_wm_notice *, max) -> count    */
#define TOS_SYS_WM_MAP        99   /* wm_map(id, tos_wm_map *)                  */
#define TOS_SYS_WM_UNMAP     100   /* wm_unmap(id)                              */
#define TOS_SYS_WM_POST      101   /* wm_post(id, const tos_win_event *)        */
/* The screen and the console, for the desktop. Carried over from before
*  v0.8 (24, 25, 26, 33, 34) like the system calls at 70. */
#define TOS_SYS_FB_MAP       102   /* fb_map(tos_fbinfo *) -- the whole screen  */
#define TOS_SYS_FB_UNMAP     103   /* fb_unmap()                                */
#define TOS_SYS_INPUT        104   /* input(tos_input_event *, timeout_ms) -> 1 or 0 */
#define TOS_SYS_CON_READ     105   /* con_read(uint32_t *pos, buf, len) -> bytes */
#define TOS_SYS_CON_WRITE    106   /* con_write(keys, len) -> keys taken        */
/* 107 .. 111 reserved */

#define TOS_SYSCALL_MAX      128   /* the table size; numbers above are ENOSYS  */

/* ===========================================================================
*  Limits
*  =========================================================================== */
#define TOS_PATH_MAX        1024   /* a path, with its terminator              */
#define TOS_NAME_MAX         255   /* one component, without the terminator    */
#define TOS_IO_MAX         65536   /* most bytes one read or write moves       */
#define TOS_OPEN_MAX          32   /* descriptors per process                  */
#define TOS_ARG_MAX         2048   /* argv and envp strings together, spawnv   */
#define TOS_ARGV_MAX          64   /* strings in argv, and again in envp       */

/* ===========================================================================
*  Error numbers -- newlib's values (sys/errno.h)
*  =========================================================================== */
#define TOS_EPERM            1
#define TOS_ENOENT           2
#define TOS_ESRCH            3
#define TOS_EINTR            4
#define TOS_EIO              5
#define TOS_ENXIO            6
#define TOS_E2BIG            7
#define TOS_ENOEXEC          8
#define TOS_EBADF            9
#define TOS_ECHILD          10
#define TOS_EAGAIN          11
#define TOS_ENOMEM          12
#define TOS_EACCES          13
#define TOS_EFAULT          14
#define TOS_EBUSY           16
#define TOS_EEXIST          17
#define TOS_EXDEV           18
#define TOS_ENODEV          19
#define TOS_ENOTDIR         20
#define TOS_EISDIR          21
#define TOS_EINVAL          22
#define TOS_ENFILE          23
#define TOS_EMFILE          24
#define TOS_ENOTTY          25
#define TOS_EFBIG           27
#define TOS_ENOSPC          28
#define TOS_ESPIPE          29
#define TOS_EROFS           30
#define TOS_EMLINK          31
#define TOS_EPIPE           32
#define TOS_ERANGE          34
#define TOS_ENOSYS          88
#define TOS_ENOTEMPTY       90
#define TOS_ENAMETOOLONG    91
#define TOS_ELOOP           92
#define TOS_EOPNOTSUPP      95
#define TOS_ECONNRESET     104
#define TOS_ENOBUFS        105
#define TOS_EAFNOSUPPORT   106
#define TOS_EPROTOTYPE     107
#define TOS_ENOTSOCK       108
#define TOS_ENOPROTOOPT    109
#define TOS_ECONNREFUSED   111
#define TOS_EADDRINUSE     112
#define TOS_ECONNABORTED   113
#define TOS_ENETUNREACH    114
#define TOS_ENETDOWN       115
#define TOS_ETIMEDOUT      116
#define TOS_EHOSTUNREACH   118
#define TOS_EINPROGRESS    119
#define TOS_EALREADY       120
#define TOS_EDESTADDRREQ   121
#define TOS_EMSGSIZE       122
#define TOS_EPROTONOSUPPORT 123
#define TOS_EADDRNOTAVAIL  125
#define TOS_ENETRESET      126
#define TOS_EISCONN        127
#define TOS_ENOTCONN       128
#define TOS_ENOTSUP        134
#define TOS_EILSEQ         138
#define TOS_EOVERFLOW      139

/* ===========================================================================
*  open(), fcntl(), lseek() -- newlib's values (sys/_default_fcntl.h)
*  =========================================================================== */
#define TOS_O_RDONLY       0x000000
#define TOS_O_WRONLY       0x000001
#define TOS_O_RDWR         0x000002
#define TOS_O_ACCMODE      0x000003
#define TOS_O_APPEND       0x000008
#define TOS_O_CREAT        0x000200
#define TOS_O_TRUNC        0x000400
#define TOS_O_EXCL         0x000800
#define TOS_O_SYNC         0x002000
#define TOS_O_NONBLOCK     0x004000
#define TOS_O_NOCTTY       0x008000
#define TOS_O_CLOEXEC      0x040000
#define TOS_O_NOFOLLOW     0x100000
#define TOS_O_DIRECTORY    0x200000

#define TOS_F_DUPFD          0
#define TOS_F_GETFD          1
#define TOS_F_SETFD          2
#define TOS_F_GETFL          3
#define TOS_F_SETFL          4
#define TOS_F_DUPFD_CLOEXEC 14

#define TOS_FD_CLOEXEC       1

#define TOS_SEEK_SET         0
#define TOS_SEEK_CUR         1
#define TOS_SEEK_END         2

/* ===========================================================================
*  stat() -- the mode bits are newlib's (sys/stat.h)
*  =========================================================================== */
#define TOS_S_IFMT     0170000
#define TOS_S_IFIFO    0010000
#define TOS_S_IFCHR    0020000
#define TOS_S_IFDIR    0040000
#define TOS_S_IFREG    0100000
#define TOS_S_IFLNK    0120000
#define TOS_S_IFSOCK   0140000

/* Not newlib's struct stat -- that one has 16-bit fields and a time_t whose
*  width depends on how newlib was configured. This is the kernel's answer
*  in fixed widths, and the library copies it field by field. Times are
*  seconds since 1970 UTC. 88 bytes. */
typedef struct
{
	uint32_t dev;
	uint32_t ino;          /* where the directory entry sits; stable while
	                          the file is not renamed                     */
	uint32_t mode;         /* TOS_S_IF* | permission bits                 */
	uint32_t nlink;
	uint32_t uid;
	uint32_t gid;
	uint32_t rdev;
	uint32_t blksize;      /* the cluster size, for files                 */
	int64_t  size;
	int64_t  blocks;       /* in 512-byte units                           */
	int64_t  atime;
	int64_t  mtime;
	int64_t  ctime;
	uint32_t atime_nsec;
	uint32_t mtime_nsec;
	uint32_t ctime_nsec;
	uint32_t reserved;
} tos_stat;

/* One record of getdents(). Records follow each other in the buffer;
*  reclen is the distance to the next one and is a multiple of 4. The name
*  is NUL terminated and namelen does not count the terminator. */
typedef struct
{
	uint32_t ino;
	uint16_t reclen;
	uint8_t  type;         /* TOS_DT_*                                    */
	uint8_t  namelen;
	char     name[4];      /* really namelen + 1 bytes, padded            */
} tos_dirent;

#define TOS_DIRENT_HEADER    8   /* the bytes in front of name            */

#define TOS_DT_UNKNOWN       0
#define TOS_DT_FIFO          1
#define TOS_DT_CHR           2
#define TOS_DT_DIR           4
#define TOS_DT_REG           8
#define TOS_DT_LNK          10
#define TOS_DT_SOCK         12

/* ===========================================================================
*  Time -- clock ids are newlib's (time.h)
*  =========================================================================== */
#define TOS_CLOCK_REALTIME   1     /* seconds since 1970 UTC, from the RTC    */
#define TOS_CLOCK_MONOTONIC  4     /* since boot, never steps                 */

typedef struct
{
	int64_t  sec;
	int32_t  nsec;
	int32_t  reserved;
} tos_timespec;

/* ===========================================================================
*  Processes -- signal numbers and the wait status are newlib's
*  =========================================================================== */
#define TOS_SIGHUP     1
#define TOS_SIGINT     2
#define TOS_SIGQUIT    3
#define TOS_SIGILL     4
#define TOS_SIGTRAP    5
#define TOS_SIGABRT    6
#define TOS_SIGFPE     8
#define TOS_SIGKILL    9
#define TOS_SIGSEGV   11
#define TOS_SIGPIPE   13
#define TOS_SIGALRM   14
#define TOS_SIGTERM   15

#define TOS_WNOHANG    1

/* What waitpid() stores: an exit is the code in bits 8..15 with the low
*  seven bits 0; a death by signal is the signal number in the low seven
*  bits. The same encoding as newlib's sys/wait.h macros decode. */
#define TOS_W_EXITCODE(code)   (((code) & 0xff) << 8)
#define TOS_W_SIGNALED(sig)    ((sig) & 0x7f)

/* spawnv()'s options. A descriptor of the CALLER to install as the child's
*  0, 1 or 2, or -1 to let the child inherit that number as the caller has
*  it. Every other descriptor is inherited unless it is TOS_FD_CLOEXEC. */
typedef struct
{
	int32_t  fd_in;
	int32_t  fd_out;
	int32_t  fd_err;
	uint32_t flags;        /* none defined yet; must be 0                 */
} tos_spawn_opts;

/* ===========================================================================
*  poll() -- Linux's values, newlib has no poll.h
*  =========================================================================== */
#define TOS_POLLIN      0x0001
#define TOS_POLLPRI     0x0002
#define TOS_POLLOUT     0x0004
#define TOS_POLLERR     0x0008
#define TOS_POLLHUP     0x0010
#define TOS_POLLNVAL    0x0020

#define TOS_POLL_MAX        64   /* descriptors in one call               */

typedef struct
{
	int32_t  fd;
	int16_t  events;
	int16_t  revents;
} tos_pollfd;

/* ===========================================================================
*  The console as a terminal -- termios and ioctl, Linux's values
*  =========================================================================== */
#define TOS_TCGETS      0x5401
#define TOS_TCSETS      0x5402
#define TOS_TCSETSW     0x5403
#define TOS_TCSETSF     0x5404
#define TOS_TIOCGWINSZ  0x5413
#define TOS_FIONREAD    0x541B
#define TOS_FIONBIO     0x5421

#define TOS_NCCS            20

/* c_iflag */
#define TOS_BRKINT      0x0002
#define TOS_INPCK       0x0010
#define TOS_ISTRIP      0x0020
#define TOS_INLCR       0x0040
#define TOS_IGNCR       0x0080
#define TOS_ICRNL       0x0100
#define TOS_IXON        0x0400
/* c_oflag */
#define TOS_OPOST       0x0001
#define TOS_ONLCR       0x0004
/* c_cflag */
#define TOS_CS8         0x0030
#define TOS_CREAD       0x0080
#define TOS_CLOCAL      0x0800
/* c_lflag */
#define TOS_ISIG        0x0001
#define TOS_ICANON      0x0002
#define TOS_ECHO        0x0008
#define TOS_ECHOE       0x0010
#define TOS_ECHOK       0x0020
#define TOS_ECHONL      0x0040
#define TOS_NOFLSH      0x0080
#define TOS_IEXTEN      0x8000
/* c_cc */
#define TOS_VINTR            0
#define TOS_VQUIT            1
#define TOS_VERASE           2
#define TOS_VKILL            3
#define TOS_VEOF             4
#define TOS_VTIME            5
#define TOS_VMIN             6
#define TOS_VSTART           8
#define TOS_VSTOP            9
#define TOS_VSUSP           10
#define TOS_VEOL            11
#define TOS_VWERASE         14

typedef struct
{
	uint32_t iflag;
	uint32_t oflag;
	uint32_t cflag;
	uint32_t lflag;
	uint8_t  cc[TOS_NCCS];
	uint32_t ispeed;
	uint32_t ospeed;
} tos_termios;

typedef struct
{
	uint16_t rows;
	uint16_t cols;
	uint16_t xpixel;
	uint16_t ypixel;
} tos_winsize;

/* ===========================================================================
*  Sockets -- Linux's values
*  =========================================================================== */
#define TOS_AF_INET          2
#define TOS_SOCK_STREAM      1
#define TOS_SOCK_DGRAM       2
#define TOS_SOCK_NONBLOCK    TOS_O_NONBLOCK   /* or'ed into socket()'s type */
#define TOS_SOCK_CLOEXEC     TOS_O_CLOEXEC

#define TOS_SOL_SOCKET       1
#define TOS_SO_REUSEADDR     2
#define TOS_SO_ERROR         4
#define TOS_SO_SNDBUF        7
#define TOS_SO_RCVBUF        8
#define TOS_SO_KEEPALIVE     9
#define TOS_IPPROTO_TCP      6
#define TOS_TCP_NODELAY      1

#define TOS_SHUT_RD          0
#define TOS_SHUT_WR          1
#define TOS_SHUT_RDWR        2

#define TOS_MSG_PEEK      0x0002
#define TOS_MSG_DONTWAIT  0x0040
#define TOS_MSG_NOSIGNAL  0x4000

#define TOS_SOCKNAME_LOCAL   0   /* sockname(): this end                   */
#define TOS_SOCKNAME_PEER    1   /* sockname(): the other end              */

/* Port and address in network byte order, as in struct sockaddr_in. */
typedef struct
{
	uint16_t family;
	uint16_t port;
	uint32_t addr;
	uint8_t  zero[8];
} tos_sockaddr_in;

/* ===========================================================================
*  Windows for programs
*
*  A program asks for a window with win_create() and gets a descriptor and a
*  pixel buffer mapped into its own memory. It draws into the buffer, tells
*  the desktop which part changed with win_ctl(TOS_WIN_DAMAGE), and reads
*  what happens to the window -- keys, the mouse, a request to close -- as
*  tos_win_event records with read() on the descriptor, or waits for them
*  with poll(). The desktop, and only the program that holds the screen,
*  uses the wm_* calls to see the windows and to hand events to them.
*  =========================================================================== */
#define TOS_WIN_TITLE_MAX    64
#define TOS_WIN_MIN          16   /* smallest width or height               */
#define TOS_WIN_MAX_W      1920
#define TOS_WIN_MAX_H      1080

#define TOS_PIXEL_XRGB8888   1    /* 32 bits, 0x00RRGGBB, pitch = width * 4 */

typedef struct
{
	int32_t  x;
	int32_t  y;
	int32_t  w;
	int32_t  h;
} tos_rect;

typedef struct
{
	uint32_t w;
	uint32_t h;
	uint32_t flags;        /* none defined yet; must be 0                 */
	char     title[TOS_WIN_TITLE_MAX];
} tos_win_create;

/* Where the buffer is, in the caller's own address space. */
typedef struct
{
	uint32_t addr;
	uint32_t size;
	uint32_t w;
	uint32_t h;
	uint32_t pitch;
	uint32_t format;       /* TOS_PIXEL_*                                 */
	uint32_t id;           /* the window's number, as the desktop sees it */
	uint32_t reserved;
} tos_win_info;

/* win_ctl() operations. */
#define TOS_WIN_DAMAGE       1    /* arg: const tos_rect *                  */
#define TOS_WIN_TITLE        2    /* arg: const char *                      */
#define TOS_WIN_RESIZE       3    /* arg: tos_win_info * -- w and h in, the
                                     new buffer out                         */

/* One event, 32 bytes. */
typedef struct
{
	uint16_t type;         /* TOS_EV_*                                    */
	uint16_t flags;
	uint32_t time_ms;      /* uptime when it happened                     */
	int32_t  x;            /* mouse: relative to the window's top left    */
	int32_t  y;
	uint32_t buttons;      /* mouse: bit 0 left, 1 right, 2 middle        */
	uint32_t key;          /* KEY: the character, as the console gives it */
	uint32_t a;            /* RESIZE: new width; otherwise 0              */
	uint32_t b;            /* RESIZE: new height                          */
} tos_win_event;

#define TOS_EV_KEY           1
#define TOS_EV_MOUSE_MOVE    2
#define TOS_EV_MOUSE_DOWN    3
#define TOS_EV_MOUSE_UP      4
#define TOS_EV_FOCUS_IN      5
#define TOS_EV_FOCUS_OUT     6
#define TOS_EV_CLOSE_REQ     7    /* the user clicked close; the program decides */
#define TOS_EV_FRAME         8    /* the last damage is on the screen now   */
#define TOS_EV_RESIZE        9    /* the desktop asks for a new size        */
#define TOS_EV_SHOWN        10
#define TOS_EV_HIDDEN       11
#define TOS_EV_DESKTOP_GONE 12    /* nobody shows the window any more       */
#define TOS_EV_DESKTOP_BACK 13

/* What wm_poll() reports about one window: what changed since it was last
*  asked. 112 bytes. */
typedef struct
{
	uint32_t id;
	uint32_t what;         /* TOS_WM_* bits                               */
	int32_t  pid;          /* the program that owns the window            */
	uint32_t w;
	uint32_t h;
	tos_rect damage;       /* the union of the damage, window-relative    */
	uint32_t reserved[3];
	char     title[TOS_WIN_TITLE_MAX];
} tos_wm_notice;

#define TOS_WM_NEW       0x01
#define TOS_WM_DAMAGE    0x02
#define TOS_WM_TITLE     0x04
#define TOS_WM_RESIZED   0x08
#define TOS_WM_CLOSED    0x10

/* Where wm_map() put a window's buffer in the desktop's address space. */
typedef struct
{
	uint32_t addr;
	uint32_t size;
	uint32_t w;
	uint32_t h;
	uint32_t pitch;
	uint32_t format;
} tos_wm_map;

/* ===========================================================================
*  Carried over -- the system, the screen, the console
*
*  Calls that TomatOS had before v0.8 and that POSIX has no word for: the
*  break, the kernel's own random numbers, what the system is doing, the
*  framebuffer and raw input for the desktop, and the console's scroll-back
*  for the desktop's Terminal. Until v0.8 they were calls 0, 2, 10, 24..26,
*  28..30, 33 and 34 with error codes of their own. They were given numbers
*  in the new blocks (70..75, 102..106) and the new convention -- -TOS_Exxx
*  -- and the old numbers are retired. The kernel still answers from the
*  same handlers, so the structures below are the old ones with fixed-width
*  fields: the same bytes, a name that does not collide with the C
*  library's.
*  =========================================================================== */

/* brk() and anything else that returns an address: an error is -4095..-1. */
#define TOS_IS_ERR(rc)       ((uint32_t)(rc) >= (uint32_t)-4095)

#define TOS_RANDOM_MAX       256   /* most bytes one getrandom() returns     */

/* What fb_map() hands back. The pitch is BYTES per row and is not width *
*  bytes: a card may pad a row. The channel positions are given because 32
*  bpp is usually but not always 0x00RRGGBB. 32 bytes. */
typedef struct
{
	uint32_t addr;         /* first byte, in the caller's space           */
	uint32_t size;         /* bytes mapped                                */
	uint32_t width;        /* pixels                                      */
	uint32_t height;
	uint32_t pitch;        /* BYTES per row                               */
	uint32_t bpp;          /* 32, 24, 16 or 15                            */
	uint8_t  red_pos;
	uint8_t  red_size;
	uint8_t  green_pos;
	uint8_t  green_size;
	uint8_t  blue_pos;
	uint8_t  blue_size;
	uint8_t  reserved[2];
} tos_fbinfo;

#define TOS_INPUT_KEY        1
#define TOS_INPUT_MOUSE      2

/* One thing the user did, for the holder of the screen. 36 bytes. */
typedef struct
{
	uint32_t type;         /* TOS_INPUT_KEY or TOS_INPUT_MOUSE            */
	uint32_t time_ms;
	int32_t  x;            /* mouse: where the pointer is now             */
	int32_t  y;
	int32_t  dx;           /* mouse: how far it moved this time           */
	int32_t  dy;
	uint32_t buttons;      /* mouse: which are down now                   */
	uint32_t changed;      /* mouse: which changed, 0 for a move          */
	uint32_t key;          /* key: the character                          */
} tos_input_event;

/* The mounted volume. Sizes in KIBIBYTES: a byte count in 32 bits stops at
*  4 GiB. 40 bytes. */
typedef struct
{
	char     type[8];      /* "FAT12" / "FAT16" / "FAT32", empty if none  */
	char     label[12];    /* the volume label, may be empty              */
	uint32_t total_kib;
	uint32_t free_kib;
	uint32_t cluster_bytes;
	int32_t  drive;        /* the ATA drive it sits on, -1 if none        */
} tos_fsinfo;

/* What the kernel is up to. Grows only at the end; the kernel fills in at
*  most the size it is given and says in .size how much that was. */
#define TOS_SYSINFO_VERSION  1

#define TOS_NET_CARD         0x01  /* a network card is driven               */
#define TOS_NET_UP           0x02  /* the stack is configured                */
#define TOS_NET_ADDRESS      0x04  /* it has an IPv4 address                 */
#define TOS_NET_DHCP         0x08  /* ... from a DHCP lease                  */

typedef struct
{
	uint32_t size;
	uint32_t version;
	uint32_t uptime_ms;
	uint32_t mem_total_kib;
	uint32_t mem_free_kib;
	uint32_t heap_used;
	uint32_t heap_total;
	uint32_t tasks;
	uint32_t tasks_blocked;
	uint32_t syscalls;
	uint32_t net_flags;    /* TOS_NET_*                                   */
	uint32_t net_ip;       /* host byte order, 0 if none                  */
	uint32_t net_mask;
	uint32_t net_gateway;
	uint32_t net_dns;
	char     net_card[16];
	char     kernel_version[16];
	char     kernel_build[16];
} tos_sysinfo;

#endif /* TOMATOS_ABI_H */
