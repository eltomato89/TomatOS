/* TomatOS - v0.1 pre Alpha
*  By:   Jens Köhler (eltomato@googlemail.com)
*  Desc: System call implementation -- the kernel side of "int 0x80"
*
*  The assembly stub in start.asm saves the register set and hands it here.
*  eax holds the call number, ebx/ecx/edx/esi/edi the arguments, and the
*  result is written back into r->eax so that the iret delivers it to the
*  caller. esi and edi joined the set for the legacy SYS_READ, whose (path,
*  offset, len, buffer) did not fit in three registers; the v0.8 calls use
*  all five.
*
*  Everything in this file runs on behalf of ring 3, and -- just as important
*  since tasks own separate page directories -- it runs *in the caller's
*  address space*. Entering through a gate changes cs, ss and esp, never CR3.
*  That makes this the one place where the kernel touches values it did not
*  produce itself, so every argument is treated as hostile until it has been
*  checked -- see user_byte_ok() and user_string_len() below.
*
*  Notes: No warranty expressed or implied. Use at own risk.
*/

#include <system.h>
#include <stdio.h>
#include <vmm.h>
#include <mm.h>
#include <syscall.h>
#include <fat.h>
#include <ata.h>
#include <net.h>
#include <tcp.h>
#include <dhcp.h>
#include <netdev.h>
#include <fbcon.h>
#include <mouse.h>
#include <random.h>
#include <uaccess.h>
#include <proc.h>
#include <sysimpl.h>
#include <syswin.h>
#include <tty.h>

/* The stub in start.asm. It pushes a dummy error code and the interrupt
*  number, saves the registers and calls syscall_handler(). */
extern void syscall_stub();

/* settextcolor() lives in scrn.c but has no prototype in any header yet.
*  Declared locally, exactly as isrs.c does it. */
extern void settextcolor(unsigned char forecolor, unsigned char backcolor);

/* getchn() lives in kb.c next to getch(), but only getch() made it into
*  system.h. It takes whatever key is pending and hands back 0 when there is
*  none -- the non-blocking read SYS_PEEKCH needs, and the reason that call
*  does not have to invent one. Declared locally for the same reason as
*  settextcolor() above; kb.c is not this file's to edit. */
extern unsigned char getchn(void);

/* The loader side of SYS_SPAWN. Declared here rather than included from
*  <exec.h> because that header is being extended in parallel; the prototype
*  is the whole contract this file needs -- load the program at path as a ring
*  3 task of its own, give it args as its command line, run it at prio, and
*  return the new pid or a negative value. */
extern int exec_spawn_path(const char *path, const char *args, int prio);

/* Longest string SYS_WRITE accepts, terminator included. A user pointer may
*  point at memory that simply never contains a zero byte, so the scan needs
*  an upper bound -- without one, ring 3 could park the kernel in a loop
*  inside an interrupt handler forever. */
#define SYS_WRITE_MAX 1024

/* Longest path and longest command line SYS_SPAWN accepts, terminators
*  included. Both bounds exist for the same reason as SYS_WRITE_MAX -- a user
*  "string" is only a string once someone has proved it ends -- but they are
*  much tighter, because these two are also the size of a buffer.
*
*  The buffer lives on the kernel stack, which is KERNEL_STACK_SIZE (4 KiB)
*  per task in tasks.c and also has to carry every interrupt frame that lands
*  while the call runs. A static buffer would cost nothing there and would be
*  wrong: vector 0x80 is a trap gate, the timer preempts a call in progress,
*  and a second task can be inside this very handler before the first one has
*  finished -- one shared buffer between them is a data race with a filename
*  in it. 64 bytes is what the legacy calls always allowed and what a v0.7
*  program passes; a program that needs a longer path spawns with spawnv(),
*  which takes TOS_PATH_MAX into the proc's own buffers (proc.h, rule 6). */
#define SYS_PATH_MAX 64
#define SYS_ARGS_MAX 128

/* Where the framebuffer is put in the CALLING TASK's address space.
*
*  This is the first mapping this kernel places in a user half because ring 3
*  asked for one, so the address is a decision rather than a detail -- and the
*  question it has to answer is not "is anything there today" but "can anything
*  ever be there". Four things live in a task's user half and three of them are
*  placed by somebody other than this file:
*
*    - THE PROGRAM IMAGE. user/user.ld links every program at 0x00400000 and
*      says at length why; exec.c maps the PT_LOAD segments it finds and
*      nothing else, so an image occupies a contiguous run growing UPWARDS
*      from 4 MiB. A program would have to be 2.7 gigabytes long to reach
*      0xB0000000, on a machine this kernel runs with 32 MiB of RAM.
*    - THE USER STACK. tasks.c parks the stacks directly under the kernel
*      half: USER_STACK_REGION_TOP is 0xBFFFF000 and MAX_TASKS = 64 slots of
*      68 KiB reach down to 0xBFBBF000. That is the LOWEST address any stack
*      page can have, with the task table full, and it is 251 MiB above the
*      end of the largest mapping this call can make.
*    - THE HEAP. SYS_BRK below grows it upwards from the end of the image,
*      and SYS_BRK_LIMIT, which is this address, is as far as it may go. The
*      heap and the framebuffer therefore meet at most edge to edge.
*    - THE ARGUMENT BLOCK. exec.c writes argc, argv and the strings into the
*      top of the stack page it already found -- inside the stack, not next
*      to it -- so it adds no third region to keep clear of.
*
*  0xB0000000 therefore sits in the wide empty middle that user.ld's own
*  comment describes as "almost 3 GiB of untouched address space", 704 MiB
*  above the top of any image and 235 MiB below the lowest stack page even
*  after the 16 MiB bound below. Both distances are checked against the numbers
*  those two files state, not against what a program happens to do today.
*
*  It is aligned to 4 MiB, i.e. to a page directory entry, for the reason
*  user.ld gives for the load address: the mapping starts a page table of its
*  own and shares it with nothing, so the table vmm_destroy_space() eventually
*  frees for it holds nothing else the task owns.
*
*  The one collision arithmetic cannot rule out is a second SYS_MAPFB into the
*  same space, and it does not have to: one owner at a time is enforced below,
*  and the owner's second call is refused before anything is mapped. */
#define SYS_FB_VIRT       0xB0000000u

/* Most bytes SYS_MAPFB will map, and so how far past SYS_FB_VIRT the mapping
*  can reach.
*
*  The largest mode anything can establish on this machine is 1920x1080 at
*  32 bpp -- which is a fact about the bootloader rather than a guess, see
*  FBCON_MAX_COLS in fbcon.h -- and that is 8294400 bytes, 7.9 MiB. It used to
*  be 1024x768 and this bound eight; that left 92 KiB to spare at the new top
*  mode, which a card padding its 7680-byte rows to 8192 would overrun by
*  half a megabyte and be refused for. Sixteen holds the top mode at any
*  plausible pitch, and the collision argument above is made with it, so a
*  mode this kernel cannot currently produce does not quietly invalidate it.
*
*  A geometry that needs more is refused rather than clipped. Half a screen
*  mapped is a program drawing into memory the card is not scanning out, i.e.
*  a picture that is silently wrong in its lower half, and there is no way for
*  the program to find that out. */
#define SYS_FB_MAX_BYTES  0x01000000u

/* The backstop on the reclaim task's wait, in milliseconds.
*
*  It used to be a polling interval: the task looked four times a second for a
*  screen whose owner had died, because nothing told it when one did.
*  taskmgr_exit_channel() tells it now, so this is the bound on the wait rather
*  than its period -- see sysfb_reclaim_task() for what it still buys.
*
*  A quarter of a second is what a missed wake would cost, and that is the only
*  case it covers now. Fast enough that a killed program would look like it
*  took the console and gave it straight back, and slow enough that the task
*  costs nothing while nothing is dying. */
#define SYS_FB_REAP_MS    250

/* Longest ONE wait inside SYS_INPUT may last, in milliseconds.
*
*  It is not the call's timeout -- the caller gives that -- it is how long the
*  task stays blocked before it looks at the keyboard again, and it exists
*  because this call waits on two devices at once and task_wait() waits on one
*  channel. The mouse has a published channel and wakes it for every packet;
*  the keyboard's is a file static in kb.c with no accessor, and sys_getch()
*  below says why this file does not invent one. So the wait is on the mouse
*  and the keyboard is sampled once per turn, which makes this the keyboard's
*  sampling interval and nothing else.
*
*  20 ms is chosen from both ends. A key held down repeats at about 30 Hz and
*  a typist at speed leaves 100 ms between characters, while kb.c holds ONE
*  key -- so the sample has to be well below the gap between two keystrokes or
*  the second one overwrites the first before anybody takes it. And 20 ms is
*  below a 60 Hz frame, so a keystroke never costs a drawn frame of latency.
*  The price is 50 wakeups a second in a task that is otherwise asleep, which
*  is the same order as the 20 a second of a socket call waiting in
*  syssock.c (SYS_NET_POLL, 50 ms) and is nothing next to the thousand ticks
*  the timer produces anyway. */
#define SYS_INPUT_POLL    20

/* Upper bound for the schedule() calls in sys_exit(), same reasoning as
*  FAULT_SCHEDULE_TRIES in isrs.c: schedule() only switches once the running
*  task's time slice is used up, and the loop must not be able to spin. */
#define SYSCALL_SCHEDULE_TRIES 64

/* Number of calls served since boot, reported by syscall_count(). */
static uint32_t syscall_calls = 0;

/* A handler reads its arguments out of the saved register set and returns
*  the value for eax. */
typedef int (*syscall_fn)(struct regs *r);


/* ------------------------------------------------------------------ */
/* Argument validation                                                 */
/* ------------------------------------------------------------------ */

/* Non-zero if a single byte at addr may be read on behalf of ring 3.
*
*  "Is this address readable" only has an answer relative to an address
*  space, and the space that counts is the caller's. It is also the active
*  one: the CPU did not reload CR3 on the way in, so the directory the checks
*  below walk is the very directory the calling task was running under. That
*  is what makes the question well posed at all now that tasks no longer
*  share one directory.
*
*  Three rules. The first and the last are the ones that decide the answer
*  today; the middle one is the one that no longer has to, and says below why
*  it is kept regardless:
*    - address zero and the rest of the first page are rejected outright.
*      Page zero is deliberately never mapped (see vmm.h), so a null pointer
*      would fault anyway -- but faulting inside the kernel with a user
*      pointer is precisely what we are trying not to do.
*    - anything at or above KERNEL_VIRTUAL_BASE belongs to the kernel and is
*      turned down on sight. This used to be load bearing in the plainest
*      possible way: the kernel half is shared by every address space, and it
*      was not free of PAGE_USER, because main.c opened the kernel text pages
*      around the ring 3 demo so the demo could be executed where it was
*      linked. Those pages passed a PAGE_USER test, and without this line a
*      pointer into one of them would have let ring 3 have SYS_WRITE read
*      kernel memory out loud. That is over: the ring 3 code lives in its own
*      section now and is copied into a user page below the line before it is
*      entered, so no page above KERNEL_VIRTUAL_BASE carries PAGE_USER any
*      more and the permission test below would already reject a kernel
*      pointer at the directory entry.
*
*      The line stays anyway, and not out of sentiment. vmm_is_user_mapped()
*      answers what the page tables happen to say; this line states what the
*      kernel means -- an argument from ring 3 lives in the user half, full
*      stop. That is a property this file can hold on its own, whereas the
*      other one is a promise made in main.c and in every future line that
*      calls vmm_map(). The history above is exactly the case of that promise
*      being broken, and the cost of not trusting it is one compare on a path
*      that is about to walk two levels of page tables anyway. It also keeps
*      the pointer arithmetic honest: with addr below 0xC0000000, addr plus a
*      length of at most SYS_WRITE_MAX cannot wrap around the end of the
*      address space, so user_string_len() may walk a string upwards without
*      a separate overflow check.
*    - the page must be present *and* carry PAGE_USER in both the directory
*      entry and the table entry, which is exactly what vmm_is_user_mapped()
*      reports. Mere presence is the weaker question and no longer the
*      interesting one: with a private lower half per task, a page that
*      exists but is not user accessible is a page the caller was never meant
*      to see, and following such a pointer would hand it kernel-side data
*      through a call it is allowed to make. The test answers from the page
*      tables without touching the memory, which is the whole point -- a
*      dereference to find out would already be the page fault we are
*      avoiding.
*
*  What this deliberately does not establish is writability. PAGE_WRITE is
*  never asked about here, so this remains the test for a pointer the kernel
*  only ever reads through. A call that hands a result back through a user
*  pointer needs the stronger question, and asks user_byte_writable() below. */
static int user_byte_ok(uint32_t addr)
{
	if(addr < PAGE_SIZE) return 0;
	if(addr >= KERNEL_VIRTUAL_BASE) return 0;
	if(!vmm_is_user_mapped(addr)) return 0;

	return 1;
}

/* Frame address bits of a page directory or page table entry. vmm.c has the
*  same constant, but keeps it private, and vmm.h is not this file's to extend
*  this round -- see the walk in user_byte_writable() below for why the entries
*  have to be read here at all. */
#define SYS_PTE_ADDR_MASK 0xFFFFF000UL

