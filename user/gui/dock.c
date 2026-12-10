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
*  app's window: none, the app is started; minimised, it comes back;
*  behind another, it comes to the front (apps_open(), and wm_open() for
*  the Terminal). While an app is starting its icon is dimmed and a click
*  on it does nothing.
*
*  WHAT IS IN IT since v0.9: the apps /ETC/DESKTOP.CFG lists, in its
*  order, as apps.c read them, and the Terminal. An icon is the app's
*  picture from /SHARE/IMAGES, or -- when that is missing -- a tile with the
*  first letter of its name, so a dock with no pictures at all still says
*  what each place is.
*/
#include "ui.h"

#define TIP_H           24
#define TIP_GAP         10      /* between the tooltip and the dock        */
#define DOCK_SLOTS      (12 + 1)  /* DESKTOP.CFG's apps, and the Terminal  */
#define TERM_ENTRY      (-1)

static int      dock_apps[DOCK_SLOTS];   /* apps.c's index, or TERM_ENTRY  */
static int      dock_n;
static gfx_image *term_icon;

static gfx_rect dock;
static int      icon_x[DOCK_SLOTS];
static int      sep_x;
static int      hover = -1;
static int      pressed = -1;
static gfx_rect tip;            /* where the tooltip is, w == 0 for none  */

static const gfx_image *icon_of(int i)
{
	if(dock_apps[i] == TERM_ENTRY)
		return term_icon;
	return apps_icon(dock_apps[i]);
}

static const char *name_of(int i)
{
	if(dock_apps[i] == TERM_ENTRY)
		return S(STR_DESKTOP_TERMINAL);
	return apps_name(dock_apps[i]);
}

static int running(int i)
{
	if(dock_apps[i] == TERM_ENTRY)
		return wm_is_open(APP_TERM);
	return apps_running(dock_apps[i]);
}

void dock_layout(void)
{
	int x = DOCK_PAD_X;
	int i;

	dock_n = 0;
	for(i = 0; i < apps_dock_count() && dock_n < DOCK_SLOTS - 1; i++)
		dock_apps[dock_n++] = apps_dock_at(i);
	dock_apps[dock_n++] = TERM_ENTRY;
	if(term_icon == 0)
		term_icon = tk_image("TERMINAL.BMP");
	if(term_icon != 0 &&
	   (term_icon->w != DOCK_ICON || term_icon->h != DOCK_ICON))
	{
		gfx_image_free(term_icon);
		term_icon = 0;
	}

	for(i = 0; i < dock_n; i++)
	{
		if(i == dock_n - 1)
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

	for(i = 0; i < dock_n; i++)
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
	for(i = 0; i < dock_n; i++)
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

	if(dock_apps[i] == TERM_ENTRY)
		gui_action(ACT_TERM, 0);
	else
		apps_open(dock_apps[i], 0);
	gui_check_focus();
	dock_damage();
}

/* The letter tile: a rounded square in a colour of its own -- picked from
*  the name, so it stays the same from one start to the next -- with the
*  name's first letter in white. */
static void paint_letter(gfx_surface *c, int x, int y, int i, int darken)
{
	static const gfx_color tint[6] =
	{
		0x3478F6, 0xF29A38, 0x4CB85C, 0xA35BD6, 0xE5484D, 0x5C6670
	};
	const char *name = name_of(i);
	const gfx_font *f = gfx_font_get(GFX_FONT_LARGE);
	char letter[8];
	const char *p = name;
	unsigned h = 0;
	int n;

	for(p = name; *p; p++)
		h = h * 31u + (unsigned char)*p;
	gfx_fill_rrect(c, x + 2, y + 2, DOCK_ICON - 4, DOCK_ICON - 4, 13,
	               tint[h % 6], 255);
	gfx_stroke_rrect(c, x + 2, y + 2, DOCK_ICON - 4, DOCK_ICON - 4, 13,
	                 COL_BLACK, 40);

	/* The first character, which is one to four bytes of UTF-8. */
	p = name;
	gfx_utf8_next(&p);
	n = (int)(p - name);
	if(n <= 0 || n >= (int)sizeof letter)
		n = 0;
	memcpy(letter, name, (size_t)n);
	letter[n] = '\0';
	text_centre(c, f, x + DOCK_ICON / 2, y + (DOCK_ICON + f->cap_height) / 2,
	            letter, COL_WHITE);
	if(darken)
		gfx_fill_rrect(c, x + 2, y + 2, DOCK_ICON - 4, DOCK_ICON - 4, 13,
		               COL_BLACK, darken);
}

void dock_paint(gfx_surface *c)
{
	int i;
	int dim;
	int starting;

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

	for(i = 0; i < dock_n; i++)
	{
		if(!clip_hits(c, icon_x[i], dock.y, DOCK_ICON, dock.h))
			continue;

		dim = (i == pressed && hover == i) ? 90 : 0;
		starting = dock_apps[i] != TERM_ENTRY &&
		           apps_starting(dock_apps[i]);
		if(icon_of(i))
			gfx_draw_image(c, icon_x[i], dock.y + DOCK_PAD_TOP, icon_of(i),
			               starting ? 140 : 255, dim);
		else
			paint_letter(c, icon_x[i], dock.y + DOCK_PAD_TOP, i,
			             starting ? 90 : dim);

		if(running(i))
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
