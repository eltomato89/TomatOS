
#include <system.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <asm.h>
#include <mm.h>
#include <vmm.h>
#include <syscall.h>
#include <syswin.h>
#include <exec.h>
#include <ata.h>
#include <fat.h>
#include <fbcon.h>
#include <multiboot.h>
#include <pci.h>
#include <netdev.h>
#include <net.h>
#include <dhcp.h>
#include <dns.h>
#include <tcp.h>
#include <mouse.h>
#include <usb.h>
#include <blockdev.h>
#include <uhci.h>
#include <config.h>
//#include <wmessages.h>

#define NULL 0
#define BCD2BIN(val) (((val) & 0x0F) + ((val) >> 4) * 10)

/* Size of the blocks that "mem -t" uses to probe the heap. */
#define MEM_TEST_SIZE   64
#define MEM_TEST_SMALL  32
#define MEM_TEST_LARGE  128

/* Text mode video memory: the one address in the system whose physical
   location is common knowledge -- and, since the kernel moved into the
   higher half, no longer the address one writes to. It is reached through
   the direct mapping like every other piece of physical memory. */
#define PAGE_VGA_PHYS   0xB8000
#define PAGE_VGA_TEXT   ((uint32_t)P2V(PAGE_VGA_PHYS))

/* Offset inside a page for the test that vmm_get_phys() does not just
   translate the frame but keeps the offset. Deliberately not aligned. */
#define PAGE_TEST_OFFSET 0x123

/* Where "page -t" starts looking for a free virtual address for its
   map/unmap test. The kernel now owns everything from KERNEL_VIRTUAL_BASE
   upwards -- the direct mapping of all usable RAM lives there, and so would
   a recursive directory mapping in the top 4 MiB -- so the probe has to stay
   below 0xC0000000. 2 GiB is far above any physical RAM this kernel will
   see (and above anything start.asm might still have identity mapped low
   down), and still a whole gigabyte clear of the kernel window.
   The address is not used as is -- it is only the starting point of a probe
   with vmm_is_mapped(), see page_find_free_virt(). */
#define PAGE_TEST_VIRT   0x80000000
#define PAGE_TEST_PROBES 1024

/* Pattern written through the freshly created mapping. */
#define PAGE_TEST_PATTERN 0xC0FFEE01

/* --- ring 3 ------------------------------------------------------------- */

/* The one page of memory ring 3 is allowed to read and write. It holds the
   strings the demo prints and nothing else -- see the comment on user_demo()
   for why the strings cannot simply be literals.

   The address is a fixed constant on purpose: a constant compiles into the
   instruction stream as an immediate, whereas a kernel variable holding the
   address would have to be read out of kernel memory, which is exactly what
   ring 3 must not do.

   1 GiB is comfortably below the kernel window at 0xC0000000, comfortably
   above anything a user image would ever be loaded at, and comfortably clear
   of the per task user stacks the task manager parks just under the kernel. */
#define USER_PAGE_VIRT   0x40000000u

/* Slots inside that page, one message each. */
#define USER_MSG_SIZE    0x40
#define USER_MSG_HELLO   (USER_PAGE_VIRT + 0x000)
#define USER_MSG_PID     (USER_PAGE_VIRT + 0x040)
#define USER_MSG_SLEPT   (USER_PAGE_VIRT + 0x080)
#define USER_MSG_BYE     (USER_PAGE_VIRT + 0x0C0)

/* The pieces the isolation tasks print. Both tasks read them from the same
   frame -- that page is shared on purpose, unlike the one they write to. */
#define USER_MSG_ISO_PID   (USER_PAGE_VIRT + 0x140)
#define USER_MSG_ISO_WROTE (USER_PAGE_VIRT + 0x180)
#define USER_MSG_ISO_AND   (USER_PAGE_VIRT + 0x1C0)
#define USER_MSG_ISO_READ  (USER_PAGE_VIRT + 0x200)
#define USER_MSG_ISO_OWN   (USER_PAGE_VIRT + 0x240)
#define USER_MSG_ISO_LOST  (USER_PAGE_VIRT + 0x280)

/* Two tos_timespec of "user -t", past the messages: what clock_gettime()
   fills in, and what nanosleep() reads. In the user page because a call
   takes no pointer into kernel memory, not even from the kernel -- which is
   one of the things the test checks. */
#define USER_TEST_CLOCK    (USER_PAGE_VIRT + 0x300)
#define USER_TEST_REQUEST  (USER_PAGE_VIRT + 0x320)

/* The ring 3 code, as the linker laid it out.
*
*  Every routine that executes with CPL 3 carries USER_TEXT below and is
*  therefore linked into the .usertext section, which linker.ld gives an
*  output section of its own with these two symbols around it, page aligned at
*  both ends. The section is the unit of the whole exercise: user_setup()
*  copies exactly this range into frames of its own and maps only those for
*  ring 3, so no page of kernel .text is ever opened.
*
*  A linker symbol IS the address, hence the array declaration -- see the same
*  trick on kernel_end in pmm.c. */
extern char usertext_start[];
extern char usertext_end[];

/* Puts a function into the ring 3 code section. Applied to every routine that
*  runs at CPL 3, and to nothing else: whatever carries this becomes readable
*  and executable from ring 3, so the section has to stay exactly as large as
*  the set of routines that need it. */
#define USER_TEXT __attribute__((section(".usertext")))

/* Where the copy of that section is mapped.
*
*  The address is in the kernel quarter rather than down next to the string
*  page, and that is not a matter of taste. A ring 3 task runs in an address
*  space of its own from its very first instruction, and vmm_create_space()
*  zeroes the private 768 directory entries of a fresh space -- so a mapping
*  below KERNEL_VIRTUAL_BASE made here, in the shell's space, simply is not
*  there when the task starts, and the task would fault on its entry point
*  before anything could map it. Only the top quarter is copied verbatim into
*  every new space, so that is where code a task must be able to fetch on its
*  first instruction has to live. The kernel half of the directory is shared,
*  which is exactly why one vmm_map() here reaches every task.
*
*  What is opened by this is one page table entry per page of .usertext, and
*  those pages hold ring 3 code and nothing else. The kernel's own text keeps
*  its supervisor-only mapping.
*
*  The last 64 KiB of the address space, which vmm.c keeps out of its device
*  window for exactly this (MMIO_RESERVED_TOP). It was 0xFF800000 once,
*  inside that window, and "clear of everything the kernel maps" stayed true
*  until a full HD framebuffer and the network card's registers grew across
*  it. user_text_map() still verifies the range really is free before it
*  uses it. */
#define USER_TEXT_VIRT   MMIO_RESERVED_TOP

/* Upper bound on the size of .usertext, in pages. Two small routines live
*  there today; the limit exists so a section that unexpectedly grows is
*  reported instead of silently overrunning the frame table below. */
#define USER_TEXT_MAX    4

/* Two call numbers without a handler, for the ENOSYS checks of "user -t".
   1 was the write call before v0.8 retired every number below 40, and a
   retired number is never given out again; SYSCALL_MAX is the first number
   past the end of the table, so it stays unassigned however many calls are
   added. */
#define USER_RETIRED_CALL  1
#define USER_NO_SUCH_CALL  SYSCALL_MAX

#define USER_DEMO_SLEEP  120  /* ms the ring 3 demo sleeps */
#define USER_TEST_SLEEP  50   /* ms "user -t" sleeps       */
#define USER_DEMO_WAIT   800  /* ms the shell waits for the demo to finish */

/* --- address spaces ----------------------------------------------------- */

/* Every ring 3 task now runs in a page directory of its own, of which only
*  the quarter from KERNEL_VIRTUAL_BASE up is shared with the kernel (see the
*  address space block in vmm.h). Everything below that -- the string page,
*  the test page, the task's stack -- is private to one task.
*
*  That has a direct consequence for this file: a vmm_map() done here maps
*  into the SHELL's directory, and a ring 3 task will not see it. Pages a task
*  is meant to have are therefore put into the task's own space with
*  vmm_map_in(), which needs the space, which in turn only exists once the
*  task exists. So every ring 3 routine below begins with a sleep, long enough
*  for the shell to furnish its address space while it waits.
*
*  How the shell learns which space a task got: it watches. vmm_current_space()
*  reads CR3, so calling it inside a timer interrupt that hit a given task
*  yields exactly that task's directory -- the interrupt handler runs before
*  schedule() and therefore still in the interrupted task's address space. See
*  user_space_probe(). No task manager bookkeeping is needed for it, and the
*  identifier printed for a task is the very value vmm_current_space() returned
*  while that task was on the CPU. */

/* ms a fresh ring 3 task waits before touching any of its own pages. Has to
*  outlast the shell's side of the handover, i.e. the waiting below for as
*  many tasks as one command starts -- two of them, so 2 * USER_SPACE_WAIT,
*  plus room for the mapping itself. */
#define USER_MAP_DELAY   500

/* How long, and how finely, the shell waits for a task's space to show up.
*  A task that has been started is normally on the CPU within a tick or two;
*  the limit only exists so a task that never runs cannot hang the shell. */
#define USER_SPACE_WAIT  150
#define USER_SPACE_POLL  10

/* --- isolation test ----------------------------------------------------- */

/* The one virtual address BOTH isolation tasks use. One page above the string
*  page, so still in the private lower three quarters, and mapped in each
*  task's own directory to a frame of its own. Two tasks holding this address
*  with different contents is the property the whole test is about. */
#define USER_ISO_VIRT    0x40001000u

/* Word indices inside that page. The cell is what a task writes and reads
*  back. Role and value are parameters: the shell writes them into each frame
*  through the direct mapping before the task starts, so the two tasks find
*  different numbers at the same address before they have executed a single
*  instruction -- the first thing the test demonstrates. */
#define USER_ISO_CELL    0
#define USER_ISO_ROLE    1
#define USER_ISO_VALUE   2

/* One task writes 111111 and then 111112, the other 222222 and then 222223.
*  Far apart, so a clobbered read-back is obvious in the output. */
#define USER_ISO_VALUE_A 111111u
#define USER_ISO_VALUE_B 222222u

/* Length of one step of the interleaving schedule, see user_iso_task(). */
#define USER_ISO_STEP    100

/* ms the shell waits for both tasks to finish. The later task is done after
*  USER_MAP_DELAY + 5 steps = 1000 ms, counted from its start, and the shell
*  begins this wait at most 300 ms into that. */
#define USER_ISO_WAIT    1200

/* --- programs ----------------------------------------------------------- */

/* Column widths of the tables "ps" prints. printf() has no field widths, so
*  every column is padded by hand -- see mem_print_right() for the numbers and
*  ps_print_left() for the names. A name column of 20 leaves room for the
*  program names /BIN realistically holds and still keeps the whole row
*  inside 80 columns. */
#define PS_NAME_WIDTH    20
#define PS_SIZE_WIDTH    10
#define PS_PID_WIDTH     3

/* --- filesystem --------------------------------------------------------- */

/* --- programs on the disk ------------------------------------------------
*
*  Where a command that is not built in is looked for, and what its file is
*  called: the Makefile copies every user program into /BIN as NAME.ELF, an
*  upper case 8.3 name, and run_path() turns a typed word into that same
*  name -- what the user types is lower case, the path it asks for is upper
*  case with the extension.
*
*  The 8.3 part is a convention, not a constraint. fat.c reads VFAT long
*  names and ignores case in a lookup, so a program copied in under a lower
*  case or a longer name is found by any spelling of either of its names,
*  and run_path() makes a path of a word of any length. */
#define BIN_DIR          "/BIN/"
#define BIN_EXT          ".ELF"

/* The longest path run_path() makes: the longest the system has. A word
*  is far shorter -- prmv() keeps 99 characters of one -- but the buffer is
*  a static (see run_path()), so being generous costs no stack. */
#define BIN_PATH_MAX     TOS_PATH_MAX

/* The longest program name "help" lists as it is: the "8" of 8.3. A file
*  with a longer long name is listed by its 8.3 alias instead, which runs it
*  just as well, so every name fits the columns below. Typing has no such
*  limit. */
#define BIN_LIST_MAX     8

/* Upper bound on the walk over /BIN that "help" does. fat_readdir_name() says when
*  it is done, so this is not how the loop normally ends -- it is the guard
*  that keeps a damaged or looping directory from hanging the shell. */
#define BIN_MAX_ENTRIES  4096

/* The listing "help" prints. A name is at most BIN_LIST_MAX characters once
*  the extension is off, so ten leaves two spaces between columns, and six of
*  those plus the leading tab stay inside eighty columns. */
#define BIN_NAME_WIDTH   10
#define BIN_PER_LINE     6

/* How the shell waits for a program it started.
*
*  RUN_WAIT_MS bounds the SHELL's patience, not the program's life: a program
*  that outlives it keeps running and keeps its output, the shell merely stops
*  waiting and says so. Killing it instead would be the shell deciding that
*  half a minute of work is too much, which is not its call to make; waiting
*  forever would let one bad program on the disk take the machine away, which
*  is worse than a prompt printed into somebody's output. The clock does not
*  run while the program holds the screen -- see run_wait(). */
#define RUN_POLL_MS      10
#define RUN_WAIT_MS      30000

/* Longest autostart line, the program and its arguments. */
#define RUN_AUTOSTART_MAX 128

/* What the shell prints before each command. Given to scan() as well,
*  which prints it again when the screen comes back to the console with a
*  line half typed in the desktop's Terminal (scan_prompt() in kb.c). */
#define SHELL_PROMPT "@TomatOS> "

