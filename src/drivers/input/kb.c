/* TomatOS - v0.1 pre Alpha
*  By:   Jens Köhler (eltomato@googlemail.com)
*  Desc: Keyboard driver
*
*  Notes: No warranty expressed or implied. Use at own risk.
*  Some content is copyright by Brandon F. (friesenb@gmail.com)
*/

#include <system.h>
#include <syscall.h>
#include <string.h>
#include <stdio.h>

/* German keyboard layout, unshifted. The array is indexed by scancode, so no
*  entry may ever be moved.
*  The character values are CP437 code points, because the VGA text mode
*  renders CP437 and not Latin-1 - with the former Latin-1 values, typed
*  umlauts showed up as completely different characters. */
unsigned char kbdde_s[128] =
{
    0,  27, '1', '2', '3', '4', '5', '6', '7', '8',	/* 9 */
  '9', '0', 0xE1 /* ß */, 0x27 /* ´ key (CP437 has no acute accent) */, '\b',	/* Backspace */
  '\t',			/* Tab */
  'q', 'w', 'e', 'r',	/* 19 */
  't', 'z', 'u', 'i', 'o', 'p', 0x81 /* ü */, '+', '\n',		/* Enter key */
    0,			/* 29   - Control */
  'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', 0x94 /* ö */,	/* 39 */
 0x84/* ä */, '^',   0,		/* Left shift */
 '#', 'y', 'x', 'c', 'v', 'b', 'n',			/* 49 */
  'm', ',', '.', '-',   0,					/* Right shift */
  '*',
    0,	/* Alt */
  ' ',	/* Space bar */
    0,	/* Caps lock */
    0,	/* 59 - F1 key ... > */
    0,   0,   0,   0,   0,   0,   0,   0,
    0,	/* < ... F10 */
    0,	/* 69 - Num lock*/
    0,	/* Scroll Lock */
    0,	/* Home key */
    0,	/* Up Arrow */
    0,	/* Page Up */
  '-',
    0,	/* Left Arrow */
    0,
    0,	/* Right Arrow */
  '+',
    0,	/* 79 - End key*/
    0,	/* Down Arrow */
    0,	/* Page Down */
    0,	/* Insert Key */
    0,	/* Delete Key */
    0,   0,
  '<',	/* 86 - the 102nd key, between left shift and Y */
    0,	/* F11 Key */
    0,	/* F12 Key */
    0,	/* All other keys are undefined */
};
/* Same layout with shift held down; CP437 code points as above, so this table
*  yields the uppercase umlauts. */
unsigned char kbdde_b[128] =
{
    0,  27, '!', '\"', 0x15 /* § */, '$', '%', '&', '/', '(',	/* 9 */
  ')', '=', 0xE1 /* ß */, '`', '\b',	/* Backspace */
  '\t',			/* Tab */
  'Q', 'W', 'E', 'R',	/* 19 */
  'T', 'Z', 'U', 'I', 'O', 'P', 0x9A /* Ü */, '*', '\n',		/* Enter key */
    0,			/* 29   - Control */
  'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', 0x99 /* Ö */,	/* 39 */
 0x8E/* Ä */, 0xF8 /* ° */,   0,		/* Left shift */
 0x27, 'Y', 'X', 'C', 'V', 'B', 'N',			/* 49 */
  'M', ';', ':', '_',   0,					/* Right shift */
  '*',
    0,	/* Alt */
  ' ',	/* Space bar */
    0,	/* Caps lock */
    0,	/* 59 - F1 key ... > */
    0,   0,   0,   0,   0,   0,   0,   0,
    0,	/* < ... F10 */
    0,	/* 69 - Num lock*/
    0,	/* Scroll Lock */
    0,	/* Home key */
    0,	/* Up Arrow */
    0,	/* Page Up */
  '-',
    0,	/* Left Arrow */
    0,
    0,	/* Right Arrow */
  '+',
    0,	/* 79 - End key*/
    0,	/* Down Arrow */
    0,	/* Page Down */
    0,	/* Insert Key */
    0,	/* Delete Key */
    0,   0,
  '>',	/* 86 - the 102nd key */
    0,	/* F11 Key */
    0,	/* F12 Key */
    0,	/* All other keys are undefined */
};