/* Non-zero if a single byte at addr may be *written* on behalf of ring 3.
*
*  This is the question the first file calls raised. Everything before them
*  returned its answer in eax and touched nothing the caller owns; SYS_FSINFO
*  and the legacy SYS_STAT, SYS_READ and SYS_READDIR stored through a pointer
*  ring 3 chose, as nearly every call since does, and a readable page is not
*  a writable one.
*
*  Read-only user pages are not hypothetical here. exec.c maps a PT_LOAD that
*  carries no PF_W as PAGE_USER without PAGE_WRITE, and main.c's ring 3 demo
*  maps its copy of .usertext present and user readable but not writable. Any
*  of those addresses is something a program can name and cannot write to
*  itself.
*
*  What an attacker gets without this test is a fault, not silent corruption,
*  and the fault is the point. vmm_init() sets CR0.WP, so a supervisor store
*  does obey the R/W bit of a user page and the write raises #PF instead of
*  going through. That page fault is taken in ring 0, inside an interrupt
*  handler, at an address ring 3 chose -- and isrs.c answers a fault with a
*  task running by aborting that task and switching away. The task dies in the
*  middle of a system call, abandoning whatever the call was holding: a heap
*  block in exec.c, the sector cache in fat.c, a half written structure. One
*  line of ring 3 code, no exploit required. The same thing happens, without
*  needing a read-only page at all, for a pointer into a hole.
*
*  And the silent version is one bit away. CR0.WP is set in vmm.c, not here; a
*  check that is only correct because another file happens to set a flag is a
*  check that stops being correct the day it does not. Then a read() into a
*  buffer would overwrite code the page tables were told to protect, and the
*  system call would have become exactly the write primitive they exist to
*  deny.
*
*  vmm.h offers vmm_is_user_mapped() and no writable sibling, so the two level
*  walk is repeated here with PAGE_WRITE added to the mask. Both levels have to
*  grant all three bits, for the reason vmm.c spells out at its own walk: the
*  processor takes the effective rights of a page as the AND of the directory
*  entry and the table entry, so a writable table entry underneath a read-only
*  directory entry is not writable. The right home for this is a
*  vmm_is_user_writable() next to the function it mirrors; until that exists,
*  duplicating twenty lines is the smaller evil, because the alternative on
*  offer is not checking at all.
*
*  The directory walked is the ACTIVE one -- vmm_current_space() reads CR3, and
*  CR3 still belongs to the caller because entering through a gate never
*  reloads it. That is the same invariant user_byte_ok() leans on, and the same
*  reason the question is well posed now that tasks own separate spaces.
*
*  Both frames the walk dereferences are reached through P2V(), so both have to
*  lie inside the direct mapping. vmm_create_space() refuses a directory frame
*  that does not, and page tables come from the same allocator -- but the bound
*  is re-tested rather than assumed, because the cost is one compare and the
*  failure mode is a wild kernel read. */
static int user_byte_writable(uint32_t addr)
{
	const uint32_t need = PAGE_PRESENT | PAGE_USER | PAGE_WRITE;
	uint32_t space;
	uint32_t *dir;
	uint32_t *table;
	uint32_t pde;
	uint32_t pte;

	/* The same two range rules as user_byte_ok(), and stated here rather than
	*  borrowed, so that this function is safe to call on its own. */
	if(addr < PAGE_SIZE) return 0;
	if(addr >= KERNEL_VIRTUAL_BASE) return 0;

	space = vmm_current_space();
	if(space == 0 || space > DIRECT_MAP_LIMIT) return 0;

	dir = (uint32_t *)P2V(space & SYS_PTE_ADDR_MASK);
	pde = dir[addr >> 22];
	if((pde & need) != need) return 0;

	if((pde & SYS_PTE_ADDR_MASK) > DIRECT_MAP_LIMIT) return 0;

	table = (uint32_t *)P2V(pde & SYS_PTE_ADDR_MASK);
	pte = table[(addr >> 12) & 0x3FF];
	if((pte & need) != need) return 0;

	return 1;
}

/* Non-zero if every byte of [addr, addr+len) may be touched on behalf of ring
*  3 -- read only, or read and written when writable is set.
*
*  A buffer is a range, not a byte, and that distinction is the whole of this
*  function. A mapping covers one page, and read() is handed a length the
*  caller picked. A check that looked only at the first byte would let a
*  program map a single page, ask for a megabyte and have the kernel walk
*  straight out the far end -- into whatever the next page happens to hold, or
*  into nothing at all and the ring 0 page fault described above. So every page
*  the range touches is validated, from the one holding the first byte to the
*  one holding the last, and at page granularity because that is the
*  granularity the answer has.
*
*  The two lines that carry the most weight are the last two of the four. The
*  end of the range is worked out without ever forming addr + len as a value
*  that could wrap: len is compared against the distance from addr up to
*  KERNEL_VIRTUAL_BASE, a subtraction that cannot overflow because addr is
*  already known to be below it. That single comparison does two jobs. It
*  refuses addr = 0xBFFFF000 with len = 0xFFFFFFFF on arithmetic, rather than
*  entering a loop that has already wrapped to zero and is cheerfully
*  validating page zero upwards. And it is what stops a buffer that starts in
*  the user half from ENDING in the kernel half -- a page just below the line,
*  a length that carries past it, and the kernel writing file contents over its
*  own data, which the per-page walk alone would not prevent if the loop were
*  allowed to get that far. Once the test is passed, addr + len - 1 is an
*  ordinary address below KERNEL_VIRTUAL_BASE and the loop cannot wrap either.
*
*  A zero length range is accepted and touches nothing. A caller that can
*  produce one decides at its call site what an empty request means. */
int user_range_ok(uint32_t addr, uint32_t len, int writable)
{
	uint32_t page;
	uint32_t last;

	if(len == 0) return 1;
	if(addr < PAGE_SIZE) return 0;
	if(addr >= KERNEL_VIRTUAL_BASE) return 0;
	if(len > KERNEL_VIRTUAL_BASE - addr) return 0;

	last = (addr + len - 1) & ~(uint32_t)(PAGE_SIZE - 1);

	for(page = addr & ~(uint32_t)(PAGE_SIZE - 1); page <= last; page += PAGE_SIZE)
	{
		if(writable)
		{
			/* Subsumes the mapped-and-user test: the mask user_byte_writable()
			*  applies already contains PAGE_PRESENT and PAGE_USER, so asking
			*  vmm_is_user_mapped() as well would only walk the same two levels
			*  a second time for an answer already given. */
			if(!user_byte_writable(page)) return 0;
		}
		else
		{
			if(!user_byte_ok(page)) return 0;
		}
	}

	return 1;
}

/* Copies len bytes into user memory at dst, which the caller must already have
*  put through user_range_ok() with writable set.
*
*  Byte at a time on purpose. A user pointer carries no alignment promise, and
*  a struct written field by field through an unaligned pointer would be a
*  string of separate stores this file would have to reason about one by one.
*  Copying a fully built local out in one pass means the check and the write
*  are about the same thing: a range that was validated as a whole.
*
*  That the local is built first also closes an information leak. Both ABI
*  structs are laid out to have no padding, but they are still stack memory,
*  and stack memory in this kernel has held whatever the last call left there.
*  The handlers clear their local before filling it, so what crosses the gate
*  is only what was meant to. */
void copy_to_user(uint32_t dst, const void *src, uint32_t len)
{
	const unsigned char *from;
	uint32_t i;

	from = (const unsigned char *)src;

	for(i = 0; i < len; i++)
	{
		*(volatile unsigned char *)(dst + i) = from[i];
	}
}

/* The other direction, for the v0.8 calls that take a structure in
*  (uaccess.h). Checks the range itself, unlike copy_to_user(): every caller
*  needs the check, and one that forgot it would read through a pointer
*  ring 3 chose. */
int copy_from_user(void *dst, uint32_t src, uint32_t len)
{
	unsigned char *to;
	uint32_t i;

	if(!user_range_ok(src, len, 0)) return -1;

	to = (unsigned char *)dst;
	for(i = 0; i < len; i++)
		to[i] = *(const volatile unsigned char *)(src + i);

	return 0;
}

/* Length of the NUL terminated string at addr, or -1 if the string is not
*  safe to read. max bounds the scan, terminator included.
*
*  The check has to walk the string, because a mapping only ever covers one
*  page: a string may start in a page the caller may read and run straight
*  into one it may not, or into none at all. Rather than validating every
*  single byte (vmm_is_user_mapped() walks directory and table, that would be
*  two lookups per character), the page is validated once at the start and
*  then again at every 4 KiB boundary the string crosses.
*
*  The length is deliberately established before the first character is
*  printed. Validating and printing in one pass would mean a bad pointer
*  produces half a line of output and an error code at the same time; this
*  way SYS_WRITE either prints the whole string or prints nothing at all.
*
*  A string with no terminator within max bytes is rejected instead of
*  truncated: at that point the argument is not a string, and guessing where it
*  ends is not the kernel's job.
*
*  The bound is a parameter rather than SYS_WRITE_MAX outright, because the two
*  kinds of string that cross this gate deserve different ones. A string to be
*  printed may reasonably be a whole line of text; a path is copied into a
*  buffer on a 4 KiB kernel stack and has no business being longer than
*  SYS_PATH_MAX. Passing the bound in keeps that decision at the call site,
*  where the size of the destination is actually known. */
int user_string_len(uint32_t addr, int max)
{
	int len;
	uint32_t at;

	if(!user_byte_ok(addr)) return -1;

	for(len = 0; len < max; len++)
	{
		at = addr + (uint32_t)len;

		/* A new page starts here, so the old permission no longer says
		*  anything about this byte. Re-check before reading it. */
		if(len > 0 && (at & (PAGE_SIZE - 1)) == 0)
		{
			if(!user_byte_ok(at)) return -1;
		}

		if(*(const volatile unsigned char *)at == '\0') return len;
	}

	return -1;
}

/* Copies the user string at addr into dst, which holds size bytes including
*  the terminator. Returns its length, or -1 if the pointer does not survive
*  user_string_len().
*
*  Everything below that reaches the filesystem goes through here rather than
*  handing fat.c or exec.c the ring 3 pointer directly, for two reasons that
*  both come down to not letting a user pointer travel further than it has to.
*
*  A path is validated once and then used for the whole length of a disk read,
*  which is a long time by the standards of this kernel -- a PIO transfer with
*  the timer free to preempt it. Copying first means the bytes the filesystem
*  parses are the bytes that were checked, and no later line has to re-derive
*  why the pointer is still good.
*
*  It also keeps the ring 3 pointer out of code that knows nothing about it.
*  exec_spawn_path() builds a second address space; a user pointer is a
*  statement about the caller's, and the difference between the two is exactly
*  the sort of thing that is obvious here and invisible three files away. */
int copy_string_from_user(uint32_t addr, char *dst, int size)
{
	int len;
	int i;

	len = user_string_len(addr, size);
	if(len < 0) return -1;

	for(i = 0; i < len; i++)
	{
		dst[i] = (char)*(const volatile unsigned char *)(addr + (uint32_t)i);
	}
	dst[len] = '\0';

	return len;
}

/* Copies a kernel string into a fixed width field of an ABI struct,
*  truncating if it does not fit and zero filling the rest of the field. The
*  fill is not decoration: the field is part of a structure that crosses into
*  user memory, and trailing bytes left as they were would be kernel stack
*  contents travelling out with it. */
static void field_copy(char *dst, int size, const char *src)
{
	int i;

	for(i = 0; i < size - 1 && src[i] != '\0'; i++)
	{
		dst[i] = src[i];
	}
	for(; i < size; i++)
	{
		dst[i] = '\0';
	}
}


/* ------------------------------------------------------------------ */
/* Waiting                                                             */
/* ------------------------------------------------------------------ */

/* The network calls these helpers were written for now live in syssock.c,
*  which keeps copies of its own; the screen and input calls below still
*  use them. */

/* Milliseconds elapsed since a timer_get_ticks() snapshot.
*
*  Unsigned subtraction, like timer_wait()'s own loop, and for the same reason:
*  timer_get_ticks() counts milliseconds in an int and eventually wraps, but
*  the difference between two snapshots stays right across the wrap. A plain
*  "now > start + limit" would be false forever on the wrong side of it, which
*  is a timeout that never fires -- precisely the failure these bounds exist to
*  prevent. */
static uint32_t sysnet_ms_since(uint32_t start)
{
	return (uint32_t)timer_get_ticks() - start;
}

/* Interrupts off, and back to what the caller had.
*
*  Every task_wait() in this file is wrapped in these two, because the idiom
*  system.h spells out only closes the lost wakeup race if the condition is
*  tested with interrupts already off. net.c and kb.c have a pair of these
*  each and both are static to their file; there is no global one, so this
*  file carries its own rather than inventing a cross-file interface for six
*  lines of inline assembly.
*
*  pushfl before cli, so a caller that already held interrupts off gets them
*  back off and one that did not gets them back on. */
static unsigned long sysnet_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void sysnet_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* ------------------------------------------------------------------ */
/* The screen owned by ring 3                                          */
/* ------------------------------------------------------------------ */

/* Who has the screen, and everything needed to take it back from them.
*
*  One owner at a time, because the kernel's console is on that screen too and
*  two owners of one screen is not a thing that can be made to work -- fbcon.h
*  says so at fbcon_suspend() and refuses nesting for the same reason. The
*  record here is the kernel side of that: fbcon.c knows the console is
*  suspended, and this knows WHO for, which is the part needed to give the
*  screen back when that task stops existing.
*
*  THE SPACE IS RECORDED RATHER THAN LOOKED UP LATER, and that is the field
*  that matters most. A dead task's slot is recycled by find_free_slot() in
*  tasks.c, its address space handed back by task_space_release(), and the pid
*  reissued to somebody else -- so taskmgr_task_space(owner) at cleanup time
*  can name a DIFFERENT space, belonging to a live task, whose pages have
*  nothing to do with the screen. Unmapping SYS_FB_VIRT in that one would take
*  a page away from a program that legitimately owns it. Keeping the space we
*  mapped into and comparing the two is what makes the cleanup safe: they
*  agree only while the mapping is still where it was put.
*
*  bytes is the size that was mapped, so the unmap covers exactly the pages the
*  map covered, and not a size re-derived from a mode that may have changed. */
static int         sysfb_owner = -1;
static addrspace_t sysfb_space = 0;
static uint32_t    sysfb_bytes = 0;

