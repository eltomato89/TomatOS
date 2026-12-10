/* TomatOS - wdemo, a program with a window of its own
*  Desc: The demonstration and the test of windows for programs: a gradient,
*        a clock that counts seconds, the keys typed into it, dots where the
*        mouse was clicked -- and, on "c", a crash on purpose, to show that a
*        program that dies takes only its own window with it.
*
*  Start it from the desktop's Terminal ("wdemo"), or from the File menu
*  ("New Demo Window"). The shell gets its prompt back as soon as the window
*  is up; type "wdemo" again and there are two.
*
*    q              quits (exit status 0)
*    the close dot  quits the same way: the desktop asks, the program decides
*    r              switches between two sizes: a new buffer, drawn afresh
*    c              writes through a null pointer. The kernel aborts the
*                   program, its window closes, the desktop carries on.
*    any other key  is shown in the window and printed: "wdemo: key x"
*    a click        leaves a dot
*
*  It is written against tomatos/twin.h and draws with gfxdraw.c, the half
*  of the drawing library that knows nothing about the screen: the buffer
*  the kernel hands out is a gfx_surface like any other. The rest is the C
*  library (newlib, mk/win.mk): printf, snprintf, memmove. And it never draws
*  faster than the desktop shows: after a damage it waits for TOS_EV_FRAME
*  before the next one -- the desktop's "that is on the screen now" -- so a
*  slow machine gets fewer pictures rather than a queue of stale ones.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/gfxlib.h>
#include <tomatos/twin.h>

#define DEMO_W        420
#define DEMO_H        260
#define BIG_W         520       /* "r" */
#define BIG_H         320

/* The strip along the bottom where the keys typed so far are shown. */
#define KEYS_Y        (win.h - KEYS_H)
#define KEYS_H        32
#define KEYS_MAX      40

/* The seconds counter. */
#define CLOCK_X       24
#define CLOCK_Y       70
#define CLOCK_SCALE   4

/* No FRAME for this long after a damage: the desktop is busy or gone, and
*  a counter that stops is worse than one more picture nobody asked for. */
#define FRAME_GIVE_UP_MS  1000

static twin_window win;
static gfx_surface surf;
static char        keys[KEYS_MAX + 1];
static int         nkeys;
static int         focused;
static int         waiting_frame;
static uint32_t    damaged_at;
static int         shown_seconds = -1;
static int         big;
static uint32_t    started;

/* A union of what changed since the last damage: one call per picture. */
static int dmg_x0, dmg_y0, dmg_x1, dmg_y1, dmg_any;

static void dirty(int x, int y, int w, int h)
{
	if (!dmg_any)
	{
		dmg_x0 = x; dmg_y0 = y; dmg_x1 = x + w; dmg_y1 = y + h;
		dmg_any = 1;
		return;
	}
	if (x < dmg_x0) dmg_x0 = x;
	if (y < dmg_y0) dmg_y0 = y;
	if (x + w > dmg_x1) dmg_x1 = x + w;
	if (y + h > dmg_y1) dmg_y1 = y + h;
}

/* Sends what changed, unless the last picture has not been shown yet. */
static void present(void)
{
	if (!dmg_any) return;
	if (waiting_frame && twin_now_ms() - damaged_at < FRAME_GIVE_UP_MS) return;

	twin_damage(&win, dmg_x0, dmg_y0, dmg_x1 - dmg_x0, dmg_y1 - dmg_y0);
	dmg_any = 0;
	waiting_frame = 1;
	damaged_at = twin_now_ms();
}

/* A diagonal from tomato red to a deep blue, computed rather than stored:
*  a window's worth of pixels once, at start. */
static void draw_background(void)
{
	int x;
	int y;
	int t;
	uint32_t *row;

	for (y = 0; y < win.h; y++)
	{
		row = (uint32_t *)((unsigned char *)win.pixels + (uint32_t)y * win.pitch);
		for (x = 0; x < win.w; x++)
		{
			t = (x * 255 / win.w + y * 255 / win.h) / 2;
			row[x] = GFX_XRGB(0xE0 - t * 0xA0 / 255,
			                  0x40 + t * 0x20 / 255,
			                  0x30 + t * 0x90 / 255);
		}
	}

	gfx_text(&surf, 24, 22, "Hello from a program's own window", 1,
	         GFX_XRGB(0xFF, 0xFF, 0xFF));
	gfx_text(&surf, 24, 38, "q quits - r resizes - c crashes on purpose", 1,
	         GFX_XRGB(0xFF, 0xE0, 0xD0));
	dirty(0, 0, win.w, win.h);
}

static void draw_clock(void)
{
	char text[16];
	int seconds;
	int w;

	seconds = (int)((twin_now_ms() - started) / 1000u);
	if (seconds == shown_seconds) return;
	shown_seconds = seconds;

	snprintf(text, sizeof(text), "%d s", seconds);

	w = 10 * GFX_FONT_WIDTH * CLOCK_SCALE;
	gfx_fill_rect(&surf, CLOCK_X - 8, CLOCK_Y - 8, w + 16,
	              GFX_FONT_HEIGHT * CLOCK_SCALE + 16, GFX_XRGB(0x20, 0x20, 0x28));
	gfx_text(&surf, CLOCK_X, CLOCK_Y, text, CLOCK_SCALE,
	         GFX_XRGB(0xFF, 0xD0, 0x60));
	dirty(CLOCK_X - 8, CLOCK_Y - 8, w + 16, GFX_FONT_HEIGHT * CLOCK_SCALE + 16);
}

