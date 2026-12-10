/* TomatOS - <sys/uio.h>
*  Desc: Scatter and gather I/O: readv() and writev().
*
*  The kernel moves one buffer per call; libtomatos does the rest.
*  writev() gathers into one buffer and makes one write(), so that what one
*  writev() sends to a socket or the console is not interleaved with
*  anybody else's output; readv() reads into each buffer in turn until one
*  comes back short.
*/
#ifndef _SYS_UIO_H
#define _SYS_UIO_H

#include <sys/cdefs.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct iovec
{
	void   *iov_base;
	size_t  iov_len;
};

ssize_t readv(int fd, const struct iovec *iov, int count);
ssize_t writev(int fd, const struct iovec *iov, int count);

#ifdef __cplusplus
}
#endif

#endif
