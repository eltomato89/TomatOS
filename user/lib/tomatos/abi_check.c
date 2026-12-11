/* TomatOS - libtomatos, the ABI held against the C library
*  Desc: Compile-time proof that newlib's constants and libtomatos's overlay
*        headers agree with the kernel's ABI.
*
*  libtomatos passes errno values, open() flags, st_mode bits, poll events,
*  socket options and the termios and sockaddr_in structures to and from
*  the kernel WITHOUT translating them. That is safe only because
*  abi/tomatos/abi.h chose newlib's values where newlib has them, and the
*  overlay headers in user/libc-include chose the ABI's (Linux's) where
*  newlib has none. Each pair is written down twice, in two places, by two
*  people at two times; this file is where the two copies are compared, so
*  that a renumbering on either side is a build failure here and not a
*  program that opens a file for writing when it asked to append.
*
*  Nothing in it is code. The object it compiles to is empty and is not
*  linked into anything a program uses -- libtomatos.a holds it, but no
*  symbol refers to it.
*/
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <tomatos/abi.h>

#define SAME(name) _Static_assert((name) == (TOS_##name), \
                                  #name " differs from TOS_" #name)

#define SAME_FIELD(ours, theirs, a, b) \
	_Static_assert(offsetof(ours, a) == offsetof(theirs, b) && \
	               sizeof(((ours *)0)->a) == sizeof(((theirs *)0)->b), \
	               #ours "." #a " does not sit where " #theirs "." #b " does")

/* errno: newlib's <errno.h> */
SAME(EPERM);
SAME(ENOENT);
SAME(ESRCH);
SAME(EINTR);
SAME(EIO);
SAME(ENXIO);
SAME(E2BIG);
SAME(ENOEXEC);
SAME(EBADF);
SAME(ECHILD);
SAME(EAGAIN);
SAME(ENOMEM);
SAME(EACCES);
SAME(EFAULT);
SAME(EBUSY);
SAME(EEXIST);
SAME(EXDEV);
SAME(ENODEV);
SAME(ENOTDIR);
SAME(EISDIR);
SAME(EINVAL);
SAME(ENFILE);
SAME(EMFILE);
SAME(ENOTTY);
SAME(EFBIG);
SAME(ENOSPC);
SAME(ESPIPE);
SAME(EROFS);
SAME(EMLINK);
SAME(EPIPE);
SAME(ERANGE);
SAME(ENOSYS);
SAME(ENOTEMPTY);
SAME(ENAMETOOLONG);
SAME(ELOOP);
SAME(EOPNOTSUPP);
SAME(ECONNRESET);
SAME(ENOBUFS);
SAME(EAFNOSUPPORT);
SAME(EPROTOTYPE);
SAME(ENOTSOCK);
SAME(ENOPROTOOPT);
SAME(ECONNREFUSED);
SAME(EADDRINUSE);
SAME(ECONNABORTED);
SAME(ENETUNREACH);
SAME(ENETDOWN);
SAME(ETIMEDOUT);
SAME(EHOSTUNREACH);
SAME(EINPROGRESS);
SAME(EALREADY);
SAME(EDESTADDRREQ);
SAME(EMSGSIZE);
SAME(EPROTONOSUPPORT);
SAME(EADDRNOTAVAIL);
SAME(ENETRESET);
SAME(EISCONN);
SAME(ENOTCONN);
SAME(ENOTSUP);
SAME(EILSEQ);
SAME(EOVERFLOW);

/* open(): newlib's <fcntl.h> */
SAME(O_RDONLY);
SAME(O_WRONLY);
SAME(O_RDWR);
SAME(O_ACCMODE);
SAME(O_APPEND);
SAME(O_CREAT);
SAME(O_TRUNC);
SAME(O_EXCL);
SAME(O_SYNC);
SAME(O_NONBLOCK);
SAME(O_NOCTTY);
SAME(O_CLOEXEC);
SAME(O_NOFOLLOW);
SAME(O_DIRECTORY);

/* st_mode: newlib's <sys/stat.h> */
SAME(S_IFMT);
SAME(S_IFIFO);
SAME(S_IFCHR);
SAME(S_IFDIR);
SAME(S_IFREG);
SAME(S_IFLNK);
SAME(S_IFSOCK);

/* fcntl() and lseek() */
SAME(F_DUPFD);
SAME(F_GETFD);
SAME(F_SETFD);
SAME(F_GETFL);
SAME(F_SETFL);
SAME(F_DUPFD_CLOEXEC);
SAME(FD_CLOEXEC);
SAME(SEEK_SET);
SAME(SEEK_CUR);
SAME(SEEK_END);

/* d_type: user/libc-include/sys/dirent.h */
SAME(DT_UNKNOWN);
SAME(DT_FIFO);
SAME(DT_CHR);
SAME(DT_DIR);
SAME(DT_REG);
SAME(DT_LNK);
SAME(DT_SOCK);

/* the clocks: newlib's <time.h>, CLOCK_MONOTONIC from the overlay */
SAME(CLOCK_REALTIME);
SAME(CLOCK_MONOTONIC);

/* signals and waitpid(): newlib's <signal.h> and <sys/wait.h> */
SAME(SIGHUP);
SAME(SIGINT);
SAME(SIGQUIT);
SAME(SIGILL);
SAME(SIGTRAP);
SAME(SIGABRT);
SAME(SIGFPE);
SAME(SIGKILL);
SAME(SIGSEGV);
SAME(SIGPIPE);
SAME(SIGALRM);
SAME(SIGTERM);
SAME(WNOHANG);

/* poll(): user/libc-include/poll.h */
SAME(POLLIN);
SAME(POLLPRI);
SAME(POLLOUT);
SAME(POLLERR);
SAME(POLLHUP);
SAME(POLLNVAL);

/* ioctl(): user/libc-include/sys/ioctl.h */
SAME(TCGETS);
SAME(TCSETS);
SAME(TCSETSW);
SAME(TCSETSF);
SAME(TIOCGWINSZ);
SAME(FIONREAD);
SAME(FIONBIO);

/* termios: user/libc-include/sys/termios.h */
SAME(NCCS);
SAME(BRKINT);
SAME(INPCK);
SAME(ISTRIP);
SAME(INLCR);
SAME(IGNCR);
SAME(ICRNL);
SAME(IXON);
SAME(OPOST);
SAME(ONLCR);
SAME(CS8);
SAME(CREAD);
SAME(CLOCAL);
SAME(ISIG);
SAME(ICANON);
SAME(ECHO);
SAME(ECHOE);
SAME(ECHOK);
SAME(ECHONL);
SAME(IEXTEN);
SAME(NOFLSH);
SAME(VINTR);
SAME(VQUIT);
SAME(VERASE);
SAME(VKILL);
SAME(VEOF);
SAME(VTIME);
SAME(VMIN);
SAME(VSTART);
SAME(VSTOP);
SAME(VSUSP);
SAME(VEOL);
SAME(VWERASE);

/* sockets: user/libc-include/sys/socket.h, netinet/in.h, netinet/tcp.h */
SAME(AF_INET);
SAME(SOCK_STREAM);
SAME(SOCK_DGRAM);
SAME(SOCK_NONBLOCK);
SAME(SOCK_CLOEXEC);
SAME(SOL_SOCKET);
SAME(SO_REUSEADDR);
SAME(SO_ERROR);
SAME(SO_SNDBUF);
SAME(SO_RCVBUF);
SAME(SO_KEEPALIVE);
SAME(IPPROTO_TCP);
SAME(TCP_NODELAY);
SAME(SHUT_RD);
SAME(SHUT_WR);
SAME(SHUT_RDWR);
SAME(MSG_PEEK);
SAME(MSG_DONTWAIT);
SAME(MSG_NOSIGNAL);
/* What waitpid() stores, decoded by newlib's macros. */
_Static_assert(WIFEXITED(TOS_W_EXITCODE(3)) && WEXITSTATUS(TOS_W_EXITCODE(3)) == 3,
               "newlib's WEXITSTATUS does not decode the kernel's exit status");
_Static_assert(WIFSIGNALED(TOS_W_SIGNALED(9)) && WTERMSIG(TOS_W_SIGNALED(9)) == 9,
               "newlib's WTERMSIG does not decode the kernel's signal status");

/* The structures handed to the kernel as they are. */
_Static_assert(sizeof(struct pollfd) == sizeof(tos_pollfd), "struct pollfd");
SAME_FIELD(struct pollfd, tos_pollfd, fd, fd);
SAME_FIELD(struct pollfd, tos_pollfd, events, events);
SAME_FIELD(struct pollfd, tos_pollfd, revents, revents);

_Static_assert(sizeof(struct termios) == sizeof(tos_termios), "struct termios");
SAME_FIELD(struct termios, tos_termios, c_iflag, iflag);
SAME_FIELD(struct termios, tos_termios, c_oflag, oflag);
SAME_FIELD(struct termios, tos_termios, c_cflag, cflag);
SAME_FIELD(struct termios, tos_termios, c_lflag, lflag);
SAME_FIELD(struct termios, tos_termios, c_cc, cc);
SAME_FIELD(struct termios, tos_termios, c_ispeed, ispeed);
SAME_FIELD(struct termios, tos_termios, c_ospeed, ospeed);

_Static_assert(sizeof(struct winsize) == sizeof(tos_winsize), "struct winsize");
SAME_FIELD(struct winsize, tos_winsize, ws_row, rows);
SAME_FIELD(struct winsize, tos_winsize, ws_col, cols);
SAME_FIELD(struct winsize, tos_winsize, ws_xpixel, xpixel);
SAME_FIELD(struct winsize, tos_winsize, ws_ypixel, ypixel);

_Static_assert(sizeof(struct sockaddr_in) == sizeof(tos_sockaddr_in), "struct sockaddr_in");
SAME_FIELD(struct sockaddr_in, tos_sockaddr_in, sin_family, family);
SAME_FIELD(struct sockaddr_in, tos_sockaddr_in, sin_port, port);
SAME_FIELD(struct sockaddr_in, tos_sockaddr_in, sin_addr, addr);
SAME_FIELD(struct sockaddr_in, tos_sockaddr_in, sin_zero, zero);
_Static_assert(offsetof(struct sockaddr, sa_family) == offsetof(tos_sockaddr_in, family) &&
               sizeof(((struct sockaddr *)0)->sa_family) == sizeof(((tos_sockaddr_in *)0)->family),
               "struct sockaddr's family is not where the kernel looks");

/* Not passed through but copied: these only have to hold what the kernel
*  hands over. */
_Static_assert(sizeof(((struct dirent *)0)->d_name) >= TOS_NAME_MAX + 1, "d_name");
_Static_assert(PATH_MAX >= TOS_PATH_MAX, "PATH_MAX");
_Static_assert(sizeof(time_t) == sizeof(((tos_timespec *)0)->sec), "time_t");

/* The kinfo and kctl records are fixed in size: a program built against
*  one kernel reads another's, and the sizes in abi.h's comments are what
*  a reader of that file sizes things by. Checked here so that a field
*  added without a word fails the build instead of the comment. */
_Static_assert(sizeof(tos_ki_task) == 64, "tos_ki_task");
_Static_assert(sizeof(tos_ki_mem) == 32, "tos_ki_mem");
_Static_assert(sizeof(tos_ki_block) == 72, "tos_ki_block");
_Static_assert(sizeof(tos_ki_pci) == 40, "tos_ki_pci");
_Static_assert(sizeof(tos_ki_usb_hc) == 20, "tos_ki_usb_hc");
_Static_assert(sizeof(tos_ki_usb_dev) == 68, "tos_ki_usb_dev");
_Static_assert(sizeof(tos_ki_netif) == 80, "tos_ki_netif");
_Static_assert(sizeof(tos_ki_netstat) == 64, "tos_ki_netstat");
_Static_assert(sizeof(tos_ki_arp) == 16, "tos_ki_arp");
_Static_assert(sizeof(tos_ki_tcp) == 32, "tos_ki_tcp");
_Static_assert(sizeof(tos_ki_dns) == 72, "tos_ki_dns");
_Static_assert(sizeof(tos_ki_dhcp) == 32, "tos_ki_dhcp");
_Static_assert(sizeof(tos_ki_mouse) == 32, "tos_ki_mouse");
_Static_assert(sizeof(tos_ki_fb) == 32, "tos_ki_fb");
_Static_assert(sizeof(tos_ki_system) == 192, "tos_ki_system");
_Static_assert(sizeof(tos_kc_net) == 32, "tos_kc_net");
_Static_assert(sizeof(tos_icmp_echo) == 32, "tos_icmp_echo");

/* v0.10: the spawn options grew at their end -- the kernel reads the first
*  16 bytes from every caller and the rest only with TOS_SPAWN_PGROUP, so
*  where the new fields start is part of the contract too. */
_Static_assert(sizeof(tos_spawn_opts) == 24, "tos_spawn_opts");
_Static_assert(offsetof(tos_spawn_opts, pgid) == 16, "tos_spawn_opts.pgid");
_Static_assert(sizeof(struct winsize) == sizeof(tos_winsize), "struct winsize");
SAME(TIOCSWINSZ);
SAME(TIOCSCTTY);
SAME(TIOCGPGRP);
SAME(TIOCSPGRP);
SAME(TIOCGSID);
