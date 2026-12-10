/* TomatOS - libtomatos, IPv4 addresses as text
*  Desc: inet_pton(), inet_ntop(), and the older inet_aton(), inet_addr()
*        and inet_ntoa().
*
*  Pure library code, no kernel involved. The two families differ in what
*  they accept, and the difference matters for security-minded callers:
*  inet_pton() takes exactly four decimal numbers 0..255, which is what
*  POSIX specifies; inet_aton() takes the 4.2BSD forms as well -- fewer
*  parts ("10.1" is 10.0.0.1), and octal and hex numbers ("0x7f.1") --
*  because that is what code calling it expects.
*/
#include <arpa/inet.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "tomatos.h"

static int pton4(const char *s, uint8_t out[4])
{
	int part = 0;

	while(part < 4)
	{
		unsigned v = 0;
		int digits = 0;

		while(*s >= '0' && *s <= '9')
		{
			/* No leading zeros: "010" is ambiguous (octal to some), and
			*  POSIX's inet_pton() rejects it. */
			if(digits == 1 && v == 0) return 0;
			v = v * 10 + (unsigned)(*s - '0');
			if(v > 255) return 0;
			digits++;
			s++;
		}
		if(digits == 0) return 0;
		out[part++] = (uint8_t)v;
		if(part < 4)
		{
			if(*s != '.') return 0;
			s++;
		}
	}
	return *s == '\0';
}

int inet_pton(int family, const char *restrict src, void *restrict dst)
{
	uint8_t a[4];

	if(family != AF_INET)
	{
		errno = EAFNOSUPPORT;
		return -1;
	}
	if(!pton4(src, a)) return 0;
	memcpy(dst, a, 4);
	return 1;
}

const char *inet_ntop(int family, const void *restrict src,
                      char *restrict dst, socklen_t size)
{
	const uint8_t *a = src;
	char tmp[INET_ADDRSTRLEN];
	int n;

	if(family != AF_INET)
	{
		errno = EAFNOSUPPORT;
		return 0;
	}
	n = snprintf(tmp, sizeof tmp, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
	if(n < 0 || (socklen_t)n >= size)
	{
		errno = ENOSPC;
		return 0;
	}
	memcpy(dst, tmp, (size_t)n + 1);
	return dst;
}

/* One number of the 4.2BSD syntax: decimal, 0-octal or 0x-hex. */
static int aton_number(const char **sp, uint32_t *out)
{
	const char *s = *sp;
	uint32_t v = 0;
	int base = 10, digits = 0;

	if(s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
	{
		base = 16;
		s += 2;
	}
	else if(s[0] == '0')
	{
		base = 8;
	}

	for(;; s++)
	{
		int d;

		if(*s >= '0' && *s <= '9') d = *s - '0';
		else if(base == 16 && *s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
		else if(base == 16 && *s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
		else break;
		if(d >= base) return 0;
		if(v > (UINT32_MAX - (uint32_t)d) / (uint32_t)base) return 0;
		v = v * (uint32_t)base + (uint32_t)d;
		digits++;
	}
	if(digits == 0 && base != 8) return 0;
	*out = v;
	*sp = s;
	return 1;
}

int inet_aton(const char *text, struct in_addr *out)
{
	uint32_t part[4];
	uint32_t addr;
	int n = 0;

	for(;;)
	{
		if(n == 4 || !aton_number(&text, &part[n])) return 0;
		n++;
		if(*text != '.') break;
		text++;
	}
	if(*text != '\0') return 0;

	/* The last part fills all the bytes the earlier ones left. */
	switch(n)
	{
	case 1:
		addr = part[0];
		break;
	case 2:
		if(part[0] > 0xff || part[1] > 0xffffff) return 0;
		addr = part[0] << 24 | part[1];
		break;
	case 3:
		if(part[0] > 0xff || part[1] > 0xff || part[2] > 0xffff) return 0;
		addr = part[0] << 24 | part[1] << 16 | part[2];
		break;
	default:
		if(part[0] > 0xff || part[1] > 0xff || part[2] > 0xff || part[3] > 0xff)
			return 0;
		addr = part[0] << 24 | part[1] << 16 | part[2] << 8 | part[3];
		break;
	}
	if(out != 0) out->s_addr = htonl(addr);
	return 1;
}

in_addr_t inet_addr(const char *text)
{
	struct in_addr a;

	return inet_aton(text, &a) ? a.s_addr : INADDR_NONE;
}

/* A static buffer, overwritten by the next call, as it always was. */
char *inet_ntoa(struct in_addr addr)
{
	static char buf[INET_ADDRSTRLEN];

	inet_ntop(AF_INET, &addr, buf, sizeof buf);
	return buf;
}
