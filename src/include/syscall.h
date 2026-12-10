/* TomatOS - System calls
*  Desc: The gate between ring 3 and the kernel.
*
*  User code triggers "int 0x80" with the call number in eax and up to three
*  arguments in ebx, ecx and edx. The return value comes back in eax. That is
*  the classic Linux i386 convention, chosen because it needs nothing beyond
*  what this kernel already has -- sysenter would require MSR setup and a
*  fixed kernel entry stack.
*
*  The IDT gate for 0x80 is the only one with DPL 3: every other vector stays
*  DPL 0, so ring 3 cannot fake a page fault or an IRQ.
*/
#ifndef __SYSCALL_H
#define __SYSCALL_H

#include "typedefs.h"
#include "system.h"

#define SYSCALL_VECTOR   0x80
#define SYSCALL_MAX      128     /* table size: TOS_SYSCALL_MAX, abi/tomatos/abi.h */

/* Call numbers. Keep them stable, user code encodes them literally.
*
*  Arguments live in ebx, ecx, edx, esi, edi in that order -- the first three
*  are the original convention, esi and edi were added for SYS_READ, which
*  genuinely needs four. */
#define SYS_EXIT         0       /* exit(status)            -- does not return */
#define SYS_WRITE        1       /* write(text)             -- prints a string */
#define SYS_GETPID       2       /* getpid()                                   */
#define SYS_SLEEP        3       /* sleep(ms)                                  */
#define SYS_PUTCH        4       /* putch(c)                                   */
#define SYS_UPTIME       5       /* uptime()   -- milliseconds since boot      */
#define SYS_GETCH        6       /* getch()    -- one key, blocks              */
#define SYS_PEEKCH       7       /* peekch()   -- one key or 0, never blocks   */
#define SYS_CLS          8       /* cls()                                      */
#define SYS_SETCOLOR     9       /* setcolor(foreground, background)           */
#define SYS_FSINFO      10       /* fsinfo(sys_fsinfo *out)                    */
#define SYS_STAT        11       /* stat(path, uint32_t *size)                 */
#define SYS_READ        12       /* read(path, offset, len, buf) -> bytes read */
#define SYS_READDIR     13       /* readdir(path, index, sys_dirent *out)      */
#define SYS_SPAWN       14       /* spawn(path, args, prio) -> pid             */

/* Networking. These are what let a program do something on its own behalf
*  rather than asking the shell to do it -- the reason "fetch" is a program on
*  the disk and not another command compiled into the kernel.
*
*  By default all five BLOCK, with a timeout of their own: the task is
*  descheduled while it waits (vector 0x80 is a trap gate) and everything else
*  keeps running. That suits a program that does one thing at a time, like
*  "fetch".
*
*  A program with an event loop -- a window that has to keep answering the
*  mouse while a page loads -- cannot sit in a call for fifteen seconds, and
*  this kernel has no call that waits for "a key OR a packet". So such a
*  program switches its network calls to NOT WAITING with SYS_NETOPT, and then
*  asks again on every turn of its loop:
*    - resolve answers from the cache, or starts or continues a lookup and
*      answers SYS_EAGAIN until there is an address -- one name at a time,
*      as asking for another gives the first up;
*    - connect sends the SYN and hands back the handle at once; SYS_NETSTATE
*      says when it is open, or that it was refused;
*    - send and recv move what they can and answer SYS_EAGAIN instead of
*      waiting when that is nothing.
*  close never waits, in either mode: the kernel finishes the close itself.
*/
#define SYS_RESOLVE     15       /* resolve(name, uint32_t *ip)                */
#define SYS_CONNECT     16       /* connect(ip, port) -> handle                */
#define SYS_SEND        17       /* send(handle, buf, len) -> bytes taken      */
#define SYS_RECV        18       /* recv(handle, buf, len) -> bytes, 0 = ended */
#define SYS_CLOSE       19       /* close(handle)                              */

