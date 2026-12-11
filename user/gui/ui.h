/* TomatOS - gui: what the desktop's pieces share
*  Desc: Geometry, the string table, the window and app model, and the
*        entry points every module offers the others.
*
*  The program is one binary in several files: gui.c runs the loop and owns
*  the frame, and each of the others owns one thing on the screen --
*
*      desk.c      the wallpaper, the menu bar's clock and status items, the
*                  volume icon on the desktop
*      menu.c      the menu bar's titles and the dropdown menus
*      dock.c      the dock
*      wm.c        the windows: chrome, order, focus, dragging, the buttons
*      app_term.c  the Terminal, the one window whose contents are the
*                  desktop's own
*      clients.c   windows of other programs, which the kernel hands over --
*                  since v0.9 every app but the Terminal
*      apps.c      the apps the desktop knows: /SHARE/APPS, /ETC/DESKTOP.CFG,
*                  and starting them
*
*  The colours, the text helpers and the formats of the language are
*  libtk's (tomatos/tk.h), which the apps link too, so that an app's window
*  and the chrome around it agree. The words are /SHARE/LANG/<L>/DESKTOP.TXT
*  through S().
*
*  Most of what is in here does not allocate. Every structure is a file scope static in the
*  module that owns it -- written when the stack was one 4 KiB page and there
*  was no heap, and still the simplest arrangement for a program whose every
*  structure has a fixed size. gfxscreen.c tells that story. (The C library
*  allocates a little on the desktop's behalf: stdout's buffer, the text
*  files, and the dock's icons.)
*
*  The desktop uses the C library, newlib, for printf, strings and the
*  time of day, and tomatos/sys.h for what POSIX
*  has no word for -- the screen, raw input, the console's stream and the
*  kernel's counters. Those calls answer -TOS_Exxx and set no errno.
*/
#ifndef __GUI_UI_H
#define __GUI_UI_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <tomatos/sys.h>
#include <tomatos/gfxlib.h>
#include <tomatos/gfxassets.h>
#include <tomatos/strtab.h>
#include <tomatos/tk.h>
#include "strings_DESKTOP.h"


/* ------------------------------------------------------------------ */
/* Geometry, in pixels at 1x                                           */
/* ------------------------------------------------------------------ */

/* The sizes are macOS's own, at 1x: a 24 pixel menu bar, a 28 pixel title
*  bar, 10 pixel window corners, 12 pixel traffic lights 20 apart. They are
*  absolute rather than derived from the mode because the text is: a 13
*  pixel face is the same size on every screen, so the chrome around it has
*  to be too. A smaller screen simply has room for fewer windows. */
#define MENUBAR_H         24
#define TITLE_H           28
#define WIN_RADIUS        10
#define LIGHT_D           12      /* traffic light diameter                 */
#define LIGHT_PITCH       20
#define LIGHT_X0          13      /* left edge of the first one             */

/* The window shadow. The margins are what a window's damage rectangle has
*  to grow by so that moving it also repaints where its shadow was. */
#define SHADOW_BLUR       26
#define SHADOW_DY         12
#define SHADOW_A_ON      105
#define SHADOW_A_OFF      60
#define SHADOW_L          SHADOW_BLUR
#define SHADOW_R          SHADOW_BLUR
#define SHADOW_T          (SHADOW_BLUR - SHADOW_DY)
#define SHADOW_B          (SHADOW_BLUR + SHADOW_DY)

#define DOCK_ICON         56
#define DOCK_PITCH        62      /* icon plus the gap after it             */
#define DOCK_PAD_X         8
#define DOCK_PAD_TOP       6
#define DOCK_H            (DOCK_ICON + DOCK_PAD_TOP + 10)
#define DOCK_BOTTOM        5      /* gap between the dock and the screen edge */
#define DOCK_SEP_W        17
#define DOCK_RADIUS       18

#define MENU_ITEM_H       22
#define MENU_SEP_H        11
#define MENU_PAD           5
#define MENU_RADIUS        7