/* AltGr, the third layer of the German layout.
*
*  ONE TABLE FOR BOTH KEYBOARDS, and that is why it is not a third array of
*  128 like the two above. The plain and shifted layers exist twice -- here,
*  indexed by PS/2 scancode, and again in src/drivers/usb/usbhid.c, indexed by
*  HID usage ID -- because each is a dense array in one keyboard's alphabet,
*  and keeping the two copies in step is the long comment over there. The
*  AltGr layer is ten keys out of a hundred; two more dense arrays would be
*  mostly zeroes and one more pair to keep in step by hand. So each row here
*  names its key in BOTH alphabets, the scancode and the usage of the same key
*  side by side where a mismatch shows, and both drivers read this one table
*  through kb_char(). There is no mirror, so there is nothing that can drift.
*
*  The characters are CP437 like everything else the keyboard delivers. The
*  set is what a German key cap has printed on its lower right, minus the two
*  that CP437 cannot spell: the euro sign (AltGr+E) and the superscript three
*  (AltGr+3) -- 0xFD is a superscript two, but there is no three to go with it.
*  Every key that is not in this table delivers nothing under AltGr. */
typedef struct
{
	unsigned char scancode;   /* PS/2 set 1 make code, never E0-prefixed */
	unsigned char usage;      /* USB HID keyboard page                   */
	unsigned char ch;         /* CP437                                   */
} kb_altgr_key;

static const kb_altgr_key kb_altgr_keys[] =
{
	{ 0x10, 0x14, '@'  },     /* Q                                       */
	{ 0x03, 0x1F, 0xFD },     /* 2, superscript two                      */
	{ 0x08, 0x24, '{'  },     /* 7                                       */
	{ 0x09, 0x25, '['  },     /* 8                                       */
	{ 0x0A, 0x26, ']'  },     /* 9                                       */
	{ 0x0B, 0x27, '}'  },     /* 0                                       */
	{ 0x0C, 0x2D, '\\' },     /* sharp s                                 */
	{ 0x1B, 0x30, '~'  },     /* +                                       */
	{ 0x56, 0x64, '|'  },     /* the 102nd key, < and >                  */
	{ 0x32, 0x10, 0xE6 }      /* M, micro sign                           */
};

#define KB_ALTGR_KEYS (sizeof(kb_altgr_keys) / sizeof(kb_altgr_keys[0]))

/* The character one key press produces, for both keyboards.
*
*  Each driver looks the key up in its own two tables and hands both answers
*  in, with the modifiers it saw and the key's code in its own alphabet
*  (KB_USAGE in flags says which); this decides between them. It is one
*  function rather than a rule each driver follows, because the ORDER of the
*  decisions below is exactly what two copies get subtly different, and a
*  Ctrl+AltGr+Q that depends on which bus the keyboard is on is the asymmetry
*  usbhid.c's layout notes exist to prevent.
*
*  The order, and why:
*
*    - AltGr first. Under AltGr a key is its row in kb_altgr_keys[] or nothing
*      at all, with Shift ignored (the German layout puts nothing CP437 has on
*      Shift+AltGr) and Ctrl ignored as well. The second is a decision, not a
*      tie broken at random: Windows builds AltGr out of Ctrl+Alt, and a
*      virtual machine on a Windows host or a remote desktop may hand the
*      guest a left Ctrl along with every AltGr. Letting Ctrl win would turn
*      AltGr+Q into Ctrl+Q there and make '@' untypable.
*    - Then Ctrl, which turns A..Z into the control codes 1..26 -- Ctrl+C is 3
*      -- with or without Shift, and every other key into nothing. The letter
*      comes from the UNSHIFTED layer, so it is the one on the key cap and
*      QWERTZ is respected: Ctrl+Z is 26 on the key that says Z. Three of the
*      codes are keys of their own as well: Ctrl+H is 8, Ctrl+I is 9 and
*      Ctrl+J is 10, the bytes Backspace, Tab and Enter deliver, and nothing
*      after this point can tell them apart. That is how a Unix terminal has
*      always done it, and it is accepted here for the same reason: the slot
*      holds a byte, not an event.
*    - Then Shift, then neither: the two layers there always were.
*
*  Left Alt is not a modifier here at all and has no flag. A key pressed with
*  it delivers what it delivers without it, as it always has. */
unsigned char kb_char(int flags, unsigned char code,
                      unsigned char plain, unsigned char shifted)
{
	unsigned int i;

	if(flags & KB_ALTGR)
	{
		for(i = 0; i < KB_ALTGR_KEYS; i++)
		{
			if(code == ((flags & KB_USAGE) ? kb_altgr_keys[i].usage
			                               : kb_altgr_keys[i].scancode))
				return kb_altgr_keys[i].ch;
		}
		return 0;
	}

	if(flags & KB_CTRL)
	{
		if(plain >= 'a' && plain <= 'z')
			return (unsigned char)(plain - 'a' + 1);
		return 0;
	}

	if(flags & KB_SHIFT)
		return shifted;

	return plain;
}


volatile unsigned char last_key;
volatile unsigned char special_key = EOS;