/* Non-zero once the reclaim task exists. It is never taken down again -- see
*  sysfb_reclaim_task(). */
static int         sysfb_janitor = 0;

/* Removes the mapping SYS_MAPFB made, page by page.
*
*  The whole range is walked even when only part of it was mapped, which is
*  what the failure path in sys_mapfb() relies on: vmm_unmap_in() answers -1
*  for a page that was never mapped and changes nothing, so one function
*  cleans up after both a complete mapping and a half finished one.
*
*  NOTHING IS FREED HERE and nothing may be. The frames behind these pages are
*  the card's, not the pmm's -- vmm_map_mmio() spells out what handing one to
*  pmm_free_frame() would do, namely clear a bit belonging to a completely
*  unrelated frame and hand that one out twice. Only the mapping goes. */
static void sysfb_unmap_pages(addrspace_t space, uint32_t bytes)
{
	uint32_t off;

	for(off = 0; off < bytes; off += PAGE_SIZE)
	{
		vmm_unmap_in(space, SYS_FB_VIRT + off);
	}
}

/* Takes the screen back and gives it to the console. Safe to call when nobody
*  holds it, and safe to call twice.
*
*  The record is read and cleared with interrupts off, in one step, and the
*  work is done afterwards out of the locals. Both halves of that matter. The
*  clear has to be atomic against everything else that can call this -- the
*  owner's own SYS_UNMAPFB, sys_exit(), and the reclaim task, any two of which
*  can be interleaved because vector 0x80 is a trap gate and the timer
*  preempts -- or two callers both see an owner, both unmap and both repaint,
*  and the second repaint lands on a screen a third program may already have
*  taken. And the work has to happen with interrupts back ON, because
*  fbcon_resume() repaints the entire console: three megabytes of writes to
*  uncached device memory is not a thing to do with the timer masked.
*
*  THE UNMAP IS CONDITIONAL, THE REPAINT IS NOT. The pages are taken out only
*  when the owner itself is the caller -- its SYS_UNMAPFB, or its sys_exit()
*  before the task manager is told -- because only then is its space certain
*  to exist for the length of the walk. Anybody else is cleaning up after a
*  task that has ended, and the reaper (tasks.c) frees an ended task's space
*  as soon as it gets the processor: a check that the space still exists,
*  followed by a walk with interrupts on, would be a write into a directory
*  that may have been handed out in between. Leaving the pages is safe: they
*  are mapped PAGE_NOFREE, so the space goes without taking the card's frames
*  to the pmm. The console does not care either way: the screen is hardware
*  and it has to be repainted whatever became of the task that was drawing on
*  it. Getting that order wrong is the difference between a machine that
*  comes back and one that sits at a black screen. */
static void sysfb_drop(void)
{
	unsigned long flags;
	addrspace_t space;
	uint32_t bytes;
	int owner;

	flags = sysnet_irq_save();

	owner = sysfb_owner;
	space = sysfb_space;
	bytes = sysfb_bytes;

	sysfb_owner = -1;
	sysfb_space = 0;
	sysfb_bytes = 0;

	sysnet_irq_restore(flags);

	if(owner < 0) return;

	/* The owner was the desktop, very likely, and was showing other
	*  programs' windows: syswin.c takes its mappings of them down -- out of
	*  its space when it is the caller, by reference only when it has ended,
	*  by the same rule as the screen's pages below -- and tells those
	*  programs that nobody shows them now. Before the repaint, so that a
	*  program hears it as soon as the console does. */
	syswin_desktop_gone(owner);

	if(space != 0 && owner == taskmgr_get_currpid() &&
	   taskmgr_task_space(owner) == space)
		sysfb_unmap_pages(space, bytes);

	fbcon_resume();

	/* The console's keyboard is the physical one again. A shell waiting
	*  for the Terminal's keys looks again now rather than at its next
	*  timeout, and redraws its prompt on the screen that just came back. */
	console_wake();
}

/* Gives the screen back if the task holding it has ended. The screen's version
*  of proc_reap_dead(), and the same three states mean the same thing here:
*  ABORTED for a task that faulted or was killed, EXITED for one that returned,
*  NULL for a slot that names nobody. A SUSPENDED task is alive and keeps its
*  screen -- taking it away would repaint the console over a picture whose
*  owner is coming back. */
static void sysfb_reap(void)
{
	int state;

	if(sysfb_owner < 0) return;

	state = taskmgr_task_state(sysfb_owner);
	if(state != TASK_STATE_ABORTED && state != TASK_STATE_EXITED
	   && state != TASK_STATE_NULL) return;

	sysfb_drop();
}

/* Drops what one particular pid holds. Called from sys_exit() next to
*  proc_release(), and from sys_spawn() on the pid it was just handed,
*  for exactly the two reasons given there: a program that returns without
*  calling SYS_UNMAPFB is the ordinary case rather than the exceptional one,
*  and a pid is not unique over time, so a record left behind by a task that
*  died without reaching sys_exit() must not be inherited by whoever next gets
*  that number. */
static void sysfb_release_task(int pid)
{
	if(pid < 0) return;
	if(sysfb_owner != pid) return;

	sysfb_drop();
}

/* Looks, four times a second, for a screen whose owner is gone.
*
*  This task exists because of a gap this file cannot close any other way.
*  sys_exit() covers the program that ends properly, and the reap at the head
*  of SYS_MAPFB covers the next program that wants the screen -- but a task can
*  also die by a page fault, by "taskmgr -k" and by taskmgr_killall(), and in
*  all three it simply never executes another instruction. There is no
*  notification: taskmgr_task_abort() changes a state and no more, and no
*  address stands for "this pid finished" (run_wait() in main.c makes the same
*  observation about waiting for a program and settles for polling too). So
*  nothing runs on behalf of the dead task, and the screen it was drawing on
*  would stay exactly as it left it -- with the console printing into a shadow
*  buffer nobody paints -- until some other program happened to ask for it.
*  On a machine whose shell is a kernel task and issues no system calls at all,
*  that can be forever. A black screen with a live prompt behind it is the one
*  outcome a user cannot recover from without a reboot.
*
*  A task is what it takes, because the recovery is fbcon_resume() and that
*  repaints the whole console: it needs task context, not the timer interrupt.
*  It is created on the first successful SYS_MAPFB rather than at boot -- a
*  machine that never runs a graphical program never pays for it -- and it is
*  never taken down, because the cost of an existing one is a state lookup four
*  times a second and the cost of tearing it down and recreating it is a task
*  slot changing hands for no gain.
*
*  It is a poll and it is honest about being one. The mechanism that would
*  replace it is one line in tasks.c: taskmgr_task_exit() and
*  taskmgr_task_abort() waking a channel that stands for the slot, and system.h
*  naming that address. Then this becomes a task_wait() with SYS_FB_REAP_MS as
*  the backstop instead of the interval, and a killed program's console comes
*  back in the same millisecond. tasks.c is not this file's to edit. */
static void sysfb_reclaim_task(void)
{
	for(;;)
	{
		/* Woken when a task ends, rather than looking four times a second for
		*  one that has. taskmgr_exit_channel() is woken by both
		*  taskmgr_task_exit() and taskmgr_task_abort(), which between them
		*  cover every way the screen's owner can stop existing -- a normal
		*  return, exit(), a page fault, "taskmgr -k" and taskmgr_killall().
		*
		*  The timeout stays, and is not a formality. It is one channel for
		*  every death, so this is woken by deaths that have nothing to do with
		*  the screen and must look anyway; and if a wake were ever missed the
		*  console would come back a quarter of a second late instead of never.
		*  A missed wake here is a black screen that nothing recovers from,
		*  which is worth a bounded wait even though the bound should not fire.
		*
		*  There is no condition to test in the system.h idiom's sense: the
		*  work IS the test. sysfb_reap() looks at the owner and does nothing
		*  when it is still alive, so a spurious wake costs one comparison and
		*  a wake arriving before the block costs one turn of the loop. */
		task_wait(taskmgr_exit_channel(), SYS_FB_REAP_MS);
		sysfb_reap();
	}
}

/* Starts it, once. A failure to create it is not a failure of the call that
*  triggered it: the screen still works, only the recovery after a kill is
*  missing, and refusing SYS_MAPFB over that would be trading a working
*  program for a cleanup path. */
static void sysfb_start_janitor(void)
{
	int pid;

	if(sysfb_janitor) return;

	pid = taskmgr_add_task(sysfb_reclaim_task, "Screen Reclaim Task",
	                       TASK_PRIORITY_LOW);
	if(pid < 0) return;

	taskmgr_task_start(pid);
	sysfb_janitor = 1;
}

/* Position and width of one colour channel, read off the bit mask that channel
*  alone produces. Both 0 for a mask of 0.
*
*  The mask is assumed to be contiguous, which every pixel format on hardware
*  is: a channel is a run of adjacent bits. A hypothetical scattered one would
*  come out as the run that spans it, which is wrong in the same way and to the
*  same degree as any other answer this file could invent for it. */
static void sysfb_channel(uint32_t mask, uint8_t *pos, uint8_t *size)
{
	int first;
	int last;
	int i;

	*pos  = 0;
	*size = 0;

	if(mask == 0) return;

	first = -1;
	last  = -1;

	for(i = 0; i < 32; i++)
	{
		if((mask & ((uint32_t)1 << i)) == 0) continue;

		if(first < 0) first = i;
		last = i;
	}

	*pos  = (uint8_t)first;
	*size = (uint8_t)(last - first + 1);
}

/* Fills in where the colour channels sit, which sys_fbinfo carries because 32
*  bpp is usually but not always 0x00RRGGBB and 16 bpp is usually but not
*  always 5-6-5.
*
*  fbcon.h publishes no accessor for the channel layout -- it has fbcon_rgb(),
*  which PACKS a colour, and that is asked instead of guessed. A pure red gives
*  back exactly the bits red occupies, and the same for the other two, so three
*  calls to the function that owns the format produce the format. Deriving it
*  from the depth here would be a second implementation of format_from_depth()
*  in fbcon.c, kept in step by hand, and would be wrong for precisely the modes
*  the fields exist for.
*
*  Two answers are refused rather than reported. A depth below 15 is an INDEXED
*  mode, where a pixel is a palette index and fbcon_rgb() returns the nearest
*  console colour -- a small integer that is not a bit field at all and would
*  read as a lie about a channel. And masks that overlap, or any that is zero,
*  mean the probe did not measure what it thinks it did. Both leave the six
*  fields at zero, which the struct's memset() already made them: no claim,
*  rather than a wrong one. A program that finds red_size at 0 knows it has to
*  work the format out for itself or refuse the mode. */
static void sysfb_format(sys_fbinfo *info)
{
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	if(fbcon_bpp() < 15) return;

	red   = fbcon_rgb(255, 0, 0);
	green = fbcon_rgb(0, 255, 0);
	blue  = fbcon_rgb(0, 0, 255);

	if(red == 0 || green == 0 || blue == 0) return;
	if((red & green) != 0 || (red & blue) != 0 || (green & blue) != 0) return;

	sysfb_channel(red,   &info->red_pos,   &info->red_size);
	sysfb_channel(green, &info->green_pos, &info->green_size);
	sysfb_channel(blue,  &info->blue_pos,  &info->blue_size);
}


/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

/* exit(status) -- terminates the calling task. This is the one call that
*  must not return to its caller.
*
*  Returning normally would be pointless: the stub ends in an iret, and that
*  iret would put the CPU back on the instruction after the "int 0x80" of a
*  task that is supposed to be dead. So the same trick fault_handler() uses
*  is applied here -- the saved context is overwritten in place with the
*  context of the next runnable task, and the iret lands in that task
*  instead. The exiting task's own registers are never restored again. */
/* Where sys_exit() leaves the frame the stub should return into, or 0 when no
*  task switch happened. It is a variable rather than a return value because
*  every entry in syscall_table[] has the same signature and that signature
*  yields the call's result; sys_exit needs to hand back something else
*  entirely. Written by sys_exit, read and cleared by syscall_handler, and
*  never live across an interrupt: both run with interrupts off, in the same
*  invocation of the stub. */
static struct regs *syscall_switch_to = 0;

