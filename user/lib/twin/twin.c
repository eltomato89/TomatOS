/* TomatOS - a window of a program's own
*  Desc: tomatos/twin.h, over the raw calls in tomatos/sys.h.
*
*  Small on purpose: everything a window is lives in the kernel (syswin.c),
*  and what is left for a library is filling in the request, turning the
*  answer into a pointer, and waiting for an event without spinning. The
*  header says how a window works; this file says only what is not obvious
*  from the code.
*/
#include <tomatos/sys.h>
#include <tomatos/twin.h>

/* The step of the fallback wait, when poll() is not there. 10 ms is a
*  timer tick or so: short against a key press, long enough that a program
*  waiting for one costs the machine nothing worth measuring. */
#define TWIN_NAP_MS  10

uint32_t twin_now_ms(void)
{
	tos_timespec ts;

	if (tos_clock_gettime(TOS_CLOCK_MONOTONIC, &ts) < 0) return 0;
	return (uint32_t)ts.sec * 1000u + (uint32_t)ts.nsec / 1000000u;
}

int twin_open(twin_window *win, int w, int h, const char *title)
{
	tos_win_create req;
	tos_win_info info;
	int fd;
	int i;

	win->fd = -1;
	win->pixels = 0;

	if (w <= 0 || h <= 0) return -TOS_EINVAL;

	req.w = (uint32_t)w;
	req.h = (uint32_t)h;
	req.flags = 0;
	for (i = 0; i < TOS_WIN_TITLE_MAX - 1 && title != 0 && title[i] != '\0'; i++)
		req.title[i] = title[i];
	for (; i < TOS_WIN_TITLE_MAX; i++)
		req.title[i] = '\0';

	fd = tos_win_open(&req, &info);
	if (fd < 0) return fd;

	/* Reads never block: twin_next_event() does the waiting, with poll()
	*  or without it, and a read that blocked would make the timeout a lie. */
	tos_fcntl(fd, TOS_F_SETFL, TOS_O_NONBLOCK);

	win->fd      = fd;
	win->id      = info.id;
	win->pixels  = (uint32_t *)info.addr;
	win->w       = (int)info.w;
	win->h       = (int)info.h;
	win->pitch   = info.pitch;
	win->no_poll = 0;
	return 0;
}

int twin_damage(twin_window *win, int x, int y, int w, int h)
{
	tos_rect r;

	r.x = x;
	r.y = y;
	r.w = w;
	r.h = h;
	return tos_win_ctl(win->fd, TOS_WIN_DAMAGE, &r);
}

int twin_title(twin_window *win, const char *title)
{
	return tos_win_ctl(win->fd, TOS_WIN_TITLE, title);
}

int twin_resize(twin_window *win, int w, int h)
{
	tos_win_info info;
	int rc;

	if (w <= 0 || h <= 0) return -TOS_EINVAL;

	info.addr = 0;
	info.size = 0;
	info.w = (uint32_t)w;
	info.h = (uint32_t)h;
	info.pitch = 0;
	info.format = 0;
	info.id = 0;
	info.reserved = 0;

	rc = tos_win_ctl(win->fd, TOS_WIN_RESIZE, &info);
	if (rc < 0) return rc;

	win->pixels = (uint32_t *)info.addr;
	win->w      = (int)info.w;
	win->h      = (int)info.h;
	win->pitch  = info.pitch;
	return 0;
}

/* One event if there is one: 1, 0 for none yet, -TOS_EPIPE once the window
*  is closed and empty (read() answers 0, the end of the stream). */
static int take(twin_window *win, tos_win_event *ev)
{
	int n;

	n = tos_read(win->fd, ev, (uint32_t)sizeof(*ev));
	if (n == (int)sizeof(*ev)) return 1;
	if (n == 0) return -TOS_EPIPE;
	if (n == -TOS_EAGAIN) return 0;
	if (n < 0) return n;
	return -TOS_EIO;
}

int twin_next_event(twin_window *win, tos_win_event *ev, int timeout_ms)
{
	tos_timespec nap;
	tos_pollfd pfd;
	uint32_t start;
	uint32_t waited;
	int left;
	int rc;

	start = twin_now_ms();

	for (;;)
	{
		rc = take(win, ev);
		if (rc != 0) return rc;
		if (timeout_ms == 0) return 0;

		left = -1;
		if (timeout_ms > 0)
		{
			waited = twin_now_ms() - start;
			if (waited >= (uint32_t)timeout_ms) return 0;
			left = timeout_ms - (int)waited;
		}

		if (!win->no_poll)
		{
			pfd.fd = win->fd;
			pfd.events = TOS_POLLIN;
			pfd.revents = 0;
			rc = tos_poll(&pfd, 1, left);
			if (rc == -TOS_ENOSYS)
				win->no_poll = 1;
			else if (rc < 0 && rc != -TOS_EINTR)
				return rc;
			else
				continue;
		}

		/* No poll(): a nap, never longer than what is left. */
		nap.sec = 0;
		nap.nsec = TWIN_NAP_MS * 1000000;
		if (left >= 0 && left < TWIN_NAP_MS) nap.nsec = left * 1000000;
		nap.reserved = 0;
		tos_nanosleep(&nap, 0);
	}
}

void twin_close(twin_window *win)
{
	if (win->fd >= 0) tos_close(win->fd);
	win->fd = -1;
	win->pixels = 0;
}
