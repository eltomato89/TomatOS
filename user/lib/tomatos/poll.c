/* TomatOS - libtomatos, waiting for descriptors
*  Desc: poll(), and select() and pselect() on top of it.
*
*  The kernel has poll() only. select() is the older interface, still in a
*  great deal of code, and it maps onto poll() without loss: a descriptor in
*  the read set is POLLIN, in the write set POLLOUT, in the except set
*  POLLPRI; and on the way back POLLHUP and POLLERR count as readable (a
*  read will not block -- it returns 0 or the error), which is what select()
*  reports for them everywhere.
*/
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>

#include "tomatos.h"

/* struct pollfd is tos_pollfd (abi_check.c holds the two together), so the
*  array goes to the kernel as it is. POLLRDNORM and POLLWRNORM are
*  POSIX's spellings of "readable" and "writable"; the kernel does not know
*  them, so they are folded into POLLIN and POLLOUT on the way in and
*  reported back in the caller's spelling. */
int poll(struct pollfd *fds, nfds_t count, int timeout_ms)
{
	nfds_t i;
	int r, folded = 0;

	if(count > TOS_POLL_MAX) return __tomatos_fail(EINVAL);

	for(i = 0; i < count; i++)
		if(fds[i].events & (POLLRDNORM | POLLWRNORM))
		{
			folded = 1;
			break;
		}

	if(!folded) return __tomatos_ret(tos_poll((tos_pollfd *)fds, count, timeout_ms));

	{
		short asked[TOS_POLL_MAX];

		for(i = 0; i < count; i++)
		{
			asked[i] = fds[i].events;
			if(asked[i] & POLLRDNORM) fds[i].events |= POLLIN;
			if(asked[i] & POLLWRNORM) fds[i].events |= POLLOUT;
			fds[i].events &= (short)~(POLLRDNORM | POLLWRNORM | POLLRDBAND | POLLWRBAND);
		}
		r = tos_poll((tos_pollfd *)fds, count, timeout_ms);
		for(i = 0; i < count; i++)
		{
			short got = fds[i].revents;

			if((got & POLLIN) && (asked[i] & POLLRDNORM)) got |= POLLRDNORM;
			if((got & POLLOUT) && (asked[i] & POLLWRNORM)) got |= POLLWRNORM;
			if(!(asked[i] & POLLIN)) got &= (short)~POLLIN;
			if(!(asked[i] & POLLOUT)) got &= (short)~POLLOUT;
			fds[i].revents = got;
			fds[i].events  = asked[i];
		}
	}
	return __tomatos_ret(r);
}

/* The sets are FD_SETSIZE (64) bits; the kernel's table is TOS_OPEN_MAX
*  (32), so every descriptor that can exist fits into one poll() call. */
static int select_ms(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, int timeout_ms)
{
	struct pollfd p[TOS_POLL_MAX];
	int n = 0, fd, r, ready = 0;

	if(nfds < 0 || nfds > FD_SETSIZE) return __tomatos_fail(EINVAL);

	for(fd = 0; fd < nfds; fd++)
	{
		short ev = 0;

		if(rd != 0 && FD_ISSET(fd, rd)) ev |= POLLIN;
		if(wr != 0 && FD_ISSET(fd, wr)) ev |= POLLOUT;
		if(ex != 0 && FD_ISSET(fd, ex)) ev |= POLLPRI;
		if(ev == 0) continue;
		if(n == TOS_POLL_MAX) return __tomatos_fail(EINVAL);
		p[n].fd = fd;
		p[n].events = ev;
		p[n].revents = 0;
		n++;
	}

	r = tos_poll((tos_pollfd *)p, (uint32_t)n, timeout_ms);
	if(r < 0) return __tomatos_ret(r);

	/* A descriptor that is not open is EBADF for select(), not a ready
	*  descriptor; and nothing is changed in the caller's sets then. */
	for(fd = 0; fd < n; fd++)
		if(p[fd].revents & POLLNVAL) return __tomatos_fail(EBADF);

	if(rd != 0) FD_ZERO(rd);
	if(wr != 0) FD_ZERO(wr);
	if(ex != 0) FD_ZERO(ex);

	for(fd = 0; fd < n; fd++)
	{
		short got = p[fd].revents;

		if((p[fd].events & POLLIN) && (got & (POLLIN | POLLHUP | POLLERR)))
		{
			FD_SET(p[fd].fd, rd);
			ready++;
		}
		if((p[fd].events & POLLOUT) && (got & (POLLOUT | POLLERR)))
		{
			FD_SET(p[fd].fd, wr);
			ready++;
		}
		if((p[fd].events & POLLPRI) && (got & POLLPRI))
		{
			FD_SET(p[fd].fd, ex);
			ready++;
		}
	}
	return ready;
}

/* A timeout longer than poll()'s int of milliseconds -- about 24 days --
*  is as good as forever, and is treated so. */
static int timeout_to_ms(long long sec, long long usec_or_ns, long long per_ms)
{
	long long ms;

	if(sec < 0 || usec_or_ns < 0) return -2;
	if(sec > INT32_MAX / 1000) return -1;
	ms = sec * 1000 + (usec_or_ns + per_ms - 1) / per_ms;
	return ms > INT32_MAX ? -1 : (int)ms;
}

int select(int nfds, fd_set *rd, fd_set *wr, fd_set *ex, struct timeval *tv)
{
	int ms = -1;

	if(tv != 0)
	{
		ms = timeout_to_ms(tv->tv_sec, tv->tv_usec, 1000);
		if(ms == -2) return __tomatos_fail(EINVAL);
	}
	return select_ms(nfds, rd, wr, ex, ms);
}

/* No signals, so the mask has nothing to do. */
int pselect(int nfds, fd_set *rd, fd_set *wr, fd_set *ex,
            const struct timespec *ts, const sigset_t *mask)
{
	int ms = -1;

	(void)mask;
	if(ts != 0)
	{
		ms = timeout_to_ms(ts->tv_sec, ts->tv_nsec, 1000000);
		if(ms == -2) return __tomatos_fail(EINVAL);
	}
	return select_ms(nfds, rd, wr, ex, ms);
}
