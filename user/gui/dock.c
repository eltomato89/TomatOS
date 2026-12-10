/* TomatOS - gui: the dock
*  Desc: A translucent shelf at the bottom of the screen with one icon per
*        app, a dot under every app that has a window, the app's name over
*        the icon the pointer is on, and the Terminal at the far end,
*        past a separator: the shell, set apart from the apps.
*
*  That last icon used to leave the desktop for the console. The Terminal
*  is the same shell without leaving, so it took the icon over -- the
*  picture always was a prompt -- and the full-screen console is now
*  Escape or the tomato menu.
*
*  It is drawn after the windows, so a window dragged down slides behind it
*  and shows through, and it does not move or magnify -- the macOS default,
*  and the one that keeps every frame in which the pointer crosses the dock
*  as small as the pointer.
*
*  A click acts on RELEASE over the icon it was pressed on, with the icon
*  darkened while the button is down, so that pressing on the wrong icon can
*  still be undone by moving off it. What the click does depends on the
*  app's window: none, it opens; minimised, it comes back; behind another,
*  it comes to the front. That is wm_open(), which does all three.
*/
#include "ui.h"

#define TIP_H           24
#define TIP_GAP         10      /* between the tooltip and the dock        */

static const int dock_apps[] =
{
	APP_FILES, APP_CALC, APP_CLOCK, APP_ACTIVITY, APP_HELP,
	APP_TERM                    /* the last, past the separator         */
};
#define DOCK_N  ((int)(sizeof dock_apps / sizeof dock_apps[0]))

static gfx_rect dock;
static int      icon_x[DOCK_N];
static int      sep_x;
static int      hover = -1;
static int      pressed = -1;
static gfx_rect tip;            /* where the tooltip is, w == 0 for none  */

static const gfx_image *icon_of(int i)
{
	return app_get(dock_apps[i])->icon;
}

static const char *name_of(int i)
{
	return S(app_get(dock_apps[i])->name);
}

void dock_layout(void)
{
	int x = DOCK_PAD_X;
	int i;

	for(i = 0; i < DOCK_N; i++)
	{
		if(i == DOCK_N - 1)
		{
			/* The separator takes the place of one gap. */
			sep_x = x - (DOCK_PITCH - DOCK_ICON) + DOCK_SEP_W / 2;
			x += DOCK_SEP_W - (DOCK_PITCH - DOCK_ICON);
		}
		icon_x[i] = x;
		x += DOCK_PITCH;
	}

	dock.w = x - (DOCK_PITCH - DOCK_ICON) + DOCK_PAD_X;
	dock.h = DOCK_H;
	dock.x = (scr_w - dock.w) / 2;
	dock.y = scr_h - DOCK_BOTTOM - DOCK_H;

	for(i = 0; i < DOCK_N; i++)
		icon_x[i] += dock.x;
	sep_x += dock.x;
}

int dock_top(void)
{
	return dock.y;
}

void dock_damage(void)
{
	damage(dock.x - 2, dock.y - 2, dock.w + 4, dock.h + 4);
}

static void damage_icon(int i)
{
	if(i >= 0)
		damage(icon_x[i], dock.y, DOCK_ICON, dock.h);
}

static int icon_at(int x, int y)
{
	int i;

	if(!rect_has(&dock, x, y))
		return -1;
	for(i = 0; i < DOCK_N; i++)
		if(x >= icon_x[i] - 3 && x < icon_x[i] + DOCK_ICON + 3)
			return i;
	return -1;
}

static void set_tip(int i)
{
	int w;

	if(tip.w > 0)
		damage(tip.x - 8, tip.y - 6, tip.w + 16, tip.h + 14);
	tip.w = 0;
	if(i < 0)
		return;

	w = gfx_font_width(gfx_font_get(GFX_FONT_UI), name_of(i)) + 20;
	tip.x = clampi(icon_x[i] + DOCK_ICON / 2 - w / 2, 4, scr_w - w - 4);
	tip.y = dock.y - TIP_GAP - TIP_H;
	tip.w = w;
	tip.h = TIP_H;
	damage(tip.x - 8, tip.y - 6, tip.w + 16, tip.h + 14);
}

void dock_motion(int x, int y)
{
	int i = icon_at(x, y);

	if(i == hover)
		return;
	hover = i;
	set_tip((ptr_buttons & 1) && pressed < 0 ? -1 : i);
}

int dock_press(int x, int y)
{
	int i;

	if(!rect_has(&dock, x, y))
		return 0;

	i = icon_at(x, y);
	pressed = i;
	damage_icon(i);
	return 1;
}

void dock_release(int x, int y)
{
	int i;
	int was = pressed;

	if(was < 0)
		return;
	pressed = -1;
	damage_icon(was);

	i = icon_at(x, y);
	if(i != was)
		return;

	gui_action(ACT_OPEN, dock_apps[i]);
	dock_damage();
}

void dock_paint(gfx_surface *c)
{
	int i;
	int a;

	if(!clip_hits(c, dock.x, dock.y, dock.w, dock.h))
		return;

	/* A frosted shelf without the frost: white at about 40 %, a brighter
	*  rim, and a faint dark line outside it so that it still has an edge
	*  over a pale wallpaper or a white window. */
	gfx_fill_rrect(c, dock.x, dock.y, dock.w, dock.h, DOCK_RADIUS,
	               COL_WHITE, 100);
	gfx_stroke_rrect(c, dock.x - 1, dock.y - 1, dock.w + 2, dock.h + 2,
	                 DOCK_RADIUS + 1, COL_BLACK, 26);
	gfx_stroke_rrect(c, dock.x, dock.y, dock.w, dock.h, DOCK_RADIUS,
	                 COL_WHITE, 120);

	gfx_fill_rect_a(c, sep_x, dock.y + 10, 1, dock.h - 20, COL_BLACK, 45);

	for(i = 0; i < DOCK_N; i++)
	{
		if(!clip_hits(c, icon_x[i], dock.y, DOCK_ICON, dock.h))
			continue;

		gfx_draw_image(c, icon_x[i], dock.y + DOCK_PAD_TOP, icon_of(i),
		               255, (i == pressed && hover == i) ? 90 : 0);

		a = dock_apps[i];
		if(a >= 0 && wm_is_open(a))
			gfx_fill_rrect(c, icon_x[i] + DOCK_ICON / 2 - 2,
			               dock.y + DOCK_PAD_TOP + DOCK_ICON + 3, 4, 4, 2,
			               COL_TEXT, 200);
	}
}

void dock_paint_tip(gfx_surface *c)
{
	if(tip.w <= 0 || hover < 0)
		return;
	if(!clip_hits(c, tip.x - 8, tip.y - 6, tip.w + 16, tip.h + 14))
		return;

	gfx_shadow(c, tip.x, tip.y, tip.w, tip.h, 6, 8, 3, 45);
	gfx_fill_rrect(c, tip.x, tip.y, tip.w, tip.h, 6, COL_MENU_BG, 255);
	gfx_stroke_rrect(c, tip.x, tip.y, tip.w, tip.h, 6, COL_BLACK, 30);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), tip.x + 10, tip.y + 16, name_of(hover),
	              COL_TEXT);
}
