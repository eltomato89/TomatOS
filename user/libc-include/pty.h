/* TomatOS - <pty.h>
*  Desc: openpty() and login_tty(), as glibc declares them.
*
*  A pseudo-terminal is a pair of descriptors: what is written to the
*  slave is read from the master, after the terminal's output processing,
*  and what is written to the master is the slave's input, through its
*  line discipline -- echo, line editing, Ctrl+C for the group in front.
*  A terminal emulator holds the master and runs a shell on the slave
*  (user/term); an SSH server does the same for a login (user/sshd).
*  There are no device names: nothing on the volume stands for a pty.
*/
#ifndef _PTY_H
#define _PTY_H

#include <sys/cdefs.h>
#include <sys/ioctl.h>
#include <termios.h>

#ifdef __cplusplus
extern "C" {
#endif

int openpty(int *amaster, int *aslave, char *name,
            const struct termios *t, const struct winsize *ws);

#ifdef __cplusplus
}
#endif

#endif
