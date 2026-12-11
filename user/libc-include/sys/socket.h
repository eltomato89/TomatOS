/* TomatOS - <sys/socket.h>
*  Desc: BSD sockets, IPv4 and TCP, over the kernel's TCP stack.
*
*  newlib's generic target has no networking headers at all; this one and
*  its neighbours (<netinet/in.h>, <netinet/tcp.h>, <arpa/inet.h>,
*  <netdb.h>) describe what libtomatos implements on the v0.8 socket calls.
*
*  The values are Linux's, because that is what the kernel's ABI uses where
*  newlib has nothing (abi/tomatos/abi.h), and what ported code has been
*  tested against. They are written out here rather than taken from abi.h
*  so that a program's namespace gets the POSIX names and nothing else;
*  user/lib/tomatos/abi_check.c asserts at compile time that every one of
*  them equals its TOS_* counterpart, and that struct sockaddr_in has the
*  kernel's layout, so the library passes them through untranslated.
*
*  What there is: AF_INET, SOCK_STREAM, connect, send and recv, shutdown,
*  the socket options in abi.h, and the names of both ends. What there is
*  not yet: bind, listen and accept (reserved for the SSH milestone), UDP,
*  IPv6, Unix domain sockets. Those calls exist and fail with ENOSYS or
*  EAFNOSUPPORT, so code that has a fallback finds it.
*/
#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/uio.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _SOCKLEN_T_DECLARED
typedef __socklen_t socklen_t;
#define _SOCKLEN_T_DECLARED
#endif

/* 16 bits, as in Linux and in the kernel's tos_sockaddr_in -- not newlib's
*  8-bit __sa_family_t, which is the 4.4BSD layout with a length byte in
*  front that nothing here has. */
#ifndef _SA_FAMILY_T_DECLARED
typedef unsigned short sa_family_t;
#define _SA_FAMILY_T_DECLARED
#endif

struct sockaddr
{
	sa_family_t sa_family;
	char        sa_data[14];
};

/* Big enough and aligned enough for any address a socket call takes. */
struct sockaddr_storage
{
	sa_family_t   ss_family;
	char          __ss_pad[128 - sizeof(sa_family_t) - sizeof(unsigned long)];
	unsigned long __ss_align;
};

struct linger
{
	int l_onoff;
	int l_linger;
};

#define AF_UNSPEC      0
#define AF_UNIX        1
#define AF_LOCAL       AF_UNIX
#define AF_INET        2
#define AF_INET6      10
#define PF_UNSPEC      AF_UNSPEC
#define PF_UNIX        AF_UNIX
#define PF_LOCAL       AF_LOCAL
#define PF_INET        AF_INET
#define PF_INET6       AF_INET6

#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
/* Or'ed into socket()'s type. The kernel's values: O_NONBLOCK and
*  O_CLOEXEC themselves, so one test in the kernel serves both. */
#define SOCK_NONBLOCK  0x004000
#define SOCK_CLOEXEC   0x040000

#define SOL_SOCKET     1
#define SO_REUSEADDR   2
#define SO_TYPE        3
#define SO_ERROR       4
#define SO_BROADCAST   6
#define SO_SNDBUF      7
#define SO_RCVBUF      8
#define SO_KEEPALIVE   9
#define SO_LINGER     13
#define SO_RCVTIMEO   20
#define SO_SNDTIMEO   21

#define MSG_OOB        0x0001
#define MSG_PEEK       0x0002
#define MSG_DONTWAIT   0x0040
#define MSG_WAITALL    0x0100
#define MSG_NOSIGNAL   0x4000

#define SHUT_RD        0
#define SHUT_WR        1
#define SHUT_RDWR      2

#define SOMAXCONN    128

int     socket(int domain, int type, int protocol);
int     connect(int fd, const struct sockaddr *addr, socklen_t len);
int     bind(int fd, const struct sockaddr *addr, socklen_t len);
int     listen(int fd, int backlog);
int     accept(int fd, struct sockaddr *__restrict addr, socklen_t *__restrict len);
int     accept4(int fd, struct sockaddr *__restrict addr, socklen_t *__restrict len,
                int flags);
ssize_t send(int fd, const void *buf, size_t len, int flags);
ssize_t recv(int fd, void *buf, size_t len, int flags);
ssize_t sendto(int fd, const void *buf, size_t len, int flags,
               const struct sockaddr *to, socklen_t tolen);
ssize_t recvfrom(int fd, void *__restrict buf, size_t len, int flags,
                 struct sockaddr *__restrict from, socklen_t *__restrict fromlen);
int     shutdown(int fd, int how);
int     getsockopt(int fd, int level, int name, void *__restrict value,
                   socklen_t *__restrict len);
int     setsockopt(int fd, int level, int name, const void *value, socklen_t len);
int     getsockname(int fd, struct sockaddr *__restrict addr, socklen_t *__restrict len);
int     getpeername(int fd, struct sockaddr *__restrict addr, socklen_t *__restrict len);
int     socketpair(int domain, int type, int protocol, int fds[2]);

#ifdef __cplusplus
}
#endif

#endif
