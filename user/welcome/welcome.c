/* TomatOS - welcome, the window the desktop opens with
*  Desc: How the desktop works, in a few short paragraphs. The window sizes
*        itself to its text, which is longer in some languages than in
*        others.
*
*  It was the desktop's Help window (user/gui/app_help.c) until v0.9, and
*  is a program of its own now, with a window from the kernel run by
*  libtk's loop (tomatos/tk.h). Not called "help": that is the kernel
*  shell's built-in, which a program of the same name could never be
*  started past. The desktop starts it when it comes up, unless it was
*  asked for the Terminal instead ("gui -t", or "terminal = yes" in
*  /ETC/DESKTOP.CFG), and the Help menu starts it again.
*
*  The text is measured before the window opens -- the same walk that
*  paints it, with nothing to paint into -- so the window has the height
*  of its text from the first picture on.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/tk.h>
#include "strings_WELCOME.h"

#define WELCOME_W  500
#define PAD         26
#define LINE        19
#define HEAD_GAP    16
#define LOGO        32

static tos_strtab  wel_str = TOS_STRTAB_INIT(WELCOME);
static gfx_image  *logo;

#define T(id) tos_str(&wel_str, STR_WELCOME_##id)

static const int sections[][2] =
{
	{ STR_WELCOME_HEAD_DOCK,    STR_WELCOME_DOCK },
	{ STR_WELCOME_HEAD_WINDOWS, STR_WELCOME_WINDOWS },
	{ STR_WELCOME_HEAD_MENUS,   STR_WELCOME_MENUS },
	{ STR_WELCOME_HEAD_KEYS,    STR_WELCOME_KEYS },
};
#define N_SECTIONS ((int)(sizeof sections / sizeof sections[0]))

/* Lays the text out from (x, y), drawing when c is not 0, and returns the
*  height. The same walk measures and paints, so they cannot disagree. */
static int layout(gfx_surface *c, int x, int y, int w)
{
	const gfx_font *bold = gfx_font_get(GFX_FONT_UI_BOLD);
	int top = y;
	int i;

	if(c)
	{
		if(logo)
			gfx_draw_image(c, x, y, logo, 255, 0);
		else
			tk_draw_tomato(c, x, y, LOGO);
		gfx_font_text(c, gfx_font_get(GFX_FONT_LARGE), x + 44, y + 24,
		              T(HEADING), COL_TEXT);
	}
	y += LOGO + 18;

	y += text_wrap(c, gfx_font_get(GFX_FONT_UI), x, y, w, T(INTRO),
	               COL_TEXT2, LINE);

	for(i = 0; i < N_SECTIONS; i++)
	{
		y += HEAD_GAP;
		if(c)
			gfx_font_text(c, bold, x, y + bold->ascent,
			              tos_str(&wel_str, sections[i][0]), COL_TEXT);
		y += LINE + 2;
		y += text_wrap(c, gfx_font_get(GFX_FONT_UI), x, y, w,
		               tos_str(&wel_str, sections[i][1]), COL_TEXT, LINE);
	}

	return y - top;
}

static void welcome_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	(void)active;
	layout(c, b->x + PAD, b->y + PAD - 4, b->w - 2 * PAD);
}

int main(int argc, char **argv)
{
	tk_app app;

	(void)argc;
	(void)argv;

	tos_strtab_load(&wel_str, 0);
	logo = tk_image("TOMATO32.BMP");

	memset(&app, 0, sizeof app);
	app.name  = "welcome";
	app.w     = WELCOME_W;
	app.h     = layout(0, 0, 0, WELCOME_W - 2 * PAD) + 2 * PAD - 6;
	app.paint = welcome_paint;
	return tk_run(&app, T(TITLE));
}
