/* TomatOS - gui: the menu bar and its menus
*  Desc: The tomato menu, the frontmost app's name and its four menus on the
*        left; the keyboard layout, the network and the clock on the right;
*        and the dropdown that opens under any of them.
*
*  The bar's background is not painted here: it is baked into the wallpaper
*  cache (desk.c). This file paints what is on it.
*
*  HOW A MENU IS USED, which is two ways at once, as on every desktop since
*  the Lisa: press on a title and the menu opens; then either release, move
*  and click an item, or keep the button down, drag onto an item and let go.
*  Both come out of one rule -- an item is chosen when the button goes UP
*  over it -- plus one more: while a menu is open, moving across the other
*  titles opens theirs, so a menu bar is browsed by sweeping along it.
*
*  The items are built when a menu opens rather than kept: the Window menu
*  lists the windows that exist now, the app menu names the app in front
*  and offers to quit it -- since v0.9 the apps are programs, and their
*  own menus are gone with the desktop's knowledge of them --
*  and "Close Window" is greyed out when there is nothing to close. A
*  disabled item is shown, not hidden -- the Edit menu is all disabled,
*  because there is no clipboard, and an honest grey says so where a
*  missing menu would only make the bar look wrong.
*/
#include "ui.h"

#define BAR_PAD          9     /* either side of a title's text           */
#define BAR_GAP          0
#define MENU_MIN_W     180
#define MENU_TEXT_X     22     /* room for the check mark                 */
#define MENU_RIGHT_PAD  26
#define MENU_SHADOW     16     /* how far its shadow reaches              */

#define MI_SEP       0x01
#define MI_DISABLED  0x02
#define MI_CHECK     0x04
#define MI_INFO      0x08      /* readable but not choosable              */
#define MI_HEADER    0x10      /* bold, not choosable                     */

#define MENU_ITEMS_MAX  20
#define MENU_LABEL_MAX  56

typedef struct
{
	const char *label;
	int         action;
	int         arg;
	int         flags;
} menu_item;

/* The bar: where each title is. */
static int bar_x[MENU_TITLES];
static int bar_w[MENU_TITLES];

/* The open menu. */
static int       open_menu = MENU_NONE;
static int       hover = -1;
static menu_item items[MENU_ITEMS_MAX];
static int       n_items;
static char      labels[MENU_ITEMS_MAX][MENU_LABEL_MAX];
static gfx_rect  panel;


/* ------------------------------------------------------------------ */
/* The bar                                                             */
/* ------------------------------------------------------------------ */

static int app_in_front(void)
{
	return wm_focused();
}

static const char *front_name(void)
{
	int a = app_in_front();

	return (a >= 0) ? app_name(a) : S(STR_DESKTOP_DESKTOP);
}

static const char *title_text(int t)
{
	switch(t)
	{
		case MENU_FILE:   return S(STR_DESKTOP_M_FILE);
		case MENU_EDIT:   return S(STR_DESKTOP_M_EDIT);
		case MENU_WINDOW: return S(STR_DESKTOP_M_WINDOW);
		case MENU_HELP:   return S(STR_DESKTOP_M_HELP);
		case MENU_INPUT:  return "DE";
		case MENU_CLOCK:  return desk_clock_text();
		default:          return "";
	}
}

/* Every width here is measured from the text it will hold, so a longer
*  word in another language moves everything after it instead of
*  overlapping it. */
void menu_layout(void)
{
	int x;
	int t;

	x = 6;
	bar_x[MENU_TOMATO] = x;
	bar_w[MENU_TOMATO] = 16 + 2 * 11;
	x += bar_w[MENU_TOMATO] + BAR_GAP;

	bar_x[MENU_APP] = x;
	bar_w[MENU_APP] = gfx_font_width(gfx_font_get(GFX_FONT_UI_BOLD), front_name()) + 2 * BAR_PAD;
	x += bar_w[MENU_APP] + BAR_GAP;

	for(t = MENU_FILE; t <= MENU_HELP; t++)
	{
		bar_x[t] = x;
		bar_w[t] = gfx_font_width(gfx_font_get(GFX_FONT_UI), title_text(t)) + 2 * BAR_PAD;
		x += bar_w[t] + BAR_GAP;
	}

	x = scr_w - 6;
	bar_w[MENU_CLOCK] = gfx_font_width(gfx_font_get(GFX_FONT_UI), desk_clock_text()) +
	                    2 * BAR_PAD;
	x -= bar_w[MENU_CLOCK];
	bar_x[MENU_CLOCK] = x;

	bar_w[MENU_NET] = 16 + 2 * BAR_PAD;
	x -= bar_w[MENU_NET] + 2;
	bar_x[MENU_NET] = x;

	bar_w[MENU_INPUT] = gfx_font_width(gfx_font_get(GFX_FONT_UI), "DE") + 2 * BAR_PAD;
	x -= bar_w[MENU_INPUT] + 2;
	bar_x[MENU_INPUT] = x;
}