/* The modifiers that are held down right now, one bit per KEY rather than
*  one per modifier.
*
*  This replaces a single 'shift' flag that either shift key's release
*  cleared, so holding both and letting go of one dropped shift while a finger
*  was still on it. With Ctrl and AltGr now meaning something that would have
*  become three flags with the same flaw. A bit per key is what a USB keyboard
*  reports anyway -- its modifier byte has left and right apart -- and the two
*  keyboards should not disagree about a two-handed chord. kb_char() only asks
*  "any shift", "any ctrl", "AltGr". */
#define KB_HELD_LSHIFT 0x01
#define KB_HELD_RSHIFT 0x02
#define KB_HELD_LCTRL  0x04
#define KB_HELD_RCTRL  0x08
#define KB_HELD_ALTGR  0x10
static unsigned char kb_held = 0;

/* The prefix state of the scancode stream; see keyboard_handler(). */
static int kb_e0 = 0;
static int kb_pause_left = 0;

/* The channel a task blocks on while it waits for a key.
*
*  It is the address of last_key itself: the thing that is waited for, which is
*  what system.h asks for and what makes the pairing obvious -- the handler
*  writes last_key and wakes the same address, and nothing ever reads through
*  the pointer. special_key deliberately has no channel: getchs() is a
*  non-blocking read and nobody waits on it, so a wake there would cost a walk
*  over the task table for no waiter.
*
*  The cast is only about the qualifier. last_key is volatile, task_wake()
*  takes a plain const void *, and handing one to the other without saying so
*  is a warning about a discarded qualifier rather than a real conversion. */
#define KB_WAIT_CHANNEL ((const void *)&last_key)

/* The channel of the console as a terminal: woken whenever a key may have
*  become available to a console reader, WHICHEVER keyboard is the console's
*  at the time -- the physical one, or the queue the desktop's Terminal
*  fills -- and whenever the keyboard changes hands.
*
*  getch() does not need it: it knows which of the two it is reading and
*  waits on that one, asking again at every turn. The console descriptor's
*  line discipline (tty.c) and poll() cannot do that. poll() takes ONE
*  channel from each descriptor and has to be told about a key whichever way
*  it came, and a channel that changed with the screen's owner would be
*  stale the moment the desktop starts or ends. So every place below that
*  delivers a key wakes this as well as its own channel. A wake costs a walk
*  over the task table; a key typed into the desktop wakes a console reader
*  that then finds nothing for itself and blocks again, once per keystroke.
*
*  Only the address is used, never the value. */
static char con_any;
#define CON_ANY_CHANNEL ((const void *)&con_any)

/* Upper bound on one wait inside getch(), in milliseconds.
*
*  getch() blocks until a key arrives however long that takes -- the loop
*  around the wait sees to that -- so this is not a deadline, it is the safety
*  net system.h asks every waiter on hardware to carry. If a wake is ever
*  missed the read degrades to polling five times a second instead of to a
*  keyboard that is dead until the next keystroke that happens to land while
*  somebody else is waiting. Five wakeups a second on an idle machine is
*  nothing next to the thousand ticks the timer produces anyway. */
#define KB_WAIT_MS 200

/* EFLAGS.IF, tested to find out whether the caller arrived inside a critical
*  section of its own. */
#define KB_EFLAGS_IF 0x200

/* net.c has a pair of these but they are static to that file, and there is no
*  global one; a handful of lines is cheaper than a new cross-file interface.
*  Saving the flags and clearing IF is the only form that is safe in a caller
*  that may already have interrupts off -- a plain enable() at the end would
*  hand them back on to somebody who had deliberately switched them off. */
static unsigned long kb_irq_save(void)
{
    unsigned long flags;

    __asm__ __volatile__ ("pushfl; popl %0; cli"
                          : "=r" (flags) : : "memory");
    return flags;
}

static void kb_irq_restore(unsigned long flags)
{
    __asm__ __volatile__ ("pushl %0; popfl"
                          : : "r" (flags) : "memory", "cc");
}

