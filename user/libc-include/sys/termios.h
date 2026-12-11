/* TomatOS - <sys/termios.h>
*  Desc: The terminal interface: what newlib's <termios.h> includes.
*
*  newlib's <termios.h> is one line that includes this file, and its own
*  generic copy does not exist -- the terminal is entirely the system's. The
*  console's terminal discipline is in the kernel, and its attributes cross
*  the gate as tos_termios (abi/tomatos/abi.h): Linux's flag values and
*  Linux's c_cc indices, in a structure whose layout struct termios below
*  matches exactly, so tcgetattr() and tcsetattr() are one ioctl each.
*  abi_check.c asserts the layout and every value the ABI defines.
*
*  The flags the ABI does not name (IGNBRK, PARENB, the speeds, ...) are
*  Linux's too. They are here so that code which sets them compiles, and
*  the console ignores what it has no use for: it is not a serial line, so
*  parity and baud rates mean nothing to it. cfmakeraw() sets exactly what
*  it sets everywhere.
*/
#ifndef _SYS_TERMIOS_H
#define _SYS_TERMIOS_H

#include <sys/cdefs.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned int  tcflag_t;
typedef unsigned char cc_t;
typedef unsigned int  speed_t;

#define NCCS 20

struct termios
{
	tcflag_t c_iflag;
	tcflag_t c_oflag;
	tcflag_t c_cflag;
	tcflag_t c_lflag;
	cc_t     c_cc[NCCS];
	speed_t  c_ispeed;
	speed_t  c_ospeed;
};

/* c_cc */
#define VINTR      0
#define VQUIT      1
#define VERASE     2
#define VKILL      3
#define VEOF       4
#define VTIME      5
#define VMIN       6
#define VSWTC      7
#define VSTART     8
#define VSTOP      9
#define VSUSP     10
#define VEOL      11
#define VREPRINT  12
#define VDISCARD  13
#define VWERASE   14
#define VLNEXT    15
#define VEOL2     16

/* c_iflag */
#define IGNBRK   0x0001
#define BRKINT   0x0002
#define IGNPAR   0x0004
#define PARMRK   0x0008
#define INPCK    0x0010
#define ISTRIP   0x0020
#define INLCR    0x0040
#define IGNCR    0x0080
#define ICRNL    0x0100
#define IUCLC    0x0200
#define IXON     0x0400
#define IXANY    0x0800
#define IXOFF    0x1000
#define IMAXBEL  0x2000
#define IUTF8    0x4000

/* c_oflag */
#define OPOST    0x0001
#define OLCUC    0x0002
#define ONLCR    0x0004
#define OCRNL    0x0008
#define ONOCR    0x0010
#define ONLRET   0x0020

/* c_cflag */
#define CSIZE    0x0030
#define CS5      0x0000
#define CS6      0x0010
#define CS7      0x0020
#define CS8      0x0030
#define CSTOPB   0x0040
#define CREAD    0x0080
#define PARENB   0x0100
#define PARODD   0x0200
#define HUPCL    0x0400
#define CLOCAL   0x0800

/* c_lflag */
#define ISIG     0x0001
#define ICANON   0x0002
#define ECHO     0x0008
#define ECHOE    0x0010
#define ECHOK    0x0020
#define ECHONL   0x0040
#define NOFLSH   0x0080
#define TOSTOP   0x0100
#define ECHOCTL  0x0200
#define ECHOPRT  0x0400
#define ECHOKE   0x0800
#define IEXTEN   0x8000

/* Speeds, Linux's encoding. Stored and handed back, otherwise ignored. */
#define B0       0000000
#define B50      0000001
#define B75      0000002
#define B110     0000003
#define B134     0000004
#define B150     0000005
#define B200     0000006
#define B300     0000007
#define B600     0000010
#define B1200    0000011
#define B1800    0000012
#define B2400    0000013
#define B4800    0000014
#define B9600    0000015
#define B19200   0000016
#define B38400   0000017
#define B57600   0010001
#define B115200  0010002
#define B230400  0010003

/* tcsetattr() */
#define TCSANOW    0
#define TCSADRAIN  1
#define TCSAFLUSH  2

/* tcflush() */
#define TCIFLUSH   0
#define TCOFLUSH   1
#define TCIOFLUSH  2

/* tcflow() */
#define TCOOFF     0
#define TCOON      1
#define TCIOFF     2
#define TCION      3

int     tcgetattr(int fd, struct termios *t);
int     tcsetattr(int fd, int when, const struct termios *t);
int     tcdrain(int fd);
int     tcflow(int fd, int action);
int     tcflush(int fd, int queue);
int     tcsendbreak(int fd, int duration);
void    cfmakeraw(struct termios *t);
speed_t cfgetispeed(const struct termios *t);
speed_t cfgetospeed(const struct termios *t);
int     cfsetispeed(struct termios *t, speed_t speed);
int     cfsetospeed(struct termios *t, speed_t speed);
int     cfsetspeed(struct termios *t, speed_t speed);
/* The session whose controlling terminal fd is (TIOCGSID); -1 with
*  ENOTTY for the console, which is no session's. */
pid_t   tcgetsid(int fd);

#ifdef __cplusplus
}
#endif

#endif
