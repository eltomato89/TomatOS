/* TomatOS - gui: what the desktop's pieces share
*  Desc: Geometry, colours, the string table, the window and app model, and
*        the entry points every module offers the others.
*
*  The program is one binary in several files: gui.c runs the loop and owns
*  the frame, and each of the others owns one thing on the screen --
*
*      desk.c      the wallpaper, the menu bar's clock and status items, the
*                  volume icon on the desktop
*      menu.c      the menu bar's titles and the dropdown menus
*      dock.c      the dock
*      wm.c        the windows: chrome, order, focus, dragging, the buttons
*      app_*.c     what is inside each window
*      clients.c   windows of other programs, which the kernel hands over
*      strings.c   every word the desktop shows, in English and German
*
*  Nothing in here allocates. Every structure is a file scope static in the
*  module that owns it -- written when the stack was one 4 KiB page and there
*  was no heap, and still the simplest arrangement for a program whose every
*  structure has a fixed size. gfxscreen.c tells that story. (The C library
*  allocates a little on the desktop's behalf: stdout's buffer, and a DIR
*  while Files reads a folder.)
*
*  The desktop is built against newlib (mk/gfx.mk): the C library for
*  printf, strings and the time of day, and tomatos/sys.h for what POSIX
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
#include <tomatos/gfxfonts.h>
#include "assets.h"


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
/* Colours: macOS light appearance, 0x00RRGGBB                         */
/* ------------------------------------------------------------------ */

#define COL_TEXT          0x1D1D1F
#define COL_TEXT2         0x6E6E73        /* secondary text                 */
#define COL_TEXT3         0xAEAEB2        /* tertiary, disabled             */
#define COL_WHITE         0xFFFFFF
#define COL_BLACK         0x000000
#define COL_ACCENT        0x0A63E3        /* selection, the system blue     */
#define COL_ACCENT_DIM    0xDCDCE0        /* selection in an inactive window */
#define COL_WIN_BG        0xFFFFFF
#define COL_TITLE_ON      0xE8E8E8
#define COL_TITLE_OFF     0xF5F5F5
#define COL_TITLE_TXT_ON  0x3A3A3C
#define COL_TITLE_TXT_OFF 0xAAAAAA
#define COL_HAIRLINE      0xD5D5D5
#define COL_SIDEBAR       0xEEEEF0
#define COL_MENU_BG       0xF3F3F3
#define COL_DARK_BG       0x262628        /* the Calculator's window        */
#define COL_DARK_TITLE    0x2E2E30
#define COL_DARK_TXT_ON   0xD8D8DC        /* a dark window's title: the     */
#define COL_DARK_TXT_OFF  0x7C7C80        /* Terminal's                     */

#define COL_CLOSE         0xFF5F57
#define COL_CLOSE_RIM     0xE14640
#define COL_MIN           0xFEBC2E
#define COL_MIN_RIM       0xDFA023
#define COL_ZOOM          0x28C840
#define COL_ZOOM_RIM      0x1AAB29
#define COL_LIGHT_OFF     0xD6D6D8
#define COL_LIGHT_OFF_RIM 0xC4C4C6


/* ------------------------------------------------------------------ */
/* The string table (strings.c)                                        */
/* ------------------------------------------------------------------ */

/* Every word the desktop shows is one of these, looked up through S(). A
*  language is one more column in strings.c, and nothing in the layout
*  assumes how long a word is: every width on screen is measured from the
*  text actually drawn. */
enum
{
	STR_DESKTOP,
	STR_APP_FILES,
	STR_APP_CALC,
	STR_APP_CLOCK,
	STR_APP_ACTIVITY,
	STR_APP_HELP,
	STR_APP_ABOUT,
	STR_APP_TERM,
	STR_WELCOME,

	STR_M_FILE,
	STR_M_EDIT,
	STR_M_WINDOW,
	STR_M_HELP,
	STR_MI_ABOUT_TOMATOS,
	STR_MI_CONSOLE,
	STR_MI_TERM,
	STR_MI_ABOUT_APP,          /* "About %s" */
	STR_MI_QUIT_APP,           /* "Quit %s"  */
	STR_MI_OPEN_DISK,
	STR_MI_CLOSE,
	STR_MI_UNDO,
	STR_MI_REDO,
	STR_MI_CUT,
	STR_MI_COPY,
	STR_MI_PASTE,
	STR_MI_SELECT_ALL,
	STR_MI_MINIMIZE,
	STR_MI_ZOOM,
	STR_MI_FRONT,
	STR_MI_HELP,
	STR_MI_KEYBOARD,
	STR_MI_GERMAN,
	STR_MI_NEW_DEMO,

