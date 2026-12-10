/* TomatOS - libtomatos, every header together
*  Desc: Compile-only check that the overlay headers in user/libc-include
*        and newlib's own POSIX headers can all be included at once.
*
*  Each overlay is written against newlib's types and feature macros, and
*  some of them stand in front of a newlib header of the same name
*  (#include_next). A clash between two of them -- a type defined twice, a
*  macro with two values -- shows up only when a program includes both, and
*  a ported program includes most of them. This file includes all of them
*  in one translation unit, in an order that makes the overlays come both
*  before and after the newlib headers they depend on, so that the build
*  of libtomatos.a fails first. It defines nothing.
*/
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <termios.h>

#include <assert.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include <tomatos/abi.h>

/* A few things a ported program will certainly use, to prove they are
*  declared with the types they should have and not merely present. Types
*  only: nothing here refers to a symbol, so the object stays empty. */
#define DECLARED_AS(fn, type) \
	_Static_assert(__builtin_types_compatible_p(__typeof__(&fn), type), \
	               #fn " is not declared as " #type)

DECLARED_AS(poll, int (*)(struct pollfd *, nfds_t, int));
DECLARED_AS(select, int (*)(int, fd_set *, fd_set *, fd_set *, struct timeval *));
DECLARED_AS(clock_gettime, int (*)(clockid_t, struct timespec *));
DECLARED_AS(nanosleep, int (*)(const struct timespec *, struct timespec *));
DECLARED_AS(getline, ssize_t (*)(char **restrict, size_t *restrict, FILE *restrict));
DECLARED_AS(opendir, DIR *(*)(const char *));
DECLARED_AS(readdir, struct dirent *(*)(DIR *));
DECLARED_AS(tcgetattr, int (*)(int, struct termios *));
DECLARED_AS(getaddrinfo, int (*)(const char *restrict, const char *restrict,
                                 const struct addrinfo *restrict,
                                 struct addrinfo **restrict));
DECLARED_AS(connect, int (*)(int, const struct sockaddr *, socklen_t));
DECLARED_AS(inet_pton, int (*)(int, const char *restrict, void *restrict));
DECLARED_AS(writev, ssize_t (*)(int, const struct iovec *, int));
DECLARED_AS(uname, int (*)(struct utsname *));
DECLARED_AS(statvfs, int (*)(const char *restrict, struct statvfs *restrict));
DECLARED_AS(posix_spawnp, int (*)(pid_t *restrict, const char *restrict,
                                  const posix_spawn_file_actions_t *,
                                  const posix_spawnattr_t *restrict,
                                  char *const *restrict, char *const *restrict));
_Static_assert(FD_SETSIZE >= TOS_OPEN_MAX, "an fd_set holds every descriptor");
