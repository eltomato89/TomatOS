/* TomatOS - <utmp.h>
*  Desc: login_tty(), the one thing from it a program here may want.
*
*  There is no login record: TomatOS has one user, and nothing to log.
*/
#ifndef _UTMP_H
#define _UTMP_H

#include <sys/cdefs.h>

#ifdef __cplusplus
extern "C" {
#endif

int login_tty(int fd);

#ifdef __cplusplus
}
#endif

#endif
