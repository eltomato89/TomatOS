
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
#include <vga.h>
#include <fbcon.h>
#include <fbdraw.h>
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

/* Width of the model column in "df". IDENTIFY hands out 40 characters, plus
*  one space to the next column. */
#define DF_MODEL_WIDTH   41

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

/* --- graphics ----------------------------------------------------------- */

/* Palette layout of the demo picture.
*
*  Everything the picture uses lives at index 16 and above, and that is not a
*  matter of taste: entries 0..15 are the sixteen colours text mode paints the
*  console with, and the DAC is one single piece of hardware for both modes. A
*  vga_palette(1, ...) here would therefore come back as a shell whose blue is
*  no longer blue, long after the mode switch is over. Leaving the first
*  sixteen entries untouched is what makes the return invisible from the
*  palette side; the registers and the font are vga_set_mode()'s business.
*
*  The DAC takes six bits per channel, so every component below runs 0..63. */
#define GFX_BLACK        16
#define GFX_WHITE        17
#define GFX_TEXT         18   /* labels and captions      */
#define GFX_AMBER        19   /* title and separators     */
#define GFX_SHADOW       20   /* drop shadow of the title */
#define GFX_FRAME        21   /* panel outlines           */
#define GFX_PANEL        22   /* panel and bar background */
#define GFX_LEAF         23
#define GFX_LEAF_DARK    24
#define GFX_STEM         25

/* Vertical background gradient, one entry per band of the screen. */
#define GFX_SKY_FIRST    32
#define GFX_SKY_STEPS    64

/* Shading ramp of the tomato, dark rim to lit highlight. */
#define GFX_TOMATO_FIRST 96
#define GFX_TOMATO_STEPS 16

/* Hue sweep for the palette band. 144 entries at two pixels each are exactly
*  the 288 pixels the band is wide, so every single entry is visible. */
#define GFX_SPECTRUM_FIRST 112
#define GFX_SPECTRUM_STEPS 144

/* A background colour of 0xFF means "leave the pixels alone", see vga.h. */
#define GFX_TRANSPARENT  0xFF

/* Layout of the picture. Three panels of 96 pixels with 8 pixel gutters fill
*  the 320 pixel width exactly. */
#define GFX_HEAD_H       27
#define GFX_PANEL_Y      34
#define GFX_PANEL_W      96
#define GFX_PANEL_H      110
#define GFX_PANEL1_X     8
#define GFX_PANEL2_X     112
#define GFX_PANEL3_X     216
#define GFX_LABEL_DY     98   /* label offset inside a panel */
#define GFX_BAND_X       16
#define GFX_BAND_Y       152
#define GFX_BAND_W       288
#define GFX_BAND_H       12
#define GFX_CAPTION_Y    168
#define GFX_FOOT_Y       176
#define GFX_FOOT_TEXT_Y  184

/* The tomato: centre, radius and the height its stem reaches above it. */
#define GFX_TOMATO_CX    56
#define GFX_TOMATO_CY    80
#define GFX_TOMATO_R     34

/* Size of the title, in whole font pixels per glyph pixel. On a framebuffer
*  it is multiplied by the same unit every other weight in the picture is,
*  see gfx_unit. */
#define GFX_TITLE_SCALE  3

/* What the line under the title says the mode offers. Mode 13h has 256
*  colours out of its DAC; the framebuffer has no palette and prints its
*  depth instead, so this number is only ever used on the one path. */
#define GFX_VGA_COLOURS  256

/* The buffer gfx_mode_text() builds into. "1024x768x32" and its terminator
*  are twelve bytes; the rest is headroom, because the two numbers come from
*  the surface at runtime and a stack buffer sized to exactly the mode that
*  happens to be on the screen is a buffer sized to today's boot. */
#define GFX_MODE_TEXT    24

/* gfx_enter() returns this rather than a vga_set_mode() code when the console
*  is on a framebuffer that fbdraw reports no surface for. It is not an error
*  from the mode switch -- there is no mode switch on that path, and taking
*  one would be the mistake -- so it must not be mistaken for one: -1 is what
*  vga_set_mode() itself returns for a mode it does not know. */
#define GFX_NO_SURFACE   (-2)

/* --- the graphics self-test --------------------------------------------- */

/* Where "gfx -t" writes its single pixel, and with which value. The colour is
*  deliberately none of 0, 1 or 15, so a read-back that only ever returns a
*  stuck value cannot pass by accident. */
#define GFX_TEST_X       100
#define GFX_TEST_Y       50
#define GFX_TEST_COLOUR  37

/* The clipping check. A fill that starts 40 pixels to the left of the screen
*  must appear from column 0 up to GFX_CLIP_X + GFX_CLIP_W - 1 and nowhere
*  else -- so the guard pixel one column further right has to survive it.
*
*  The second guard is the interesting one: it sits at the far right end of
*  the PREVIOUS row, which is precisely where the negative start column lands
*  when a drawing routine computes fb[y * 320 + x] without clipping first.
*  A wrapped row is invisible in a picture and obvious here. */
#define GFX_GUARD_X      60
#define GFX_GUARD_Y      60
#define GFX_GUARD_COLOUR 200
#define GFX_CLIP_X       (-40)
#define GFX_CLIP_W       100
#define GFX_CLIP_COLOUR  100

/* The colours the framebuffer half of the self-test paints its three test
*  indices with, and a fourth it recolours one of them to afterwards.
*
*  Full eight bit channels, because fbdraw_palette() takes 0..255 where the
*  DAC takes 0..63 -- see gfx_palette(). They are far apart so that a
*  mistranslated entry cannot pass by accident, and none of them is a grey,
*  so the last check can tell a repainted console from a framebuffer that
*  still holds the test picture. */
#define GFX_FB_TEST_R    0x20
#define GFX_FB_TEST_G    0xA0
#define GFX_FB_TEST_B    0xF0
#define GFX_FB_GUARD_R   0xF0
#define GFX_FB_GUARD_G   0x10
#define GFX_FB_GUARD_B   0x30
#define GFX_FB_CLIP_R    0x10
#define GFX_FB_CLIP_G    0xE0
#define GFX_FB_CLIP_B    0x40
#define GFX_FB_OTHER_R   0xC0
#define GFX_FB_OTHER_G   0xC0
#define GFX_FB_OTHER_B   0x10

/* The text screen is 80 by 25 cells of one character plus one attribute. */
#define GFX_TEXT_CELLS   (80 * 25)

/* Width of the label column of "gfx -i", counted from the start of the line
*  including the two leading spaces. The labels below carry their padding
*  literally, the way every other table in this file does -- printf() has no
*  field widths, so a "%-15s" is not available and would only hide where the
*  column actually is. */
#define GFX_INFO_LABEL   17

/* --- mouse ---------------------------------------------------------------
*
*  Column widths of the row "mouse" repaints while it runs, and of the header
*  over it. printf() has no field widths, so every field is padded by hand out
*  of ps_print_left(), fs_print_right_text(), mem_print_right() and
*  mouse_print_signed(), exactly as the "ps", "df", "arp" and "netstat" tables
*  are.
*
*  THE ROW HAS TO COME OUT THE SAME WIDTH EVERY TIME. It is rewritten in place
*  with a carriage return rather than a newline -- that is what makes it a live
*  display instead of a page of scrolling numbers -- and a carriage return only
*  moves the cursor back to the margin, erasing nothing. A row that shrank from
*  four digits to three would leave the fourth standing there. So every field
*  below is padded to its width and none is truncated to it, and the widths are
*  the ones the values cannot outgrow: a coordinate is clamped into the bounds
*  and a movement carries a sign, and five columns hold both at any screen size
*  this kernel can drive.
*
*  The counters are 32 bit and would want ten columns each. They get nine, and
*  a machine that has produced a billion packets pushes the row along instead
*  of losing a digit -- a display that has stopped lining up rather than one
*  that has started lying. It takes a fortnight of moving the mouse to get
*  there, and the alternative costs the row its position column.
*
*  2 + 13 + 2 + 13 + 2 + 7 + 4 * 9 = 75 columns, which leaves the eighty column
*  line intact and the cursor short of the margin -- so the row never wraps
*  onto a second line, which would leave half of it on the screen for good. */
#define MOUSE_COORD_WIDTH    5   /* one coordinate, its sign included      */
#define MOUSE_PAIR_WIDTH    13   /* "(nnnnn,nnnnn)": two of those, the
                                    brackets and the comma                 */
#define MOUSE_BTN_WIDTH      7   /* "LMR" and the gap to the next column   */
#define MOUSE_COUNT_WIDTH    9
#define MOUSE_GAP            2
#define MOUSE_ROW_WIDTH   (MOUSE_GAP + MOUSE_PAIR_WIDTH \
                           + MOUSE_GAP + MOUSE_PAIR_WIDTH \
                           + MOUSE_GAP + MOUSE_BTN_WIDTH \
                           + 4 * MOUSE_COUNT_WIDTH)

/* Width of the label column of "mouse -i", counted from the start of the line
*  including the two leading spaces -- the same idea as GFX_INFO_LABEL. */
#define MOUSE_INFO_LABEL    14

/* The text screen, and the size of the cell the font draws into it. Only used
*  to convert between the two: the pointer's field is cells times cell size,
*  and "mouse -i" divides back to say which cell the pointer is over. See the
*  comment above mouse_console_field() for why a text screen is measured in
*  pixels at all. */
#define MOUSE_TEXT_COLS     80
#define MOUSE_TEXT_ROWS     25
#define MOUSE_CELL_W         8
#define MOUSE_CELL_H        16

/* Upper bound on one wait in the live loop, in milliseconds. Not a deadline:
*  the loop around it sees to that. It is how often the keyboard is looked at,
*  and getch() carries the same number for a related reason -- see
*  mouse_wait_turn(). */
#define MOUSE_WAIT_MS      200

/* The largest field "mouse -b" accepts. Nothing this kernel can drive is
*  anywhere near it; it is here so that a typing mistake becomes a message
*  rather than a pointer somewhere off in a field of two billion pixels. */
#define MOUSE_FIELD_MAX   8192

/* The field "mouse -t" works in, and the numbers it pushes the pointer to.
*  A field of its own rather than the console's, so that the checks read the
*  same on every machine, and one no screen has exactly -- a clamp that
*  happened to land on the console size would prove nothing. MOUSE_TEST_OVER
*  is how far past a corner the pointer is pushed: comfortably more than one,
*  so an off-by-one clamp cannot be mistaken for a clamp that works. */
#define MOUSE_TEST_W       800
#define MOUSE_TEST_H       600
#define MOUSE_TEST_X       100
#define MOUSE_TEST_Y        50
#define MOUSE_TEST_OVER    100
#define MOUSE_SMALL_W      320
#define MOUSE_SMALL_H      200

/* --- network -------------------------------------------------------------
*
*  Byte order, once, because everything below depends on it: the addresses
*  that cross this interface -- net_ip(), net_configure(), ip_send(),
*  icmp_send_echo(), arp_cache_get() -- are HOST order 32 bit values, with
*  a.b.c.d stored as (a << 24) | (b << 16) | (c << 8) | d. Network order
*  belongs to the packed headers in net.h and nowhere else; net.c converts at
*  the edge with htonl(). net_parse_ip() and net_ip_text() are the two
*  directions of that host order form, and they are the only two places in
*  this file that know what a dotted quad looks like.
*
*  Text buffer sizes. There is no sprintf() here, so a value that has to be
*  padded into a column is written into a buffer of its own first and then
*  handed to ps_print_left() or fs_print_right_text() like any other string. */
#define NET_IP_TEXT      16   /* "255.255.255.255" and the terminator     */
#define NET_MAC_TEXT     18   /* "00:11:22:33:44:55" and the terminator   */
#define NET_HEX_TEXT      9   /* eight hex digits and the terminator      */
#define NET_CLASS_TEXT    6   /* "06:00" and the terminator               */

/* Width of the label column of "ifconfig", counted from the start of the
*  line including the two leading spaces -- the same idea as GFX_INFO_LABEL,
*  and for the same reason: printf() has no "%-15s". */
#define NET_INFO_LABEL   17

/* PCI class codes "lspci" names in words. Only the ones a machine this
*  kernel boots on actually shows are listed; anything else prints its
*  number and no name. */
#define PCI_CLASS_STORAGE  0x01
#define PCI_CLASS_NETWORK  0x02
#define PCI_CLASS_DISPLAY  0x03
#define PCI_CLASS_MULTIMEDIA 0x04
#define PCI_CLASS_MEMORY   0x05
#define PCI_CLASS_BRIDGE   0x06
#define PCI_CLASS_SERIAL   0x0C

/* --- usb -----------------------------------------------------------------
*
*  "lsusb" is the fourth command in this file that has to describe hardware
*  which may not be there, so it borrows the shape the network commands
*  established: a label column, then a table, then the paragraph that says
*  what an empty listing means. Same padding helpers, for the same reason --
*  printf() has no field widths.
*/

/* Width of the label column, two leading spaces included. The longest label
*  is "Last error:", eleven characters, so fifteen leaves two spaces after
*  every one of them. */
#define USB_INFO_LABEL   15

/* Text buffers, the same idea as NET_IP_TEXT: a value that has to be padded
*  into a column is written into a buffer of its own first. */
#define USB_ID_TEXT      10   /* "0627:0001" and the terminator          */
#define USB_CLASS_TEXT    9   /* "03:01:01" and the terminator           */

/* How long the frame number is watched for. Long enough that the reading is
*  not dominated by the millisecond the timer counts in -- two hundred frames
*  put the granularity at half a percent -- and short enough that nobody
*  notices the command pausing. See usb_show_frames() for why a rate is taken
*  at all rather than a single reading. */
#define USB_FRAME_SAMPLE_MS   200

/* What a running UHCI controller must read. A frame is one millisecond by
*  definition, so this is not a measurement of this machine but a property of
*  the bus, and the band around it is only there to absorb a sample the
*  scheduler interrupted. */
#define USB_FRAME_RATE_NOMINAL 1000
#define USB_FRAME_RATE_LOW      900
#define USB_FRAME_RATE_HIGH    1100

/* A USB host controller on the PCI bus is class 0x0C subclass 0x03 -- and
*  that pair says nothing about WHICH of the four incompatible interfaces it
*  is, which is the whole point of pci.h keeping the prog-if byte. These are
*  the four, and 0xFE, which is a device rather than a controller. */
#define USB_PCI_SUBCLASS  0x03
#define USB_PROGIF_UHCI   0x00
#define USB_PROGIF_OHCI   0x10
#define USB_PROGIF_EHCI   0x20
#define USB_PROGIF_XHCI   0x30
#define USB_PROGIF_DEV    0xFE

/* The class triples worth spelling out, and they are the two classes this
*  stack exists for. A HID interface with subclass 1 speaks the boot protocol,
*  which is the fixed report format a BIOS can read without parsing anything,
*  and protocol 1 and 2 are the only two there are: keyboard and mouse. Mass
*  storage subclass 6 is the SCSI command set and protocol 0x50 is bulk-only
*  transport, which together are what every USB disk made since 2000 is. */
#define USB_HID_SUB_BOOT       0x01
#define USB_HID_PROTO_KEYBOARD 0x01
#define USB_HID_PROTO_MOUSE    0x02
#define USB_MSC_SUB_SCSI       0x06
#define USB_MSC_PROTO_BULK     0x50

/* --- what the bootloader reported ----------------------------------------
*
*  kernel.c owns this record: it reads the framebuffer fields out of the
*  multiboot info once, at boot, and hands them out through these accessors.
*  There is no framebuffer.h yet -- the comment above framebuffer_init() in
*  kernel.c says why, and says that a user declares what it needs until there
*  is one. This is that declaration.
*
*  The values are what the BOOTLOADER said. Whether the framebuffer console
*  is actually driving the screen is a different question and is asked of
*  fbcon.h, which is why "gfx -i" prints both. */
extern uint32_t fb_base(void);           /* physical base, 0 = none reported */
extern uint32_t fb_pitch_bytes(void);    /* bytes per row, NOT width * bpp/8 */
extern uint32_t fb_pixel_width(void);
extern uint32_t fb_pixel_height(void);
extern uint32_t fb_bits_per_pixel(void);
extern uint32_t fb_kind(void);           /* MULTIBOOT_FRAMEBUFFER_*          */

/* 0 when "nogui" was on the kernel command line -- see kernel.c. Declared
*  here for the same reason as the five above. */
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
void processes(char *cmd);
void diskfree(char *cmd);
void graphics(char *cmd);
void listpci(char *cmd);
void listusb(char *cmd);
void mousepointer(char *cmd);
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

static void fs_print_right_text(const char *text, int width);
static int  fs_drives_found(void);
static void fs_explain_unmounted(void);
static void fs_df(void);

static int  run_name_char(char c);
static char run_upper(char c);
static const char *run_path(const char *word);
static const char *run_arguments(char *cmd);
static void run_wait(int pid, const char *name);
static void run_not_found(const char *word, const char *path);
static void run_program(const char *word, char *cmd);
static void run_autostart(const char *line);
static void help_programs(void);

static void gfx_statusbar_hold(void);
static void gfx_statusbar_release(void);
static void gfx_text_store(void);
static void gfx_text_recall(void);
static void gfx_pick_surface(void);
static int  gfx_enter(void);
static int  gfx_leave(void);
static int  gfx_sx(int value);
static int  gfx_sy(int value);
static int  gfx_fit_scale(int chars, int width, int most);
static void gfx_palette(uint8_t index, uint8_t r, uint8_t g, uint8_t b);
static void gfx_setup_palette(void);
static void gfx_char_scaled(int x, int y, char c, int scale, uint8_t colour);
static void gfx_string_scaled(int x, int y, const char *s, int scale,
                              uint8_t colour);
static void gfx_text(int x, int y, const char *s, int scale, uint8_t colour);
static void gfx_text_centred(int cx, int y, const char *s, int scale,
                             uint8_t colour);
static void gfx_text_clamped(int x, int y, const char *s, int scale,
                             int right, uint8_t colour);
static void gfx_frame(int x, int y, int w, int h, int thick, uint8_t colour);
static void gfx_thick_line(int x0, int y0, int x1, int y1, int thick,
                           uint8_t colour);
static void gfx_ring(int cx, int cy, int radius, int thick, uint8_t colour);
static void gfx_mode_text(char *out);
static void gfx_panel(int x, const char *label, int scale);
static void gfx_draw_picture(void);
static void gfx_show(void);
static uint32_t gfx_fb_read(int x, int y);
static void gfx_selftest_vga(void);
static void gfx_selftest_fb(void);
static void gfx_selftest(void);
static void gfx_check(int ok);
static const char *gfx_mode_kind(void);
static void gfx_info_label(const char *label);
static void gfx_show_mode(void);

static void mouse_console_field(int *w, int *h);
static void mouse_apply_field(void);
static const char *mouse_field_text(void);
static void mouse_print_signed(int value, int width, int plus);
static void mouse_print_pair(int a, int b, int plus);
static void mouse_button_text(int buttons, char *text);
static const char *mouse_button_name(int mask);
static void mouse_row_header(void);
static void mouse_row(int x, int y, int dx, int dy, int buttons);
static void mouse_clear_row(void);
static void mouse_info_label(const char *label);
static void mouse_explain_absent(void);
static void mouse_explain_counters(uint32_t resyncs, uint32_t overflows,
                                   uint32_t dropped);
