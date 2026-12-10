/* TomatOS - the time zone
*  Desc: One POSIX TZ string, the rule the kernel's clock follows from UTC to
*        the time on the wall. tz.c has the parser and the arithmetic.
*
*  The RTC runs in UTC. What the menu bar, the status bar and the dates FAT
*  writes into its directory entries show is local time, and the rule that
*  connects the two is the same one the C library applies in a program
*  (localtime() with the TZ variable): "CET-1CEST,M3.5.0,M10.5.0/3" by
*  default. The kernel and the programs read one string, so they cannot
*  disagree about the hour.
*
*  The string comes from /ETC/SYSTEM.CFG ("timezone", config.c) and can be
*  changed while the machine runs (kctl TOS_KC_TIMEZONE). A string that does
*  not parse is refused whole and the zone stays what it was.
*/
#ifndef __TZ_H
#define __TZ_H

#include "typedefs.h"

/* The longest string kept, with its terminator -- the size of
*  tos_ki_system.timezone. */
#define TZ_SPEC_MAX     64

/* What the machine uses before anything else is set: Central European Time,
*  one hour east of UTC, and summer time from the last Sunday of March at
*  02:00 to the last Sunday of October at 03:00 -- both 01:00 UTC. */
#define TZ_DEFAULT      "CET-1CEST,M3.5.0,M10.5.0/3"

/* Makes spec the zone. 0, or -1 when it is not a TZ string this parser
*  understands (the zone is then unchanged). */
extern int tz_set(const char *spec);

/* Whether spec would be accepted by tz_set(), without changing anything. */
extern int tz_valid(const char *spec);

/* The string in use. */
extern const char *tz_spec(void);

/* Seconds east of UTC at the moment utc (seconds since 1970), and in
*  *is_dst (may be 0) whether that is summer time. */
extern long tz_offset(int64_t utc, int *is_dst);

/* A local wall-clock reading, counted like seconds since 1970, back to UTC.
*  In the hour that exists twice standard time wins; in the hour that does
*  not exist the reading is taken as standard time. */
extern int64_t tz_local_to_utc(int64_t local);

/* The calendar, shared with timer.c: days since 1970-01-01 of a date in the
*  proleptic Gregorian calendar (years from 1970 on), and the inverse. */
extern long tz_days_from_civil(long y, unsigned long m, unsigned long d);
extern void tz_civil_from_days(long z, unsigned int *y, unsigned int *m,
                               unsigned int *d);

#endif
