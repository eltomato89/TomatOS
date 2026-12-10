/* TomatOS - gui: Clock
*  Desc: The time with its seconds, the date written out, the time zone and
*        how long the machine has been up. Repainted once a second, and only
*        its body: the frame has not changed.
*/
#include "ui.h"

static int last_second = 99;

void clock_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	const struct tm *t = desk_time();
	struct timespec up;
	char buf[64];
	char dur[32];
	int cx = b->x + b->w / 2;

	(void)active;

	if(desk_time_known())
	{
		snprintf(buf, sizeof buf, "%02d:%02d:%02d", t->tm_hour, t->tm_min,
		         t->tm_sec);
		text_centre(c, gfx_font_get(GFX_FONT_DISPLAY), cx, b->y + 76, buf, COL_TEXT);
		fmt_date_long(buf, sizeof buf, t);
		text_centre(c, gfx_font_get(GFX_FONT_UI), cx, b->y + 110, buf, COL_TEXT);
		text_centre(c, gfx_font_get(GFX_FONT_SMALL), cx, b->y + 132,
		            S((t->tm_isdst > 0) ? STR_CL_CEST : STR_CL_CET),
		            COL_TEXT2);
	}
	else
	{
		text_centre(c, gfx_font_get(GFX_FONT_DISPLAY), cx, b->y + 76, "--:--:--", COL_TEXT3);
		text_centre(c, gfx_font_get(GFX_FONT_UI), cx, b->y + 110, S(STR_CL_NO_TIME),
		            COL_TEXT2);
	}

	/* Whole seconds straight from the clock, which does not wrap where a
	*  millisecond count in 32 bits would (after 49 days). */
	up.tv_sec = 0;
	clock_gettime(CLOCK_MONOTONIC, &up);
	fmt_duration(dur, sizeof dur, (unsigned long)up.tv_sec);
	snprintf(buf, sizeof buf, S(STR_CL_UPTIME), dur);
	text_centre(c, gfx_font_get(GFX_FONT_SMALL), cx, b->y + 162, buf, COL_TEXT3);
}

void clock_tick(int now_ms)
{
	(void)now_ms;
	if(desk_time()->tm_sec != last_second)
	{
		last_second = desk_time()->tm_sec;
		wm_damage_body(APP_CLOCK);
	}
}
