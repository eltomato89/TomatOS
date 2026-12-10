/* TomatOS - gui: windows
*  Desc: Where every window is, which is in front, which has the focus, and
*        everything a window does by itself: its frame and shadow, the
*        traffic lights, being dragged, minimised, zoomed and closed.
*
*  ONE WINDOW PER APP. Each app has at most one window, so a window is
*  named by its app and the whole model is an array indexed by app plus a
*  Z order. That is a real limitation -- two Files windows side by side
*  would be useful -- and it is the one that keeps every app's state a
*  handful of statics in its own file instead of a structure per window
*  that something would have to allocate.
*
*  AND ONE PER CLIENT SLOT. Since v0.8 other programs have windows too, and
*  the same arrays hold them past the apps (APP_COUNT .. APP_MAX - 1, see
*  ui.h). To everything in this file they are windows like any other --
*  placed, raised, dragged, minimised the same way -- with three
*  differences, each of them a question of who decides: what is inside is
*  the program's picture, which clients.c copies in; what happens inside
*  (presses, drags, keys) is handed to the program rather than to an app's
*  functions; and the close button ASKS the program (wm_ask_close()), which
*  closes its window itself or does not.
*
*  FOCUS is the frontmost visible window, unless the desktop was clicked
*  last, which gives the menu bar to the desktop the way clicking the
*  desktop on a Mac gives it to the Finder. Everything that depends on
*  focus -- the menu bar's app name, which window's traffic lights are in
*  colour, whose shadow is the large one -- asks wm_focused() and is
*  repainted when it changes.
*
*  WHAT A CHANGE DAMAGES is a window's whole footprint: the frame plus the
*  reach of its shadow on every side (SHADOW_L/R/T/B in ui.h). Damaging the
*  frame alone would leave a ghost of the shadow behind on every move.
*
*  THE ROUNDED CORNERS ARE THE APPS' BUSINESS TOO. An app paints its body
*  inside a clip rectangle, and a rectangle cannot follow a rounded corner;
*  so the frame is filled with the body colour, rounded, before the app
*  paints, and an app that colours a strip along the bottom edge does it
*  with wm_fill_frame(), which fills the frame's own rounded shape clipped
*  to the strip. That is the same trick the title bar uses on its top
*  corners.
*/
#include "ui.h"

#define WIN_MARGIN     6         /* zoomed windows keep this much air      */
#define CASCADE       26

static gui_win win[APP_MAX];
static int     zord[APP_MAX];    /* bottom to top                          */
static int     nz;
static int     desk_focus;

static int     drag_app = -1;
static int     drag_dx;
static int     drag_dy;
static int     body_app = -1;    /* gets drag and release after a press    */
static int     btn_app = -1;     /* a traffic light is held down           */
static int     btn_which = -1;
static int     btn_inside;
static int     hover_app = -1;   /* the pointer is over its traffic lights */


/* ------------------------------------------------------------------ */
/* Geometry                                                            */
/* ------------------------------------------------------------------ */

static int bar_h(int a)
{
	return app_get(a)->bar_h;
}

void wm_body(int a, gfx_rect *r)
{
	*r = win[a].r;
	r->y += bar_h(a);
	r->h -= bar_h(a);
}

static void bar_rect(int a, gfx_rect *r)
{
	*r = win[a].r;
	r->h = bar_h(a);
}

static void outer_rect(int a, gfx_rect *r)
{
	r->x = win[a].r.x - SHADOW_L;
	r->y = win[a].r.y - SHADOW_T;
	r->w = win[a].r.w + SHADOW_L + SHADOW_R;
	r->h = win[a].r.h + SHADOW_T + SHADOW_B;
}

static int light_cx(int a, int i)
{
	return win[a].r.x + LIGHT_X0 + LIGHT_D / 2 + i * LIGHT_PITCH;
}

static int light_cy(int a)
{
	return win[a].r.y + bar_h(a) / 2;
}

/* Which traffic light is at (x, y): 0 close, 1 minimise, 2 zoom, or -1. A
*  little more generous than the 12 pixel circle, as a target should be. */
static int light_at(int a, int x, int y)
{
	int i;
	int dx;
	int dy = y - light_cy(a);

	if(dy < -8 || dy > 8)
		return -1;
	for(i = 0; i < 3; i++)
	{
		dx = x - light_cx(a, i);
		if(dx >= -8 && dx <= 8)
			return i;
	}
	return -1;
}