int menu_hit_bar(int x, int y)
{
	int t;

	if(y < 0 || y >= MENUBAR_H)
		return MENU_NONE;
	for(t = 0; t < MENU_TITLES; t++)
		if(x >= bar_x[t] && x < bar_x[t] + bar_w[t])
			return t;
	return MENU_NONE;
}

void menu_paint_bar(gfx_surface *c)
{
	int t;
	int base = 17;
	gfx_color ink = COL_TEXT;

	if(!clip_hits(c, 0, 0, scr_w, MENUBAR_H))
		return;

	if(open_menu != MENU_NONE)
		gfx_fill_rrect(c, bar_x[open_menu], 2, bar_w[open_menu],
		               MENUBAR_H - 4, 5, COL_BLACK, 32);

	gfx_draw_mask(c, bar_x[MENU_TOMATO] + 11, 4, &mask_tomato, ink, 255);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI_BOLD), bar_x[MENU_APP] + BAR_PAD, base,
	              front_name(), ink);
	for(t = MENU_FILE; t <= MENU_HELP; t++)
		gfx_font_text(c, gfx_font_get(GFX_FONT_UI), bar_x[t] + BAR_PAD, base,
		              title_text(t), ink);

	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), bar_x[MENU_INPUT] + BAR_PAD, base, "DE", ink);
	gfx_draw_mask(c, bar_x[MENU_NET] + BAR_PAD, 4,
	              desk_net_state() == NET_UP ? &mask_net_up : &mask_net_down,
	              ink, desk_net_state() == NET_NO_CARD ? 110 : 255);
	gfx_font_text(c, gfx_font_get(GFX_FONT_UI), bar_x[MENU_CLOCK] + BAR_PAD, base,
	              desk_clock_text(), ink);
}


/* ------------------------------------------------------------------ */
/* Building a menu                                                     */
/* ------------------------------------------------------------------ */

static void add(const char *label, int action, int arg, int flags)
{
	if(n_items >= MENU_ITEMS_MAX)
		return;

	/* Every label is copied, so that one built with snprintf and one
	*  straight out of the string table are kept the same way. */
	strlcpy(labels[n_items], label ? label : "", MENU_LABEL_MAX);
	items[n_items].label = labels[n_items];
	items[n_items].action = action;
	items[n_items].arg = arg;
	items[n_items].flags = flags;
	n_items++;
}

static void add_fmt(int str, const char *value, int action, int flags)
{
	char buf[MENU_LABEL_MAX];

	snprintf(buf, sizeof buf, S(str), value);
	add(buf, action, 0, flags);
}

static void sep(void)
{
	add("", ACT_NONE, 0, MI_SEP);
}

static void build_net(void)
{
	const tos_sysinfo *si = desk_sysinfo();
	char ip[20];

	add(S(STR_DESKTOP_NET), ACT_NONE, 0, MI_HEADER);
	if(desk_net_state() == NET_NO_CARD)
	{
		add(S(STR_DESKTOP_NET_NO_CARD), ACT_NONE, 0, MI_INFO);
		return;
	}

	add_fmt(STR_DESKTOP_NET_CARD, si->net_card, ACT_NONE, MI_INFO);
	if(desk_net_state() != NET_UP)
	{
		add(S(STR_DESKTOP_NET_NO_ADDRESS), ACT_NONE, 0, MI_INFO);
		add(S(STR_DESKTOP_NET_DOWN), ACT_NONE, 0, MI_INFO);
		return;
	}

	fmt_ip(ip, sizeof ip, si->net_ip);
	add_fmt(STR_DESKTOP_NET_ADDRESS, ip, ACT_NONE, MI_INFO);
	if(si->net_gateway)
	{
		fmt_ip(ip, sizeof ip, si->net_gateway);
		add_fmt(STR_DESKTOP_NET_ROUTER, ip, ACT_NONE, MI_INFO);
	}
	if(si->net_dns)
	{
		fmt_ip(ip, sizeof ip, si->net_dns);
		add_fmt(STR_DESKTOP_NET_DNS, ip, ACT_NONE, MI_INFO);
	}
	sep();
	add(S((si->net_flags & TOS_NET_DHCP) ? STR_DESKTOP_NET_DHCP : STR_DESKTOP_NET_MANUAL),
	    ACT_NONE, 0, MI_INFO);
}

