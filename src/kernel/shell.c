/* TomatOS - the kernel shell
*  Desc: What happens to a typed line that is not one of main.c's
*        built-ins: the program in /BIN it names is started and waited
*        for. Also "cd", "pwd" and "help".
*
*  Since v0.9 every command that only reads or changes what the kernel
*  knows is a program -- ps, df, ifconfig, ping and the rest, listed in
*  docs/commands.md -- and the shell is what finds and starts them. Its
*  working directory is its own (the shell is a kernel task and has no
*  proc), and every program it starts begins there.
*/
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

#include <proc.h>
#include <tty.h>
#include <shell.h>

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

/* 0 when "nogui" was on the kernel command line -- see kernel.c, which
*  has no header for it. */
extern int boot_gui_wanted(void);

static void shell_print_left(const char *text, int width);

static int  fs_drives_found(void);
static void fs_explain_unmounted(void);

static int  run_name_char(char c);
static char run_upper(char c);
static const char *run_path(const char *word);
static const char *run_arguments(char *cmd);
static void run_wait(int pid, const char *name);
static void run_not_found(const char *word, const char *path);
static void help_programs(void);

static unsigned long shell_irq_save(void);
static void shell_irq_restore(unsigned long flags);

/* --- columns -------------------------------------------------------------- */

/* Prints text left-aligned in a field of the given width: the kernel's
*  printf() has no field widths. At most width - 1 characters are put out,
*  so a long name is cut short instead of pushing the column behind it out
*  of line, and there is always at least one space to the next column. */
static void shell_print_left(const char *text, int width)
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

/* --- no filesystem -------------------------------------------------------- */

/* How many drives the ATA driver identified. */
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
*  machine.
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
}

/* --- running a program off the disk ---------------------------------------
*
*  What happens to a word main.c's dispatch does not know. It used to be an
*  error; it is now a lookup, and that single change is what lets a command
*  leave the kernel at all -- "ps" works without a line of it in the kernel
*  because /BIN/PS.ELF is found here, and it is typed exactly as before.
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

/* The shell's working directory, absolute and canonical, and a second
*  buffer to build a path in. Statics for the reason above. */
static char shell_cwd[TOS_PATH_MAX] = "/";
static char shell_scratch[TOS_PATH_MAX];

/* The one place that turns a typed word into the path of a program.
*
*  Returns the path, or 0 when no file could be called that -- an empty word,
*  or one carrying a character run_name_char() refuses. A refusal is not an
*  error to report: nothing on this volume can be called that, so the answer
*  to "is there a program of that name" is simply no. The path stays valid
*  until the next call.
*
*  A word is a name in BIN_DIR, or, once it has a '/' in it, a path of its
*  own, taken from the shell's working directory unless it starts with
*  '/' ("cd"). A name is upper-cased the way the Makefile names the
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

	/* A path is made absolute against the working directory, and "..",
	   "." and doubled slashes go, so the path the error messages print
	   is the file that was looked for. */
	if(is_path)
	{
		strcpy(shell_scratch, run_path_buf);
		if(proc_path_join(shell_cwd, shell_scratch, run_path_buf) != 0)
			return 0;
	}

	return run_path_buf;
}

/* Everything after the command word, as one string, or 0 when there is
*  nothing.
*
*  This deliberately does not go through prmv(). prmv() hands back one word at
*  a time out of a single static buffer -- the trap main.c works around
*  by copying the result out immediately -- so assembling a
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
*  "kill". Two things it deliberately does not do: it does not wait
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
	int fg;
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
		flags = shell_irq_save();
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
			shell_irq_restore(flags);
			return;
		}

		/* Holding the screen, or showing a window on it: it runs beside the
		   shell from now on. See the last two paragraphs above. */
		if(syscall_fb_owner() == pid || syswin_has_window(pid))
		{
			shell_irq_restore(flags);
			return;
		}

		if(console_interrupted())
		{
			/* A shell of its own on the console (/BIN/SH.ELF) names the
			   group of the job it runs as the console's foreground group
			   (TIOCSPGRP). Then Ctrl+C is for that job, as on any Unix
			   terminal: the group ends, the shell this one started goes
			   on, and so does this wait. With nobody named -- every
			   program that is not a shell -- it is what it always was. */
			fg = tty_console_fg();
			if(fg > 0 && fg != pid)
			{
				sysproc_signal_group(fg, -1, TOS_SIGINT, 0);
				shell_irq_restore(flags);
				continue;
			}
			shell_irq_restore(flags);
			taskmgr_task_kill(pid, 0, "Interrupted with Ctrl+C");
			printf("^C\n");
			return;
		}

		/* A program that made the console its own -- a shell of its own,
		   an editor -- is what the user is doing here, and the prompt
		   coming back into it would be two shells reading one keyboard.
		   It gets all the time it wants (tty_console_claimed()). */
		elapsed = timer_get_ticks() - start;
		if(elapsed >= RUN_WAIT_MS && tty_console_claimed(pid))
			start = timer_get_ticks();
		else if(elapsed >= RUN_WAIT_MS || elapsed < 0)
		{
			shell_irq_restore(flags);
			break;
		}

		task_wait(taskmgr_exit_channel(), RUN_POLL_MS);
		shell_irq_restore(flags);
	}

	printf("\n[%s is still running as pid %i after %i seconds. The prompt is\n",
	       name, pid, RUN_WAIT_MS / 1000);
	printf(" back and its output will land in it -- \"kill %i\" stops it.]\n",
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
void run_program(const char *word, char *cmd)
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
	proc_set_cwd(pid, shell_cwd);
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
void run_autostart(const char *line)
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

/* Starts the SSH server at boot when /ETC/SYSTEM.CFG says "sshd = on".
*
*  Called once from main(), before the desktop: the server is for the
*  machine, not for the screen, so a text mode boot or "nogui" starts it
*  just the same. It is started the way every program the kernel starts
*  is -- a session and a group of its own, the console on 0, 1 and 2 --
*  and is never waited for: run_wait() is for what a person typed. Ctrl+C
*  at the console ends only what the shell is waiting for, so nothing at
*  the console stops it; "kill" with the pid printed here does.
*
*  "-D" keeps the server in the foreground of its own process; plain
*  "sshd" would start a second process and end, which a person typing it
*  wants and the boot does not.
*
*  Nothing here waits for the network. The DHCP task is asking for an
*  address in parallel, and sshd waits for it itself (user/sshd/sshd.c):
*  a listener on INADDR_ANY takes connections on whatever address comes,
*  and an sshd that knows the address can say where it listens. Without a
*  network card there is nobody to listen for, and nothing is started. */
void run_sshd(void)
{
	static const char path[] = "/BIN/SSHD.ELF";
	uint32_t size;
	int pid;

	if(!config_sshd()) return;
	if(!net_up())
	{
		printf("sshd: \"sshd = on\", but there is no network card\n");
		return;
	}
	if(!fat_mounted() || fat_size(path, &size) != 0)
	{
		printf("sshd: \"sshd = on\", but there is no %s\n", path);
		return;
	}
	pid = exec_spawn_path(path, "-D", TASK_PRIORITY_NORMAL);
	if(pid < 0)
	{
		printf("sshd: %s could not be loaded: %s\n", path, exec_last_error());
		return;
	}
	taskmgr_task_start(pid);
	printf("sshd: started at boot (pid %d)\n", pid);
}


/* --- waiting --------------------------------------------------------------- */

/* Interrupts off, and back to what the caller had.
*
*  The wait in system.h only closes the lost wakeup race if the condition is
*  tested with interrupts already off, so the task_wait() in run_wait() is
*  wrapped in these two. net.c, kb.c and syscall.c each have a pair and
*  every one of them is static to its file; there is no global one, and six lines of inline
*  assembly are cheaper than a new cross-file interface for them.
*
*  pushfl before cli, so a caller that already held interrupts off gets them
*  back off and one that did not gets them back on. */
static unsigned long shell_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void shell_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

void shell_command_starts(void)
{
	console_interrupt_clear();
}

/* --- cd and pwd ------------------------------------------------------------
*
*  The shell's working directory: where a relative path typed to it starts,
*  and where every program it starts begins (proc_set_cwd()). It is checked
*  when it is set -- a directory that is then deleted under it is found out
*  by the next program, which says so the way it would for any path. */
void shell_cd(char *cmd)
{
	const char *arg;
	fat_stat st;
	int rc;

	arg = run_arguments(cmd);
	if(arg == 0) arg = "/";

	rc = proc_path_join(shell_cwd, arg, shell_scratch);
	if(rc != 0)
	{
		printf("cd: %s: the path is too long\n", arg);
		return;
	}

	if(!fat_mounted())
	{
		printf("cd: no filesystem is mounted.\n");
		return;
	}

	rc = fat_stat_path(shell_scratch, &st);
	if(rc < 0)
	{
		printf("cd: %s: no such directory\n", shell_scratch);
		return;
	}
	if(!st.is_dir)
	{
		printf("cd: %s is a file, not a directory\n", shell_scratch);
		return;
	}

	strcpy(shell_cwd, shell_scratch);
}

void shell_pwd(void)
{
	printf("%s\n", shell_cwd);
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
		shell_print_left(name, BIN_NAME_WIDTH);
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
	printf("\tcd DIR    Change the directory programs start in, pwd shows it\n");
	printf("\ttaskmgr   List and control tasks, kernel tasks included\n");
	printf("\tmem       Show memory usage, mem -t tests the heap\n");
	printf("\tpage      Show paging state, page -t tests paging\n");
	printf("\tuser      Ring 3 demo, user -t tests the system calls,\n");
	printf("\t          user -i tests the address space isolation\n");
	printf("\treboot    Restart the computer\n");
	printf("\texit      Exit the shell\n");
	printf("\tCtrl+C    Stops what is running; at the prompt, drops the line\n");
	printf("ps, df, ifconfig, ping and the rest are programs: see below.\n");

	printf("\n");
	help_programs();
}
