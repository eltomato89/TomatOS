/* TomatOS - User space system call interface
*  Desc: The whole "libc" a TomatOS program gets: inline "int 0x80" wrappers.
*
*  This header is deliberately self contained. A user program is built
*  separately from the kernel and must not depend on kernel internals -- it
*  is a different address space, a different privilege level and, once there
*  is a filesystem, a different binary on disk that may well be older than
*  the kernel booting it. So nothing from src/include/ is included here.
*
*  The call numbers below are COPIES of the ones in src/include/syscall.h.
*  They are part of the kernel's ABI and the kernel promises to keep them
*  stable ("Keep them stable, user code encodes them literally"), but if that
*  list ever changes, this one has to be changed in step -- there is no
*  compiler on either side that would catch a mismatch.
*
*  The convention, also from src/include/syscall.h:
*
*      eax  call number         eax  return value
*      ebx  first argument
*      ecx  second argument
*      edx  third argument
*
*  Vector 0x80 is the only IDT gate with DPL 3, so it is the only way in.
*/
#ifndef __USER_SYSCALL_H
#define __USER_SYSCALL_H

/* --- Call numbers -- mirror of src/include/syscall.h -------------------- */
#define SYS_EXIT     0       /* exit(status)   -- does not return          */
#define SYS_WRITE    1       /* write(text)    -- prints a NUL terminated
                              *                   string, returns its length */
#define SYS_GETPID   2       /* getpid()                                    */
#define SYS_SLEEP    3       /* sleep(ms)                                   */
#define SYS_PUTCH    4       /* putch(c)       -- one character             */
#define SYS_UPTIME   5       /* uptime()       -- milliseconds since boot   */
#define SYS_GETCH    6       /* getch()        -- one key, blocks           */
#define SYS_PEEKCH   7       /* peekch()       -- one key or 0, never blocks */
#define SYS_CLS      8       /* cls()                                       */
#define SYS_SETCOLOR 9       /* setcolor(foreground, background)            */
#define SYS_FSINFO  10       /* fsinfo(sys_fsinfo *out)                     */
#define SYS_STAT    11       /* stat(path, unsigned long *size)             */
#define SYS_READ    12       /* read(path, offset, len, buf) -> bytes read  */
#define SYS_READDIR 13       /* readdir(path, index, sys_dirent *out)       */
#define SYS_SPAWN   14       /* spawn(path, args, prio) -> pid              */
#define SYS_RESOLVE 15       /* resolve(name, unsigned long *ip)            */
#define SYS_CONNECT 16       /* connect(ip, port) -> handle                 */
#define SYS_SEND    17       /* send(handle, buf, len) -> bytes taken       */
#define SYS_RECV    18       /* recv(handle, buf, len) -> bytes, 0 = ended  */
#define SYS_CLOSE   19       /* close(handle)                               */
#define SYS_FCREATE 20       /* fcreate(path)                               */
#define SYS_FWRITE  21       /* fwrite(path, offset, len, buf) -> written    */
#define SYS_UNLINK  22       /* unlink(path)                                */
#define SYS_TRUNCATE 23      /* truncate(path, size)                        */
#define SYS_MAPFB   24       /* mapfb(sys_fbinfo *out)                      */
#define SYS_UNMAPFB 25       /* unmapfb()                                   */
#define SYS_INPUT   26       /* input(sys_input_event *out, timeout_ms)     */
#define SYS_TIME    27       /* time(sys_datetime *out)                     */
#define SYS_SYSINFO 28       /* sysinfo(sys_sysinfo *out, size) -> bytes    */
#define SYS_GETRANDOM 29     /* getrandom(buf, len) -> bytes                */
#define SYS_BRK     30       /* brk(addr) -> the break, or SYS_ENOMEM       */
#define SYS_NETOPT  31       /* netopt(option, value) -> previous value     */
#define SYS_NETSTATE 32      /* netstate(handle, sys_connstate *out)         */
#define SYS_CONREAD 33       /* conread(&pos, buf, len) -> bytes            */
#define SYS_CONWRITE 34      /* conwrite(keys, len) -> keys taken           */