/* ------------------------------------------------------------------ */
/* The words (gui.c)                                                   */
/* ------------------------------------------------------------------ */

/* Every word the desktop shows is a key of DESKTOP.TXT, STR_DESKTOP_<KEY>
*  (tools/gen-strings.awk), looked up through S(). Nothing in the layout
*  assumes how long a word is: every width on screen is measured from the
*  text actually drawn. Strings with a value in them are printf formats,
*  and the value is always a whole phrase's argument ("Quit %s" / "%s
*  beenden"). The dates and sizes are libtk's (fmt_* in tomatos/tk.h). */
extern tos_strtab desk_str;
#define S(id)  tos_str(&desk_str, (id))


/* ------------------------------------------------------------------ */
/* Windows (wm.c, apps.c, clients.c)                                   */
/* ------------------------------------------------------------------ */

/* The desktop's own windows. Until v0.9 there were seven, one per app;
*  now the apps are programs, and the Console -- which shows the console
*  the desktop runs beside -- is the only window whose contents the
*  desktop draws itself. It was the Terminal until v0.10, when the
*  Terminal became a program of its own (/BIN/TERM.ELF, a shell on a
*  pty); it is still APP_TERM here, and still reached from the tomato
*  menu. */
enum
{
	APP_TERM,
	APP_COUNT
};

/* Windows of OTHER programs (clients.c) are windows like the Terminal and
*  are named the same way, by an index into wm.c's arrays: the desktop's
*  own first, then APP_CLIENTS slots for programs, APP_COUNT .. APP_MAX -
*  1. A slot is taken when the kernel announces a window and given back
*  when it closes. Sixteen is every window the kernel has (SYSWIN_MAX in
*  src/kernel/syswin.c); every app is a program now, and all of them with
*  a demo or two on top must fit at once. */
#define APP_CLIENTS    16
#define APP_MAX        (APP_COUNT + APP_CLIENTS)
#define IS_CLIENT(a)   ((a) >= APP_COUNT && (a) < APP_MAX)

/* How a window is drawn: the program's wishes (TOS_WIN_F_*, abi.h), the
*  same bits, so that a client's are taken over as they come. */
#define APPF_DARK      TOS_WIN_F_DARK      /* dark chrome: the Calculator  */
#define APPF_ZOOM      TOS_WIN_F_ZOOM      /* the green button works       */
#define APPF_NO_TITLE  TOS_WIN_F_NO_TITLE  /* no title text in the bar     */

/* What a window's contents can do. Coordinates handed to the functions
*  are relative to its body's top left corner. Any of them may be 0, and
*  a client's has none: wm.c hands what happens to a client window to
*  clients.c instead. */
typedef struct
{
	int              name;        /* STR_ of its name, -1 for a client      */
	int              body_w;      /* body size when it opens                */
	int              body_h;
	int              bar_h;       /* title bar height                       */
	int              flags;       /* APPF_*                                 */
	short            home_x;      /* where it opens, in thousandths of the  */
	short            home_y;      /* free space across and down             */

	void (*open)(void);
	void (*paint)(gfx_surface *c, const gfx_rect *body, int active);
	void (*press)(int x, int y, int clicks);
	void (*drag)(int x, int y);
	void (*release)(int x, int y);
	int  (*key)(int key);
} app_desc;

/* The descriptor of the Terminal or of a client slot; anything else is
*  answered with the Terminal's. */
extern const app_desc *app_get(int app);

/* What the title bar and the Window menu say, and what the menu bar says
*  for the window in front: the Terminal's words, a program's own title,
*  or -- for a window apps.c knows the app of -- the app's name. */
extern const char *app_title(int app);
extern const char *app_name(int app);

typedef struct
{
	int      open;            /* has a window, possibly minimised           */
	int      minimized;
	int      zoomed;
	gfx_rect r;               /* the frame, title bar included              */
	gfx_rect saved;           /* where it was before zooming                */
} gui_win;