/* Writing to the filesystem. Deliberately the same shape as SYS_READ -- a
*  path, an offset and a length, no handle -- so that the read and write sides
*  of a file look alike and neither needs a descriptor table in the kernel.
*
*  The cost of that symmetry is that every call re-walks the directory and the
*  cluster chain, which for a program writing a page in 4 KB pieces is a real
*  cost. It is accepted for the same reason as on the read side: a descriptor
*  table is per-task state to allocate, validate, inherit and leak, and this is
*  a filesystem a shell writes files to, not a database. */
#define SYS_FCREATE     20       /* fcreate(path)                              */
#define SYS_FWRITE      21       /* fwrite(path, offset, len, buf) -> written   */
#define SYS_UNLINK      22       /* unlink(path)                               */
#define SYS_TRUNCATE    23       /* truncate(path, size)                       */

/* The screen, and what the user does to it.
*
*  These three are what let a graphical program be a program rather than
*  another thing compiled into the kernel. SYS_MAPFB is the first call in this
*  kernel that puts HARDWARE into a ring 3 address space -- the framebuffer is
*  a window onto the card, not memory, and a program holding it can draw
*  anything anywhere on the screen. That is the point of it, and it is also
*  why it is an ownership transfer rather than a mapping: the kernel's own
*  console lives on that screen too, and the two cannot both have it.
*
*  Ownership is released by SYS_UNMAPFB, and by the task ending -- the same
*  cleanup on exit the network calls already do, and for the same reason. A
*  program that crashes must not leave the machine with a screen nobody
*  repaints. */
#define SYS_MAPFB       24       /* mapfb(sys_fbinfo *out)                     */
#define SYS_UNMAPFB     25       /* unmapfb()                                  */
#define SYS_INPUT       26       /* input(sys_input_event *out, timeout_ms)    */

/* What a desktop puts in its corners. Both are read-only views of state the
*  kernel already keeps -- the clock its status bar shows, the counters the
*  shell's "mem" and "ps" print -- handed to ring 3 so a program that holds the
*  screen can show them, since the status bar that used to is underneath it.
*
*  SYS_SYSINFO takes the size of the caller's structure and fills at most that
*  much. The structure only ever grows at the END, so a program compiled
*  against an older, shorter sys_sysinfo still gets exactly the fields it knows
*  about, and a newer program on an older kernel finds the size it got back in
*  the first field rather than reading garbage past it. */
#define SYS_TIME        27       /* time(sys_datetime *out)                    */
#define SYS_SYSINFO     28       /* sysinfo(sys_sysinfo *out, size) -> bytes   */

/* Unpredictable bytes from the kernel's generator (random.c), for keys. At
*  most SYS_RANDOM_MAX per call; the return value is the number written. The
*  call waits until the generator is seeded, which is a few hundred
*  milliseconds after boot at the very most and in practice never. */
#define SYS_GETRANDOM   29       /* getrandom(buf, len) -> bytes               */
#define SYS_RANDOM_MAX  256

/* A program's heap: the pages from the end of its image up to the BREAK.
*  brk(0) answers the current break; brk(addr) moves it there, mapping fresh
*  zeroed pages or handing pages back, and answers the new break or
*  SYS_ENOMEM. The break is a user address and may be above 2 GiB, so the
*  result is to be read unsigned -- the error codes are the only values in the
*  top 16 bytes of the address space, which is kernel half and never a break.
*
*  Mapped at once, never on a page fault: nothing in this kernel maps on a
*  fault, and every system call that takes a buffer wants it present. */
#define SYS_BRK         30       /* brk(addr) -> break                         */

/* The network calls' mode, and what a connection is doing -- see the note at
*  SYS_RESOLVE. SYS_NETOPT sets an option for the calling task alone and
*  answers its previous value; it is cleared when the task ends. */
#define SYS_NETOPT      31       /* netopt(option, value) -> previous value    */
#define SYS_NETSTATE    32       /* netstate(handle, sys_connstate *out)        */

#define SYS_NETOPT_NOWAIT  1     /* 1 = network calls answer SYS_EAGAIN        */

/* The console as a terminal sees it: what it printed, as a byte stream from
*  a position the caller keeps, and keys typed into it by the program that
*  has the screen. See "The console for a Terminal window" in syscall.c. */
#define SYS_CONREAD     33       /* conread(&pos, buf, len) -> bytes           */
#define SYS_CONWRITE    34       /* conwrite(keys, len) -> keys taken          */

