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
    0,   0,   0,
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
    0,   0,   0,
    0,	/* F11 Key */
    0,	/* F12 Key */
    0,	/* All other keys are undefined */
};


volatile unsigned char last_key;
volatile unsigned char special_key = EOS;
int shift = 0;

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

 void keyboard_handler(struct regs *r)
{
    unsigned char scancode;
	
    /* Read from the keyboard's data buffer */
    scancode = inportb(0x60);
	special_key = scancode;
    if (scancode == (42|0x80) || scancode == (54|0x80))
    {
      shift = 0;
    }
   else if (scancode == 42 || scancode == 54)
   {
      //then it was shift
      shift = 1;
   }
    else if (scancode <= 127)
    {
      if (shift==1)
      {
         last_key = kbdde_b[scancode];
      }
      else
      {
         last_key = kbdde_s[scancode];
      }

      /* A key is in the slot: wake whoever is waiting for one. This is
      *  interrupt context, which is what task_wake() is built for -- it walks
      *  the task table, stores states and returns. Nothing else may creep in
      *  here: no printing, no drain, no switch.
      *
      *  Only when there really is a character. A scancode that maps to 0 -- a
      *  modifier, a function key -- leaves last_key at EOS, so every waiter's
      *  condition is still false and the wake would buy nothing but the walk
      *  over the table. */
      if (last_key != EOS)
      {
         task_wake(KB_WAIT_CHANNEL);
      }
    }
	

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
*  once: the shell takes it as "draw the line again", since the screen it
*  printed its prompt on is gone. */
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
*  (syscall.c, SYS_GETCH and SYS_PEEKCH) and noted here, so that a program
*  waiting in getch() for a line is stopped by it rather than handed a
*  character it has no use for.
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
		if(con_in_tail - con_in_head >= CON_IN_SIZE) break;
		con_in[con_in_tail % CON_IN_SIZE] = keys[i];
		con_in_tail++;
	}
	kb_irq_restore(flags);

	if(i > 0) task_wake(CON_IN_CHANNEL);
	return i;
}

void console_wake(void)
{
	task_wake(CON_IN_CHANNEL);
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
*  Ctrl+C from behind it would reorder what the user typed. */
int console_interrupted(void)
{
	unsigned long flags;
	int owner;
	int hit;

	flags = kb_irq_save();

	hit = con_intr;
	con_intr = 0;

	if(!hit)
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

/* gets() has been removed: the function returned a pointer to a local array
*  (undefined behaviour), had no caller at all, and scan() does the same job
*  through an output parameter. */

/* Careful: scan() copies the result to 'var' with strcpy() without knowing
*  its size. The destination buffer must therefore hold at least SCAN_BUFSZ
*  bytes. Without changing the signature (the declaration lives in stdio.h)
*  this cannot be solved more cleanly; at least the internal buffer is now
*  bounded and the maximum copy length is thus known. */
#define SCAN_BUFSZ 80

void scan(char* var)
  {
    unsigned char ky;
    static char ret[SCAN_BUFSZ];
    int i=0;

    do
    {
      ky = getch();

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
  *  bytes. */
  void scan_h(char* var, int out)
  {
    unsigned char ky;
    static char ret[SCAN_BUFSZ];
    int i=0;

    do
    {
      ky = getch();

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
  
void kb_flush()
{
	special_key = EOS;
}