static int sys_exit(struct regs *r)
{
	int pid;
	int i;
	struct regs *next;
	int status;

	status = (int)r->ebx;
	pid = taskmgr_get_currpid();

	/* No task is running, so there is nothing to terminate. That means the
	*  kernel itself issued the call -- report it and let the caller carry
	*  on, rather than switching a context that does not exist. */
	if(pid < 0)
	{
		printf("exit() called without a running task\n");
		r->eax = (unsigned int)SYS_ENOSYS;
		return 0;
	}

	/* The program's descriptors, working directory and the rest of its
	*  struct proc (proc.c) -- here, standing in its own address space, for
	*  the same reason as the screen below: a window's buffer is unmapped
	*  from the space it was mapped into, and this is the last moment that
	*  space is certainly the active one. The parent's exit record is
	*  written on the way, which is why the status goes in first: the task
	*  manager only learns it below, after the release.
	*
	*  The network goes with the descriptors. A program that returns without
	*  closing its sockets is the ordinary case, not the exceptional one, and
	*  the last close of each hands its connection to tcp.c to finish, as on
	*  other systems (syssock.c, CLOSING). Nothing on the network side is
	*  recorded against the pid itself any more: the legacy connection
	*  handles were, and they are retired. */
	proc_note_exit(status);
	proc_release(pid);

	/* And the screen, for the same reason and with one addition: this is the
	*  last moment at which the mapping can be removed cheaply and correctly.
	*  The task's address space is the ACTIVE one right now -- entering through
	*  a gate never reloads CR3 -- so the unmap below walks the very directory
	*  the pages are in and gets its invlpg for free, and the space is
	*  certainly still alive because the task is standing in it. A moment later
	*  it may not be: taskmgr_task_exit() makes the slot recyclable, and
	*  whoever recycles it hands the space back.
	*
	*  It is also not optional in the way a leaked connection is. A connection
	*  nobody closes costs one of eight slots; a screen nobody gives back is a
	*  console printing into a shadow buffer that never reaches the monitor,
	*  i.e. a machine that looks dead to the person sitting in front of it. */
	sysfb_release_task(pid);

	/* INTERRUPTS OFF FROM HERE TO THE IRET, and this is not tidiness.
	*
	*  Vector 0x80 is a TRAP gate (0xEF), chosen so that a system call can
	*  block -- which means IF is still set from ring 3 all the way through
	*  this function. Everything below runs in a window where a timer tick can
	*  land, and two separate things go wrong if one does.
	*
	*  The tick would push its frame on THIS task's kernel stack, the one that
	*  is about to stop existing, while current_task already names the task
	*  schedule() elected. schedule() would then file task_states[incoming]
	*  pointing into a dead stack -- and unlike the ESP bug above, no epilogue
	*  saves that.
	*
	*  And the frame this function publishes below travels in a file static,
	*  because every entry in syscall_table[] returns the call's result and
	*  this one needs to hand back something else. A tick in between lets
	*  another task issue a system call, whose syscall_handler clears the
	*  static on the way in, and the stub would then switch back into the
	*  frame of the task that just exited.
	*
	*  The exception path has no equivalent line because it needs none:
	*  isrs.c installs its vectors as INTERRUPT gates (0x8E), so the CPU has
	*  already cleared IF by the time fault_handler runs.
	*
	*  Nothing re-enables it here. The iret at the end of syscall_stub loads
	*  eflags from the incoming frame, which carries whatever IF that task was
	*  interrupted with -- so the incoming task gets its own answer rather
	*  than ours. */
	__asm__ __volatile__ ("cli" : : : "memory");

	/* The task is marked as ended and loses its remaining time slice, so the
	*  search below skips it. Ended, not aborted: a program that returns 0 has
	*  not failed, and "ps" saying it was aborted is read as a fault by exactly
	*  the person who went looking for one. */
	taskmgr_task_exit(pid, status);

	settextcolor(2,0);
	printf("Task %i exited with status %i\n", pid, status);
	settextcolor(15,0);

	/* schedule() hands back the context it was given until the current time
	*  slice is used up, so it is called until a different one comes out --
	*  bounded, because this runs inside an interrupt.
	*
	*  schedule() is also the only place that elects a task, and therefore the
	*  only place that loads CR3. When it returns a foreign context, the
	*  address space belonging to that context is already active. Nothing here
	*  switches anything, and nothing here should: this file is never told
	*  which space a task owns, and a second switch would only be an
	*  opportunity to disagree with the scheduler. */
	next = r;
	for(i = 0; i < SYSCALL_SCHEDULE_TRIES; i++)
	{
		next = schedule(r);
		if(next != r) break;
	}

	if(next != r)
	{
		/* Published for syscall_handler to return, so that syscall_stub can
		*  "mov esp, eax" into it -- the same handover irq_common_stub has
		*  always used.
		*
		*  This used to copy *next over *r and let the stub iret out of the
		*  old frame, which is wrong in one specific way: the copy moves every
		*  register EXCEPT esp. An incoming ring 3 task survived it because
		*  the iret pops useresp and ss out of the frame and repairs esp by
		*  accident; an incoming ring 0 task does not, and carried on running
		*  on the kernel stack of the task that had just exited. Whether that
		*  killed the machine came down to which epilogue the compiler had
		*  chosen for whatever function that task was parked in.
		*
		*  Neither the old copy nor this pointer cares which address space is
		*  loaded while it runs, and that is not luck: r points into the
		*  exiting task's kernel stack and next into the incoming task's, and
		*  both live above KERNEL_VIRTUAL_BASE, in the quarter of the
		*  directory every space shares. The iret at the end of the stub is
		*  the first instruction that actually needs the new space, and by
		*  then schedule() has long since loaded it. */
		syscall_switch_to = next;
		return 0;
	}

	/* Nothing left to switch to: there is no context the iret could return
	*  into that would not immediately be the dead task again. */
	settextcolor(4,0);
	printf("No runnable task left - CPU HALT\n");
	settextcolor(15,0);
	for(;;);

	return 0;
}

/* write(text) -- prints a NUL terminated string and returns the number of
*  characters written, or SYS_EFAULT if the pointer does not survive
*  user_string_len().
*
*  ONE CALL IS ONE PIECE OF OUTPUT, as the user library says it is
*  (user/lib/lib.c, above LIB_CON_CHUNK): the text goes through puts(),
*  which holds the console lock for the whole of it. It used to go through
*  putch() a character at a time, which takes the lock per character, and
*  a timer tick between two of them let another task print into the middle
*  of the line -- two copies of fputest finishing together wrote their OK
*  lines through each other often enough to fail the smoke test now and
*  then.
*
*  In pieces of SYS_WRITE_PIECE, copied out first: the lock is interrupts
*  off, and a line of the console mirrored to a serial port at 115200 baud
*  costs about 90 microseconds a character, so a whole SYS_WRITE_MAX would
*  hold them off for most of a tenth of a second. The library writes in
*  chunks of 128, so every write it makes is still one piece. */
#define SYS_WRITE_PIECE 128

static int sys_write(struct regs *r)
{
	char piece[SYS_WRITE_PIECE + 1];
	uint32_t addr;
	int len;
	int done;
	int n;
	int i;

	addr = (uint32_t)r->ebx;

	len = user_string_len(addr, SYS_WRITE_MAX);
	if(len < 0) return SYS_EFAULT;

	/* Validated above, so the bytes can be read without further checks. */
	for(done = 0; done < len; done += n)
	{
		n = len - done;
		if(n > SYS_WRITE_PIECE) n = SYS_WRITE_PIECE;
		for(i = 0; i < n; i++)
			piece[i] = *(const volatile char *)(addr + (uint32_t)(done + i));
		piece[n] = 0;
		puts(piece);
	}

	return len;
}

/* getpid() */
static int sys_getpid(struct regs *r)
{
	(void)r;
	return taskmgr_get_currpid();
}

/* sleep(ms) -- milliseconds. timer_wait() caps the value itself and ignores
*  anything <= 0, so no separate range check is needed here. */
static int sys_sleep(struct regs *r)
{
	sleep((int)r->ebx);
	return 0;
}

/* putch(c) -- a single character. No pointer involved, so nothing to
*  validate: every one of the 256 possible byte values is printable as far as
*  the VGA text buffer is concerned. */
static int sys_putch(struct regs *r)
{
	putch((unsigned char)(r->ebx & 0xFF));
	return 1;
}

/* uptime() -- milliseconds since boot. */
static int sys_uptime(struct regs *r)
{
	(void)r;
	return timer_get_ticks();
}

/* getch() -- waits for a key and returns it. The one call here that blocks on
*  something other than the clock.
*
*  Blocking inside a system call only works because vector 0x80 is a trap gate
*  and not an interrupt gate; syscall_install() at the bottom of this file says
*  why at length. An interrupt gate clears IF on entry, and a task waiting for
*  a keystroke with interrupts masked would be waiting for an IRQ that can
*  never be delivered -- by its own keyboard, and equally by the timer that
*  would otherwise let anybody else run. The gate type is what makes this call
*  possible at all, not a detail of it.
*
*  This used to be a hlt loop over getchn(), the non-blocking read, and it said
*  in this comment that a wait queue in tasks.c would be the right next step.
*  It is there now -- and the keyboard's end of it is not reachable from this
*  file. kb.c blocks on the address of last_key, which is a file static and is
*  in no header; system.h exports the driver's waiting read and nothing below
*  it. So the wait is not rebuilt here out of a channel this file would have to
*  invent, which is the one way to get a channel wrong that costs a task that
*  never runs again: getch() IS the blocking read, it is declared in system.h,
*  and calling it is how this call blocks.
*
*  What that changes is the cost of a shell sitting at its prompt. The old loop
*  left the task TASK_STATE_RUNNING, so the scheduler kept electing it for a
*  turn whose entire content was a read and a hlt, once per time slice for as
*  long as nobody typed. getch() puts the task in TASK_STATE_BLOCKED and the
*  scheduler passes it over until the keyboard handler wakes it.
*
*  Every case the old loop handled getch() handles too, and in the same shape:
*  a caller with no task running, or one that arrived with interrupts off,
*  falls back to exactly this hlt loop inside kb.c. It also keeps the property
*  this call needs -- it returns only a key that is really there, never 0 --
*  because its loop is over "last_key is empty" and it takes the key with
*  interrupts still off.
*
*  Two tasks can be inside it at once, the console and a ring 3 program, and
*  one key wakes both; the one that loses re-tests, finds nothing and blocks
*  again. That is the same single key slot the two shared before, with the same
*  consequence and no new one. */
/* Ctrl+C never reaches a program as a key. It is the console's request to
*  stop the program, and the shell, waiting for the program to end, is the
*  one that acts on it (kb.c, "The console's own keyboard"): a program that
*  happens to read the key would otherwise swallow it and could not be
*  stopped while it waits for a line. So the key is noted for the shell and
*  the read goes on as if it had not come. The Ctrl+R the console hands a
*  reader when the screen comes back is the shell's business too.
*
*  Unless the program has turned ISIG off on the console descriptor (tty.c):
*  then Ctrl+C is its own to read, through this call as through read(). */
static int sys_getch(struct regs *r)
{
	unsigned char c;

	(void)r;

	for(;;)
	{
		c = getch();
		if(c == CON_KEY_INTR && console_isig())
		{
			console_interrupt_note();
			continue;
		}
		if(c == CON_KEY_REDRAW) continue;
		return (int)c;
	}
}

/* peekch() -- the key that is waiting, or 0 when none is.
*
*  kb.c has no non-blocking read in system.h, but it does have one in the file:
*  getchn() is getch() without the wait, taking last_key and clearing it. So
*  nothing had to be built here beyond the local declaration at the top -- the
*  smallest thing that gives a non-blocking read, and it changes nothing in a
*  file this round does not own.
*
*  The 0 that means "nothing" is the driver's own EOS, which is also why the
*  keyboard tables map every key that has no character to 0: a modifier or a
*  function key is indistinguishable from no key at all through this call. That
*  is the existing behaviour of getch(), which loops past exactly those, and
*  not something introduced here. */
static int sys_peekch(struct regs *r)
{
	unsigned char c;

	(void)r;

	/* A Ctrl+C is the shell's, as in sys_getch() above. */
	c = getchn();
	if(c == CON_KEY_INTR && console_isig()) { console_interrupt_note(); return 0; }
	return (int)c;
}

/* cls() -- clears the screen. No arguments, nothing to validate; scrn.c takes
*  its own console lock and picks the text buffer or the framebuffer itself. */
static int sys_cls(struct regs *r)
{
	(void)r;
	cls();
	return 0;
}

/* setcolor(foreground, background) -- the attribute everything printed from
*  here on is drawn with.
*
*  Both arguments are range checked rather than masked. settextcolor() ands the
*  foreground with 0x0F but shifts the background left by four unmasked, so an
*  out of range background does not stay in its nibble; more to the point, a
*  program that asks for colour 200 has made a mistake, and telling it so is
*  more useful than quietly drawing something else. The cast to int is what
*  makes the test bite: ebx holds an unsigned register value, and 0x80000000
*  read as unsigned would pass a "> 15" test only by wrapping expectations, but
*  read as int it is plainly negative. */
static int sys_setcolor(struct regs *r)
{
	int foreground;
	int background;

	foreground = (int)r->ebx;
	background = (int)r->ecx;

	if(foreground < 0 || foreground > 15) return SYS_EINVAL;
	if(background < 0 || background > 15) return SYS_EINVAL;

	settextcolor((unsigned char)foreground, (unsigned char)background);
	return 0;
}

/* Which ATA drive the mounted filesystem sits on.
*
*  fat.h exposes the type, the label and the sizes, but not the drive number it
*  mounted -- fat_drive is private to fat.c. kernel.c's disk_init() walks
*  drives 0..ATA_MAX_DRIVES-1 and stops at the first one that mounts, so the
*  first present drive is the answer in every configuration this kernel is
*  actually handed, which is one disk. Two drives where the first is present
*  but carries nothing readable would make this name the wrong one. It is
*  reported rather than left at -1 because -1 already means something else here
*  ("no filesystem"), and the honest fix is a fat_drive() accessor in fat.h --
*  which is not this file's to add. */
static int fs_drive(void)
{
	int drive;

	for(drive = 0; drive < ATA_MAX_DRIVES; drive++)
	{
		if(ata_present(drive)) return drive;
	}

	return -1;
}

