/* TomatOS - gui: Clock
*  Desc: The time with its seconds, the date written out, the time zone and
*        how long the machine has been up. Repainted once a second, and only
*        its body: the frame has not changed.
*/
#include "ui.h"

static unsigned long last_second = 99;

void clock_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	const sys_datetime *t = desk_time();
	char buf[64];
	char dur[32];
	int cx = b->x + b->w / 2;

	(void)active;

	if(t->flags & SYS_TIME_PLAUSIBLE)
	{
		snprintf(buf, sizeof buf, "%02lu:%02lu:%02lu", t->hour, t->minute,
		         t->second);
		text_centre(c, &font_display, cx, b->y + 76, buf, COL_TEXT);
		fmt_date_long(buf, sizeof buf, t);
		text_centre(c, &font_ui, cx, b->y + 110, buf, COL_TEXT);
		text_centre(c, &font_small, cx, b->y + 132,
		            S((t->flags & SYS_TIME_DST) ? STR_CL_CEST : STR_CL_CET),
		            COL_TEXT2);
	}
	else
	{
		text_centre(c, &font_display, cx, b->y + 76, "--:--:--", COL_TEXT3);
		text_centre(c, &font_ui, cx, b->y + 110, S(STR_CL_NO_TIME),
		            COL_TEXT2);
	}

	fmt_duration(dur, sizeof dur, (unsigned long)sys_uptime() / 1000);
	snprintf(buf, sizeof buf, S(STR_CL_UPTIME), dur);
	text_centre(c, &font_small, cx, b->y + 162, buf, COL_TEXT3);
}

void clock_tick(int now_ms)
{
	(void)now_ms;
	if(desk_time()->second != last_second)
	{
		last_second = desk_time()->second;
		wm_damage_body(APP_CLOCK);
	}
}