/* 0 when "nogui" was on the kernel command line -- see kernel.c, which
*  has no header for it. */
extern int boot_gui_wanted(void);

void update_infobar() {
	while(1)
	{
		display_update_statusbar();
		sleep(10);
	}
}

void task() {
	while(1)
	{
		sleep(1000);
	}
}

void taskmanager(char *cmd);
void memory(char *cmd);
void paging(char *cmd);
void usermode(char *cmd);
void help(void);

static void mem_print_right(uint32_t value, int width);
static void mem_show_status(void);
static void mem_selftest(void);
static void mem_check(int ok);

static void page_print_hex(uint32_t value, int digits);
static void page_show_status(void);
static void page_selftest(void);
static void page_fault_demo(void);
static void page_check(int ok);

USER_TEXT static void user_demo(void);
USER_TEXT static void user_iso_task(void);
static int  user_setup(void);
static void user_run(void);
static void user_selftest(void);
static void user_isolation(void);
static void user_check(int ok);

static void ps_print_left(const char *text, int width);

static int  fs_drives_found(void);
static void fs_explain_unmounted(void);

static int  run_name_char(char c);
static char run_upper(char c);
static const char *run_path(const char *word);
static const char *run_arguments(char *cmd);
static void run_wait(int pid, const char *name);
static void run_not_found(const char *word, const char *path);
static void run_program(const char *word, char *cmd);
static void run_autostart(const char *line);
static void help_programs(void);


static unsigned long net_irq_save(void);
static void net_irq_restore(unsigned long flags);
static void shell_command_starts(void);


/* Self-test counters, maintained by mem_check(). */
static int mem_tests_run = 0;
static int mem_tests_ok = 0;

/* The same for page_check(). */
static int page_tests_run = 0;
static int page_tests_ok = 0;

/* And for user_check(). */
static int user_tests_run = 0;
static int user_tests_ok = 0;

const char *tomatos_version(void)
{
	return TOMATOS_VERSION;
}

const char *tomatos_build(void)
{
	return TOMATOS_BUILD;
}

void main()
{
	char cmd[256];
	char word[100];

	/* TOMATOS_VERSION and TOMATOS_BUILD come from the Makefile. The build
	*  stamp is the date of the commit being built rather than today's date,
	*  which is what keeps two builds of the same source byte-identical --
	*  and it is also the more useful of the two answers, since it says what
	*  is in the image rather than when somebody happened to compile it. The
	*  defaults below only apply to a build from outside a git checkout. */
	printf("eltomato's TomatOS %s [Build %s]\n",
	       TOMATOS_VERSION, TOMATOS_BUILD);
	printf("(c) Copyright 2006-2026 Jens Köhler\n\n");

	taskmgr_task_start(taskmgr_add_task( update_infobar, "Statusbar Update Task", TASK_PRIORITY_HIGH ));
	//taskmgr_task_start(taskmgr_add_task( task, "Test Task", TASK_PRIORITY_LOW ));

	/* Straight into the desktop when there is a screen for it. Returns as
	   soon as the desktop has the screen, and the prompt below is then the
	   one its Terminal shows. */
	scan_prompt(SHELL_PROMPT);
	run_autostart(config_autostart());

	do{
		printf("\n%s", SHELL_PROMPT);

		scan(cmd);
		shell_command_starts();

		/* prmv() returns a pointer to a static buffer -- the first word is
		   therefore saved away before prmv() is called again anywhere else
		   (e.g. in taskmanager()). */
		strcpy(word, prmv(0, cmd));

		/* strcmp() now returns 0 on equality (the usual C semantics). */
		if(strcmp(word, "taskmgr") == 0) taskmanager(cmd);
		else if(strcmp(word, "mem") == 0) memory(cmd);
		else if(strcmp(word, "page") == 0) paging(cmd);
		else if(strcmp(word, "user") == 0) usermode(cmd);
		else if(strcmp(word, "reboot") == 0) reboot();
		else if(strcmp(word, "help") == 0) help();
		else if(strcmp(word, "start") == 0) taskmgr_task_start(taskmgr_add_task( task, "Test Task", TASK_PRIORITY_LOW ));
		else if(strcmp(word, "exit") == 0) ; /* handled by the loop condition */
		/* Only an empty input silently brings up a new prompt. Everything
		   else is not necessarily a mistake: a word this list does not know
		   may be the name of a program on the disk, and run_program() is
		   what looks. "Unknown command" is what it says when there is no
		   such program either. */
		else if(word[0] != EOS) run_program(word, cmd);

	} while(strcmp(cmd, "exit") != 0);

	//taskmgr_killall();

	cls();
	printf("It is now safe to turn off your computer!");

	/* main() runs as a task and must not return. */
	for(;;);
}

void taskmanager(char *cmd)
{
	if(prmc(cmd)==0)
	{
		printf("Syntax: taskmgr [-l] [-k pid] [-s pid] [-r pid]\n");
		printf("\t-l        List tasks\n");
		printf("\t-k PID    Kill task\n");
		printf("\t-s PID    Suspend task\n");
		printf("\t-r PID    Resume task\n");
	}

	/* strcmp() returns 0 on equality -- the return value must therefore no
	   longer be used directly as a truth value. */
	if(strcmp(prmv(1, cmd), "-l") == 0) //List tasks
	{
		taskmgr_list_tasks();
	}

	if(strcmp(prmv(1, cmd), "-k") == 0) //Kill PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_kill(atoi(prmv(2, cmd)), 0, "Canceled by user");
		}
	}

	if(strcmp(prmv(1, cmd), "-s") == 0) //Suspend PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_suspend(atoi(prmv(2, cmd)));
		}
	}
	if(strcmp(prmv(1, cmd), "-r") == 0) //Resume PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_start(atoi(prmv(2, cmd)));
		}
	}

}

/* --- mem ---------------------------------------------------------------- */

/* Prints value right-aligned in a field of the given width. printf() knows no
   field widths like %5i, so we count the digits ourselves and put the missing
   spaces in front. */
static void mem_print_right(uint32_t value, int width)
{
	uint32_t rest;
	int digits;

	digits = 1;
	rest = value;
	while(rest >= 10)
	{
		rest = rest / 10;
		digits++;
	}

	while(digits < width)
	{
		putch(' ');
		digits++;
	}

	printf("%u", (int)value);
}

/* One row of the table: label, MiB, KiB and frame count.
   Everything is computed from the frame count so that the three rows
   match up: 1 frame = 4 KiB, 256 frames = 1 MiB. */
static void mem_print_frames(char *label, uint32_t frames)
{
	printf("%s", label);
	mem_print_right(frames / 256, 6);
	mem_print_right(frames * (PMM_FRAME_SIZE / 1024), 11);
	mem_print_right(frames, 12);
	printf("\n");
}

static void mem_show_status(void)
{
	uint32_t used;
	uint32_t heapused;
	uint32_t heaptotal;

	used = pmm_used_frames();
	heapused = heap_used();
	heaptotal = heap_total();

	printf("Memory usage:\n");
	printf("                     MiB        KiB       Frames\n");
	mem_print_frames("  Physical total: ", pmm_total_frames());
	mem_print_frames("  Physical used:  ", used);
	mem_print_frames("  Physical free:  ", pmm_free_frames_count());
	printf("  Frame size %u bytes, memory map %u KiB usable\n",
	       (int)PMM_FRAME_SIZE, (int)(pmm_total_bytes() / 1024));

	printf("  Heap used:    ");
	mem_print_right(heapused, 8);
	printf(" bytes (");
	mem_print_right(heapused / 1024, 6);
	printf(" KiB)\n");

	printf("  Heap total:   ");
	mem_print_right(heaptotal, 8);
	printf(" bytes (");
	mem_print_right(heaptotal / 1024, 6);
	printf(" KiB)\n");
}

/* Records the result of a check and writes the marker to the start of the
   line. The rest of the line is printed by the caller. */
static void mem_check(int ok)
{
	mem_tests_run++;

	if(ok)
	{
		mem_tests_ok++;
		printf("  [  OK  ] ");
	} else {
		printf("  [FAILED] ");
	}
}

/* Pattern that is written into the test blocks. Deliberately depends on the
   position so that a moved or overwritten block stands out. */
static unsigned char mem_pattern(int i)
{
	return (unsigned char)((i * 7 + 3) & 0xFF);
}

static void mem_selftest(void)
{
	unsigned char *a;
	unsigned char *b;
	unsigned char *c;
	unsigned char *r;
	unsigned char *r2;
	uint32_t base;
	uint32_t used_before;
	uint32_t used_after;
	int i;
	int good;
	int good2;

	mem_tests_run = 0;
	mem_tests_ok = 0;
	base = heap_used();

	printf("Heap self-test:\n");
	printf("  Start: %u bytes used, %u bytes requested\n",
	       (int)base, (int)heap_total());

	/* 1. malloc() returns memory that can be written to and read back
	      again. */
	a = (unsigned char *)malloc(MEM_TEST_SIZE);
	good = 0;
	if(a != 0)
	{
		for(i = 0; i < MEM_TEST_SIZE; i++)
		{
			a[i] = mem_pattern(i);
		}
		for(i = 0; i < MEM_TEST_SIZE; i++)
		{
			if(a[i] == mem_pattern(i)) good++;
		}
	}
	mem_check(a != 0 && good == MEM_TEST_SIZE);
	printf("malloc(%i) = 0x%X, pattern %i/%i bytes\n",
	       MEM_TEST_SIZE, (int)a, good, MEM_TEST_SIZE);

	/* 2. A second allocation must neither overlap nor damage the first --
	      b is therefore filled completely and a is checked afterwards. */
	b = (unsigned char *)malloc(MEM_TEST_SIZE);
	good2 = 0;
	if(a != 0 && b != 0)
	{
		memset(b, (char)0xAA, MEM_TEST_SIZE);
		for(i = 0; i < MEM_TEST_SIZE; i++)
		{
			if(a[i] == mem_pattern(i)) good2++;
		}
	}
	mem_check(a != 0 && b != 0 && good2 == MEM_TEST_SIZE &&
	          (a + MEM_TEST_SIZE <= b || b + MEM_TEST_SIZE <= a));
	printf("0x%X and 0x%X separate, %i/%i bytes untouched\n",
	       (int)a, (int)b, good2, MEM_TEST_SIZE);

	/* 3. After free() the same size must come out of the freed space
	      again, so the heap does not grow without end. */
	used_before = heap_used();
	free(a);
	free(b);
	a = (unsigned char *)malloc(MEM_TEST_SIZE);
	b = (unsigned char *)malloc(MEM_TEST_SIZE);
	used_after = heap_used();
	mem_check(a != 0 && b != 0 && used_after == used_before);
	printf("free + malloc: used %u -> %u bytes\n",
	       (int)used_before, (int)used_after);
	free(a);
	free(b);

	/* 4. calloc() must return zeroed memory. */
	c = (unsigned char *)calloc(16, 4);
	good = 0;
	if(c != 0)
	{
		for(i = 0; i < MEM_TEST_SIZE; i++)
		{
			if(c[i] == 0) good++;
		}
	}
	mem_check(c != 0 && good == MEM_TEST_SIZE);
	printf("calloc(16,4) = 0x%X, %i/%i bytes zeroed\n",
	       (int)c, good, MEM_TEST_SIZE);
	free(c);

	/* 5. realloc() must carry the previous contents over. */
	r = (unsigned char *)malloc(MEM_TEST_SMALL);
	if(r != 0)
	{
		for(i = 0; i < MEM_TEST_SMALL; i++)
		{
			r[i] = mem_pattern(i);
		}
	}
	r2 = (unsigned char *)realloc(r, MEM_TEST_LARGE);
	good = 0;
	if(r2 != 0)
	{
		for(i = 0; i < MEM_TEST_SMALL; i++)
		{
			if(r2[i] == mem_pattern(i)) good++;
		}
	}
	mem_check(r != 0 && r2 != 0 && good == MEM_TEST_SMALL);
	printf("realloc(%i -> %i) = 0x%X, %i/%i bytes kept\n",
	       MEM_TEST_SMALL, MEM_TEST_LARGE, (int)r2, good, MEM_TEST_SMALL);
	if(r2 != 0)
	{
		free(r2);
	} else {
		free(r);
	}

	/* 6. free(0) is allowed and must not crash. If we get back out of it,
	      the check has passed. */
	free(NULL);
	mem_check(1);
	printf("free(0) survived\n");

	/* 7. Everything requested has been given back -- the heap must be back
	      at its starting value. */
	used_after = heap_used();
	mem_check(used_after == base);
	printf("Heap back at %u bytes (start %u bytes)\n",
	       (int)used_after, (int)base);

	printf("  Result: %i of %i checks passed\n",
	       mem_tests_ok, mem_tests_run);
}

void memory(char *cmd)
{
	char opt[100];

	if(prmc(cmd) == 0)
	{
		mem_show_status();
		return;
	}

	strcpy(opt, prmv(1, cmd));

	if(strcmp(opt, "-t") == 0)
	{
		mem_selftest();
	} else {
		printf("Syntax: mem [-t]\n");
		printf("\t          Show memory usage\n");
		printf("\t-t        Run the heap self-test\n");
	}
}

/* --- page --------------------------------------------------------------- */

/* Prints value as a zero padded hex number with a fixed number of digits.
   printf("%X") writes as many digits as the value needs, which would make
   the address columns dance around -- so the digits are put out by hand,
   the same idea as mem_print_right() for decimal numbers. */
static void page_print_hex(uint32_t value, int digits)
{
	char *hexdigit = "0123456789ABCDEF";
	int i;

	printf("0x");
	for(i = digits - 1; i >= 0; i--)
	{
		putch((unsigned char)hexdigit[(value >> (i * 4)) & 0xF]);
	}
}