/* fsinfo(out) -- what is mounted, if anything.
*
*  Nothing mounted is a normal state on this kernel and not a failure: "make
*  run" boots with no disk at all. So the answer is SYS_ENOENT *and* a filled
*  in structure -- zeroed, with empty strings and drive -1 -- rather than an
*  error code alone. A caller that checks the return value learns there is no
*  filesystem; a caller that does not still reads empty fields instead of
*  whatever its own stack happened to hold, which is the difference between a
*  program that prints nothing and a program that prints garbage. */
static int sys_statfs(struct regs *r)
{
	sys_fsinfo info;
	uint32_t out;

	out = (uint32_t)r->ebx;

	if(!user_range_ok(out, (uint32_t)sizeof(sys_fsinfo), 1)) return SYS_EFAULT;

	memset(&info, 0, sizeof(info));
	info.drive = -1;

	if(!fat_mounted())
	{
		copy_to_user(out, &info, (uint32_t)sizeof(info));
		return SYS_ENOENT;
	}

	field_copy(info.type,  (int)sizeof(info.type),  fat_type());
	field_copy(info.label, (int)sizeof(info.label), fat_label());
	info.total_kib     = fat_total_kib();
	info.free_kib      = fat_free_kib();
	info.cluster_bytes = fat_cluster_bytes();
	info.drive         = (int32_t)fs_drive();

	copy_to_user(out, &info, (uint32_t)sizeof(info));
	return 0;
}

/* spawn(path, args, prio) -- loads a program from disk and starts it as a task
*  of its own. Returns the new pid; it does not wait for the program.
*
*  Both strings are copied onto this stack before exec.c sees them, for the
*  reason copy_string_from_user() gives: exec_spawn_path() builds a second
*  address space, and a ring 3 pointer is a statement about the caller's.
*
*  The priority is bounded at TASK_PRIORITY_HIGH rather than at
*  TASK_PRIORITY_REALTIME. The scheduler hands out time slices in proportion to
*  priority, so a realtime task obtained from ring 3 is a program that can
*  starve the shell it was started from, and the ability to ask for one is not
*  something a user program should get merely by passing a bigger number. It is
*  refused rather than silently clamped: a clamp would report success for a
*  request that was not granted. */
static int sys_spawn(struct regs *r)
{
	char path[SYS_PATH_MAX];
	char args[SYS_ARGS_MAX];
	const char *argp;
	uint32_t unused;
	int prio;
	int pid;

	prio = (int)r->edx;

	if(copy_string_from_user((uint32_t)r->ebx, path, SYS_PATH_MAX) < 0)
		return SYS_EFAULT;

	/* A null args pointer means "no command line" and is passed straight
	*  through as one, so exec.c can tell it apart from an empty string. */
	argp = 0;
	if(r->ecx != 0)
	{
		if(copy_string_from_user((uint32_t)r->ecx, args, SYS_ARGS_MAX) < 0)
			return SYS_EFAULT;
		argp = args;
	}

	if(prio < TASK_PRIORITY_LOW || prio > TASK_PRIORITY_HIGH) return SYS_EINVAL;

	if(!fat_mounted()) return SYS_ENOENT;

	pid = exec_spawn_path(path, argp, prio);
	if(pid < 0)
	{
		/* exec.c reports one negative value and puts the detail in
		*  exec_last_error(), so the split is made by asking a second
		*  question, on the error path only. A path that cannot be found at
		*  all is SYS_ENOENT; a path that can is a program that failed to
		*  load, and out of memory or out of task slots is what the header's
		*  SYS_ENOMEM was written for. A malformed ELF ends up in the same
		*  bucket, which is as fine a distinction as this file can make
		*  without error codes in exec.h. */
		if(fat_size(path, &unused) != 0) return SYS_ENOENT;
		return SYS_ENOMEM;
	}

	/* The pid may be a reused slot, and a slot is reused after its previous
	*  occupant was aborted -- which is the one way a task leaves without
	*  passing through sys_exit(). Anything still recorded against this number
	*  belongs to that dead task and must not be inherited by this one: the
	*  screen, which is recorded by pid alone. The resolver needs nothing
	*  here: dns.c keeps its owner's generation, so a slot given out again
	*  does not read to it as the owner still alive. */
	sysfb_release_task(pid);

	/* exec_spawn_path() hands the task back SUSPENDED on purpose, so that the
	*  shell can look at it -- or take it back down -- before it has executed
	*  anything. A system call has nothing to look at and nobody to ask, and
	*  the call is named spawn(): a caller that got a pid but no running task
	*  would have no way to start one, because there is no SYS_START. So this
	*  is the last step of the call rather than the caller's job. */
	taskmgr_task_start(pid);

	return pid;
}


/* Retired in v0.8, and gone from the table below: the legacy file calls --
*  SYS_STAT, SYS_READ, SYS_READDIR and SYS_FCREATE .. SYS_TRUNCATE -- whose
*  path-and-offset shape gave way to descriptors (sysfile.c and proc.c), and
*  the legacy network handles -- SYS_RESOLVE .. SYS_CLOSE, SYS_NETOPT and
*  SYS_NETSTATE -- which gave way to the BSD sockets of syssock.c. Their
*  numbers answer SYS_ENOSYS and are never given to another call. */


/* The task manager's reaper calls this whenever a task has ended, so what a
*  program held through its descriptors -- files, sockets, windows -- goes
*  back then rather than when its slot is next given out. That the release
*  runs in the reaper says nothing about how the program ended: proc.c reads
*  that from the program's exit record and hands it to each descriptor
*  (kfile.aborted, proc.h, rule 3), which is how an aborted program's
*  connections are reset wherever the release happens. */
void syscall_reap_tasks(void)
{
	proc_reap_dead();
}


/* ------------------------------------------------------------------ */
/* The screen, and what the user does to it                            */
/* ------------------------------------------------------------------ */

/* mapfb(out) -- puts the framebuffer into the caller's address space and hands
*  it the screen. Returns 0 and fills in *out, or a negative code.
*
*  THIS IS THE FIRST CALL THAT MAPS HARDWARE INTO A RING 3 ADDRESS SPACE, and
*  every other call in this file only ever handed ring 3 bytes it had copied.
*  What crosses here is a window onto the card: writes to it change what is on
*  the monitor, immediately, anywhere on it. That is the point of the call --
*  a graphical program cannot exist without it -- and the whole of the work
*  below is making sure that is ALL it is. Four things guard that:
*
*    - WHERE. SYS_FB_VIRT, and its comment is the argument that a 3 MiB
*      mapping there cannot land on the program image, on any task's stack or
*      on the argument block. Nothing is mapped over, because nothing of the
*      caller's is ever there to map over.
*    - WHAT. The physical range must lie above every frame the pmm has ever
*      heard of. A framebuffer is decoded outside RAM -- QEMU's stdvga puts it
*      at 0xFD000000 -- so this costs nothing in the ordinary case, and in the
*      case it is written for it is everything: an address that OVERLAPS RAM,
*      whether the bootloader lied, the mode line is wrong or a chipset carved
*      the buffer out of main memory, would map kernel memory into a user half
*      with PAGE_USER set. The check is a single compare and it converts the
*      worst outcome in this file into SYS_ENODEV.
*    - HOW MUCH. pitch * height, bounded by SYS_FB_MAX_BYTES, computed without
*      ever forming a product that could wrap.
*    - WHO ELSE. The console is on that screen. fbcon_suspend() takes it and
*      is refused if anybody already has it, which makes fbcon.c the second
*      opinion on the ownership this file records.
*
*  THE CACHING FLAGS COME FROM vmm_fb_flags(), and the argument is not this
*  file's to re-run: write-combining where cpu.c could program the PAT, plain
*  uncached where it could not, never write-back. A framebuffer left
*  write-back is the classic bug where the picture updates late or only when
*  something else evicts the line -- the writes sit in the cache and the card
*  has no way to be told. The same helper picks the console's mapping of the
*  same frames (vmm_map_fb()), which is the point: two mappings of one device
*  with different cacheability is an architecturally undefined thing to do,
*  and it would be undefined in a direction nobody could debug -- the console
*  and the program disagreeing about pixels neither of them wrote.
*
*  PAGE_USER is what the kernel's mapping does not have, and it is the whole
*  difference. It is added here only after the address, the range and the size
*  have all been settled.
*
*  The bounds are handed to the mouse as well. mouse.h asks for the screen the
*  pointer is drawn on and the driver's default is 640x480, set before anything
*  knew the mode -- so on a 1024x768 screen the pointer would stop a third of
*  the way from the right edge and the user could not get it back. Nothing is
*  restored on release, and that is correct rather than lazy: main.c derives
*  the console's own field from fbcon_width()/fbcon_height() too, so this is
*  the same rectangle either way. The screen does not change when its owner
*  does. */
static int sys_mapfb(struct regs *r)
{
	sys_fbinfo info;
	unsigned long flags;
	addrspace_t space;
	uint32_t out;
	uint32_t phys;
	uint32_t pitch;
	uint32_t height;
	uint32_t bytes;
	uint32_t off;
	uint32_t mapflags;
	int pid;

	out = (uint32_t)r->ebx;

	if(!user_range_ok(out, (uint32_t)sizeof(sys_fbinfo), 1)) return SYS_EFAULT;

	/* A screen held by a task that is already gone is not a busy screen. */
	sysfb_reap();

	/* No task means no address space of the caller's to map into, and no pid
	*  to record the ownership against. That is the kernel calling itself,
	*  which has fbcon_pixels() and does not need this. */
	pid = taskmgr_get_currpid();
	if(pid < 0) return SYS_EINVAL;

	phys   = fbcon_phys();
	pitch  = fbcon_pitch();
	height = fbcon_height();

	/* No framebuffer at all is the ordinary "make run" case rather than a
	*  failure: QEMU's -kernel loader does not implement the Multiboot video
	*  request, so the machine comes up in text mode and there is nothing here
	*  to hand over. Each of the five is asked because each is separately 0 in
	*  that case and a caller that got a structure full of zeroes would be
	*  drawing into an address of 0 with a pitch of 0. */
	if(phys == 0 || pitch == 0 || height == 0) return SYS_ENODEV;
	if(fbcon_width() == 0 || fbcon_bpp() == 0) return SYS_ENODEV;

	/* Size, and the product is only formed once it is known not to wrap: the
	*  division is against a constant that is never 0 and pitch is known
	*  non-zero above, so the test is exact rather than approximate. */
	if(height > SYS_FB_MAX_BYTES / pitch) return SYS_ENODEV;

	bytes = pitch * height;
	bytes = (bytes + (uint32_t)PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1);
	if(bytes == 0 || bytes > SYS_FB_MAX_BYTES) return SYS_ENODEV;

	/* Not RAM, and does not run off the end of the address space. The first
	*  is the isolation check the call comment describes; the second keeps the
	*  loop below from wrapping phys + off around zero and mapping the low
	*  frames -- which on this kernel are the ones holding it. */
	if(phys < pmm_total_bytes()) return SYS_ENODEV;
	if(phys > 0xFFFFFFFFu - (bytes - 1)) return SYS_ENODEV;

	space = taskmgr_task_space(pid);
	if(space == 0) return SYS_EINVAL;

	/* The claim is one indivisible step, for the reason sysfb_drop() gives:
	*  the timer preempts a system call, so a plain test followed by a store
	*  is two tasks both finding the screen free. */
	flags = sysnet_irq_save();

	if(sysfb_owner >= 0)
	{
		sysnet_irq_restore(flags);
		return SYS_EBUSY;
	}

	sysfb_owner = pid;
	sysfb_space = space;
	sysfb_bytes = bytes;

	sysnet_irq_restore(flags);

	/* fbcon.c gets to refuse as well. It does so when the console is already
	*  suspended by somebody who did not come through this gate -- "gfx" hands
	*  the screen over the same way -- and that is a busy screen even though
	*  no task owns it here. Reported as SYS_EBUSY rather than as an error of
	*  its own because it is the same thing to the caller: come back later. */
	if(fbcon_suspend() != 0)
	{
		flags = sysnet_irq_save();
		sysfb_owner = -1;
		sysfb_space = 0;
		sysfb_bytes = 0;
		sysnet_irq_restore(flags);

		return SYS_EBUSY;
	}

	/* PAGE_NOFREE because the frames are the card's: when the reaper takes
	*  this space down, the mapping goes and the frames stay. */
	mapflags = PAGE_PRESENT | PAGE_WRITE | PAGE_USER | PAGE_NOFREE |
	           vmm_fb_flags();

	for(off = 0; off < bytes; off += PAGE_SIZE)
	{
		if(vmm_map_in(space, SYS_FB_VIRT + off, phys + off, mapflags) == 0)
			continue;

		/* The only way this fails is the pmm having no frame left for the one
		*  page table the range needs. Everything done so far comes back --
		*  sysfb_drop() walks the whole range and does not mind the pages that
		*  never got mapped -- and the console is repainted, so a failed
		*  SYS_MAPFB leaves the machine exactly as it found it. */
		sysfb_drop();
		return SYS_ENOMEM;
	}

	/* The pointer's field becomes the screen, and the pointer is put in the
	*  middle of it.
	*
	*  Setting the bounds alone is not enough, and the difference is visible.
	*  The driver's own default field is 640x480, so a pointer nobody has moved
	*  sits at (320,240). Growing the field to 1920x1080 leaves it there --
	*  legal, inside the new rectangle, and three quarters of the way into the
	*  top left corner. A program that has just taken the whole screen has no
	*  way to find out: there is no call that reads the position, only events,
	*  so it draws its cursor wherever it assumes the pointer is and the two
	*  disagree until the user moves the mouse. That was seen on screen -- a
	*  cursor drawn at the centre while the first event reported (320,240).
	*
	*  Centring is the answer rather than adding a "where is it" call, because
	*  a defined starting point is what the program actually needs, and the
	*  centre is the one place both sides can agree on without asking. */
	mouse_set_bounds((int)fbcon_width(), (int)fbcon_height());
	mouse_set_position((int)fbcon_width() / 2, (int)fbcon_height() / 2);

	/* Asked a second time, after the mapping. The invariant that makes one
	*  check enough elsewhere -- only the caller edits the caller's half, and
	*  the caller is parked inside this call -- does not hold here, because
	*  THIS CALL edits it. A pointer that was valid on the way in cannot in
	*  fact have been covered (a page inside SYS_FB_VIRT's range was unmapped
	*  before, so the first check would have refused it), but the write below
	*  is the one place where being wrong about that is a store through a
	*  pointer the page tables no longer agree with, and the re-test is two
	*  compares and a walk. */
	if(!user_range_ok(out, (uint32_t)sizeof(sys_fbinfo), 1))
	{
		sysfb_drop();
		return SYS_EFAULT;
	}

	/* Built here and copied out in one go, for the reason copy_to_user()
	*  gives: the check was about a range as a whole, so the write should be
	*  too, and a struct that is zeroed first cannot carry kernel stack
	*  contents across the gate in its padding. */
	memset(&info, 0, sizeof(info));
	info.addr   = SYS_FB_VIRT;
	info.size   = bytes;
	info.width  = fbcon_width();
	info.height = height;
	info.pitch  = pitch;
	info.bpp    = fbcon_bpp();
	sysfb_format(&info);

	copy_to_user(out, &info, (uint32_t)sizeof(info));

	/* Last, and only on the path that actually gave the screen away: there is
	*  nothing to reclaim until somebody holds something. */
	sysfb_start_janitor();

	return 0;
}

