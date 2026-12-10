/* TomatOS - libtomatos, the clocks
*  Desc: clock_gettime(), gettimeofday(), times(), nanosleep() and sleep().
*
*  The kernel keeps two clocks (src/kernel/timer.c): CLOCK_REALTIME, seconds
*  since 1970 UTC -- the RTC read once and carried forward by the timer
*  tick -- and CLOCK_MONOTONIC, the time since boot, which never steps. Both
*  count milliseconds. Everything here is one of those two, converted:
*
*    - newlib's struct timespec is a 64-bit tv_sec and a 32-bit long
*      tv_nsec, 12 bytes; the kernel's tos_timespec has a reserved word
*      after the nanoseconds and is 16. So they are copied, not passed.
*    - gettimeofday() is the realtime clock in microseconds; newlib's
*      time() is built on it.
*    - times() is what newlib's clock() is built on, see below.
*
*  The UTC epoch is what localtime() expects: it applies the TZ rule crt0
*  provides (or the shell passes), which is the rule the kernel's own local
*  clock follows, so a program's localtime() and the desktop's clock agree.
*/
#include <stdint.h>
#include <sys/time.h>
#include <sys/times.h>
#include <time.h>
#include <unistd.h>

#include "tomatos.h"

static int clock_ms(int clock, int64_t *ms)
{
	tos_timespec ts;
	int r = tos_clock_gettime(clock, &ts);

	if(r < 0) return __tomatos_ret(r);
	*ms = ts.sec * 1000 + ts.nsec / 1000000;
	return 0;
}

int clock_gettime(clockid_t clock, struct timespec *out)
{
	tos_timespec ts;
	int r = tos_clock_gettime((int)clock, &ts);

	if(r < 0) return __tomatos_ret(r);
	out->tv_sec  = (time_t)ts.sec;
	out->tv_nsec = (long)ts.nsec;
	return 0;
}

/* Both clocks tick in milliseconds, and saying so lets a program that
*  measures short intervals know how much to trust them. */
int clock_getres(clockid_t clock, struct timespec *res)
{
	if(clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
		return __tomatos_fail(EINVAL);
	if(res != 0)
	{
		res->tv_sec  = 0;
		res->tv_nsec = 1000000;
	}
	return 0;
}

/* tz is the obsolete time zone argument; it is filled in with "UTC, no
*  summer time" because the time handed back IS UTC and the zone is TZ's
*  business, which is what every current system does with it. */
int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	if(tv != 0)
	{
		int64_t ms;

		if(clock_ms(TOS_CLOCK_REALTIME, &ms) != 0) return -1;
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
*  milliseconds, the unit the monotonic clock counts in.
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
	static int64_t start = -1;
	int64_t now;

	if(clock_ms(TOS_CLOCK_MONOTONIC, &now) != 0) return (clock_t)-1;
	if(start < 0) start = now;

	if(buf != 0)
	{
		buf->tms_utime  = (clock_t)(now - start);
		buf->tms_stime  = 0;
		buf->tms_cutime = 0;
		buf->tms_cstime = 0;
	}
	return (clock_t)now;
}

int nanosleep(const struct timespec *req, struct timespec *rem)
{
	tos_timespec kreq = { 0 };
	tos_timespec krem = { 0 };
	int r;

	if(req == 0) return __tomatos_fail(EFAULT);
	kreq.sec  = (int64_t)req->tv_sec;
	kreq.nsec = (int32_t)req->tv_nsec;

	r = tos_nanosleep(&kreq, rem != 0 ? &krem : 0);
	if(rem != 0)
	{
		rem->tv_sec  = (time_t)krem.sec;
		rem->tv_nsec = (long)krem.nsec;
	}
	return __tomatos_ret(r);
}

/* Only the monotonic clock can be slept on, and only relatively: the
*  kernel's nanosleep() is "this long from now". An absolute sleep on the
*  monotonic clock is converted, which is exact; on the realtime clock it
*  would not be (the clock may be re-based while sleeping), so it is
*  refused rather than approximated. */
int clock_nanosleep(clockid_t clock, int flags, const struct timespec *req,
                    struct timespec *rem)
{
	struct timespec now, rel;

	if(clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME) return EINVAL;
	if(!(flags & TIMER_ABSTIME))
		return nanosleep(req, rem) == 0 ? 0 : errno;
	if(clock != CLOCK_MONOTONIC) return ENOTSUP;

	if(clock_gettime(CLOCK_MONOTONIC, &now) != 0) return errno;
	rel.tv_sec  = req->tv_sec - now.tv_sec;
	rel.tv_nsec = req->tv_nsec - now.tv_nsec;
	if(rel.tv_nsec < 0)
	{
		rel.tv_nsec += 1000000000;
		rel.tv_sec--;
	}
	if(rel.tv_sec < 0) return 0;
	return nanosleep(&rel, 0) == 0 ? 0 : errno;
}

/* What is left of the sleep when it ends early -- which nothing can make
*  it do yet, without signals, but the contract says so. */
unsigned sleep(unsigned seconds)
{
	struct timespec req = { .tv_sec = seconds, .tv_nsec = 0 };
	struct timespec rem = { 0, 0 };

	if(nanosleep(&req, &rem) == 0) return 0;
	return (unsigned)rem.tv_sec + (rem.tv_nsec > 0);
}

int usleep(useconds_t usec)
{
	struct timespec req;

	req.tv_sec  = usec / 1000000;
	req.tv_nsec = (long)(usec % 1000000) * 1000;
	return nanosleep(&req, 0);
}
