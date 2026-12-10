/* TomatOS - <ctype.h> for user programs
*
*  ASCII character classes, as inline functions. There is no locale: a byte
*  above 127 is in no class, which is the right answer for UTF-8 text, where
*  such a byte is part of a character and not a character. The argument is an
*  int holding an unsigned char value or EOF (-1), as in the standard; a
*  negative char passed straight in is simply in no class rather than an
*  out-of-bounds table read, because there is no table.
*/
#ifndef __USER_CTYPE_H
#define __USER_CTYPE_H

static __inline__ int isdigit(int c)  { return c >= '0' && c <= '9'; }
static __inline__ int isupper(int c)  { return c >= 'A' && c <= 'Z'; }
static __inline__ int islower(int c)  { return c >= 'a' && c <= 'z'; }
static __inline__ int isalpha(int c)  { return isupper(c) || islower(c); }
static __inline__ int isalnum(int c)  { return isalpha(c) || isdigit(c); }
static __inline__ int isxdigit(int c)
{
	return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
static __inline__ int isspace(int c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' ||
	       c == '\r';
}
static __inline__ int iscntrl(int c)  { return (c >= 0 && c < 32) || c == 127; }
static __inline__ int isprint(int c)  { return c >= 32 && c < 127; }
static __inline__ int isgraph(int c)  { return c > 32 && c < 127; }
static __inline__ int ispunct(int c)  { return isgraph(c) && !isalnum(c); }

static __inline__ int tolower(int c)  { return isupper(c) ? c + ('a' - 'A') : c; }
static __inline__ int toupper(int c)  { return islower(c) ? c - ('a' - 'A') : c; }

#endif
