/* TomatOS - a window of a program's own
*  Desc: The small layer over win_create(), win_ctl() and read() that a
*        program with a window wants: open one, say what changed, wait for
*        the next thing that happened to it.
*
*  ------------------------------------------------------------------------
*  How a window works
*  ------------------------------------------------------------------------
*  twin_open() asks the kernel for a window (syswin.c). What comes back is a
*  descriptor and a pixel buffer, mapped into this program's memory: w * h
*  pixels of XRGB8888 -- 0x00RRGGBB, one uint32_t each -- with pitch bytes
*  from one row to the next. The program draws into it whenever it likes;
*  nothing is on the screen until it calls twin_damage() with the rectangle
*  it changed. The desktop then copies that rectangle out of the same
*  frames -- it maps them read-only into its own memory -- and, once the
*  picture is on the screen, sends TOS_EV_FRAME. A program that animates
*  draws its next picture when that arrives, and so never runs ahead of
*  what the desktop can show.
*
*  Everything else arrives the same way, as tos_win_event records
*  (abi/tomatos/abi.h): keys, the mouse relative to the window's top left,
*  focus, the user asking to close the window (TOS_EV_CLOSE_REQ -- the
*  program decides; nothing is closed for it), and the desktop coming and
*  going (TOS_EV_DESKTOP_GONE, TOS_EV_DESKTOP_BACK). A window outlives the
*  desktop: if it ends, the next one shows the window again.
*
*  The window closes when the program closes it or ends -- however it ends.
*
*  ------------------------------------------------------------------------
*  Waiting
*  ------------------------------------------------------------------------
*  twin_next_event() waits with poll() on the descriptor, so a program
*  waiting for its next event sleeps in the kernel until there is one or
*  its timeout is up. A program with more to wait for -- a socket, the
*  console -- can put win.fd into a poll() of its own next to them: the
*  descriptor is readable when an event is queued and reports POLLHUP once
*  the window has closed.
*
*  Part of libtomatos.a (user/lib/tomatos/twin.c), so every program can
*  call it. Plain C, no heap, no errno: every call answers 0 or more,
*  or -TOS_Exxx.
*/
#ifndef TOMATOS_TWIN_H
#define TOMATOS_TWIN_H

#include <tomatos/abi.h>

typedef struct
{
	int       fd;          /* the window's descriptor; read() gives events */
	uint32_t  id;          /* the window's number, as the desktop knows it */
	uint32_t *pixels;      /* the buffer: pixels[y * (pitch / 4) + x]       */
	int       w;
	int       h;
	uint32_t  pitch;       /* bytes from one row to the next                */
} twin_window;

/* A window of w x h pixels titled title (UTF-8, at most 63 bytes; longer is
*  cut). Its buffer starts out black and is not on the screen until the
*  first twin_damage(). 0, or -TOS_EINVAL (a size outside TOS_WIN_MIN ..
*  TOS_WIN_MAX_W x TOS_WIN_MAX_H), -TOS_ENOMEM, -TOS_ENFILE (the system has
*  as many windows as it takes). */
extern int twin_open(twin_window *win, int w, int h, const char *title);

/* The same, with wishes for how the desktop draws it: TOS_WIN_F_DARK,
*  TOS_WIN_F_ZOOM, TOS_WIN_F_NO_TITLE (abi.h). The desktop may ignore any
*  of them; a bit outside TOS_WIN_F_ALL is -TOS_EINVAL. */
extern int twin_open_flags(twin_window *win, int w, int h, const char *title,
                           uint32_t flags);

/* The rectangle (x, y, w, h) changed; clipped to the window. */
extern int twin_damage(twin_window *win, int x, int y, int w, int h);

/* A new title. */
extern int twin_title(twin_window *win, const char *title);

/* A new size. The window gets a NEW buffer -- black, at a new address,
*  with a new pitch -- and win's pixels, w, h and pitch describe it on
*  success; the old one is gone from this program's memory, so nothing may
*  keep a pointer into it. Draw all of it and damage all of it. 0, or
*  -TOS_EINVAL (a size outside TOS_WIN_MIN .. TOS_WIN_MAX_W x
*  TOS_WIN_MAX_H), -TOS_ENOMEM (no memory for the new buffer, or no room
*  left in this program's window region to map it), -TOS_EPIPE (the window
*  has closed), -TOS_EPERM (the caller is not the program that opened the
*  window), -TOS_EBUSY (a resize of it is already under way); after any of
*  them the window is as it was. */
extern int twin_resize(twin_window *win, int w, int h);

/* The next event, waiting at most timeout_ms for it: 0 asks without
*  waiting, a negative timeout waits for as long as it takes. 1 when *ev
*  was filled in, 0 when the time ran out, -TOS_EPIPE when the window has
*  closed, another -TOS_Exxx on a bad descriptor. */
extern int twin_next_event(twin_window *win, tos_win_event *ev,
                           int timeout_ms);

/* Closes the window. The buffer goes with it -- do not touch pixels after. */
extern void twin_close(twin_window *win);

/* Milliseconds since boot, from the monotonic clock: what a program that
*  redraws once a second compares against. */
extern uint32_t twin_now_ms(void);

#endif