/* The space a zoomed window fills: below the menu bar, above the dock. */
static void work_area(gfx_rect *r)
{
	r->x = WIN_MARGIN;
	r->y = MENUBAR_H + WIN_MARGIN;
	r->w = scr_w - 2 * WIN_MARGIN;
	r->h = dock_top() - WIN_MARGIN - r->y;
	if(r->h < 200)
		r->h = scr_h - r->y - WIN_MARGIN;
}


/* ------------------------------------------------------------------ */
/* Damage                                                              */
/* ------------------------------------------------------------------ */

void wm_damage(int a)
{
	gfx_rect r;

	if(a < 0 || !win[a].open)
		return;
	outer_rect(a, &r);
	damage_r(&r);
}

void wm_damage_body(int a)
{
	gfx_rect r;

	if(a < 0 || !win[a].open || win[a].minimized)
		return;
	wm_body(a, &r);
	damage_r(&r);
}

void wm_damage_bar(int a)
{
	gfx_rect r;

	if(a < 0 || !win[a].open || win[a].minimized)
		return;
	bar_rect(a, &r);
	damage_r(&r);
}


/* ------------------------------------------------------------------ */
/* The model                                                           */
/* ------------------------------------------------------------------ */

void wm_init(void)
{
	memset(win, 0, sizeof win);
	nz = 0;
	desk_focus = 0;
}

int wm_is_open(int a)
{
	return a >= 0 && a < APP_MAX && win[a].open;
}

int wm_is_minimized(int a)
{
	return wm_is_open(a) && win[a].minimized;
}

int wm_count(void)
{
	return nz;
}

int wm_at_z(int i)
{
	return (i >= 0 && i < nz) ? zord[i] : -1;
}

int wm_focused(void)
{
	int i;

	if(desk_focus)
		return -1;
	for(i = nz - 1; i >= 0; i--)
		if(!win[zord[i]].minimized)
			return zord[i];
	return -1;
}

int wm_dragging(void)
{
	return drag_app >= 0;
}

static void z_remove(int a)
{
	int i;
	int j = 0;

	for(i = 0; i < nz; i++)
		if(zord[i] != a)
			zord[j++] = zord[i];
	nz = j;
}

/* Raising changes two windows' looks, the one that comes forward and the
*  one that loses the focus, so both are damaged whole. */
void wm_raise(int a)
{
	int before = wm_focused();

	if(!wm_is_open(a))
		return;
	z_remove(a);
	zord[nz++] = a;
	desk_focus = 0;
	wm_damage(before);
	wm_damage(a);
}

void wm_focus_desktop(void)
{
	int before = wm_focused();

	desk_focus = 1;
	wm_damage(before);
}

/* Where a window opens the first time: each app has a home on the screen,
*  given as a fraction (in thousandths) of the free space around it in the
*  work area, so that at 1920x1080 the apps spread out -- the Clock top
*  left, the Calculator right, Activity bottom right -- and on a small
*  screen they still land inside it. A window that would sit exactly where
*  another one already is steps down and right, so that two are never
*  mistaken for one. After that a window opens where it was closed, the
*  way a Mac remembers it.
*
*  A program's window has no home of its own: it opens a little above the
*  middle, and the cascade below keeps a second one from hiding the first.
*  Its slot forgets the place when the window closes -- the next program
*  in that slot is somebody else. */
static const short home[APP_COUNT][2] =
{
	{ 280, 260 },   /* APP_FILES    */
	{ 780, 200 },   /* APP_CALC     */
	{ 130,  90 },   /* APP_CLOCK    */
	{ 860, 920 },   /* APP_ACTIVITY */
	{ 500, 300 },   /* APP_HELP     */
	{ 500, 280 },   /* APP_ABOUT    */
	{ 380, 420 },   /* APP_TERM     */
};

#define CLIENT_HOME_X  500
#define CLIENT_HOME_Y  380

static int placed[APP_MAX];