/* One row of the translation table: label, virtual address, physical
   address behind it and whether the page is mapped at all. The label
   carries its own padding so the columns line up.
   In the higher half layout the two columns differ by KERNEL_VIRTUAL_BASE,
   which is the whole point of printing them side by side: kernel code shows
   up as 0xC01xxxxx -> 0x001xxxxx. */
static void page_print_translation(char *label, uint32_t virt)
{
	printf("%s", label);
	page_print_hex(virt, 8);
	printf(" -> ");

	if(vmm_is_mapped(virt))
	{
		page_print_hex(vmm_get_phys(virt), 8);
		printf("  mapped\n");
	} else {
		/* Same width as an address, so the last column stays put. */
		printf("----------  unmapped\n");
	}
}

static void page_show_status(void)
{
	uint32_t pages;
	unsigned char *block;

	printf("Paging state:\n");

	if(!vmm_enabled())
	{
		printf("  Paging is not enabled.\n");
		return;
	}

	pages = vmm_mapped_pages();

	printf("  Status:          enabled\n");
	printf("  Page directory:  ");
	page_print_hex(vmm_directory_phys(), 8);
	printf("  (CR3)\n");

	printf("  Page tables:  ");
	mem_print_right(vmm_table_count(), 5);
	printf("   Mapped pages: ");
	mem_print_right(pages, 7);
	printf(" (");
	mem_print_right(pages / (1024 * 1024 / PAGE_SIZE), 5);
	printf(" MiB)\n");

	/* A few translations that make the higher half split tangible: all of
	   them drop by KERNEL_VIRTUAL_BASE, page zero has no physical address at
	   all. The heap block is only borrowed for the duration of the
	   printout. */
	block = (unsigned char *)malloc(MEM_TEST_SIZE);

	printf("  Translations (virtual -> physical, offset ");
	page_print_hex((uint32_t)KERNEL_VIRTUAL_BASE, 8);
	printf("):\n");
	page_print_translation("    Kernel code  ", (uint32_t)main);
	page_print_translation("    VGA text     ", PAGE_VGA_TEXT);
	if(block != 0)
	{
		page_print_translation("    Heap block   ", (uint32_t)block);
	}
	page_print_translation("    Page zero    ", (uint32_t)0);

	free(block);
}

/* Records the result of a check and writes the marker to the start of the
   line. The rest of the line is printed by the caller. Both markers are
   eight characters wide, so the text behind them lines up. */
static void page_check(int ok)
{
	page_tests_run++;

	if(ok)
	{
		page_tests_ok++;
		printf("  [  OK  ] ");
	} else {
		printf("  [FAILED] ");
	}
}

/* Direct mapping for one address: the physical address must be exactly
   KERNEL_VIRTUAL_BASE below the virtual one. This replaces the old identity
   check -- with the kernel in the higher half the relation is no longer
   "equal" but "constant offset", and V2P() is what states it. Only valid for
   addresses inside the direct mapping window, i.e. at or above
   KERNEL_VIRTUAL_BASE. */
static void page_check_offset(char *label, uint32_t virt)
{
	uint32_t phys;
	uint32_t want;

	phys = vmm_get_phys(virt);
	want = (uint32_t)V2P(virt);
	page_check(virt >= KERNEL_VIRTUAL_BASE && phys == want);
	printf("%s", label);
	page_print_hex(virt, 8);
	printf(" -> ");
	page_print_hex(phys, 8);
	printf(" = V2P\n");
}

/* First virtual address from PAGE_TEST_VIRT upwards whose page is not
   mapped. Asking the vmm itself is the only way to be sure the address
   collides with nothing in use. Returns 0 if everything probed is taken. */
static uint32_t page_find_free_virt(void)
{
	uint32_t virt;
	int i;

	virt = (uint32_t)PAGE_TEST_VIRT;
	for(i = 0; i < PAGE_TEST_PROBES; i++)
	{
		if(!vmm_is_mapped(virt)) return virt;
		virt += PAGE_SIZE;
	}

	return 0;
}

static void page_selftest(void)
{
	unsigned char *block;
	uint32_t frame_phys;
	volatile uint32_t *window;
	volatile uint32_t *direct;
	uint32_t virt;
	uint32_t base;
	uint32_t base_phys;
	uint32_t off_phys;
	uint32_t heap_addr;
	uint32_t seen;
	int mapped;
	int ok;

	page_tests_run = 0;
	page_tests_ok = 0;

	printf("Paging self-test:\n");

	if(!vmm_enabled())
	{
		printf("  Paging is not enabled -- nothing to test.\n");
		return;
	}

	printf("  Directory ");
	page_print_hex(vmm_directory_phys(), 8);
	printf(", %u tables, %u pages mapped\n",
	       (int)vmm_table_count(), (int)vmm_mapped_pages());

	/* 1.-3. The direct mapping must hold everywhere, not just where the
	         kernel happens to live -- code, heap and the VGA buffer sit in
	         three different regions, and all three have to come out exactly
	         KERNEL_VIRTUAL_BASE lower. */
	block = (unsigned char *)malloc(MEM_TEST_SIZE);
	heap_addr = (uint32_t)block;

	page_check_offset("Kernel   ", (uint32_t)main);
	page_check_offset("VGA text ", PAGE_VGA_TEXT);
	page_check_offset("Heap     ", heap_addr);

	/* 4. A translation must keep the offset within the page. An address in
	      the middle of a page therefore has to come out that much behind
	      the physical address of the page start. */
	base = (uint32_t)main & ~((uint32_t)PAGE_SIZE - 1);
	base_phys = vmm_get_phys(base);
	off_phys = vmm_get_phys(base + PAGE_TEST_OFFSET);
	page_check(base_phys != 0 && off_phys == base_phys + PAGE_TEST_OFFSET);
	printf("Offset: page ");
	page_print_hex(base, 8);
	printf(" + 0x123 -> ");
	page_print_hex(off_phys, 8);
	printf("\n");

	/* 5. Page zero stays unmapped, so a null pointer faults instead of
	      quietly reading the interrupt vector table. Checked by asking the
	      vmm -- dereferencing null here would kill the shell task. */
	page_check(!vmm_is_mapped(0) && vmm_get_phys(0) == 0);
	printf("Page zero: is_mapped(0) = %i, get_phys(0) = %i (null trap)\n",
	       vmm_is_mapped(0), (int)vmm_get_phys(0));

	/* 6. Whatever the heap hands out has to lie in mapped memory --
	      otherwise malloc() would be handing out page faults. */
	page_check(block != 0 && vmm_is_mapped(heap_addr));
	printf("Heap block ");
	page_print_hex(heap_addr, 8);
	printf(" lies in mapped memory\n");
	free(block);

	/* 7. Map a fresh frame at a virtual address that is provably free,
	      write to it and read it back. This is the one check that exercises
	      vmm_map() rather than just inspecting what vmm_init() built.
	      pmm_alloc_frame() returns a PHYSICAL address -- it goes into
	      vmm_map() as is, and is never dereferenced without P2V(). The
	      virtual address comes from below the kernel window, see
	      PAGE_TEST_VIRT, so the new mapping is one the direct mapping does
	      not already provide. */
	frame_phys = (uint32_t)pmm_alloc_frame();
	virt = page_find_free_virt();
	mapped = 0;
	ok = 0;

	if(frame_phys != 0 && virt != 0 &&
	   vmm_map(virt, frame_phys, PAGE_PRESENT | PAGE_WRITE) == 0)
	{
		mapped = 1;
		window = (volatile uint32_t *)virt;
		window[0] = (uint32_t)PAGE_TEST_PATTERN;
		window[1] = ~(uint32_t)PAGE_TEST_PATTERN;
		window[PAGE_SIZE / 4 - 1] = (uint32_t)PAGE_TEST_PATTERN;

		ok = (window[0] == (uint32_t)PAGE_TEST_PATTERN &&
		      window[1] == ~(uint32_t)PAGE_TEST_PATTERN &&
		      window[PAGE_SIZE / 4 - 1] == (uint32_t)PAGE_TEST_PATTERN &&
		      vmm_get_phys(virt) == frame_phys &&
		      vmm_is_mapped(virt));
	}
	page_check(ok);
	printf("Mapped ");
	page_print_hex(virt, 8);
	printf(" -> ");
	page_print_hex(frame_phys, 8);
	printf(", pattern read back\n");

	/* 8. The new mapping must point at the very same physical page. The
	      second way to that page is the direct mapping, so P2V() of the
	      frame has to show the pattern too -- written through a virtual
	      address below the kernel, read back through one above it. */
	ok = 0;
	seen = 0;
	if(mapped && vmm_is_mapped((uint32_t)P2V(frame_phys)))
	{
		direct = (volatile uint32_t *)P2V(frame_phys);
		seen = direct[0];
		ok = (seen == (uint32_t)PAGE_TEST_PATTERN);
	}
	page_check(ok);
	printf("Frame ");
	page_print_hex(frame_phys, 8);
	printf(" via P2V reads ");
	page_print_hex(seen, 8);
	printf("\n");

	/* 9. After vmm_unmap() the address must be gone for good. */
	if(mapped) vmm_unmap(virt);
	page_check(mapped && !vmm_is_mapped(virt) && vmm_get_phys(virt) == 0);
	printf("Unmapped ");
	page_print_hex(virt, 8);
	printf(": is_mapped = %i\n", vmm_is_mapped(virt));

	pmm_free_frame((void *)frame_phys);

	printf("  Result: %i of %i checks passed\n",
	       page_tests_ok, page_tests_run);
}

/* Deliberate null pointer write, only reachable via "page -f". The pointer
   itself is volatile so the compiler has to load it and cannot fold the
   access into an undefined-behaviour trap of its own making. */
static uint32_t * volatile page_fault_target = 0;

static void page_fault_demo(void)
{
	printf("Writing to the null pointer on purpose.\n");
	printf("The page fault handler takes over from here -- this task dies.\n");

	*page_fault_target = (uint32_t)PAGE_TEST_PATTERN;

	/* Not reached while page zero stays unmapped. */
	printf("No fault happened -- page zero appears to be mapped!\n");
}

void paging(char *cmd)
{
	char opt[100];

	if(prmc(cmd) == 0)
	{
		page_show_status();
		return;
	}

	strcpy(opt, prmv(1, cmd));

	if(strcmp(opt, "-t") == 0)
	{
		page_selftest();
	}
	else if(strcmp(opt, "-f") == 0)
	{
		page_fault_demo();
	} else {
		printf("Syntax: page [-t] [-f]\n");
		printf("\t          Show the paging state\n");
		printf("\t-t        Run the paging self-test\n");
		printf("\t-f        Fault on the null pointer on purpose,\n");
		printf("\t          which kills the current task\n");
	}
}

/* --- user --------------------------------------------------------------- */

/* The ring 3 side of the system call interface, in the spirit of a minimal
   libc: one wrapper per call, and underneath them the functions that
   actually issue the int.

   The convention is abi/tomatos/abi.h's -- call number in eax, arguments in
   ebx, ecx and edx (esi and edi are not needed here), result in eax, and a
   negative result is -TOS_Exxx. That is what the "=a" output and the
   "a"/"b"/"c"/"d" inputs express.

   Two constraints deserve a word:

     "b"      GCC will not hand out ebx as an operand when it compiles
              position independent code, because there ebx is reserved for the
              GOT pointer. This build passes -fno-pic -fno-pie (a kernel
              linked to a fixed address must not be PIC), so ebx is an
              ordinary register here and the constraint is safe. Should that
              flag ever disappear, these wrappers have to save and restore ebx
              around the int themselves.

     "memory" The kernel may read (write) or write (clock_gettime) memory on
              our behalf during the call, so nothing may be kept in a register
              across it -- and a structure built on the stack for the call is
              really there when the int is executed.

   always_inline is not decoration either. user_demo() below executes with
   CPL 3, and the only code it may execute is the copy of the .usertext
   section that user_setup() maps for it. A real call to an out-of-line
   sys_call1() would leave that copy -- and, worse, would be a call to an
   absolute address that no longer says anything after the copy. Inlining
   keeps every ring 3 routine self contained. The same rule keeps out
   anything the compiler might turn into a call of its own: no 64-bit
   division (libgcc), and no loop it could recognise as strlen(). */
#define USER_INLINE static __inline__ __attribute__((always_inline))

USER_INLINE int sys_call0(int nr)
{
	int ret;
	__asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(nr) : "memory");
	return ret;
}

USER_INLINE int sys_call1(int nr, int arg)
{
	int ret;
	__asm__ __volatile__("int $0x80" : "=a"(ret) : "a"(nr), "b"(arg) : "memory");
	return ret;
}

USER_INLINE int sys_call2(int nr, int a1, int a2)
{
	int ret;
	__asm__ __volatile__("int $0x80" : "=a"(ret)
	                     : "a"(nr), "b"(a1), "c"(a2) : "memory");
	return ret;
}

USER_INLINE int sys_call3(int nr, int a1, int a2, int a3)
{
	int ret;
	__asm__ __volatile__("int $0x80" : "=a"(ret)
	                     : "a"(nr), "b"(a1), "c"(a2), "d"(a3) : "memory");
	return ret;
}

USER_INLINE void u_exit(int status)  { sys_call1(TOS_SYS_EXIT, status); }
USER_INLINE int  u_getpid(void)      { return sys_call0(TOS_SYS_GETPID); }

