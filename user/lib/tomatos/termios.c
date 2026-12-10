/* TomatOS - libtomatos, the terminal
*  Desc: tcgetattr(), tcsetattr(), cfmakeraw() and the rest of <termios.h>.
*
*  The console's terminal discipline -- echo, line editing, Ctrl+C -- is the
*  kernel's, and its settings cross as tos_termios through ioctl(TCGETS) and
*  ioctl(TCSETS*), exactly as on Linux. struct termios has the same layout
*  (user/libc-include/sys/termios.h; abi_check.c asserts it), so nothing is
*  converted. The speeds are stored and handed back; the console is not a
*  serial line and has no use for them.
*/
#include <errno.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "tomatos.h"

int tcgetattr(int fd, struct termios *t)
{
	return ioctl(fd, TCGETS, t);
}

/* When the change happens is TCSETS (now), TCSETSW (once the output is
*  out) or TCSETSF (and the unread input thrown away), the three requests
*  Linux has for the three cases. */
int tcsetattr(int fd, int when, const struct termios *t)
{
	unsigned long request;

	switch(when)
	{
	case TCSANOW:   request = TCSETS;  break;
	case TCSADRAIN: request = TCSETSW; break;
	case TCSAFLUSH: request = TCSETSF; break;
	default:        return __tomatos_fail(EINVAL);
	}
	return ioctl(fd, request, (void *)t);
}

/* Everything the console writes goes out at once; there is no queue to
*  wait for. It is still a terminal call, so it still says ENOTTY for
*  something that is not one. */
int tcdrain(int fd)
{
	return isatty(fd) ? 0 : -1;
}

/* Throwing away unread input is what TCSETSF does on the way, so the
*  current settings are set again through it. Output has nothing queued. */
int tcflush(int fd, int queue)
{
	struct termios t;

	if(queue != TCIFLUSH && queue != TCOFLUSH && queue != TCIOFLUSH)
		return __tomatos_fail(EINVAL);
	if(tcgetattr(fd, &t) != 0) return -1;
	if(queue == TCOFLUSH) return 0;
	return ioctl(fd, TCSETSF, &t);
}

/* Stopping and starting the flow is something a serial line does. */
int tcflow(int fd, int action)
{
	(void)action;
	return isatty(fd) ? 0 : -1;
}

int tcsendbreak(int fd, int duration)
{
	(void)duration;
	return isatty(fd) ? 0 : -1;
}

/* What cfmakeraw() does on Linux and the BSDs, flag for flag: no input
*  processing, no output processing, no echo, no signals from keys, eight
*  bits, and read() answering as soon as there is one byte. */
void cfmakeraw(struct termios *t)
{
	t->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR |
	                          IGNCR | ICRNL | IXON);
	t->c_oflag &= ~(tcflag_t)OPOST;
	t->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
	t->c_cflag |= CS8;
	t->c_cc[VMIN]  = 1;
	t->c_cc[VTIME] = 0;
}

speed_t cfgetispeed(const struct termios *t) { return t->c_ispeed; }
speed_t cfgetospeed(const struct termios *t) { return t->c_ospeed; }

int cfsetispeed(struct termios *t, speed_t speed)
{
	t->c_ispeed = speed;
	return 0;
}

int cfsetospeed(struct termios *t, speed_t speed)
{
	t->c_ospeed = speed;
	return 0;
}

int cfsetspeed(struct termios *t, speed_t speed)
{
	t->c_ispeed = speed;
	t->c_ospeed = speed;
	return 0;
}