static void place(int a)
{
	const app_desc *d = app_get(a);
	gfx_rect area;
	int w = d->body_w;
	int h = d->body_h + d->bar_h;
	int hx = IS_CLIENT(a) ? CLIENT_HOME_X : home[a][0];
	int hy = IS_CLIENT(a) ? CLIENT_HOME_Y : home[a][1];
	int moved = 1;
	int tries;
	int i;

	if(placed[a])
	{
		if(win[a].zoomed)
			win[a].r = win[a].saved;
		return;
	}
	placed[a] = 1;

	work_area(&area);
	if(w > area.w)
		w = area.w;
	if(h > area.h)
		h = area.h;

	win[a].r.w = w;
	win[a].r.h = h;
	win[a].r.x = area.x + (area.w - w) * hx / 1000;
	win[a].r.y = area.y + (area.h - h) * hy / 1000;

	for(tries = 0; moved && tries < 8; tries++)
	{
		moved = 0;
		for(i = 0; i < nz; i++)
			if(zord[i] != a &&
			   win[zord[i]].r.x - win[a].r.x < 8 &&
			   win[a].r.x - win[zord[i]].r.x < 8 &&
			   win[zord[i]].r.y - win[a].r.y < 8 &&
			   win[a].r.y - win[zord[i]].r.y < 8)
			{
				win[a].r.x += CASCADE;
				win[a].r.y += CASCADE;
				moved = 1;
			}
	}
	win[a].r.x = clampi(win[a].r.x, area.x, area.x + area.w - w);
	win[a].r.y = clampi(win[a].r.y, area.y, area.y + area.h - h);
}

/* For an app whose height depends on its text, which depends on the
*  language: called from its open(), after place(). The window keeps its
*  middle where place() put it, and stays on the screen. */
void wm_set_body(int a, int w, int h)
{
	gfx_rect area;
	int cx;
	int cy;

	if(!wm_is_open(a) || win[a].zoomed)
		return;
	work_area(&area);
	cx = win[a].r.x + win[a].r.w / 2;
	cy = win[a].r.y + win[a].r.h / 2;
	win[a].r.w = (w < area.w) ? w : area.w;
	win[a].r.h = (h + bar_h(a) < area.h) ? h + bar_h(a) : area.h;
	win[a].r.x = clampi(cx - win[a].r.w / 2, area.x,
	                    area.x + area.w - win[a].r.w);
	win[a].r.y = clampi(cy - win[a].r.h / 2, area.y,
	                    area.y + area.h - win[a].r.h);
}

/* Opening is raising, with one difference that matters: the window that
*  had the focus has to be asked for BEFORE the new one joins the Z order
*  or comes out of the dock, because from then on wm_focused() names the
*  new one, and the old one would keep its active look -- coloured lights,
*  large shadow -- everywhere outside the new window's footprint. */
void wm_open(int a)
{
	int before = wm_focused();

	if(a < 0 || a >= APP_MAX)
		return;

	if(!win[a].open)
	{
		place(a);
		win[a].open = 1;
		win[a].minimized = 0;
		win[a].zoomed = 0;
		zord[nz++] = a;
		if(app_get(a)->open)
			app_get(a)->open();
	}
	else if(win[a].minimized)
	{
		win[a].minimized = 0;
		clients_shown(a, 1);
	}

	wm_raise(a);
	if(before != a)
		wm_damage(before);
	dock_damage();
}

void wm_close(int a)
{
	if(!wm_is_open(a))
		return;
	wm_damage(a);
	win[a].open = 0;
	if(IS_CLIENT(a))
		placed[a] = 0;
	z_remove(a);

	/* Everything that remembers the window by its slot lets go of it now:
	*  a program's slot is given to a waiting window at once
	*  (admit_waiting() in clients.c), often at the same place on the
	*  screen, and a traffic light held down on the old window would
	*  otherwise be released on the new one -- a CLOSE_REQ its program
	*  never asked for. */
	if(drag_app == a)
		drag_app = -1;
	if(body_app == a)
		body_app = -1;
	if(btn_app == a)
	{
		btn_app = -1;
		btn_which = -1;
	}
	if(hover_app == a)
		hover_app = -1;
	wm_damage(wm_focused());
	dock_damage();
}

/* The close button, Close Window and Quit: an app's window just closes, a
*  program's is asked to (TOS_EV_CLOSE_REQ). The program may have unsaved
*  work, or may simply not be listening -- in which case the window stays,
*  and the place to end the program is the shell that started it. */
void wm_ask_close(int a)
{
	if(IS_CLIENT(a))
		clients_close_req(a);
	else
		wm_close(a);
}

void wm_minimize(int a)
{
	if(!wm_is_open(a) || win[a].minimized)
		return;
	wm_damage(a);
	win[a].minimized = 1;
	clients_shown(a, 0);
	if(hover_app == a)
		hover_app = -1;
	wm_damage(wm_focused());
	dock_damage();
}