/* A string from the user page, on the console descriptor. A ring 3 task the
   loader did not start is given one on its first descriptor call (proc.c,
   proc_self()), so 1 is the console here as it is for any program. The
   length is counted through a volatile pointer, which keeps the compiler
   from turning the loop into a call of strlen() -- see USER_INLINE. */
USER_INLINE int u_write(char *text)
{
	const volatile char *at;
	int len;

	at = (const volatile char *)text;
	for(len = 0; at[len] != EOS; len++)
		;
	return sys_call3(TOS_SYS_WRITE, 1, (int)text, len);
}

/* One character, from the stack, which is the task's own. */
USER_INLINE int u_putch(int c)
{
	char ch;

	ch = (char)c;
	return sys_call3(TOS_SYS_WRITE, 1, (int)&ch, 1);
}

/* nanosleep(), with the request on the stack: the stack is the one page a
   task is certain to have from its first instruction on, so this is safe to
   call before the shell has mapped anything else into its space. */
USER_INLINE int u_sleep(int ms)
{
	tos_timespec req;

	req.sec      = ms / 1000;
	req.nsec     = (ms % 1000) * 1000000;
	req.reserved = 0;
	return sys_call2(TOS_SYS_NANOSLEEP, (int)&req, 0);
}

/* Milliseconds since boot, from the monotonic clock. Only the low 32 bits
   of the seconds are used, so the arithmetic stays 32-bit and inline; that
   wraps after 49 days, the same as the counter it replaces. */
USER_INLINE int u_uptime(void)
{
	tos_timespec ts;

	if(sys_call2(TOS_SYS_CLOCK_GETTIME, TOS_CLOCK_MONOTONIC, (int)&ts) != 0)
		return 0;
	return (int)((uint32_t)ts.sec * 1000u + (uint32_t)ts.nsec / 1000000u);
}

/* Decimal output for ring 3. printf() is a kernel function and out of reach,
   so the digits are produced on the stack and pushed out one u_putch() at a
   time. The buffer is an automatic array that is never initialised from a
   literal, so it costs nothing in .rodata. */
USER_INLINE void u_putuint(unsigned int value)
{
	char digits[12];
	int i;

	i = 0;
	do
	{
		digits[i] = (char)('0' + (value % 10u));
		value = value / 10u;
		i++;
	} while(value != 0 && i < 11);

	while(i > 0)
	{
		i--;
		u_putch((int)digits[i]);
	}
}

/* The demo, and one of the two routines in this file that run with CPL 3.
*
*  It may touch exactly three things: its own stack, which the task manager
*  maps one page of for every ring 3 task, the page at USER_PAGE_VIRT, and the
*  copy of .usertext it is executing out of. Every other page in the system is
*  mapped without PAGE_USER and faults on the first access from here.
*
*  It executes out of that copy, not out of the kernel image, so it has to be
*  position independent: no absolute reference may leave the section. Calls
*  between routines in .usertext are relative and therefore fine -- the whole
*  section is copied as one block -- but a call to anything outside it, or a
*  pointer to a kernel object taken here, would be an address that means
*  nothing at the copy's location. See the note on USER_INLINE above; that is
*  what always_inline on the system call wrappers is for.
*
*  That rules out more than the obvious. printf() and putch() are kernel
*  functions and unreachable. So is every kernel global. And so -- this is the
*  part that is easy to miss -- is every string literal: a literal lives in
*  .rodata, which after vmm_init() sits somewhere around 0xC01xxxxx with no
*  PAGE_USER bit. Merely computing its address would be fine, but the moment
*  such a pointer went to write() the kernel would refuse it with EFAULT (it
*  rejects everything at or above KERNEL_VIRTUAL_BASE), and reading the
*  bytes here in ring 3 would fault outright.
*
*  So the strings this routine prints are not in this routine. user_setup()
*  copies them into the user page before ring 3 is ever entered, and the code
*  below names them by their fixed virtual address. USER_MSG_HELLO and its
*  siblings are compile time constants, so they end up as immediate operands
*  inside the instruction stream -- no load from kernel memory, no relocation
*  into it. The one thing ring 3 is allowed to know about the address space is
*  a number.
*
*  The other rule is that this function must not return: a freshly built user
*  stack has no return address on it. exit() is the way out.
*
*  Since tasks got address spaces of their own, the string page is no longer
*  there when this task starts: it is mapped in the shell's directory, and
*  this task has its own. The shell puts it into this task's space while the
*  sleep below runs -- nanosleep() needs no memory beyond the stack, so it is
*  the one call that is safe to make before that has happened. */
USER_TEXT static void user_demo(void)
{
	int pid;
	int before;
	int after;

	u_sleep(USER_MAP_DELAY);

	u_write((char *)USER_MSG_HELLO);

	pid = u_getpid();
	u_write((char *)USER_MSG_PID);
	u_putuint((unsigned int)pid);
	u_putch('\n');

	before = u_uptime();
	u_sleep(USER_DEMO_SLEEP);
	after = u_uptime();

	u_write((char *)USER_MSG_SLEPT);
	u_putuint((unsigned int)(after - before));
	u_write((char *)USER_MSG_BYE);

	u_exit(0);

	/* Not reached. If exit() ever did come back, spinning here is still
	   better than returning into nothing. */
	for(;;);
}

/* The ring 3 half of the isolation test. Both tasks run THIS function -- what
*  makes them behave differently is not their code but what they find at
*  USER_ISO_VIRT, and that is the point: the same instructions, reading the
*  same address, get different numbers, because the two tasks look at
*  different frames.
*
*  The schedule is built so that the writes of the two tasks fall between each
*  other's write and read-back. With one step of USER_ISO_STEP ms, and the
*  second task starting one step late:
*
*      t = 0    task A writes A
*      t = 1    task B writes B
*      t = 2    task A reads back -- and writes A + 1
*      t = 3    task B reads back -- and writes B + 1
*      t = 4    task A reads back
*      t = 5    task B reads back
*
*  On one shared page every single one of those four read-backs would return
*  the value the *other* task wrote in the meantime: A would read B at t = 2,
*  B would read A + 1 at t = 3, and so on. There is no ordering of two tasks
*  sharing one page in which all four read-backs still return their own value,
*  so the test cannot pass by luck of scheduling -- it can only pass if the
*  two writes went to two different frames.
*
*  Sleeping is what buys that ordering: nanosleep() waits for wall clock time,
*  not for a time slice, so "the other task has written by now" is true even
*  if the scheduler runs the two tasks in a lopsided way.
*
*  Everything else follows the rules user_demo() lays out: strings come out of
*  the string page, the routine never returns, and it must not touch a page
*  before the shell has mapped it -- hence the sleep at the top. */
USER_TEXT static void user_iso_task(void)
{
	volatile uint32_t *page;
	unsigned int role;
	unsigned int value;
	unsigned int first;
	unsigned int second;
	int ok;

	u_sleep(USER_MAP_DELAY);

	page = (volatile uint32_t *)USER_ISO_VIRT;
	role = page[USER_ISO_ROLE];
	value = page[USER_ISO_VALUE];

	/* The second task starts one step later than the first, so that the two
	   writes end up between each other's write and read-back. */
	if(role != 0) u_sleep(USER_ISO_STEP);

	page[USER_ISO_CELL] = value;
	u_sleep(2 * USER_ISO_STEP);
	first = page[USER_ISO_CELL];

	page[USER_ISO_CELL] = value + 1;
	u_sleep(2 * USER_ISO_STEP);
	second = page[USER_ISO_CELL];

	ok = (first == value && second == value + 1);

	u_write((char *)USER_MSG_ISO_PID);
	u_putuint((unsigned int)u_getpid());
	u_write((char *)USER_MSG_ISO_WROTE);
	u_putuint(value);
	u_write((char *)USER_MSG_ISO_AND);
	u_putuint(value + 1);
	u_write((char *)USER_MSG_ISO_READ);
	u_putuint(first);
	u_write((char *)USER_MSG_ISO_AND);
	u_putuint(second);

	if(ok)
	{
		u_write((char *)USER_MSG_ISO_OWN);
	} else {
		u_write((char *)USER_MSG_ISO_LOST);
	}

	/* The status is what the task manager records for the slot, so the
	   verdict survives the task -- "taskmgr -l" shows it. */
	u_exit(ok ? 0 : 1);

	for(;;);
}

/* Physical frame behind the user page, and whether the setup has run. */
static uint32_t user_page_frame = 0;
static int user_page_ready = 0;

/* Copies one message into its slot in the user page. Bounded, so a message
   that outgrows its slot is cut short instead of running into the next one. */
static void user_store(uint32_t at, char *text)
{
	char *dest;
	int i;

	dest = (char *)at;
	for(i = 0; i < USER_MSG_SIZE - 1 && text[i] != EOS; i++)
	{
		dest[i] = text[i];
	}
	dest[i] = EOS;
}

/* The frames the ring 3 code was copied into, and how many are in use. Kept
*  so that a setup which fails half way can hand back what it already took. */
static uint32_t user_text_frames[USER_TEXT_MAX];
static int user_text_pages = 0;

/* Undoes a partial user_text_map(): drops the mappings made so far and gives
*  the frames behind them back to the pmm. */
static void user_text_unmap(void)
{
	int i;

	for(i = 0; i < user_text_pages; i++)
	{
		vmm_unmap((uint32_t)USER_TEXT_VIRT + (uint32_t)i * PAGE_SIZE);
		pmm_free_frame((void *)user_text_frames[i]);
		user_text_frames[i] = 0;
	}

	user_text_pages = 0;
}

/* Puts the ring 3 code where ring 3 may fetch it, once.
*
*  What this does NOT do any more is re-map kernel text with PAGE_USER. That
*  used to be how ring 3 reached user_demo(), and it was the coarse move in
*  the whole exercise: a page is the smallest thing paging can talk about, so
*  whatever else the linker had put next to user_demo() -- kernel code, all of
*  it -- became readable from ring 3 along with it.
*
*  So the ring 3 routines are linked into .usertext instead, that range is
*  copied into frames of its own through the direct mapping, and only the copy
*  is mapped for ring 3. The pages that carry it then hold ring 3 code and
*  nothing else, and not one page of kernel .text is user accessible.
*
*  The flags are PAGE_PRESENT | PAGE_USER, deliberately without PAGE_WRITE:
*  read and execute, no write. Ring 3 cannot patch its own code, and neither
*  can the kernel through this address -- the writable view is the direct
*  mapping used for the copy, which no ring 3 task can reach.
*
*  Since the code is fetched from the copy, the routines run at an address
*  they were not linked for. That is what the position independence rule in
*  the comment on user_demo() is about, and what makes user_text_entry()
*  necessary below. */
static int user_text_map(void)
{
	uint32_t bytes;
	uint32_t virt;
	uint32_t frame;
	int pages;
	int i;

	/* Page aligned at both ends by the linker script, so the division is
	*  exact and the copy below never touches a neighbouring section. */
	bytes = (uint32_t)usertext_end - (uint32_t)usertext_start;
	pages = (int)(bytes / (uint32_t)PAGE_SIZE);

	if(pages <= 0 || pages > USER_TEXT_MAX)
	{
		printf("user: .usertext spans %i pages, which is not between 1 and %i.\n",
		       pages, USER_TEXT_MAX);
		return 0;
	}

	for(i = 0; i < pages; i++)
	{
		virt = (uint32_t)USER_TEXT_VIRT + (uint32_t)i * PAGE_SIZE;

		/* The address is a fixed constant, so it is checked rather than
		*  assumed: anything already living there would be overwritten. */
		if(vmm_is_mapped(virt))
		{
			printf("user: ");
			page_print_hex(virt, 8);
			printf(" is taken, the ring 3 code has nowhere to go.\n");
			user_text_unmap();
			return 0;
		}

		frame = (uint32_t)pmm_alloc_frame();
		if(frame == 0)
		{
			printf("user: no free frame for the ring 3 code.\n");
			user_text_unmap();
			return 0;
		}

		/* Through the direct mapping, i.e. the kernel's own writable view
		*  of the frame. The user mapping created right after is read only,
		*  so this is the only moment the page is ever written. */
		memcpy(P2V(frame), usertext_start + (uint32_t)i * PAGE_SIZE,
		       (size_t)PAGE_SIZE);

		if(vmm_map(virt, frame, PAGE_PRESENT | PAGE_USER) != 0)
		{
			pmm_free_frame((void *)frame);
			printf("user: the ring 3 code page at ");
			page_print_hex(virt, 8);
			printf(" could not be mapped.\n");
			user_text_unmap();
			return 0;
		}

		user_text_frames[i] = frame;
		user_text_pages = i + 1;
	}

	return 1;
}

/* Where a ring 3 routine ended up in the user mapping.
*
*  The routines are linked into .usertext but executed from the copy, so the
*  linked address of user_demo() is not the address to start a task at. What
*  survives the copy is the routine's OFFSET inside the section -- the copy is
*  the section, byte for byte -- so the entry point is that offset added to
*  where the copy is mapped. */
static void *user_text_entry(void *fn)
{
	return (void *)((uint32_t)USER_TEXT_VIRT +
	                ((uint32_t)fn - (uint32_t)usertext_start));
}