#define SYS_NETOPT_NOWAIT 1  /* 1 = network calls answer SYS_EAGAIN         */
#define SYS_RANDOM_MAX 256   /* most bytes one getrandom call returns       */

/* --- Error returns -- mirror of src/include/syscall.h ------------------- */
#define SYS_ENOSYS   (-1)    /* no such call number                         */
#define SYS_EFAULT   (-2)    /* argument pointer outside the caller's reach */
#define SYS_ENOENT   (-3)    /* no such file, or nothing is mounted         */
#define SYS_EIO      (-4)    /* the driver below refused                    */
#define SYS_EINVAL   (-5)    /* an argument makes no sense                  */
#define SYS_ENOMEM   (-6)    /* out of memory, or no task slot left         */
#define SYS_ENETDOWN (-7)    /* no card, or the stack is not configured     */
#define SYS_ETIMEDOUT (-8)   /* nothing answered in the time allowed        */
#define SYS_ECONNRESET (-9)  /* the peer refused or reset the connection    */
#define SYS_EEXIST  (-10)    /* the file is already there                   */
#define SYS_EROFS   (-11)    /* nothing mounted, or it cannot be written     */
#define SYS_ENOSPC  (-12)    /* the volume is full                          */
#define SYS_ENODEV  (-13)    /* there is no framebuffer to map              */
#define SYS_EBUSY   (-14)    /* another task holds the screen               */
#define SYS_EAGAIN  (-15)    /* not yet -- nothing to do now, ask again     */

/* --- Structures crossing the gate -- mirror of src/include/syscall.h ----
*
*  Fixed layout on purpose: this program may be read from disk by a kernel
*  newer than the compiler that built it. Field widths are spelled out rather
*  than left to <stdint.h>, which does not exist here.
*/
#define SYS_NAME_MAX 16      /* 8.3 plus dot plus terminator, rounded up    */
#define SYS_DIRENT_DIR 0x01  /* the entry is a directory                    */

typedef struct
{
	char          name[SYS_NAME_MAX];
	unsigned long size;              /* bytes; 0 for a directory            */
	unsigned long flags;             /* SYS_DIRENT_DIR                      */
} sys_dirent;

/* What sys_mapfb() hands back -- mirror of src/include/syscall.h.
*
*  The pitch is BYTES per row and is not width * bytes: a card may pad a row,
*  and computing the stride instead of reading it draws a picture that shears
*  diagonally. The channel positions are given for the same reason; 32 bpp is
*  usually but not always 0x00RRGGBB. */
typedef struct
{
	unsigned long addr;              /* first byte, in this program's space   */
	unsigned long size;              /* bytes mapped                          */
	unsigned long width;             /* pixels                                */
	unsigned long height;
	unsigned long pitch;             /* BYTES per row                         */
	unsigned long bpp;               /* 32, 24, 16 or 15                      */
	unsigned char red_pos;
	unsigned char red_size;
	unsigned char green_pos;
	unsigned char green_size;
	unsigned char blue_pos;
	unsigned char blue_size;
	unsigned char reserved[2];
} sys_fbinfo;

#define SYS_INPUT_KEY    1
#define SYS_INPUT_MOUSE  2

/* One thing the user did. One type for keyboard and mouse on purpose: a
*  program with both has to wait for whichever comes first, and two queues
*  would mean waiting on two things at once, which this kernel cannot do. */
typedef struct
{
	unsigned long type;              /* SYS_INPUT_KEY or SYS_INPUT_MOUSE      */
	unsigned long time_ms;
	long          x;                 /* mouse: where the pointer is now       */
	long          y;
	long          dx;                /* mouse: how far it moved this time     */
	long          dy;
	unsigned long buttons;           /* mouse: which are down now             */
	unsigned long changed;           /* mouse: which changed, 0 for a move    */
	unsigned long key;               /* key: the character                    */
} sys_input_event;

