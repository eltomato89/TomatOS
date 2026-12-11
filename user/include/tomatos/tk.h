/* TomatOS - libtk, what the desktop and its apps share
*  Desc: The theme, the text helpers, the way numbers, sizes and dates are
*        written, and the loop of a program whose whole life is one window
*        on the desktop.
*
*  ------------------------------------------------------------------------
*  Why a library
*  ------------------------------------------------------------------------
*  Until v0.9 the six desktop apps -- Files, the Calculator, the Clock,
*  Activity, About and the welcome window -- were files of the desktop
*  itself (user/gui/app_*.c), drawn into its back buffer and called from its
*  loop. Since then each is a program of its own in /BIN with a window from
*  the kernel (tomatos/twin.h), and the desktop shows that window like any
*  other program's. What they kept in common is here: the colours, so that
*  an app's window and the desktop's chrome around it agree; the helpers
*  every painter used; the words and formats of the language; and the loop
*  that turns a window's events into calls of a handful of functions.
*
*  libtk.a is an archive (mk/apps.mk), so a program carries only what it
*  calls. The desktop links it for the theme, the helpers and the formats,
*  and never calls tk_run(): it is the one program that draws the screen
*  rather than a window.
*
*  ------------------------------------------------------------------------
*  An app
*  ------------------------------------------------------------------------
*  A program fills in a tk_app and calls tk_run(), which opens the window,
*  paints it, and calls back:
*
*      paint     draw the window; the surface's clip window is the part
*                that changed, and the background is already filled
*      press     the left button went down at (x, y); clicks is 2 for a
*                double click
*      drag      the pointer moved with the button held, after a press
*      release   the button came up
*      key       a key, as the console delivers it (Tab is the desktop's
*                and never arrives, except for a window made with
*                TOS_WIN_F_KEYS; Escape does since v0.10)
*      keymod    (v0.10) instead of key, every key with its modifiers:
*                the characters, and the keys without one as TOS_KEY_*
*                with TOS_KMOD_* (abi.h) -- for a terminal
*      watch     (v0.10) watch_fd is readable, or hung up: for a program
*                that also listens to something else, a pty's master
*      tick      every tick_ms milliseconds
*      resize    the desktop gave the window a new size (zoom); the
*                buffer already has it
*
*  Any of them may be 0. Coordinates are the window's, from its top left
*  corner below the title bar, which is the desktop's.
*
*  Nothing is drawn when a callback asks for it: tk_redraw() only notes
*  what has to be, and the loop paints it once the desktop has shown the
*  last picture (TOS_EV_FRAME). A program that changes its window ten times
*  between two frames paints it once, and a busy desktop slows the program
*  down rather than queueing pictures nobody will see.
*
*  The loop ends when the user closes the window (TOS_EV_CLOSE_REQ) and
*  when the desktop goes away (TOS_EV_DESKTOP_GONE): an app is the
*  desktop's, and one left running without it would hold its memory --
*  a window's buffer is megabytes -- for a screen nobody shows.
*/
#ifndef TOMATOS_TK_H
#define TOMATOS_TK_H

#include <stdint.h>
#include <time.h>
#include <tomatos/gfxlib.h>


/* ------------------------------------------------------------------ */
/* The theme: macOS light appearance, 0x00RRGGBB                       */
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
#define COL_DARK_BG       0x262628        /* a dark window: the Calculator  */
#define COL_DARK_TITLE    0x2E2E30
#define COL_DARK_TXT_ON   0xD8D8DC        /* a dark window's title          */
#define COL_DARK_TXT_OFF  0x7C7C80

#define COL_CLOSE         0xFF5F57
#define COL_CLOSE_RIM     0xE14640
#define COL_MIN           0xFEBC2E
#define COL_MIN_RIM       0xDFA023
#define COL_ZOOM          0x28C840
#define COL_ZOOM_RIM      0x1AAB29
#define COL_LIGHT_OFF     0xD6D6D8
#define COL_LIGHT_OFF_RIM 0xC4C4C6

/* What a value that cannot be had is shown as: an em dash, UTF-8. */
#define TK_DASH           "\xE2\x80\x94"


/* ------------------------------------------------------------------ */
/* Helpers (tk.c)                                                      */
/* ------------------------------------------------------------------ */

/* Milliseconds since boot, from the monotonic clock: what every timer
*  counts in. An int, which wraps after 24 days; every comparison is
*  written as a difference ("now - then >= delay"), which survives it. */
extern int  now_ms(void);

extern int  clampi(int v, int lo, int hi);
extern int  rect_has(const gfx_rect *r, int x, int y);

/* True when the rectangle can touch anything the current paint draws:
*  the clip window is what is being repainted, and a painter that skips
*  what lies outside it costs nothing for the parts that did not change. */
extern int  clip_hits(const gfx_surface *c, int x, int y, int w, int h);

