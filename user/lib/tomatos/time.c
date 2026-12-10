/* TomatOS - libtomatos, the clocks
*  Desc: gettimeofday() and times(), from the kernel's wall clock and uptime.
*
*  The C library keeps time the Unix way: one number, seconds since
*  1970-01-01 00:00 UTC, and localtime() works out the date in the zone TZ
*  names. The kernel keeps it the other way round: SYS_TIME answers the date
*  and time of day in LOCAL time, already converted from the RTC's UTC, and
*  says in utc_offset_min how far east of UTC that is (summer time
*  included). So gettimeofday() undoes the conversion -- the local fields
*  back to a day count, minus the offset -- and localtime() then redoes it
*  with the TZ rule crt0 provides, which is the same rule the kernel uses.
*
*  SYS_TIME is not a cheap call: the kernel reads the RTC carefully with
*  interrupts off, and syscall.h asks for once a second at most. A program
*  that times a loop with gettimeofday() would ask thousands of times. So the
*  wall clock is read once and then carried forward on the uptime counter,
*  which is cheap and counts milliseconds, and checked against the RTC again
*  once a minute. That also gives the answers a resolution of a millisecond
*  instead of the RTC's second.
*/
#include <stdint.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>

#include "tomatos.h"

/* Days from 1970-01-01 to the given date in the proleptic Gregorian
*  calendar -- Howard Hinnant's days_from_civil, the same algorithm the
*  kernel uses the other way round in src/kernel/timer.c. Shifting the year
*  to start in March puts the leap day at the end, where it costs no
*  special case. */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
	int64_t era;
	unsigned yoe, doy, doe;

	y -= m <= 2;
	era = (y >= 0 ? y : y - 399) / 400;
	yoe = (unsigned)(y - era * 400);
	doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + (int64_t)doe - 719468;
}

/* The RTC's reading as milliseconds since the epoch, UTC. A clock the
*  kernel calls implausible -- a dead CMOS battery, a confused emulator --
*  counts as the epoch itself, so time still moves forward from there
*  rather than from some date that looks real and is not. */
static int64_t rtc_epoch_ms(void)
{
	sys_datetime t;
	int64_t secs;

	if(sys_time(&t) != 0 || !(t.flags & SYS_TIME_PLAUSIBLE)) return 0;

	secs = days_from_civil((int64_t)t.year, (unsigned)t.month, (unsigned)t.day) * 86400
	     + (int64_t)t.hour * 3600 + (int64_t)t.minute * 60 + (int64_t)t.second
	     - (int64_t)t.utc_offset_min * 60;
	return secs * 1000;
}

/* How far the carried-forward clock may drift from the RTC before it is
*  set back to it. The RTC answers in whole seconds, so a disagreement of
*  under a second or two is the RTC's rounding, not drift; following it
*  would only make the clock jump back and forth. */
#define RESYNC_EVERY_MS  60000u
#define RESYNC_SLACK_MS  2000

static int      anchored;
static int64_t  anchor_ms;      /* the epoch time at anchor_up            */
static uint32_t anchor_up;      /* sys_uptime() when it was taken         */

static int64_t realtime_ms(void)
{
	uint32_t up = (uint32_t)sys_uptime();
	int64_t now;

	if(!anchored)
	{
		anchor_ms = rtc_epoch_ms();
		anchor_up = up;
		anchored = 1;
		return anchor_ms;
	}

	/* Unsigned, so the subtraction is right across the uptime counter's
	*  wrap after 49 days -- which the once-a-minute re-anchoring below
	*  keeps from ever being more than one wrap. */
	now = anchor_ms + (int64_t)(uint32_t)(up - anchor_up);

	if((uint32_t)(up - anchor_up) >= RESYNC_EVERY_MS)
	{
		int64_t rtc = rtc_epoch_ms();
		int64_t diff = rtc - now;

		if(diff > RESYNC_SLACK_MS || diff < -RESYNC_SLACK_MS) now = rtc;
		anchor_ms = now;
		anchor_up = up;
	}

	return now;
}

/* tz is the obsolete time zone argument; it is filled in with "UTC, no
*  summer time" because the time handed back IS UTC and the zone is TZ's
*  business, which is what every current system does with it. */
int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	if(tv != 0)
	{
		int64_t ms = realtime_ms();

		tv->tv_sec  = (time_t)(ms / 1000);
		tv->tv_usec = (suseconds_t)(ms % 1000) * 1000;
	}
	if(tz != 0)
	{
		struct timezone *z = tz;

		z->tz_minuteswest = 0;
		z->tz_dsttime = 0;
	}
	return 0;
}

/* times() is what newlib's clock() is built on: clock() answers
*  tms_utime + tms_stime, in CLOCKS_PER_SEC units -- 1000 here, so
*  milliseconds, the unit sys_uptime() counts in.
*
*  The kernel does not account processor time per task, so the time a
*  program has been running stands in for the time it has used, counted
*  from the first call. Programs use clock() to measure how long something
*  took, as the difference of two calls, and that difference is right as
*  long as nothing else is busy; that the first call answers 0 rather than
*  the time since the program started is allowed -- the C standard leaves
*  clock()'s starting point to the implementation. */
clock_t times(struct tms *buf)
{
	static uint32_t start;
	static int started;
	uint32_t up = (uint32_t)sys_uptime();

	if(!started)
	{
		start = up;
		started = 1;
	}

	if(buf != 0)
	{
		buf->tms_utime  = (clock_t)(up - start);
		buf->tms_stime  = 0;
		buf->tms_cutime = 0;
		buf->tms_cstime = 0;
	}
	return (clock_t)up;
}