/* unmapfb() -- gives the screen back and repaints the console.
*
*  Only the owner may. A task that never had it gets SYS_EINVAL, and so does a
*  task calling it while a DIFFERENT task holds the screen: the alternative is
*  a call that repaints the console over a picture somebody else is drawing,
*  which is precisely what one-owner-at-a-time exists to prevent, reachable by
*  any program that calls the wrong function.
*
*  Everything it does, sys_exit() does too. That is deliberate -- a program
*  that returns without calling this is the ordinary case, not a leak the
*  kernel has to punish -- and this call exists for the program that wants its
*  output printed into a console that is back. */
static int sys_unmapfb(struct regs *r)
{
	int pid;

	(void)r;

	sysfb_reap();

	pid = taskmgr_get_currpid();
	if(pid < 0) return SYS_EINVAL;
	if(sysfb_owner != pid) return SYS_EINVAL;

	sysfb_drop();
	return 0;
}

/* Takes the next mouse event into an ABI event. 1 if there was one.
*
*  The two structures are close enough to look interchangeable and are not:
*  mouse_event stores coordinates in int16_t and the button masks in uint8_t,
*  sys_input_event uses int32_t and uint32_t. The widening is the conversion,
*  and doing it through a local is what keeps a partially built structure out
*  of user memory. The button masks cross unchanged -- MOUSE_BUTTON_LEFT is 1,
*  RIGHT is 2, MIDDLE is 4, and user/include/syscall.h publishes the same three
*  numbers, so there is nothing to translate. */
static int sysinput_take_mouse(sys_input_event *ev)
{
	mouse_event m;

	if(mouse_poll(&m) == 0) return 0;

	memset(ev, 0, sizeof(*ev));
	ev->type    = SYS_INPUT_MOUSE;
	ev->time_ms = m.time_ms;
	ev->x       = (int32_t)m.x;
	ev->y       = (int32_t)m.y;
	ev->dx      = (int32_t)m.dx;
	ev->dy      = (int32_t)m.dy;
	ev->buttons = (uint32_t)m.buttons;
	ev->changed = (uint32_t)m.changed;

	return 1;
}

/* The same for the keyboard. 1 if a key was waiting.
*
*  getchn() is the non-blocking read SYS_PEEKCH already uses, and 0 is the
*  driver's own "nothing", which is also what every key that has no character
*  maps to -- a modifier or a function key is indistinguishable from no key at
*  all through this interface, exactly as it is through SYS_GETCH.
*
*  Only type, time and key are filled in. The other fields belong to the mouse
*  by the header's own comments, and a key event that carried a pointer
*  position would be inviting a program to read x and y out of an event that
*  is not about the pointer. The time is taken here rather than in the driver
*  because kb.c does not record one: it is when the key was COLLECTED, which
*  on a 20 ms sample is within a sample of when it was pressed. */
static int sysinput_take_key(sys_input_event *ev)
{
	unsigned char key;

	key = getchn();
	if(key == 0) return 0;

	memset(ev, 0, sizeof(*ev));
	ev->type    = SYS_INPUT_KEY;
	ev->time_ms = (uint32_t)timer_get_ticks();
	ev->key     = (uint32_t)key;

	return 1;
}

/* Which of the two was served last, so the next look starts with the other
*  one. See sysinput_take(). */
static int sysinput_mouse_first = 1;

/* One event out of whichever source has one, alternating which is asked
*  first. 1 if *ev was filled in.
*
*  BOTH SOURCES CAN HAVE SOMETHING AT ONCE and that is the case worth
*  designing for rather than discovering: a user holding a key while moving the
*  mouse produces a repeat every 33 ms and a packet every few, and only one
*  event is returned per call. A fixed order starves the other source for as
*  long as the preferred one keeps delivering -- keyboard first means the
*  pointer stops moving while a key is held, mouse first means a held key is
*  swallowed for as long as the mouse is moving. Neither is acceptable and
*  neither is more acceptable than the other, which is why the choice is not
*  made once but alternated: whichever source was served last is asked second
*  next time, so the worst case for either is one event of delay behind the
*  other. Cheap, and it needs no knowledge of what either device is doing.
*
*  The variable is shared by every task in this call rather than kept per task.
*  Two graphical programs cannot both be reading input usefully anyway -- there
*  is one keyboard slot and one mouse queue between them -- and a global that
*  is only ever a hint about ORDER cannot make either of them miss an event.
*
*  Both takes are destructive, which is what lets this be the condition of the
*  wait below: there is no way to ASK either driver whether something is
*  waiting without consuming it (mouse.h offers mouse_poll() and nothing
*  weaker, kb.c's getchn() takes the key as it reads it), so the test and the
*  take are one action, and the caller runs it with interrupts off. */
static int sysinput_take(sys_input_event *ev)
{
	if(sysinput_mouse_first)
	{
		if(sysinput_take_mouse(ev))
		{
			sysinput_mouse_first = 0;
			return 1;
		}

		return sysinput_take_key(ev);
	}

	if(sysinput_take_key(ev))
	{
		sysinput_mouse_first = 1;
		return 1;
	}

	return sysinput_take_mouse(ev);
}

/* input(out, timeout_ms) -- the next thing the user did. 1 when *out was
*  filled in, 0 when the time ran out, negative on a bad argument.
*
*  ONE QUEUE FOR TWO DEVICES, because a program with a pointer and a keyboard
*  has to wait for whichever comes first and this kernel cannot wait on two
*  things at once: task_wait() takes one channel. So one of the two has to be
*  the one that wakes the task and the other has to be sampled, and the choice
*  is made by what the drivers publish. mouse.h has mouse_wait_channel(),
*  woken from the interrupt for every packet. kb.c blocks on the address of
*  last_key, which is in no header -- and sys_getch() above already says what
*  this file does about that: it does not rebuild the wait out of a channel it
*  would have to invent, because a channel that is wrong by one address is a
*  task that never runs again. So the wait is on the mouse and the keyboard is
*  read once per turn, at SYS_INPUT_POLL, which is what that constant is.
*
*  The consequence is worth stating plainly: a mouse packet wakes this call at
*  once, a keystroke is noticed within 20 ms. If the keyboard ever exports its
*  channel the two become symmetrical and this loop does not otherwise change.
*
*  THE IDIOM IS system.h's, and the condition it tests is sysinput_take()
*  itself. Interrupts are off across the test AND the block, so a packet or a
*  key that arrives between the two cannot be lost; the condition is re-tested
*  after every wake rather than trusted, so a wake for the other waiter -- the
*  console is in getch() on the same keyboard, and a second task can be in here
*  -- costs one turn of the loop instead of an event. The take being
*  destructive is what makes the test meaningful: what it reports is not "there
*  is something" but "I have it", which cannot then be stolen between the test
*  and the return.
*
*  It is not tied to SYS_MAPFB while nobody holds the screen: a program that
*  has not taken it may still want the pointer. Once somebody does, though,
*  the pointer and the keys are that program's -- the desktop's -- and any
*  other caller gets SYS_EBUSY. Since v0.8 the desktop hands them on itself,
*  window-relative, to the program whose window is under the pointer or in
*  front (syswin.c, wm_post()); a second reader of the same queue would only
*  steal events from it at random.
*
*  AND THE DESKTOP WAITS FOR WINDOWS TOO. Besides the mouse it waits on
*  syswin_desktop_channel(), which syswin.c wakes when a program's window
*  has news -- drawn into, retitled, closed. The test that goes with that
*  wait is syswin_desktop_pending(), made with interrupts off like the
*  take, and when it is true the call returns 0 at once, exactly as if its
*  time had run out: the desktop's loop does its window work on every turn
*  anyway (user/gui/clients.c), it only needs to be woken for it.
*
*  What it shares with SYS_GETCH is the one key slot in kb.c: the console's own
*  getch() takes from it too, so whoever looks first wins. In practice the
*  shell is in run_wait() while a program it started runs -- main.c says why it
*  deliberately does not poll the keyboard there -- so a program has the
*  keyboard to itself until the shell gives up waiting for it.
*
*  timeout_ms of 0 waits forever, which is task_wait()'s own convention and
*  what user/include/syscall.h documents; a negative one is not a duration and is
*  refused. Even a forever wait is chunked, so a task blocked here is blocked
*  in the scheduler's sense -- "ps" shows Blocked, not a busy loop -- and comes
*  back once every SYS_INPUT_POLL to look at the keyboard. */
static int sys_input(struct regs *r)
{
	sys_input_event ev;
	const void *chans[2];
	unsigned long flags;
	uint32_t out;
	uint32_t start;
	uint32_t waited;
	int timeout;
	int chunk;
	int got;
	int news;
	int pid;

	out     = (uint32_t)r->ebx;
	timeout = (int)r->ecx;

	if(!user_range_ok(out, (uint32_t)sizeof(sys_input_event), 1))
		return SYS_EFAULT;
	if(timeout < 0) return SYS_EINVAL;

	pid = taskmgr_get_currpid();
	if(sysfb_owner >= 0 && sysfb_owner != pid) return SYS_EBUSY;

	chans[0] = mouse_wait_channel();
	chans[1] = syswin_desktop_channel();

	start = (uint32_t)timer_get_ticks();

	for(;;)
	{
		/* How much of the caller's budget is left, and therefore how long
		*  this turn may block. Worked out before the take so that a call with
		*  a timeout that has already expired still gets one look at both
		*  devices -- input(out, 0-length) is a poll, and a poll that returns
		*  without looking would be useless. */
		chunk = SYS_INPUT_POLL;

		if(timeout != 0)
		{
			waited = sysnet_ms_since(start);
			if(waited >= (uint32_t)timeout) chunk = 0;
			else if((uint32_t)timeout - waited < (uint32_t)SYS_INPUT_POLL)
				chunk = (int)((uint32_t)timeout - waited);
		}

		flags = sysnet_irq_save();

		got = sysinput_take(&ev);
		news = !got && syswin_desktop_pending(pid);

		/* Only when there is something to wait for and somebody to wait. A
		*  caller with no current task is answered "timed out" by task_wait()
		*  at once, which would turn this into a spin; it is not reachable from
		*  ring 3 and costs one comparison to keep out. chunk of 0 means the
		*  budget is gone, and task_wait() would read that as "wait forever". */
		if(!got && !news && chunk > 0 && pid >= 0)
			task_wait_any(chans, 2, chunk);

		sysnet_irq_restore(flags);

		if(got)
		{
			copy_to_user(out, &ev, (uint32_t)sizeof(ev));
			return 1;
		}

		if(chunk == 0 || news) return 0;

		/* No task: the wait above did not happen, so this is the fallback
		*  sysnet_pump() uses for the same case -- sleep rather than spin. */
		if(taskmgr_get_currpid() < 0) sleep(chunk);
	}
}


/* ------------------------------------------------------------------ */
/* What a desktop shows in its corners                                 */
/* ------------------------------------------------------------------ */

/* time(out) -- the wall clock, in local time.
*
*  cmos_readtime() runs with interrupts off and may spin on the RTC's update
*  flag for up to a couple of milliseconds, so this is not a call to make in a
*  tight loop. A clock that shows minutes needs it once a second at most and
*  can count the rest on SYS_UPTIME, which is what the desktop does. */
static int sys_time(struct regs *r)
{
	sys_datetime t;
	datetime now;
	uint32_t out;

	out = (uint32_t)r->ebx;

	if(!user_range_ok(out, (uint32_t)sizeof(sys_datetime), 1)) return SYS_EFAULT;

	now = cmos_readtime();

	memset(&t, 0, sizeof(t));
	t.year           = now.years;
	t.month          = now.months;
	t.day            = now.days;
	t.hour           = now.hours;
	t.minute         = now.minutes;
	t.second         = now.seconds;
	t.weekday        = now.weekday;
	t.utc_offset_min = now.utc_offset_minutes;
	if(now.is_dst)    t.flags |= SYS_TIME_DST;
	if(now.plausible) t.flags |= SYS_TIME_PLAUSIBLE;

	copy_to_user(out, &t, (uint32_t)sizeof(t));
	return 0;
}

