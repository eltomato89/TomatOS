/* TomatOS - System calls
*  Desc: The gate between ring 3 and the kernel.
*
*  User code triggers "int 0x80" with the call number in eax and up to five
*  arguments in ebx, ecx, edx, esi and edi. The return value comes back in
*  eax. That is the classic Linux i386 convention, chosen because it needs
*  nothing beyond what this kernel already has -- sysenter would require MSR
*  setup and a fixed kernel entry stack.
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

/* Call numbers: abi/tomatos/abi.h, from 40 up.
*
*  Everything below 40 was the interface before v0.8, and v0.8 retired all
*  of it -- never reuse these numbers:
*
*    0, 2, 10       exit, getpid, fsinfo     carried over to 70, 71, 75
*    1, 4, 6, 7     write, putch, getch,     read() and write() on the
*                   peekch                   console descriptor (fdcon.c)
*    3, 5, 27       sleep, uptime, time      nanosleep(), clock_gettime()
*    8, 9           cls, setcolor            nothing
*    11..13, 20..23 the file calls by path   open() and the descriptor calls
*    14             spawn                    spawnv()
*    15..19, 31, 32 the network handles      the BSD sockets (syssock.c)
*    24..26         mapfb, unmapfb, input    carried over to 102..104
*    28..30         sysinfo, getrandom, brk  carried over to 74, 73, 72
*    33, 34         conread, conwrite        carried over to 105, 106
*
*  Their entries in syscall.c's table are empty, so a program from before
*  v0.8 that still makes one is answered SYS_ENOSYS, the -1 its own
*  convention reads as "no such call". Giving one of the numbers to a new
*  call would have such a program's arguments read as that call's instead.
*
*  The calls carried over keep their handlers, and with them the structures
*  below and the error codes that follow: syscall.c's adapters translate
*  those into -TOS_Exxx on the way out. */

/* The screen, and what the user does to it.
*
*  These three -- fb_map(), fb_unmap() and input() in abi.h -- are what let a
*  graphical program be a program rather than another thing compiled into
*  the kernel. fb_map() is the first call in this kernel that puts HARDWARE
*  into a ring 3 address space -- the framebuffer is a window onto the card,
*  not memory, and a program holding it can draw anything anywhere on the
*  screen. That is the point of it, and it is also why it is an ownership
*  transfer rather than a mapping: the kernel's own console lives on that
*  screen too, and the two cannot both have it.
*
*  Ownership is released by fb_unmap(), and by the task ending, however it
*  ends. A program that crashes must not leave the machine with a screen
*  nobody repaints.
*
*  What a desktop puts in its corners comes from sysinfo(): a read-only view
*  of state the kernel already keeps -- the counters the shell's "mem" and
*  "ps" print -- handed to ring 3 so a program that holds the screen can show
*  them, since the status bar that used to is underneath it. It takes the
*  size of the caller's structure and fills at most that much. The structure
*  only ever grows at the END, so a program compiled against an older,
*  shorter sys_sysinfo still gets exactly the fields it knows about, and a
*  newer program on an older kernel finds the size it got back in the first
*  field rather than reading garbage past it.
*
*  getrandom() hands out unpredictable bytes from the kernel's generator
*  (random.c), for keys. At most SYS_RANDOM_MAX per call; the return value
*  is the number written. The call waits until the generator is seeded,
*  which is a few hundred milliseconds after boot at the very most and in
*  practice never. */
#define SYS_RANDOM_MAX  256

/* Error returns of the carried-over handlers. Negative so a valid result
*  stays distinguishable. The numbers in between, -4 and -7 to -12 and -15,
*  were produced only by calls v0.8 retired and are gone with them. */
#define SYS_ENOSYS       (-1)    /* no such call number                        */
#define SYS_EFAULT       (-2)    /* argument pointer outside the caller's reach */
#define SYS_ENOENT       (-3)    /* no such file, or nothing is mounted        */
#define SYS_EINVAL       (-5)    /* an argument makes no sense                 */
#define SYS_ENOMEM       (-6)    /* out of memory, or no task slot left        */
#define SYS_ENODEV      (-13)    /* there is no framebuffer to map             */
#define SYS_EBUSY       (-14)    /* another task holds the screen              */

/* ---------------------------------------------------------------------------
*  Structures crossing the gate
*
*  These are ABI, not internal types: a program on disk may have been compiled
*  against an older kernel, so the layout is fixed deliberately rather than
*  left to the compiler. Every field is a fixed width, char arrays are sized
*  so that no padding is inserted, and nothing is ever appended in the middle.
*  A program sees them as abi.h's tos_fbinfo, tos_input_event, tos_fsinfo and
*  tos_sysinfo -- the same bytes under names that do not collide with the C
*  library's, which syscall.c asserts at compile time. The structures of the
*  calls retired in v0.8 -- sys_dirent, sys_connstate, sys_datetime -- have
*  no kernel side any more. */

/* What fb_map() hands back. Everything a program needs to put a pixel down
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

/* What sysinfo() hands back. Version 1. Fields are only ever appended. */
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

/* Installs the IDT gate for 0x80 with DPL 3. Call after idt_install(). */
extern void syscall_install(void);

/* Entry point called by the assembly stub in start.asm. Reads the call
*  number and arguments out of the saved register set and writes the result
*  back into r->eax, so the iret hands it to the caller. */
extern struct regs *syscall_handler(struct regs *r);

/* Number of system calls served since boot -- shown by the shell. */
extern uint32_t syscall_count(void);

/* The pid holding the framebuffer through fb_map(), or -1. The shell asks,
*  so that it keeps waiting for a program that has the screen instead of
*  giving up after RUN_WAIT_MS and stealing its keyboard. */
extern int syscall_fb_owner(void);

/* Called before a task slot is given to a new task: drops the screen if
*  the slot's last occupant still held it. */
extern void syscall_slot_recycled(int slot);

#endif