/* Error returns. Negative so a valid result stays distinguishable. */
#define SYS_ENOSYS       (-1)    /* no such call number                        */
#define SYS_EFAULT       (-2)    /* argument pointer outside the caller's reach */
#define SYS_ENOENT       (-3)    /* no such file, or nothing is mounted        */
#define SYS_EIO          (-4)    /* the driver below refused                   */
#define SYS_EINVAL       (-5)    /* an argument makes no sense                 */
#define SYS_ENOMEM       (-6)    /* out of memory, or no task slot left        */
#define SYS_ENETDOWN     (-7)    /* no card, or the stack is not configured    */
#define SYS_ETIMEDOUT    (-8)    /* nothing answered in the time allowed       */
#define SYS_ECONNRESET   (-9)    /* the peer refused or reset the connection   */
#define SYS_EEXIST      (-10)    /* the file is already there                  */
#define SYS_EROFS       (-11)    /* nothing mounted, or it cannot be written   */
#define SYS_ENOSPC      (-12)    /* the volume is full                         */
#define SYS_ENODEV      (-13)    /* there is no framebuffer to map             */
#define SYS_EBUSY       (-14)    /* another task holds the screen              */
#define SYS_EAGAIN      (-15)    /* not yet -- nothing to do now, ask again    */

/* ---------------------------------------------------------------------------
*  Structures crossing the gate
*
*  These are ABI, not internal types: a program on disk may have been compiled
*  against an older kernel, so the layout is fixed deliberately rather than
*  left to the compiler. Every field is a fixed width, char arrays are sized
*  so that no padding is inserted, and nothing is ever appended in the middle.
*  The same declarations exist in user/include/syscall.h and have to move in step --
*  see the note at the top of that file for why they are copies and not a
*  shared include. */

#define SYS_NAME_MAX     16      /* 8.3 plus dot plus terminator, rounded up  */

#define SYS_DIRENT_DIR   0x01    /* the entry is a directory                  */

typedef struct
{
	char     name[SYS_NAME_MAX];
	uint32_t size;               /* bytes; 0 for a directory                 */
	uint32_t flags;              /* SYS_DIRENT_DIR                           */
} sys_dirent;

/* What SYS_MAPFB hands back. Everything a program needs to put a pixel down
*  without guessing anything: where the memory is IN ITS OWN address space, how
*  far apart two rows are, and where the colour channels sit.
*
*  The pitch is not width * bytes. A card may pad a row and several do, so a
*  program computing the stride instead of reading it draws a picture that
*  shears diagonally. The channel positions are supplied for the same reason --
*  32 bpp is usually but not always 0x00RRGGBB. */
typedef struct
{
	uint32_t addr;               /* first byte, in the caller's address space */
	uint32_t size;               /* bytes mapped, pitch * height rounded up   */
	uint32_t width;              /* pixels                                    */
	uint32_t height;
	uint32_t pitch;              /* BYTES per row -- not width * bytes        */
	uint32_t bpp;                /* bits per pixel: 32, 24, 16 or 15          */
	uint8_t  red_pos;            /* channel positions and widths, in bits     */
	uint8_t  red_size;
	uint8_t  green_pos;
	uint8_t  green_size;
	uint8_t  blue_pos;
	uint8_t  blue_size;
	uint8_t  reserved[2];
} sys_fbinfo;

/* One thing the user did. Deliberately one type for the keyboard and the
*  mouse: a program with a pointer and a keyboard has to wait for whichever
*  comes first, and two queues would mean waiting on two things at once --
*  which this kernel's scheduler cannot express. */
#define SYS_INPUT_KEY    1
#define SYS_INPUT_MOUSE  2

typedef struct
{
	uint32_t type;               /* SYS_INPUT_KEY or SYS_INPUT_MOUSE          */
	uint32_t time_ms;            /* uptime when it happened                   */
	int32_t  x;                  /* mouse: where the pointer is now           */
	int32_t  y;
	int32_t  dx;                 /* mouse: how far it moved this time         */
	int32_t  dy;
	uint32_t buttons;            /* mouse: which are down now                 */
	uint32_t changed;            /* mouse: which changed, 0 for a plain move  */
	uint32_t key;                /* key: the character                        */
} sys_input_event;

typedef struct
{
	char     type[8];            /* "FAT12" / "FAT16", empty if not mounted  */
	char     label[12];          /* volume label, may be empty               */
	uint32_t total_kib;             /* KIBIBYTES, not bytes -- a byte count in
	                                 *  32 bits stops at 4 GB and cannot
	                                 *  describe the FAT32 media this now
	                                 *  mounts. Both round down. */
	uint32_t free_kib;
	uint32_t cluster_bytes;
	int32_t  drive;              /* ATA drive it sits on, -1 if none         */
} sys_fsinfo;

