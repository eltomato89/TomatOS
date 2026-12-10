/* TomatOS - <time.h>
*  Desc: newlib's <time.h>, plus the POSIX clocks it leaves out on a target
*        that has not announced them.
*
*  newlib declares clock_gettime(), nanosleep() and CLOCK_MONOTONIC only
*  when <sys/features.h> defines _POSIX_TIMERS and _POSIX_MONOTONIC_CLOCK,
*  and it defines those only for RTEMS and Cygwin. Defining them here would
*  claim more than TomatOS has -- _POSIX_TIMERS also promises timer_create()
*  and its family, which do not exist -- so the feature macros stay as they
*  are and the functions that DO exist (libtomatos, time.c) are declared
*  instead. Code that tests "#ifdef CLOCK_MONOTONIC" finds it; code that
*  tests _POSIX_TIMERS does without timers, which is right.
*
*  This file is found before newlib's because user/libc-include comes
*  before newlib's include directory in the programs' header search
*  (USER_CFLAGS in the Makefile), and #include_next then fetches newlib's
*  own.
*/
#ifndef TOMATOS_TIME_H
#define TOMATOS_TIME_H

#include_next <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(_POSIX_TIMERS) && __POSIX_VISIBLE >= 199309
int clock_gettime(clockid_t clock_id, struct timespec *tp);
int clock_getres(clockid_t clock_id, struct timespec *res);
int nanosleep(const struct timespec *rqtp, struct timespec *rmtp);
#endif

#if !defined(_POSIX_CLOCK_SELECTION) && __POSIX_VISIBLE >= 200112
int clock_nanosleep(clockid_t clock_id, int flags,
                    const struct timespec *rqtp, struct timespec *rmtp);
#endif

/* The kernel's value, TOS_CLOCK_MONOTONIC: milliseconds since boot, never
*  set and never stepped. */
#if !defined(CLOCK_MONOTONIC)
#define CLOCK_MONOTONIC (4)
#endif

#ifdef __cplusplus
}
#endif

#endif
