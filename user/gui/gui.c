/* TomatOS - gui: the desktop
*  Desc: A menu bar, a dock, windows with traffic lights and soft shadows,
*        and the apps in them. This file runs the loop and owns the frame;
*        ui.h says which file owns which part of the screen.
*
*  ------------------------------------------------------------------------
*  What is actually hard here
*  ------------------------------------------------------------------------
*  Drawing a window is gfxaa.c's problem and it is solved. The window system
*  is the part where something MOVES, because moving it uncovers whatever
*  was behind it, and "whatever was behind it" is a thing nobody has kept a
*  copy of. There are two standard answers and this program takes the
*  second:
*
*    SAVE-UNDER. Before drawing something on top, copy the pixels it will
*    cover, and copy them back when it goes away. Cheap for one small moving
*    object, and it does not survive contact with a window system: the
*    saves have to be undone in exactly the reverse order, a window raised
*    during a drag invalidates a save already taken, and every saved region
*    needs memory sized in advance -- in a program with no malloc, memory for
*    every window at once.
*
*    REPAINT FROM THE MODEL. Keep no pixels. Keep the windows, their places
*    and their order, and rebuild the picture from those wherever it changed.
*    Nothing can be stale because nothing is kept.
*
*  Rebuilding everything on every mouse movement would cost a whole screen
*  per event -- 7.9 MiB at 1920x1080 -- so it is rebuilt only inside the
*  rectangles that changed:
*
*      1. something moves; the rectangle it left and the one it arrived in
*         are recorded as damage (damage(), gfx_damage());
*      2. for each damage rectangle the clip window is set to it and the
*         WHOLE SCENE is painted -- wallpaper, windows from the bottom of the
*         Z order up, dock, menu bar, an open menu, the pointer. Clipping
*         makes "the whole scene" cost only the pixels inside it, and every
*         painter checks clip_hits() first so that what lies outside costs
*         nothing at all;
*      3. the damage rectangles are copied to the screen (gfx_flush()).
*
*  Exposure is repaired without anybody having thought about exposure: the
*  wallpaper is painted where a window was because the wallpaper is always
*  painted first. The pointer falls out of the same rule -- painted last,
*  so it is over everything, and a moved pointer's old rectangle is simply
*  repainted without one.
*
*  Two things became cheap enough to do this way only because of choices
*  elsewhere: the wallpaper is scaled ONCE into a full screen cache
*  (desk.c), so repainting a piece of it is a row copy and not a bilinear
*  filter; and the menu bar's translucent tint is baked into that cache,
*  since nothing but wallpaper is ever behind it.
*
*  ------------------------------------------------------------------------
*  Where the frames go
*  ------------------------------------------------------------------------
*  tos_input() blocks with a timeout, so the loop is not a spin: the task is
*  descheduled while nobody is doing anything. Damage is ACCUMULATED across
*  events and flushed only when the queue runs dry or the frame budget is
*  up. Dragging a window produces a burst of motion events, and without the
*  coalescing each would blit two window-sized rectangles; with it, a burst
*  is one frame.
*
*  ------------------------------------------------------------------------
*  Leaving
*  ------------------------------------------------------------------------
*  Escape (with no menu open), the tomato menu's "Return to Console" and the
*  console icon in the dock all end the loop, and every way out goes through
*  gfx_close(), which gives the screen back and makes the kernel repaint its
*  console. A program that left without that would leave a screen nobody
*  owns and nobody repaints. While this program holds the screen the shell
*  waits for it however long that is (run_wait() in src/kernel/main.c), so
*  the desktop keeps the keyboard until it gives the screen back.
*/
#include "ui.h"


/* ------------------------------------------------------------------ */
/* Exit statuses and timing                                            */
/* ------------------------------------------------------------------ */

/* main()'s return value is what the kernel records for the task. "There
*  was no screen" is deliberately distinct from "something went wrong": the
*  first is a property of how the machine booted, the second a fault. */
#define GUI_OK           0
#define GUI_NO_SCREEN    1
#define GUI_FAILED       2

/* How long tos_input() may wait: it bounds how late the clock and the
*  periodic refreshes can be. Not 0, which means "forever". */
#define GUI_INPUT_MS    20

/* The most a burst of events may hold a frame back. */
#define GUI_FRAME_MS    16

/* The periodic tick: the clock, Activity's numbers. */
#define GUI_TICK_MS    100

