/* TomatOS - <stddef.h> for user programs
*
*  User programs are built -nostdinc: nothing from the build host's C library
*  and nothing from src/ may leak in. That kept the user world small and
*  honest, and it also meant that code written elsewhere -- which starts with
*  #include <stddef.h> as a matter of course -- did not compile here at all.
*  This and its siblings in this directory (stdint.h, limits.h, string.h,
*  stdlib.h, ctype.h) are the answer: the standard names, defined from what
*  the compiler itself predefines, so they cannot disagree with it.
*
*  Not the whole standard library and not meant to become it. What is here is
*  what ported code actually reaches for -- BearSSL, for the first -- and a
*  name that is missing is a compile error that says so, which is better than
*  a definition nobody checked.
*/
#ifndef __USER_STDDEF_H
#define __USER_STDDEF_H

/* __SIZE_TYPE__ is what the compiler itself believes size_t to be, which on
*  this 32-bit target is "unsigned int". Spelling it this way rather than
*  hard coding "unsigned int" matters for one specific reason: GCC knows the
*  prototypes of strlen(), memcpy() and the rest even under -fno-builtin, and
*  warns when a declaration disagrees with them. Taking the type from the
*  compiler means the declarations cannot disagree. */
typedef __SIZE_TYPE__    size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;

#ifndef NULL
#define NULL ((void *)0)
#endif

#define offsetof(type, member) __builtin_offsetof(type, member)

#endif