typedef struct
{
	char          type[8];           /* "FAT12" / "FAT16", empty if unmounted */
	char          label[12];         /* volume label, may be empty          */
	unsigned long total_kib;             /* KIBIBYTES, not bytes -- a byte count in
	                                 *  32 bits stops at 4 GB and cannot
	                                 *  describe the FAT32 media this now
	                                 *  mounts. Both round down. */
	unsigned long free_kib;
	unsigned long cluster_bytes;
	long          drive;             /* ATA drive it sits on, -1 if none    */
} sys_fsinfo;

/* The wall clock -- mirror of src/include/syscall.h. LOCAL time, already
*  converted from the RTC's UTC by the kernel, so a program does no time zone
*  arithmetic of its own. weekday 0 is Sunday. Without SYS_TIME_PLAUSIBLE the
*  fields are whatever the RTC held and should not be shown as a time. */
#define SYS_TIME_DST        0x01
#define SYS_TIME_PLAUSIBLE  0x02

typedef struct
{
	unsigned long year;
	unsigned long month;             /* 1..12                               */
	unsigned long day;               /* 1..31                               */
	unsigned long hour;              /* 0..23                               */
	unsigned long minute;
	unsigned long second;
	unsigned long weekday;           /* 0 = Sunday                          */
	long          utc_offset_min;
	unsigned long flags;             /* SYS_TIME_*                          */
} sys_datetime;

/* What the kernel is up to -- mirror of src/include/syscall.h. Grows only at
*  the end; the kernel fills in at most the size it is given and says in .size
*  how much that was. */
#define SYS_SYSINFO_VERSION 1

#define SYS_NET_CARD        0x01     /* a network card is driven            */
#define SYS_NET_UP          0x02     /* the stack is configured             */
#define SYS_NET_ADDRESS     0x04     /* it has an IPv4 address              */
#define SYS_NET_DHCP        0x08     /* ... from a DHCP lease               */

typedef struct
{
	unsigned long size;
	unsigned long version;
	unsigned long uptime_ms;
	unsigned long mem_total_kib;
	unsigned long mem_free_kib;
	unsigned long heap_used;
	unsigned long heap_total;
	unsigned long tasks;
	unsigned long tasks_blocked;
	unsigned long syscalls;
	unsigned long net_flags;         /* SYS_NET_*                           */
	unsigned long net_ip;            /* host byte order, 0 if none          */
	unsigned long net_mask;
	unsigned long net_gateway;
	unsigned long net_dns;
	char          net_card[16];
	char          kernel_version[16];
	char          kernel_build[16];
} sys_sysinfo;

/* What sys_netstate() says about one connection. */
#define SYS_NET_CONNECTING   1   /* the handshake is under way                */
#define SYS_NET_OPEN         2   /* both directions open                      */
#define SYS_NET_PEER_CLOSED  3   /* the peer has finished sending; ours is open */
#define SYS_NET_CLOSED       4   /* over: refused, reset, or given up on      */

#define SYS_NET_RESET     0x01   /* flags: it ended in a reset or a refusal   */

typedef struct
{
	long          state;             /* SYS_NET_*                             */
	unsigned long readable;          /* bytes sys_recv() would hand over now  */
	unsigned long writable;          /* bytes sys_send() would take now       */
	unsigned long flags;             /* SYS_NET_RESET                         */
} sys_connstate;


/* ------------------------------------------------------------------ */
/* The raw gate                                                        */
/* ------------------------------------------------------------------ */