void wm_zoom(int a)
{
	gfx_rect area;

	if(!wm_is_open(a) || !(app_get(a)->flags & APPF_ZOOM))
		return;

	wm_damage(a);
	if(win[a].zoomed)
	{
		win[a].r = win[a].saved;
		win[a].zoomed = 0;
	}
	else
	{
		win[a].saved = win[a].r;
		work_area(&area);
		win[a].r = area;
		win[a].zoomed = 1;
	}
	wm_damage(a);
}

/* Tab: the window at the back comes to the front, so repeated presses walk
*  through all of them. */
void wm_cycle(void)
{
	int i;

	for(i = 0; i < nz; i++)
		if(!win[zord[i]].minimized)
		{
			wm_raise(zord[i]);
			return;
		}
}

void wm_front_all(void)
{
	int i;

	wm_damage(wm_focused());

	for(i = 0; i < nz; i++)
		if(win[zord[i]].minimized)
		{
			win[zord[i]].minimized = 0;
			clients_shown(zord[i], 1);
			wm_damage(zord[i]);
		}
	desk_focus = 0;
	dock_damage();
}

int wm_hit(int x, int y)
{
	int i;
	int a;

	for(i = nz - 1; i >= 0; i--)
	{
		a = zord[i];
		if(!win[a].minimized && rect_has(&win[a].r, x, y))
			return a;
	}
	return -1;
}


/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

int wm_press(int x, int y, int clicks)
{
	const app_desc *d;
	gfx_rect body;
	int a = wm_hit(x, y);
	int l;

	if(a < 0)
		return 0;

	d = app_get(a);
	if(wm_focused() != a)
		wm_raise(a);

	if(y < win[a].r.y + bar_h(a))
	{
		l = light_at(a, x, y);
		if(l >= 0)
		{
			btn_app = a;
			btn_which = l;
			btn_inside = 1;
			wm_damage_bar(a);
			return 1;
		}
		if(d->bar_press && d->bar_press(x - win[a].r.x, y - win[a].r.y))
		{
			body_app = a;           /* the release goes to the app */
			return 1;
		}
		if(clicks == 2 && (d->flags & APPF_ZOOM))
		{
			wm_zoom(a);
			return 1;
		}
		drag_app = a;
		drag_dx = x - win[a].r.x;
		drag_dy = y - win[a].r.y;
		return 1;
	}

	wm_body(a, &body);
	body_app = a;
	if(IS_CLIENT(a))
		clients_mouse(a, TOS_EV_MOUSE_DOWN, x - body.x, y - body.y, 1);
	else if(d->press)
		d->press(x - body.x, y - body.y, clicks);
	return 1;
}

static void set_hover(int a)
{
	if(a == hover_app)
		return;
	wm_damage_bar(hover_app);
	hover_app = a;
	wm_damage_bar(hover_app);
}

void wm_motion(int x, int y, int buttons)
{
	gfx_rect body;
	int a;
	int nx;
	int ny;
	int inside;

	if(drag_app >= 0 && (buttons & 1))
	{
		a = drag_app;
		nx = clampi(x - drag_dx, 80 - win[a].r.w, scr_w - 80);
		ny = clampi(y - drag_dy, MENUBAR_H, scr_h - bar_h(a));
		if(nx != win[a].r.x || ny != win[a].r.y)
		{
			wm_damage(a);
			win[a].r.x = nx;
			win[a].r.y = ny;
			win[a].zoomed = 0;
			wm_damage(a);
		}
		return;
	}

	if(btn_app >= 0 && (buttons & 1))
	{
		inside = light_at(btn_app, x, y) == btn_which;
		if(inside != btn_inside)
		{
			btn_inside = inside;
			wm_damage_bar(btn_app);
		}
	}

	if(body_app >= 0 && (buttons & 1) && IS_CLIENT(body_app))
	{
		wm_body(body_app, &body);
		clients_mouse(body_app, TOS_EV_MOUSE_MOVE, x - body.x, y - body.y,
		              buttons);
	}
	else if(body_app >= 0 && (buttons & 1) && app_get(body_app)->drag)
	{
		wm_body(body_app, &body);
		app_get(body_app)->drag(x - body.x, y - body.y);
	}

	/* The glyphs in the traffic lights show while the pointer is over the
	*  group, in the window that is really under the pointer. */
	a = wm_hit(x, y);
	if(a >= 0 && !menu_is_open() && light_at(a, x, y) < 0 &&
	   (x < light_cx(a, 0) - 8 || x > light_cx(a, 2) + 8 ||
	    y < light_cy(a) - 8 || y > light_cy(a) + 8))
		a = -1;
	set_hover(a);
}

