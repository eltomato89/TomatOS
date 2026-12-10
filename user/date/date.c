/* TomatOS - date: the date and the time
*  Desc: What the clock says, in the time zone of the settings.
*
*      date            e.g. "Thu Dec 10 22:15:03 CET 2026"
*      date -u         the same in UTC
*      date +FORMAT    strftime()'s FORMAT, e.g. date +%H:%M
*
*  The time is time(), seconds since 1970 UTC from the kernel's clock, and
*  localtime() makes the wall-clock time of it with the TZ variable -- the
*  same POSIX TZ string the kernel's own clock follows, because both come
*  from "timezone" in /ETC/SYSTEM.CFG (crt0.c fills TZ in when a program's
*  environment has none). So "date" and the clock in the desktop's menu bar
*  cannot disagree, and "sysconf timezone UTC0" shows in the next "date".
*
*  Setting the clock is not done here: the RTC runs in UTC and the kernel has
*  no call that writes it.
*/
#include <stdio.h>
#include <string.h>
#include <time.h>

static void usage(void)
{
	iprintf("Syntax: date [-u] [+FORMAT]\n");
	iprintf("          -u        in UTC rather than the local time zone\n");
	iprintf("          +FORMAT   as strftime() spells it, e.g. +%%H:%%M\n");
}

int main(int argc, char **argv)
{
	const char *format = "%a %b %e %H:%M:%S %Z %Y";
	char out[256];
	struct tm *tm;
	time_t now;
	int utc = 0;
	int i;

	for (i = 1; i < argc; i++)
	{
		if (strcmp(argv[i], "-u") == 0)
			utc = 1;
		else if (argv[i][0] == '+')
			format = argv[i] + 1;
		else
		{
			usage();
			return 2;
		}
	}

	now = time(0);
	if (now == (time_t)-1)
	{
		fiprintf(stderr, "date: the clock cannot be read\n");
		return 1;
	}

	if (utc)
	{
		tm = gmtime(&now);
		/* gmtime() leaves the zone name to the format's %Z, which would
		*  print the local one. */
		if (strcmp(format, "%a %b %e %H:%M:%S %Z %Y") == 0)
			format = "%a %b %e %H:%M:%S UTC %Y";
	}
	else
	{
		tzset();
		tm = localtime(&now);
	}

	if (tm == 0 || strftime(out, sizeof out, format, tm) == 0)
	{
		fiprintf(stderr, "date: nothing to print for that format\n");
		return 1;
	}

	iprintf("%s\n", out);
	return 0;
}
