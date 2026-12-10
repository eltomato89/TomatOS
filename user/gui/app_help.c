/* TomatOS - gui: Help, the window the desktop opens with
*  Desc: How the desktop works, in a few short paragraphs. The window sizes
*        itself to its text, which is longer in some languages than in
*        others.
*/
#include "ui.h"

#define PAD        26
#define LINE       19
#define HEAD_GAP   16

static const int help_sections[][2] =
{
	{ STR_H_HEAD_DOCK,    STR_H_DOCK },
	{ STR_H_HEAD_WINDOWS, STR_H_WINDOWS },
	{ STR_H_HEAD_MENUS,   STR_H_MENUS },
	{ STR_H_HEAD_KEYS,    STR_H_KEYS },
};
#define N_SECTIONS ((int)(sizeof help_sections / sizeof help_sections[0]))

/* Lays the text out from (x, y), drawing when c is not 0, and returns the
*  height. The same walk measures and paints, so they cannot disagree. */
static int layout(gfx_surface *c, int x, int y, int w)
{
	int top = y;
	int i;

	if(c)
	{
		gfx_draw_image(c, x, y, &img_tomato32, 255, 0);
		gfx_font_text(c, gfx_font_get(GFX_FONT_LARGE), x + 44, y + 24, S(STR_WELCOME),
		              COL_TEXT);
	}
	y += 32 + 18;

	y += text_wrap(c, gfx_font_get(GFX_FONT_UI), x, y, w, S(STR_H_INTRO), COL_TEXT2, LINE);

	for(i = 0; i < N_SECTIONS; i++)
	{
		y += HEAD_GAP;
		if(c)
			gfx_font_text(c, gfx_font_get(GFX_FONT_UI_BOLD), x, y + gfx_font_get(GFX_FONT_UI_BOLD)->ascent,
			              S(help_sections[i][0]), COL_TEXT);
		y += LINE + 2;
		y += text_wrap(c, gfx_font_get(GFX_FONT_UI), x, y, w, S(help_sections[i][1]),
		               COL_TEXT, LINE);
	}

	return y - top;
}

void help_open(void)
{
	const app_desc *d = app_get(APP_HELP);

	wm_set_body(APP_HELP, d->body_w,
	            layout(0, 0, 0, d->body_w - 2 * PAD) + 2 * PAD - 6);
}

void help_paint(gfx_surface *c, const gfx_rect *body, int active)
{
	(void)active;
	layout(c, body->x + PAD, body->y + PAD - 4, body->w - 2 * PAD);
}