/* apps.c: the apps, which are programs (/SHARE/APPS/<ID>.APP), and the
*  dock's list of them (/ETC/DESKTOP.CFG).
*
*  apps_load() reads both once at start; a missing or broken file costs
*  what it would have said and nothing more. apps_open() is what a dock
*  icon or a menu item does: bring the app's window to the front if it
*  has one, do nothing while it is still starting, start it otherwise --
*  with arg as its one argument, or none. apps_bind() is asked by
*  clients.c about every new window: which app's it is, by the pid apps.c
*  started or the task's name (kinfo(TOS_KI_TASK)); -1 for none. */
#define APPS_MAX       16

extern void apps_load(void);
extern int  apps_terminal_first(void);   /* DESKTOP.CFG terminal = yes    */
extern int  apps_find(const char *id);   /* index, loading it if need be  */
extern void apps_open(int i, const char *arg);
extern void apps_open_id(const char *id, const char *arg);
/* Starts another copy whether or not one has a window: a second
*  Terminal. */
extern void apps_new(int i, const char *arg);
extern int  apps_bind(int pid);
extern int  apps_running(int i);         /* it has a window                */
extern int  apps_starting(int i);
/* Lets a start that never produced a window expire on time, so its dock
*  icon does not stay dimmed until something else repaints the dock. */
extern void apps_tick(void);
extern const char *apps_name(int i);
extern const gfx_image *apps_icon(int i);
extern void apps_home(int i, short *x, short *y);
extern int  apps_dock_count(void);
extern int  apps_dock_at(int n);         /* the app at dock place n       */

/* app_term.c: reads what the console printed since the last call into the
*  Terminal's window, if it has one. Called on every turn of the main loop. */
extern void term_pump(void);

/* clients.c: the windows of other programs.
*
*  clients_pump() asks the kernel what changed -- windows new, drawn into,
*  retitled, resized, closed -- and brings the screen up to date; on every
*  turn of the main loop, next to term_pump(). clients_frame_done() tells
*  every program whose drawing is now on the screen so (TOS_EV_FRAME); the
*  loop calls it once nothing is left to flush. The rest are wm.c's and
*  gui.c's way of handing a client window what happens to it. */
extern void clients_pump(void);
extern void clients_frame_done(void);
extern const app_desc *clients_desc(int app);
extern const char *clients_title(int app);
extern const char *clients_name(int app);
extern void clients_paint(int app, gfx_surface *c, const gfx_rect *body,
                          int active);
extern void clients_mouse(int app, int type, int x, int y, int buttons);
extern void clients_hover(int x, int y, int buttons);
extern int  clients_key(int app, int key, int mods);
/* Whether the client window takes Tab itself (TOS_WIN_F_KEYS). */
extern int  clients_wants_tab(int app);
extern void clients_close_req(int app);
extern void clients_focus(int before, int after);
extern void clients_shown(int app, int shown);
extern void clients_resize_req(int app, int w, int h);
extern void clients_new_demo(void);
/* The slot of the first open window of app i (apps.c's index), or -1. */
extern int  clients_of_app(int i);

extern void wm_init(void);
extern void wm_open(int app);          /* open, restore, raise, focus       */
extern void wm_close(int app);
extern void wm_ask_close(int app);     /* the close button: clients decide */
extern void wm_minimize(int app);
extern void wm_zoom(int app);
extern void wm_raise(int app);
extern void wm_cycle(void);
extern void wm_front_all(void);
extern int  wm_focused(void);          /* app, or -1 for the desktop       */
extern void wm_focus_desktop(void);
extern int  wm_is_open(int app);
extern int  wm_is_minimized(int app);
extern int  wm_count(void);
extern int  wm_at_z(int i);            /* bottom to top, -1 past the end   */
extern int  wm_hit(int x, int y);      /* topmost visible window, or -1    */
extern int  wm_press(int x, int y, int clicks);
extern void wm_motion(int x, int y, int buttons);
extern void wm_release(int x, int y);
extern int  wm_dragging(void);
extern void wm_paint(gfx_surface *c);
extern void wm_body(int app, gfx_rect *r);
extern void wm_damage(int app);
extern void wm_damage_body(int app);
extern void wm_damage_bar(int app);
extern int  wm_key(int key);
/* A key without a character (TOS_KEY_*) with its TOS_KMOD_*: for a
*  program's window only; the Console view has no use for one. */
extern int  wm_key_ext(int key, int mods);
extern void wm_set_body(int app, int w, int h);