extern void text_centre(gfx_surface *c, const gfx_font *f, int cx,
                        int baseline, const char *t, gfx_color col);
extern void text_right(gfx_surface *c, const gfx_font *f, int right,
                       int baseline, const char *t, gfx_color col);
/* Word wrapping into lines of width w from the top y; returns the height
*  used. With c == 0 it only measures, which is how a window sizes itself
*  to its text before it opens. */
extern int  text_wrap(gfx_surface *c, const gfx_font *f, int x, int y,
                      int w, const char *t, gfx_color col, int line_h);

/* /SHARE/IMAGES/<name>, or 0 with one line on the console when it cannot
*  be had -- the caller then draws its own fallback. */
extern gfx_image *tk_image(const char *name);

/* The tomato, drawn: what the logo falls back to when TOMATO96.BMP or
*  TOMATO32.BMP is missing. size x size at (x, y). */
extern void tk_draw_tomato(gfx_surface *c, int x, int y, int size);


/* ------------------------------------------------------------------ */
/* The language (tkfmt.c)                                              */
/* ------------------------------------------------------------------ */

/* The words below come from /SHARE/LANG/<L>/TK.TXT, in the language $LANG
*  names (tomatos/strtab.h), and English when it has none. Loaded on first
*  use; tk_run() and the desktop's main() do it up front. */
extern void tk_lang_init(void);

/* The language as two lower-case letters, "en" when $LANG names none:
*  what the desktop picks an app's name with ("name.de"). */
extern const char *tk_lang(void);

extern const char *tk_dec_sep(void);       /* "." or ","                   */
extern const char *tk_group_sep(void);     /* "," or "."                   */

/* "Wed 9 Dec 21:52" / "Mi. 9. Dez. 21:52" */
extern void fmt_clock(char *buf, int size, const struct tm *t);
/* "Wednesday, 9 December 2026" / "Mittwoch, 9. Dezember 2026" */
extern void fmt_date_long(char *buf, int size, const struct tm *t);
/* "2 h 05 min" -- a number of seconds */
extern void fmt_duration(char *buf, int size, unsigned long seconds);
/* "523 bytes", "12 KB", "1.5 MB": storage in decimal units like Finder,
*  memory in binary ones like Activity Monitor, both with the language's
*  decimal separator. */
extern void fmt_size(char *buf, int size, unsigned long long bytes);
extern void fmt_mem(char *buf, int size, unsigned long long bytes);
/* "1.2" -- a value in tenths */
extern void fmt_tenths(char *buf, int size, unsigned long tenths);


/* The 8x16 CP437 glyphs of the kernel's console (tkfont.c): one byte per
*  row, top first, the leftmost pixel in the top bit. For a terminal. */
extern const unsigned char tk_font8x16[256][16];


/* ------------------------------------------------------------------ */
/* The app loop (tkapp.c)                                              */
/* ------------------------------------------------------------------ */

typedef struct
{
	const char *name;      /* the program's name in its console lines      */
	int         w;         /* the window's size when it opens              */
	int         h;
	uint32_t    flags;     /* TOS_WIN_F_* (abi.h): dark, zoom, no title    */
	int         tick_ms;   /* how often tick() is called, 0 never          */

	void (*paint)(gfx_surface *c, const gfx_rect *body, int active);
	void (*press)(int x, int y, int clicks);
	void (*drag)(int x, int y);
	void (*release)(int x, int y);
	int  (*key)(int key);
	void (*tick)(int now_ms);
	void (*resize)(int w, int h);

	/* v0.10. An app that leaves them out of its initialiser has them 0,
	*  and watch 0 means watch_fd is not looked at -- 0 is stdin. */
	void (*keymod)(int key, int mods);
	int         watch_fd;
	void (*watch)(void);
} tk_app;

/* Opens the window titled title, runs it until it is closed or the desktop
*  goes, and closes it. The exit status for main(): 0, or 1 when there was
*  no window or no desktop to show it.
*
*  It says "<name>: window up (window N, WxH)" on the console once the
*  first picture is on its way, and "<name>: desktop gone" when it ends
*  because the desktop did -- the lines the smoke test waits for. */
extern int  tk_run(const tk_app *app, const char *title);

/* Something changed: the whole window, or a part of it. Painted once the
*  last picture has been shown. */
extern void tk_redraw(void);
extern void tk_redraw_rect(int x, int y, int w, int h);

extern void tk_set_title(const char *title);
extern void tk_quit(void);

/* Stops looking at watch_fd: it has ended, and would only say so again. */
extern void tk_unwatch(void);

/* The window's size now. */
extern int  tk_width(void);
extern int  tk_height(void);

#endif