/* One wrapper per argument count. They are __inline__ rather than plain
*  inline because the programs are built as -std=gnu89, where "inline" alone
*  still carries the old semantics.
*
*  The "memory" clobber is not paranoia: SYS_WRITE reads a buffer the
*  compiler has just filled in, so the stores must not be sunk past the trap.
*
*  ebx can be used as a plain input operand here because the programs are
*  built -fno-pic: nothing needs it as a GOT pointer. The kernel restores the
*  full register set from the stack frame its stub pushed, so ebx, ecx and
*  edx come back unchanged; only eax carries the result.
*/

static __inline__ int syscall0(int num)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num)
	                     : "memory");
	return ret;
}

static __inline__ int syscall1(int num, int arg1)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(arg1)
	                     : "memory");
	return ret;
}

static __inline__ int syscall2(int num, int arg1, int arg2)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(arg1), "c"(arg2)
	                     : "memory");
	return ret;
}

static __inline__ int syscall3(int num, int arg1, int arg2, int arg3)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(arg1), "c"(arg2), "d"(arg3)
	                     : "memory");
	return ret;
}

/* Four arguments. esi joins the set for SYS_READ, whose (path, offset, len,
*  buffer) genuinely does not fit in three -- splitting it into an open/read
*  pair would have meant a file descriptor table in the kernel, which for a
*  read only filesystem buys nothing but state to get wrong. */
static __inline__ int syscall4(int num, int arg1, int arg2, int arg3, int arg4)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(arg1), "c"(arg2), "d"(arg3), "S"(arg4)
	                     : "memory");
	return ret;
}


/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

/* Terminates the caller. The kernel replaces the saved context with the next
*  runnable task's, so the "int 0x80" never returns -- the loop afterwards
*  only exists so the compiler knows that too and does not warn about falling
*  off the end of a noreturn function. */
static __inline__ void sys_exit(int status)
{
	syscall1(SYS_EXIT, status);
	for(;;) { }
}

/* Prints a NUL terminated string. Returns the number of characters written,
*  or SYS_EFAULT if the string does not lie in readable user memory. The
*  kernel rejects anything longer than 1023 characters outright. */
static __inline__ int sys_write(const char *text)
{
	return syscall1(SYS_WRITE, (int)text);
}

/* Task id of the caller. */
static __inline__ int sys_getpid(void)
{
	return syscall0(SYS_GETPID);
}

/* Blocks for roughly ms milliseconds. Values <= 0 return immediately, large
*  values are capped by the kernel's timer. */
static __inline__ int sys_sleep(int ms)
{
	return syscall1(SYS_SLEEP, ms);
}

/* Prints a single character. Returns 1. */
static __inline__ int sys_putch(int c)
{
	return syscall1(SYS_PUTCH, c);
}

/* Milliseconds since boot. */
static __inline__ int sys_uptime(void)
{
	return syscall0(SYS_UPTIME);
}

/* Waits for a key and returns it. Blocks: the task is descheduled while the
*  keyboard is idle, it does not spin. */
static __inline__ int sys_getch(void)
{
	return syscall0(SYS_GETCH);
}

/* The same, but returns 0 straight away when nothing was typed. For a program
*  that has to keep doing something while it watches the keyboard. */
static __inline__ int sys_peekch(void)
{
	return syscall0(SYS_PEEKCH);
}

/* Clears the screen and puts the cursor in the top left corner. */
static __inline__ int sys_cls(void)
{
	return syscall0(SYS_CLS);
}

/* Sets the colour of everything printed from here on. */
static __inline__ int sys_setcolor(int foreground, int background)
{
	return syscall2(SYS_SETCOLOR, foreground, background);
}

/* Fills in what is mounted. Returns 0, or SYS_ENOENT if nothing is. Named
*  after the call it makes rather than after the struct it fills, so that the
*  struct can keep the obvious name. */
static __inline__ int sys_statfs(sys_fsinfo *out)
{
	return syscall1(SYS_FSINFO, (int)out);
}