/* Two presses this close in time and space are a double click. */
#define GUI_DCLICK_MS  500
#define GUI_DCLICK_PX    4

#define GUI_BENCH_ROUNDS 2


/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

int scr_w;
int scr_h;
int ptr_x;
int ptr_y;
int ptr_buttons;

unsigned long gui_frames;
unsigned long gui_last_bytes;
unsigned long gui_min_bytes = ~0ul;
int gui_bench_blit_us;
int gui_bench_paint_us;

static unsigned long gui_flush_bytes;
static unsigned long gui_flush_rects;
static int           gui_flush_ms;
static int           gui_running;
static int           gui_last_focus = -2;

static int           press_time;
static int           press_x;
static int           press_y;
static int           press_clicks;


/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* The kernel's monotonic clock counts milliseconds since boot and never
*  steps, which is what the legacy uptime call answered too; only the
*  arithmetic to a single number is here. Truncated to 32 bits first, so
*  that the wrap ui.h promises is the same wrap on every turn. */
int now_ms(void)
{
	struct timespec ts;

	if(clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int)((uint32_t)ts.tv_sec * 1000u +
	             (uint32_t)ts.tv_nsec / 1000000u);
}

int clampi(int v, int lo, int hi)
{
	if(v < lo)
		return lo;
	if(v > hi)
		return hi;
	return v;
}

int rect_has(const gfx_rect *r, int x, int y)
{
	return x >= r->x && x < r->x + r->w && y >= r->y && y < r->y + r->h;
}

void damage(int x, int y, int w, int h)
{
	gfx_damage(x, y, w, h);
}

void damage_r(const gfx_rect *r)
{
	gfx_damage(r->x, r->y, r->w, r->h);
}

int clip_hits(const gfx_surface *c, int x, int y, int w, int h)
{
	return x < c->clip.x + c->clip.w && x + w > c->clip.x &&
	       y < c->clip.y + c->clip.h && y + h > c->clip.y &&
	       w > 0 && h > 0;
}

void text_centre(gfx_surface *c, const gfx_font *f, int cx, int baseline,
                 const char *t, gfx_color col)
{
	gfx_font_text(c, f, cx - gfx_font_width(f, t) / 2, baseline, t, col);
}

void text_right(gfx_surface *c, const gfx_font *f, int right, int baseline,
                const char *t, gfx_color col)
{
	gfx_font_text(c, f, right - gfx_font_width(f, t), baseline, t, col);
}

/* Word wrapping: as many whole words per line as fit in w, breaking inside
*  a word only when the word alone is wider than the line. y is the top of
*  the first line. With c == 0 nothing is drawn and only the height is
*  worked out, which is how a window sizes itself to its text. Returns the
*  height used. Lines outside the clip window are measured but not drawn. */
int text_wrap(gfx_surface *c, const gfx_font *f, int x, int y, int w,
              const char *t, gfx_color col, int line_h)
{
	const char *p = t;
	int n;
	int k;
	int top = y;

	while(*p)
	{
		while(*p == ' ')
			p++;
		if(*p == '\0')
			break;

		n = gfx_font_fit(f, p, -1, w);
		if(n == 0)
		{
			/* Not even one character fits: take one anyway, or the
			*  loop would never move. */
			const char *q = p;
			gfx_utf8_next(&q);
			n = (int)(q - p);
		}
		else if(p[n] != '\0' && p[n] != ' ')
		{
			for(k = n; k > 0 && p[k] != ' '; k--)
				;
			if(k > 0)
				n = k;
		}

		if(c && clip_hits(c, x, y, w, line_h))
			gfx_font_text_n(c, f, x, y + f->ascent, p, n, col);

		p += n;
		y += line_h;
	}

	return y - top;
}


/* ------------------------------------------------------------------ */
/* The frame                                                           */
/* ------------------------------------------------------------------ */

static void cursor_rect(int x, int y, gfx_rect *r)
{
	r->x = x - CURSOR_HOT_X;
	r->y = y - CURSOR_HOT_Y;
	r->w = img_cursor.w;
	r->h = img_cursor.h;
}

/* Back to front. See the header for why the order is the whole design. */
static void paint_scene(gfx_surface *c)
{
	gfx_rect r;

	desk_paint(c);
	wm_paint(c);
	dock_paint(c);
	menu_paint_bar(c);
	menu_paint(c);
	dock_paint_tip(c);

	cursor_rect(ptr_x, ptr_y, &r);
	if(clip_hits(c, r.x, r.y, r.w, r.h))
		gfx_draw_image(c, r.x, r.y, &img_cursor, 255, 0);
}

static void gui_frame(void)
{
	gfx_surface *c = gfx_canvas();
	gfx_rect r;
	unsigned long bytes;
	int i;
	int n;
	int t0;

	t0 = now_ms();
	n = gfx_damage_count();
	for(i = 0; i < n; i++)
	{
		if(!gfx_damage_at(i, &r))
			continue;
		gfx_clip_set(c, r.x, r.y, r.w, r.h);
		paint_scene(c);
	}
	gfx_clip_none(c);

	bytes = gfx_flush();
	gui_flush_ms += now_ms() - t0;

	gui_frames++;
	gui_flush_rects += (unsigned long)n;
	gui_flush_bytes += bytes;
	gui_last_bytes = bytes;
	if(bytes > 0 && bytes < gui_min_bytes)
		gui_min_bytes = bytes;
}

static void move_pointer(int x, int y)
{
	gfx_rect r;

	x = clampi(x, 0, scr_w - 1);
	y = clampi(y, 0, scr_h - 1);
	if(x == ptr_x && y == ptr_y)
		return;

	cursor_rect(ptr_x, ptr_y, &r);
	damage_r(&r);
	ptr_x = x;
	ptr_y = y;
	cursor_rect(ptr_x, ptr_y, &r);
	damage_r(&r);
}

/* The menu bar shows the frontmost app's name and menus, so it is laid
*  out again whenever that changes -- checked after every event rather than
*  signalled from every place that can change focus.
*
*  The check compares slots, so it cannot see one program's window close
*  and another's open in the SAME slot between two checks: the slot would
*  look as focused as before, the new window would never hear FOCUS_IN and
*  the menu bar would keep the old window's name. clients.c, which is the
*  only place that reuses a slot within one turn, calls this after a
*  window closes and before the slot is given out again. */
void gui_check_focus(void)
{
	int f = wm_focused();

	if(f == gui_last_focus)
		return;
	clients_focus(gui_last_focus, f);
	gui_last_focus = f;
	menu_layout();
	damage(0, 0, scr_w, MENUBAR_H);
}


/* ------------------------------------------------------------------ */
/* Actions                                                             */
/* ------------------------------------------------------------------ */

void gui_action(int action, int arg)
{
	int f = wm_focused();

	switch(action)
	{
		case ACT_ABOUT:
			wm_open(APP_ABOUT);
			break;
		case ACT_CONSOLE:
			gui_running = 0;
			break;
		case ACT_TERM:
			wm_open(APP_TERM);
			break;
		case ACT_QUIT_APP:
		case ACT_CLOSE:
			if(f >= 0)
				wm_ask_close(f);
			break;
		case ACT_OPEN_DISK:
			files_show("/");
			break;
		case ACT_MINIMIZE:
			if(f >= 0)
				wm_minimize(f);
			break;
		case ACT_ZOOM:
			if(f >= 0)
				wm_zoom(f);
			break;
		case ACT_FRONT:
			wm_front_all();
			break;
		case ACT_RAISE:
			/* From the Window menu, which lists programs' windows too --
			*  but only open ones: a client slot is not something to open. */
			if((arg >= 0 && arg < APP_COUNT) || wm_is_open(arg))
				wm_open(arg);
			break;
		case ACT_OPEN:
			if(arg >= 0 && arg < APP_COUNT)
				wm_open(arg);
			break;
		case ACT_HELP:
			wm_open(APP_HELP);
			break;
		case ACT_NEW_DEMO:
			clients_new_demo();
			break;
		default:
			break;
	}
	gui_check_focus();
}


/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

static void on_press(const tos_input_event *ev)
{
	int x = ptr_x;
	int y = ptr_y;
	int t = (int)ev->time_ms;

	if(press_clicks == 1 && t - press_time <= GUI_DCLICK_MS &&
	   x - press_x <= GUI_DCLICK_PX && press_x - x <= GUI_DCLICK_PX &&
	   y - press_y <= GUI_DCLICK_PX && press_y - y <= GUI_DCLICK_PX)
		press_clicks = 2;
	else
		press_clicks = 1;
	press_time = t;
	press_x = x;
	press_y = y;

	/* An open menu takes every click: one outside it closes it and is not
	*  passed on, the way every desktop has always done it. */
	if(menu_is_open() || y < MENUBAR_H)
	{
		menu_press(x, y);
		return;
	}
	if(dock_press(x, y))
		return;
	if(wm_press(x, y, press_clicks))
		return;
	desk_press(x, y, press_clicks);
}