static void build(int t)
{
	int f = wm_focused();
	int none = (f < 0) ? MI_DISABLED : 0;
	int i;
	int a;

	n_items = 0;
	switch(t)
	{
		case MENU_TOMATO:
			add(S(STR_DESKTOP_MI_ABOUT_TOMATOS), ACT_ABOUT, 0, 0);
			sep();
			add(S(STR_DESKTOP_MI_TERM), ACT_TERM, 0, 0);
			add(S(STR_DESKTOP_MI_CONSOLE_VIEW), ACT_CONSOLE_VIEW, 0, 0);
			add(S(STR_DESKTOP_MI_CONSOLE), ACT_CONSOLE, 0, 0);
			break;

		case MENU_APP:
			if(f < 0)
			{
				add(S(STR_DESKTOP_MI_ABOUT_TOMATOS), ACT_ABOUT, 0, 0);
				break;
			}
			/* An app is a program: the desktop knows nothing to say
			*  about it, only how to ask it to close (TOS_EV_CLOSE_REQ). */
			add_fmt(STR_DESKTOP_MI_QUIT_APP, front_name(), ACT_QUIT_APP, 0);
			break;

		case MENU_FILE:
			add(S(STR_DESKTOP_MI_NEW_DEMO), ACT_NEW_DEMO, 0, 0);
			add(S(STR_DESKTOP_MI_OPEN_DISK), ACT_OPEN_DISK, 0, 0);
			sep();
			add(S(STR_DESKTOP_MI_CLOSE), ACT_CLOSE, 0, none);
			break;

		case MENU_EDIT:
			add(S(STR_DESKTOP_MI_UNDO), ACT_NONE, 0, MI_DISABLED);
			add(S(STR_DESKTOP_MI_REDO), ACT_NONE, 0, MI_DISABLED);
			sep();
			add(S(STR_DESKTOP_MI_CUT), ACT_NONE, 0, MI_DISABLED);
			add(S(STR_DESKTOP_MI_COPY), ACT_NONE, 0, MI_DISABLED);
			add(S(STR_DESKTOP_MI_PASTE), ACT_NONE, 0, MI_DISABLED);
			add(S(STR_DESKTOP_MI_SELECT_ALL), ACT_NONE, 0, MI_DISABLED);
			break;

		case MENU_WINDOW:
			add(S(STR_DESKTOP_MI_MINIMIZE), ACT_MINIMIZE, 0, none);
			add(S(STR_DESKTOP_MI_ZOOM), ACT_ZOOM, 0,
			    (f < 0 || !(app_get(f)->flags & APPF_ZOOM)) ? MI_DISABLED : 0);
			sep();
			add(S(STR_DESKTOP_MI_FRONT), ACT_FRONT, 0, 0);
			if(wm_count() > 0)
				sep();
			for(i = 0; i < wm_count(); i++)
			{
				a = wm_at_z(i);
				add(app_title(a), ACT_RAISE, a,
				    (a == f) ? MI_CHECK : 0);
			}
			break;

		case MENU_HELP:
			add(S(STR_DESKTOP_MI_HELP), ACT_HELP, 0, 0);
			break;

		case MENU_INPUT:
			add(S(STR_DESKTOP_MI_KEYBOARD), ACT_NONE, 0, MI_HEADER);
			add(S(STR_DESKTOP_MI_GERMAN), ACT_NONE, 0, MI_INFO | MI_CHECK);
			break;

		case MENU_NET:
			build_net();
			break;
	}
}

static int item_h(int i)
{
	return (items[i].flags & MI_SEP) ? MENU_SEP_H : MENU_ITEM_H;
}

static int selectable(int i)
{
	return i >= 0 && i < n_items &&
	       !(items[i].flags & (MI_SEP | MI_DISABLED | MI_INFO | MI_HEADER));
}

static void panel_damage(void)
{
	damage(panel.x - MENU_SHADOW, panel.y - MENU_SHADOW,
	       panel.w + 2 * MENU_SHADOW, panel.h + 2 * MENU_SHADOW + 6);
}

static void open_title(int t)
{
	int i;
	int w;
	int h;
	int lw;

	if(open_menu != MENU_NONE)
		panel_damage();

	build(t);
	open_menu = t;
	hover = -1;

	w = MENU_MIN_W;
	h = 2 * MENU_PAD;
	for(i = 0; i < n_items; i++)
	{
		h += item_h(i);
		lw = gfx_font_width((items[i].flags & MI_HEADER) ? gfx_font_get(GFX_FONT_UI_BOLD) :
		                    gfx_font_get(GFX_FONT_UI), items[i].label);
		if(lw + MENU_TEXT_X + MENU_RIGHT_PAD > w)
			w = lw + MENU_TEXT_X + MENU_RIGHT_PAD;
	}

	panel.x = bar_x[t];
	panel.y = MENUBAR_H + 1;
	panel.w = w;
	panel.h = h;
	if(panel.x + panel.w > scr_w - 5)
		panel.x = scr_w - 5 - panel.w;
	if(panel.x < 5)
		panel.x = 5;

	panel_damage();
	damage(0, 0, scr_w, MENUBAR_H);
}

