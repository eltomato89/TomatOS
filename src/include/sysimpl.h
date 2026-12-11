/* TomatOS - the handlers of the v0.8 system calls
*  Desc: One prototype per call numbered 40 and above, for syscall.c's table.
*
*  syscall.c holds the table and the calls carried over from before v0.8;
*  the new calls live in files of their own, one per part of the system, so
*  that the people building those parts do not all edit one
*  four-thousand-line file:
*
*    proc.c      the descriptor calls every kind shares
*    sysfile.c   paths: open, stat, mkdir, rmdir, unlink, rename, chdir
*    syspoll.c   poll
*    sysproc.c   spawnv, waitpid, kill, getppid, clocks, nanosleep,
*                process groups and sessions
*    pipe.c      pipe
*    pty.c       openpty
*    syssock.c   sockets
*    syswin.c    windows
*
*  Every handler takes the caller's saved registers -- arguments in ebx, ecx,
*  edx, esi, edi -- and answers the value that goes back in eax: >= 0, or a
*  negative TOS_E* from abi/tomatos/abi.h. A file whose part is not written
*  yet answers -TOS_ENOSYS.
*/
#ifndef __SYSIMPL_H
#define __SYSIMPL_H

#include <system.h>

/* proc.c */
extern int sys_fd_close(struct regs *r);
extern int sys_fd_read(struct regs *r);
extern int sys_fd_write(struct regs *r);
extern int sys_fd_lseek(struct regs *r);
extern int sys_fd_fstat(struct regs *r);
extern int sys_fd_getdents(struct regs *r);
extern int sys_fd_ftruncate(struct regs *r);
extern int sys_fd_fsync(struct regs *r);
extern int sys_fd_getcwd(struct regs *r);
extern int sys_fd_dup(struct regs *r);
extern int sys_fd_fcntl(struct regs *r);
extern int sys_fd_ioctl(struct regs *r);

/* sysfile.c */
extern int sys_file_open(struct regs *r);
extern int sys_file_stat(struct regs *r);
extern int sys_file_mkdir(struct regs *r);
extern int sys_file_rmdir(struct regs *r);
extern int sys_file_unlink(struct regs *r);
extern int sys_file_rename(struct regs *r);
extern int sys_file_chdir(struct regs *r);

/* syspoll.c */
extern int sys_poll(struct regs *r);

/* sysproc.c */
extern int sys_spawnv(struct regs *r);
extern int sys_waitpid(struct regs *r);
extern int sys_kill(struct regs *r);
extern int sys_getppid(struct regs *r);
extern int sys_clock_gettime(struct regs *r);
extern int sys_nanosleep(struct regs *r);
extern int sys_setpgid(struct regs *r);
extern int sys_setsid(struct regs *r);
extern int sys_getpgid(struct regs *r);

/* pipe.c */
extern int sys_pipe(struct regs *r);

/* pty.c */
extern int sys_openpty(struct regs *r);

/* syssock.c */
extern int sys_socket(struct regs *r);
extern int sys_sock_connect(struct regs *r);
extern int sys_sock_send(struct regs *r);
extern int sys_sock_recv(struct regs *r);
extern int sys_sock_shutdown(struct regs *r);
extern int sys_sock_getopt(struct regs *r);
extern int sys_sock_setopt(struct regs *r);
extern int sys_sock_name(struct regs *r);
extern int sys_resolve4(struct regs *r);
extern int sys_sock_bind(struct regs *r);
extern int sys_sock_listen(struct regs *r);
extern int sys_sock_accept(struct regs *r);

/* syskinfo.c */
extern int sys_kinfo(struct regs *r);
extern int sys_kctl(struct regs *r);
extern int sys_icmp_echo(struct regs *r);

/* syswin.c */
extern int sys_win_create(struct regs *r);
extern int sys_win_ctl(struct regs *r);
extern int sys_wm_poll(struct regs *r);
extern int sys_wm_map(struct regs *r);
extern int sys_wm_unmap(struct regs *r);
extern int sys_wm_post(struct regs *r);

#endif
