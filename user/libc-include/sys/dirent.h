/* TomatOS - <sys/dirent.h>
*  Desc: The half of <dirent.h> newlib leaves to the operating system.
*
*  newlib's <dirent.h> declares opendir(), readdir() and the rest and then
*  includes this file for the two things only a system can say: what a
*  directory entry looks like and what a DIR is. Its own copy of this file
*  is a deliberate "#error <dirent.h> not supported", for targets without
*  directories. This one is found first because user/libc-include comes
*  before newlib's include directory in the programs' header search
*  (USER_CFLAGS in the Makefile).
*
*  The entry is the shape programs expect -- d_name, and d_type so that a
*  directory walk does not have to stat() every name to tell directories
*  from files -- and it is not the kernel's: readdir() in libtomatos copies
*  the kernel's own records into it, so the two can change independently.
*  d_name has room for 255 bytes and the terminator, the most a long file
*  name on FAT holds.
*
*  DIR is opaque: a program only ever holds a pointer to one.
*/
#ifndef _SYS_DIRENT_H
#define _SYS_DIRENT_H

#include <sys/features.h>
#include <sys/types.h>

#define __TOMATOS_NAME_MAX 255

struct dirent
{
	ino_t         d_ino;     /* nonzero; unique within a directory listing */
	unsigned char d_type;    /* DT_DIR, DT_REG, or DT_UNKNOWN              */
	char          d_name[__TOMATOS_NAME_MAX + 1];
};

/* Before <dirent.h>'s own fallback of 1024, which would be a lie here. */
#if __BSD_VISIBLE
#define MAXNAMLEN __TOMATOS_NAME_MAX
#endif

/* The values every BSD and Linux uses, which is what code that switches on
*  d_type was written against. TomatOS has directories and regular files;
*  the rest are defined so that such a switch compiles. */
#define _DIRENT_HAVE_D_TYPE
#if __MISC_VISIBLE || __POSIX_VISIBLE >= 202405
#define DT_UNKNOWN  0
#define DT_FIFO     1
#define DT_CHR      2
#define DT_DIR      4
#define DT_BLK      6
#define DT_REG      8
#define DT_LNK     10
#define DT_SOCK    12
#endif

typedef struct __tomatos_dir DIR;

#endif
