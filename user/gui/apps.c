/* TomatOS - gui: the apps, as the window manager sees them
*  Desc: One descriptor per app -- name, icon, size, and the functions its
*        file provides. The apps themselves are app_*.c; the windows of
*        other programs have descriptors of their own in clients.c.
*/
#include "ui.h"

/* app_files.c */
extern void files_open(void);
extern void files_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void files_paint_bar(gfx_surface *c, const gfx_rect *bar, int active);
extern void files_press(int x, int y, int clicks);
extern void files_drag(int x, int y);
extern void files_release(int x, int y);
extern int  files_bar_press(int x, int y);
extern int  files_key(int key);

/* app_calc.c */
extern void calc_open(void);
extern void calc_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void calc_press(int x, int y, int clicks);
extern void calc_drag(int x, int y);
extern void calc_release(int x, int y);
extern int  calc_key(int key);

/* app_clock.c */
extern void clock_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void clock_tick(int now_ms);

/* app_activity.c */
extern void activity_open(void);
extern void activity_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void activity_tick(int now_ms);

/* app_help.c */
extern void help_open(void);
extern void help_paint(gfx_surface *c, const gfx_rect *body, int active);

/* app_about.c */
extern void about_open(void);
extern void about_paint(gfx_surface *c, const gfx_rect *body, int active);

/* app_term.c */
extern void term_open(void);
extern void term_paint(gfx_surface *c, const gfx_rect *body, int active);
extern void term_press(int x, int y, int clicks);
extern void term_drag(int x, int y);
extern void term_release(int x, int y);
extern int  term_key(int key);

static const app_desc app_table[APP_COUNT] =
{
	/* APP_FILES */
	{ STR_APP_FILES, STR_APP_FILES, &img_dock_files, 760, 430, 52,
	  APPF_ZOOM,
	  files_open, files_paint, files_paint_bar, files_press, files_drag,
	  files_release, files_bar_press, files_key, 0 },

	/* APP_CALC */
	{ STR_APP_CALC, STR_APP_CALC, &img_dock_calc, 276, 426, TITLE_H,
	  APPF_DARK | APPF_NO_TITLE,
	  calc_open, calc_paint, 0, calc_press, calc_drag, calc_release, 0,
	  calc_key, 0 },

	/* APP_CLOCK */
	{ STR_APP_CLOCK, STR_APP_CLOCK, &img_dock_clock, 400, 190, TITLE_H, 0,
	  0, clock_paint, 0, 0, 0, 0, 0, 0, clock_tick },

	/* APP_ACTIVITY */
	{ STR_APP_ACTIVITY, STR_APP_ACTIVITY, &img_dock_activity, 470, 270,
	  TITLE_H, 0,
	  activity_open, activity_paint, 0, 0, 0, 0, 0, 0, activity_tick },

	/* APP_HELP */
	{ STR_APP_HELP, STR_WELCOME, &img_dock_help, 500, 560, TITLE_H, 0,
	  help_open, help_paint, 0, 0, 0, 0, 0, 0, 0 },

	/* APP_ABOUT: the desktop's own window, so it has the desktop's name
	*  in the menu bar and no icon in the dock. */
	{ STR_DESKTOP, STR_APP_ABOUT, 0, 340, 326, TITLE_H, 0,
	  about_open, about_paint, 0, 0, 0, 0, 0, 0, 0 },

	/* APP_TERM: 80 columns of 8 pixels, the padding and the scroll bar
	*  across (see app_term.c), 25 rows of 16 down. Zoom makes it taller,
	*  which is more rows; it stays 80 columns wide, the width the shell
	*  writes for. The icon is the console's, which always was a shell. */
	{ STR_APP_TERM, STR_APP_TERM, &img_dock_console, 666, 412, TITLE_H,
	  APPF_DARK | APPF_ZOOM,
	  term_open, term_paint, 0, term_press, term_drag, term_release, 0,
	  term_key, 0 },
};

const app_desc *app_get(int app)
{
	if(IS_CLIENT(app))
		return clients_desc(app);
	if(app < 0 || app >= APP_COUNT)
		app = APP_ABOUT;
	return &app_table[app];
}

const char *app_title(int app)
{
	if(IS_CLIENT(app))
		return clients_title(app);
	return S(app_get(app)->title);
}

/* A client has no name but its title: the kernel says which program owns
*  the window (a pid) but not what it is called, and the title is what the
*  program chose to be known by. */
const char *app_name(int app)
{
	if(IS_CLIENT(app))
		return clients_title(app);
	return S(app_get(app)->name);
}
