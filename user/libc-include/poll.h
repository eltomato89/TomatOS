/* TomatOS - <poll.h>
*  Desc: poll(), waiting for any of several descriptors.
*
*  newlib has no poll.h. The kernel's poll() (abi/tomatos/abi.h) takes an
*  array of exactly this structure with Linux's event bits, so libtomatos
*  passes it through; abi_check.c asserts the layout and the values. The
*  kernel answers POLLIN, POLLOUT, POLLERR, POLLHUP and POLLNVAL; the
*  RDNORM and WRNORM spellings are folded into POLLIN and POLLOUT by the
*  library, and the BAND ones never become ready.
*
*  select(), in newlib's <sys/select.h>, is built on this.
*/
#ifndef _POLL_H
#define _POLL_H

#include <sys/cdefs.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int nfds_t;

struct pollfd
{
	int   fd;
	short events;
	short revents;
};

#define POLLIN      0x0001
#define POLLPRI     0x0002
#define POLLOUT     0x0004
#define POLLERR     0x0008
#define POLLHUP     0x0010
#define POLLNVAL    0x0020
#define POLLRDNORM  0x0040
#define POLLRDBAND  0x0080
#define POLLWRNORM  0x0100
#define POLLWRBAND  0x0200

int poll(struct pollfd *fds, nfds_t count, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif
