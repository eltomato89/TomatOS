/* TomatOS - libtk, the app loop
*  Desc: tk_run(): a window from the kernel, its events turned into calls
*        of an app's functions, and pictures sent no faster than the
*        desktop shows them.
*
*  ------------------------------------------------------------------------
*  Painting
*  ------------------------------------------------------------------------
*  The window's buffer is the kernel's, mapped into this program
*  (tomatos/twin.h), and it is described once as a gfx_surface, so an app
*  paints into it with libgfx exactly as it painted into the desktop's back
*  buffer when it lived there. What changed is collected as one rectangle,
*  the union of every tk_redraw_rect() since the last picture; the loop
*  sets the surface's clip window to it, fills it with the window's
*  background, lets the app paint, and tells the desktop (twin_damage()).
*
*  Then it waits for TOS_EV_FRAME before it paints again: the desktop sends
*  it once that picture is on the screen. Painting into the buffer while
*  the desktop is still copying out of it would show half of one picture
*  and half of the next, and painting faster than the desktop can show
*  would only spend the CPU the desktop needs. A desktop that never answers
*  -- it may be busy, or minimised windows are not repainted -- must not
*  stop the app for good either, so after FRAME_GIVE_UP_MS the next
*  picture goes out regardless.
*
*  ------------------------------------------------------------------------
*  Clicks
*  ------------------------------------------------------------------------
*  The desktop sends a press, the moves while the button is held, and the
*  release, relative to the window's top left -- and not whether a press
*  was the second of a double click, which only the receiver can tell: two
*  presses within TK_DCLICK_MS and TK_DCLICK_PX of each other, the rule the
*  desktop uses on its own desktop.
*
*  ------------------------------------------------------------------------
*  The end
*  ------------------------------------------------------------------------
*  A window created while no desktop is running starts with
*  TOS_EV_DESKTOP_GONE in its queue (syswin.c). An app started at the
*  console finds it there before anything else and ends at once, saying
*  so, rather than holding its buffer for a desktop that may never come.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>
#include <tomatos/twin.h>
#include <tomatos/tk.h>

#define TK_DCLICK_MS        500
#define TK_DCLICK_PX          4
#define FRAME_GIVE_UP_MS    500

static const tk_app *app;
static twin_window   win;
static int           win_up;          /* win is open                      */

/* A title asked for before the window exists -- Files names its window
*  after the folder it opens, before tk_run() -- used when it opens.
*  win.fd cannot tell: a zeroed twin_window has fd 0, which is stdin. */
static char          early_title[TOS_WIN_TITLE_MAX];
static gfx_surface   surf;
static int           running;
static int           active;
static int           watching;        /* app->watch_fd is polled          */

static int           dirty;
static int           dx0, dy0, dx1, dy1;
static int           in_flight;
static int           sent_at;

static int           pressed;
static int           press_time;
static int           press_x;
static int           press_y;
static int           press_clicks;

/* The window's buffer as a surface: XRGB8888, which is libgfx's own
*  layout, so painting into it is painting. */
static int describe(void)
{
	return gfx_surface_init(&surf, win.pixels, win.w, win.h, win.pitch, 32,
	                        16, 8, 8, 8, 0, 8);
}

void tk_redraw_rect(int x, int y, int w, int h)
{
	if(w <= 0 || h <= 0)
		return;
	if(!dirty)
	{
		dx0 = x;
		dy0 = y;
		dx1 = x + w;
		dy1 = y + h;
		dirty = 1;
		return;
	}
	if(x < dx0) dx0 = x;
	if(y < dy0) dy0 = y;
	if(x + w > dx1) dx1 = x + w;
	if(y + h > dy1) dy1 = y + h;
}

void tk_redraw(void)
{
	tk_redraw_rect(0, 0, win.w, win.h);
}

void tk_set_title(const char *title)
{
	if(win_up)
		twin_title(&win, title);
	else
		strlcpy(early_title, title, sizeof early_title);
}

void tk_quit(void)
{
	running = 0;
}

void tk_unwatch(void)
{
	watching = 0;
}

int tk_width(void)
{
	return win.w;
}

int tk_height(void)
{
	return win.h;
}

/* What changed, painted and sent -- unless the last picture is still on
*  its way to the screen. */
static void present(void)
{
	gfx_rect body;
	int x0;
	int y0;
	int x1;
	int y1;

	if(!dirty)
		return;
	if(in_flight && now_ms() - sent_at < FRAME_GIVE_UP_MS)
		return;

	x0 = clampi(dx0, 0, win.w);
	y0 = clampi(dy0, 0, win.h);
	x1 = clampi(dx1, 0, win.w);
	y1 = clampi(dy1, 0, win.h);
	dirty = 0;
	if(x1 <= x0 || y1 <= y0)
		return;

	gfx_clip_set(&surf, x0, y0, x1 - x0, y1 - y0);
	gfx_fill_rect(&surf, x0, y0, x1 - x0, y1 - y0,
	              (app->flags & TOS_WIN_F_DARK) ? COL_DARK_BG : COL_WIN_BG);
	body.x = 0;
	body.y = 0;
	body.w = win.w;
	body.h = win.h;
	if(app->paint)
		app->paint(&surf, &body, active);
	gfx_clip_none(&surf);

	twin_damage(&win, x0, y0, x1 - x0, y1 - y0);
	in_flight = 1;
	sent_at = now_ms();
}

static void on_press(const tos_win_event *ev)
{
	int t = (int)ev->time_ms;

	if(press_clicks == 1 && t - press_time <= TK_DCLICK_MS &&
	   ev->x - press_x <= TK_DCLICK_PX && press_x - ev->x <= TK_DCLICK_PX &&
	   ev->y - press_y <= TK_DCLICK_PX && press_y - ev->y <= TK_DCLICK_PX)
		press_clicks = 2;
	else
		press_clicks = 1;
	press_time = t;
	press_x = ev->x;
	press_y = ev->y;

	pressed = 1;
	if(app->press)
		app->press(ev->x, ev->y, press_clicks);
}

/* The desktop zoomed the window, or put it back: a buffer of the new
*  size, all of it painted. An app without resize() keeps its size, and
*  the desktop shows the rest of the frame empty. */
static void on_resize(int w, int h)
{
	int rc;

	if(app->resize == 0 || (w == win.w && h == win.h))
		return;
	rc = twin_resize(&win, w, h);
	if(rc < 0 || !describe())
	{
		printf("%s: could not resize to %dx%d (error %d)\n", app->name, w,
		       h, -rc);
		return;
	}
	app->resize(win.w, win.h);
	in_flight = 0;
	tk_redraw();
}

static void on_event(const tos_win_event *ev)
{
	switch(ev->type)
	{
		case TOS_EV_KEY:
			/* A key without a character (TOS_KEY_*) only for an app
			*  that asked for them: an older one would take 0x102 for
			*  something it is not. */
			if(app->keymod)
				app->keymod((int)ev->key, (int)ev->a);
			else if(app->key && ev->key < 0x100)
				app->key((int)ev->key);
			break;
		case TOS_EV_MOUSE_DOWN:
			if(ev->buttons & 1)
				on_press(ev);
			break;
		case TOS_EV_MOUSE_MOVE:
			if(pressed && (ev->buttons & 1) && app->drag)
				app->drag(ev->x, ev->y);
			break;
		case TOS_EV_MOUSE_UP:
			if(pressed)
			{
				pressed = 0;
				if(app->release)
					app->release(ev->x, ev->y);
			}
			break;
		case TOS_EV_FOCUS_IN:
		case TOS_EV_FOCUS_OUT:
			active = (ev->type == TOS_EV_FOCUS_IN);
			tk_redraw();
			break;
		case TOS_EV_FRAME:
			in_flight = 0;
			break;
		case TOS_EV_RESIZE:
			on_resize((int)ev->a, (int)ev->b);
			break;
		case TOS_EV_CLOSE_REQ:
			running = 0;
			break;
		case TOS_EV_DESKTOP_GONE:
			printf("%s: desktop gone\n", app->name);
			running = 0;
			break;
		default:
			break;
	}
}

/* How long the next wait may be: until the next tick, or a moment when a
*  picture is held back for a FRAME that may not come, or for ever. */
static int wait_ms(int next_tick)
{
	int left = -1;
	int now = now_ms();

	if(app->tick && app->tick_ms > 0)
		left = (next_tick - now > 0) ? next_tick - now : 0;
	if(dirty && in_flight)
	{
		int give_up = FRAME_GIVE_UP_MS - (now - sent_at);

		if(give_up < 0)
			give_up = 0;
		if(left < 0 || give_up < left)
			left = give_up;
	}
	return left;
}

/* twin_next_event() for an app with watch_fd: the window's descriptor
*  and that one in one poll(), watch() called when the other is ready, and
*  then whatever event the window has, without waiting again. */
static int next_or_watch(tos_win_event *ev, int timeout_ms)
{
	tos_pollfd p[2];
	int rc;

	rc = twin_next_event(&win, ev, 0);
	if(rc != 0)
		return rc;

	p[0].fd = win.fd;
	p[0].events = TOS_POLLIN;
	p[0].revents = 0;
	p[1].fd = app->watch_fd;
	p[1].events = TOS_POLLIN;
	p[1].revents = 0;
	rc = tos_poll(p, 2, timeout_ms);
	if(rc > 0 && p[1].revents != 0)
		app->watch();
	return twin_next_event(&win, ev, 0);
}

int tk_run(const tk_app *a, const char *title)
{
	tos_win_event ev;
	int next_tick;
	int first;
	int now;
	int rc;

	app = a;
	tk_lang_init();

	if(early_title[0] != '\0')
		title = early_title;
	rc = twin_open_flags(&win, app->w, app->h, title, app->flags);
	if(rc < 0)
	{
		printf("%s: no window (error %d)\n", app->name, -rc);
		return 1;
	}
	win_up = 1;
	if(!describe())
	{
		printf("%s: the window's buffer is not a surface\n", app->name);
		twin_close(&win);
		win_up = 0;
		return 1;
	}

	/* Without a desktop the kernel queued DESKTOP_GONE as the window's
	*  first event; see the header. */
	first = twin_next_event(&win, &ev, 0);
	if(first == 1 && ev.type == TOS_EV_DESKTOP_GONE)
	{
		printf("%s: there is no desktop to show the window on\n",
		       app->name);
		twin_close(&win);
		win_up = 0;
		return 1;
	}

	running = 1;
	active = 1;
	tk_redraw();
	present();
	printf("%s: window up (window %u, %dx%d)\n", app->name,
	       (unsigned)(win.id & 0xFF), win.w, win.h);
	if(first == 1)
		on_event(&ev);

	watching = (app->watch != 0);
	next_tick = now_ms() + app->tick_ms;
	while(running)
	{
		if(watching)
			rc = next_or_watch(&ev, wait_ms(next_tick));
		else
			rc = twin_next_event(&win, &ev, wait_ms(next_tick));
		if(rc < 0)
			break;                   /* the window is gone */
		if(rc == 1)
			on_event(&ev);

		now = now_ms();
		if(running && app->tick && app->tick_ms > 0 &&
		   now - next_tick >= 0)
		{
			app->tick(now);
			next_tick = now + app->tick_ms;
		}
		if(running)
			present();
	}

	twin_close(&win);
	win_up = 0;
	return 0;
}