static void on_release(void)
{
	if(menu_is_open())
		menu_release(ptr_x, ptr_y);
	dock_release(ptr_x, ptr_y);
	wm_release(ptr_x, ptr_y);
}

static void on_key(int key)
{
	if(key == 27)
	{
		if(menu_is_open())
			menu_close();
		else
			gui_running = 0;
		return;
	}
	if(menu_is_open())
		return;
	if(key == '\t')
	{
		wm_cycle();
		return;
	}
	wm_key(key);
}

static void on_event(const tos_input_event *ev)
{
	if(ev->type == TOS_INPUT_KEY)
	{
		on_key((int)(ev->key & 0xFF));
	}
	else if(ev->type == TOS_INPUT_MOUSE)
	{
		move_pointer((int)ev->x, (int)ev->y);
		ptr_buttons = (int)ev->buttons;

		if((ev->changed & 0x01) != 0)
		{
			if((ev->buttons & 0x01) != 0)
				on_press(ev);
			else
				on_release();
		}

		if(menu_is_open())
			menu_motion(ptr_x, ptr_y);
		dock_motion(ptr_x, ptr_y);
		wm_motion(ptr_x, ptr_y, ptr_buttons);
		if(!menu_is_open())
			clients_hover(ptr_x, ptr_y, ptr_buttons);
	}
	gui_check_focus();
}


/* ------------------------------------------------------------------ */
/* Startup                                                             */
/* ------------------------------------------------------------------ */

/* Times the two expensive things, so Activity can report numbers rather
*  than adjectives. By repetition, because now_ms() counts milliseconds.
*  The canvas already holds the finished picture, so blitting it again and
*  repainting it again changes nothing anybody can see. */
static void benchmark(void)
{
	gfx_surface *c = gfx_canvas();
	int t0;
	int i;

	t0 = now_ms();
	for(i = 0; i < GUI_BENCH_ROUNDS; i++)
		gfx_blit(0, 0, c->w, c->h);
	gui_bench_blit_us = ((now_ms() - t0) * 1000) / GUI_BENCH_ROUNDS;

	t0 = now_ms();
	for(i = 0; i < GUI_BENCH_ROUNDS; i++)
		paint_scene(c);
	gui_bench_paint_us = ((now_ms() - t0) * 1000) / GUI_BENCH_ROUNDS;
}

/* Why there is no picture, in terms the person at the machine can act on.
*  TOS_ENODEV is not a fault: it is how "make run" boots. rc is what
*  gfx_open() answered, -TOS_Exxx. */
static void explain_no_screen(int rc)
{
	switch(-rc)
	{
		case TOS_ENODEV:
			printf("gui: this machine booted into text mode -- there is no\n");
			printf("     framebuffer to draw on, which is normal and not a\n");
			printf("     fault. QEMU's \"-kernel\" loader, which \"make run\"\n");
			printf("     uses, does not implement the Multiboot video request.\n");
			printf("     Boot the ISO or the boot disk instead:\n");
			printf("         make run-iso\n");
			printf("         make run-bootdisk\n");
			break;

		case TOS_EBUSY:
			printf("gui: another task is holding the screen. Only one may:\n");
			printf("     the kernel console lives on it too and stops\n");
			printf("     painting while somebody else has it.\n");
			break;

		case TOS_ENOMEM:
			printf("gui: the screen is larger than %dx%d, which is more than\n",
			       GFX_MAX_WIDTH, GFX_MAX_HEIGHT);
			printf("     the back buffer compiled into this program can hold.\n");
			printf("     That buffer is .bss and cannot grow at run time, so\n");
			printf("     the way out is a smaller mode or a taller ceiling in\n");
			printf("     user/include/tomatos/gfxlib.h -- which costs 4 more\n");
			printf("     bytes of memory per pixel, twice over in this\n");
			printf("     program.\n");
			break;

		case TOS_ENOSYS:
			printf("gui: this kernel has no fb_map() -- it is older than\n");
			printf("     this program. Nothing to do but boot a newer one.\n");
			break;

		default:
			printf("gui: could not take the screen: %s.\n", strerror(-rc));
			break;
	}
}