/* Size of a file in bytes. Returns 0 on success, SYS_ENOENT if there is no
*  such file. */
static __inline__ int sys_stat(const char *path, unsigned long *size)
{
	return syscall2(SYS_STAT, (int)path, (int)size);
}

/* Reads up to len bytes from offset. Returns how many were actually read,
*  which is short at the end of the file and 0 past it. There is no file
*  descriptor and no file position: every call names the file and says where
*  to start, so nothing has to be opened, closed or leaked. */
static __inline__ int sys_read(const char *path, unsigned long offset,
                               unsigned long len, void *buf)
{
	return syscall4(SYS_READ, (int)path, (int)offset, (int)len, (int)buf);
}

/* Entry number "index" of a directory, counting from 0. Returns 0 on
*  success and SYS_ENOENT once the directory is exhausted -- which is how a
*  caller knows to stop. */
static __inline__ int sys_readdir(const char *path, int index, sys_dirent *out)
{
	return syscall3(SYS_READDIR, (int)path, index, (int)out);
}

/* Loads a program from disk and starts it as a task of its own. args is the
*  command line it will find in argv, or 0 for none. Returns the new pid, or
*  a negative error. It does NOT wait for the program to finish. */
static __inline__ int sys_spawn(const char *path, const char *args, int prio)
{
	return syscall3(SYS_SPAWN, (int)path, (int)args, prio);
}

/* --- Networking --------------------------------------------------------
*
*  By default all five block, each with a timeout of its own. Blocking costs
*  nothing here -- the task is descheduled while it waits and everything else
*  keeps running -- and it is the simplest shape for a program that does one
*  thing at a time.
*
*  A program with an event loop calls sys_netopt(SYS_NETOPT_NOWAIT, 1) once,
*  and from then on its network calls come back at once: SYS_EAGAIN where
*  they would have waited, sys_connect() with the handle as soon as the SYN
*  is out. sys_netstate() says what a connection is doing in between. The
*  program asks again on its next turn -- there is no call that waits for a
*  key OR a packet, so the 20 ms tick of sys_input() is the rhythm.
*
*  sys_close() never waits, in either mode.
*/

/* Turns a name into an address. Returns 0 and fills in *ip, or a negative
*  error -- SYS_ENETDOWN when no DNS server is known, which means no lease has
*  been obtained yet. Not waiting: SYS_EAGAIN until the answer is in.
*
*  One lookup at a time, machine-wide, and per program one name at a time:
*  asking for another name while a lookup is under way gives that lookup up
*  and starts the new one. A program with several names asks for them one
*  after the other -- alternating would restart both forever. */
static __inline__ int sys_resolve(const char *name, unsigned long *ip)
{
	return syscall2(SYS_RESOLVE, (int)name, (int)ip);
}

/* Opens a TCP connection and waits for the handshake. Returns a handle, or a
*  negative error: SYS_ECONNRESET when the peer refused, SYS_ETIMEDOUT when
*  nothing answered at all. The address is in host order, as everywhere.
*  Not waiting: the handle comes back as soon as the SYN is out, and
*  sys_netstate() says when the connection is open or that it failed. */
static __inline__ int sys_connect(unsigned long ip, int port)
{
	return syscall2(SYS_CONNECT, (int)ip, port);
}

/* Sends. Returns how many bytes were taken, which can be fewer than offered --
*  the caller sends the rest afterwards. */
static __inline__ int sys_send(int handle, const void *buf, unsigned long len)
{
	return syscall3(SYS_SEND, handle, (int)buf, (int)len);
}

/* Receives. Blocks until something arrives. Returns the number of bytes, or
*  0 once the peer has closed and everything it sent has been read -- 0 is the
*  end of the stream, not an error, and a reader stops there. Not waiting:
*  SYS_EAGAIN instead of blocking, so 0 still means only the end. */
static __inline__ int sys_recv(int handle, void *buf, unsigned long len)
{
	return syscall3(SYS_RECV, handle, (int)buf, (int)len);
}

