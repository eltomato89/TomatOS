/* TomatOS - User space runtime library, the parts a program may not need
*  Desc: The string and number functions beyond lib.c's.
*
*  lib.c is linked whole into every program, so it holds what every program
*  uses: startup, printf, the common string functions. These arrived with
*  ported code -- BearSSL, the HTTP client, URL parsing -- and go into an
*  archive (libc.a in the Makefile) together with malloc.c, which the linker
*  only takes from when a program calls something in it. "ls" does not grow
*  because a TLS library wanted strstr().
*
*  Plain, byte-at-a-time implementations. Nothing here is on a hot path; the
*  ones that are, memcpy() and friends, are in lib.c.
*/
#include "lib.h"
#include "ctype.h"
#include "limits.h"

void *memchr(const void *s, int c, size_t n)
{
	const unsigned char *p = (const unsigned char *)s;

	for(; n > 0; n--, p++)
		if(*p == (unsigned char)c)
			return (void *)p;

	return 0;
}

char *strrchr(const char *s, int c)
{
	const char *last = 0;

	for(;; s++)
	{
		if(*s == (char)c)
			last = s;
		if(*s == '\0')
			return (char *)last;
	}
}

/* The naive search: for each place the needle could start, compare. Quadratic
*  in the worst case, which a protocol header or a URL never comes near. */
char *strstr(const char *haystack, const char *needle)
{
	size_t n;

	n = strlen(needle);
	if(n == 0)
		return (char *)haystack;

	for(; *haystack != '\0'; haystack++)
		if(*haystack == *needle && strncmp(haystack, needle, n) == 0)
			return (char *)haystack;

	return 0;
}

int strncasecmp(const char *a, const char *b, size_t n)
{
	int ca;
	int cb;

	for(; n > 0; n--, a++, b++)
	{
		ca = tolower((unsigned char)*a);
		cb = tolower((unsigned char)*b);
		if(ca != cb)
			return ca - cb;
		if(ca == '\0')
			return 0;
	}

	return 0;
}

int strcasecmp(const char *a, const char *b)
{
	return strncasecmp(a, b, (size_t)-1);
}

int abs(int v)
{
	return v < 0 ? -v : v;
}

long labs(long v)
{
	return v < 0 ? -v : v;
}

/* The value of one digit in any base up to 36, or 36 for "not a digit". */
static int digit_value(int c)
{
	if(isdigit(c)) return c - '0';
	if(c >= 'a' && c <= 'z') return c - 'a' + 10;
	if(c >= 'A' && c <= 'Z') return c - 'A' + 10;
	return 36;
}

/* The shared part of strtoul() and strtol(): whitespace, sign, base prefix,
*  digits. Saturates at ULONG_MAX rather than wrapping and says so through
*  *overflow, and reports through *negative whether a minus sign was read.
*  *end is where parsing stopped --
*  the start of the string when there was no number at all, as the standard
*  says, so a caller can tell "0" from nothing. */
static unsigned long parse_ulong(const char *s, char **end, int base,
                                 int *negative, int *overflow)
{
	const char *p = s;
	const char *digits;
	unsigned long v = 0;
	unsigned long limit;
	int d;

	*negative = 0;
	*overflow = 0;

	if(base != 0 && (base < 2 || base > 36))
	{
		if(end) *end = (char *)s;
		return 0;
	}

	while(isspace((unsigned char)*p))
		p++;

	if(*p == '+' || *p == '-')
	{
		*negative = (*p == '-');
		p++;
	}

	if((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')
	   && digit_value((unsigned char)p[2]) < 16)
	{
		p += 2;
		base = 16;
	}
	else if(base == 0)
	{
		base = (p[0] == '0') ? 8 : 10;
	}

	digits = p;
	limit = ULONG_MAX / (unsigned long)base;

	for(;; p++)
	{
		d = digit_value((unsigned char)*p);
		if(d >= base)
			break;

		if(v > limit || (v == limit && (unsigned long)d > ULONG_MAX % (unsigned long)base))
			*overflow = 1;
		else
			v = v * (unsigned long)base + (unsigned long)d;
	}

	if(p == digits)
	{
		/* No digits: nothing was parsed, not even the sign. */
		if(end) *end = (char *)s;
		*negative = 0;
		return 0;
	}

	if(end) *end = (char *)p;
	return *overflow ? ULONG_MAX : v;
}

unsigned long strtoul(const char *s, char **end, int base)
{
	unsigned long v;
	int negative;
	int overflow;

	v = parse_ulong(s, end, base, &negative, &overflow);

	/* The standard's odd rule: "-1" is ULONG_MAX, a negated unsigned. A
	*  magnitude that did not fit is ULONG_MAX either way. */
	if(overflow)
		return ULONG_MAX;
	return negative ? 0UL - v : v;
}

long strtol(const char *s, char **end, int base)
{
	unsigned long v;
	int negative;
	int overflow;

	v = parse_ulong(s, end, base, &negative, &overflow);

	if(negative)
	{
		if(v > (unsigned long)LONG_MAX + 1UL)
			return LONG_MIN;
		return (long)(0UL - v);
	}

	if(v > (unsigned long)LONG_MAX)
		return LONG_MAX;
	return (long)v;
}
