/* TomatOS - libtomatos, odds and ends of the C library
*  Desc: getline() and getdelim() under their POSIX names.
*
*  newlib implements both and exports them only as __getline and
*  __getdelim; the plain names are left to the system's library because on
*  some targets they would collide with what the system already has. On
*  TomatOS nothing else defines them, and ported code calls them by the
*  POSIX name, so these pass through. Declared in user/libc-include/stdio.h.
*/
#include <stdio.h>

ssize_t getdelim(char **restrict line, size_t *restrict size, int delim,
                 FILE *restrict stream)
{
	return __getdelim(line, size, delim, stream);
}

ssize_t getline(char **restrict line, size_t *restrict size, FILE *restrict stream)
{
	return __getline(line, size, stream);
}