/* IRQ1: one byte of scancode set 1 per interrupt.
*
*  A KEY IS NOT ALWAYS ONE BYTE, and this used to assume it was. The keys a
*  PC/XT keyboard did not have -- right Ctrl, AltGr, the arrow block, keypad
*  Enter and '/' -- arrive as 0xE0 followed by a code that the old keys
*  already use: E0 1D is right Ctrl where 1D is left Ctrl, E0 38 is AltGr
*  where 38 is left Alt, E0 35 is keypad '/' where 35 is the '-' key. Reading
*  the second byte on its own, as before, made keypad '/' type '-'. So E0 is
*  remembered and consumed by the very next byte, make OR break -- a release
*  is prefixed exactly like the press, and a flag that only a press cleared
*  would leave an arrow key's E0 hanging over the next key typed.
*
*  Of the E0 keys, these mean something here:
*
*    - E0 1D / E0 9D, right Ctrl, and E0 38 / E0 B8, AltGr, press and release.
*      Left Ctrl (1D / 9D) is tracked the same way. Left Alt (38) is not:
*      kb_char() has no use for it.
*    - E0 1C, keypad Enter, which is '\n', and E0 35, keypad '/', which is '/'.
*      The USB table in usbhid.c gives the same two keys the same two
*      characters.
*
*  Everything else after an E0 delivers nothing, as the arrows, Home, Insert,
*  the Windows keys and the rest always did. That includes E0 2A and E0 AA
*  (and E0 36 / E0 B6 for the right shift), which are not keys at all: some
*  keyboards wrap an arrow key in a fake shift press or release, so that the
*  arrow means the same whatever Num Lock and the real shift are doing. Read
*  without the prefix they are a shift press and a shift release, and the
*  user's own shift would be dropped half way through a word. With it, they
*  are unknown E0 keys like any other.
*
*  Pause is the one key with a prefix of its own: E1 1D 45 E1 9D C5, all on
*  the press and nothing on the release. Read byte by byte that is a left Ctrl
*  press, Num Lock and a left Ctrl release, which comes out even only because
*  the release follows -- and would let go of a left Ctrl that is really held,
*  if a keyboard ever sent the sequence with one down (a standard one sends
*  Ctrl+Pause as Break, E0 46, instead). Rather than lean on that, each E1
*  swallows the two bytes after it, which is what the sequence means.
*
*  special_key still gets every raw byte, prefixes included; getchs() hands
*  out the scancode and that is all it ever did. */
void keyboard_handler(struct regs *r)
{
    unsigned char scancode;
    unsigned char code;
    unsigned char bit;
    unsigned char plain;
    unsigned char shifted;
    unsigned char ch;
    int extended;
    int flags;

    /* Read from the keyboard's data buffer */
    scancode = inportb(0x60);
    special_key = scancode;

    if(kb_pause_left > 0)
    {
        kb_pause_left--;
        return;
    }

    if(scancode == 0xE1)
    {
        kb_pause_left = 2;
        kb_e0 = 0;
        return;
    }

    if(scancode == 0xE0)
    {
        kb_e0 = 1;
        return;
    }

    extended = kb_e0;
    kb_e0 = 0;
    code = scancode & 0x7F;

    /* The modifiers, on press and on release alike. The two shifts are only
    *  shifts without the prefix -- see E0 2A above. */
    bit = 0;
    if(code == 0x1D)
        bit = extended ? KB_HELD_RCTRL : KB_HELD_LCTRL;
    else if(code == 0x38 && extended)
        bit = KB_HELD_ALTGR;
    else if(code == 0x2A && !extended)
        bit = KB_HELD_LSHIFT;
    else if(code == 0x36 && !extended)
        bit = KB_HELD_RSHIFT;

    if(bit != 0)
    {
        if(scancode & 0x80)
            kb_held &= (unsigned char)~bit;
        else
            kb_held |= bit;
        return;
    }

    /* Any other release: there is nothing to deliver for a key coming up. */
    if(scancode & 0x80)
        return;

    if(extended)
    {
        /* Neither 0x1C nor 0x35 has a row in kb_altgr_keys[], so passing the
        *  bare code on below cannot pick up an AltGr character meant for an
        *  unprefixed key. Any other E0 code could -- E0 10 is a media key,
        *  10 is Q -- which is why they stop here. */
        if(code == 0x1C)
            plain = '\n';
        else if(code == 0x35)
            plain = '/';
        else
            return;
        shifted = plain;
    }
    else
    {
        plain = kbdde_s[code];
        shifted = kbdde_b[code];
    }

    flags = 0;
    if(kb_held & (KB_HELD_LSHIFT | KB_HELD_RSHIFT))
        flags |= KB_SHIFT;
    if(kb_held & (KB_HELD_LCTRL | KB_HELD_RCTRL))
        flags |= KB_CTRL;
    if(kb_held & KB_HELD_ALTGR)
        flags |= KB_ALTGR;

    ch = kb_char(flags, code, plain, shifted);

    /* Only a real character goes into the slot. A key with none -- a
    *  function key, an arrow, Ctrl+1 -- used to be stored as well, as the 0
    *  its table entry holds, and 0 is EOS: pressing one of them while a
    *  character was still unread quietly threw the character away. With
    *  Ctrl and AltGr now pressed in the middle of typing, that would have
    *  become a lost keystroke whenever a reader was a little slow, so the
    *  slot is left alone instead -- which is what kb_inject() has always
    *  done for the same 0.
    *
    *  And then wake whoever is waiting for one. This is interrupt context,
    *  which is what task_wake() is built for -- it walks the task table,
    *  stores states and returns. Nothing else may creep in here: no
    *  printing, no drain, no switch. */
    if(ch == EOS)
        return;

    last_key = ch;
    task_wake(KB_WAIT_CHANNEL);
    task_wake(CON_ANY_CHANNEL);
}