/* Prepares everything ring 3 needs, once. Returns 1 when the demo can be
*  entered, 0 otherwise.
*
*  Two mappings are involved, opened for quite different reasons:
*
*    - one fresh frame at USER_PAGE_VIRT, present, writable and PAGE_USER.
*      This is the demo's data, i.e. its strings and nothing else. It is
*      zeroed first: the pmm hands out frames with the previous owner's
*      contents still in them, and ring 3 is about to be able to read them.
*
*    - the copy of .usertext at USER_TEXT_VIRT, present and PAGE_USER but not
*      writable, so ring 3 can fetch its own instructions. See
*      user_text_map().
*
*  What is deliberately *not* opened is anything else: not .text, not .rodata.
*  The strings live in the user page precisely so that the code exception
*  stays an exception about code. */
static int user_setup(void)
{
	if(user_page_ready) return 1;

	if(!vmm_enabled())
	{
		printf("user: paging is off -- there is no ring 3 to enter.\n");
		return 0;
	}

	user_page_frame = (uint32_t)pmm_alloc_frame();
	if(user_page_frame == 0)
	{
		printf("user: no free frame for the user data page.\n");
		return 0;
	}

	if(vmm_map((uint32_t)USER_PAGE_VIRT, user_page_frame,
	           PAGE_PRESENT | PAGE_WRITE | PAGE_USER) != 0)
	{
		pmm_free_frame((void *)user_page_frame);
		user_page_frame = 0;
		printf("user: the user data page could not be mapped.\n");
		return 0;
	}

	memset((void *)USER_PAGE_VIRT, (char)0, (size_t)PAGE_SIZE);

	user_store(USER_MSG_HELLO, "\n[ring 3] Hello from user mode!\n");
	user_store(USER_MSG_PID,   "[ring 3] getpid() says ");
	user_store(USER_MSG_SLEPT, "[ring 3] uptime moved on by ");
	user_store(USER_MSG_BYE,   " ms, now exit(0).\n");

	user_store(USER_MSG_ISO_PID,   "[ring 3] pid ");
	user_store(USER_MSG_ISO_WROTE, " wrote ");
	user_store(USER_MSG_ISO_AND,   " and ");
	user_store(USER_MSG_ISO_READ,  ", read back ");
	user_store(USER_MSG_ISO_OWN,   " -- own values throughout\n");
	user_store(USER_MSG_ISO_LOST,  " -- CLOBBERED, the page is shared!\n");

	if(!user_text_map()) return 0;

	user_page_ready = 1;
	return 1;
}

/* --- handing pages to a task -------------------------------------------- */

/* Which address space a task runs in, sampled from the timer interrupt.
*  Filled in by user_space_probe() below, read by user_space_wait(). */
#define USER_SPACE_SLOTS 2

static volatile int user_watch_pid[USER_SPACE_SLOTS] = { -1, -1 };
static volatile uint32_t user_watch_space[USER_SPACE_SLOTS] = { 0, 0 };
static int user_watch_active = 0;

/* Timer handler, so it runs on every tick, in the context of whatever task
*  the tick interrupted -- irq_handler() calls the installed handlers before
*  schedule(), so CR3 and taskmgr_get_currpid() both still describe that task
*  and not the one that will run next. vmm_current_space() called here
*  therefore returns the directory of the interrupted task, which is how the
*  shell learns the identifier of a task other than itself.
*
*  A slot is written once and then left alone, so the value cannot change
*  under the reader. */
static void user_space_probe(struct regs *r)
{
	int pid;
	int i;

	(void)r;

	pid = taskmgr_get_currpid();
	if(pid < 0) return;

	for(i = 0; i < USER_SPACE_SLOTS; i++)
	{
		if(user_watch_pid[i] == pid && user_watch_space[i] == 0)
		{
			user_watch_space[i] = (uint32_t)vmm_current_space();
		}
	}
}

/* Arms a slot for a pid. Must happen before the task is started, otherwise
*  the task could run past its opening sleep unobserved. The handler is
*  installed once for however many slots are armed, so it stays one call per
*  tick no matter how many tasks are being watched. */
static void user_watch_arm(int slot, int pid)
{
	user_watch_pid[slot] = pid;
	user_watch_space[slot] = 0;

	if(!user_watch_active)
	{
		if(timer_install_handler(user_space_probe) < 0)
		{
			printf("user: no free timer handler -- address spaces stay unknown.\n");
			return;
		}
		user_watch_active = 1;
	}
}

static void user_watch_stop(void)
{
	int i;

	if(user_watch_active) timer_uninstall_handler(user_space_probe);
	user_watch_active = 0;

	for(i = 0; i < USER_SPACE_SLOTS; i++)
	{
		user_watch_pid[i] = -1;
		user_watch_space[i] = 0;
	}
}

/* Waits until the task in that slot has been seen on the CPU, at most
*  USER_SPACE_WAIT ms. Sleeping is what lets it get there in the first place.
*  Returns 0 if the task never ran -- the caller then has nothing to map into
*  and says so instead of guessing. */
static addrspace_t user_space_wait(int slot)
{
	int waited;

	for(waited = 0; waited < USER_SPACE_WAIT; waited += USER_SPACE_POLL)
	{
		if(user_watch_space[slot] != 0) break;
		sleep(USER_SPACE_POLL);
	}

	return (addrspace_t)user_watch_space[slot];
}

/* Hands a page to a task, at the same address the shell knows it by. Returns
*  1 on success.
*
*  A space of 0 means the task was never seen on the CPU, so there is no
*  directory to map into and no amount of trying will produce one -- refused
*  here rather than passed to vmm_map_in(), which would take the 0 for a
*  physical address and walk a directory that is not there.
*
*  The shell's own space is deliberately NOT refused: if the task manager ever
*  handed out no separate directories at all, mapping both test pages there is
*  what makes the failure visible instead of turning it into a page fault.
*
*  THE TASK MAY ALREADY BE GONE, and with it the space: the reaper (tasks.c)
*  frees a task's directory the moment it ends. So the space is only mapped
*  into while the task manager still names it as the task's, and the test and
*  the mapping happen with interrupts off -- the reaper takes a space out of
*  task_space[] the same way before it destroys it, so it cannot get in
*  between. The page is PAGE_NOFREE: it is the shell's, and a space that goes
*  away with it still mapped must not take it to the pmm. */
static int user_open_page(int pid, addrspace_t space, uint32_t virt,
                          uint32_t phys, uint32_t flags)
{
	unsigned long irq;
	int ok;

	if(space == 0) return 0;

	ok = 0;
	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (irq) : : "memory");
	if(space == vmm_current_space() || taskmgr_task_space(pid) == space)
		ok = vmm_map_in(space, virt, phys, flags | PAGE_NOFREE) == 0;
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (irq) : "memory", "cc");

	return ok;
}

/* vmm_get_phys_in() for a space that may not exist. A space of 0 is not an
*  empty directory but no directory at all, and handing that number on would
*  have the walk start at P2V(0), i.e. in the middle of the kernel window --
*  it would read something, which is worse than reading nothing. */
static uint32_t user_phys_in(addrspace_t space, uint32_t virt)
{
	if(space == 0) return 0;

	return vmm_get_phys_in(space, virt);
}

/* Takes a page back out of a task's space once the task is done with it.
*
*  Since the pages are lent PAGE_NOFREE, this is no longer what keeps the
*  shell's frame from being freed with the task's space -- the flag does that.
*  It still keeps a page the shell owns from staying reachable through a
*  directory the shell has stopped watching. The check makes sure we only
*  remove what we put there.
*
*  A task that has ended may have no space any more: the reaper frees it the
*  moment the task ends. Same test and same interrupt rule as user_open_page().
*
*  The shell's own space is refused outright: pages are only ever handed to a
*  foreign directory, so a match there would be the shell's own mapping and
*  removing it would be a bug, not a cleanup. */
static void user_close_page(int pid, addrspace_t space, uint32_t virt,
                            uint32_t phys)
{
	unsigned long irq;

	if(space == 0 || space == vmm_current_space()) return;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (irq) : : "memory");
	if(taskmgr_task_space(pid) == space && user_phys_in(space, virt) == phys)
		vmm_unmap_in(space, virt);
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (irq) : "memory", "cc");
}

/* "user": start the demo and say what came of it. The demo is a task of its
   own -- it has to be, because it ends in exit() and that would take the
   shell down with it otherwise -- so the shell starts it, waits, and then
   reports what the syscall counter saw in the meantime. */
static void user_run(void)
{
	addrspace_t space;
	uint32_t before;
	uint32_t after;
	int pid;

	if(!user_setup()) return;

	printf("Ring 3 demo:\n");
	printf("  Entry:   ");
	page_print_hex((uint32_t)user_text_entry((void *)user_demo), 8);
	printf("  a copy of .usertext, %i page(s), no kernel code in them\n",
	       user_text_pages);
	printf("  Strings: ");
	page_print_hex((uint32_t)USER_PAGE_VIRT, 8);
	printf("  user page, writable here, read only in the task\n");

	before = syscall_count();

	pid = taskmgr_add_user_task(user_text_entry((void *)user_demo),
	                            "Ring 3 Demo", TASK_PRIORITY_NORMAL);
	if(pid < 0) return;

	user_watch_arm(0, pid);
	taskmgr_task_start(pid);
	printf("  Task %i started in ring 3, waiting for it to exit.\n", pid);

	/* The demo opens with a sleep; this is the window in which its string
	   page is put into its own address space. Read only -- the demo prints
	   the strings, it does not write them. */
	space = user_space_wait(0);
	user_watch_stop();

	printf("  Space:   ");
	page_print_hex((uint32_t)space, 8);
	if(space == 0)
	{
		printf("  the task never reached the CPU\n");
	}
	else if(space == vmm_current_space())
	{
		printf("  the shell's own space -- no separation here\n");
	} else {
		printf("  private to task %i, string page mapped into it\n", pid);
		user_open_page(pid, space, (uint32_t)USER_PAGE_VIRT, user_page_frame,
		               PAGE_PRESENT | PAGE_USER);
	}

	/* Its own sleeps plus a margin, so the shell is back at the prompt only
	   after the demo has run its course. */
	sleep(USER_DEMO_WAIT);

	/* The shell keeps that frame, so it must not stay in a directory that
	   will be torn down with the task -- see user_close_page(). */
	user_close_page(pid, space, (uint32_t)USER_PAGE_VIRT, user_page_frame);

	after = syscall_count();
	printf("  Back in the shell, %u system calls served in between.\n",
	       (int)(after - before));
}

/* Records the result of a check and writes the marker to the start of the
   line, exactly as mem_check() and page_check() do. Both markers are eight
   characters wide, so the text behind them lines up. */
static void user_check(int ok)
{
	user_tests_run++;

	if(ok)
	{
		user_tests_ok++;
		printf("  [  OK  ] ");
	} else {
		printf("  [FAILED] ");
	}
}

/* The monotonic clock in milliseconds, read through the system call into
   the user page. -1 if the call failed. */
static int user_test_clock(void)
{
	volatile tos_timespec *ts;

	ts = (volatile tos_timespec *)USER_TEST_CLOCK;
	if(sys_call2(TOS_SYS_CLOCK_GETTIME, TOS_CLOCK_MONOTONIC,
	             (int)USER_TEST_CLOCK) != 0)
		return -1;
	return (int)((uint32_t)ts->sec * 1000u + (uint32_t)ts->nsec / 1000000u);
}

