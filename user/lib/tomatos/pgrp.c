/* TomatOS - libtomatos, process groups, sessions and pseudo-terminals
*  Desc: setpgid(), setsid(), tcsetpgrp(), openpty() and login_tty().
*
*  Until v0.10 every program on TomatOS was started by the kernel shell and
*  belonged to nothing but itself: Ctrl+C reached exactly the one program
*  the shell waited for, because the shell killed it by pid. A shell of its
*  own on a pseudo-terminal -- the desktop's Terminal, an SSH login -- needs
*  what Unix has for this: a process group per job, a session per terminal,
*  and a terminal that knows which group is in front, so that Ctrl+C typed
*  into it ends the whole pipeline and nothing else.
*
*  So these are the POSIX calls, each one system call or one ioctl, with
*  the kernel's -errno turned into errno. There are no signal handlers on
*  TomatOS, so a signal sent to a group ends every program in it, as an
*  unhandled SIGINT would anywhere else (docs/processes.md).
*/
#include <errno.h>
#include <pty.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <utmp.h>

#include "tomatos.h"

int setpgid(pid_t pid, pid_t pgid)
{
	if(pid < 0 || pgid < 0) return __tomatos_fail(EINVAL);
	return __tomatos_ret(tos_setpgid((int)pid, (int)pgid));
}

pid_t getpgid(pid_t pid)
{
	if(pid < 0) return __tomatos_fail(EINVAL);
	return (pid_t)__tomatos_ret(tos_getpgid((int)pid));
}

pid_t getpgrp(void)
{
	return getpgid(0);
}

pid_t setsid(void)
{
	return (pid_t)__tomatos_ret(tos_setsid());
}

/* A session's id is its leader's pid, and the leader is the one program in
*  it whose group id is its own pid -- which getpgid() of the leader says.
*  For anyone else the kernel has no call to ask; kinfo(TASK) would know,
*  but it is not worth a system call before a program needs it. */
pid_t getsid(pid_t pid)
{
	(void)pid;
	return __tomatos_fail(ENOSYS);
}

/* Which session fd's terminal belongs to: how a shell finds out whether
*  it leads the session -- which on a pty means Ctrl+C never ends it
*  (docs/terminal.md). */
pid_t tcgetsid(int fd)
{
	int sid = 0;

	if(ioctl(fd, TIOCGSID, &sid) < 0) return -1;
	return (pid_t)sid;
}

pid_t tcgetpgrp(int fd)
{
	int pgrp = 0;

	if(ioctl(fd, TIOCGPGRP, &pgrp) < 0) return -1;
	return (pid_t)pgrp;
}

int tcsetpgrp(int fd, pid_t pgrp)
{
	int p = (int)pgrp;

	return ioctl(fd, TIOCSPGRP, &p);
}

/* No device names: a pty is a pair of descriptors and nothing on the
*  volume, so name is left alone (BSD's openpty() fills it in; a caller
*  that passes one gets an empty string). */
int openpty(int *amaster, int *aslave, char *name,
            const struct termios *t, const struct winsize *ws)
{
	int32_t fds[2];
	int r;

	if(amaster == 0 || aslave == 0) return __tomatos_fail(EFAULT);
	r = tos_openpty(fds, (const tos_winsize *)(const void *)ws);
	if(r < 0) return __tomatos_fail(-r);
	if(name != 0) name[0] = '\0';
	if(t != 0 && tcsetattr((int)fds[1], TCSANOW, t) < 0)
	{
		r = errno;
		close((int)fds[0]);
		close((int)fds[1]);
		return __tomatos_fail(r);
	}
	*amaster = (int)fds[0];
	*aslave  = (int)fds[1];
	return 0;
}

/* The child's half of starting a login on a pty, as BSD has it: a new
*  session, the pty its controlling terminal, and the pty as 0, 1 and 2.
*  spawnv() with TOS_SPAWN_SETSID does all of it before the child runs,
*  which is what a program starting another should use; this is for a
*  program that wants to become the login itself. */
int login_tty(int fd)
{
	if(setsid() < 0) return -1;
	if(ioctl(fd, TIOCSCTTY, 0) < 0) return -1;
	if(dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) return -1;
	if(fd > 2) close(fd);
	return 0;
}