/* Closes our end and gives the handle back at once. The kernel finishes the
*  close on its own -- the connection may linger in "netstat" for a while,
*  which is the protocol working correctly and not a leak. Data that was never
*  read ends it with a reset rather than a FIN. */
static __inline__ int sys_close(int handle)
{
	return syscall1(SYS_CLOSE, handle);
}

/* Sets one of this program's network options and returns its old value.
*  SYS_NETOPT_NOWAIT is the only one: 1 makes the network calls answer
*  SYS_EAGAIN instead of waiting. */
static __inline__ int sys_netopt(int option, int value)
{
	return syscall2(SYS_NETOPT, option, value);
}

/* What a connection is doing, without waiting: open yet, how much can be read
*  and written right now, and whether it is over. Returns 0 and fills *out, or
*  SYS_EINVAL for a handle that is not this program's. */
static __inline__ int sys_netstate(int handle, sys_connstate *out)
{
	return syscall2(SYS_NETSTATE, handle, (int)out);
}

/* --- The console, for a terminal --------------------------------------
*
*  What the kernel's console printed, as a stream of bytes, and a way to
*  type into it: the two ends of a terminal. The desktop's Terminal window is
*  built on them.
*
*  sys_conread() copies what was printed from *pos on, at most len bytes, and
*  moves *pos past them; it never waits, and 0 means nothing new. Start with
*  *pos = 0 to get the oldest bytes the kernel still keeps (32 KiB). If *pos
*  moved by more than the count returned, bytes in between were lost. The
*  bytes are text in CP437, with \n for "start of the next line", \r, \b,
*  \t, and two escape sequences: ESC [ fg ; bg m for a colour (ANSI numbers,
*  30-37 and 90-97 for the text, 40-47 and 100-107 for the background) and
*  ESC [ 2 J ESC [ H for a cleared screen.
*
*  sys_conwrite() types keys into the console, as the keyboard would: Ctrl+C
*  is 3 and stops what the shell is running. Only the program that has the
*  screen may type (SYS_EBUSY otherwise), and while it has the screen this is
*  the console's only keyboard. Answers how many keys were taken; at most 64
*  per call. */
static __inline__ int sys_conread(unsigned long *pos, void *buf, int len)
{
	return syscall3(SYS_CONREAD, (int)pos, (int)buf, len);
}

static __inline__ int sys_conwrite(const void *keys, int len)
{
	return syscall2(SYS_CONWRITE, (int)keys, len);
}

/* --- Writing files -----------------------------------------------------
*
*  The same shape as sys_read(): a path, an offset and a length, and no handle
*  anywhere. Nothing has to be opened, so nothing can be left open.
*/

/* Creates an empty file. SYS_EEXIST if it is already there -- overwriting is
*  a decision this call will not make for you; sys_truncate(path, 0) is how
*  you say you meant it. The name must fit 8.3 or it is refused rather than
*  shortened into something you cannot name again. */
static __inline__ int sys_fcreate(const char *path)
{
	return syscall1(SYS_FCREATE, (int)path);
}

/* Writes at an offset, growing the file if it has to. Returns how many bytes
*  were written, which is short when the volume fills up -- look at the number.
*  Writing past the end zero-fills the gap. */
static __inline__ int sys_fwrite(const char *path, unsigned long offset,
                                 unsigned long len, const void *buf)
{
	return syscall4(SYS_FWRITE, (int)path, (int)offset, (int)len, (int)buf);
}

/* Removes a file. Refuses a directory. */
static __inline__ int sys_unlink(const char *path)
{
	return syscall1(SYS_UNLINK, (int)path);
}

/* Sets the length: shrinking frees what is past the end, growing zero-fills.
*  Truncating to 0 is the ordinary way to overwrite a file that exists. */
static __inline__ int sys_truncate(const char *path, unsigned long size)
{
	return syscall2(SYS_TRUNCATE, (int)path, (int)size);
}