void keyboard_install()
{
    last_key = EOS;
    irq_install_handler(1, keyboard_handler);
}

/* The console's own keyboard, explained further down at console_input().
*  Declared here because getch() and getchn() read it. */
#define CON_IN_SIZE     64u
#define CON_IN_CHANNEL  ((const void *)con_in)

static volatile unsigned char con_in[CON_IN_SIZE];
static volatile unsigned int  con_in_head;     /* next to be taken  */
static volatile unsigned int  con_in_tail;     /* next to be filled */
static volatile int           con_intr;        /* Ctrl+C was seen   */

/* Whether Ctrl+C is the console's request to stop the program (1), or a
*  byte like any other that the program reading the console wants to see
*  for itself (0) -- termios's ISIG, which tty.c owns and passes on through
*  console_set_isig() whenever it changes. Every place in this file that
*  treats Ctrl+C specially asks it: console_interrupted(), which the shell
*  uses to stop a program, and console_input(), which throws away the
*  Terminal's type-ahead in front of a Ctrl+C. An editor in raw mode gets
*  its Ctrl+C, and the type-ahead before it, in the order they were typed. */
static volatile int           con_isig = 1;

/* Bound on waiting for the screen's previous owner to end, see below. */
#define CON_AWAIT_MS     1000
#define CON_AWAIT_STEP     50

static unsigned char con_take(void);
static void con_await_end(int pid);

/* Waits for a key and returns it.
*
*  This used to halt in a loop, and the loop was the problem rather than the
*  halt: the task stayed TASK_STATE_RUNNING throughout, so the scheduler kept
*  electing a task whose whole turn was one comparison and a hlt, once per time
*  slice for as long as nobody typed. A shell sitting at its prompt -- which is
*  what this machine does most of the time -- was costing a full share of the
*  CPU to wait.
*
*  Now it blocks on the channel the keyboard handler wakes, in the idiom
*  system.h spells out and for the reason it gives: interrupts are off across
*  the test AND the block, so the keystroke that arrives in between cannot be
*  lost, and the condition is re-tested after every wake rather than trusted.
*  Two tasks can be in here at once -- the console and a program that reads --
*  and both are woken by one key; the one that loses the race finds last_key
*  back at EOS and blocks again, which is exactly what the re-test is for.
*
*  The key is taken with interrupts still off, so the read and the clear cannot
*  have a second keystroke land between them.
*
*  TWO CALLERS CANNOT BLOCK, and both fall back to what this did before.
*
*    - No task is running: the boot path, before the console task exists.
*      task_wait() answers such a caller with "timed out" at once, so the loop
*      around it would turn into a busy spin; the hlt loop is what it was and
*      is still right there.
*    - Interrupts are off on entry. The caller built a critical section out of
*      cli, and task_wait() halts with them ON -- it has to, or nothing could
*      ever wake it -- so blocking would both break that section open and hand
*      the CPU to a task that may walk into the data it is holding. sleep() in
*      timer.c faced exactly this and answered it the same way: fall back to
*      the old loop, which gets nowhere with the keyboard IRQ masked but breaks
*      nobody's invariant. The hlt is dropped in that case for timer_wait()'s
*      reason -- halting with IF clear is a CPU that only a reset leaves --
*      which leaves a spin that is at least interruptible.
*
*  Ring 3 reaches the keyboard through SYS_GETCH and arrives with IF set (tasks
*  start with eflags 0x202 and cli is privileged), and vector 0x80 is a trap
*  gate, so a user program always gets the blocking path.
*
*  WHICH KEYBOARD. Since the shell keeps running while the desktop has the
*  screen (see "The console's own keyboard" below), the keys a getch() is for
*  depend on who asks. The program that has the screen reads the keyboard;
*  everybody else -- the shell, a program it started -- reads what the
*  desktop's Terminal window types, and must not take a physical key from
*  under the desktop. The question is asked again after every wake, because
*  the screen changes hands while a reader waits. And the moment it comes
*  back, a reader that had been waiting for the Terminal is handed Ctrl+R
*  once: the shell takes it as "draw the line again", because what the
*  desktop printed as it ended -- its frame count, "Task N exited" -- is
*  now on the console after the half-typed line. */
unsigned char getch()
{
    unsigned char ky;
    unsigned long flags;
    int routed;
    int owner;
    int waited_for;

    flags = kb_irq_save();

    if(taskmgr_get_currpid() < 0 || (flags & KB_EFLAGS_IF) == 0)
    {
        kb_irq_restore(flags);

        /* last_key is volatile, so the loop cannot be optimised away. */
        while(last_key == EOS)
        {
            if(flags & KB_EFLAGS_IF)
                __asm__ __volatile__("hlt");
        }

        flags = kb_irq_save();
        ky = last_key;
        last_key = EOS;
        kb_irq_restore(flags);
        return ky;
    }

    /* KB_WAIT_MS is a bound on one wait, not on the read: a timeout only
    *  sends the loop round again, and the source is decided anew. */
    waited_for = -1;
    for(;;)
    {
        owner = syscall_fb_owner();
        routed = (owner >= 0 && owner != taskmgr_get_currpid());

        if(routed)
        {
            waited_for = owner;
            ky = con_take();
            if(ky != EOS) break;
            task_wait(CON_IN_CHANNEL, KB_WAIT_MS);
            continue;
        }

        if(waited_for >= 0)
        {
            con_await_end(waited_for);
            ky = CON_KEY_REDRAW;
            break;
        }

        if(last_key != EOS)
        {
            ky = last_key;
            last_key = EOS;
            break;
        }
        task_wait(KB_WAIT_CHANNEL, KB_WAIT_MS);
    }

    kb_irq_restore(flags);

    return ky;
}
unsigned char getchs()
{
	char x;
	x = special_key;
	special_key = EOS;
	return x;
}
/* Delivers a character from somewhere other than the 8042 -- see the
*  declaration in system.h for why this exists at all.
*
*  Structurally it is the tail of keyboard_handler(): store, then wake. Two
*  differences, both deliberate.
*
*  It does NOT go through the scancode tables. A USB HID keyboard reports usage
*  IDs, which are a different alphabet from PS/2 scancodes and carry their own
*  shift state in a separate byte; translating them is the HID driver's job
*  because only it knows what it received. What arrives here is already a
*  character.
*
*  And it takes the interrupt guard, where the handler does not need to: the
*  handler already runs with interrupts off, this may be called from anywhere.
*  last_key is one byte and a store to it cannot tear, but the guard also
*  covers the "was it empty" question a caller may ask around it.
*
*  A character that arrives while one is still unread REPLACES it, which is
*  what the 8042 path does too -- there is one slot and always has been. That
*  is a known limitation of this keyboard layer and not something this function
*  should fix on its own; fixing it means a queue, and then getch(), getchn(),
*  SYS_GETCH and SYS_INPUT all have to agree about it. */
void kb_inject(unsigned char ch)
{
	unsigned long flags;

	/* EOS is the "nothing here" marker, so injecting it would be indis-
	*  tinguishable from an empty slot and would wake every waiter to find
	*  nothing. Modifiers and function keys legitimately produce it. */
	if(ch == EOS) return;

	flags = kb_irq_save();
	last_key = ch;
	kb_irq_restore(flags);

	task_wake(KB_WAIT_CHANNEL);
	task_wake(CON_ANY_CHANNEL);
}

