/* TomatOS - <sys/utsname.h>
*  Desc: uname(): what system this is.
*
*  sysname "TomatOS", machine "i686", release and version the kernel's own
*  version and build date (the same two the boot banner prints), nodename
*  "tomatos" -- there is no host name to set yet. The field size is
*  Linux's, so code that copies these into buffers of that size is right.
*/
#ifndef _SYS_UTSNAME_H
#define _SYS_UTSNAME_H

#include <sys/cdefs.h>

#ifdef __cplusplus
extern "C" {
#endif

#define _UTSNAME_LENGTH 65

struct utsname
{
	char sysname[_UTSNAME_LENGTH];
	char nodename[_UTSNAME_LENGTH];
	char release[_UTSNAME_LENGTH];
	char version[_UTSNAME_LENGTH];
	char machine[_UTSNAME_LENGTH];
};

int uname(struct utsname *out);

#ifdef __cplusplus
}
#endif

#endif