void wm_release(int x, int y)
{
	gfx_rect body;
	int a;
	int which;

	drag_app = -1;

	if(btn_app >= 0)
	{
		a = btn_app;
		which = btn_which;
		btn_app = -1;
		btn_which = -1;
		wm_damage_bar(a);
		if(light_at(a, x, y) == which)
		{
			if(which == 0)
				wm_ask_close(a);
			else if(which == 1)
				wm_minimize(a);
			else
				wm_zoom(a);
		}
	}

	if(body_app >= 0)
	{
		a = body_app;
		body_app = -1;
		if(win[a].open && IS_CLIENT(a))
		{
			wm_body(a, &body);
			clients_mouse(a, TOS_EV_MOUSE_UP, x - body.x, y - body.y, 0);
		}
		else if(win[a].open && app_get(a)->release)
		{
			wm_body(a, &body);
			app_get(a)->release(x - body.x, y - body.y);
		}
	}
}

int wm_key(int key)
{
	int a = wm_focused();

	if(IS_CLIENT(a))
		return clients_key(a, key);
	if(a >= 0 && app_get(a)->key)
		return app_get(a)->key(key);
	return 0;
}

void wm_tick(int now_ms)
{
	int i;
	int a;

	for(i = 0; i < nz; i++)
	{
		a = zord[i];
		if(!win[a].minimized && app_get(a)->tick)
			app_get(a)->tick(now_ms);
	}
}


/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static void paint_light(gfx_surface *c, int a, int i, int coloured,
                        int glyphs, int enabled)
{
	static const gfx_color fill[3] = { COL_CLOSE, COL_MIN, COL_ZOOM };
	static const gfx_color rim[3] = { COL_CLOSE_RIM, COL_MIN_RIM,
	                                  COL_ZOOM_RIM };
	static const gfx_color mark[3] = { 0x4D0000, 0x985700, 0x006500 };
	static const gfx_alphamap *const glyph[3] = { &mask_close,
	                                              &mask_minimize,
	                                              &mask_zoom };
	int x = light_cx(a, i) - LIGHT_D / 2;
	int y = light_cy(a) - LIGHT_D / 2;

	if(coloured && enabled)
	{
		gfx_fill_rrect(c, x, y, LIGHT_D, LIGHT_D, LIGHT_D / 2, fill[i], 255);
		gfx_stroke_rrect(c, x, y, LIGHT_D, LIGHT_D, LIGHT_D / 2, rim[i], 160);
		if(btn_app == a && btn_which == i && btn_inside)
			gfx_fill_rrect(c, x, y, LIGHT_D, LIGHT_D, LIGHT_D / 2,
			               COL_BLACK, 60);
		if(glyphs)
			gfx_draw_mask(c, x + 2, y + 2, glyph[i], mark[i], 230);
	}
	else
	{
		gfx_fill_rrect(c, x, y, LIGHT_D, LIGHT_D, LIGHT_D / 2,
		               (app_get(a)->flags & APPF_DARK) ? 0x4A4A4C :
		               COL_LIGHT_OFF, 255);
		gfx_stroke_rrect(c, x, y, LIGHT_D, LIGHT_D, LIGHT_D / 2,
		                 (app_get(a)->flags & APPF_DARK) ? 0x3A3A3C :
		                 COL_LIGHT_OFF_RIM, 160);
	}
}

/* The frame's own rounded shape, filled, but only inside (x, y, w, h): an
*  app's way of colouring a strip along an edge without squaring off the
*  corner it touches. */
void wm_fill_frame(gfx_surface *c, int a, int x, int y, int w, int h,
                   gfx_color colour, int alpha)
{
	gfx_rect saved;

	gfx_clip_get(c, &saved);
	gfx_clip_intersect(c, x, y, w, h);
	gfx_fill_rrect(c, win[a].r.x, win[a].r.y, win[a].r.w, win[a].r.h,
	               WIN_RADIUS, colour, alpha);
	gfx_clip_set(c, saved.x, saved.y, saved.w, saved.h);
}

