/* TomatOS - clock, the Clock
*  Desc: The time with its seconds, the date written out, the time zone and
*        how long the machine has been up. Repainted once a second.
*
*  A program of its own since v0.9 (it was user/gui/app_clock.c), with a
*  window from the kernel run by libtk's loop (tomatos/tk.h).
*
*  THE TIME is the C library's: time() is the kernel's clock, which is UTC,
*  and localtime_r() makes the local time out of it with the rule in TZ,
*  which every program's environment carries -- the rule the kernel's own
*  local time follows too, so the Clock, the menu bar and the console's
*  status line agree. The zone's name is the rule's own (tzname[]: "CET" in
*  winter, "CEST" in summer), so a machine set to another zone shows that
*  one's name without this program knowing any.
*
*  The clock is read four times a second and the window repainted when the
*  second has changed: once a second, a little late now and then, but never
*  skipping one the way reading exactly once a second would.
*/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <tomatos/tk.h>
#include "strings_CLOCK.h"

#define CLOCK_W       400
#define CLOCK_H       190
#define READ_MS       250

/* 2000-01-01 00:00 UTC. The RTC keeps two digits of the year and the
*  kernel puts 2000 in front of them, so a clock that holds a date never
*  reads earlier than this; one that holds none leaves the time at 1970
*  plus the uptime, which always does. */
#define TIME_EARLIEST 946684800

static tos_strtab clock_str = TOS_STRTAB_INIT(CLOCK);
static struct tm  now_time;
static int        now_known;
static int        last_second = 99;

static void read_time(void)
{
	time_t t = time(0);

	now_known = (t >= TIME_EARLIEST);
	if(localtime_r(&t, &now_time) == 0)
	{
		memset(&now_time, 0, sizeof now_time);
		now_known = 0;
	}
}

static void clock_paint(gfx_surface *c, const gfx_rect *b, int active)
{
	struct timespec up;
	char buf[64];
	char dur[32];
	const char *zone;
	int cx = b->x + b->w / 2;

	(void)active;

	if(now_known)
	{
		snprintf(buf, sizeof buf, "%02d:%02d:%02d", now_time.tm_hour,
		         now_time.tm_min, now_time.tm_sec);
		text_centre(c, gfx_font_get(GFX_FONT_DISPLAY), cx, b->y + 76, buf,
		            COL_TEXT);
		fmt_date_long(buf, sizeof buf, &now_time);
		text_centre(c, gfx_font_get(GFX_FONT_UI), cx, b->y + 110, buf,
		            COL_TEXT);

		zone = tzname[(now_time.tm_isdst > 0) ? 1 : 0];
		if(zone == 0 || zone[0] == '\0')
			zone = "UTC";
		snprintf(buf, sizeof buf, tos_str(&clock_str, STR_CLOCK_ZONE), zone);
		text_centre(c, gfx_font_get(GFX_FONT_SMALL), cx, b->y + 132, buf,
		            COL_TEXT2);
	}
	else
	{
		text_centre(c, gfx_font_get(GFX_FONT_DISPLAY), cx, b->y + 76,
		            "--:--:--", COL_TEXT3);
		text_centre(c, gfx_font_get(GFX_FONT_UI), cx, b->y + 110,
		            tos_str(&clock_str, STR_CLOCK_NO_TIME), COL_TEXT2);
	}

	/* Whole seconds straight from the clock, which does not wrap where a
	*  millisecond count in 32 bits would (after 49 days). */
	up.tv_sec = 0;
	clock_gettime(CLOCK_MONOTONIC, &up);
	fmt_duration(dur, sizeof dur, (unsigned long)up.tv_sec);
	snprintf(buf, sizeof buf, tos_str(&clock_str, STR_CLOCK_UPTIME), dur);
	text_centre(c, gfx_font_get(GFX_FONT_SMALL), cx, b->y + 162, buf,
	            COL_TEXT3);
}

static void clock_tick(int now)
{
	(void)now;
	read_time();
	if(now_time.tm_sec != last_second)
	{
		last_second = now_time.tm_sec;
		tk_redraw();
	}
}

int main(int argc, char **argv)
{
	tk_app app;

	(void)argc;
	(void)argv;

	tos_strtab_load(&clock_str, 0);
	tzset();
	read_time();
	last_second = now_time.tm_sec;

	memset(&app, 0, sizeof app);
	app.name    = "clock";
	app.w       = CLOCK_W;
	app.h       = CLOCK_H;
	app.tick_ms = READ_MS;
	app.paint   = clock_paint;
	app.tick    = clock_tick;
	return tk_run(&app, tos_str(&clock_str, STR_CLOCK_TITLE));
}