/* sysinfo(out, size) -- the counters the status bar and "mem" show.
*
*  The caller says how big its structure is and gets at most that much back,
*  so the structure can grow at the end without breaking a program compiled
*  against the shorter one -- see the note at SYS_SYSINFO. Fewer than the two
*  header fields is refused, because a program that cannot even receive the
*  size has no way to tell what it got. The return value is the number of
*  bytes written.
*
*  Network state is reported as what the stack actually knows and nothing it
*  would have to guess: whether there is a card, whether the stack is up,
*  whether it holds an address and whether a DHCP lease gave it that address.
*  There is no "cable plugged in" flag, because no driver here reads the link
*  state back after probing -- a status icon claiming to show it would be
*  showing a constant. */
static int sys_sysinfo_call(struct regs *r)
{
	sys_sysinfo info;
	uint32_t out;
	uint32_t want;

	out  = (uint32_t)r->ebx;
	want = (uint32_t)r->ecx;

	if(want < 2 * (uint32_t)sizeof(uint32_t)) return SYS_EINVAL;
	if(want > (uint32_t)sizeof(sys_sysinfo))
		want = (uint32_t)sizeof(sys_sysinfo);

	if(!user_range_ok(out, want, 1)) return SYS_EFAULT;

	memset(&info, 0, sizeof(info));
	info.size          = want;
	info.version       = SYS_SYSINFO_VERSION;
	info.uptime_ms     = (uint32_t)timer_get_ticks();
	info.mem_total_kib = pmm_total_frames() * 4;
	info.mem_free_kib  = pmm_free_frames_count() * 4;
	info.heap_used     = heap_used();
	info.heap_total    = heap_total();
	info.tasks         = (uint32_t)taskmgr_get_taskcount();
	info.tasks_blocked = (uint32_t)taskmgr_blocked_count();
	info.syscalls      = syscall_calls;

	if(netdev_present())
	{
		info.net_flags |= SYS_NET_CARD;
		field_copy(info.net_card, (int)sizeof(info.net_card), netdev_name());
	}
	if(net_up())
		info.net_flags |= SYS_NET_UP;
	if(net_ip() != 0)
	{
		info.net_flags  |= SYS_NET_ADDRESS;
		info.net_ip      = net_ip();
		info.net_mask    = net_netmask();
		info.net_gateway = net_gateway();
	}
	if(dhcp_state() == DHCP_STATE_BOUND)
	{
		info.net_flags |= SYS_NET_DHCP;
		info.net_dns    = dhcp_dns();
	}

	field_copy(info.kernel_version, (int)sizeof(info.kernel_version),
	           tomatos_version());
	field_copy(info.kernel_build, (int)sizeof(info.kernel_build),
	           tomatos_build());

	copy_to_user(out, &info, want);
	return (int)want;
}

/* getrandom(buf, len) -- bytes from random.c's generator.
*
*  Bounded at SYS_RANDOM_MAX because the bytes are made on the kernel stack
*  and copied out, and because a caller that wants more is a caller with a
*  loop; nothing gains from one call holding interrupts off for a megabyte
*  of ChaCha20. Before the generator is seeded the call waits for it rather
*  than hand out numbers it does not trust. That is a quarter of a second
*  after the timer starts at most, so no program will ever see it -- the
*  first one runs seconds later -- but a key made from the boot-time seed
*  alone is the one mistake this call exists to rule out. */
static int sys_getrandom(struct regs *r)
{
	uint8_t bytes[SYS_RANDOM_MAX];
	uint32_t out;
	int len;

	out = (uint32_t)r->ebx;
	len = (int)r->ecx;

	if(len < 0) return SYS_EINVAL;
	if(len == 0) return 0;
	if(len > SYS_RANDOM_MAX) len = SYS_RANDOM_MAX;

	if(!user_range_ok(out, (uint32_t)len, 1)) return SYS_EFAULT;

	while(!random_ready())
		sleep(10);

	random_bytes(bytes, (uint32_t)len);
	copy_to_user(out, bytes, (uint32_t)len);
	memset(bytes, 0, sizeof(bytes));
	return len;
}

/* brk(addr) -- the calling program's heap.
*
*  The heap is the run of pages between the end of the image (the loader
*  records it, tasks.c keeps it) and the break. Growing maps fresh frames into
*  the caller's space, which is the active one, so vmm_map() puts them in and
*  takes care of the TLB; shrinking unmaps them and gives the frames back.
*  Both happen at once, because nothing in this kernel maps on a page fault --
*  a fault is the end of the program -- and because every call that takes a
*  buffer checks that its pages are present.
*
*  TWO LIMITS, and neither is a quota:
*    - the break stays below SYS_BRK_LIMIT, the framebuffer window, which is
*      the next thing up in a user half (the comment at SYS_FB_VIRT has the
*      whole map);
*    - SYS_BRK_RESERVE frames stay free for the kernel. A program that asks
*      for the machine's last megabyte gets SYS_ENOMEM, and the network, the
*      disk cache and the next program's page tables still get their frames.
*  Within those, one program may have all the memory there is. That is the
*  whole of the policy, and it is enough for a machine that runs one large
*  program at a time.
*
*  A failure part way gives back everything this call mapped, so the break
*  and the mapping never disagree. */
#define SYS_BRK_LIMIT    SYS_FB_VIRT
#define SYS_BRK_RESERVE  512u            /* frames, i.e. 2 MiB */

static uint32_t brk_page_up(uint32_t a)
{
	return (a + (PAGE_SIZE - 1)) & ~(uint32_t)(PAGE_SIZE - 1);
}

static void brk_unmap(uint32_t from, uint32_t to)
{
	uint32_t page;
	uint32_t frame;

	for(page = from; page < to; page += PAGE_SIZE)
	{
		frame = vmm_get_phys(page);
		if(frame == 0) continue;

		vmm_unmap(page);
		pmm_free_frame((void *)(frame & ~(uint32_t)(PAGE_SIZE - 1)));
	}
}

static int sys_brk(struct regs *r)
{
	uint32_t want;
	uint32_t base;
	uint32_t brk;
	uint32_t old_end;
	uint32_t new_end;
	uint32_t page;
	uint32_t frame;

	want = (uint32_t)r->ebx;

	if(taskmgr_brk_get(&base, &brk) != 0) return SYS_EINVAL;
	if(want == 0) return (int)brk;
	if(want < base) return SYS_EINVAL;
	if(want > SYS_BRK_LIMIT) return SYS_ENOMEM;

	old_end = brk_page_up(brk);
	new_end = brk_page_up(want);

	if(new_end > old_end)
	{
		if(pmm_free_frames_count() < ((new_end - old_end) >> 12) + SYS_BRK_RESERVE)
			return SYS_ENOMEM;

		for(page = old_end; page < new_end; page += PAGE_SIZE)
		{
			/* Nothing should be there -- the loader maps the image below
			*  base and nothing else in a user half lies below the limit --
			*  but vmm_map() would replace a mapping without a word, and the
			*  frame behind it would be lost. */
			if(vmm_is_mapped(page)) break;

			frame = (uint32_t)pmm_alloc_frame();
			if(frame == 0) break;
			if(frame > (uint32_t)DIRECT_MAP_LIMIT)
			{
				pmm_free_frame((void *)frame);
				break;
			}

			/* The pmm hands frames out as their last owner left them, and
			*  this one may have been another program's. */
			memset(P2V(frame), 0, PAGE_SIZE);

			if(vmm_map(page, frame, PAGE_PRESENT | PAGE_WRITE | PAGE_USER) != 0)
			{
				pmm_free_frame((void *)frame);
				break;
			}
		}

		if(page < new_end)
		{
			brk_unmap(old_end, page);
			return SYS_ENOMEM;
		}
	}
	else if(new_end < old_end)
	{
		brk_unmap(new_end, old_end);
	}

	taskmgr_brk_set(want);
	return (int)want;
}


/* ------------------------------------------------------------------ */
/* The console for a Terminal window                                   */
/* ------------------------------------------------------------------ */

/* SYS_CONREAD and SYS_CONWRITE are the two ends of the console a terminal
*  emulator needs: what the console printed, as a stream of bytes, and keys
*  to type into it. They exist for the desktop's Terminal window, which shows
*  the shell while the desktop has the screen; scrn.c ("The console as a
*  stream") and kb.c ("The console's own keyboard") explain the two halves.
*
*  SYS_CONREAD(pos, buf, len) copies what was printed from *pos on and moves
*  *pos past it. The position is the reader's: the kernel keeps none, so any
*  number of readers can follow the console, a reader that crashes leaves
*  nothing behind, and one that starts at 0 gets the oldest bytes still
*  kept. A position that was overwritten meanwhile also starts at the oldest
*  byte, and the reader can tell, because *pos then moved by more than the
*  count returned. Never waits: 0 means nothing new.
*
*  SYS_CONWRITE(keys, len) types keys into the console. Only the program that
*  has the screen may: it is the one the user is typing into, and while it
*  has the screen the console's keyboard is the queue this fills. Any other
*  program gets SYS_EBUSY -- typing commands into the shell behind the user's
*  back is not something a program should be able to do quietly. Answers how
*  many keys fitted; the rest can be offered again. */
#define SYS_CON_READ_MAX   4096
#define SYS_CON_CHUNK       256
#define SYS_CON_WRITE_MAX    64

static int sys_conread(struct regs *r)
{
	unsigned char chunk[SYS_CON_CHUNK];
	unsigned long pos;
	unsigned long want;
	uint32_t posp;
	uint32_t out;
	int len;
	int total;
	int n;

	posp = (uint32_t)r->ebx;
	out  = (uint32_t)r->ecx;
	len  = (int)r->edx;

	if(len < 0) return SYS_EINVAL;
	if(len > SYS_CON_READ_MAX) len = SYS_CON_READ_MAX;
	if(!user_range_ok(posp, sizeof(pos), 1)) return SYS_EFAULT;
	if(!user_range_ok(out, (uint32_t)len, 1)) return SYS_EFAULT;

	pos = *(const unsigned long *)posp;
	total = 0;

	while(total < len)
	{
		n = len - total;
		if(n > SYS_CON_CHUNK) n = SYS_CON_CHUNK;

		/* Each chunk is asked for from where the last one ended. If the
		*  stream moved past that meanwhile, the bytes would not join up:
		*  stop there, and the next call starts over at the oldest byte. */
		want = pos;
		n = console_stream_read(&pos, chunk, n);
		if(total > 0 && pos - (unsigned long)n != want)
		{
			pos = want;
			break;
		}
		if(n == 0) break;

		copy_to_user(out + (uint32_t)total, chunk, (uint32_t)n);
		total += n;
	}

	copy_to_user(posp, &pos, sizeof(pos));
	return total;
}

static int sys_conwrite(struct regs *r)
{
	unsigned char keys[SYS_CON_WRITE_MAX];
	uint32_t in;
	int len;
	int i;

	in  = (uint32_t)r->ebx;
	len = (int)r->ecx;

	if(len < 0) return SYS_EINVAL;
	if(len == 0) return 0;
	if(len > SYS_CON_WRITE_MAX) len = SYS_CON_WRITE_MAX;
	if(!user_range_ok(in, (uint32_t)len, 0)) return SYS_EFAULT;
	if(sysfb_owner < 0 || sysfb_owner != taskmgr_get_currpid())
		return SYS_EBUSY;

	for(i = 0; i < len; i++)
		keys[i] = ((const unsigned char *)in)[i];

	return console_input(keys, len);
}


/* ------------------------------------------------------------------ */
/* Dispatch                                                            */
/* ------------------------------------------------------------------ */

/* Indexed by call number. A table instead of a switch, so that an unknown
*  number is a bounds check and a null test rather than a forgotten case --
*  any gap up to SYSCALL_MAX is zero and answers with SYS_ENOSYS. The slots
*  past the last call are exactly such a gap: a number ring 3 invents below
*  SYSCALL_MAX finds a null entry, one at or above it fails the bounds check,
*  and the null test is what keeps the next number added to syscall.h safe
*  before it has a handler. */
/* ------------------------------------------------------------------ */
/* Carried-over calls under their v0.8 numbers                         */
/* ------------------------------------------------------------------ */

/* Eleven of the legacy calls have no POSIX counterpart and are still needed:
*  exit, getpid, brk, getrandom, sysinfo and fsinfo, and the desktop's
*  framebuffer, input and console mirror. A program built against the C
*  library calls them under their numbers in the v0.8 blocks (abi.h:
*  70..75, 102..106) and expects -TOS_Exxx on failure, like every other
*  call from 40 up. The handlers stay the legacy ones, which a v0.7 program
*  still reaches under the old numbers; the adapters below only translate
*  the error codes. The structures are the legacy layouts with fixed-width
*  names -- the asserts make sure they stay the same bytes. */
typedef char abi_fbinfo_same[sizeof(tos_fbinfo) == sizeof(sys_fbinfo) ? 1 : -1];
typedef char abi_input_same[sizeof(tos_input_event) == sizeof(sys_input_event) ? 1 : -1];
typedef char abi_fsinfo_same[sizeof(tos_fsinfo) == sizeof(sys_fsinfo) ? 1 : -1];
typedef char abi_sysinfo_same[sizeof(tos_sysinfo) == sizeof(sys_sysinfo) ? 1 : -1];
typedef char abi_random_same[TOS_RANDOM_MAX == SYS_RANDOM_MAX ? 1 : -1];