static void mouse_show_counters(void);
static void mouse_show_status(void);
static void mouse_print_event(const mouse_event *ev, int *presses,
                              int *releases);
static void mouse_wait_turn(uint32_t seen);
static void mouse_live(void);
static void mouse_set_field(char *cmd);
static void mouse_check(int ok);
static void mouse_selftest(void);

static void net_hex_text(uint32_t value, int digits, char *text);
static const char *net_class_name(uint8_t class_code, uint8_t subclass);
static uint16_t net_pci_io_base(const pci_device *dev);
static void net_show_pci(void);
static unsigned long net_irq_save(void);
static void net_irq_restore(unsigned long flags);
static void shell_command_starts(void);
static int  shell_screen_taken(const char *word);




static char *net_put_uint(char *p, uint32_t value);

static void usb_info_label(const char *label);
static const char *usb_speed_text(int speed);
static const char *usb_endpoint_type_text(uint8_t type);
static const char *usb_class_text(uint8_t iface_class, uint8_t subclass,
                                  uint8_t protocol);
static const char *usb_hc_kind_text(uint8_t prog_if);
static int  usb_uhci_on_bus(void);
static int  usb_show_hc_on_bus(void);
static void usb_explain_layering(void);
static void usb_explain_absent(void);
static void usb_show_frames(void);
static void usb_show_endpoints(const usb_device *dev);
static void usb_show_storage_line(const usb_device *dev);
static void usb_show_devices(void);
static void usb_show_counters(void);
static void usb_show_bus(void);

/* Self-test counters, maintained by mem_check(). */
static int mem_tests_run = 0;
static int mem_tests_ok = 0;

/* The same for page_check(). */
static int page_tests_run = 0;
static int page_tests_ok = 0;

/* And for user_check(). */
static int user_tests_run = 0;
static int user_tests_ok = 0;

/* And for gfx_check(). */
static int gfx_tests_run = 0;
static int gfx_tests_ok = 0;

/* The pid of the status bar task, so the graphics commands can hold it while
*  the screen does not belong to the console -- see gfx_statusbar_hold().
*  Negative until main() has created the task. */
static int statusbar_pid = -1;

/* Copy of the visible text screen, taken before the mode switch and written
*  back after it. Mode 13h and text mode share the same video RAM, and the
*  framebuffer covers what the characters and attributes are stored in, so
*  drawing a picture wipes the console -- see gfx_text_store(). */
static unsigned short gfx_text_page[GFX_TEXT_CELLS];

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

	/* The pid is kept: "gfx" suspends this task for the duration of the
	   picture, because the bar writes straight into the text screen and the
	   screen is not a text screen while the picture is up. */
	statusbar_pid = taskmgr_add_task( update_infobar, "Statusbar Update Task", TASK_PRIORITY_HIGH );
	taskmgr_task_start(statusbar_pid);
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
		else if(strcmp(word, "ps") == 0) processes(cmd);
		else if(strcmp(word, "df") == 0) diskfree(cmd);
		else if(strcmp(word, "gfx") == 0)
		{
			if(!shell_screen_taken(word)) graphics(cmd);
		}
		else if(strcmp(word, "lspci") == 0) listpci(cmd);
		else if(strcmp(word, "lsusb") == 0) listusb(cmd);
		else if(strcmp(word, "mouse") == 0)
		{
			if(!shell_screen_taken(word)) mousepointer(cmd);
		}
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