	STR_NET,
	STR_NET_CARD,
	STR_NET_NO_CARD,
	STR_NET_ADDRESS,
	STR_NET_NO_ADDRESS,
	STR_NET_ROUTER,
	STR_NET_DNS,
	STR_NET_DHCP,
	STR_NET_MANUAL,
	STR_NET_DOWN,

	STR_F_NAME,
	STR_F_SIZE,
	STR_F_KIND,
	STR_F_FOLDER,
	STR_F_PROGRAM,
	STR_F_TEXT,
	STR_F_DOCUMENT,
	STR_F_ITEMS,               /* "%d items, %s available" */
	STR_F_ITEM,                /* "1 item, %s available"   */
	STR_F_LOCATIONS,
	STR_F_EMPTY,
	STR_F_UNREADABLE,
	STR_F_NO_VOLUME,
	STR_F_ZERO,
	STR_F_BYTES,

	STR_C_ERROR,

	STR_CL_CET,
	STR_CL_CEST,
	STR_CL_NO_TIME,
	STR_CL_UPTIME,             /* "Running for %s" */

	STR_A_MEMORY,
	STR_A_MEM_FMT,             /* "%s of %s in use" */
	STR_A_HEAP,
	STR_A_TASKS,
	STR_A_TASKS_FMT,           /* "%lu, %lu of them waiting" */
	STR_A_UPTIME,
	STR_A_SYSCALLS,
	STR_A_FRAMES,
	STR_A_FRAMES_FMT,          /* "%lu, the smallest %s" */
	STR_A_BENCH,
	STR_A_BENCH_FMT,           /* "copy %s ms, paint %s ms" */
	STR_A_POINTER,

	STR_AB_VERSION,            /* "Version %s" */
	STR_AB_TAGLINE,
	STR_AB_CPU,
	STR_AB_MEMORY,
	STR_AB_GRAPHICS,
	STR_AB_GRAPHICS_FMT,       /* "%lux%lu, %lu-bit colour" */
	STR_AB_DISK,
	STR_AB_NETWORK,
	STR_AB_NONE,

	STR_H_INTRO,
	STR_H_HEAD_DOCK,
	STR_H_DOCK,
	STR_H_HEAD_WINDOWS,
	STR_H_WINDOWS,
	STR_H_HEAD_MENUS,
	STR_H_MENUS,
	STR_H_HEAD_KEYS,
	STR_H_KEYS,

	STR_DEC_SEP,               /* "." or ","  */
	STR_GROUP_SEP,             /* "," or "."  */

	STR_COUNT
};

#define LANG_EN   0
#define LANG_DE   1
#define LANG_COUNT 2

extern void strings_set_lang(int lang);
extern int  strings_lang(void);
extern int  strings_lang_by_name(const char *name);  /* -1 if unknown       */
extern const char *S(int id);

/* "Wed 9 Dec 21:52" / "Mi. 9. Dez. 21:52" -- local time, as localtime_r()
*  gives it */
extern void fmt_clock(char *buf, int size, const struct tm *t);
/* "Wednesday, 9 December 2026" / "Mittwoch, 9. Dezember 2026" */
extern void fmt_date_long(char *buf, int size, const struct tm *t);
/* "2 h 05 min" -- seconds of uptime */
extern void fmt_duration(char *buf, int size, unsigned long seconds);
/* "523 bytes", "12 KB", "1.5 MB": decimal units like Finder, locale's
*  decimal separator. */
extern void fmt_size(char *buf, int size, unsigned long long bytes);
extern void fmt_mem(char *buf, int size, unsigned long long bytes);
/* "1.2" with the locale's separator: value in tenths. */
extern void fmt_tenths(char *buf, int size, unsigned long tenths);


/* ------------------------------------------------------------------ */
/* Apps and windows (wm.c and app_*.c)                                 */
/* ------------------------------------------------------------------ */

enum
{
	APP_FILES,
	APP_CALC,
	APP_CLOCK,
	APP_ACTIVITY,
	APP_HELP,
	APP_ABOUT,
	APP_TERM,
	APP_COUNT
};

/* Windows of OTHER programs (clients.c) are windows like the apps' and are
*  named the same way, by an index into wm.c's arrays: the built-in apps
*  first, then APP_CLIENTS slots for programs, APP_COUNT .. APP_MAX - 1. A
*  slot is taken when the kernel announces a window and given back when it
*  closes. Eight is what a person can tell apart in the Window menu; the
*  kernel would take more (SYSWIN_MAX), and a ninth program's window simply
*  is not shown until a slot is free. */
#define APP_CLIENTS    8
#define APP_MAX        (APP_COUNT + APP_CLIENTS)
#define IS_CLIENT(a)   ((a) >= APP_COUNT && (a) < APP_MAX)