static int usage(const char *why)
{
	printf("gui: %s\n", why);
	printf("Syntax: gui [-l en|de] [-t]\n");
	printf("        -l   the language of the desktop, English by default\n");
	printf("        -t   open the Terminal as well as the welcome window\n");
	printf("        Escape gives the screen back.\n");
	return GUI_FAILED;
}


/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
	tos_input_event ev;
	gfx_surface *c;
	int rc;
	int i;
	int lang;
	int next_tick;
	int last_flush;
	int now;
	int with_term = 0;

	for(i = 1; i < argc; i++)
	{
		/* -t is for whoever wants the shell in front from the start --
		*  and for the smoke test, which cannot click the dock. */
		if(strcmp(argv[i], "-t") == 0)
		{
			with_term = 1;
			continue;
		}
		if(strcmp(argv[i], "-l") == 0 && i + 1 < argc)
		{
			lang = strings_lang_by_name(argv[++i]);
			if(lang < 0)
				return usage("there is no such language here.");
			strings_set_lang(lang);
		}
		else
		{
			return usage("unexpected argument.");
		}
	}

	rc = gfx_open();
	if(rc < 0)
	{
		explain_no_screen(rc);
		return (rc == -TOS_ENODEV) ? GUI_NO_SCREEN : GUI_FAILED;
	}

	c = gfx_canvas();
	scr_w = c->w;
	scr_h = c->h;
	ptr_x = scr_w / 2;
	ptr_y = scr_h / 2;

	/* In this order: the wallpaper cache and the clock first, because the
	*  menu bar's layout measures the clock; the dock before the windows,
	*  because a window is placed in the space above it. */
	desk_init(c);
	dock_layout();
	wm_init();
	menu_layout();

	wm_open(APP_HELP);
	if(with_term)
		wm_open(APP_TERM);
	gui_check_focus();

	/* The first frame is the one case where the whole screen really is
	*  new, so it is painted unclipped and blitted whole, and whatever the
	*  setup above recorded as damage is moot. */
	gfx_damage_clear();
	gfx_clip_none(c);
	paint_scene(c);
	gfx_blit(0, 0, c->w, c->h);

	/* On the serial line too, where the smoke test waits for it: the
	*  kernel writes everything a program prints to COM1 first, whether or
	*  not the console is on the screen. */
	printf("gui: desktop up %dx%dx%lu\n", scr_w, scr_h, gfx_screen()->bpp);

	benchmark();

	now = now_ms();
	next_tick = now + GUI_TICK_MS;
	last_flush = now;
	gui_running = 1;

	while(gui_running)
	{
		rc = tos_input(&ev, GUI_INPUT_MS);
		if(rc == 1)
			on_event(&ev);

		/* Every turn rather than every tick: see term_pump(). The other
		*  programs' windows likewise -- tos_input() comes back early when
		*  one of them has news (syswin.c wakes it), so their pictures are
		*  as prompt as the pointer. */
		term_pump();
		clients_pump();
		gui_check_focus();

		now = now_ms();
		if(now - next_tick >= 0)
		{
			desk_tick(now);
			wm_tick(now);
			next_tick = now + GUI_TICK_MS;
		}

		/* Flush when the queue has run dry (the input call timed out) or
		*  the frame budget is up. */
		if(gfx_damage_count() != 0 &&
		   (rc != 1 || now - last_flush >= GUI_FRAME_MS))
		{
			gui_frame();
			last_flush = now;
		}

		/* Nothing left unflushed: whatever programs drew is on the screen
		*  now, so they may draw the next picture. */
		if(gfx_damage_count() == 0)
			clients_frame_done();
	}

	gfx_close();

	printf("gui: %lu frames, %lu damage rectangles, %lu KiB copied to the\n",
	       gui_frames, gui_flush_rects, gui_flush_bytes / 1024);
	printf("     screen in %d ms. One full screen would have been %lu KiB\n",
	       gui_flush_ms,
	       ((unsigned long)scr_w * (unsigned long)scr_h * 4ul) / 1024);
	printf("     per frame; the cheapest frame here was %lu bytes.\n",
	       gui_min_bytes == ~0ul ? 0ul : gui_min_bytes);

	return GUI_OK;
}
