/* TomatOS - libtomatos, sockets
*  Desc: The BSD socket calls over the kernel's TCP, and readv()/writev().
*
*  A socket is a descriptor like any other: read(), write(), close() and
*  poll() work on it unchanged. What is here is the socket-specific half.
*  The kernel's constants are Linux's and its address is struct
*  sockaddr_in byte for byte (abi_check.c), so most of this passes through;
*  the work is in checking the address the caller hands in -- the kernel
*  takes exactly one shape -- and in copying names out the way POSIX says,
*  truncated to the caller's buffer with the full length reported.
*/
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "tomatos.h"

int socket(int domain, int type, int protocol)
{
	return __tomatos_ret(tos_socket(domain, type, protocol));
}

int connect(int fd, const struct sockaddr *addr, socklen_t len)
{
	if(addr == 0) return __tomatos_fail(EFAULT);
	if(len < sizeof(struct sockaddr_in)) return __tomatos_fail(EINVAL);
	if(addr->sa_family != AF_INET) return __tomatos_fail(EAFNOSUPPORT);
	return __tomatos_ret(tos_connect(fd, (const tos_sockaddr_in *)(const void *)addr,
	                                 sizeof(tos_sockaddr_in)));
}

/* The address is checked as connect() checks it: one family, one shape. */
int bind(int fd, const struct sockaddr *addr, socklen_t len)
{
	if(addr == 0) return __tomatos_fail(EFAULT);
	if(len < sizeof(struct sockaddr_in)) return __tomatos_fail(EINVAL);
	if(addr->sa_family != AF_INET) return __tomatos_fail(EAFNOSUPPORT);
	return __tomatos_ret(tos_bind(fd, (const tos_sockaddr_in *)(const void *)addr,
	                              sizeof(tos_sockaddr_in)));
}

/* A backlog above TOS_LISTEN_MAX is clipped by the kernel, as POSIX allows;
*  a negative one means the smallest. */
int listen(int fd, int backlog)
{
	if(backlog < 0) backlog = 0;
	return __tomatos_ret(tos_listen(fd, backlog));
}

/* The peer's address is copied out the way getpeername() does it:
*  truncated to the caller's buffer, the full length reported. */
int accept4(int fd, struct sockaddr *restrict addr, socklen_t *restrict len,
            int flags)
{
	tos_sockaddr_in peer;
	uint32_t plen = sizeof(peer);
	int r;

	if((flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) != 0)
		return __tomatos_fail(EINVAL);
	if(addr != 0 && len == 0) return __tomatos_fail(EFAULT);

	r = tos_accept(fd, addr ? &peer : 0, addr ? &plen : 0, flags);
	if(r < 0) return __tomatos_fail(-r);
	if(addr != 0)
	{
		memcpy(addr, &peer, *len < plen ? *len : plen);
		*len = plen;
	}
	return r;
}

int accept(int fd, struct sockaddr *restrict addr, socklen_t *restrict len)
{
	return accept4(fd, addr, len, 0);
}

/* No Unix domain sockets to make a pair of. */
int socketpair(int domain, int type, int protocol, int fds[2])
{
	(void)domain;
	(void)type;
	(void)protocol;
	(void)fds;
	return __tomatos_fail(EAFNOSUPPORT);
}

ssize_t send(int fd, const void *buf, size_t len, int flags)
{
	if(len > TOS_IO_MAX) len = TOS_IO_MAX;
	return __tomatos_ret(tos_send(fd, buf, (uint32_t)len, flags));
}

ssize_t recv(int fd, void *buf, size_t len, int flags)
{
	if(len > TOS_IO_MAX) len = TOS_IO_MAX;
	return __tomatos_ret(tos_recv(fd, buf, (uint32_t)len, flags));
}

/* Every socket there is is a connected TCP stream, so a destination is
*  one too many -- EISCONN, as POSIX has it for that case. */
ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *to, socklen_t tolen)
{
	(void)tolen;
	if(to != 0) return __tomatos_fail(EISCONN);
	return send(fd, buf, len, flags);
}

ssize_t recvfrom(int fd, void *restrict buf, size_t len, int flags,
                 struct sockaddr *restrict from, socklen_t *restrict fromlen)
{
	ssize_t got = recv(fd, buf, len, flags);

	if(got >= 0 && from != 0 && fromlen != 0)
	{
		int err = errno;

		if(getpeername(fd, from, fromlen) != 0) *fromlen = 0;
		errno = err;
	}
	return got;
}