int menu_is_open(void)
{
	return open_menu != MENU_NONE;
}

void menu_close(void)
{
	if(open_menu == MENU_NONE)
		return;
	panel_damage();
	damage(0, 0, scr_w, MENUBAR_H);
	open_menu = MENU_NONE;
	hover = -1;
}

static int item_at(int x, int y)
{
	int i;
	int iy;

	if(!rect_has(&panel, x, y))
		return -1;

	iy = panel.y + MENU_PAD;
	for(i = 0; i < n_items; i++)
	{
		if(y >= iy && y < iy + item_h(i))
			return i;
		iy += item_h(i);
	}
	return -1;
}


/* ------------------------------------------------------------------ */
/* Input                                                               */
/* ------------------------------------------------------------------ */

int menu_press(int x, int y)
{
	int t = menu_hit_bar(x, y);

	if(open_menu != MENU_NONE)
	{
		if(rect_has(&panel, x, y))
			return 1;                   /* chosen on release */
		if(t == open_menu || t == MENU_NONE || t == MENU_CLOCK)
		{
			menu_close();
			if(t == MENU_CLOCK)
				gui_action(ACT_CLOCK, 0);
			return 1;
		}
		open_title(t);
		return 1;
	}

	if(t == MENU_CLOCK)
	{
		gui_action(ACT_CLOCK, 0);
		return 1;
	}
	if(t != MENU_NONE)
	{
		open_title(t);
		return 1;
	}
	return y < MENUBAR_H;
}

void menu_motion(int x, int y)
{
	int t;
	int i;

	if(open_menu == MENU_NONE)
		return;

	if(y < MENUBAR_H)
	{
		t = menu_hit_bar(x, y);
		if(t != MENU_NONE && t != open_menu && t != MENU_CLOCK)
		{
			open_title(t);
			return;
		}
	}

	i = item_at(x, y);
	if(!selectable(i))
		i = -1;
	if(i != hover)
	{
		hover = i;
		panel_damage();
	}
}

void menu_release(int x, int y)
{
	int i;

	if(open_menu == MENU_NONE)
		return;

	i = item_at(x, y);
	if(!selectable(i))
		return;

	menu_close();
	gui_action(items[i].action, items[i].arg);
}


/* ------------------------------------------------------------------ */
/* Painting the dropdown                                               */
/* ------------------------------------------------------------------ */

void menu_paint(gfx_surface *c)
{
	int i;
	int iy;
	int flags;
	gfx_color ink;
	int alpha;

	if(open_menu == MENU_NONE)
		return;
	if(!clip_hits(c, panel.x - MENU_SHADOW, panel.y - MENU_SHADOW,
	              panel.w + 2 * MENU_SHADOW, panel.h + 2 * MENU_SHADOW + 6))
		return;

	/* Opaque. A Mac's menus are translucent, but over a blur that turns
	*  whatever is behind into colour; without the blur, a few percent of
	*  translucency shows the desktop's icons through the menu as sharp
	*  ghosts, which reads as something left behind rather than as glass. */
	gfx_shadow(c, panel.x, panel.y, panel.w, panel.h, MENU_RADIUS, 14, 5, 70);
	gfx_fill_rrect(c, panel.x, panel.y, panel.w, panel.h, MENU_RADIUS,
	               COL_MENU_BG, 255);
	gfx_stroke_rrect(c, panel.x, panel.y, panel.w, panel.h, MENU_RADIUS,
	                 COL_BLACK, 38);

	iy = panel.y + MENU_PAD;
	for(i = 0; i < n_items; i++)
	{
		flags = items[i].flags;
		if(flags & MI_SEP)
		{
			gfx_fill_rect_a(c, panel.x + 10, iy + MENU_SEP_H / 2,
			                panel.w - 20, 1, COL_BLACK, 30);
			iy += MENU_SEP_H;
			continue;
		}

		ink = COL_TEXT;
		alpha = 255;
		if(i == hover)
		{
			gfx_fill_rrect(c, panel.x + 5, iy, panel.w - 10, MENU_ITEM_H,
			               4, COL_ACCENT, 255);
			ink = COL_WHITE;
		}
		else if(flags & MI_DISABLED)
		{
			alpha = 85;
		}
		else if(flags & MI_INFO)
		{
			ink = COL_TEXT2;
		}

		if(flags & MI_CHECK)
			gfx_draw_mask(c, panel.x + 8, iy + 6, &mask_check, ink, alpha);

		gfx_font_text_a(c, (flags & MI_HEADER) ? gfx_font_get(GFX_FONT_UI_BOLD) : gfx_font_get(GFX_FONT_UI),
		                panel.x + MENU_TEXT_X, iy + 15, items[i].label,
		                ink, alpha);
		iy += MENU_ITEM_H;
	}
}
