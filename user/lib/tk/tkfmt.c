/* TomatOS - libtk, the language
*  Desc: Dates, durations, sizes and decimal points as the language of
*        $LANG writes them, from /SHARE/LANG/<L>/TK.TXT.
*
*  The C library knows the "C" locale only, which is English, so the names
*  of days and months are not strftime()'s but the text file's: one key per
*  list, the names separated by spaces, Sunday and January first. German
*  needs its own words and its own order ("Mi. 9. Dez."), and gets it from
*  the format keys, whose arguments come in the same order in every
*  language. The English file is the compiled fallback (gen-strings.awk),
*  so a missing or broken file costs nothing but the translation.
*/
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tomatos/tk.h>
#include "strings_TK.h"

static tos_strtab tk_str = TOS_STRTAB_INIT(TK);
static int        tk_loaded;
static char       tk_lang_code[4] = "en";

void tk_lang_init(void)
{
	const char *l;

	if(tk_loaded)
		return;
	tk_loaded = 1;
	tos_strtab_load(&tk_str, 0);

	l = getenv("LANG");
	if(l != 0 && l[0] >= 'A' && l[1] >= 'A' &&
	   (l[2] == '\0' || l[2] == '_' || l[2] == '.' || l[2] == '-'))
	{
		tk_lang_code[0] = (char)(l[0] | 0x20);
		tk_lang_code[1] = (char)(l[1] | 0x20);
		tk_lang_code[2] = '\0';
	}
}

static const char *word(int id)
{
	tk_lang_init();
	return tos_str(&tk_str, id);
}

const char *tk_lang(void)
{
	tk_lang_init();
	return tk_lang_code;
}

const char *tk_dec_sep(void)
{
	return word(STR_TK_DEC_SEP);
}

const char *tk_group_sep(void)
{
	return word(STR_TK_GROUP_SEP);
}

/* Name number n of the space-separated list in key id, into buf. A list
*  that runs short gives the number instead, which is wrong but readable. */
static const char *nth(char *buf, int size, int id, int n)
{
	const char *p = word(id);
	const char *e;
	int i;

	for(i = 0; ; i++)
	{
		while(*p == ' ')
			p++;
		if(*p == '\0')
			break;
		for(e = p; *e != '\0' && *e != ' '; e++)
			;
		if(i == n)
		{
			if(e - p >= size)
				e = p + size - 1;
			memcpy(buf, p, (size_t)(e - p));
			buf[e - p] = '\0';
			return buf;
		}
		p = e;
	}
	snprintf(buf, size, "%d", n + 1);
	return buf;
}

static int wd(const struct tm *t)
{
	return (t->tm_wday >= 0 && t->tm_wday <= 6) ? t->tm_wday : 0;
}

static int mo(const struct tm *t)
{
	return (t->tm_mon >= 0 && t->tm_mon <= 11) ? t->tm_mon : 0;
}

void fmt_clock(char *buf, int size, const struct tm *t)
{
	char day[24];
	char mon[24];

	snprintf(buf, size, word(STR_TK_CLOCK),
	         nth(day, sizeof day, STR_TK_DAYS_SHORT, wd(t)), t->tm_mday,
	         nth(mon, sizeof mon, STR_TK_MONTHS_SHORT, mo(t)),
	         t->tm_hour, t->tm_min);
}

void fmt_date_long(char *buf, int size, const struct tm *t)
{
	char day[24];
	char mon[24];

	snprintf(buf, size, word(STR_TK_DATE_LONG),
	         nth(day, sizeof day, STR_TK_DAYS_LONG, wd(t)), t->tm_mday,
	         nth(mon, sizeof mon, STR_TK_MONTHS_LONG, mo(t)),
	         t->tm_year + 1900);
}

void fmt_duration(char *buf, int size, unsigned long s)
{
	unsigned long d = s / 86400;
	unsigned long h = (s / 3600) % 24;
	unsigned long m = (s / 60) % 60;

	if(d > 0)
		snprintf(buf, size, "%lu d %lu h %02lu min", d, h, m);
	else if(h > 0)
		snprintf(buf, size, "%lu h %02lu min", h, m);
	else if(m > 0)
		snprintf(buf, size, "%lu min %02lu s", m, s % 60);
	else
		snprintf(buf, size, "%lu s", s % 60);
}

void fmt_tenths(char *buf, int size, unsigned long tenths)
{
	snprintf(buf, size, "%lu%s%lu", tenths / 10, tk_dec_sep(), tenths % 10);
}

/* Sizes the way a Mac writes them: storage in decimal units, as Finder
*  does (a 32 MB volume is 32,000,000 bytes), and memory in binary ones, as
*  About This Mac and Activity Monitor do (64 MB of RAM is 64 MiB) -- with
*  the same "KB/MB/GB" on both, which is a Mac convention too. One decimal
*  place below 10 of a unit and none above, "Zero bytes" for nothing and
*  exact bytes below a kilobyte. */
static void size_in(char *buf, int size, unsigned long long bytes,
                    unsigned long base)
{
	static const char *const unit[] = { "KB", "MB", "GB", "TB" };
	unsigned long long div = base;
	unsigned long tenths;
	char num[24];
	int u = 0;

	if(bytes == 0)
	{
		snprintf(buf, size, "%s", word(STR_TK_ZERO_BYTES));
		return;
	}
	if(bytes < base)
	{
		snprintf(buf, size, word(STR_TK_BYTES), (unsigned long)bytes);
		return;
	}

	while(u < 3 && bytes >= div * base - div / 20)
	{
		div *= base;
		u++;
	}

	/* Rounded to tenths of the unit. */
	tenths = (unsigned long)((bytes * 10 + div / 2) / div);
	if(tenths >= 100)
		snprintf(num, sizeof num, "%lu", (tenths + 5) / 10);
	else
		fmt_tenths(num, sizeof num, tenths);
	snprintf(buf, size, "%s %s", num, unit[u]);
}

void fmt_size(char *buf, int size, unsigned long long bytes)
{
	size_in(buf, size, bytes, 1000);
}

void fmt_mem(char *buf, int size, unsigned long long bytes)
{
	size_in(buf, size, bytes, 1024);
}