#define APPF_ZOOM      0x01    /* the green button works                    */
#define APPF_DARK      0x02    /* dark window: the Calculator               */
#define APPF_NO_TITLE  0x04    /* no title text in the bar                  */

/* What a window's contents can do. Coordinates handed to an app are
*  relative to its body's top left corner; bar_* ones to the title bar's.
*  Any of the functions may be 0. */
typedef struct
{
	int              name;        /* STR_ of the app's name                 */
	int              title;       /* STR_ of the window title               */
	const gfx_image *icon;        /* in the dock; 0 = not there             */
	int              body_w;      /* body size when it opens                */
	int              body_h;
	int              bar_h;       /* title bar height, TITLE_H or taller    */
	int              flags;       /* APPF_*                                 */

	void (*open)(void);
	void (*paint)(gfx_surface *c, const gfx_rect *body, int active);
	void (*paint_bar)(gfx_surface *c, const gfx_rect *bar, int active);
	void (*press)(int x, int y, int clicks);
	void (*drag)(int x, int y);
	void (*release)(int x, int y);
	int  (*bar_press)(int x, int y);
	int  (*key)(int key);
	void (*tick)(int now_ms);
} app_desc;

/* The descriptor of an app or of a client slot; an index outside both is
*  answered with APP_ABOUT's. A client's has no functions in it -- wm.c
*  hands what happens to a client window to clients.c instead -- and no
*  string ids, so the words for it come from these two: */
extern const app_desc *app_get(int app);

/* What the title bar and the Window menu say, and what the menu bar says
*  for the app in front: the string table's words for an app, the
*  program's own title for a client. */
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
extern void clients_paint(int app, gfx_surface *c, const gfx_rect *body,
                          int active);
extern void clients_mouse(int app, int type, int x, int y, int buttons);
extern void clients_hover(int x, int y, int buttons);
extern int  clients_key(int app, int key);
extern void clients_close_req(int app);
extern void clients_focus(int before, int after);
extern void clients_shown(int app, int shown);
extern void clients_new_demo(void);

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
extern void wm_tick(int now_ms);
extern void wm_fill_frame(gfx_surface *c, int app, int x, int y, int w,
                          int h, gfx_color colour, int alpha);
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
	ACT_TERM,
	ACT_QUIT_APP,
	ACT_CLOSE,
	ACT_OPEN_DISK,
	ACT_MINIMIZE,
	ACT_ZOOM,
	ACT_FRONT,
	ACT_RAISE,           /* arg: app */
	ACT_OPEN,            /* arg: app */
	ACT_HELP,
	ACT_NEW_DEMO         /* start /BIN/WDEMO.ELF                    */
};

extern void gui_action(int action, int arg);

/* Whether the frontmost window changed, and if so the focus events and
*  the menu bar that follow from it. The main loop calls it after every
*  event; see gui.c for the one other caller. */
extern void gui_check_focus(void);

/* Milliseconds since boot, from the monotonic clock: what every timer in
*  the desktop counts in. An int, which wraps after 24 days; every
*  comparison is written as a difference ("now - then >= delay"), which
*  survives the wrap. */
extern int  now_ms(void);

extern int  scr_w;
extern int  scr_h;
extern int  ptr_x;
extern int  ptr_y;
extern int  ptr_buttons;

extern void damage(int x, int y, int w, int h);
extern void damage_r(const gfx_rect *r);

/* True when the rectangle can touch anything the current repaint draws:
*  the clip window is the damage rectangle being repainted, and a painter
*  that skips what lies outside it costs nothing for the parts of the
*  screen that did not change. */
extern int  clip_hits(const gfx_surface *c, int x, int y, int w, int h);

/* Frame statistics, for Activity. */
extern unsigned long gui_frames;
extern unsigned long gui_last_bytes;
extern unsigned long gui_min_bytes;
extern int  gui_bench_blit_us;
extern int  gui_bench_paint_us;

/* Small helpers everything uses. */
extern int  clampi(int v, int lo, int hi);
extern int  rect_has(const gfx_rect *r, int x, int y);
extern void text_centre(gfx_surface *c, const gfx_font *f, int cx,
                        int baseline, const char *t, gfx_color col);
extern void text_right(gfx_surface *c, const gfx_font *f, int right,
                       int baseline, const char *t, gfx_color col);
extern int  text_wrap(gfx_surface *c, const gfx_font *f, int x, int y,
                      int w, const char *t, gfx_color col, int line_h);

/* app_files.c */
extern void files_show(const char *path);

/* app_activity.c, app_about.c */
extern void cpu_brand(char *buf, int size);

#endif