/* A legacy result as a v0.8 one: the legacy codes are -1 .. -15, each with
*  an errno of the same meaning; anything else passes through. */
static int legacy_errno(int rc)
{
	switch(rc)
	{
	case SYS_ENOSYS:     return -TOS_ENOSYS;
	case SYS_EFAULT:     return -TOS_EFAULT;
	case SYS_ENOENT:     return -TOS_ENOENT;
	case SYS_EIO:        return -TOS_EIO;
	case SYS_EINVAL:     return -TOS_EINVAL;
	case SYS_ENOMEM:     return -TOS_ENOMEM;
	case SYS_ENETDOWN:   return -TOS_ENETDOWN;
	case SYS_ETIMEDOUT:  return -TOS_ETIMEDOUT;
	case SYS_ECONNRESET: return -TOS_ECONNRESET;
	case SYS_EEXIST:     return -TOS_EEXIST;
	case SYS_EROFS:      return -TOS_EROFS;
	case SYS_ENOSPC:     return -TOS_ENOSPC;
	case SYS_ENODEV:     return -TOS_ENODEV;
	case SYS_EBUSY:      return -TOS_EBUSY;
	case SYS_EAGAIN:     return -TOS_EAGAIN;
	}
	return rc;
}

/* brk answers an address, which may be negative as an int, so only the two
*  codes it can actually fail with are translated -- never an address that
*  happens to equal one. (Both are tiny negative numbers; no break is ever
*  within 15 bytes of 4 GiB.) */
static int carry_brk(struct regs *r)
{
	int rc;

	rc = sys_brk(r);
	if(rc == SYS_EINVAL) return -TOS_EINVAL;
	if(rc == SYS_ENOMEM) return -TOS_ENOMEM;
	return rc;
}

static int carry_getpid(struct regs *r)    { return legacy_errno(sys_getpid(r)); }
static int carry_getrandom(struct regs *r) { return legacy_errno(sys_getrandom(r)); }
static int carry_sysinfo(struct regs *r)   { return legacy_errno(sys_sysinfo_call(r)); }
static int carry_fsinfo(struct regs *r)    { return legacy_errno(sys_statfs(r)); }
static int carry_fb_map(struct regs *r)    { return legacy_errno(sys_mapfb(r)); }
static int carry_fb_unmap(struct regs *r)  { return legacy_errno(sys_unmapfb(r)); }
static int carry_input(struct regs *r)     { return legacy_errno(sys_input(r)); }
static int carry_con_read(struct regs *r)  { return legacy_errno(sys_conread(r)); }
static int carry_con_write(struct regs *r) { return legacy_errno(sys_conwrite(r)); }

/*
*  From v0.8 on every entry names its number, because the table is no longer
*  one run: the legacy calls 0..34, then the POSIX layer in blocks from 40
*  (abi/tomatos/abi.h), with gaps between the blocks that stay null. The
*  legacy run has gaps of its own now -- 11..13, 15..23, 31 and 32, the
*  calls v0.8 retired (syscall.h) -- and they stay null for good, so a
*  program from before v0.8 that still makes one is told SYS_ENOSYS rather
*  than reaching whatever might otherwise have been put there. The
*  handlers of the new blocks live in files of their own (sysimpl.h), and a
*  part that is not written yet answers -TOS_ENOSYS from its own file, so
*  the table does not change when it is. */
static syscall_fn syscall_table[SYSCALL_MAX] =
{
	[SYS_EXIT]      = sys_exit,
	[SYS_WRITE]     = sys_write,
	[SYS_GETPID]    = sys_getpid,
	[SYS_SLEEP]     = sys_sleep,
	[SYS_PUTCH]     = sys_putch,
	[SYS_UPTIME]    = sys_uptime,
	[SYS_GETCH]     = sys_getch,
	[SYS_PEEKCH]    = sys_peekch,
	[SYS_CLS]       = sys_cls,
	[SYS_SETCOLOR]  = sys_setcolor,
	[SYS_FSINFO]    = sys_statfs,
	[SYS_SPAWN]     = sys_spawn,
	[SYS_MAPFB]     = sys_mapfb,
	[SYS_UNMAPFB]   = sys_unmapfb,
	[SYS_INPUT]     = sys_input,
	[SYS_TIME]      = sys_time,
	[SYS_SYSINFO]   = sys_sysinfo_call,
	[SYS_GETRANDOM] = sys_getrandom,
	[SYS_BRK]       = sys_brk,
	[SYS_CONREAD]   = sys_conread,
	[SYS_CONWRITE]  = sys_conwrite,

	/* files and descriptors: proc.c, sysfile.c, syspoll.c */
	[TOS_SYS_OPEN]          = sys_file_open,
	[TOS_SYS_CLOSE]         = sys_fd_close,
	[TOS_SYS_READ]          = sys_fd_read,
	[TOS_SYS_WRITE]         = sys_fd_write,
	[TOS_SYS_LSEEK]         = sys_fd_lseek,
	[TOS_SYS_FSTAT]         = sys_fd_fstat,
	[TOS_SYS_STAT]          = sys_file_stat,
	[TOS_SYS_GETDENTS]      = sys_fd_getdents,
	[TOS_SYS_MKDIR]         = sys_file_mkdir,
	[TOS_SYS_RMDIR]         = sys_file_rmdir,
	[TOS_SYS_UNLINK]        = sys_file_unlink,
	[TOS_SYS_RENAME]        = sys_file_rename,
	[TOS_SYS_FTRUNCATE]     = sys_fd_ftruncate,
	[TOS_SYS_FSYNC]         = sys_fd_fsync,
	[TOS_SYS_CHDIR]         = sys_file_chdir,
	[TOS_SYS_GETCWD]        = sys_fd_getcwd,
	[TOS_SYS_DUP]           = sys_fd_dup,
	[TOS_SYS_FCNTL]         = sys_fd_fcntl,
	[TOS_SYS_IOCTL]         = sys_fd_ioctl,
	[TOS_SYS_POLL]          = sys_poll,

	/* processes and time: sysproc.c */
	[TOS_SYS_SPAWNV]        = sys_spawnv,
	[TOS_SYS_WAITPID]       = sys_waitpid,
	[TOS_SYS_KILL]          = sys_kill,
	[TOS_SYS_GETPPID]       = sys_getppid,
	[TOS_SYS_CLOCK_GETTIME] = sys_clock_gettime,
	[TOS_SYS_NANOSLEEP]     = sys_nanosleep,

	/* the system, carried over: the adapters above */
	[TOS_SYS_EXIT]          = sys_exit,
	[TOS_SYS_GETPID]        = carry_getpid,
	[TOS_SYS_BRK]           = carry_brk,
	[TOS_SYS_GETRANDOM]     = carry_getrandom,
	[TOS_SYS_SYSINFO]       = carry_sysinfo,
	[TOS_SYS_FSINFO]        = carry_fsinfo,

	/* sockets: syssock.c */
	[TOS_SYS_SOCKET]        = sys_socket,
	[TOS_SYS_CONNECT]       = sys_sock_connect,
	[TOS_SYS_SEND]          = sys_sock_send,
	[TOS_SYS_RECV]          = sys_sock_recv,
	[TOS_SYS_SHUTDOWN]      = sys_sock_shutdown,
	[TOS_SYS_GETSOCKOPT]    = sys_sock_getopt,
	[TOS_SYS_SETSOCKOPT]    = sys_sock_setopt,
	[TOS_SYS_SOCKNAME]      = sys_sock_name,
	[TOS_SYS_RESOLVE4]      = sys_resolve4,

	/* windows: syswin.c */
	[TOS_SYS_WIN_CREATE]    = sys_win_create,
	[TOS_SYS_WIN_CTL]       = sys_win_ctl,
	[TOS_SYS_WM_POLL]       = sys_wm_poll,
	[TOS_SYS_WM_MAP]        = sys_wm_map,
	[TOS_SYS_WM_UNMAP]      = sys_wm_unmap,
	[TOS_SYS_WM_POST]       = sys_wm_post,

	/* the screen and the console, carried over */
	[TOS_SYS_FB_MAP]        = carry_fb_map,
	[TOS_SYS_FB_UNMAP]      = carry_fb_unmap,
	[TOS_SYS_INPUT]         = carry_input,
	[TOS_SYS_CON_READ]      = carry_con_read,
	[TOS_SYS_CON_WRITE]     = carry_con_write
};

/* Returns THE FRAME TO RETURN INTO: the one it was given, or the incoming
*  task's when the call ended this one. syscall_stub does "mov esp, eax" with
*  it. See the block in sys_exit() for why a copy was not good enough. */
struct regs *syscall_handler(struct regs *r)
{
	unsigned int num;
	int result;

	num = r->eax;
	syscall_calls++;

	/* Cleared on the way IN, not on the way out, so that a handler which
	*  never reaches the bottom of this function cannot leave a stale frame
	*  behind for the next system call to switch into. */
	syscall_switch_to = 0;

	if(num >= (unsigned int)SYSCALL_MAX || syscall_table[num] == 0)
	{
		/* Two conventions, one per generation of calls: the legacy ones
		*  answer their own -1, everything from 40 on newlib's errno. */
		r->eax = num >= TOS_SYS_OPEN ? (unsigned int)-TOS_ENOSYS
		                             : (unsigned int)SYS_ENOSYS;
		return r;
	}

	result = syscall_table[num](r);

	/* SYS_EXIT has elected another task by now (or has already written its
	*  own error into eax). Writing the result here would clobber the
	*  incoming task's eax, so the one call that does not return to its
	*  caller is also the one whose result is not delivered. It has two
	*  numbers since v0.8 -- the legacy 0 and TOS_SYS_EXIT -- and both reach
	*  the same handler, so both have to be recognised here. */
	if(num == SYS_EXIT || num == TOS_SYS_EXIT)
		return syscall_switch_to != 0 ? syscall_switch_to : r;

	r->eax = (unsigned int)result;
	return r;
}

uint32_t syscall_count(void)
{
	return syscall_calls;
}

int syscall_fb_owner(void)
{
	return sysfb_owner;
}

/* Installs the gate for vector 0x80. The flags byte is 0xEF where every other
*  vector uses 0x8E, and the two differences are worth reading separately.
*
*  Bits 6-5 are the DPL, and 0xEF sets them to 3. Without that, "int 0x80"
*  from ring 3 raises a general protection fault instead of entering the
*  kernel, because the CPU compares the caller's CPL against the gate's DPL.
*
*  The low nibble makes it a *trap* gate (type 0xF), not an interrupt gate
*  (type 0xE) as every other vector installs. An interrupt gate
*  clears IF on entry, which would break SYS_SLEEP outright: timer_wait()
*  waits for timer_ticks to advance, but the timer IRQ that advances it can
*  never be delivered while interrupts are masked, and ring 3 cannot sti
*  itself. A trap gate leaves IF as the caller had it, so a system call is
*  preemptible.
*
*  The price is a time-of-check/time-of-use window: the pointer validation
*  and the reads that follow it are separate passes, and the timer IRQ can
*  land between them. Two different things could change in that gap, and they
*  are worth keeping apart.
*
*  The mapping itself does not. Everything user_byte_ok() lets through lies
*  below KERNEL_VIRTUAL_BASE -- its range check says so outright, without
*  having to know what anyone mapped -- i.e. in the private three quarters of
*  the caller's own directory, and the only ring 3 code that edits that half
*  is the caller, which is parked inside this system call and not running. A
*  task that preempts us edits its own space. While all tasks shared one
*  directory this was a genuine race; per-task spaces closed it, and that,
*  not the pointer checks by themselves, is where the isolation comes from.
*
*  The address space the *re-checks* are answered in could. user_string_len()
*  asks again at every 4 KiB boundary, and such a question must not be put to
*  a stranger's directory. It is not: schedule() elects a task and loads its
*  CR3 in one step, so the active space always belongs to the current task,
*  and a call resumed after a preemption walks the same directory it walked
*  before. This file depends on that invariant and does not maintain it --
*  tasks.c does.
*
*  Two gaps remain, and neither is closed by paging:
*    - the read is a ring 0 read, and supervisor accesses ignore the U/S bit.
*      PAGE_USER is therefore checked by software, not enforced by the CPU at
*      the moment of the read. Only the kernel could clear that bit mid-call,
*      so today nothing exploits it, but a future vmm_unmap() from another
*      task's context would not be stopped by hardware here.
*    - a task aborted from outside while parked mid-call is simply never
*      re-elected, so its half-finished frame is abandoned rather than
*      resumed against a directory that may since have been torn down. That
*      is a property of the scheduler's policy, not a guarantee this file
*      obtains, and it would have to be re-examined if aborted tasks ever
*      became resumable.
*
*  This is the only descriptor ring 3 is allowed to reach. Every exception
*  and IRQ vector keeps DPL 0, so user code cannot software-trigger a page
*  fault or a timer interrupt and feed the kernel a made-up error code. */
void syscall_install(void)
{
	idt_set_gate(SYSCALL_VECTOR, (unsigned long)syscall_stub, GDT_KERNEL_CODE, 0xEF);
}