/* The non-blocking read, with the same choice of keyboard as getch(). The
*  desktop's own SYS_INPUT comes through here too and gets the physical key,
*  because it is the screen's owner; a program that is not and asks gets the
*  Terminal's, so even a second program polling SYS_INPUT cannot take the
*  desktop's keys away. */
unsigned char getchn()
{
	unsigned char x;
	unsigned long flags;
	int owner;

	flags = kb_irq_save();
	owner = syscall_fb_owner();
	if(owner >= 0 && owner != taskmgr_get_currpid())
	{
		x = con_take();
	}
	else
	{
		x = last_key;
		last_key = EOS;
	}
	kb_irq_restore(flags);
	return x;
}

/* ------------------------------------------------------------------ */
/* The console's own keyboard                                          */
/* ------------------------------------------------------------------ */

/* WHY THE CONSOLE NEEDS A SECOND KEYBOARD. The shell used to stop while the
*  desktop ran: it waited for the desktop to end, the desktop owned the one
*  key slot, and nothing else was reading. To use the shell in a window, the
*  shell has to keep reading while the desktop keeps reading too -- and with
*  one slot, whoever looks first takes the key. So while a program has the
*  screen, the physical keyboard is its alone, and the console reads from
*  this queue instead, which the desktop fills with what is typed into its
*  Terminal window (SYS_CONWRITE). It is a queue and not a slot because the
*  Terminal hands over keys in batches: a desktop that was busy drawing for
*  a while delivers several at once, and a slot would keep only the last.
*
*  Ctrl+C is part of it. A shell built-in that takes a while -- ping, dhcp,
*  nslookup -- and the shell's wait for a program look for it with
*  console_interrupted(), on whichever keyboard is the console's at the
*  time; a program that reads the key itself has it taken off it on the way
*  (syscall.c, SYS_GETCH and SYS_PEEKCH, and the console descriptor's line
*  discipline in tty.c) and noted here, so that a program waiting for a
*  line is stopped by it rather than handed a character it has no use for.
*  Unless the program turned ISIG off: then Ctrl+C is a byte like the rest,
*  and none of what this paragraph describes happens -- see con_isig.
*
*  A Ctrl+C typed into the Terminal also throws away the keys still in the
*  queue in front of it, as a Unix terminal throws away its type-ahead on
*  an interrupt. Not tidiness: console_interrupted() only takes a Ctrl+C
*  that is the NEXT key, so that it never reaches past what a program has
*  yet to read -- and a program that reads nothing would otherwise leave a
*  Ctrl+C typed after a few other keys behind them for good. Nothing it
*  dropped was going to be read by the program being stopped anyway.
*
*  Everything here runs with interrupts off: the queue is filled from a
*  system call, emptied by any task, and the source a reader picks depends on
*  syscall.c's screen owner, which an exit can clear at any moment. The
*  queue itself is declared above getch(), which reads it. */