/* "user -t".
*
*  Every call below is issued from ring 0, because "int 0x80" works from
*  either side of the privilege boundary and running the checks here means
*  they can be reported in one place instead of shouting results out of a task
*  that is about to exit. That has a consequence worth stating on screen: what
*  these checks prove is that the call path works and that the kernel guards
*  its arguments. They do not prove the privilege drop -- only "user" does.
*
*  The shell is a kernel task with no descriptors, so the calls are ones
*  that need none: getpid(), the clock and nanosleep(). exit() is not among
*  them for the obvious reason. */
static void user_selftest(void)
{
	char *kernel_text = "THIS TEXT LIVES IN KERNEL MEMORY";
	volatile tos_timespec *req;
	uint32_t before;
	uint32_t after;
	int pid;
	int sys_pid;
	int t0;
	int t1;
	int t2;
	int slept;
	int slept_ret;
	int retired;
	int bogus;
	int fault;

	user_tests_run = 0;
	user_tests_ok = 0;

	printf("System call self-test:\n");

	if(!user_setup()) return;

	before = syscall_count();
	printf("  Vector 0x%X, %u calls served since boot\n",
	       SYSCALL_VECTOR, (int)before);
	printf("  Issued from ring 0: these check the call path and the argument\n");
	printf("  guards, not the privilege drop -- \"user\" does that.\n");

	/* 1. The kernel has to answer with the pid of whoever is asking, which
	      right now is this very shell task. */
	pid = taskmgr_get_currpid();
	sys_pid = sys_call0(TOS_SYS_GETPID);
	user_check(pid >= 0 && sys_pid == pid);
	printf("getpid() = %i, taskmgr_get_currpid() = %i\n", sys_pid, pid);

	/* 2. The clock, written through a pointer into the user page: accepted,
	      and a plausible number of milliseconds -- the kernel has been up at
	      least long enough to reach the shell. */
	t0 = user_test_clock();
	user_check(t0 > 0);
	printf("clock_gettime(MONOTONIC) = %i ms since boot\n", t0);

	/* 3. And it has to move on across a nanosleep(). The read is taken
	      immediately before the sleep so the screen output above does not
	      count towards the difference. Half the requested time is the floor,
	      because the tick resolution rounds and the scheduler may hand the
	      CPU on in between -- it may take longer, never noticeably less. */
	req = (volatile tos_timespec *)USER_TEST_REQUEST;
	req->sec      = 0;
	req->nsec     = USER_TEST_SLEEP * 1000000;
	req->reserved = 0;
	t1 = user_test_clock();
	slept_ret = sys_call2(TOS_SYS_NANOSLEEP, (int)USER_TEST_REQUEST, 0);
	t2 = user_test_clock();
	slept = t2 - t1;
	user_check(slept_ret == 0 && t1 > 0 && slept >= USER_TEST_SLEEP / 2);
	printf("nanosleep(%i ms) = %i, clock %i -> %i (+%i ms)\n",
	       USER_TEST_SLEEP, slept_ret, t1, t2, slept);

	/* 4. A number v0.8 retired answers the -1 its old callers read as "no
	      such call", rather than reaching whatever its handler was. */
	retired = sys_call0(USER_RETIRED_CALL);
	user_check(retired == SYS_ENOSYS);
	printf("Retired call %i = %i (its old ENOSYS is %i)\n",
	       USER_RETIRED_CALL, retired, SYS_ENOSYS);

	/* 5. A number past the table must come back as ENOSYS rather than as a
	      jump through whatever lies behind the table. */
	bogus = sys_call0(USER_NO_SUCH_CALL);
	user_check(bogus == -TOS_ENOSYS);
	printf("Call number %i = %i (-ENOSYS is %i)\n",
	       USER_NO_SUCH_CALL, bogus, -TOS_ENOSYS);

	/* 6. The check that is actually about security. kernel_text is a plain
	      string literal, so it lives in .rodata at or above
	      KERNEL_VIRTUAL_BASE. Handing that to nanosleep() as its request
	      must be refused with EFAULT -- if the kernel read through the
	      pointer instead, it would sleep for whatever the text's bytes say,
	      and the clock would show it. */
	t1 = user_test_clock();
	fault = sys_call2(TOS_SYS_NANOSLEEP, (int)kernel_text, 0);
	t2 = user_test_clock();
	user_check((uint32_t)kernel_text >= KERNEL_VIRTUAL_BASE &&
	           fault == -TOS_EFAULT);
	printf("nanosleep(");
	page_print_hex((uint32_t)kernel_text, 8);
	printf(") = %i after %i ms, kernel memory stayed unread\n",
	       fault, t2 - t1);

	/* 7. The rule the previous check enforces, asked of the page tables
	      directly: reachable from ring 3 means present AND PAGE_USER in both
	      the directory and the table entry, which is what
	      vmm_is_user_mapped() answers. The user page has that bit, kernel
	      text does not -- and that is the difference between a pointer a
	      system call may follow and one it must refuse. */
	user_check(vmm_is_user_mapped((uint32_t)USER_PAGE_VIRT) &&
	           !vmm_is_user_mapped((uint32_t)kernel_text));
	printf("vmm_is_user_mapped: user page %i, kernel memory %i\n",
	       vmm_is_user_mapped((uint32_t)USER_PAGE_VIRT),
	       vmm_is_user_mapped((uint32_t)kernel_text));

	/* 8. All of the above went through the one entry point, so the kernel's
	      own counter must have moved by at least the ten calls made here. */
	after = syscall_count();
	user_check(after >= before + 10);
	printf("syscall_count() %u -> %u\n", (int)before, (int)after);

	printf("  Result: %i of %i checks passed\n",
	       user_tests_ok, user_tests_run);
	printf("  Not covered: exit() -- from ring 0 it would end the shell.\n");
	printf("  Not covered: address space separation -- \"user -i\" does that.\n");
}

/* "user -i".
*
*  A separate subcommand rather than another block inside "user -t", for the
*  reason "user -t" states about itself: those checks are issued from ring 0
*  and deliberately prove nothing about the privilege drop. This one is the
*  opposite in every respect -- it starts two real ring 3 tasks, takes a good
*  second and a half of wall clock time, and its verdict comes out of what
*  those tasks read back rather than out of a return value. Folding the two
*  together would blur exactly the distinction the self-test is careful to
*  make, and would make the quick check slow.
*
*  The shape of the test:
*
*    - two tasks, one function, one virtual address, two frames
*    - each writes its own value and reads it back while the other writes
*    - the shell states the property directly: vmm_get_phys_in() on the two
*      spaces must return different frames for that one address
*    - and confirms afterwards, from the kernel side, that each frame really
*      holds the value of the task that owns it
*
*  If separation were silently absent, this does not merely fail to prove
*  anything -- it fails loudly: both tasks would report CLOBBERED, the two
*  frame numbers would be equal, and the shell would find the second task's
*  value in the first task's page. */
static void user_isolation(void)
{
	addrspace_t space_a;
	addrspace_t space_b;
	addrspace_t shell;
	volatile uint32_t *page_a;
	volatile uint32_t *page_b;
	uint32_t frame_a;
	uint32_t frame_b;
	uint32_t phys_a;
	uint32_t phys_b;
	uint32_t shared_a;
	uint32_t shared_b;
	int pid_a;
	int pid_b;
	int mapped;

	user_tests_run = 0;
	user_tests_ok = 0;

	printf("Address space isolation test:\n");

	if(!user_setup()) return;

	frame_a = (uint32_t)pmm_alloc_frame();
	frame_b = (uint32_t)pmm_alloc_frame();
	if(frame_a == 0 || frame_b == 0)
	{
		printf("  No free frames for the two test pages.\n");
		pmm_free_frame((void *)frame_a);
		pmm_free_frame((void *)frame_b);
		return;
	}

	/* Both frames are prepared through the direct mapping, i.e. from the
	   kernel window at P2V(frame). No user mapping is needed for that, and
	   the same window is how the results are read back at the end -- the
	   shell never needs the test address in its own space, which is the
	   first thing the property means. */
	page_a = (volatile uint32_t *)P2V(frame_a);
	page_b = (volatile uint32_t *)P2V(frame_b);
	memset((void *)page_a, (char)0, (size_t)PAGE_SIZE);
	memset((void *)page_b, (char)0, (size_t)PAGE_SIZE);

	page_a[USER_ISO_ROLE] = 0;
	page_a[USER_ISO_VALUE] = (uint32_t)USER_ISO_VALUE_A;
	page_b[USER_ISO_ROLE] = 1;
	page_b[USER_ISO_VALUE] = (uint32_t)USER_ISO_VALUE_B;

	pid_a = taskmgr_add_user_task(user_text_entry((void *)user_iso_task),
	                              "Ring 3 Isolation A", TASK_PRIORITY_NORMAL);
	pid_b = taskmgr_add_user_task(user_text_entry((void *)user_iso_task),
	                              "Ring 3 Isolation B", TASK_PRIORITY_NORMAL);
	if(pid_a < 0 || pid_b < 0)
	{
		if(pid_a >= 0) taskmgr_task_abort(pid_a, 0, "isolation test not started");
		if(pid_b >= 0) taskmgr_task_abort(pid_b, 0, "isolation test not started");
		pmm_free_frame((void *)frame_a);
		pmm_free_frame((void *)frame_b);
		return;
	}

	printf("  Address:  ");
	page_print_hex((uint32_t)USER_ISO_VIRT, 8);
	printf("  used by both tasks\n");
	printf("  Task %i writes %u, task %i writes %u -- one page each\n",
	       pid_a, (int)USER_ISO_VALUE_A, pid_b, (int)USER_ISO_VALUE_B);
	printf("  Each writes, sleeps while the other writes, then reads back.\n");

	/* Both tasks open with a sleep, so they are on the CPU -- and their
	   directories therefore observable -- before they touch any of their
	   pages. */
	user_watch_arm(0, pid_a);
	user_watch_arm(1, pid_b);
	taskmgr_task_start(pid_a);
	taskmgr_task_start(pid_b);

	space_a = user_space_wait(0);
	space_b = user_space_wait(1);
	user_watch_stop();
	shell = vmm_current_space();

	/* 1. Two tasks, two directories. Every check below rests on this one, so
	      it is stated before anything is mapped. */
	user_check(space_a != 0 && space_b != 0 && space_a != space_b);
	printf("Task %i in space ", pid_a);
	page_print_hex((uint32_t)space_a, 8);
	printf(", task %i in ", pid_b);
	page_print_hex((uint32_t)space_b, 8);
	printf("\n");

	/* 2. And neither of them is the one the shell runs in, which is the
	      kernel's. */
	user_check(shell == vmm_kernel_space() && space_a != shell &&
	           space_b != shell);
	printf("Shell in ");
	page_print_hex((uint32_t)shell, 8);
	printf(" = vmm_kernel_space(), neither task is\n");

	/* The two pages every task needs: its own test page, writable, and the
	   string page it prints through, read only -- it reads those strings, it
	   has no business writing them. */
	mapped = 1;
	if(!user_open_page(pid_a, space_a, (uint32_t)USER_ISO_VIRT, frame_a,
	                   PAGE_PRESENT | PAGE_WRITE | PAGE_USER)) mapped = 0;
	if(!user_open_page(pid_b, space_b, (uint32_t)USER_ISO_VIRT, frame_b,
	                   PAGE_PRESENT | PAGE_WRITE | PAGE_USER)) mapped = 0;
	if(!user_open_page(pid_a, space_a, (uint32_t)USER_PAGE_VIRT, user_page_frame,
	                   PAGE_PRESENT | PAGE_USER)) mapped = 0;
	if(!user_open_page(pid_b, space_b, (uint32_t)USER_PAGE_VIRT, user_page_frame,
	                   PAGE_PRESENT | PAGE_USER)) mapped = 0;

	/* 3. The property itself, stated as plainly as it can be: one virtual
	      address, translated in two address spaces, must come out as two
	      different physical frames. */
	phys_a = user_phys_in(space_a, (uint32_t)USER_ISO_VIRT);
	phys_b = user_phys_in(space_b, (uint32_t)USER_ISO_VIRT);
	user_check(mapped && phys_a == frame_a && phys_b == frame_b &&
	           phys_a != phys_b);
	printf("One address, two frames: ");
	page_print_hex(phys_a, 8);
	printf(" and ");
	page_print_hex(phys_b, 8);
	printf("\n");

	/* 4. The control for it. The string page is mapped into both spaces on
	      purpose, at the same address and from the same frame -- so
	      vmm_get_phys_in() returning two different numbers above is a real
	      difference between the spaces and not the function answering
	      differently for each of them. Sharing is a decision here, not the
	      default. */
	shared_a = user_phys_in(space_a, (uint32_t)USER_PAGE_VIRT);
	shared_b = user_phys_in(space_b, (uint32_t)USER_PAGE_VIRT);
	user_check(mapped && shared_a == user_page_frame &&
	           shared_b == user_page_frame);
	printf("String page shared on purpose: both show ");
	page_print_hex(shared_a, 8);
	printf("\n");

	/* 5. And the shell, in its own space, has nothing at that address at
	      all -- the test page exists twice without existing here once. */
	user_check(!vmm_is_mapped((uint32_t)USER_ISO_VIRT) &&
	           vmm_get_phys((uint32_t)USER_ISO_VIRT) == 0);
	printf("Nothing mapped at ");
	page_print_hex((uint32_t)USER_ISO_VIRT, 8);
	printf(" in the shell's space\n");

	if(!mapped)
	{
		printf("  The test pages could not be mapped -- stopping both tasks.\n");
		taskmgr_task_abort(pid_a, 0, "isolation test setup failed");
		taskmgr_task_abort(pid_b, 0, "isolation test setup failed");
	} else {
		printf("  Both tasks are waiting for their page, letting them run:\n");

		/* The two ring 3 lines appear during this sleep, as does the task
		   manager's note about each exit. */
		sleep(USER_ISO_WAIT);

		/* 6. What the tasks said, checked from the kernel side rather than
		      taken on trust: each frame has to hold the last value ITS task
		      wrote. Read through the direct mapping, so this looks at the
		      frames themselves, not at either task's view of them. */
		user_check(page_a[USER_ISO_CELL] == (uint32_t)USER_ISO_VALUE_A + 1 &&
		           page_b[USER_ISO_CELL] == (uint32_t)USER_ISO_VALUE_B + 1);
		printf("Frames hold %u and %u, each its own task's last write\n",
		       (int)page_a[USER_ISO_CELL], (int)page_b[USER_ISO_CELL]);
	}

	/* Both tasks are done with their pages, so the pages come back out of
	   their directories before anything can tear those down with the frames
	   still in them. */
	user_close_page(pid_a, space_a, (uint32_t)USER_ISO_VIRT, frame_a);
	user_close_page(pid_b, space_b, (uint32_t)USER_ISO_VIRT, frame_b);
	user_close_page(pid_a, space_a, (uint32_t)USER_PAGE_VIRT, user_page_frame);
	user_close_page(pid_b, space_b, (uint32_t)USER_PAGE_VIRT, user_page_frame);

	/* Only reachable if there were no separate spaces to map into: then the
	   test page landed in the shell's own directory. */
	if(vmm_get_phys((uint32_t)USER_ISO_VIRT) == frame_a ||
	   vmm_get_phys((uint32_t)USER_ISO_VIRT) == frame_b)
	{
		vmm_unmap((uint32_t)USER_ISO_VIRT);
	}

	pmm_free_frame((void *)frame_a);
	pmm_free_frame((void *)frame_b);

	printf("  Result: %i of %i checks passed\n",
	       user_tests_ok, user_tests_run);

	if(user_tests_ok == user_tests_run)
	{
		printf("  Proven: two ring 3 tasks held one virtual address at the same\n");
		printf("  time, each read back only its own writes while the other was\n");
		printf("  writing to that address, and the frames behind it differ.\n");
	} else {
		printf("  Proven: nothing -- a check above failed, so whatever the two\n");
		printf("  tasks printed says nothing about separate address spaces.\n");
	}

	printf("  Not proven either way: that nothing else leaks between the two.\n");
	printf("  One page was tested, the quarter above ");
	page_print_hex((uint32_t)KERNEL_VIRTUAL_BASE, 8);
	printf(" is shared by\n");
	printf("  design, and both tasks run a copy of .usertext rather than a\n");
	printf("  program loaded from anywhere.\n");
}