/* The wall clock, as SYS_TIME hands it out: LOCAL time, already converted
*  from the RTC's UTC by timer.c's time zone rule, so every program and the
*  status bar agree on what time it is. weekday 0 is Sunday.
*
*  SYS_TIME_PLAUSIBLE clear means the RTC produced something that is not a
*  date (a flat CMOS battery does that); the fields are then the raw reading
*  and no offset was applied, and a program should say "no clock" rather than
*  show them. */
#define SYS_TIME_DST        0x01     /* summer time is in effect               */
#define SYS_TIME_PLAUSIBLE  0x02     /* the reading is a real date             */

typedef struct
{
	uint32_t year;               /* four digits                              */
	uint32_t month;              /* 1..12                                    */
	uint32_t day;                /* 1..31                                    */
	uint32_t hour;               /* 0..23                                    */
	uint32_t minute;
	uint32_t second;
	uint32_t weekday;            /* 0 = Sunday .. 6 = Saturday               */
	int32_t  utc_offset_min;     /* what was added to UTC                    */
	uint32_t flags;              /* SYS_TIME_*                               */
} sys_datetime;

/* What SYS_SYSINFO hands back. Version 1. Fields are only ever appended. */
#define SYS_SYSINFO_VERSION  1

#define SYS_NET_CARD        0x01     /* a network card is driven               */
#define SYS_NET_UP          0x02     /* the stack is configured                */
#define SYS_NET_ADDRESS     0x04     /* it has an IPv4 address                 */
#define SYS_NET_DHCP        0x08     /* ... and got it from a DHCP lease       */

typedef struct
{
	uint32_t size;               /* bytes the kernel filled in               */
	uint32_t version;            /* SYS_SYSINFO_VERSION                      */
	uint32_t uptime_ms;
	uint32_t mem_total_kib;      /* RAM the frame allocator manages          */
	uint32_t mem_free_kib;       /* of which free                            */
	uint32_t heap_used;          /* kernel heap, bytes                       */
	uint32_t heap_total;
	uint32_t tasks;              /* running or blocked                       */
	uint32_t tasks_blocked;
	uint32_t syscalls;           /* served since boot                        */
	uint32_t net_flags;          /* SYS_NET_*                                */
	uint32_t net_ip;             /* host byte order, 0 if none               */
	uint32_t net_mask;
	uint32_t net_gateway;
	uint32_t net_dns;
	char     net_card[16];       /* driver name, empty without a card        */
	char     kernel_version[16]; /* "0.5"                                    */
	char     kernel_build[16];   /* build stamp                              */
} sys_sysinfo;

/* What SYS_NETSTATE hands back about one connection. */
#define SYS_NET_CONNECTING   1   /* the handshake is under way                 */
#define SYS_NET_OPEN         2   /* both directions open                       */
#define SYS_NET_PEER_CLOSED  3   /* the peer has finished sending; ours is open */
#define SYS_NET_CLOSED       4   /* over: refused, reset, or given up on       */

#define SYS_NET_RESET     0x01   /* flags: it ended in a reset or a refusal    */

typedef struct
{
	int32_t  state;              /* SYS_NET_*                                  */
	uint32_t readable;           /* bytes recv() would hand over now           */
	uint32_t writable;           /* bytes send() would take now                */
	uint32_t flags;              /* SYS_NET_RESET                              */
} sys_connstate;

/* Installs the IDT gate for 0x80 with DPL 3. Call after idt_install(). */
extern void syscall_install(void);

/* Entry point called by the assembly stub in start.asm. Reads the call
*  number and arguments out of the saved register set and writes the result
*  back into r->eax, so the iret hands it to the caller. */
extern struct regs *syscall_handler(struct regs *r);

/* Number of system calls served since boot -- shown by the shell. */
extern uint32_t syscall_count(void);

/* The pid holding the framebuffer through SYS_MAPFB, or -1. The shell asks,
*  so that it keeps waiting for a program that has the screen instead of
*  giving up after RUN_WAIT_MS and stealing its keyboard. */
extern int syscall_fb_owner(void);

#endif