/* "ps": the task table, printed by the task manager -- tasks.c owns the
*  table and nothing exports it yet.
*
*  Until v0.9 this also listed the boot modules and what "exec" had started
*  from them. The modules are gone (every program is a file in /BIN), and
*  "exec" went with them: typing a program's name runs it. */
void processes(char *cmd)
{
	if(prmc(cmd) != 0)
	{
		printf("Syntax: ps\n");
		printf("\t          List the running tasks\n");
		return;
	}

	taskmgr_list_tasks();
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

/* Prints text right-aligned in a field of the given width -- the counterpart
*  to ps_print_left(), and the same idea as mem_print_right() for numbers.
*  It exists because the size column is not always a number: a directory has
*  no size of its own, and the header carries a word, and both have to line up
*  over the digits below them. Text longer than the field is cut short rather
*  than pushing the row out of line. */
static void fs_print_right_text(const char *text, int width)
{
	int len;
	int i;

	len = (int)strlen(text);
	if(len > width) len = width;

	for(i = len; i < width; i++)
	{
		putch(' ');
	}

	for(i = 0; i < len; i++)
	{
		putch((unsigned char)text[i]);
	}
}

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

/* "df": the state of the mount and of the drives underneath it.
*
*  This is the command one runs when something does not work, so it prints
*  both halves even when the upper one is missing: a filesystem that is not
*  mounted still leaves the question of whether a disk was found at all, and
*  that answer lives in the ATA driver. */
static void fs_df(void)
{
	const char *label;
	uint32_t total_kib;
	uint32_t avail_kib;
	uint32_t sectors;
	int drives;
	int drive;

	printf("Filesystem:\n");

	if(!fat_mounted())
	{
		printf("  Nothing is mounted -- no path can be read.\n");
	} else {
		/* Kibibytes from fat.h now, and the second column is MiB rather
		*  than KiB: the byte figure the first column used to carry cannot
		*  be formed at all once a volume passes 4 GiB, which is the case
		*  FAT32 exists for. The columns and their widths are unchanged, so
		*  the three rows still line up under each other. */
		total_kib = fat_total_kib();
		avail_kib = fat_free_kib();
		label = fat_label();

		printf("  Type:          %s\n", fat_type());
		printf("  Label:         %s\n", label[0] == EOS ? "(none)" : label);

		printf("  Total:   ");
		mem_print_right(total_kib, 12);
		printf(" KiB (");
		mem_print_right(total_kib / 1024, 8);
		printf(" MiB)\n");

		printf("  Used:    ");
		mem_print_right(total_kib - avail_kib, 12);
		printf(" KiB (");
		mem_print_right((total_kib - avail_kib) / 1024, 8);
		printf(" MiB)\n");

		printf("  Free:    ");
		mem_print_right(avail_kib, 12);
		printf(" KiB (");
		mem_print_right(avail_kib / 1024, 8);
		printf(" MiB)\n");

		printf("  Cluster size:  %u bytes\n", (int)fat_cluster_bytes());
	}

	printf("\n");
	printf("Drives the ATA driver found:\n");

	drives = fs_drives_found();

	if(drives == 0)
	{
		printf("  None. Either no controller answered or nothing is attached\n");
		printf("  to it -- booting without a disk is a normal case here.\n");

		/* The driver's own account of the last failure, if it had one. A
		   probe that simply found nothing leaves this empty. */
		if(ata_last_error()[0] != EOS)
		{
			printf("  Last error: %s\n", ata_last_error());
		}
		return;
	}

	printf("  Nr  ");
	ps_print_left("Model", DF_MODEL_WIDTH);
	fs_print_right_text("Sectors", 10);
	fs_print_right_text("MiB", 11);
	printf("\n");

	for(drive = 0; drive < ATA_MAX_DRIVES; drive++)
	{
		if(!ata_present(drive)) continue;

		sectors = ata_sectors(drive);

		printf("  ");
		mem_print_right((uint32_t)drive, 2);
		printf("  ");
		ps_print_left(ata_model(drive), DF_MODEL_WIDTH);
		mem_print_right(sectors, 10);

		/* Divided rather than multiplied: sectors * 512 overflows 32 bits
		   at 8 GiB, and a drive that large is entirely plausible. */
		mem_print_right(sectors / (1024 * 1024 / ATA_SECTOR_SIZE), 11);
		printf("\n");
	}
}

void diskfree(char *cmd)
{
	if(prmc(cmd) != 0)
	{
		printf("Syntax: df\n");
		printf("\t          Show the mounted filesystem and the drives found\n");
		return;
	}

	fs_df();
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

/* --- gfx ----------------------------------------------------------------
*
*  Two surfaces, one picture.
*
*  A machine that booted into text mode has no graphics mode until this
*  command makes one: vga_set_mode() programs the registers, 320x200x256
*  appears, and it goes away again afterwards. A machine that booted with
*  "make run-bootdisk" is already in a graphics mode -- a 1024x768 linear
*  framebuffer our own stage 2 negotiated -- and that one must NOT be
*  switched to mode 13h. VBE is a real mode BIOS interface, so the switch
*  would be one way: nothing in protected mode can put 1024x768 back. See
*  the header comment of fbdraw.h, which is the contract for drawing into
*  the framebuffer that is already there.
*
*  So the command asks fbcon_active() which machine it is on and paints
*  through the matching surface. Everything below the surface -- the layout,
*  the palette, every shape of the picture -- exists once.
*
*  What leaving the console costs, and how this section pays for it.
*
*  1. Mode 13h destroys the console. The video RAM is one memory: the
*     framebuffer at 0xA0000 is chained across all four planes, so the first
*     eight thousand pixels of the picture land on exactly the bytes that
*     hold the characters and the attributes of the 80x25 screen.
*     vga_set_mode() saves and restores the font (see vga.h), which is a
*     different plane and a different problem; the visible text is this
*     file's to keep, so gfx_text_store() takes a copy of the 2000 cells
*     before the switch and gfx_text_recall() writes it back after.
*
*     The framebuffer path has the same problem and a better answer. The
*     picture covers the console because there is only one screen, but
*     fbcon keeps a shadow buffer of every character it ever printed, so
*     nothing has to be copied out first: fbcon_repaint() draws the console
*     back from that buffer. gfx_leave() calls it, and the console returns
*     with its scrollback and its cursor.
*
*  2. The status bar task keeps running, and on the framebuffer it would
*     draw straight into the picture -- its output goes through fbcon like
*     any other printing. In mode 13h it is harmless by accident: it writes
*     80 cells into 0xB8000, which is not part of the 64 KiB window mode 13h
*     maps, so the hardware discards them. Harmless by accident is not a
*     reason to leave it running, and on the other path it is not harmless
*     at all, so the task is suspended for the duration on BOTH paths and
*     started again afterwards. It repaints itself within ten ticks.
*
*  3. The same trap catches printf(), on both paths and for two different
*     reasons: in mode 13h the characters are thrown away by the hardware
*     while the console cursor still advances and scrolls the screen the
*     copy in gfx_text_page[] no longer matches, and on the framebuffer they
*     land in the middle of the picture and scroll fbcon's shadow buffer, so
*     that what comes back is not what was there. Neither half of this
*     section prints a single character while the picture is up: the
*     self-tests collect their results in local variables and report once the
*     console is back. */

/* The drawing surface, as a table of the primitives vga.h and fbdraw.h both
*  offer. The two headers were written to mirror each other down to the
*  argument order and to taking a palette INDEX rather than an RGB triple, so
*  these nine signatures are identical on both sides and the table can hold
*  either set unchanged.
*
*  A table rather than nine wrapper functions, because a wrapper would be
*  nine bodies that each say the same "if framebuffer, else" -- nine places
*  to forget one. Here the choice is made once, in gfx_pick_surface(), and
*  everything above it simply draws. Two things are deliberately NOT in the
*  table: the palette and the text, because they are the only two calls whose
*  arguments actually differ between the paths, and gfx_palette() and
*  gfx_text() adapt them in one place each. */
typedef struct
{
	void (*clear)(uint8_t colour);
	void (*pixel)(int x, int y, uint8_t colour);
	void (*hline)(int x, int y, int len, uint8_t colour);
	void (*vline)(int x, int y, int len, uint8_t colour);
	void (*line)(int x0, int y0, int x1, int y1, uint8_t colour);
	void (*rect)(int x, int y, int w, int h, uint8_t colour);
	void (*fill)(int x, int y, int w, int h, uint8_t colour);
	void (*circle)(int cx, int cy, int radius, uint8_t colour);
	void (*disc)(int cx, int cy, int radius, uint8_t colour);
} gfx_surface;

static const gfx_surface gfx_vga_ops =
{
	vga_clear, vga_pixel, vga_hline, vga_vline,
	vga_line, vga_rect, vga_fill, vga_circle, vga_disc
};

static const gfx_surface gfx_fb_ops =
{
	fbdraw_clear, fbdraw_pixel, fbdraw_hline, fbdraw_vline,
	fbdraw_line, fbdraw_rect, fbdraw_fill, fbdraw_circle, fbdraw_disc
};

/* The surface in use and its geometry, all set by gfx_pick_surface(). The
*  defaults are mode 13h, which is what a machine without a framebuffer has
*  and the only thing that is true before anything has been asked. */
static const gfx_surface *gfx_surf = &gfx_vga_ops;
static int gfx_on_fb = 0;
static int gfx_w = VGA_WIDTH;
static int gfx_h = VGA_HEIGHT;

/* Line weights and text sizes are multiples of this rather than fixed pixel
*  counts, so a feature keeps its visual weight instead of thinning to a hair
*  as the surface grows. One at 320x200, two at 640x480 and 800x600, three at
*  1024x768 -- see gfx_pick_surface(). */
static int gfx_unit = 1;

/* Suspends the status bar task, if there is one. taskmgr_task_suspend()
*  complains about pid 0 -- the system task -- so the check is for a pid that
*  is really the bar's. */
static void gfx_statusbar_hold(void)
{
	if(statusbar_pid > 0)
	{
		taskmgr_task_suspend(statusbar_pid);
	}
}

static void gfx_statusbar_release(void)
{
	if(statusbar_pid > 0)
	{
		taskmgr_task_start(statusbar_pid);
	}
}

/* Takes the copy of the visible text screen. Read through the direct mapping
*  like every other access to that buffer in the kernel. Only the mode 13h
*  path needs this; the framebuffer path has fbcon's shadow buffer. */
static void gfx_text_store(void)
{
	volatile unsigned short *screen;
	int i;

	screen = (volatile unsigned short *)PAGE_VGA_TEXT;

	for(i = 0; i < GFX_TEXT_CELLS; i++)
	{
		gfx_text_page[i] = screen[i];
	}
}

/* Writes the copy back. Only meaningful in text mode -- in mode 13h the
*  writes would go nowhere, see the section comment. */
static void gfx_text_recall(void)
{
	volatile unsigned short *screen;
	int i;

	screen = (volatile unsigned short *)PAGE_VGA_TEXT;

	for(i = 0; i < GFX_TEXT_CELLS; i++)
	{
		screen[i] = gfx_text_page[i];
	}
}

/* Decides which surface this machine has and records its geometry. Called
*  before anything is drawn and before "gfx -i" reports, so both answer from
*  the same place.
*
*  fbcon_active() is the question, not fb_base(): what matters is whether the
*  screen the user is looking at is a framebuffer, and that is the decision
*  fbcon_activate() made, not what the bootloader reported. A mode that was
*  reported and then not taken over leaves the VGA text console in charge,
*  and mode 13h is then both available and correct.
*
*  Nothing is assumed about the size. fbdraw_width() and fbdraw_height()
*  report the surface that boot actually negotiated, and 800x600 and 640x480
*  come out of that negotiation just as readily as 1024x768. */
static void gfx_pick_surface(void)
{
	gfx_on_fb = (fbcon_active() && fbdraw_available());

	if(gfx_on_fb)
	{
		gfx_surf = &gfx_fb_ops;
		gfx_w = fbdraw_width();
		gfx_h = fbdraw_height();
	} else {
		gfx_surf = &gfx_vga_ops;
		gfx_w = VGA_WIDTH;
		gfx_h = VGA_HEIGHT;
	}

	gfx_unit = gfx_w / VGA_WIDTH;
	if(gfx_unit < 1) gfx_unit = 1;
}

/* Everything that has to happen before the first pixel: the surface is
*  chosen, nothing else may write to the screen, and whatever the screen
*  holds has to be recoverable. Returns 0 on success, and on failure leaves
*  the system exactly as it was found.
*
*  The framebuffer path has no mode to enter -- the mode is already there,
*  which is the whole point -- so there is nothing here that can fail on it.
*  The one case it refuses is a framebuffer console whose fbdraw reports no
*  surface: falling back to mode 13h there would be the exact mistake
*  fbdraw.h warns about, a switch away from a mode nothing can switch back
*  to. Drawing nothing is the only safe answer. */
static int gfx_enter(void)
{
	int rc;

	if(fbcon_active() && !fbdraw_available())
	{
		return GFX_NO_SURFACE;
	}

	gfx_pick_surface();
	gfx_statusbar_hold();

	if(gfx_on_fb)
	{
		return 0;
	}

	gfx_text_store();

	rc = vga_set_mode(VGA_MODE_GRAPHICS);

	if(rc != 0)
	{
		gfx_statusbar_release();
	}

	return rc;
}

/* And the way back. On the framebuffer that is fbcon_repaint(), which draws
*  the console -- text, colours and cursor -- back out of the shadow buffer
*  that was being kept all along; no mode is touched, because none was. In
*  mode 13h it is the mode first and the saved cells after, because the
*  console buffer can only be written once it is a console buffer again. */
static int gfx_leave(void)
{
	int rc;

	if(gfx_on_fb)
	{
		fbcon_repaint();
		gfx_statusbar_release();
		return 0;
	}

	rc = vga_set_mode(VGA_MODE_TEXT);
	gfx_text_recall();
	gfx_statusbar_release();

	return rc;
}

/* --- the layout ----------------------------------------------------------
*
*  Every GFX_* position and size in the constants at the top of this file is
*  a number in a 320x200 reference layout, and these two turn one into a
*  position on the surface actually in use. At 320x200 they are the identity,
*  which is what keeps the mode 13h picture exactly the picture it was.
*
*  Why scale the LAYOUT and not the picture. Blowing a finished 320x200 image
*  up by three would put a 960x600 postage stamp on a 1024x768 screen with a
*  64 by 168 pixel dead margin, and every circle and every line in it would
*  be three pixels wide because it was one pixel wide before. Deriving each
*  position from the surface instead fills the screen, uses the mode's own
*  aspect ratio -- 4:3 here, where mode 13h is 16:10 -- and draws every shape
*  at the resolution the surface really has, which is the only way a picture
*  can show what the mode can do rather than what mode 13h could do. It is
*  also the only version that works at all on the other two sizes the boot
*  negotiation can produce: an integer factor of three is wrong for 800x600
*  and wrong again for 640x480, and there is no factor that is right for all
*  three.
*
*  Horizontal and vertical are scaled separately because the aspect ratios
*  differ. Anything radial -- a circle's radius, an offset from a centre --
*  goes through gfx_sx(), since the horizontal ratio is the smaller of the
*  two on every mode the bootloader can set, so a circle sized by it stays
*  inside the box that was drawn for it. */
static int gfx_sx(int value)
{
	return (value * gfx_w) / VGA_WIDTH;
}

static int gfx_sy(int value)
{
	return (value * gfx_h) / VGA_HEIGHT;
}

/* The largest text scale in 1..most at which a string of that many
*  characters still fits into width pixels. The reference layout was drawn
*  around strings of a known length at scale 1; on a wider surface the
*  strings are not only bigger but sometimes different -- "fbdraw_circle" is
*  three characters longer than "vga_circle" -- so the size that fits is
*  worked out rather than assumed. Never returns less than 1: a label that
*  overhangs its panel is bad, a label that is not drawn at all is worse. */
static int gfx_fit_scale(int chars, int width, int most)
{
	int scale;

	for(scale = most; scale > 1; scale--)
	{
		if(chars * FONT_WIDTH * scale <= width) break;
	}

	return scale;
}

/* One palette entry into whichever surface is in use.
*
*  The components are the DAC's six bits, 0..63, because that is what mode
*  13h can store and there is no point in carrying precision one of the two
*  paths has to throw away. fbdraw_palette() takes full 0..255 channels --
*  it has no DAC, it fills a translation table -- so the six bits are spread
*  over eight here, the usual way: the top two bits repeated into the bottom,
*  so 63 becomes 255 and 0 stays 0 rather than 63 becoming 252.
*
*  The other difference is one of timing and is why every caller must set the
*  palette BEFORE it draws. In mode 13h the screen holds indices, so changing
*  an entry changes pixels that are already on it; on the framebuffer the
*  translation happened when the pixel was written and changing the entry
*  afterwards does nothing. gfx -t checks exactly that.
*
*  Indices 0..15 are left alone on both paths, and for a reason that only
*  applies to one of them: the DAC is one piece of hardware shared with text
*  mode, so a vga_palette(1, ...) here would come back as a shell whose blue
*  is no longer blue, long after the mode switch is over. fbdraw's table is
*  private and could not do that -- but the picture is one picture and its
*  colours are one set of indices, so the rule is kept on both. */
static void gfx_palette(uint8_t index, uint8_t r, uint8_t g, uint8_t b)
{
	if(gfx_on_fb)
	{
		fbdraw_palette(index,
		               (uint8_t)((r << 2) | (r >> 4)),
		               (uint8_t)((g << 2) | (g >> 4)),
		               (uint8_t)((b << 2) | (b >> 4)));
	} else {
		vga_palette(index, r, g, b);
	}
}

/* Loads the palette the picture is painted with. Three ramps and a handful of
*  named colours, all of them at index 16 and above. */
static void gfx_setup_palette(void)
{
	int i;
	int pos;
	int region;
	int f;
	int r;
	int g;
	int b;

	gfx_palette(GFX_BLACK,      0,  0,  0);
	gfx_palette(GFX_WHITE,     63, 63, 63);
	gfx_palette(GFX_TEXT,      44, 46, 54);
	gfx_palette(GFX_AMBER,     63, 46, 12);
	gfx_palette(GFX_SHADOW,     6,  5, 12);
	gfx_palette(GFX_FRAME,     26, 30, 46);
	gfx_palette(GFX_PANEL,      8,  9, 20);
	gfx_palette(GFX_LEAF,      26, 50, 22);
	gfx_palette(GFX_LEAF_DARK, 12, 32, 14);
	gfx_palette(GFX_STEM,      18, 40, 16);

	/* The background: night blue at the top, warming towards the bottom.
	   All integer -- there is no floating point in this kernel, and a ramp
	   never needs any: the step is start + i * span / steps. */
	for(i = 0; i < GFX_SKY_STEPS; i++)
	{
		gfx_palette((uint8_t)(GFX_SKY_FIRST + i),
		            (uint8_t)(3 + (i * 18) / GFX_SKY_STEPS),
		            (uint8_t)(4 + (i * 10) / GFX_SKY_STEPS),
		            (uint8_t)(12 + (i * 14) / GFX_SKY_STEPS));
	}

	/* The tomato, from a nearly black rim to a lit skin. */
	for(i = 0; i < GFX_TOMATO_STEPS; i++)
	{
		gfx_palette((uint8_t)(GFX_TOMATO_FIRST + i),
		            (uint8_t)(22 + (i * 41) / (GFX_TOMATO_STEPS - 1)),
		            (uint8_t)(2 + (i * 40) / (GFX_TOMATO_STEPS - 1)),
		            (uint8_t)(2 + (i * 32) / (GFX_TOMATO_STEPS - 1)));
	}

	/* A full turn of hue at full saturation, done the way a hue really is
	   defined: six sectors of 64 steps, in each of which one channel rises
	   or falls while the other two stand still. pos runs 0..383 over the
	   whole sweep, the sector is pos / 64 and the position inside it
	   pos % 64 -- no trigonometry and no fractions anywhere. */
	for(i = 0; i < GFX_SPECTRUM_STEPS; i++)
	{
		pos = (i * 384) / GFX_SPECTRUM_STEPS;
		region = pos / 64;
		f = pos % 64;

		switch(region)
		{
			case 0:  r = 63;     g = f;      b = 0;      break;
			case 1:  r = 63 - f; g = 63;     b = 0;      break;
			case 2:  r = 0;      g = 63;     b = f;      break;
			case 3:  r = 0;      g = 63 - f; b = 63;     break;
			case 4:  r = f;      g = 0;      b = 63;     break;
			default: r = 63;     g = 0;      b = 63 - f; break;
		}

		gfx_palette((uint8_t)(GFX_SPECTRUM_FIRST + i),
		            (uint8_t)r, (uint8_t)g, (uint8_t)b);
	}
}

/* One glyph of the built-in font, blown up by an integer factor. The font is
*  part of the contract in vga.h -- one byte per row, most significant bit
*  leftmost -- so a set bit simply becomes a scale by scale block. This is
*  what the mode 13h path draws text with; vga_string() has no scale of its
*  own, and at scale 1 this produces exactly what it would have. */
static void gfx_char_scaled(int x, int y, char c, int scale, uint8_t colour)
{
	unsigned char index;
	unsigned char bits;
	int row;
	int col;

	index = (unsigned char)c;
	if(index >= 128) return;

	for(row = 0; row < FONT_HEIGHT; row++)
	{
		bits = font8x8[index][row];

		for(col = 0; col < FONT_WIDTH; col++)
		{
			if(bits & (0x80 >> col))
			{
				gfx_surf->fill(x + col * scale, y + row * scale,
				               scale, scale, colour);
			}
		}
	}
}

static void gfx_string_scaled(int x, int y, const char *s, int scale,
                              uint8_t colour)
{
	while(*s != EOS)
	{
		gfx_char_scaled(x, y, *s, scale, colour);
		x += FONT_WIDTH * scale;
		s++;
	}
}

/* A string on whichever surface is in use. The framebuffer has a scaled text
*  routine of its own and draws its glyphs a pixel at a time rather than as a
*  fill per pixel, which on a screen this size is the difference between a
*  caption and a wait; mode 13h has no scale in its API, so it goes through
*  the loop above. Both advance FONT_WIDTH * scale per glyph, which is what
*  the width calculations below rely on. */
static void gfx_text(int x, int y, const char *s, int scale, uint8_t colour)
{
	if(gfx_on_fb)
	{
		fbdraw_string(x, y, s, scale, colour);
	}
	else if(scale == 1)
	{
		/* vga_string() has no scale of its own, so it can only serve this
		   one case -- but it is the primitive the picture is there to show
		   off, and at scale 1 it draws exactly what the loop below would. */
		vga_string(x, y, s, colour, GFX_TRANSPARENT);
	} else {
		gfx_string_scaled(x, y, s, scale, colour);
	}
}

/* Draws a string so that its middle sits on cx. The same hand counting the
*  tables in this file do, only in pixels instead of columns. */
static void gfx_text_centred(int cx, int y, const char *s, int scale,
                             uint8_t colour)
{
	int width;

	width = (int)strlen(s) * FONT_WIDTH * scale;

	gfx_text(cx - width / 2, y, s, scale, colour);
}

/* Draws a string at x unless that would run it past right, in which case it
*  ends there instead. The reference positions were measured against strings
*  of a fixed length in a 320 pixel wide layout; the framebuffer path prints
*  its own resolution, which is a different number of characters, and a
*  header that overhangs the screen edge is not worth a second constant. */
static void gfx_text_clamped(int x, int y, const char *s, int scale,
                             int right, uint8_t colour)
{
	int width;

	width = (int)strlen(s) * FONT_WIDTH * scale;

	if(x + width > right) x = right - width;
	if(x < 0) x = 0;

	gfx_text(x, y, s, scale, colour);
}

/* An outline of a given thickness, drawn as nested rectangles. A rect is one
*  pixel thin on every surface, and one pixel on 1024x768 is a third of what
*  it was on 320x200 -- the frames would fade out exactly where the picture
*  got bigger. At thickness 1 this is the single rect it always was. */
static void gfx_frame(int x, int y, int w, int h, int thick, uint8_t colour)
{
	int i;

	for(i = 0; i < thick; i++)
	{
		gfx_surf->rect(x + i, y + i, w - 2 * i, h - 2 * i, colour);
	}
}

/* A line of a given thickness, as parallel Bresenham lines offset across the
*  direction it runs in: a shallow line is thickened downwards, a steep one
*  sideways, so the weight stays the same whichever way it points. */
static void gfx_thick_line(int x0, int y0, int x1, int y1, int thick,
                           uint8_t colour)
{
	int dx;
	int dy;
	int i;

	dx = (x1 > x0) ? (x1 - x0) : (x0 - x1);
	dy = (y1 > y0) ? (y1 - y0) : (y0 - y1);

	for(i = 0; i < thick; i++)
	{
		if(dx >= dy)
		{
			gfx_surf->line(x0, y0 + i, x1, y1 + i, colour);
		} else {
			gfx_surf->line(x0 + i, y0, x1 + i, y1, colour);
		}
	}
}

/* A ring of a given thickness, as concentric circles grown outwards from the
*  nominal radius. Same reason as gfx_frame(). */
static void gfx_ring(int cx, int cy, int radius, int thick, uint8_t colour)
{
	int i;

	for(i = 0; i < thick; i++)
	{
		gfx_surf->circle(cx, cy, radius + i, colour);
	}
}

/* One decimal number, no leading zeroes. net_put_byte() does this for the
*  four parts of an address and stops at 255, which is exactly right for a
*  dotted quad and not enough for a port. Returns the position after the
*  digits it wrote, so callers chain it the same way. */
static char *net_put_uint(char *p, uint32_t value)
{
	char digits[11];
	int n;

	/* Written out backwards and reversed, because the number of digits is
	   not known before the last division. */
	n = 0;
	do
	{
		digits[n] = (char)('0' + (int)(value % 10));
		n++;
		value = value / 10;
	} while(value != 0 && n < 11 - 1);

	while(n > 0)
	{
		n--;
		*p = digits[n];
		p++;
	}

	return p;
}

/* The line under the title: "320x200x256" in mode 13h, and the surface's own
*  numbers with its depth on the framebuffer, e.g. "1024x768x32". Built here
*  because there is no sprintf() in this kernel and printf() cannot be used
*  while the picture is up. */
static void gfx_mode_text(char *out)
{
	char *p;

	p = out;
	p = net_put_uint(p, (uint32_t)gfx_w);
	*p++ = 'x';
	p = net_put_uint(p, (uint32_t)gfx_h);
	*p++ = 'x';

	/* The last field is what the mode offers: mode 13h has 256 colours out
	   of a six bit DAC, the framebuffer has no palette at all and its depth
	   is the honest number to print. */
	p = net_put_uint(p, gfx_on_fb ? fbcon_bpp() : (uint32_t)GFX_VGA_COLOURS);

	*p = EOS;
}

/* The background and the outline of one of the three panels, with its label
*  centred along the bottom edge. */
static void gfx_panel(int x, const char *label, int scale)
{
	int y;
	int w;
	int h;

	y = gfx_sy(GFX_PANEL_Y);
	w = gfx_sx(GFX_PANEL_W);
	h = gfx_sy(GFX_PANEL_H);

	gfx_surf->fill(x, y, w, h, GFX_PANEL);
	gfx_frame(x, y, w, h, gfx_unit, GFX_FRAME);

	gfx_text_centred(x + w / 2, y + gfx_sy(GFX_LABEL_DY), label, scale,
	                 GFX_TEXT);
}

static void gfx_draw_picture(void)
{
	char mode_line[GFX_MODE_TEXT];
	const char *label1;
	const char *label2;
	const char *label3;
	const char *caption;
	const char *kind;
	const char *foot;
	int i;
	int t;
	int cx;
	int cy;
	int x0;
	int x1;
	int bx;
	int by;
	int bw;
	int bh;
	int margin;
	int right;
	int text_scale;
	int title_scale;
	int label_scale;

	/* The panels are labelled with the routines they demonstrate, which is
	   not the same set of routines on the two paths -- that is the point of
	   the label. The longest of the three decides the size all three are
	   drawn at, so they stay one size rather than one of them shrinking. */
	if(gfx_on_fb)
	{
		label1 = "fbdraw_disc";
		label2 = "fbdraw_line";
		label3 = "fbdraw_circle";
		caption = "Direct colour, 144-step hue sweep";
		kind = "VBE LFB";
	} else {
		label1 = "vga_disc";
		label2 = "vga_line";
		label3 = "vga_circle";
		caption = "256-colour DAC, 144-step hue sweep";
		kind = "MODE 13H";
	}

	foot = "Press any key to return to the shell";

	gfx_mode_text(mode_line);

	margin = gfx_sx(GFX_PANEL1_X);
	right = gfx_w - margin;

	text_scale = gfx_unit;
	title_scale = GFX_TITLE_SCALE * gfx_unit;
	label_scale = gfx_fit_scale((int)strlen(label3), gfx_sx(GFX_PANEL_W),
	                            gfx_unit);

	/* Background: one horizontal line per row, one palette entry per band.
	   64 entries over the height means each colour covers a few rows, which
	   at any of these sizes reads as a smooth wash. */
	for(i = 0; i < gfx_h; i++)
	{
		gfx_surf->hline(0, i, gfx_w,
		                (uint8_t)(GFX_SKY_FIRST + (i * GFX_SKY_STEPS) / gfx_h));
	}

	/* Header bar and the title, with a drop shadow behind it. */
	gfx_surf->fill(0, 0, gfx_w, gfx_sy(GFX_HEAD_H), GFX_PANEL);
	gfx_surf->fill(0, gfx_sy(GFX_HEAD_H), gfx_w, gfx_unit, GFX_AMBER);
	gfx_surf->fill(0, gfx_sy(GFX_HEAD_H) + gfx_unit, gfx_w, gfx_unit,
	               GFX_SHADOW);

	gfx_text(gfx_sx(13), gfx_sy(4), "TomatOS", title_scale, GFX_SHADOW);
	gfx_text(gfx_sx(11), gfx_sy(2), "TomatOS", title_scale, GFX_AMBER);

	gfx_text_clamped(gfx_sx(222), gfx_sy(5), mode_line, text_scale, right,
	                 GFX_TEXT);
	gfx_text_clamped(gfx_sx(246), gfx_sy(15), kind, text_scale, right,
	                 GFX_AMBER);

	/* --- panel 1: a shaded ball out of nested discs ---------------------
	   Each disc is a little smaller than the last and its centre moves up
	   and to the left, so the ramp lays itself down as light falling from
	   that corner. Sixteen steps cover the radius. */
	gfx_panel(margin, label1, label_scale);

	cx = gfx_sx(GFX_TOMATO_CX);
	cy = gfx_sy(GFX_TOMATO_CY);

	for(i = 0; i < GFX_TOMATO_STEPS; i++)
	{
		gfx_surf->disc(cx - gfx_sx(i / 2), cy - gfx_sx(i / 2),
		               gfx_sx(GFX_TOMATO_R - 2 * i),
		               (uint8_t)(GFX_TOMATO_FIRST + i));
	}

	gfx_ring(cx, cy, gfx_sx(GFX_TOMATO_R), gfx_unit, GFX_TOMATO_FIRST);
	gfx_surf->disc(cx - gfx_sx(12), cy - gfx_sx(12), gfx_sx(3), GFX_WHITE);

	/* Stem and calyx on top of the finished ball. Every leaf is drawn as a
	   band of lines rather than one, because a single Bresenham line is one
	   pixel thin and disappears against the skin at this size. */
	gfx_surf->fill(cx, cy - gfx_sx(44), gfx_unit, gfx_sx(14), GFX_STEM);
	gfx_surf->fill(cx + gfx_unit, cy - gfx_sx(44), gfx_unit, gfx_sx(14),
	               GFX_LEAF_DARK);
	gfx_surf->disc(cx, cy - gfx_sx(30), gfx_sx(6), GFX_LEAF_DARK);

	for(i = 0; i < 2 * gfx_unit; i++)
	{
		gfx_surf->line(cx, cy - gfx_sx(30) + i,
		               cx - gfx_sx(15), cy - gfx_sx(36) + i, GFX_LEAF);
		gfx_surf->line(cx, cy - gfx_sx(30) + i,
		               cx + gfx_sx(15), cy - gfx_sx(36) + i, GFX_LEAF);
		gfx_surf->line(cx, cy - gfx_sx(30) + i,
		               cx - gfx_sx(11), cy - gfx_sx(21) + i, GFX_LEAF);
		gfx_surf->line(cx, cy - gfx_sx(30) + i,
		               cx + gfx_sx(11), cy - gfx_sx(21) + i, GFX_LEAF);
	}

	/* --- panel 2: a fan of lines and a pair of rectangles ---------------
	   The fan starts in one corner and ends on the opposite two edges, so
	   the slopes run from steeper than vertical round to shallower than
	   horizontal -- every case a line routine has to get right. */
	gfx_panel(gfx_sx(GFX_PANEL2_X), label2, label_scale);

	for(i = 0; i < 9; i++)
	{
		gfx_thick_line(gfx_sx(118), gfx_sy(100),
		               gfx_sx(118 + i * 11), gfx_sy(40), gfx_unit,
		               (uint8_t)(GFX_SPECTRUM_FIRST + i * 16));
	}

	for(i = 1; i < 6; i++)
	{
		gfx_thick_line(gfx_sx(118), gfx_sy(100),
		               gfx_sx(206), gfx_sy(40 + i * 11), gfx_unit,
		               (uint8_t)(GFX_SPECTRUM_FIRST + GFX_SPECTRUM_STEPS
		                         - i * 16));
	}

	/* Filled next to outlined, the same size, so the difference between a
	   fill and a rect is there to be seen. */
	gfx_surf->fill(gfx_sx(122), gfx_sy(106), gfx_sx(36), gfx_sy(16),
	               GFX_AMBER);
	gfx_frame(gfx_sx(166), gfx_sy(106), gfx_sx(36), gfx_sy(16), gfx_unit,
	          GFX_WHITE);

	/* --- panel 3: rings and discs --------------------------------------- */
	gfx_panel(gfx_sx(GFX_PANEL3_X), label3, label_scale);

	for(i = 5; i >= 1; i--)
	{
		gfx_ring(gfx_sx(264), gfx_sy(74), gfx_sx(i * 6), gfx_unit,
		         (uint8_t)(GFX_SPECTRUM_FIRST + (5 - i) * 28));
	}

	for(i = 0; i < 3; i++)
	{
		gfx_surf->disc(gfx_sx(240 + i * 24), gfx_sy(114), gfx_sx(8),
		               (uint8_t)(GFX_SPECTRUM_FIRST + 20 + i * 44));
	}

	/* --- the palette band ------------------------------------------------
	   144 entries, framed, tiled across the band so that the last one ends
	   exactly on its right edge whatever the band is wide -- at 320 that
	   comes out at the two pixels each it always was. This is the part that
	   shows at a glance that there really are more than sixteen colours. */
	bx = gfx_sx(GFX_BAND_X);
	by = gfx_sy(GFX_BAND_Y);
	bw = gfx_sx(GFX_BAND_W);
	bh = gfx_sy(GFX_BAND_H);

	gfx_frame(bx - gfx_unit, by - gfx_unit, bw + 2 * gfx_unit,
	          bh + 2 * gfx_unit, gfx_unit, GFX_FRAME);

	for(i = 0; i < GFX_SPECTRUM_STEPS; i++)
	{
		x0 = bx + (i * bw) / GFX_SPECTRUM_STEPS;
		x1 = bx + ((i + 1) * bw) / GFX_SPECTRUM_STEPS;

		gfx_surf->fill(x0, by, x1 - x0, bh,
		               (uint8_t)(GFX_SPECTRUM_FIRST + i));
	}

	t = gfx_fit_scale((int)strlen(caption), gfx_w - 2 * margin, gfx_unit);
	gfx_text_centred(gfx_w / 2, gfx_sy(GFX_CAPTION_Y), caption, t, GFX_TEXT);

	/* --- footer ---------------------------------------------------------- */
	gfx_surf->fill(0, gfx_sy(GFX_FOOT_Y), gfx_w, gfx_h - gfx_sy(GFX_FOOT_Y),
	               GFX_PANEL);
	gfx_surf->fill(0, gfx_sy(GFX_FOOT_Y), gfx_w, gfx_unit, GFX_AMBER);

	t = gfx_fit_scale((int)strlen(foot), gfx_w - 2 * margin, gfx_unit);
	gfx_text_centred(gfx_w / 2, gfx_sy(GFX_FOOT_TEXT_Y), foot, t, GFX_WHITE);

	/* Border last, so nothing drawn over it can eat the corners. */
	gfx_frame(0, 0, gfx_w, gfx_h, gfx_unit, GFX_FRAME);
}

static void gfx_show(void)
{
	int rc;

	/* A key that was already waiting would be taken by the getch() below
	   before the picture had been looked at. kb_flush() clears the slot for
	   the special keys; the ordinary one has a slot of its own, and
	   getchn() is the non-blocking read that empties it. */
	kb_flush();
	getchn();

	rc = gfx_enter();

	if(rc == GFX_NO_SURFACE)
	{
		printf("The console is on a framebuffer that fbdraw cannot draw on.\n");
		printf("Switching to mode 13h would lose it for good, so nothing "
		       "was drawn.\n");
		return;
	}

	if(rc != 0)
	{
		printf("Graphics mode could not be entered, vga_set_mode() = %i\n", rc);
		return;
	}

	gfx_setup_palette();
	gfx_draw_picture();

	/* The keyboard IRQ carries on running while the picture is up -- nothing
	   about either path touches the PIC or the controller -- so the ordinary
	   blocking read is all that is needed here. */
	getch();

	rc = gfx_leave();

	if(rc != 0)
	{
		printf("Text mode could not be restored, vga_set_mode() = %i\n", rc);
		return;
	}

	if(gfx_on_fb)
	{
		printf("Console repainted, %i by %i pixels drawn into the "
		       "framebuffer.\n", gfx_w, gfx_h);
	} else {
		printf("Back in text mode, %i by %i pixels drawn.\n", gfx_w, gfx_h);
	}
}

/* --- gfx -i: the mode the machine actually came up in ---------------------
*
*  Two different things are reported here and they must not be conflated.
*  What the BOOTLOADER set is a property of the machine: kernel.c read it out
*  of the multiboot info at boot and hands it out through fb_base() and its
*  neighbours. Whether the framebuffer CONSOLE took that mode over is a
*  decision fbcon_activate() made afterwards, and it can perfectly well have
*  gone the other way -- a mode was reported and the mapping failed, or the
*  mode is the EGA text buffer and there was never anything to take over.
*  Both halves are printed, and the last lines say how they came out and what
*  the picture would therefore be drawn into.
*
*  It reads on a text mode boot too, which is still the normal case for
*  "make run" and for the GRUB path: the framebuffer block is simply left
*  out when nothing was reported, and the console lines then say the VGA text
*  console has the screen. */

/* Name of a multiboot framebuffer type. The same four cases kernel.c prints
*  in its boot line; kept here rather than exported because the string is
*  presentation, not state. */
static const char *gfx_mode_kind(void)
{
	switch(fb_kind())
	{
		case MULTIBOOT_FRAMEBUFFER_INDEXED:  return "indexed";
		case MULTIBOOT_FRAMEBUFFER_RGB:      return "RGB";
		case MULTIBOOT_FRAMEBUFFER_EGA_TEXT: return "EGA text";
		default:                             return "unknown";
	}
}

/* The label column: two spaces, the label, and blanks up to GFX_INFO_LABEL.
*  printf() has no field widths, so the padding is counted out here -- the
*  same idea as mem_print_right(), only on the other side of the text. The
*  labels differ in length by seven characters, and a column maintained by
*  hand in nine format strings is a column that drifts. */
static void gfx_info_label(const char *label)
{
	int used;

	printf("  %s", label);

	used = 2 + (int)strlen(label);
	while(used < GFX_INFO_LABEL)
	{
		putch(' ');
		used++;
	}
}

static void gfx_show_mode(void)
{
	const char *info;
	uint32_t phys;
	uint32_t virt;
	int reported;
	int graphics_mode;

	phys = fb_base();
	info = fbcon_info();
	if(info == 0) info = "no description";

	/* A base address of zero is the "nothing reported" case: kernel.c leaves
	   its record untouched when the multiboot info carries no framebuffer
	   bit, which is what GRUB Legacy always does and what GRUB 2 does for a
	   boot that asked for no video mode. A REPORTED EGA text framebuffer is
	   something else again -- GRUB 2 describes the 80x25 buffer at 0xB8000
	   that way -- and it is a framebuffer with an address and a pitch that
	   simply must not be drawn into. Hence two flags, not one. */
	reported = (phys != 0);
	graphics_mode = (reported && fb_kind() != MULTIBOOT_FRAMEBUFFER_EGA_TEXT);

	printf("Framebuffer mode:\n");

	gfx_info_label("Reported:");

	if(!reported)
	{
		printf("nothing, the bootloader set no video mode\n");
	}
	else
	{
		printf("%s (multiboot type %i)\n", gfx_mode_kind(), (int)fb_kind());

		gfx_info_label("Resolution:");
		mem_print_right(fb_pixel_width(), 5);
		printf(" x ");
		mem_print_right(fb_pixel_height(), 5);
		printf(", ");
		mem_print_right(fb_bits_per_pixel(), 3);
		printf(" bpp\n");

		/* The pitch is the one number that cannot be derived: rows are
		   commonly padded, so it is not width * bpp / 8, and computing a row
		   offset from the width is the classic way to get a picture that
		   slants across the screen. The total behind it is pitch times
		   height, i.e. the memory the mode really occupies. */
		gfx_info_label("Pitch:");
		mem_print_right(fb_pitch_bytes(), 5);
		printf(" bytes per row, ");
		mem_print_right((fb_pitch_bytes() * fb_pixel_height()) / 1024u, 6);
		printf(" KiB total\n");

		gfx_info_label("Physical:");
		page_print_hex(phys, 8);
		printf("\n");

		/* Two different virtual addresses could answer here, and conflating
		   them would be the mistake. A framebuffer inside the direct mapping
		   -- the EGA text buffer at 0xB8000 is one -- has an alias P2V()
		   names, and that alias is the answer. QEMU's card at 0xFD000000 is
		   above DIRECT_MAP_LIMIT and has no alias at all; it is reachable
		   only through the window fbcon_activate() mapped for it. That
		   address belongs to fbcon, so the fbcon line below names it rather
		   than this one inventing a second source of truth for it. */
		virt = (phys <= DIRECT_MAP_LIMIT) ? (uint32_t)P2V(phys) : 0;

		gfx_info_label("Virtual:");
		if(virt != 0 && vmm_is_mapped(virt))
		{
			page_print_hex(virt, 8);
			printf(" (direct mapping)\n");
		} else {
			printf("no direct mapping, see the fbcon line\n");
		}
	}

	/* The console geometry is fbcon's own and is zero whenever there is no
	   framebuffer console -- which, read next to the line under it, says
	   exactly the right thing rather than looking like a missing number. */
	gfx_info_label("Console:");
	mem_print_right((uint32_t)fbcon_cols(), 5);
	printf(" x ");
	mem_print_right((uint32_t)fbcon_rows(), 5);
	printf(" characters\n");

	gfx_info_label("In charge:");
	if(fbcon_active())
	{
		printf("framebuffer console\n");
	} else {
		printf("VGA text console, 80 x 25 characters\n");
	}

	gfx_info_label("fbcon:");
	printf("%s\n", info);

	/* Which of the two surfaces "gfx" would use, and how big the picture
	   would be. This is the line the whole command exists to answer, and it
	   is deliberately asked of the same routine the drawing asks, so that
	   what is reported here cannot drift from what actually happens. */
	gfx_pick_surface();

	gfx_info_label("Picture into:");

	if(gfx_on_fb)
	{
		printf("the framebuffer already on the screen,\n");
		gfx_info_label("");
		mem_print_right((uint32_t)gfx_w, 5);
		printf(" x ");
		mem_print_right((uint32_t)gfx_h, 5);
		printf(" pixels through fbdraw\n");
	}
	else if(fbcon_active())
	{
		printf("nothing, fbdraw reports no surface\n");
	} else {
		printf("VGA mode 13h,\n");
		gfx_info_label("");
		mem_print_right((uint32_t)gfx_w, 5);
		printf(" x ");
		mem_print_right((uint32_t)gfx_h, 5);
		printf(" pixels, entered and left again\n");
	}

	/* The marker only appears where there is a pass and a fail to tell
	   apart. A text mode boot is the normal case for "make run" and for the
	   GRUB path, not a failure, so it gets no [FAILED]. A graphics mode that
	   was reported and then not taken over is the case worth flagging: the
	   screen would be showing nothing at all, and this line would be one of
	   the things nobody could read. */
	if(graphics_mode)
	{
		if(fbcon_active())
		{
			printf("  [  OK  ] The reported graphics mode is on the screen.\n");
		} else {
			printf("  [FAILED] The graphics mode was not taken over.\n");
		}
	}
}

/* Records the result of a check, like mem_check() does for the heap. */
static void gfx_check(int ok)
{
	gfx_tests_run++;

	if(ok)
	{
		gfx_tests_ok++;
		printf("  [  OK  ] ");
	} else {
		printf("  [FAILED] ");
	}
}

/* --- gfx -t --------------------------------------------------------------
*
*  Two self-tests, because the two paths do not share a single assertion
*  worth making. Mode 13h is a mode this command enters and leaves, and half
*  of what is worth checking there is that the switch happened and came back;
*  on the framebuffer there is no switch at all, and asserting one -- or
*  asserting that vga_framebuffer() became non-zero, or that vga_mode() moved
*  -- would be asserting something the path deliberately does not do. The
*  framebuffer test asserts the opposite of that instead, which is the real
*  invariant: the mode on the screen is still exactly the mode that was
*  there.
*
*  What both do check, and by the same means, is that a pixel written is a
*  pixel present and that a shape hanging off the left edge is clipped rather
*  than wrapped onto the row above. Mode 13h reads it back with
*  vga_pixel_at(). fbdraw.h offers no read-back at all -- it is a write-only
*  contract, and rightly so, since reading a framebuffer over the bus is slow
*  enough that no drawing routine should ever do it -- so the framebuffer
*  test reads the handful of pixels it needs out of fbcon_pixels() itself,
*  which is the memory fbdraw just wrote into. */

/* One pixel straight out of the mapped framebuffer, assembled little endian
*  from however many bytes the mode's depth takes. Only the self-test calls
*  this, and only a few times: see the note in fbcon.h about reads. */
static uint32_t gfx_fb_read(int x, int y)
{
	volatile uint8_t *p;
	uint32_t value;
	uint32_t bytes;
	uint32_t i;

	p = (volatile uint8_t *)fbcon_pixels();
	bytes = fbcon_bpp() / 8;

	if(p == 0 || bytes == 0 || bytes > 4) return 0;

	p = p + (uint32_t)y * fbcon_pitch() + (uint32_t)x * bytes;

	/* The framebuffer is write-combining where the processor has a PAT
	*  (cpu.c), and WC stores may still sit in the combining buffer when the
	*  read is issued. A locked instruction drains the buffers; without it
	*  the test could read a pixel the card has not been sent yet and
	*  report a fault that is not there. */
	__asm__ __volatile__ ("lock; orl $0, (%%esp)" : : : "memory");

	value = 0;
	for(i = 0; i < bytes; i++)
	{
		value = value | (((uint32_t)p[i]) << (i * 8));
	}

	return value;
}

static void gfx_selftest_vga(void)
{
	uint8_t *fb_text;
	uint8_t *fb_graphics;
	uint8_t *fb_back;
	int mode_text;
	int mode_graphics;
	int mode_back;
	int rc_in;
	int rc_out;
	int readback;
	int edge_left;
	int edge_right;
	int guard;
	int wrap;

	/* Everything is measured first and printed afterwards: see point 3 of
	   the section comment -- a printf() between the two mode switches is
	   thrown away by the hardware and scrolls the console out from under
	   the copy gfx_enter() took. */
	readback = -1;
	edge_left = -1;
	edge_right = -1;
	guard = -1;
	wrap = -1;
	rc_out = -1;
	mode_graphics = -1;

	mode_text = vga_mode();
	fb_text = vga_framebuffer();
	fb_graphics = 0;

	rc_in = gfx_enter();

	if(rc_in == 0)
	{
		mode_graphics = vga_mode();
		fb_graphics = vga_framebuffer();

		vga_clear(GFX_BLACK);

		/* One pixel, written and read straight back. */
		vga_pixel(GFX_TEST_X, GFX_TEST_Y, GFX_TEST_COLOUR);
		readback = (int)vga_pixel_at(GFX_TEST_X, GFX_TEST_Y);

		/* The two guards, then the shape that hangs off the left edge. */
		vga_pixel(GFX_GUARD_X, GFX_GUARD_Y, GFX_GUARD_COLOUR);
		vga_pixel(VGA_WIDTH - 1, GFX_GUARD_Y - 1, GFX_GUARD_COLOUR);

		vga_fill(GFX_CLIP_X, GFX_GUARD_Y, GFX_CLIP_W, 1, GFX_CLIP_COLOUR);

		edge_left = (int)vga_pixel_at(0, GFX_GUARD_Y);
		edge_right = (int)vga_pixel_at(GFX_GUARD_X - 1, GFX_GUARD_Y);
		guard = (int)vga_pixel_at(GFX_GUARD_X, GFX_GUARD_Y);
		wrap = (int)vga_pixel_at(VGA_WIDTH - 1, GFX_GUARD_Y - 1);

		rc_out = gfx_leave();
	}

	mode_back = vga_mode();
	fb_back = vga_framebuffer();

	printf("Graphics self-test, VGA mode 13h:\n");
	printf("  Text mode is %i, graphics mode is %i\n",
	       VGA_MODE_TEXT, VGA_MODE_GRAPHICS);

	/* 1. The mode switch itself, and vga_mode() agreeing with it. */
	gfx_check(rc_in == 0 && mode_graphics == VGA_MODE_GRAPHICS);
	printf("vga_set_mode(%i) = %i, vga_mode() %i -> %i\n",
	       VGA_MODE_GRAPHICS, rc_in, mode_text, mode_graphics);

	/* 2. The framebuffer exists exactly while the mode does. */
	gfx_check(fb_text == 0 && fb_graphics != 0);
	printf("Framebuffer 0x%X in text mode, 0x%X in graphics mode\n",
	       (int)fb_text, (int)fb_graphics);

	/* 3. A pixel that is written has to be there afterwards. */
	gfx_check(readback == GFX_TEST_COLOUR);
	printf("Pixel (%i,%i): wrote %i, vga_pixel_at() read %i\n",
	       GFX_TEST_X, GFX_TEST_Y, GFX_TEST_COLOUR, readback);

	/* 4. The clipped shape has to draw the part that is on the screen ... */
	gfx_check(edge_left == GFX_CLIP_COLOUR && edge_right == GFX_CLIP_COLOUR);
	printf("Fill x %i..%i drew (0,%i) = %i and (%i,%i) = %i\n",
	       GFX_CLIP_X, GFX_CLIP_X + GFX_CLIP_W - 1, GFX_GUARD_Y, edge_left,
	       GFX_GUARD_X - 1, GFX_GUARD_Y, edge_right);

	/* 5. ... and nothing beyond it: neither the next pixel to the right nor
	      the end of the row above, where an unclipped negative start column
	      would have wrapped to. */
	gfx_check(guard == GFX_GUARD_COLOUR && wrap == GFX_GUARD_COLOUR);
	printf("Guard (%i,%i) = %i, wrap guard (%i,%i) = %i, both set to %i\n",
	       GFX_GUARD_X, GFX_GUARD_Y, guard, VGA_WIDTH - 1, GFX_GUARD_Y - 1,
	       wrap, GFX_GUARD_COLOUR);

	/* 6. And the way back, which is the whole point of the exercise. */
	gfx_check(rc_out == 0 && mode_back == VGA_MODE_TEXT && fb_back == 0);
	printf("vga_set_mode(%i) = %i, vga_mode() = %i, framebuffer 0x%X\n",
	       VGA_MODE_TEXT, rc_out, mode_back, (int)fb_back);
}

static void gfx_selftest_fb(void)
{
	uint32_t want;
	uint32_t written;
	uint32_t recoloured;
	uint32_t edge_left;
	uint32_t edge_right;
	uint32_t guard;
	uint32_t wrap;
	uint32_t guard_want;
	uint32_t clip_want;
	uint32_t restored;
	uint32_t pitch;
	uint32_t least;
	int width;
	int height;
	int rc_in;
	int rc_out;
	int mode_after;
	int active_after;
	uint8_t *vga_fb_after;

	written = 1;
	recoloured = 0;
	edge_left = 1;
	edge_right = 1;
	guard = 0;
	wrap = 0;
	restored = 0;
	rc_out = -1;

	width = fbdraw_width();
	height = fbdraw_height();
	pitch = fbcon_pitch();
	least = (uint32_t)width * (fbcon_bpp() / 8);

	/* What the three test colours have to look like in memory once fbdraw
	   has translated them. fbcon_rgb() is the mode's own packing, so the
	   comparison holds at 32, 24 and 16 bits alike -- at 16 both sides lose
	   the same low bits. */
	want = fbcon_rgb(GFX_FB_TEST_R, GFX_FB_TEST_G, GFX_FB_TEST_B);
	guard_want = fbcon_rgb(GFX_FB_GUARD_R, GFX_FB_GUARD_G, GFX_FB_GUARD_B);
	clip_want = fbcon_rgb(GFX_FB_CLIP_R, GFX_FB_CLIP_G, GFX_FB_CLIP_B);

	rc_in = gfx_enter();

	if(rc_in == 0)
	{
		fbdraw_palette(GFX_TEST_COLOUR, GFX_FB_TEST_R, GFX_FB_TEST_G,
		               GFX_FB_TEST_B);
		fbdraw_palette(GFX_GUARD_COLOUR, GFX_FB_GUARD_R, GFX_FB_GUARD_G,
		               GFX_FB_GUARD_B);
		fbdraw_palette(GFX_CLIP_COLOUR, GFX_FB_CLIP_R, GFX_FB_CLIP_G,
		               GFX_FB_CLIP_B);

		fbdraw_clear(GFX_BLACK);

		/* One pixel, written and read straight back out of the mapped
		   framebuffer. The test point is neither on row 0 nor in column 0,
		   so a row offset computed from the width instead of the pitch
		   lands somewhere else and this fails. */
		fbdraw_pixel(GFX_TEST_X, GFX_TEST_Y, GFX_TEST_COLOUR);
		written = gfx_fb_read(GFX_TEST_X, GFX_TEST_Y);

		/* The documented difference from mode 13h, and the reason the
		   palette must be programmed before anything is drawn: the screen
		   holds colours here, not indices, so changing the entry now must
		   leave the pixel exactly as it is. In mode 13h the same two lines
		   would repaint it. */
		fbdraw_palette(GFX_TEST_COLOUR, GFX_FB_OTHER_R, GFX_FB_OTHER_G,
		               GFX_FB_OTHER_B);
		recoloured = gfx_fb_read(GFX_TEST_X, GFX_TEST_Y);

		/* The two guards, then the shape that hangs off the left edge. */
		fbdraw_pixel(GFX_GUARD_X, GFX_GUARD_Y, GFX_GUARD_COLOUR);
		fbdraw_pixel(width - 1, GFX_GUARD_Y - 1, GFX_GUARD_COLOUR);

		fbdraw_fill(GFX_CLIP_X, GFX_GUARD_Y, GFX_CLIP_W, 1,
		            GFX_CLIP_COLOUR);

		edge_left = gfx_fb_read(0, GFX_GUARD_Y);
		edge_right = gfx_fb_read(GFX_GUARD_X - 1, GFX_GUARD_Y);
		guard = gfx_fb_read(GFX_GUARD_X, GFX_GUARD_Y);
		wrap = gfx_fb_read(width - 1, GFX_GUARD_Y - 1);

		rc_out = gfx_leave();

		/* After the repaint the test pixel has to be console again. The
		   colour it was painted is nothing the console draws with, so a
		   framebuffer that still holds it is a framebuffer nobody put
		   back. */
		restored = gfx_fb_read(GFX_TEST_X, GFX_TEST_Y);
	}

	mode_after = vga_mode();
	vga_fb_after = vga_framebuffer();
	active_after = fbcon_active();

	printf("Graphics self-test, framebuffer:\n");
	printf("  Drawing through fbdraw, no mode is switched\n");

	/* 1. The surface fbdraw draws on is the surface the console is on.
	      Two different answers here would mean the picture goes somewhere
	      other than the screen, and the pitch is checked with them because
	      it is the one number that cannot be derived from the other two. */
	gfx_check(rc_in == 0 && fbdraw_available() && width > 0 && height > 0
	          && (uint32_t)width == fbcon_width()
	          && (uint32_t)height == fbcon_height()
	          && pitch >= least);
	printf("fbdraw %i x %i, fbcon %i x %i, pitch %i >= %i bytes\n",
	       width, height, (int)fbcon_width(), (int)fbcon_height(),
	       (int)pitch, (int)least);

	/* 2. A pixel that is written has to be there afterwards, carrying the
	      colour the palette entry was given. */
	gfx_check(written == want);
	printf("Pixel (%i,%i): index %i wanted 0x%X, framebuffer holds 0x%X\n",
	       GFX_TEST_X, GFX_TEST_Y, GFX_TEST_COLOUR, (int)want, (int)written);

	/* 3. The palette is a translation table, not a hardware DAC. */
	gfx_check(recoloured == written);
	printf("Entry %i changed after drawing: pixel 0x%X -> 0x%X, unchanged\n",
	       GFX_TEST_COLOUR, (int)written, (int)recoloured);

	/* 4. The clipped shape has to draw the part that is on the screen ... */
	gfx_check(edge_left == clip_want && edge_right == clip_want);
	printf("Fill x %i..%i drew (0,%i) = 0x%X and (%i,%i) = 0x%X\n",
	       GFX_CLIP_X, GFX_CLIP_X + GFX_CLIP_W - 1, GFX_GUARD_Y,
	       (int)edge_left, GFX_GUARD_X - 1, GFX_GUARD_Y, (int)edge_right);

	/* 5. ... and nothing beyond it: neither the next pixel to the right nor
	      the end of the row above, where an unclipped negative start column
	      would have wrapped to. */
	gfx_check(guard == guard_want && wrap == guard_want);
	printf("Guard (%i,%i) = 0x%X, wrap guard (%i,%i) = 0x%X, both 0x%X\n",
	       GFX_GUARD_X, GFX_GUARD_Y, (int)guard, width - 1, GFX_GUARD_Y - 1,
	       (int)wrap, (int)guard_want);

	/* 6. The way back, which on this path is two claims at once: the console
	      was repainted over the picture, and the mode on the screen was
	      never touched -- no VGA mode switch, no mode 13h framebuffer, and
	      fbcon still in charge. That last part is the one thing this path
	      must never get wrong, because it could not be undone. */
	gfx_check(rc_out == 0 && restored != want && active_after
	          && mode_after == VGA_MODE_TEXT && vga_fb_after == 0);
	printf("Repainted (%i,%i) = 0x%X, vga_mode() = %i, VGA framebuffer 0x%X\n",
	       GFX_TEST_X, GFX_TEST_Y, (int)restored, mode_after,
	       (int)vga_fb_after);
}

static void gfx_selftest(void)
{
	gfx_tests_run = 0;
	gfx_tests_ok = 0;

	gfx_pick_surface();

	if(fbcon_active() && !fbdraw_available())
	{
		printf("Graphics self-test:\n");
		printf("  The console is on a framebuffer that fbdraw cannot draw\n");
		printf("  on, and mode 13h would be a one way trip off it. There\n");
		printf("  is nothing here that can be tested without a surface.\n");
		return;
	}

	if(gfx_on_fb)
	{
		gfx_selftest_fb();
	} else {
		gfx_selftest_vga();
	}

	printf("  Result: %i of %i checks passed\n",
	       gfx_tests_ok, gfx_tests_run);
}

void graphics(char *cmd)
{
	char opt[100];

	if(prmc(cmd) == 0)
	{
		gfx_show();
		return;
	}

	/* prmv() hands back a pointer into one static buffer, so the option is
	   copied out before anything else can call prmv() again. */
	strcpy(opt, prmv(1, cmd));

	if(strcmp(opt, "-t") == 0)
	{
		gfx_selftest();
	}
	else if(strcmp(opt, "-i") == 0)
	{
		gfx_show_mode();
	} else {
		printf("Syntax: gfx [-t] [-i]\n");
		printf("\t          Draw the demo picture, any key returns\n");
		printf("\t-t        Run the self-test for the surface in use\n");
		printf("\t-i        Show the mode the machine booted into\n");
	}
}

/* --- mouse ---------------------------------------------------------------
*
*  Why this command exists at all. Nothing draws a cursor yet -- there is no
*  GUI to draw one in -- so the only way to tell a driver that works from one
*  that does not is to print what the interface says and watch it while the
*  mouse is moved. Every field below is one that separates a fault from a
*  device merely being used.
*
*  NOTHING HERE KNOWS WHAT KIND OF POINTER IT IS. mouse.h is deliberately not
*  about any one bus, because a second driver is meant to fill the same queue
*  later, and a shell command that printed a packet layout or an interrupt
*  number would be the first thing to break the day it does. So this asks
*  mouse.h its questions and prints the answers, and the one place a device
*  may name itself is mouse_describe(), whose sentence is printed as it comes.
*
*  Three things are shown that the position by itself does not say.
*
*  THE EVENTS, not only the state. mouse_buttons() answers "what is down
*  now", and a click that is pressed and released between two looks at it is
*  invisible -- which, on a queue read a few times a second, is most clicks.
*  So the loop drains mouse_poll() and prints a line for every press and every
*  release, while the row underneath keeps the state. Draining is also what
*  keeps the queue empty: a reader that only looked at the position would let
*  the queue fill and the dropped counter climb, and would then be displaying
*  a fault it had caused itself.
*
*  THE COUNTERS, and resyncs before the others. A pointer that jumps looks
*  exactly like a driver bug and very often is not one: if the stream keeps
*  losing its framing this counter says so, and the fault is below the driver.
*  Overflows and drops then separate a device moving faster than one event can
*  describe from a queue nobody emptied in time. Three different faults that
*  look identical on the screen, told apart by three numbers.
*
*  AND THAT IT WAITS RATHER THAN SPINS. The loop blocks on
*  mouse_wait_channel() with the idiom system.h spells out, so a mouse lying
*  still costs this machine five wakeups a second and nothing else. "ps" from
*  a second shell shows the task Blocked, and that is the whole difference
*  from the polling loop this would otherwise have been.
*/

/* What "the surface" is when there is no surface.
*
*  mouse_set_bounds() wants the screen the pointer is drawn on, in pixels, and
*  a text shell draws nothing: there is no pixel surface here and no cursor
*  whose clamping could be seen. Bounds are still needed -- a driver with none
*  has no idea how far right is -- so the honest choice is the screen the user
*  is actually looking at, expressed in the pixels it would have if it were a
*  surface.
*
*  On a framebuffer console that is a real number and is asked for. On the VGA
*  text console there are no pixels to ask about, so a character cell is taken
*  at the size of the font that draws it, 8 by 16, which makes the 80 by 25
*  screen 640 by 400. Both give the one property that matters: moving the
*  mouse to the right edge of the screen puts the pointer at the right edge of
*  its field, so the clamping happens where the user expects to see it. A
*  field of some invented size would clamp somewhere in the middle of the
*  screen and look like a bug.
*
*  THE SHELL REMEMBERS WHAT IT SET, because mouse.h offers no way to ask. That
*  is right on both sides: the driver is told the surface by whoever owns it,
*  and a display that prints a position has to be able to say what field the
*  number is in. "mouse -b" writes the same three variables, so a field set by
*  hand survives the next "mouse" instead of being quietly reset -- which is
*  what makes it possible to walk the pointer into a corner of a small field
*  and watch it stop. */
#define MOUSE_FIELD_NONE     0   /* nothing has set the bounds yet         */
#define MOUSE_FIELD_CONSOLE  1   /* the screen the console is on           */
#define MOUSE_FIELD_TYPED    2   /* whatever "mouse -b" was given          */

static int mouse_field_w = 0;
static int mouse_field_h = 0;
static int mouse_field_source = MOUSE_FIELD_NONE;

/* Self-test counters, the same pair every other self-test in this file
*  keeps. */
static int mouse_tests_run = 0;
static int mouse_tests_ok = 0;

/* The size of a text cell in pixels, and the text screen in cells. Only used
*  to turn the one into the other, in both directions: the field is cells
*  times cell size, and "mouse -i" divides back to say which cell the pointer
*  is over. */
static void mouse_console_field(int *w, int *h)
{
	if(fbcon_active() && fbcon_width() != 0 && fbcon_height() != 0)
	{
		*w = (int)fbcon_width();
		*h = (int)fbcon_height();
		return;
	}

	*w = MOUSE_TEXT_COLS * MOUSE_CELL_W;
	*h = MOUSE_TEXT_ROWS * MOUSE_CELL_H;
}

/* Gives the driver a field to work in, once. Every entry point calls this,
*  and a field somebody typed is left alone -- see the comment above. */
static void mouse_apply_field(void)
{
	int w;
	int h;

	if(mouse_field_source != MOUSE_FIELD_NONE) return;

	mouse_console_field(&w, &h);
	mouse_set_bounds(w, h);

	mouse_field_w = w;
	mouse_field_h = h;
	mouse_field_source = MOUSE_FIELD_CONSOLE;
}

/* Where the field came from, in the words the display uses. */
static const char *mouse_field_text(void)
{
	if(mouse_field_source == MOUSE_FIELD_TYPED) return "set with mouse -b";
	if(fbcon_active()) return "the framebuffer console";
	return "the text console, 8 x 16 pixels a cell";
}

/* A signed value right-aligned in a field of the given width, with the sign
*  immediately in front of the digits rather than out at the left edge of the
*  column. mem_print_right() takes a uint32_t and would print a movement of
*  -1 as 4294967295; this is its counterpart for the two columns that carry a
*  direction. plus asks for an explicit '+', which is worth two characters on
*  a movement -- a column of bare numbers that sometimes carry a minus reads
*  as a column of magnitudes with mistakes in it. */
static void mouse_print_signed(int value, int width, int plus)
{
	unsigned int magnitude;
	unsigned int rest;
	int digits;
	int i;

	magnitude = (value < 0) ? (unsigned int)(-value) : (unsigned int)value;

	digits = 1;
	rest = magnitude;
	while(rest >= 10)
	{
		rest = rest / 10;
		digits++;
	}

	if(value < 0 || plus) digits++;

	for(i = digits; i < width; i++)
	{
		putch(' ');
	}

	if(value < 0)
	{
		putch('-');
	}
	else if(plus)
	{
		putch('+');
	}

	printf("%u", (int)magnitude);
}

/* "(nnnnn,nnnnn)", exactly MOUSE_PAIR_WIDTH columns wide whatever the two
*  values are. Both the position and the movement are printed with it, so the
*  two columns line up under each other. */
static void mouse_print_pair(int a, int b, int plus)
{
	putch('(');
	mouse_print_signed(a, MOUSE_COORD_WIDTH, plus);
	putch(',');
	mouse_print_signed(b, MOUSE_COORD_WIDTH, plus);
	putch(')');
}

/* Which buttons are down, as three fixed positions rather than a list: a
*  list would change width as buttons go down and up, and this is written
*  into a row that is rewritten in place. L, M and R in the order they sit
*  under the hand, a dash for one that is up. */
static void mouse_button_text(int buttons, char *text)
{
	text[0] = (buttons & MOUSE_BUTTON_LEFT)   ? 'L' : '-';
	text[1] = (buttons & MOUSE_BUTTON_MIDDLE) ? 'M' : '-';
	text[2] = (buttons & MOUSE_BUTTON_RIGHT)  ? 'R' : '-';
	text[3] = EOS;
}

/* One button's name, for the event lines. Only the three mouse.h defines are
*  named; anything else keeps its number and says so, because a driver that
*  reports a fourth button is exactly the thing this command should not hide. */
static const char *mouse_button_name(int mask)
{
	switch(mask)
	{
		case MOUSE_BUTTON_LEFT:   return "left";
		case MOUSE_BUTTON_MIDDLE: return "middle";
		case MOUSE_BUTTON_RIGHT:  return "right";
		default:                  break;
	}

	return "other";
}

/* The header over the live row. The widths are the row's own, so the two
*  cannot drift apart: a column here is one field there. */
static void mouse_row_header(void)
{
	printf("  ");
	ps_print_left("Position", MOUSE_PAIR_WIDTH + MOUSE_GAP);
	ps_print_left("Movement", MOUSE_PAIR_WIDTH + MOUSE_GAP);
	ps_print_left("Btn", MOUSE_BTN_WIDTH);
	fs_print_right_text("Packets", MOUSE_COUNT_WIDTH);
	fs_print_right_text("Resyncs", MOUSE_COUNT_WIDTH);
	fs_print_right_text("Overflow", MOUSE_COUNT_WIDTH);
	fs_print_right_text("Dropped", MOUSE_COUNT_WIDTH);
	printf("\n");
}

/* The row itself, written from the margin of the line it is already on and
*  without a newline after it, so the next call overwrites it. That is what
*  makes it a live display instead of a page of scrolling numbers, and it is
*  why every field is padded rather than truncated: a carriage return moves
*  the cursor and erases nothing, so a row that shrank from four digits to
*  three would leave the fourth standing there. */
static void mouse_row(int x, int y, int dx, int dy, int buttons)
{
	char text[4];

	mouse_button_text(buttons, text);

	printf("\r  ");
	mouse_print_pair(x, y, 0);
	printf("  ");
	mouse_print_pair(dx, dy, 1);
	printf("  ");
	ps_print_left(text, MOUSE_BTN_WIDTH);
	mem_print_right(mouse_packets(), MOUSE_COUNT_WIDTH);
	mem_print_right(mouse_resyncs(), MOUSE_COUNT_WIDTH);
	mem_print_right(mouse_overflows(), MOUSE_COUNT_WIDTH);
	mem_print_right(mouse_dropped(), MOUSE_COUNT_WIDTH);
}

/* Blanks the row and comes back to the margin, for the moment before a line
*  is printed over it. Without this the new line would inherit whatever of the
*  row it did not cover. */
static void mouse_clear_row(void)
{
	int i;

	putch('\r');
	for(i = 0; i < MOUSE_ROW_WIDTH; i++)
	{
		putch(' ');
	}
	putch('\r');
}

/* The label column of "mouse -i", padded the way "gfx -i" and "ifconfig" pad
*  theirs, and for the same reason: printf() has no field widths. */
static void mouse_info_label(const char *label)
{
	int used;

	printf("  %s", label);

	used = 2 + (int)strlen(label);
	while(used < MOUSE_INFO_LABEL)
	{
		putch(' ');
		used++;
	}
}

/* Having no pointer is an ordinary state, so it is explained rather than
*  reported as a failure -- the same answer the network commands give for a
*  machine with no card, and in one place so that all four entry points give
*  it identically. */
static void mouse_explain_absent(void)
{
	printf("  No pointing device is present.\n");
	printf("  Nothing answered when the driver looked for one, which is an\n");
	printf("  ordinary outcome rather than a failure: a machine may simply\n");
	printf("  have none, and a virtual machine has none unless it is given\n");
	printf("  one. Everything above the interface then sees a pointer that\n");
	printf("  never moves, so nothing else stops working -- there is only\n");
	printf("  nothing here to show.\n");
}

/* The two counters that mean something is wrong, and the one that means the
*  reader was too slow. Said only when they are not zero, the way "ifconfig"
*  explains an overrun only while there has been one: prose next to a zero is
*  prose that teaches the reader to skip the paragraph.
*
*  The values are passed in rather than read here, because both callers have a
*  different pair of them -- "mouse -i" shows the totals since boot and the
*  live view shows what moved while it was running, and the second is the one
*  that says "this is happening now". */
static void mouse_explain_counters(uint32_t resyncs, uint32_t overflows,
                                   uint32_t dropped)
{
	if(resyncs != 0)
	{
		printf("  Resyncs are the stream losing its framing and the driver\n");
		printf("  finding it again. A byte was lost or invented below the\n");
		printf("  driver -- a missed interrupt, a controller dropping one --\n");
		printf("  and until the boundary is back the pointer flies off. A\n");
		printf("  pointer that jumps while this number stands still is a\n");
		printf("  different fault, and it is above this line, not below it.\n");
	}

	if(overflows != 0)
	{
		printf("  Overflows are movements the device could not fit into one\n");
		printf("  event. How far the hand went is not recoverable, so the\n");
		printf("  pointer falls behind it -- fast movement, not a fault.\n");
	}

	if(dropped != 0)
	{
		printf("  Dropped events arrived faster than they were taken out of\n");
		printf("  the queue and the oldest were overwritten. The queue bridges\n");
		printf("  two turns of the reader and is not a history, so this costs\n");
		printf("  detail and never the position -- but a click can be lost\n");
		printf("  with it.\n");
	}
}

/* The four counters, in two rows of two. */
static void mouse_show_counters(void)
{
	mouse_info_label("Packets:");
	mem_print_right(mouse_packets(), 8);
	printf("   Resyncs:");
	mem_print_right(mouse_resyncs(), 9);
	printf("\n");

	mouse_info_label("Overflows:");
	mem_print_right(mouse_overflows(), 8);
	printf("   Dropped:");
	mem_print_right(mouse_dropped(), 9);
	printf("\n");
}

/* "mouse -i": everything the live view shows, once, and left on the screen.
*  The live view has to be ended before it can be read, and the state it was
*  in is exactly what one wants to look at afterwards. */
static void mouse_show_status(void)
{
	char text[4];
	int buttons;
	int cols;
	int rows;

	printf("Pointer:\n");

	if(!mouse_present())
	{
		mouse_explain_absent();
		return;
	}

	mouse_apply_field();
	buttons = mouse_buttons();
	mouse_button_text(buttons, text);

	mouse_info_label("Device:");
	printf("%s\n", mouse_describe());

	mouse_info_label("Field:");
	printf("%i x %i pixels, %s\n", mouse_field_w, mouse_field_h,
	       mouse_field_text());

	mouse_info_label("Position:");
	printf("(%i, %i)", mouse_x(), mouse_y());

	/* Which character cell the pointer is over, and only while the field is
	   the console's: on a field somebody typed the division would produce a
	   cell that has nothing to do with the screen, and a number that means
	   nothing is worse than no number. */
	if(mouse_field_source == MOUSE_FIELD_CONSOLE
	   && mouse_field_w > 0 && mouse_field_h > 0)
	{
		cols = fbcon_active() ? fbcon_cols() : MOUSE_TEXT_COLS;
		rows = fbcon_active() ? fbcon_rows() : MOUSE_TEXT_ROWS;

		printf(", over cell (%i, %i) of %i x %i",
		       (mouse_x() * cols) / mouse_field_w,
		       (mouse_y() * rows) / mouse_field_h, cols, rows);
	}

	printf("\n");

	mouse_info_label("Buttons:");
	if(buttons == 0)
	{
		printf("none down\n");
	} else {
		printf("%s down\n", text);
	}

	mouse_show_counters();

	/* Totals since boot. A counter that has been standing at 3 since the
	   machine started says something quite different from one that moved
	   while somebody watched, which is what the live view reports instead. */
	mouse_explain_counters(mouse_resyncs(), mouse_overflows(),
	                       mouse_dropped());

	if(mouse_packets() == 0)
	{
		printf("  No packet has arrived yet. The device answered when it was\n");
		printf("  looked for, so this is a mouse nobody has touched -- move it\n");
		printf("  and run \"mouse\" to watch the numbers move.\n");
	}
}

/* One line for each button that changed with this event, and the two running
*  totals the summary prints. A press and the release after it are two lines,
*  because they are two events and the whole reason the queue exists is that
*  the state between them can be gone before anyone looks. */
static void mouse_print_event(const mouse_event *ev, int *presses,
                              int *releases)
{
	static const int masks[3] =
	{
		MOUSE_BUTTON_LEFT, MOUSE_BUTTON_MIDDLE, MOUSE_BUTTON_RIGHT
	};
	int changed;
	int down;
	int i;

	changed = (int)ev->changed;

	for(i = 0; i < 3; i++)
	{
		if((changed & masks[i]) == 0) continue;

		down = ((int)ev->buttons & masks[i]) != 0;
		if(down) (*presses)++; else (*releases)++;

		printf("  ");
		mem_print_right(ev->time_ms, 9);
		printf(" ms  ");
		ps_print_left(down ? "press" : "release", 9);
		ps_print_left(mouse_button_name(masks[i]), 8);
		mouse_print_pair((int)ev->x, (int)ev->y, 0);
		printf("\n");
	}

	/* A bit outside the three mouse.h names. Nothing here can say what it
	   is, so it is printed as the number it is rather than swallowed. */
	changed = changed & ~(MOUSE_BUTTON_LEFT | MOUSE_BUTTON_MIDDLE
	                      | MOUSE_BUTTON_RIGHT);
	if(changed != 0)
	{
		printf("  ");
		mem_print_right(ev->time_ms, 9);
		printf(" ms  changed  button mask 0x%X, which is not one of the\n",
		       changed);
		printf("               three mouse.h names\n");
	}
}

/* One turn of the live loop: block until the driver has something new, or
*  until the keyboard is due to be looked at again.
*
*  This is the mechanism the command was written to make visible, so it is
*  written exactly the way system.h asks and for the reasons it gives there.
*
*  THE CONDITION IS mouse_packets(), because the loop cannot see inside the
*  queue with interrupts off without emptying it. The caller reads the counter
*  BEFORE its drain and passes it in; if it has moved by the time interrupts
*  are off here, a packet arrived at some point during the turn and the loop
*  must go round again rather than wait for a wake that may already have been
*  spent. Reading it before the drain rather than after costs one wasted turn
*  per burst -- the packet it saw may well be one the drain already took --
*  and buys the guarantee that this never blocks with an event sitting in the
*  queue. The counter is written only from the interrupt and tested here with
*  interrupts off, so there is no window left between the test and the block,
*  which is what closes the lost wakeup race.
*
*  It cannot spin: a turn that skips the wait has a packet to show for it, and
*  a device nobody is touching produces none.
*
*  WHY THERE IS A TIMEOUT although the mouse wakes this task. The view ends on
*  a keypress, and a key does not wake the mouse's channel -- kb.c wakes its
*  own, which is not exported, and a task waits on one channel anyway. So the
*  keyboard is looked at once a turn and this bound is the longest a keystroke
*  can sit unnoticed. 200 ms is what getch() gives its own wait for a related
*  reason: five wakeups a second next to the thousand ticks the timer produces
*  in the same second is nothing, and it is fast enough that nobody can feel
*  the key.
*
*  NO TASK TO BLOCK means task_wait() would report a timeout at once and the
*  loop would spin, so that case keeps a sleep. It should not happen -- the
*  shell is a task -- and one comparison makes sure of it. */
static void mouse_wait_turn(uint32_t seen)
{
	unsigned long flags;

	if(taskmgr_get_currpid() < 0)
	{
		sleep(MOUSE_WAIT_MS);
		return;
	}

	/* net_irq_save() and its partner are this file's pair; the name records
	   where they were first needed and not who may use them. A second
	   identical pair of inline assembly in the same file would be worse than
	   the name. */
	flags = net_irq_save();

	if(mouse_packets() == seen)
	{
		task_wait(mouse_wait_channel(), MOUSE_WAIT_MS);
	}

	net_irq_restore(flags);
}

/* "mouse": the live view, until a key is pressed. */
static void mouse_live(void)
{
	mouse_event ev;
	uint32_t seen;
	uint32_t packets;
	uint32_t resyncs;
	uint32_t overflows;
	uint32_t dropped;
	int started;
	int elapsed;
	int events;
	int presses;
	int releases;
	int redraw;
	int taken;
	int x;
	int y;
	int dx;
	int dy;
	unsigned char key;

	if(!mouse_present())
	{
		printf("Pointer:\n");
		mouse_explain_absent();
		return;
	}

	mouse_apply_field();

	/* A key already in the slot would end the view before it had been looked
	   at -- the same guard "gfx" puts in front of its picture. kb_flush()
	   clears the special key, getchn() the ordinary one. */
	kb_flush();
	getchn();

	/* And events already in the queue are things that happened before this
	   command was typed. Printing them as if they had just happened would be
	   the one lie this display must not tell, so they are thrown away here --
	   which is also the state the drain below expects to start from.

	   Bounded, like every drain in this command: the queue holds
	   MOUSE_QUEUE_SIZE events and no more, so a read that never empties is a
	   driver fault rather than a busy mouse, and it must not take the shell
	   with it. Finding exactly that kind of fault is what this command is
	   for. */
	taken = 0;
	while(taken <= MOUSE_QUEUE_SIZE && mouse_poll(&ev))
	{
		taken++;
	}

	packets = mouse_packets();
	resyncs = mouse_resyncs();
	overflows = mouse_overflows();
	dropped = mouse_dropped();
	started = timer_get_ticks();

	events = 0;
	presses = 0;
	releases = 0;

	x = mouse_x();
	y = mouse_y();
	dx = 0;
	dy = 0;

	printf("Pointer: %s\n", mouse_describe());
	printf("  Field:   %i x %i pixels, %s\n", mouse_field_w, mouse_field_h,
	       mouse_field_text());
	printf("  Moving updates the row, a press or a release prints a line of\n");
	printf("  its own. Press any key to return.\n\n");

	mouse_row_header();
	mouse_row(x, y, dx, dy, mouse_buttons());

	key = getchn();
	while(key == EOS)
	{
		/* Before the drain, never after it -- see mouse_wait_turn(). */
		seen = mouse_packets();
		redraw = 0;

		taken = 0;
		while(taken <= MOUSE_QUEUE_SIZE && mouse_poll(&ev))
		{
			taken++;
			events++;
			redraw = 1;

			x = (int)ev.x;
			y = (int)ev.y;
			dx = (int)ev.dx;
			dy = (int)ev.dy;

			if(ev.changed != 0)
			{
				mouse_clear_row();
				mouse_print_event(&ev, &presses, &releases);
			}
		}

		/* The row carries the last event's movement rather than a sum: it is
		   redrawn immediately after the drain, so "what just happened" is the
		   event that just happened. The buttons come from mouse_buttons()
		   because that column is the state, and the state is what that call
		   is for. */
		if(redraw || mouse_packets() != seen)
		{
			mouse_row(x, y, dx, dy, mouse_buttons());
		}

		mouse_wait_turn(seen);
		key = getchn();
	}

	printf("\n\n");

	packets = mouse_packets() - packets;
	resyncs = mouse_resyncs() - resyncs;
	overflows = mouse_overflows() - overflows;
	dropped = mouse_dropped() - dropped;

	elapsed = (timer_get_ticks() - started) / 1000;

	printf("  While that ran: %u packets in %i s, ", (int)packets, elapsed);
	printf("%i events, %i presses,\n", events, presses);
	printf("  %i releases. Resyncs %u, overflows %u, dropped %u.\n",
	       releases, (int)resyncs, (int)overflows, (int)dropped);

	mouse_explain_counters(resyncs, overflows, dropped);
}

/* "mouse -b [WIDTH HEIGHT]": the field, by hand.
*
*  Worth a form of its own for one reason: the clamping is the half of the
*  interface that cannot be seen on a screen the pointer already fits on. A
*  small field walked into with the mouse stops at a number one can read,
*  which is the only demonstration available that the driver clamps at all --
*  and setting a large one back is how the pointer is freed again. */
static void mouse_set_field(char *cmd)
{
	int w;
	int h;

	/* "mouse -b" with nothing after it goes back to the console, which is the
	   way out of a field small enough to be inconvenient. */
	if(prmc(cmd) == 1)
	{
		mouse_field_source = MOUSE_FIELD_NONE;
		mouse_apply_field();

		printf("Field back to the console: %i x %i pixels.\n",
		       mouse_field_w, mouse_field_h);
		printf("  Pointer at (%i, %i).\n", mouse_x(), mouse_y());
		return;
	}

	if(prmc(cmd) != 3)
	{
		printf("Syntax: mouse -b [WIDTH HEIGHT]\n");
		printf("\t          Both numbers, or neither to go back to the "
		       "console\n");
		return;
	}

	/* prmv() hands back one static buffer, so the two are converted one at a
	   time rather than both being held at once. */
	w = atoi(prmv(2, cmd));
	h = atoi(prmv(3, cmd));

	/* atoi() answers -1 for anything that is not all digits. */
	if(w < 1 || h < 1 || w > MOUSE_FIELD_MAX || h > MOUSE_FIELD_MAX)
	{
		printf("Both have to be whole numbers from 1 to %i.\n",
		       MOUSE_FIELD_MAX);
		return;
	}

	mouse_set_bounds(w, h);

	mouse_field_w = w;
	mouse_field_h = h;
	mouse_field_source = MOUSE_FIELD_TYPED;

	printf("Field set to %i x %i pixels.\n", w, h);

	/* Where the pointer ended up, because setting bounds under it moves it:
	   mouse.h clamps the position into the new field, so a field smaller than
	   the old position is the one case where this command moves the pointer
	   without anybody touching the mouse. */
	printf("  Pointer at (%i, %i).\n", mouse_x(), mouse_y());
	printf("  \"mouse\" now stops at the edges of that field, \"mouse -b\"\n");
	printf("  alone puts the console's field back.\n");
}

/* Records the result of a check, like gfx_check() does for the surface. */
static void mouse_check(int ok)
{
	mouse_tests_run++;

	if(ok)
	{
		mouse_tests_ok++;
		printf("  [  OK  ] ");
	} else {
		printf("  [FAILED] ");
	}
}

/* --- mouse -t ------------------------------------------------------------
*
*  WHAT CAN BE ASSERTED ABOUT A DEVICE DRIVEN BY A HAND, and nothing else.
*  Not that a packet ever arrives, not that a movement to the right raises x,
*  not that a button reports down, not that the counters stay at zero: every
*  one of those needs somebody touching the mouse while the test runs, and a
*  check that fails because nobody did is a check that teaches its reader to
*  ignore it. The command itself is where those are looked at, by eye, which
*  is the only instrument there is for them.
*
*  What is left is the half of mouse.h that is bookkeeping, and it is worth
*  testing precisely because it is the half a driver gets wrong quietly. A
*  clamp that is off by one puts the pointer one pixel outside the surface,
*  where a GUI writes past the end of a row; bounds that do not pull the
*  position in leave it outside a field that just shrank; a queue whose read
*  never empties hangs whoever drains it. None of that shows on the screen
*  until something else is built on top.
*
*  IT RUNS WITH INTERRUPTS OFF, which is what makes it a test rather than a
*  race. Every check below is a call and its answer, and between the two the
*  device's interrupt could otherwise move the pointer and fail an assertion
*  that is perfectly true -- while a hand rests on the mouse, which is the
*  normal state of a machine somebody is typing at. Nothing here waits, so
*  the whole sequence is a few dozen instructions with the interrupt held
*  off, and the drain is bounded by the queue's own size.
*
*  IT PUTS BACK WHAT IT MOVED. The field and the position are read first and
*  written back last: a self-test that leaves the pointer in the corner of a
*  320 by 200 field has broken the thing it was asked to check. */
static void mouse_selftest(void)
{
	mouse_event ev;
	unsigned long flags;
	const char *name;
	int save_w;
	int save_h;
	int save_x;
	int save_y;
	int at_x;
	int at_y;
	int far_x;
	int far_y;
	int low_x;
	int low_y;
	int shrunk_x;
	int shrunk_y;
	int drained;
	int empty;

	mouse_tests_run = 0;
	mouse_tests_ok = 0;

	printf("Pointer self-test:\n");

	if(!mouse_present())
	{
		mouse_explain_absent();
		printf("  There is nothing here that can be tested without one: every\n");
		printf("  check below is about a position the driver keeps for a\n");
		printf("  device, and there is no device.\n");
		return;
	}

	mouse_apply_field();

	save_w = mouse_field_w;
	save_h = mouse_field_h;
	save_x = mouse_x();
	save_y = mouse_y();

	name = mouse_describe();

	flags = net_irq_save();

	mouse_set_bounds(MOUSE_TEST_W, MOUSE_TEST_H);

	/* A position inside the field, taken as given. */
	mouse_set_position(MOUSE_TEST_X, MOUSE_TEST_Y);
	at_x = mouse_x();
	at_y = mouse_y();

	/* Well past the far corner. */
	mouse_set_position(MOUSE_TEST_W + MOUSE_TEST_OVER,
	                   MOUSE_TEST_H + MOUSE_TEST_OVER);
	far_x = mouse_x();
	far_y = mouse_y();

	/* And past the near one, which is the direction a signed coordinate gets
	   wrong differently: an unsigned clamp lets a negative through as a very
	   large number and it lands at the far edge instead of the origin. */
	mouse_set_position(-MOUSE_TEST_OVER, -MOUSE_TEST_OVER);
	low_x = mouse_x();
	low_y = mouse_y();

	/* The field shrinking under a pointer that is already outside where it
	   will end. */
	mouse_set_position(MOUSE_TEST_W - 1, MOUSE_TEST_H - 1);
	mouse_set_bounds(MOUSE_SMALL_W, MOUSE_SMALL_H);
	shrunk_x = mouse_x();
	shrunk_y = mouse_y();

	/* The queue, emptied and then read once more. Bounded by its own size
	   plus one, so a read that never empties ends the loop instead of
	   hanging the machine with interrupts off. */
	drained = 0;
	while(drained <= MOUSE_QUEUE_SIZE && mouse_poll(&ev))
	{
		drained++;
	}
	empty = mouse_poll(&ev);

	mouse_set_bounds(save_w, save_h);
	mouse_set_position(save_x, save_y);

	net_irq_restore(flags);

	printf("  Field %i x %i for the duration, then %i x %i back.\n",
	       MOUSE_TEST_W, MOUSE_TEST_H, save_w, save_h);

	/* 1. The device says what it is. The string is the driver's own and is
	      printed unread everywhere else, so the one thing worth checking is
	      that there is one: a null here is a null pointer handed to puts(). */
	mouse_check(name != 0 && name[0] != EOS);
	printf("mouse_describe() = \"%s\"\n", (name != 0) ? name : "");

	/* 2. A position inside the field is the position. */
	mouse_check(at_x == MOUSE_TEST_X && at_y == MOUSE_TEST_Y);
	printf("Set (%i,%i) inside the field, read (%i,%i)\n",
	       MOUSE_TEST_X, MOUSE_TEST_Y, at_x, at_y);

	/* 3. Beyond the far corner the pointer stops at the last pixel that is
	      inside. Not merely somewhere inside: a pointer pushed right has to
	      stop at the right edge, and one that jumped back to the middle
	      would be a pointer the user cannot park anywhere. */
	mouse_check(far_x == MOUSE_TEST_W - 1 && far_y == MOUSE_TEST_H - 1);
	printf("Set (%i,%i) past the corner, read (%i,%i), edge is (%i,%i)\n",
	       MOUSE_TEST_W + MOUSE_TEST_OVER, MOUSE_TEST_H + MOUSE_TEST_OVER,
	       far_x, far_y, MOUSE_TEST_W - 1, MOUSE_TEST_H - 1);

	/* 4. And below the origin it stops at the origin. */
	mouse_check(low_x == 0 && low_y == 0);
	printf("Set (%i,%i) below the origin, read (%i,%i)\n",
	       -MOUSE_TEST_OVER, -MOUSE_TEST_OVER, low_x, low_y);

	/* 5. A field that shrinks takes the pointer with it. Whoever owns the
	      surface calls this when the surface changes, and a position left
	      outside is a cursor drawn off the end of a row. */
	mouse_check(shrunk_x >= 0 && shrunk_x < MOUSE_SMALL_W
	            && shrunk_y >= 0 && shrunk_y < MOUSE_SMALL_H);
	printf("At (%i,%i), field cut to %i x %i, pointer now (%i,%i)\n",
	       MOUSE_TEST_W - 1, MOUSE_TEST_H - 1, MOUSE_SMALL_W, MOUSE_SMALL_H,
	       shrunk_x, shrunk_y);

	/* 6. An emptied queue reads empty, and the read that found it empty came
	      back. Both halves ran with interrupts off, so a mouse_poll() that
	      waited for an event would have stopped this machine rather than
	      returned a wrong answer -- which is the strongest form the "never
	      blocks" half of the contract can be tested in. */
	mouse_check(empty == 0 && drained <= MOUSE_QUEUE_SIZE);
	printf("Drained %i event(s) of at most %i, next read returned %i\n",
	       drained, MOUSE_QUEUE_SIZE, empty);

	printf("  Result: %i of %i checks passed\n",
	       mouse_tests_ok, mouse_tests_run);

	printf("  Nothing above needed the mouse to move, and nothing above says\n");
	printf("  the device works: that a packet arrives, that x rises to the\n");
	printf("  right, that a button reports down are all facts about a hand on\n");
	printf("  the mouse. \"mouse\" is where they are looked at.\n");
}

/* "mouse": what the pointer is doing, live.
*
*  Four forms and one of them is the point; the other three are the questions
*  that come up while looking at it. "-i" is the same numbers left standing on
*  the screen after the view has been ended, "-b" is the field they are
*  measured in, and "-t" is the part of the contract a machine can check by
*  itself. */
void mousepointer(char *cmd)
{
	char opt[100];

	if(prmc(cmd) == 0)
	{
		mouse_live();
		return;
	}

	/* prmv() hands back a pointer into one static buffer, so the option is
	   copied out before anything else can call prmv() again. */
	strcpy(opt, prmv(1, cmd));

	if(strcmp(opt, "-i") == 0)
	{
		mouse_show_status();
	}
	else if(strcmp(opt, "-t") == 0)
	{
		mouse_selftest();
	}
	else if(strcmp(opt, "-b") == 0)
	{
		mouse_set_field(cmd);
	} else {
		printf("Syntax: mouse [-i] [-t] [-b WIDTH HEIGHT]\n");
		printf("\t          Watch the pointer live, any key returns\n");
		printf("\t-i        Show the device, the position and the counters\n");
		printf("\t-t        Run the checks that need nobody to touch it\n");
		printf("\t-b W H    Set the field the pointer moves in, -b alone\n");
		printf("\t          puts the console's field back\n");
	}
}

/* --- lspci, ifconfig, arp and ping ---------------------------------------
*
*  Four commands and one thing they have in common: on a machine that booted
*  without a network device -- which is what "make run" gives you -- every one
*  of them has to say why there is nothing rather than print a row of zeroes.
*  net_explain_down() is that answer, in one place, and the three states it
*  tells apart are no card on the bus, a card the stack was never brought up
*  on, and a stack that has no address yet.
*
*  These are the shell's commands, not the stack's: everything below asks
*  net.h, pci.h and netdev.h questions and formats the answers. No packet is
*  built here.
*
*  The formatting helpers exist because printf() has neither field widths nor
*  a way to print an address or a MAC. A value that has to line up in a column
*  is written into a small buffer first and then padded by ps_print_left() or
*  fs_print_right_text(), the same two routines the "ps" and "df" tables use.
*/

/* Writes value as exactly the given number of upper case hex digits, with
*  leading zeroes and no "0x" in front -- a vendor id is written 10EC and
*  8139, never 0x10EC and 0x8139, so that the two columns line up under each
*  other. page_print_hex() prints the other form, for addresses.
*  text holds NET_HEX_TEXT bytes and digits is at most 8. */
static void net_hex_text(uint32_t value, int digits, char *text)
{
	const char *hexdigit = "0123456789ABCDEF";
	int i;

	for(i = 0; i < digits; i++)
	{
		text[i] = hexdigit[(value >> ((digits - 1 - i) * 4)) & 0xF];
	}

	text[digits] = EOS;
}

/* --- lspci --------------------------------------------------------------- */

/* What a class code means, in the words one would use out loud. The subclass
*  is only consulted where it changes the answer usefully -- a bridge is worth
*  distinguishing from a host bridge, an IDE controller from a disk controller
*  in general. Everything unrecognised keeps its number and loses its name. */
static const char *net_class_name(uint8_t class_code, uint8_t subclass)
{
	switch(class_code)
	{
		case PCI_CLASS_STORAGE:
			if(subclass == 0x01) return "IDE controller";
			if(subclass == 0x06) return "SATA controller";
			return "Mass storage";
		case PCI_CLASS_NETWORK:
			if(subclass == 0x00) return "Ethernet controller";
			return "Network controller";
		case PCI_CLASS_DISPLAY:
			if(subclass == 0x00) return "VGA controller";
			return "Display controller";
		case PCI_CLASS_MULTIMEDIA:
			return "Multimedia device";
		case PCI_CLASS_MEMORY:
			return "Memory controller";
		case PCI_CLASS_BRIDGE:
			if(subclass == 0x00) return "Host bridge";
			if(subclass == 0x01) return "ISA bridge";
			if(subclass == 0x04) return "PCI-to-PCI bridge";
			return "Bridge";
		case PCI_CLASS_SERIAL:
			if(subclass == 0x03) return "USB controller";
			return "Serial bus controller";
		default:
			break;
	}

	return "Device";
}

/* The first of the six base address registers that describes an I/O region,
*  or 0 when the device is memory mapped only. That port number is what a
*  driver needs and therefore what this table is really for. */
static uint16_t net_pci_io_base(const pci_device *dev)
{
	uint16_t base;
	int bar;

	for(bar = 0; bar < 6; bar++)
	{
		base = pci_io_base(dev, bar);
		if(base != 0) return base;
	}

	return 0;
}

/* "lspci": one row per device, and underneath it the answer to the question
*  this command is normally run to ask -- is the network card there.
*
*  The columns are the ones a driver needs: where the device sits, what it
*  says it is, which interrupt line it was given, and the I/O base it answers
*  on. Everything is built into a small text buffer first and padded into the
*  column afterwards, because printf() has no field widths. */
static void net_show_pci(void)
{
	const pci_device *dev;
	char text[NET_HEX_TEXT];
	char class_text[NET_CLASS_TEXT];
	char io_text[NET_HEX_TEXT + 2];
	uint16_t io;
	int count;
	int network;
	int i;

	count = pci_count();

	printf("PCI devices:\n");

	if(count == 0)
	{
		printf("  None. The bus was not enumerated, or nothing answered on it.\n");
		printf("  Every PC has at least a host bridge, so an empty list here\n");
		printf("  almost always means the enumeration has not run rather than\n");
		printf("  that the machine is empty.\n");
		return;
	}

	printf("  ");
	fs_print_right_text("Bus", 3);
	fs_print_right_text("Slot", 6);
	fs_print_right_text("Fn", 4);
	fs_print_right_text("Vendor", 8);
	fs_print_right_text("Device", 8);
	fs_print_right_text("Class", 7);
	fs_print_right_text("IRQ", 5);
	fs_print_right_text("I/O base", 10);
	printf("  Description\n");

	network = 0;

	for(i = 0; i < count; i++)
	{
		dev = pci_get(i);
		if(dev == 0) continue;

		if(dev->class_code == PCI_CLASS_NETWORK) network++;

		printf("  ");
		net_hex_text((uint32_t)dev->bus, 2, text);
		fs_print_right_text(text, 3);
		net_hex_text((uint32_t)dev->slot, 2, text);
		fs_print_right_text(text, 6);
		mem_print_right((uint32_t)dev->func, 4);
		net_hex_text((uint32_t)dev->vendor, 4, text);
		fs_print_right_text(text, 8);
		net_hex_text((uint32_t)dev->device, 4, text);
		fs_print_right_text(text, 8);

		/* Class and subclass as one cell, "06:00", the way the pair is
		   always written -- they are only meaningful together. */
		net_hex_text((uint32_t)dev->class_code, 2, class_text);
		class_text[2] = ':';
		net_hex_text((uint32_t)dev->subclass, 2, class_text + 3);
		fs_print_right_text(class_text, 7);

		mem_print_right((uint32_t)dev->irq, 5);

		io = net_pci_io_base(dev);
		if(io == 0)
		{
			/* Not a failure: a device can be memory mapped only. */
			fs_print_right_text("-", 10);
		} else {
			io_text[0] = '0';
			io_text[1] = 'x';
			net_hex_text((uint32_t)io, 4, io_text + 2);
			fs_print_right_text(io_text, 10);
		}

		printf("  %s\n", net_class_name(dev->class_code, dev->subclass));
	}

	printf("  %i device(s) found, %i of them a network controller.\n",
	       count, network);

	/* And the line this command is usually run for -- is the network card
	   there, and did anything take it.
	
	   It used to look up 10EC:8139 by hand and print where that card sat,
	   which is the shell repeating something only a driver has any business
	   knowing. Now it asks netdev.h what is in use and lets the driver
	   describe itself: whichever card answers, this line is right about it,
	   and a driver added tomorrow needs no edit here. The row for the device
	   is in the table above either way, which is where the bus position it
	   used to print now comes from. */
	if(netdev_present())
	{
		printf("  In use by the driver: %s.\n", netdev_describe());

		/* Only ever seen on a machine with two cards, and then it is the
		   whole answer to why the other one is quiet. See netdev.h for why
		   the second is not brought up rather than being an interface. */
		if(netdev_offered() > 1)
		{
			printf("  %i drivers found a card; the first to be brought up is\n",
			       netdev_offered());
			printf("  the one in use and the rest stood down. One card at a\n");
			printf("  time is a decision, not a missing feature.\n");
		}
		return;
	}

	if(network == 0)
	{
		printf("  No network card is on this bus, so the network stack has\n");
		printf("  none to drive. That is the normal state of \"make run\"\n");
		printf("  without a network device.\n");
	} else {
		printf("  The bus has %i network card(s) and no driver took one.\n",
		       network);
		printf("  The vendor and device numbers in the rows above are what a\n");
		printf("  driver matches on; this kernel has none for these.\n");
	}
}

/* --- ifconfig ------------------------------------------------------------ */

/* --- the receive queue ---------------------------------------------------
*
*  Where these numbers go, and why they are not in the display above.
*
*  The queue belongs to the interface. It is eth0's backlog and nothing
*  else's, and there is no second thing it could be filed under -- so it
*  keeps the interface's command word instead of getting one of its own, the
*  same way "gfx -i" is a second display under "gfx" rather than a command
*  called "gfxinfo". A new word in "help" buys nothing when the word it would
*  be next to is already the right one.
*
*  But it does not belong in what "ifconfig" prints by itself. That is what
*  one reads to find out whether the network works, and these five numbers do
*  not answer that question: they are detail about HOW the receiving is done,
*  and on a machine that is working most of them are zero. The display is
*  already fourteen rows on a screen with twenty-five -- the DNS counters
*  were kept out of it for that reason, and TCP's went to "netstat" for the
*  same one -- and five more rows would push the interface itself off the top
*  of the screen to show them.
*
*  So the option gets the queue and the ordinary display gains no row at all.
*  It gains one COLUMN: the overrun count, beside the drop count that has
*  always been there, because that single number must not wait behind an
*  option that nobody types when they have no reason to suspect a queue
*  exists. It is also the only place where an overrun can be read for what it
*  is, which is not what the number next to it is.
*
*  What the two numbers here are for, since neither is obvious:
*
*  The peak is the only evidence that the drain keeps up with the wire. Used
*  is a sample -- by the time it is printed the drain has almost certainly
*  emptied the queue, so it reads zero on a machine under load and on a
*  machine doing nothing alike. The peak remembers the worst moment since
*  boot, and the distance between it and the capacity is the margin the
*  machine has left. A queue that never fills is working. One whose peak is
*  approaching capacity is about to start losing frames, and the whole value
*  of the number is that it says so BEFORE the first one is lost.
*
*  An overrun is a different failure from a drop, and printing them as one
*  number would hide the only one that means anything is wrong.
*  net_rx_dropped() counts frames the protocol layers rejected -- not for us,
*  failed a check -- which is ordinary and happens on any shared wire.
*  net_rx_overrun() counts frames the interrupt threw away because there was
*  no room, which means this machine could not keep up with its own card. */

/* --- arp ----------------------------------------------------------------- */

/* --- waiting for the network --------------------------------------------- */

/* Interrupts off, and back to what the caller had.
*
*  The wait in system.h only closes the lost wakeup race if the condition is
*  tested with interrupts already off, so every task_wait() below is wrapped in
*  these two. net.c, kb.c and syscall.c each have a pair and every one of them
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

/* Two built-ins use the screen and the mouse directly: "gfx" draws on the
*  framebuffer and reads keys, "mouse" empties the mouse queue to show what
*  arrives. Typed into the desktop's Terminal, the first would paint over
*  the desktop and the second would steal its pointer. So while a program
*  has the screen they say so and do nothing. */
static int shell_screen_taken(const char *word)
{
	if(syscall_fb_owner() < 0) return 0;

	printf("%s: the desktop has the screen. Escape, or \"Return to Console\"\n", word);
	printf("  in its tomato menu, gives it back; run it there.\n");
	return 1;
}

static void shell_command_starts(void)
{
	console_interrupt_clear();
}

/* --- ping ---------------------------------------------------------------- */

/* --- dhcp ---------------------------------------------------------------- */

/* --- dns ----------------------------------------------------------------- */

/* --- netstat -------------------------------------------------------------
*
*  What connections exist -- a question none of the other network commands
*  can answer, because none of the other protocols here has anything to ask
*  it about. An ARP request, an echo, a DHCP offer, a DNS answer: each is one
*  message, and by the time the shell prints anything the exchange is over.
*  A TCP connection is not a message. It persists between commands, it moves
*  from state to state on its own while nobody is looking, and it can stop
*  moving -- and that last case is the whole reason this command exists. It
*  is what one runs when a transfer hangs, so it is built around the field
*  that says where it hangs.
*
*  The state names are RFC 793's, unchanged. Somebody debugging TCP already
*  knows what FIN_WAIT_2 means, and a friendlier word invented here would
*  only have to be translated back before it was any use -- so the column is
*  wide enough for the longest of them and nothing is abbreviated.
*
*  Where the counters go, and why NOT in "ifconfig". The UDP ones are in
*  "ifconfig" because UDP has no command of its own; that was the only place
*  they could be. The DNS ones are not, and the reasons given there apply
*  again word for word: that display is already fourteen rows on a screen
*  with twenty-five, and counters read better beside the thing they count.
*  TCP now has a command of its own, so it follows the DNS precedent rather
*  than the UDP one and "ifconfig" is left exactly as it was. Retransmits
*  would be the one number worth crossing the screen for, and they say very
*  little without the connection they belong to sitting above them.
*
*  One call here is not a read, and it has to be. Nothing outside a network
*  system call drives tcp_poll() on this machine -- src/kernel/syscall.c says so in
*  as many words -- so a connection whose TIME_WAIT ran out ten seconds ago
*  is still sitting in the table with nothing to notice. Printing that row
*  would be answering "is this stuck?" with one that only looks stuck because
*  nobody had asked the stack to look. So the table is polled once before it
*  is read: it walks four slots, it sends nothing the stack did not already
*  owe, and it is what makes the answer true at the moment it is printed.
*/

/* --- lsusb ---------------------------------------------------------------
*
*  What is on the USB bus, written for the machine where a device is NOT
*  working -- which is the only reason anybody types this. So the states that
*  had to read well are the empty ones, not the one where a keyboard is found,
*  and they are told apart rather than run together into one "no USB":
*
*    - no USB host controller on the PCI bus at all, which is what
*      "make run USB=0" gives;
*    - one that is there and is not UHCI, which is every machine built in the
*      last decade and is the case usb.h's layering was written for;
*    - a UHCI that was found and did not come up, where uhci_info() is the
*      only thing that knows why;
*    - a controller that is up, with nothing plugged in or with devices the
*      kernel enumerated and has no driver for.
*
*  Everything here asks usb.h, uhci.h and pci.h questions and formats the
*  answers. No transfer is started from this file, and no register is touched.
*
*  The formatting is the house style of the "ps", "df", "lspci" and "netstat"
*  tables: printf() has no field widths, so a value that has to line up in a
*  column is written into a small buffer first and padded into place by
*  ps_print_left(), fs_print_right_text() or mem_print_right(). */

static void usb_info_label(const char *label)
{
	int used;

	printf("  %s", label);

	used = 2 + (int)strlen(label);
	while(used < USB_INFO_LABEL)
	{
		putch(' ');
		used++;
	}
}

/* The two speeds this stack knows, in the words the specification uses.
*  Anything else cannot reach here -- the core forces an unrecognised value to
*  full speed before it stores it -- but the default is kept so that a future
*  high speed device does not silently print as a full speed one. */
static const char *usb_speed_text(int speed)
{
	switch(speed)
	{
		case USB_SPEED_LOW:  return "low";
		case USB_SPEED_FULL: return "full";
		default:             break;
	}

	return "?";
}

static const char *usb_endpoint_type_text(uint8_t type)
{
	switch(type)
	{
		case USB_XFER_CONTROL:   return "control";
		case USB_XFER_ISOC:      return "isochronous";
		case USB_XFER_BULK:      return "bulk";
		case USB_XFER_INTERRUPT: return "interrupt";
		default:                 break;
	}

	return "unknown";
}

/* What the class triple MEANS, next to the raw numbers rather than instead of
*  them.
*
*  The numbers stay because they are what somebody compares against "lsusb" on
*  a real machine, and a name this file invented would not compare against
*  anything. But a bare 03:01:01 helps nobody either: the whole difference
*  between a keyboard and a mouse is in the last byte, and that is precisely
*  what a person staring at a device that does not work needs to read.
*
*  How far the decoding goes is deliberately uneven. The full triple is taken
*  apart for the two classes this stack is about -- HID, where the subclass
*  says "boot protocol" and the protocol says which of the two boot devices it
*  is, and mass storage, where the pair says which command set travels over
*  which transport. Everything else gets its class named and its subclass and
*  protocol left as the numbers in the column, because naming them would be a
*  table of hundreds of entries in aid of a device this kernel would not touch
*  anyway. Class 0x09, the hub, is named for the opposite reason: it is not
*  supported on purpose and that is exactly what the reader has to be told. */
static const char *usb_class_text(uint8_t iface_class, uint8_t subclass,
                                  uint8_t protocol)
{
	switch(iface_class)
	{
		case 0x00:
			/* Invalid in an interface descriptor: 0 means "look at the
			   device descriptor instead", and a device that puts it here is
			   describing nothing. */
			return "no interface class";

		case 0x01: return "audio";
		case 0x02: return "communications";

		case USB_CLASS_HID:
			if(subclass == USB_HID_SUB_BOOT)
			{
				if(protocol == USB_HID_PROTO_KEYBOARD) return "HID boot keyboard";
				if(protocol == USB_HID_PROTO_MOUSE)    return "HID boot mouse";
				return "HID boot, no protocol";
			}
			if(subclass == 0x00) return "HID, no boot protocol";
			return "HID";

		case 0x05: return "physical interface";
		case 0x06: return "still imaging";
		case 0x07: return "printer";

		case USB_CLASS_MASS_STORAGE:
			if(subclass == USB_MSC_SUB_SCSI)
			{
				if(protocol == USB_MSC_PROTO_BULK) return "SCSI disk, bulk-only";
				return "SCSI disk";
			}
			if(subclass == 0x04) return "UFI floppy";
			if(subclass == 0x05) return "SFF-8070i storage";
			return "mass storage";

		case USB_CLASS_HUB:  return "hub (not supported)";

		case 0x0A: return "communications data";
		case 0x0B: return "smart card";
		case 0x0E: return "video";

		case 0xE0:
			if(subclass == 0x01 && protocol == 0x01) return "Bluetooth";
			return "wireless controller";

		case 0xFF: return "vendor specific";

		default:   break;
	}

	return "unknown class";
}

/* Which of the four incompatible host controller interfaces a PCI device is.
*  The prog-if byte is the whole answer and the reason pci.h keeps it: class
*  0C subclass 03 says "USB host controller" and says nothing about which
*  kind, and their register interfaces have nothing in common. */
static const char *usb_hc_kind_text(uint8_t prog_if)
{
	switch(prog_if)
	{
		case USB_PROGIF_UHCI: return "UHCI, USB 1.1 -- the one this kernel drives";
		case USB_PROGIF_OHCI: return "OHCI, USB 1.1";
		case USB_PROGIF_EHCI: return "EHCI, USB 2.0";
		case USB_PROGIF_XHCI: return "xHCI, USB 3";
		case USB_PROGIF_DEV:  return "a USB device, not a host controller";
		default:              break;
	}

	return "an unknown host controller interface";
}

/* Whether a UHCI controller is on the bus at all. Asked only to tell "there
*  is nothing here for the driver" apart from "the driver had something and
*  could not bring it up", which are two different problems with two different
*  answers. */
static int usb_uhci_on_bus(void)
{
	const pci_device *dev;
	int i;

	for(i = 0; i < pci_count(); i++)
	{
		dev = pci_get(i);
		if(dev == 0) continue;

		if(dev->class_code == PCI_CLASS_SERIAL &&
		   dev->subclass   == USB_PCI_SUBCLASS &&
		   dev->prog_if    == USB_PROGIF_UHCI)
		{
			return 1;
		}
	}

	return 0;
}

/* Every USB host controller the PCI enumeration found, of whatever kind, and
*  how many there were. "Is there USB hardware here" is a different question
*  from "is there USB hardware this kernel can drive", and only this list
*  answers the first one. */
static int usb_show_hc_on_bus(void)
{
	const pci_device *dev;
	char text[NET_HEX_TEXT];
	int found;
	int i;

	found = 0;

	for(i = 0; i < pci_count(); i++)
	{
		dev = pci_get(i);
		if(dev == 0) continue;

		if(dev->class_code != PCI_CLASS_SERIAL) continue;
		if(dev->subclass   != USB_PCI_SUBCLASS) continue;

		found++;

		printf("    ");
		net_hex_text((uint32_t)dev->bus, 2, text);
		printf("%s:", text);
		net_hex_text((uint32_t)dev->slot, 2, text);
		printf("%s.%i  ", text, (int)dev->func);
		net_hex_text((uint32_t)dev->vendor, 4, text);
		printf("%s:", text);
		net_hex_text((uint32_t)dev->device, 4, text);
		printf("%s  prog-if ", text);
		net_hex_text((uint32_t)dev->prog_if, 2, text);
		printf("%s, %s\n", text, usb_hc_kind_text(dev->prog_if));
	}

	return found;
}

/* Why an xHCI on the bus is not a fault, said once. The header of usb.h is
*  where this comes from and it is worth repeating on screen, because a user
*  who reads "no USB" on a modern laptop has every reason to think the machine
*  is broken. */
static void usb_explain_layering(void)
{
	printf("  usb.h draws its line for exactly this reason. Resetting a port,\n");
	printf("  addressing a device and reading its descriptors are the same\n");
	printf("  whatever the silicon underneath; only the bottom third, moving\n");
	printf("  bytes to an endpoint, is controller specific. A driver for\n");
	printf("  another controller fills in usb_hc_ops underneath, and\n");
	printf("  everything above it -- including this command -- keeps working\n");
	printf("  unchanged.\n");
}

/* No controller. The ordinary outcome, and the one that has to teach rather
*  than merely report -- so it does not stop at "none" but says what IS on the
*  bus, which is the difference between "this machine has no USB" and "this
*  machine's USB is not the kind this kernel speaks". */
static void usb_explain_absent(void)
{
	int controllers;

	usb_info_label("Controller:");
	printf("none this kernel can drive\n");

	printf("  USB host controllers on the PCI bus (class 0C:03):\n");
	controllers = usb_show_hc_on_bus();

	if(controllers == 0)
	{
		printf("    None.\n");
		printf("  There is no USB hardware here at all, which is what \"make run\n");
		printf("  USB=0\" gives: QEMU attaches a controller only when it is asked\n");
		printf("  to, with \"-device piix3-usb-uhci\".\n");
		usb_explain_layering();
		return;
	}

	if(usb_uhci_on_bus())
	{
		/* The one case here that IS a fault. Everything above knows only
		   that no controller registered; uhci.c knows which step failed,
		   and it kept the sentence. */
		printf("  A UHCI controller is on the bus and did not come up, so\n");
		printf("  this is a failure rather than a missing device. The driver\n");
		printf("  is the only thing that knows which step it was:\n");
		printf("    %s\n", uhci_info());
		return;
	}

	printf("  There is USB hardware here, but none of it is UHCI -- the only\n");
	printf("  host controller interface this kernel drives. This is a limit\n");
	printf("  of the driver, not a fault of the machine: every machine built\n");
	printf("  in the last decade has xHCI and nothing else, and its keyboard\n");
	printf("  works perfectly well under a system that has an xHCI driver.\n");
	usb_explain_layering();
}

/* THE FRAME NUMBER, AS A RATE.
*
*  uhci.h calls this the one number that separates a controller which is
*  running from one that was set up and never started -- and one sample cannot
*  do that, because every value it could show, zero included, is a legal
*  reading for both. Only the difference between two samples says anything, so
*  this takes two a fixed interval apart and reports what moved.
*
*  It is printed as a rate rather than as a raw difference because a rate has
*  an expected value and a difference does not. One frame is one millisecond
*  by definition, so a live UHCI controller reads about 1000 frames a second
*  and nothing else, whatever the interval was. That turns the line into a
*  check anybody can make without knowing this kernel: 1000 is right, 0 is a
*  controller that was set up and never started, and something in between is
*  a sample the scheduler disturbed rather than a bus running at some other
*  speed.
*
*  The elapsed time is measured rather than assumed. sleep() may return late
*  under a busy scheduler, and dividing by the interval that was asked for
*  instead of the one that actually passed would turn the shell's own
*  scheduling into a wrong statement about the hardware.
*
*  The running total is on the same line and is the smaller half of the
*  answer: it says how long the controller has been alive, and it is the one
*  number that survives being read once.
*
*  All of it is one line, with the paragraph underneath only where there is
*  something wrong to say. The whole report has to fit on a screen that holds
*  twenty-four lines, and a sentence explaining that everything is fine is the
*  first thing to lose when the alternative is scrolling the controller off
*  the top. */
static void usb_show_frames(void)
{
	uint32_t first;
	uint32_t second;
	uint32_t moved;
	uint32_t rate;
	unsigned int started;
	unsigned int elapsed;

	first   = uhci_frames();
	started = (unsigned int)timer_get_ticks();

	sleep(USB_FRAME_SAMPLE_MS);

	second = uhci_frames();

	/* Unsigned subtraction, because the millisecond counter wraps and only
	   the difference of two snapshots stays meaningful across the wrap --
	   the same reason sleep() computes its deadline this way. */
	elapsed = (unsigned int)timer_get_ticks() - started;
	if(elapsed == 0) elapsed = (unsigned int)USB_FRAME_SAMPLE_MS;

	moved = (second >= first) ? (second - first) : 0;
	rate  = (moved * 1000UL) / (uint32_t)elapsed;

	usb_info_label("Frames:");
	mem_print_right(rate, 1);
	printf("/s -- ");

	if(moved == 0)
	{
		printf("NOT running (");
	}
	else if(rate < (uint32_t)USB_FRAME_RATE_LOW ||
	        rate > (uint32_t)USB_FRAME_RATE_HIGH)
	{
		printf("running, oddly (");
	} else {
		printf("the schedule is running (");
	}

	mem_print_right(moved, 1);
	printf(" in %u ms, ", (int)elapsed);
	mem_print_right(second, 1);
	printf(" total)\n");

	if(moved == 0)
	{
		printf("  The frame number has not moved, so the schedule is not\n");
		printf("  running. A controller that was set up and never started\n");
		printf("  looks identical to a working one from every other angle --\n");
		printf("  its registers read back, its ports report what is plugged\n");
		printf("  in, and every transfer merely times out. This is the one\n");
		printf("  number that tells the two apart.\n");
		return;
	}

	if(rate < (uint32_t)USB_FRAME_RATE_LOW || rate > (uint32_t)USB_FRAME_RATE_HIGH)
	{
		printf("  A UHCI frame is one millisecond by definition, so a running\n");
		printf("  controller reads about %u/s and no other rate. A reading\n",
		       (int)USB_FRAME_RATE_NOMINAL);
		printf("  well off that is this shell being descheduled during the\n");
		printf("  sample, not the bus. Run it again.\n");
	}
}

/* The endpoints of one device, one to a line under its row.
*
*  Endpoint 0 is deliberately not among them and neither is any isochronous
*  endpoint -- see the note usb_show_devices() prints under the table, which
*  is where that belongs because it is a property of the listing rather than
*  of any one device. */
static void usb_show_endpoints(const usb_device *dev)
{
	const usb_endpoint *ep;
	int i;

	for(i = 0; i < dev->endpoints && i < USB_MAX_ENDPOINTS; i++)
	{
		ep = &dev->endpoint[i];

		printf("      EP");
		mem_print_right((uint32_t)ep->address, 3);
		putch(' ');
		ps_print_left((ep->direction & USB_DIR_IN) ? "IN" : "OUT", 4);
		ps_print_left(usb_endpoint_type_text(ep->type), 12);
		mem_print_right((uint32_t)ep->max_packet, 4);
		printf(" bytes");

		/* An interval is only meaningful for an interrupt endpoint. Bulk
		   and control transfers are scheduled whenever there is bandwidth
		   left, and a device may put anything at all in the field, so
		   printing it would be inventing a promise nobody made. */
		if(ep->type == USB_XFER_INTERRUPT)
		{
			if(ep->interval <= 1)
			{
				printf(", polled every frame");
			} else {
				printf(", polled every %u frames", (int)ep->interval);
			}
		}

		printf("\n");
	}
}

/* The table, and the two empty states that are not the table.
*
*  Raw numbers in the columns, because they are what somebody compares against
*  "lsusb" on a real machine; the reading of them in the last column, because
*  a class code nobody can decode is a wasted line. Hexadecimal for both ids
*  and the class triple: that is how "lsusb" writes an id, it is how "lspci"
*  writes a class here, and half the class codes -- 0x0A, 0x0E, 0xE0, 0xFF --
*  are only recognisable that way. */
/* One extra line under a mass storage device: which block device number it
*  became, and how big it is.
*
*  It is not part of the table because it is not a USB fact -- everything else
*  in that row came off the wire, and this comes from the layer above. But it
*  is the number "df" and a mount would name, so a listing that shows a disk
*  and leaves it out sends the reader to another command to finish a sentence
*  this one started.
*
*  A unit the driver refused -- a sector size that is not 512, a medium that
*  never became ready -- has no number, and saying so is the point: without it
*  a refused stick and a stick nobody looked at are the same blank space. */
static void usb_show_storage_line(const usb_device *dev)
{
	int unit;
	int blkdev;

	if(dev->iface_class != USB_CLASS_MASS_STORAGE)
		return;

	for(unit = 0; unit < usbmsc_count(); unit++)
	{
		blkdev = usbmsc_blkdev(unit);

		printf("      ");
		if(blkdev < 0)
		{
			printf("no block device: %s\n", usbmsc_describe(unit));
		}
		else
		{
			printf("block device %i, %i MiB, %s\n",
			       blkdev,
			       (int)(blk_sectors(blkdev) / 2048u),
			       blk_describe(blkdev));
		}
	}
}

static void usb_show_devices(void)
{
	const usb_device *dev;
	char id_text[USB_ID_TEXT];
	char class_text[USB_CLASS_TEXT];
	int count;
	int bound;
	int hubs;
	int i;

	count = usb_device_count();

	usb_info_label("Devices:");
	if(count == 0)
	{
		printf("none\n");

		/* Two ways to end up with an empty list, and they are opposite
		   problems. Nothing answered a port is the ordinary one; something
		   answered and did not survive being enumerated is a failure, and
		   the counters above are what tell them apart. */
		if(usb_errors() != 0)
		{
			printf("  Something did answer a root port and did not survive being\n");
			printf("  enumerated: the failure count above is not zero, and the last\n");
			printf("  error names the step that gave up. So this empty list is a\n");
			printf("  failure rather than an empty controller.\n");
			return;
		}

		printf("  Every root port was reset and none of them answered, so nothing\n");
		printf("  is plugged in -- and no transfer was needed to find that out,\n");
		printf("  which is why the counters above are zero. That is an empty\n");
		printf("  controller, not a broken one; the frame rate is what says the\n");
		printf("  controller itself is alive.\n");
		printf("  \"make run USB=hid\" plugs a keyboard and a mouse in. It is\n");
		printf("  not the default because QEMU then routes input to them, and\n");
		printf("  there is no HID driver yet -- the machine boots and cannot\n");
		printf("  be typed at. That driver is the next thing missing here.\n");
		return;
	}

	bound = 0;
	hubs  = 0;

	for(i = 0; i < count; i++)
	{
		dev = usb_device_get(i);
		if(dev == 0) continue;
		if(dev->driver != 0 && strcmp(dev->driver, "none") != 0) bound++;
		if(dev->iface_class == USB_CLASS_HUB) hubs++;
	}

	printf("%i enumerated, ", count);
	if(bound == 0)
	{
		printf("none with a driver\n");
	} else {
		printf("%i with a driver\n", bound);
	}

	printf("  ");
	fs_print_right_text("Port", 6);
	fs_print_right_text("Addr", 6);
	fs_print_right_text("Speed", 6);
	fs_print_right_text("ID", 11);
	fs_print_right_text("Class", 10);
	fs_print_right_text("EPs", 4);
	printf("  ");
	ps_print_left("Driver", 9);
	printf("What it says it is\n");

	for(i = 0; i < count; i++)
	{
		dev = usb_device_get(i);
		if(dev == 0) continue;

		/* "0627:0001", the way lsusb prints an id and the form a search
		   engine takes. */
		net_hex_text((uint32_t)dev->vendor, 4, id_text);
		id_text[4] = ':';
		net_hex_text((uint32_t)dev->product, 4, id_text + 5);

		/* "03:01:01" -- class, subclass and protocol, which are only
		   meaningful as a triple, in the same colon form "lspci" uses for
		   the pair it prints. */
		net_hex_text((uint32_t)dev->iface_class, 2, class_text);
		class_text[2] = ':';
		net_hex_text((uint32_t)dev->iface_subclass, 2, class_text + 3);
		class_text[5] = ':';
		net_hex_text((uint32_t)dev->iface_protocol, 2, class_text + 6);

		printf("  ");
		mem_print_right((uint32_t)dev->port, 6);
		mem_print_right((uint32_t)dev->address, 6);
		fs_print_right_text(usb_speed_text(dev->speed), 6);
		fs_print_right_text(id_text, 11);
		fs_print_right_text(class_text, 10);
		mem_print_right((uint32_t)dev->endpoints, 4);
		printf("  ");

		/* usb.h promises this is never null; the guard is here because a null
		   would print as nothing at all and leave an empty column that looks
		   like a device with no driver rather than like a bug. */
		ps_print_left((dev->driver != 0) ? dev->driver : "?", 9);

		printf("%s\n", usb_class_text(dev->iface_class, dev->iface_subclass,
		                              dev->iface_protocol));

		usb_show_endpoints(dev);

		/* For a disk, the block device number it took -- which is the one
		   thing on this screen a person then has to type, and the only piece
		   of the answer that is not in the USB descriptors. A unit that was
		   refused says so instead, because "no number" and "not listed" look
		   identical otherwise. */
		usb_show_storage_line(dev);
	}

	/* Why the EPs column may be smaller than the device's own descriptor
	   says. Printed once, under the table, because it is a property of the
	   listing and not of any one row. */
	printf("\n");
	printf("  Endpoint 0 is in no configuration, and isochronous endpoints\n");
	printf("  are dropped on purpose (see usb.h). Neither is listed.\n");

	if(bound == 0)
	{
		printf("  No device has a driver. Enumeration finished -- port reset,\n");
		printf("  address given, descriptors read, configuration set -- so every\n");
		printf("  number above came off the wire. What is missing is the layer\n");
		printf("  above: nothing here claims a class yet, so nobody polls those\n");
		printf("  endpoints. The bus works; there is no driver sitting on it.\n");
	}

	if(hubs != 0)
	{
		printf("  A hub is among them, and hubs are absent on purpose -- usb.h\n");
		printf("  lists them next to isochronous transfers and USB 3. So the hub\n");
		printf("  enumerated and nothing plugged into it did: those are ports\n");
		printf("  only a hub driver could reset. QEMU produces this by itself --\n");
		printf("  it inserts a hub once more than two devices are attached.\n");
	}
}

/* What the transfers add up to. Counted by the core across every device, so
*  they are the bus's total and not any one device's -- which is what makes
*  them useful when the question is whether anything has moved at all. */
static void usb_show_counters(void)
{
	const char *error;

	usb_info_label("Transfers:");
	mem_print_right(usb_transfers(), 1);
	printf(" attempted, ");
	mem_print_right(usb_errors(), 1);
	printf(" failed\n");

	error = usb_last_error();

	usb_info_label("Last error:");
	if(error == 0 || error[0] == EOS)
	{
		printf("none since boot\n");
	} else {
		printf("%s\n", error);
	}

}

static void usb_show_bus(void)
{
	printf("USB bus:\n");

	if(!usb_present())
	{
		usb_explain_absent();
		return;
	}

	usb_info_label("Controller:");
	printf("%s\n", usb_hc_name());

	/* THE TWO LINES BELOW ARE THE ONLY ONES THAT ASK uhci.h, and they are
	   behind uhci_present() because of the very layering this command
	   describes. Everything else here goes through usb.h and would print
	   the same for an OHCI or xHCI driver that filled in usb_hc_ops; the
	   info string and the frame counter belong to one particular
	   controller, and asking them about another one would answer 0 -- which
	   reads as "the schedule is stopped" and would be a lie about a bus
	   that is working perfectly. */
	if(uhci_present())
	{
		/* The controller's own account of itself, in its own words. The one
		   line here this file did not compose, and it carries what only
		   uhci.c knows: where the registers are, how many root ports there
		   are, what the BIOS had done to the legacy support register before
		   the driver took it away, and whether the driver polls or takes an
		   interrupt. It is longer than eighty columns and is allowed to
		   wrap -- breaking it up would mean parsing a string uhci.c owns. */
		usb_info_label("It reports:");
		printf("%s\n", uhci_info());

		usb_show_frames();
	} else {
		usb_info_label("Frames:");
		printf("not asked -- %s is not the UHCI driver\n", usb_hc_name());
	}

	usb_show_counters();
	usb_show_devices();
}

/* --- the commands themselves --------------------------------------------- */

void listpci(char *cmd)
{
	if(prmc(cmd) != 0)
	{
		printf("Syntax: lspci\n");
		printf("\t          List the devices the PCI enumeration found\n");
		return;
	}

	net_show_pci();
}

void listusb(char *cmd)
{
	/* No options. There are at most eight devices and two root ports, so
	   there is nothing here worth filtering out -- and the command is typed
	   when something does not work, which is exactly when the line somebody
	   would have filtered away is the one that explains it. */
	if(prmc(cmd) != 0)
	{
		printf("Syntax: lsusb\n");
		printf("\t          Show the USB controller, whether its schedule is\n");
		printf("\t          running, and the devices that were enumerated\n");
		return;
	}

	usb_show_bus();
}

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