/* --- The screen ---------------------------------------------------------
*
*  sys_mapfb() puts the framebuffer into this program's address space and
*  hands over the screen. It is the first thing here that maps HARDWARE: what
*  comes back is a window onto the card, not memory, and writing to it changes
*  what is on the monitor immediately. There is no compositing and no
*  clipping -- a program that has it can draw anywhere.
*
*  Which is why only one task may hold it. The kernel's own console lives on
*  that screen too and stops painting while somebody else has it, so a second
*  caller gets SYS_EBUSY rather than a shared screen. Give it back with
*  sys_unmapfb(), which repaints the console; a program that exits without
*  doing so has it released and the console repainted on its behalf.
*
*  Returns 0 and fills in *out, SYS_ENODEV when the machine booted into text
*  mode and there is no framebuffer at all, or SYS_EBUSY.
*
*  Reads are slow -- it is uncached device memory -- so draw into a buffer of
*  your own and copy that in, and never read a pixel back. */
static __inline__ int sys_mapfb(sys_fbinfo *out)
{
	return syscall1(SYS_MAPFB, (int)out);
}

static __inline__ int sys_unmapfb(void)
{
	return syscall0(SYS_UNMAPFB);
}

/* The next thing the user did, waiting up to timeout_ms for one. Returns 1
*  when *out was filled in, 0 when the time ran out, negative on a bad
*  pointer. A timeout of 0 waits forever, which is right for a program with
*  nothing else to do and wrong for one that has to redraw or check a clock.
*
*  It blocks: the task is descheduled while it waits and everything else keeps
*  running, so a loop around this is not a spin. */
static __inline__ int sys_input(sys_input_event *out, int timeout_ms)
{
	return syscall2(SYS_INPUT, (int)out, timeout_ms);
}

/* --- What a desktop shows in its corners --------------------------------
*
*  The local wall clock. Reading it costs the kernel a careful pass over the
*  RTC with interrupts off, so ask once a second at most and count the rest on
*  sys_uptime(). Returns 0. */
static __inline__ int sys_time(sys_datetime *out)
{
	return syscall1(SYS_TIME, (int)out);
}

/* Memory, tasks, the network and the kernel's version. Returns the number of
*  bytes filled in, never more than sizeof *out. Named sys_info() rather than
*  after its structure, because a function and a typedef cannot share a name
*  in C -- the same reason sys_statfs fills a sys_fsinfo. */
static __inline__ int sys_info(sys_sysinfo *out)
{
	return syscall2(SYS_SYSINFO, (int)out, (int)sizeof(*out));
}

/* --- Random numbers ------------------------------------------------------
*
*  Bytes nobody can predict, from the kernel's ChaCha20 generator -- for keys,
*  nonces, anything a guess would break. At most SYS_RANDOM_MAX bytes per
*  call; returns how many were written, or a negative SYS_E* code. */
static __inline__ int sys_getrandom(void *buf, int len)
{
	return syscall2(SYS_GETRANDOM, (int)buf, len);
}

/* --- The heap ------------------------------------------------------------
*
*  The program's heap runs from the end of its image to the BREAK. sys_brk(0)
*  answers where the break is; sys_brk(addr) moves it there and answers the
*  new break. Growing maps fresh zeroed pages at once, shrinking hands them
*  back. Errors come back as the SYS_E* values cast to unsigned long, which
*  are all at the very top of the address space where no break can be --
*  test with SYS_BRK_FAILED(). malloc() in lib.c is built on this, and
*  programs normally use that rather than this. */
static __inline__ unsigned long sys_brk(unsigned long addr)
{
	return (unsigned long)syscall1(SYS_BRK, (int)addr);
}

#define SYS_BRK_FAILED(r)   ((unsigned long)(r) >= (unsigned long)-64)

#endif