/* ------------------------------------------------------------------ */
/* The rest of the screen                                              */
/* ------------------------------------------------------------------ */

/* desk.c */
#define NET_NO_CARD    0
#define NET_NO_ADDRESS 1
#define NET_UP         2

extern void desk_init(gfx_surface *c);
extern void desk_paint(gfx_surface *c);
extern int  desk_press(int x, int y, int clicks);
extern void desk_tick(int now_ms);
extern const char *desk_clock_text(void);
/* The local time at the last reading, twice a second. desk_time_known() is
*  0 while the clock holds no date -- a flat CMOS battery leaves the kernel
*  counting from 1970 -- and then the time is not to be shown. */
extern const struct tm *desk_time(void);
extern int  desk_time_known(void);
extern int  desk_net_state(void);
extern const tos_sysinfo *desk_sysinfo(void);
extern void desk_volume_label(char *buf, int size);
extern void fmt_ip(char *buf, int size, unsigned long ip);

/* menu.c */
#define MENU_NONE     (-1)
#define MENU_TOMATO     0
#define MENU_APP        1
#define MENU_FILE       2
#define MENU_EDIT       3
#define MENU_WINDOW     4
#define MENU_HELP       5
#define MENU_INPUT      6
#define MENU_NET        7
#define MENU_CLOCK      8
#define MENU_TITLES     9

extern void menu_layout(void);
extern void menu_paint_bar(gfx_surface *c);
extern void menu_paint(gfx_surface *c);
extern int  menu_is_open(void);
extern void menu_close(void);
extern int  menu_press(int x, int y);
extern void menu_motion(int x, int y);
extern void menu_release(int x, int y);
extern int  menu_hit_bar(int x, int y);

/* dock.c */
extern void dock_layout(void);
extern void dock_paint(gfx_surface *c);
extern void dock_paint_tip(gfx_surface *c);
extern int  dock_top(void);
extern int  dock_press(int x, int y);
extern void dock_motion(int x, int y);
extern void dock_release(int x, int y);
extern void dock_damage(void);


/* ------------------------------------------------------------------ */
/* gui.c                                                               */
/* ------------------------------------------------------------------ */

/* Things a menu item, a dock icon or a key can ask for. */
enum
{
	ACT_NONE,
	ACT_ABOUT,
	ACT_CONSOLE,
	ACT_TERM,            /* a new Terminal window (/BIN/TERM.ELF)        */
	ACT_CONSOLE_VIEW,    /* the console's own output, in the desktop    */
	ACT_QUIT_APP,
	ACT_CLOSE,
	ACT_OPEN_DISK,
	ACT_MINIMIZE,
	ACT_ZOOM,
	ACT_FRONT,
	ACT_RAISE,           /* arg: app */
	ACT_HELP,
	ACT_CLOCK,
	ACT_NEW_DEMO         /* start /BIN/WDEMO.ELF                    */
};

extern void gui_action(int action, int arg);

/* Whether the frontmost window changed, and if so the focus events and
*  the menu bar that follow from it. The main loop calls it after every
*  event; see gui.c for the one other caller. */
extern void gui_check_focus(void);

extern int  scr_w;
extern int  scr_h;
extern int  ptr_x;
extern int  ptr_y;
extern int  ptr_buttons;

extern void damage(int x, int y, int w, int h);
extern void damage_r(const gfx_rect *r);

/* Frames drawn, for the line the desktop says when it ends. */
extern unsigned long gui_frames;

/* The helpers every painter uses -- now_ms(), clampi(), rect_has(),
*  clip_hits(), text_centre(), text_right(), text_wrap() -- are libtk's
*  (tomatos/tk.h), shared with the apps. */

#endif