static void paint_window(gfx_surface *c, int a, int active)
{
	const app_desc *d = app_get(a);
	const gfx_rect *r = &win[a].r;
	gfx_rect body;
	gfx_rect bar;
	gfx_rect saved;
	int dark = (d->flags & APPF_DARK) != 0;
	int hovered = (hover_app == a);
	int i;
	int tw;

	if(!clip_hits(c, r->x - SHADOW_L, r->y - SHADOW_T,
	              r->w + SHADOW_L + SHADOW_R, r->h + SHADOW_T + SHADOW_B))
		return;

	if(active)
		gfx_shadow(c, r->x, r->y, r->w, r->h, WIN_RADIUS, SHADOW_BLUR,
		           SHADOW_DY, SHADOW_A_ON);
	else
		gfx_shadow(c, r->x, r->y, r->w, r->h, WIN_RADIUS,
		           SHADOW_BLUR * 2 / 3, SHADOW_DY / 2, SHADOW_A_OFF);

	if(!clip_hits(c, r->x, r->y, r->w, r->h))
		return;

	gfx_fill_rrect(c, r->x, r->y, r->w, r->h, WIN_RADIUS,
	               dark ? COL_DARK_BG : COL_WIN_BG, 255);

	/* The title bar: the frame's shape again, clipped to the bar, so its
	*  top corners are the window's and its bottom edge is straight. */
	bar_rect(a, &bar);
	if(clip_hits(c, bar.x, bar.y, bar.w, bar.h))
	{
		wm_fill_frame(c, a, bar.x, bar.y, bar.w, bar.h,
		              dark ? COL_DARK_TITLE :
		              (active ? COL_TITLE_ON : COL_TITLE_OFF), 255);
		gfx_fill_rect_a(c, bar.x, bar.y + bar.h - 1, bar.w, 1,
		                dark ? 0x101010 : COL_BLACK, dark ? 255 : 26);

		for(i = 0; i < 3; i++)
			paint_light(c, a, i, active || hovered, hovered,
			            i < 2 || (d->flags & APPF_ZOOM));

		if(d->paint_bar)
		{
			gfx_clip_get(c, &saved);
			gfx_clip_intersect(c, bar.x, bar.y, bar.w, bar.h);
			d->paint_bar(c, &bar, active);
			gfx_clip_set(c, saved.x, saved.y, saved.w, saved.h);
		}
		else if(!(d->flags & APPF_NO_TITLE))
		{
			tw = gfx_font_width(gfx_font_get(GFX_FONT_UI_BOLD), app_title(a));
			gfx_font_text_fit(c, gfx_font_get(GFX_FONT_UI_BOLD),
			                  bar.x + clampi((bar.w - tw) / 2,
			                                 LIGHT_X0 + 3 * LIGHT_PITCH + 8,
			                                 bar.w),
			                  bar.y + bar.h / 2 + 5, app_title(a),
			                  bar.w - (LIGHT_X0 + 3 * LIGHT_PITCH + 16),
			                  dark ? (active ? COL_DARK_TXT_ON : COL_DARK_TXT_OFF)
			                       : (active ? COL_TITLE_TXT_ON : COL_TITLE_TXT_OFF));
		}
	}

	wm_body(a, &body);
	if((d->paint || IS_CLIENT(a)) &&
	   clip_hits(c, body.x, body.y, body.w, body.h))
	{
		gfx_clip_get(c, &saved);
		gfx_clip_intersect(c, body.x, body.y, body.w, body.h);
		if(IS_CLIENT(a))
			clients_paint(a, c, &body, active);
		else
			d->paint(c, &body, active);
		gfx_clip_set(c, saved.x, saved.y, saved.w, saved.h);
	}

	gfx_stroke_rrect(c, r->x, r->y, r->w, r->h, WIN_RADIUS, COL_BLACK,
	                 dark ? 120 : (active ? 52 : 36));
}

void wm_paint(gfx_surface *c)
{
	gfx_rect saved;
	int focus = wm_focused();
	int i;

	/* Nothing of a window is ever drawn over the menu bar, not even its
	*  shadow: the bar's tint is baked into the wallpaper and must only ever
	*  be wallpaper. */
	gfx_clip_get(c, &saved);
	gfx_clip_intersect(c, 0, MENUBAR_H, scr_w, scr_h - MENUBAR_H);
	for(i = 0; i < nz; i++)
		if(!win[zord[i]].minimized)
			paint_window(c, zord[i], zord[i] == focus);
	gfx_clip_set(c, saved.x, saved.y, saved.w, saved.h);
}
