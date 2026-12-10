/* TomatOS - the time zone
*  Desc: A POSIX TZ string, parsed once and applied to the RTC's UTC. See
*        tz.h for where it comes from and who asks.
*
*  ------------------------------------------------------------------------
*  The format (POSIX.1, "TZ")
*  ------------------------------------------------------------------------
*      std offset [dst [offset] [,start[/time],end[/time]]]
*
*    std, dst   the names, three or more letters, or anything of letters,
*               digits, '+' and '-' in angle brackets: "CET", "<+03>".
*    offset     [+|-]hh[:mm[:ss]], what is ADDED TO LOCAL TIME to get UTC --
*               so west of Greenwich is positive, and Central Europe is
*               "-1". The opposite of what everybody says aloud, and the
*               reason "UTC+1" is not a TZ string for Berlin. dst's offset
*               defaults to one hour less than std's.
*    start/end  when summer time starts and ends, in the local time that is
*               in force just before: Mm.w.d (day d, 0 = Sunday, of week w
*               of month m, week 5 meaning the last), Jn (day n of the year,
*               1..365, February 29 never counted) or n (0..365, counted).
*               time is [+|-]hh[:mm[:ss]], default 02:00.
*
*  A dst name without rules gets the United States' rules (M3.2.0,M11.1.0),
*  which is what newlib's tzset() falls back to as well -- the point of this
*  file is that the kernel and localtime() say the same thing.
*
*  ------------------------------------------------------------------------
*  Why a parsed rule and not the string at every call
*  ------------------------------------------------------------------------
*  cmos_readtime() runs once a second for the status bar, and FAT converts a
*  date for every directory entry it stats. The string is parsed once, in
*  tz_set(), into tz_rule; the conversions are a handful of divisions. A
*  string that does not parse never replaces the rule in use: it is parsed
*  into a scratch copy first, and only a complete one is taken.
*/
#include <system.h>
#include <string.h>
#include <tz.h>

/* 1 January 1970 was a Thursday. With Sunday as weekday 0, day number d
*  after that epoch falls on weekday (d + 4) % 7. */
#define TZ_EPOCH_WEEKDAY 4

/* Longest name: POSIX asks for at least TZNAME_MAX (6); glibc allows more.
*  The names are only checked, never stored -- the kernel shows numbers. */
#define TZ_NAME_MAX      16

#define TZ_RULE_JULIAN   1   /* Jn: 1..365, no leap day                    */
#define TZ_RULE_DAY      2   /* n:  0..365, leap day counted               */
#define TZ_RULE_MONTH    3   /* Mm.w.d                                     */

typedef struct
{
	int  kind;               /* TZ_RULE_*                                 */
	int  day;                /* Jn / n                                    */
	int  month, week, wday;  /* Mm.w.d                                    */
	long time;               /* seconds after local midnight              */
} tz_when;

typedef struct
{
	long    std_east;        /* seconds east of UTC in standard time      */
	long    dst_east;        /* ... in summer time                        */
	int     has_dst;
	tz_when start, end;
} tz_rule;

static tz_rule tz_now;
static char    tz_text[TZ_SPEC_MAX] = TZ_DEFAULT;
static int     tz_ready;

/* Every file that needs one has its own pair (kb.c says why); saving the
*  flags is what keeps a caller's own interrupts-off section intact. */
static unsigned long tz_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void tz_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* --- The calendar ---------------------------------------------------------- */

/* Howard Hinnant's days_from_civil, reduced to what this kernel needs: the
*  years are 1970 and later, so every intermediate value is non-negative and
*  the divisions need no care about rounding towards zero. Shifting the year
*  to start in March puts the leap day at the END of the shifted year, which
*  is what makes the month lengths a single formula instead of a table. */
long tz_days_from_civil(long y, unsigned long m, unsigned long d)
{
	unsigned long era, yoe, doy, doe;

	if(m <= 2)
		y -= 1;

	era = (unsigned long)y / 400;
	yoe = (unsigned long)y - era * 400;                          /* 0..399   */
	doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;      /* 0..365   */
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;                 /* 0..146096 */

	return (long)(era * 146097 + doe) - 719468;
}

/* The inverse: the date that lies a given number of days after 1970-01-01.
*  Same algorithm, same reduction to non-negative values. */
void tz_civil_from_days(long z, unsigned int *y, unsigned int *m,
                        unsigned int *d)
{
	unsigned long era, doe, yoe, doy, mp;
	unsigned long year, month;

	z += 719468;
	era = (unsigned long)z / 146097;
	doe = (unsigned long)z - era * 146097;
	yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	mp  = (5 * doy + 2) / 153;

	*d    = (unsigned int)(doy - (153 * mp + 2) / 5 + 1);
	month = (mp < 10) ? mp + 3 : mp - 9;
	year  = yoe + era * 400 + (month <= 2 ? 1 : 0);

	*m = (unsigned int)month;
	*y = (unsigned int)year;
}