/* Takes the oldest key the Terminal typed, or EOS. Interrupts are off. */
static unsigned char con_take(void)
{
	unsigned char c;

	if(con_in_head == con_in_tail) return EOS;
	c = con_in[con_in_head % CON_IN_SIZE];
	con_in_head++;
	return c;
}

/* The screen has just come back from the program that had it. Its exit
*  usually follows within a millisecond -- the desktop gives the screen back
*  first and returns from main() after -- and that exit prints "Task N
*  exited". A shell that redrew its prompt before that line would have it
*  printed across its prompt, so this waits until the owner is gone, for at
*  most CON_AWAIT_MS: a program that gives the screen back and carries on
*  must not keep the prompt away. Interrupts are off and stay off between
*  the test and the wait, as system.h asks. */
static void con_await_end(int pid)
{
	int waited;
	int state;

	for(waited = 0; waited < CON_AWAIT_MS; waited += CON_AWAIT_STEP)
	{
		state = taskmgr_task_state(pid);
		if(state == TASK_STATE_EXITED || state == TASK_STATE_ABORTED ||
		   state == TASK_STATE_NULL)
			return;
		task_wait(taskmgr_exit_channel(), CON_AWAIT_STEP);
	}
}

int console_input(const unsigned char *keys, int n)
{
	unsigned long flags;
	int i;

	flags = kb_irq_save();
	for(i = 0; i < n; i++)
	{
		if(keys[i] == EOS) continue;
		if(keys[i] == CON_KEY_INTR && con_isig) con_in_head = con_in_tail;
		if(con_in_tail - con_in_head >= CON_IN_SIZE) break;
		con_in[con_in_tail % CON_IN_SIZE] = keys[i];
		con_in_tail++;
	}
	kb_irq_restore(flags);

	if(i > 0)
	{
		task_wake(CON_IN_CHANNEL);
		task_wake(CON_ANY_CHANNEL);
	}
	return i;
}

/* The screen has come back to the console (sysfb_drop()). Whatever the
*  Terminal typed and nobody has read yet goes with the Terminal: from now
*  on the console reads the keyboard, and nothing reads this queue until a
*  program has the screen again -- when keys typed into one desktop session
*  would turn up, unasked, as a command in the next. A line half typed in
*  the Terminal is not lost by this; it is in scan()'s buffer already, and
*  scan() prints it again. */
void console_wake(void)
{
	unsigned long flags;

	flags = kb_irq_save();
	con_in_head = con_in_tail;
	kb_irq_restore(flags);

	task_wake(CON_IN_CHANNEL);
	task_wake(CON_ANY_CHANNEL);
}

void console_interrupt_note(void)
{
	con_intr = 1;
}

void console_interrupt_clear(void)
{
	unsigned long flags;

	flags = kb_irq_save();
	con_intr = 0;
	kb_irq_restore(flags);
}

/* Takes a Ctrl+C that is waiting for the console, and says whether there
*  was one. Only a Ctrl+C at the FRONT of the console's keyboard counts: a
*  key typed before it is the running program's to read, and taking the
*  Ctrl+C from behind it would reorder what the user typed.
*
*  With ISIG off the key on the keyboard is the program's, and only a note
*  left by a reader counts -- which no reader leaves while ISIG is off, but
*  one left just before the program switched it off still stops it. */
int console_interrupted(void)
{
	unsigned long flags;
	int owner;
	int hit;

	flags = kb_irq_save();

	hit = con_intr;
	con_intr = 0;

	if(!hit && con_isig)
	{
		owner = syscall_fb_owner();
		if(owner >= 0 && owner != taskmgr_get_currpid())
		{
			if(con_in_head != con_in_tail &&
			   con_in[con_in_head % CON_IN_SIZE] == CON_KEY_INTR)
			{
				con_in_head++;
				hit = 1;
			}
		}
		else if(last_key == CON_KEY_INTR)
		{
			last_key = EOS;
			hit = 1;
		}
	}

	kb_irq_restore(flags);
	return hit;
}