void usermode(char *cmd)
{
	char opt[100];

	if(prmc(cmd) == 0)
	{
		user_run();
		return;
	}

	strcpy(opt, prmv(1, cmd));

	if(strcmp(opt, "-t") == 0)
	{
		user_selftest();
	}
	else if(strcmp(opt, "-i") == 0)
	{
		user_isolation();
	} else {
		printf("Syntax: user [-t] [-i]\n");
		printf("\t          Run the ring 3 demo\n");
		printf("\t-t        Run the system call self-test\n");
		printf("\t-i        Run the address space isolation test:\n");
		printf("\t          two ring 3 tasks, one address, two pages\n");
	}
}

/* --- ps ------------------------------------------------------------------- */

/* Prints text left-aligned in a field of the given width, the counterpart to
*  mem_print_right() for the name columns. At most width - 1 characters are
*  put out, so a long name is cut short instead of pushing the column behind
*  it out of line, and there is always at least one space to the next
*  column. */
static void ps_print_left(const char *text, int width)
{
	int i;

	for(i = 0; i < width - 1 && text[i] != EOS; i++)
	{
		putch((unsigned char)text[i]);
	}

	while(i < width)
	{
		putch(' ');
		i++;
	}
}

/* --- df ------------------------------------------------------------------
*
*  What is left of the filesystem in the kernel. Listing a directory and
*  printing a file used to live here as "ls" and "cat"; they are ring 3
*  programs now (/BIN/LS.ELF and /BIN/CAT.ELF), because the system calls give
*  a program everything those two ever did -- they were pure formatting on
*  top of the same three questions, which the file calls by path answered
*  first and getdents(), stat() and read() on a descriptor answer since
*  v0.8.
*
*  "df" stays, and not out of sentiment: it reports the ATA drive table as
*  well as the mount, and there is no system call for the drive half. Moving
*  it would mean either inventing one or quietly dropping half the command. */

/* How many drives the ATA driver identified. Asked in two places: to explain
*  an unmounted filesystem, and to print the drive table in "df". */
static int fs_drives_found(void)
{
	int drive;
	int found;

	found = 0;
	for(drive = 0; drive < ATA_MAX_DRIVES; drive++)
	{
		if(ata_present(drive)) found++;
	}

	return found;
}

/* Why there is no filesystem. The one place that knows, so that everything
*  which runs into an unmounted volume gives the same account of the same
*  machine -- the filesystem counterpart of net_explain_down().
*
*  Booting without a disk is a normal state here, not a failure -- "make run"
*  does exactly that -- so the answer has to distinguish the two cases that
*  lead to it. No drive at all is a different situation from a drive that
*  holds nothing this kernel recognises, and only the second one has an error
*  message worth printing.
*
*  The caller prints the headline, because the two callers are asking
*  different questions: "help" is listing what could be run, and the shell is
*  explaining a word it could not place. Only the reasons underneath are the
*  same, and only those are here. */
static void fs_explain_unmounted(void)
{
	const char *why;
	int drives;

	drives = fs_drives_found();

	if(drives == 0)
	{
		printf("      The ATA driver found no drive at all, so there is nothing\n");
		printf("      to mount. Booting without a disk is a normal case here.\n");
	} else {
		why = fat_last_error();
		printf("      %i drive(s) were found, but none of them carries a FAT12\n",
		       drives);
		printf("      or FAT16 filesystem this kernel can read.\n");
		if(why[0] != EOS) printf("      Last error: %s\n", why);
	}

	printf("      \"df\" shows what the drivers did find.\n");
}

/* --- running a program off the disk ---------------------------------------
*
*  What happens to a word the dispatch above does not know. It used to be an
*  error; it is now a lookup, and that single change is what lets a command
*  leave the kernel at all -- "ls" works after the deletion above because
*  /BIN/LS.ELF is found here, and it is typed exactly as it was before.
*
*  Three things had to be got right for that to be usable rather than merely
*  present, and they are the three routines below: the word has to be turned
*  into the path of a file (run_path), the rest of the line has to reach the
*  program intact (run_arguments), and the shell has to wait rather than
*  print its prompt into somebody's output (run_wait). */

/* Whether a character may stand in a file name on this volume.
*
*  The set is VFAT's, not this file's invention: everything but the control
*  characters and "*:<>?\| and the quote, which Windows reserves and fat.c
*  refuses in a new name for that reason. '/' passes too, because it is the
*  separator of a word that is a path. A word with any of the rest can never
*  name a file here, so building a path out of it would only produce a
*  nonsense string to fail on later. */
static int run_name_char(char c)
{
	static const char reserved[] = "\"*:<>?\\|";
	int i;

	if((unsigned char)c < 0x20 || c == 0x7F) return 0;

	for(i = 0; reserved[i] != EOS; i++)
	{
		if(reserved[i] == c) return 0;
	}

	return 1;
}