static int tz_leap(long y)
{
	return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
}

/* Division that rounds towards minus infinity, for moments before 1970 that
*  the arithmetic below can pass through on its way to a year (a zone far
*  west of Greenwich on 1 January 1970). */
static int64_t tz_floor_div(int64_t a, int64_t b)
{
	int64_t q = a / b;

	if((a % b) != 0 && ((a < 0) != (b < 0)))
		q--;
	return q;
}

/* --- Parsing --------------------------------------------------------------- */

static int tz_is_alpha(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static int tz_is_digit(char c)
{
	return c >= '0' && c <= '9';
}

/* A name: three or more letters, or <...> of letters, digits, '+', '-'. */
static const char *tz_parse_name(const char *s)
{
	int n = 0;

	if(*s == '<')
	{
		s++;
		while(tz_is_alpha(*s) || tz_is_digit(*s) || *s == '+' || *s == '-')
		{
			s++;
			n++;
		}
		if(*s != '>' || n < 3 || n > TZ_NAME_MAX) return 0;
		return s + 1;
	}

	while(tz_is_alpha(*s))
	{
		s++;
		n++;
	}
	return (n >= 3 && n <= TZ_NAME_MAX) ? s : 0;
}

/* A number of at most max digits; *out gets it. */
static const char *tz_parse_num(const char *s, int max, long *out)
{
	long v = 0;
	int n = 0;

	while(tz_is_digit(*s) && n < max)
	{
		v = v * 10 + (*s - '0');
		s++;
		n++;
	}
	if(n == 0 || tz_is_digit(*s)) return 0;
	*out = v;
	return s;
}

/* [+|-]hh[:mm[:ss]] as seconds. Hours up to 167, the extended range RFC 8536
*  allows for the transition times; an offset is held to 24 below. */
static const char *tz_parse_hms(const char *s, long *out)
{
	long h, m = 0, sec = 0;
	int neg = 0;

	if(*s == '+' || *s == '-')
	{
		neg = (*s == '-');
		s++;
	}

	s = tz_parse_num(s, 3, &h);
	if(s == 0 || h > 167) return 0;

	if(*s == ':')
	{
		s = tz_parse_num(s + 1, 2, &m);
		if(s == 0 || m > 59) return 0;
		if(*s == ':')
		{
			s = tz_parse_num(s + 1, 2, &sec);
			if(s == 0 || sec > 59) return 0;
		}
	}

	*out = (h * 3600 + m * 60 + sec) * (neg ? -1 : 1);
	return s;
}

static const char *tz_parse_offset(const char *s, long *east)
{
	long west;

	s = tz_parse_hms(s, &west);
	if(s == 0 || west > 24L * 3600 || west < -24L * 3600) return 0;
	*east = -west;
	return s;
}

static const char *tz_parse_when(const char *s, tz_when *w)
{
	long a, b, c;

	if(*s == 'J')
	{
		s = tz_parse_num(s + 1, 3, &a);
		if(s == 0 || a < 1 || a > 365) return 0;
		w->kind = TZ_RULE_JULIAN;
		w->day  = (int)a;
	}
	else if(*s == 'M')
	{
		s = tz_parse_num(s + 1, 2, &a);
		if(s == 0 || *s != '.' || a < 1 || a > 12) return 0;
		s = tz_parse_num(s + 1, 1, &b);
		if(s == 0 || *s != '.' || b < 1 || b > 5) return 0;
		s = tz_parse_num(s + 1, 1, &c);
		if(s == 0 || c > 6) return 0;
		w->kind  = TZ_RULE_MONTH;
		w->month = (int)a;
		w->week  = (int)b;
		w->wday  = (int)c;
	}
	else
	{
		s = tz_parse_num(s, 3, &a);
		if(s == 0 || a > 365) return 0;
		w->kind = TZ_RULE_DAY;
		w->day  = (int)a;
	}

	w->time = 2L * 3600;
	if(*s == '/')
		s = tz_parse_hms(s + 1, &w->time);
	return s;
}

static int tz_parse(const char *spec, tz_rule *r)
{
	const char *s = spec;

	memset(r, 0, sizeof(*r));

	s = tz_parse_name(s);
	if(s == 0) return -1;
	s = tz_parse_offset(s, &r->std_east);
	if(s == 0) return -1;

	if(*s == '\0') return 0;

	s = tz_parse_name(s);
	if(s == 0) return -1;
	r->has_dst  = 1;
	r->dst_east = r->std_east + 3600;

	if(*s != ',' && *s != '\0')
	{
		s = tz_parse_offset(s, &r->dst_east);
		if(s == 0) return -1;
	}

	if(*s == '\0')
	{
		/* newlib's default, and POSIX's "implementation-defined". */
		r->start.kind = TZ_RULE_MONTH;
		r->start.month = 3;  r->start.week = 2; r->start.wday = 0;
		r->start.time = 2L * 3600;
		r->end.kind = TZ_RULE_MONTH;
		r->end.month = 11;   r->end.week = 1;   r->end.wday = 0;
		r->end.time = 2L * 3600;
		return 0;
	}

	if(*s != ',') return -1;
	s = tz_parse_when(s + 1, &r->start);
	if(s == 0 || *s != ',') return -1;
	s = tz_parse_when(s + 1, &r->end);
	if(s == 0 || *s != '\0') return -1;

	return 0;
}

int tz_valid(const char *spec)
{
	tz_rule scratch;

	if(spec == 0 || strlen(spec) >= TZ_SPEC_MAX) return 0;
	return tz_parse(spec, &scratch) == 0;
}

int tz_set(const char *spec)
{
	tz_rule scratch;
	unsigned long flags;
	size_t n;

	if(spec == 0) return -1;
	n = strlen(spec);
	if(n >= TZ_SPEC_MAX || tz_parse(spec, &scratch) != 0) return -1;

	/* The clock is read from interrupt-free sections and from every task;
	*  the rule and its text change together or not at all. */
	flags = tz_irq_save();
	tz_now = scratch;
	memcpy(tz_text, spec, n + 1);
	tz_ready = 1;
	tz_irq_restore(flags);
	return 0;
}

const char *tz_spec(void)
{
	return tz_text;
}

/* The rule in force, copied: the built-in default until somebody sets one,
*  so the zone is right from the first clock read of the boot, before
*  config_load() ran. A copy taken with interrupts off, because tz_set()
*  replaces the rule whole and a reader preempted halfway through the
*  global would mix the old zone's summer time with the new one's offset. */
static void tz_rule_now(tz_rule *out)
{
	unsigned long flags;

	if(!tz_ready)
		tz_set(TZ_DEFAULT);
	flags = tz_irq_save();
	*out = tz_now;
	tz_irq_restore(flags);
}

/* --- Applying -------------------------------------------------------------- */

/* The moment a rule names in year y, as local seconds since 1970 -- in the
*  local time that is in force just before it, which is what the string's
*  times mean. */
static int64_t tz_when_local(const tz_when *w, long y)
{
	long days;
	long first, wday, mday, mlen;
	static const unsigned char mdays[12] =
		{ 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

	switch(w->kind)
	{
	case TZ_RULE_JULIAN:
		/* Day 60 is always 1 March: February 29 is not counted. */
		days = tz_days_from_civil(y, 1, 1) + w->day - 1;
		if(tz_leap(y) && w->day >= 60)
			days++;
		break;

	case TZ_RULE_DAY:
		days = tz_days_from_civil(y, 1, 1) + w->day;
		break;

	default:
		first = tz_days_from_civil(y, (unsigned long)w->month, 1);
		wday  = (first + TZ_EPOCH_WEEKDAY) % 7;
		mday  = 1 + (w->wday - wday + 7) % 7 + (w->week - 1) * 7;
		mlen  = mdays[w->month - 1] + ((w->month == 2 && tz_leap(y)) ? 1 : 0);
		while(mday > mlen)
			mday -= 7;
		days = first + mday - 1;
		break;
	}

	return (int64_t)days * 86400 + w->time;
}

long tz_offset(int64_t utc, int *is_dst)
{
	tz_rule rule;
	const tz_rule *r = &rule;
	int64_t start, end;
	unsigned int y, m, d;
	int dst;

	tz_rule_now(&rule);

	if(is_dst != 0) *is_dst = 0;
	if(!r->has_dst) return r->std_east;

	/* The year of the moment in standard time. Near New Year the two
	*  candidates can disagree by one, which matters only for a zone whose
	*  summer time spans the turn of the year -- and that case is handled
	*  by the comparison below either way. */
	tz_civil_from_days((long)tz_floor_div(utc + r->std_east, 86400),
	                   &y, &m, &d);

	/* start is in standard time, end in summer time. */
	start = tz_when_local(&r->start, (long)y) - r->std_east;
	end   = tz_when_local(&r->end,   (long)y) - r->dst_east;

	if(start < end)
		dst = (utc >= start && utc < end);
	else
		dst = !(utc >= end && utc < start);   /* the southern hemisphere */

	if(is_dst != 0) *is_dst = dst;
	return dst ? r->dst_east : r->std_east;
}

int64_t tz_local_to_utc(int64_t local)
{
	tz_rule rule;
	const tz_rule *r = &rule;
	int64_t as_std, as_dst;
	int dst;

	tz_rule_now(&rule);

	as_std = local - r->std_east;
	if(!r->has_dst) return as_std;

	tz_offset(as_std, &dst);
	if(!dst) return as_std;

	/* Standard time does not fit. Summer time does if the moment it names
	*  is in summer time; otherwise this is the gap when the clocks go
	*  forward, and any answer is a guess -- the simple one will do. */
	as_dst = local - r->dst_east;
	tz_offset(as_dst, &dst);
	return dst ? as_dst : as_std;
}