int shutdown(int fd, int how)
{
	return __tomatos_ret(tos_shutdown(fd, how));
}

int getsockopt(int fd, int level, int name, void *restrict value,
               socklen_t *restrict len)
{
	return __tomatos_ret(tos_getsockopt(fd, level, name, value, (uint32_t *)len));
}

int setsockopt(int fd, int level, int name, const void *value, socklen_t len)
{
	return __tomatos_ret(tos_setsockopt(fd, level, name, value, (uint32_t)len));
}

/* POSIX: as much of the address as fits, and the length of the whole. */
static int sockname(int fd, int which, struct sockaddr *restrict addr,
                    socklen_t *restrict len)
{
	tos_sockaddr_in a;
	uint32_t alen = sizeof a;
	int r;

	if(addr == 0 || len == 0) return __tomatos_fail(EFAULT);
	r = tos_sockname(fd, which, &a, &alen);
	if(r < 0) return __tomatos_ret(r);

	memcpy(addr, &a, *len < sizeof a ? *len : sizeof a);
	*len = sizeof a;
	return 0;
}

int getsockname(int fd, struct sockaddr *restrict addr, socklen_t *restrict len)
{
	return sockname(fd, TOS_SOCKNAME_LOCAL, addr, len);
}

int getpeername(int fd, struct sockaddr *restrict addr, socklen_t *restrict len)
{
	return sockname(fd, TOS_SOCKNAME_PEER, addr, len);
}

/* For code that takes the address of one; the header's macros are what a
*  plain call uses. */
#undef htonl
#undef htons
#undef ntohl
#undef ntohs
uint32_t htonl(uint32_t x) { return __builtin_bswap32(x); }
uint16_t htons(uint16_t x) { return __builtin_bswap16(x); }
uint32_t ntohl(uint32_t x) { return __builtin_bswap32(x); }
uint16_t ntohs(uint16_t x) { return __builtin_bswap16(x); }

/* ------------------------------------------------------------------ */
/* readv and writev                                                    */
/* ------------------------------------------------------------------ */

static int iov_total(const struct iovec *iov, int count, size_t *total)
{
	size_t sum = 0;
	int i;

	if(count < 0 || count > IOV_MAX) return __tomatos_fail(EINVAL);
	for(i = 0; i < count; i++)
	{
		if(iov[i].iov_len > (size_t)INT_MAX - sum) return __tomatos_fail(EINVAL);
		sum += iov[i].iov_len;
	}
	*total = sum;
	return 0;
}

/* Gathered into one buffer and written with one write(), so that the
*  pieces arrive together -- which is the point of writev() over a loop of
*  write()s, for a protocol header and its body on a socket especially. If
*  there is no memory for the buffer, the pieces go one at a time. */
ssize_t writev(int fd, const struct iovec *iov, int count)
{
	char small[512];
	char *buf;
	size_t total, at = 0;
	ssize_t r;
	int i;

	if(iov_total(iov, count, &total) != 0) return -1;
	if(count == 1) return write(fd, iov[0].iov_base, iov[0].iov_len);

	buf = total <= sizeof small ? small : malloc(total);
	if(buf == 0)
	{
		ssize_t done = 0;

		for(i = 0; i < count; i++)
		{
			r = write(fd, iov[i].iov_base, iov[i].iov_len);
			if(r < 0) return done > 0 ? done : -1;
			done += r;
			if((size_t)r < iov[i].iov_len) break;
		}
		return done;
	}

	for(i = 0; i < count; i++)
	{
		memcpy(buf + at, iov[i].iov_base, iov[i].iov_len);
		at += iov[i].iov_len;
	}
	r = write(fd, buf, total);
	if(buf != small)
	{
		int err = errno;

		free(buf);
		errno = err;
	}
	return r;
}

/* Into each buffer in turn, stopping at the first short read: whatever
*  comes after it would have to wait for more data, and readv() does not
*  wait twice. */
ssize_t readv(int fd, const struct iovec *iov, int count)
{
	size_t total;
	ssize_t done = 0, r;
	int i;

	if(iov_total(iov, count, &total) != 0) return -1;
	for(i = 0; i < count; i++)
	{
		if(iov[i].iov_len == 0) continue;
		r = read(fd, iov[i].iov_base, iov[i].iov_len);
		if(r < 0) return done > 0 ? done : -1;
		done += r;
		if((size_t)r < iov[i].iov_len) break;
	}
	return done;
}
