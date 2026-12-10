/* TomatOS - windows for programs, as the rest of the kernel sees them
*  Desc: The few questions syscall.c and the shell ask syswin.c that are not
*        system calls of their own.
*
*  The calls themselves are in sysimpl.h with every other handler, and the
*  hook a dying program goes through (syswin_task_gone()) is in proc.h with
*  the other per-process hooks. What is left is the desktop's side: the
*  screen changing hands, the input call waiting for window work as well as
*  for the mouse, and the shell asking whether a program it started has put
*  a window up. syswin.c has the model these answer from.
*/
#ifndef __SYSWIN_H
#define __SYSWIN_H

/* The program pid stops being the desktop: it gave the screen back, or it
*  ended holding it (sysfb_drop() in syscall.c). Its mappings of other
*  programs' windows are taken out of its own address space when it is the
*  caller, or dropped without a walk when it has ended, and every program
*  with a window is told TOS_EV_DESKTOP_GONE. Safe to call for a pid that
*  never was the desktop, and twice. */
extern void syswin_desktop_gone(int pid);

/* What the desktop waits on besides the mouse: woken whenever a window
*  has something new for it -- created, damaged, retitled, resized,
*  closed. A stable address. */
extern const void *syswin_desktop_channel(void);

/* 1 when pid is the desktop and a window has news that wm_poll() would
*  report, else 0. Cheap enough to ask with interrupts off, which is how
*  sys_input() asks it: the test and the wait on the channel above have to
*  be one step, as system.h's waiting idiom demands. */
extern int syswin_desktop_pending(int pid);

/* 1 when the program pid has a window up, else 0. For run_wait() in
*  main.c: a program with a window runs beside the shell, just as one that
*  holds the whole screen does. */
extern int syswin_has_window(int pid);

#endif