/* ASCII case folding, for the spelling of a path rather than for finding
*  the file -- fat.c folds case itself. Everything outside a..z, UTF-8
*  included, is left as it is. */
static char run_upper(char c)
{
	if(c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');

	return c;
}

/* The path run_path() builds. A static rather than a local, because a path
*  may be as long as the system allows and the kernel stack is 4 KiB; the
*  shell is a single task, and the only one that comes here. */
static char run_path_buf[BIN_PATH_MAX];

/* The one place that turns a typed word into the path of a program.
*
*  Returns the path, or 0 when no file could be called that -- an empty word,
*  or one carrying a character run_name_char() refuses. A refusal is not an
*  error to report: nothing on this volume can be called that, so the answer
*  to "is there a program of that name" is simply no. The path stays valid
*  until the next call.
*
*  A word is a name in BIN_DIR, or, once it has a '/' in it, a path of its
*  own, from the root: the shell has no working directory, and a program it
*  starts begins in "/". A name is upper-cased the way the Makefile names the
*  files and a path is kept as typed; neither decides anything, because
*  fat.c ignores case in a lookup and finds a long name and its 8.3 alias
*  alike. So "wdemo", "WDemo.elf", "bin/wdemo" and "/BIN/WDEMO.ELF" all name
*  /BIN/WDEMO.ELF, and a long name in /BIN is typed like any other.
*
*  The extension belongs to the mechanism rather than to the command, and
*  that cuts both ways: "cat" becomes /BIN/CAT.ELF, and a "cat.elf" that was
*  typed anyway gets no second one, so it does not become /BIN/CAT.ELF.ELF.
*  It is not a name this shell would ever print -- "help"
*  lists the programs without it -- but it is what somebody who has just read
*  a directory listing will type. */
static const char *run_path(const char *word)
{
	int len;
	int ext;
	int is_path;
	int at;
	int i;

	len = (int)strlen(word);
	if(len < 1) return 0;

	is_path = 0;
	for(i = 0; i < len; i++)
	{
		if(!run_name_char(word[i])) return 0;
		if(word[i] == '/') is_path = 1;
	}

	ext = (len > (int)strlen(BIN_EXT) && word[len - 4] == '.'
	       && run_upper(word[len - 3]) == 'E' && run_upper(word[len - 2]) == 'L'
	       && run_upper(word[len - 1]) == 'F');

	at = 0;
	if(!is_path)
	{
		/* A name gets BIN_EXT in its canonical spelling: the extension
		*  comes off here and goes back on below. */
		if(ext) len -= (int)strlen(BIN_EXT);
		ext = 0;

		strcpy(run_path_buf, BIN_DIR);
		at = (int)strlen(BIN_DIR);
	}

	if(at + len + (ext ? 0 : (int)strlen(BIN_EXT)) >= BIN_PATH_MAX) return 0;

	for(i = 0; i < len; i++)
	{
		run_path_buf[at + i] = is_path ? word[i] : run_upper(word[i]);
	}
	run_path_buf[at + len] = EOS;

	if(!ext) strcpy(run_path_buf + at + len, BIN_EXT);

	return run_path_buf;
}

/* Everything after the command word, as one string, or 0 when there is
*  nothing.
*
*  This deliberately does not go through prmv(). prmv() hands back one word at
*  a time out of a single static buffer -- the trap this file works around
*  everywhere else by copying the result out immediately -- so assembling a
*  line from it would mean copying every word into a second buffer only to put
*  the blanks back in. The line is already sitting in the caller's own buffer
*  in exactly the form the program wants, so a pointer into it is both cheaper
*  and more faithful: exec_spawn_path() does the splitting, and it splits what
*  was actually typed rather than a reconstruction of it.
*
*  cmd is the shell's own array and outlives the spawn, so the pointer stays
*  valid for as long as the loader needs it. */
static const char *run_arguments(char *cmd)
{
	int i;

	i = 0;
	while(cmd[i] != EOS && cmd[i] != ' ') i++;   /* over the command word    */
	while(cmd[i] == ' ') i++;                    /* and the blanks after it  */

	if(cmd[i] == EOS) return 0;

	return cmd + i;
}

/* Waits for a program to finish, so the prompt comes back after its output
*  instead of into the middle of it.
*
*  The wait is a poll with sleep() rather than a spin: exec_spawn_path()
*  returns as soon as the task exists, the program runs as a task of its own,
*  and the only way it gets a processor is if this one gives it up. A busy
*  loop here would work -- the timer preempts -- but would burn every slice
*  the scheduler hands the shell on asking the same question again.
*
*  THIS ONE IS NOT CONVERTED to the wait in system.h, and the reason is that
*  there is nothing to wait ON. A channel is only worth blocking on if
*  something wakes it, and a task that ends wakes nothing: taskmgr_task_exit()
*  and taskmgr_task_abort() change a state and no more, and no address that
*  stands for "this pid finished" is exported. Blocking on an address nobody
*  ever wakes is sleep() with a longer name and a false promise in it -- every
*  wait would run to its timeout, the loop would poll exactly as it does now,
*  and the next reader would have to work out that the wake is imaginary.
*
*  That is what taskmgr_exit_channel() now is: taskmgr_task_exit() and
*  taskmgr_task_abort() both wake it, so this waits instead of polling and
*  RUN_POLL_MS is the backstop rather than the interval. One channel serves
*  every death, so a wake means "some task ended" and the state is re-tested --
*  which is the idiom anyway, and it is what makes a shared channel correct
*  rather than merely convenient.
*
*  A program that never ends is the case worth deciding rather than
*  discovering. The shell stops waiting after RUN_WAIT_MS and says so; the
*  program is left running and can be looked at with "ps" and stopped with
*  "taskmgr -k". Two things it deliberately does not do: it does not wait
*  forever, because then one bad file on the disk takes the machine away for
*  good, and it does not kill the program, because a shell that decides half
*  a minute of work is too much is worse than a prompt in the wrong place.
*
*  CTRL+C STOPS IT. The key is looked for without being taken from the
*  program: console_interrupted() takes a Ctrl+C only when it is the next key
*  the console has, so whatever the user typed before it is still the
*  program's to read -- and a program that reads the Ctrl+C itself has it
*  turned into a note for this loop on the way (tty.c). The program is
*  aborted exactly as "taskmgr -k" would; the reaper gives back its memory,
*  its connections and, if it had it, the screen.
*
*  A PROGRAM THAT TAKES THE SCREEN RUNS BESIDE THE SHELL. The desktop is the
*  one that does, and it is meant to be what the machine is doing, not a
*  command the shell waits out: once it has the framebuffer this returns,
*  the prompt comes back, and the shell goes on reading -- from the desktop's
*  Terminal window, which is what kb.c hands it while somebody else has the
*  screen. When the desktop ends and the screen comes back, getch() hands
*  the shell a Ctrl+R and the prompt is drawn again on the console. The exit
*  test still comes first, so a dead owner the reaper has not yet got round
*  to is not mistaken for a living one.
*
*  AND SO DOES ONE THAT PUTS UP A WINDOW. Since v0.8 a program can have a
*  window on the desktop without holding the screen (syswin.c), and such a
*  program is just as much something the user is now doing beside the
*  shell: the Terminal gets its prompt back as soon as the window exists,
*  and "wdemo" typed twice gives two windows. Nothing wakes this loop when
*  a window appears, and nothing has to: the wait's backstop, RUN_POLL_MS,
*  is all the prompt can be late by. */
static void run_wait(int pid, const char *name)
{
	int start;
	int state;
	int elapsed;
	unsigned long flags;

	/* The deadline is read off the clock rather than added up from the sleeps
	   below, and the difference is not academic. sleep() rounds up to whole
	   timer ticks and, more importantly, returns only once this task is
	   scheduled again -- with a program and the status bar competing for the
	   processor, three thousand sleeps of ten milliseconds take a good deal
	   more than the thirty seconds they nominally add up to. Counting them
	   would make RUN_WAIT_MS mean whatever the load happens to be. */
	start = timer_get_ticks();

	for(;;)
	{
		/* Tested with interrupts off and tested again after every wake, per
		   the idiom above task_wait() in system.h. The state is what the wake
		   is about, so reading it inside the critical section is not caution
		   for its own sake: an exit landing between the read and the block is
		   exactly the wake that would otherwise be lost. */
		flags = net_irq_save();
		state = taskmgr_task_state(pid);

		/* EXITED is where a task that returned or called exit() ends up,
		   ABORTED where one that faulted or was killed does. The two are
		   worth telling apart in "ps"; to a caller that only has to stop
		   waiting they are the same thing, and both are checked here so that
		   a shell does not sit out its full timeout on a program that
		   finished. NULL is a slot that names no task at all. Everything
		   else means it is still there. */
		if(state == TASK_STATE_EXITED || state == TASK_STATE_ABORTED
		   || state == TASK_STATE_NULL)
		{
			net_irq_restore(flags);
			return;
		}

		/* Holding the screen, or showing a window on it: it runs beside the
		   shell from now on. See the last two paragraphs above. */
		if(syscall_fb_owner() == pid || syswin_has_window(pid))
		{
			net_irq_restore(flags);
			return;
		}

		if(console_interrupted())
		{
			net_irq_restore(flags);
			taskmgr_task_kill(pid, 0, "Interrupted with Ctrl+C");
			printf("^C\n");
			return;
		}

		elapsed = timer_get_ticks() - start;
		if(elapsed >= RUN_WAIT_MS || elapsed < 0)
		{
			net_irq_restore(flags);
			break;
		}

		task_wait(taskmgr_exit_channel(), RUN_POLL_MS);
		net_irq_restore(flags);
	}

	printf("\n[%s is still running as pid %i after %i seconds. The prompt is\n",
	       name, pid, RUN_WAIT_MS / 1000);
	printf(" back and its output will land in it -- \"taskmgr -k %i\" stops it.]\n",
	       pid);
}

/* What the shell says when a word is neither a built-in command nor a program
*  anywhere it looked.
*
*  path is the file this word would have named, or 0 when no file on a FAT
*  volume could ever be called that. */
static void run_not_found(const char *word, const char *path)
{
	printf("Unknown command: %s\n", word);
	printf("      Not built in, and no program of that name was found.\n");

	if(!fat_mounted())
	{
		printf("      Nothing is mounted, so there is no %s to look in.\n",
		       BIN_DIR);
		fs_explain_unmounted();
	} else if(path == 0) {
		printf("      No file can be called that, so nothing in %s could\n",
		       BIN_DIR);
		printf("      ever carry it.\n");
	} else {
		printf("      There is no %s on the mounted volume.\n", path);
		printf("      Put the program in %s as a %s file to add it.\n",
		       BIN_DIR, BIN_EXT);
	}

	printf("      \"help\" lists the built-in commands and the programs.\n");
}

/* A word the built-in list did not know: look for a program of that name and
*  run it, and only say "Unknown command" when there is none.
*
*  Programs are files, and run_path() says which file a word names: /BIN/
*  plus the word in upper case plus .ELF, or the word itself when it is a
*  path. Until v0.9 a boot module of the same name was the fallback; the
*  machine that needed it mounts the boot RAM disk now, where the same file
*  is.
*
*  The file is looked up with fat_size() before exec_spawn_path() is asked to
*  load it, and that is not a redundant walk of the directory. It separates
*  the two answers the user needs to be able to tell apart: a name that is on
*  no disk is a missing command, while a name that IS there and will not load
*  is a broken program and deserves the loader's own reason for refusing it. */
static void run_program(const char *word, char *cmd)
{
	const char *path;
	const char *args;
	uint32_t size;
	int len;
	int pid;

	/* Read before anything is spawned, because it points into the caller's
	   own line. */
	args = run_arguments(cmd);

	/* prmv() keeps 99 characters of a word and drops the rest without a
	   word, and a name cut short could be the whole name of some other
	   file. The line starts with the word -- the dispatch never gets here
	   for a line that starts with a blank -- so the character behind it in
	   the line says whether it arrived whole. */
	len  = (int)strlen(word);
	path = (cmd[len] == EOS || cmd[len] == ' ') ? run_path(word) : 0;

	if(path == 0 || !fat_mounted() || fat_size(path, &size) != 0)
	{
		run_not_found(word, path);
		return;
	}

	pid = exec_spawn_path(path, args, TASK_PRIORITY_NORMAL);

	/* Everything the loader can refuse -- a text file with the right name, a
	   truncated ELF, a 64-bit binary, no free frame -- comes back here as one
	   negative return with the reason in exec_last_error(). */
	if(pid < 0)
	{
		printf("%s: %s could not be loaded: %s\n", word, path,
		       exec_last_error());
		return;
	}

	/* The task comes back suspended. Nothing needs printing here: the
	   program's own output is the answer to the command, and a shell that
	   announces every start would bury it. A Ctrl+C a program noted
	   before this one (tty.c) was for that program and is forgotten
	   here. One still waiting as a key was typed after Enter,
	   for this run, and stops it as soon as run_wait() looks. */
	console_interrupt_clear();
	taskmgr_task_start(pid);

	run_wait(pid, word);
}

/* Starts the desktop once, before the first prompt, when there is a screen to
*  put it on.
*
*  "When there is a screen" is fbcon_active(): the machine came up in a linear
*  framebuffer and the console is drawing into it. A text mode boot -- "make
*  run" through QEMU's -kernel loader, the "text" option, Shift held through
*  POST -- has nothing for a desktop to draw on, and starting it there would
*  only print the desktop's own explanation of why it cannot start, before
*  every single prompt anybody ever sees on such a machine. "nogui" on the
*  command line declines it on a machine that could; see boot_gui_wanted().
*
*  A program that is not there is passed over in silence, and that is checked
*  here rather than left to run_program(): its "Unknown command" is a fine
*  answer to somebody who typed a word and a baffling first thing to see on a
*  machine whose volume simply has no desktop on it.
*
*  line is a whole command line -- the program and its arguments -- because
*  that is what /ETC/SYSTEM.CFG's "autostart" holds (config.c). An empty one
*  starts nothing.
*
*  Then it is exactly the command typed by hand, through the same path, so it
*  is treated the same way: once it has the screen it runs beside the shell
*  (run_wait()), and the prompt that follows is the one its Terminal window
*  shows. Both keyboard slots are emptied first so that a key pressed
*  during the boot does not arrive in the desktop as its first event.
*  The announcement goes to the console, which the serial port mirrors: it is
*  the last line anybody sees in a text-only boot log before the desktop's own
*  "gui: desktop up". */
static void run_autostart(const char *line)
{
	const char *path;
	char cmd[RUN_AUTOSTART_MAX];
	char word[RUN_AUTOSTART_MAX];
	uint32_t size;
	int i;

	if(line == 0 || !fbcon_active() || !boot_gui_wanted())
		return;

	while(*line == ' ') line++;
	if((int)strlen(line) >= RUN_AUTOSTART_MAX || *line == EOS)
		return;

	strcpy(cmd, line);
	for(i = 0; cmd[i] != EOS && cmd[i] != ' '; i++)
		word[i] = cmd[i];
	word[i] = EOS;

	path = run_path(word);
	if(path == 0 || !fat_mounted() || fat_size(path, &size) != 0)
		return;

	printf("Starting the desktop -- its Terminal is this shell, and Escape\n");
	printf("returns to the console.\n");
	kb_flush();
	getchn();

	run_program(word, cmd);
}


/* --- waiting --------------------------------------------------------------- */

/* Interrupts off, and back to what the caller had.
*
*  The wait in system.h only closes the lost wakeup race if the condition is
*  tested with interrupts already off, so the task_wait() in run_wait() is
*  wrapped in these two. net.c, kb.c and syscall.c each have a pair and every one of them
*  is static to its file; there is no global one, and six lines of inline
*  assembly are cheaper than a new cross-file interface for them.
*
*  pushfl before cli, so a caller that already held interrupts off gets them
*  back off and one that did not gets them back on. */
static unsigned long net_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void net_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

static void shell_command_starts(void)
{
	console_interrupt_clear();
}

/* --- the commands themselves --------------------------------------------- */

/* The other half of what can be typed: the programs, which are the files in
*  BIN_DIR on the mounted volume -- the disk, or the boot RAM disk on a
*  machine that cannot read its disk.
*
*  Read off the disk rather than written out here, and that is worth the
*  twenty lines it costs. A hardcoded list would be a promise this file cannot
*  keep -- the programs are separate binaries, added by dropping a name into
*  the Makefile, and the day somebody does that the kernel would have to be
*  edited too or "help" would start lying.
*
*  So the listing is the directory, and when there is no directory it says so
*  and why. The names lose their extension because that is how they are
*  typed -- run_path() puts it back. */
static void help_programs(void)
{
	fat_dirent ent;
	char name[FAT_NAME_MAX];
	char found[BIN_LIST_MAX + 5];
	int index;
	int shown;
	int upper;
	int len;
	int ext;
	int i;
	int rc;

	printf("Programs in %s, typed by name without the extension:\n", BIN_DIR);

	if(!fat_mounted())
	{
		printf("\tNone are reachable -- no filesystem is mounted.\n");
		fs_explain_unmounted();
		return;
	}

	shown = 0;
	rc = 0;
	ext = (int)strlen(BIN_EXT);

	for(index = 0; index < BIN_MAX_ENTRIES; index++)
	{
		/* The long name when there is one that fits the column, else the
		   8.3 name. Either way a name the file can be started by: run_path()
		   takes a long name of any length, and its alias just as well. */
		rc = fat_readdir_name(BIN_DIR, index, &ent, found,
		                      (uint32_t)sizeof(found));

		/* 1 means the directory is exhausted, the normal way out. Anything
		   negative -- including "no such directory" on a volume that has no
		   /BIN at all -- ends the walk and is explained below. */
		if(rc != 0) break;

		if(ent.is_dir) continue;

		/* Only the files this mechanism can actually start. A README in
		   there is not a command and must not be listed as one. */
		len = (int)strlen(found);
		if(len <= ext) continue;
		for(i = 0; i < ext; i++)
		{
			if(run_upper(found[len - ext + i]) != BIN_EXT[i]) break;
		}
		if(i < ext) continue;

		/* The name as it is typed: extension off, and lower case back on
		   for a name that is all upper case, as every 8.3 name without a
		   long one is; a long name keeps the case it was given. Typing
		   ignores case either way. */
		len = len - ext;
		if(len > (int)sizeof(name) - 1) len = (int)sizeof(name) - 1;
		upper = 1;
		for(i = 0; i < len; i++)
		{
			if(found[i] >= 'a' && found[i] <= 'z') upper = 0;
		}
		for(i = 0; i < len; i++)
		{
			name[i] = (upper && found[i] >= 'A' && found[i] <= 'Z')
			          ? (char)(found[i] - 'A' + 'a') : found[i];
		}
		name[len] = EOS;

		if((shown % BIN_PER_LINE) == 0) printf("\t");
		ps_print_left(name, BIN_NAME_WIDTH);
		shown++;
		if((shown % BIN_PER_LINE) == 0) printf("\n");
	}

	if((shown % BIN_PER_LINE) != 0) printf("\n");

	if(shown == 0)
	{
		printf("\tNone -- %s holds no %s file.\n", BIN_DIR, BIN_EXT);
		if(rc < 0) printf("\t%s\n", fat_last_error());
		return;
	}

	printf("  %i program(s), run with their arguments as typed.\n", shown);
}

void help(void)
{
	printf("TomatOS Help\n");

	/* Two lists, because there are now two kinds of command and the
	   difference matters exactly once: when the disk is missing. Typing them
	   feels identical, but only the first list is in the kernel and works
	   with no volume mounted -- so they are not run together into one
	   "available commands" that would be wrong half the time. */
	printf("Built into the kernel, always available:\n");
	printf("\thelp      Show this overview\n");
	printf("\ttaskmgr   List and control tasks\n");
	printf("\tstart     Start a test task\n");
	printf("\tmem       Show memory usage, mem -t tests the heap\n");
	printf("\tpage      Show paging state, page -t tests paging\n");
	printf("\tuser      Ring 3 demo, user -t tests the system calls,\n");
	printf("\t          user -i tests the address space isolation\n");
	printf("\tps        List the running tasks\n");
	printf("\tdf        Show the mounted filesystem and the drives found\n");
	printf("\tgfx       Draw the graphics demo, gfx -t tests the surface\n");
	printf("\t          it draws on, gfx -i shows the mode booted into\n");
	printf("\tlspci     List the devices the PCI enumeration found\n");
	printf("\tlsusb     Show the USB controller, whether its schedule is\n");
	printf("\t          running, and the devices that were enumerated\n");
	printf("\tifconfig  Show the interface and its counters, ifconfig -q\n");
	printf("\t          shows the receive queue the card's interrupt fills,\n");
	printf("\t          ifconfig IP NETMASK GATEWAY sets the addresses\n");
	printf("\tdhcp      Ask the network for an address again -- one is\n");
	printf("\t          asked for at boot, dhcp -f replaces one set by hand\n");
	printf("\tarp       Show the ARP cache, address to hardware address\n");
	printf("\tnslookup  nslookup NAME asks the DNS server for its address,\n");
	printf("\t          nslookup alone or -c shows the cache, -f empties it\n");
	printf("\tping      ping HOST sends echo requests and times the replies,\n");
	printf("\t          HOST is an address or a name to look up first\n");
	printf("\tnetstat   Show the open TCP connections, the state each one is\n");
	printf("\t          in, and what the TCP layer has sent and resent\n");
	printf("\tmouse     Watch the pointer move and the buttons go down until\n");
	printf("\t          a key is pressed, mouse -i shows the same numbers\n");
	printf("\t          once, mouse -t tests what needs no hand on it, and\n");
	printf("\t          mouse -b W H sets the field it may move in\n");
	printf("\treboot    Restart the computer\n");
	printf("\texit      Exit the shell\n");
	printf("\tCtrl+C    Stops what is running; at the prompt, drops the line\n");

	printf("\n");
	help_programs();
}