static void draw_keys(void)
{
	gfx_fill_rect(&surf, 0, KEYS_Y, win.w, KEYS_H,
	              focused ? GFX_XRGB(0xF4, 0xF4, 0xF0) : GFX_XRGB(0xB8, 0xB8, 0xB8));
	gfx_text(&surf, 12, KEYS_Y + 9, "keys:", 2, GFX_XRGB(0x40, 0x40, 0x48));
	gfx_text(&surf, 12 + 6 * GFX_FONT_WIDTH * 2, KEYS_Y + 9, keys, 2,
	         GFX_XRGB(0x10, 0x10, 0x18));
	dirty(0, KEYS_Y, win.w, KEYS_H);
}

static void draw_dot(int x, int y)
{
	gfx_fill_rect(&surf, x - 3, y - 3, 7, 7, GFX_XRGB(0xFF, 0xFF, 0xFF));
	gfx_fill_rect(&surf, x - 2, y - 2, 5, 5, GFX_XRGB(0x10, 0x10, 0x10));
	dirty(x - 3, y - 3, 7, 7);
}

/* The window's buffer as a gfx_surface: XRGB8888, which is gfxdraw.c's
*  own layout. */
static int describe(void)
{
	return gfx_surface_init(&surf, win.pixels, win.w, win.h, win.pitch, 32,
	                        16, 8, 8, 8, 0, 8);
}

static void draw_all(void)
{
	draw_background();
	shown_seconds = -1;
	draw_clock();
	draw_keys();
}

/* "r": the other size. The kernel hands out a new buffer and takes the old
*  one away, so the surface is described again and everything drawn again;
*  the desktop sees TOS_WM_RESIZED and follows with the frame. */
static void toggle_size(void)
{
	int rc;

	rc = twin_resize(&win, big ? DEMO_W : BIG_W, big ? DEMO_H : BIG_H);
	if (rc < 0 || !describe())
	{
		printf("wdemo: could not resize (error %d)\n", -rc);
		return;
	}
	big = !big;
	printf("wdemo: resized to %dx%d\n", win.w, win.h);
	draw_all();
	waiting_frame = 0;
}

/* 1 to keep going, 0 to quit. */
static int on_key(int c)
{
	if (c == 'q') return 0;

	if (c == 'r')
	{
		toggle_size();
		return 1;
	}

	if (c == 'c')
	{
		printf("wdemo: crashing on purpose\n");
		*(volatile int *)0 = 1;
	}

	if (c >= 0x20 && c < 0x7F)
	{
		printf("wdemo: key %c\n", c);
		if (nkeys == KEYS_MAX)
		{
			memmove(keys, keys + 1, KEYS_MAX - 1);
			nkeys--;
		}
		keys[nkeys++] = (char)c;
		keys[nkeys] = '\0';
		draw_keys();
	}
	return 1;
}

int main(int argc, char **argv)
{
	tos_win_event ev;
	char title[TOS_WIN_TITLE_MAX];
	uint32_t now;
	int wait_ms;
	int running;
	int rc;

	(void)argc;
	(void)argv;

	rc = twin_open(&win, DEMO_W, DEMO_H, "Demo Window");
	if (rc < 0)
	{
		printf("wdemo: no window (error %d)\n", -rc);
		return 1;
	}

	if (!describe())
	{
		printf("wdemo: the window's buffer is not a surface\n");
		return 1;
	}

	/* The number is the window's slot, which is what the desktop prints
	*  when it opens and closes it ("gui: window 3 closed"), so the two can
	*  be matched up -- by a person, and by the smoke test. */
	snprintf(title, sizeof(title), "Demo Window %u", (unsigned)(win.id & 0xFF));
	twin_title(&win, title);

	printf("wdemo: window up (window %u, %dx%d)\n",
	       (unsigned)(win.id & 0xFF), win.w, win.h);

	started = twin_now_ms();

	draw_all();
	present();

	running = 1;
	while (running)
	{
		now = twin_now_ms() - started;
		wait_ms = 1000 - (int)(now % 1000u);

		rc = twin_next_event(&win, &ev, wait_ms);
		if (rc < 0) break;              /* the window is gone */

		if (rc == 1)
		{
			switch (ev.type)
			{
			case TOS_EV_KEY:
				running = on_key((int)ev.key);
				break;
			case TOS_EV_MOUSE_DOWN:
				if (ev.buttons & 1) draw_dot(ev.x, ev.y);
				break;
			case TOS_EV_FOCUS_IN:
			case TOS_EV_FOCUS_OUT:
				focused = (ev.type == TOS_EV_FOCUS_IN);
				draw_keys();
				break;
			case TOS_EV_FRAME:
				waiting_frame = 0;
				break;
			case TOS_EV_CLOSE_REQ:
				running = 0;
				break;
			case TOS_EV_DESKTOP_GONE:
				/* Nobody shows the window, and nobody will send FRAME
				*  until somebody does. Keep drawing: the next desktop
				*  shows what the buffer has then. */
				printf("wdemo: no desktop to show the window\n");
				waiting_frame = 0;
				break;
			case TOS_EV_DESKTOP_BACK:
				printf("wdemo: shown again\n");
				dirty(0, 0, win.w, win.h);
				waiting_frame = 0;
				break;
			}
		}

		draw_clock();
		present();
	}

	twin_close(&win);
	printf("wdemo: bye\n");
	return 0;
}