/* For tty.c, see CON_ANY_CHANNEL and con_isig above. */
const void *console_wait_channel(void)
{
	return CON_ANY_CHANNEL;
}

void console_set_isig(int on)
{
	con_isig = on ? 1 : 0;
}

int console_isig(void)
{
	return con_isig;
}

/* gets() has been removed: the function returned a pointer to a local array
*  (undefined behaviour), had no caller at all, and scan() does the same job
*  through an output parameter. */

/* Careful: scan() copies the result to 'var' with strcpy() without knowing
*  its size. The destination buffer must therefore hold at least SCAN_BUFSZ
*  bytes. Without changing the signature (the declaration lives in stdio.h)
*  this cannot be solved more cleanly; at least the internal buffer is now
*  bounded and the maximum copy length is thus known. */
#define SCAN_BUFSZ 80

/* The control codes, and the one that does something.
*
*  Since kb_char() turns Ctrl+A..Z into the bytes 1..26, the keyboard can now
*  hand this every control code there is. Backspace (8) and Enter (10) are
*  handled, and as kb_char() says, Ctrl+H and Ctrl+J are the same bytes and so
*  do the same. Every other one is dropped by the "ky >= 32" test below, which
*  was already there for Tab and Escape and is what keeps Ctrl+A and friends
*  out of the line now: inserting them would put bytes into the command that
*  the screen does not show.
*
*  The one new case is Ctrl+C, which abandons the line the way it does at a
*  Unix shell: what was typed stays on the screen with ^C after it, and the
*  caller gets an EMPTY line back. main() already answers an empty line with
*  nothing but a fresh prompt, so there is no new case for it to learn.
*  scan_h() below does the same, so a masked input can be backed out of too.
*
*  And Ctrl+R, which nobody types: getch() hands it over when the screen
*  comes back to the console from a program that had it (CON_KEY_REDRAW in
*  system.h). The line being typed is on the console too -- the shell's
*  echo went there as well as to the Terminal -- but by then the desktop
*  has printed its last lines after it, so the prompt and what is in the
*  buffer are printed again on a line of their own. The prompt is the
*  caller's, given to scan_prompt(); with none given the line alone is. */
static const char *scan_redraw_prompt;

void scan_prompt(const char *prompt)
{
	scan_redraw_prompt = prompt;
}

void scan(char* var)
  {
    unsigned char ky;
    static char ret[SCAN_BUFSZ];
    int i=0;
    int j;

    do
    {
      ky = getch();

      if(ky == CON_KEY_INTR)
      {
        printf("^C");
        i = 0;
        break;
      }

      if(ky == CON_KEY_REDRAW)
      {
        printf("\n%s", scan_redraw_prompt != 0 ? scan_redraw_prompt : "");
        for(j = 0; j < i; j++)
          putch(ret[j]);
        continue;
      }

      if(ky >= 32 && ky != 127)
      {
        /* Once the buffer is full, further characters are ignored. */
        if(i < SCAN_BUFSZ - 1)
        {
          ret[i] = ky;
          putch(ky);
          i++;
        }
      }

      if(ky == 8 && i > 0)
      {
        
        printf("\b \b");
        
        i--;
        
      }

      
    } while(ky != 10);
    
    ret[i] = '\0';
    printf("\n");
    
	strcpy(var, ret);
  }
  
  /* Same restriction as for scan(): 'var' must hold at least SCAN_BUFSZ
  *  bytes. Control codes as for scan(), Ctrl+C included. */
  void scan_h(char* var, int out)
  {
    unsigned char ky;
    static char ret[SCAN_BUFSZ];
    int i=0;

    do
    {
      ky = getch();

      if(ky == CON_KEY_INTR)
      {
        printf("^C");
        i = 0;
        break;
      }

      if(ky >= 32 && ky != 127)
      {
        /* Once the buffer is full, further characters are ignored. */
        if(i < SCAN_BUFSZ - 1)
        {
          ret[i] = ky;
          printf("%c", out);
          i++;
        }
      }

      if(ky == 8 && i > 0)
      {
        
        printf("\b \b");
        
        i--;
        
      }

      
    } while(ky != 10);
    
    ret[i] = '\0';
    printf("\n");
    
	strcpy(var, ret);
  }
  
/* Forgets the keys waiting in the special slot. The ordinary slot is
*  emptied by getchn(), which every caller of this calls after it. */
void kb_flush()
{
	special_key = EOS;
}
