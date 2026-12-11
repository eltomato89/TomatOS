/* TomatOS - <sys/ioctl.h>
*  Desc: ioctl() and the requests the kernel answers.
*
*  Linux's request numbers, which is what the kernel's ABI uses
*  (abi/tomatos/abi.h; abi_check.c asserts each one): the terminal's
*  attributes (normally reached through tcgetattr() and tcsetattr() in
*  <termios.h>), the window size, the bytes waiting to be read, and
*  non-blocking mode.
*/
#ifndef _SYS_IOCTL_H
#define _SYS_IOCTL_H

#include <sys/cdefs.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TCGETS      0x5401
#define TCSETS      0x5402
#define TCSETSW     0x5403
#define TCSETSF     0x5404
#define TIOCSCTTY   0x540E
#define TIOCGPGRP   0x540F
#define TIOCSPGRP   0x5410
#define TIOCGSID    0x5429
#define TIOCGWINSZ  0x5413
#define TIOCSWINSZ  0x5414
#define FIONREAD    0x541B
#define FIONBIO     0x5421

/* The size of the terminal in characters and pixels. */
struct winsize
{
	unsigned short ws_row;
	unsigned short ws_col;
	unsigned short ws_xpixel;
	unsigned short ws_ypixel;
};

int ioctl(int fd, unsigned long request, ...);

#ifdef __cplusplus
}
#endif

#endif
