/* TomatOS - the v0.8 system calls, raw
*  Desc: One inline "int 0x80" wrapper per call numbered 40 and above.
*
*  This is the bottom layer and nothing more: every wrapper returns what the
*  kernel returned, a result >= 0 or -TOS_Exxx, and sets no errno. The C
*  library (libtomatos, under newlib) is built on top of it and turns the
*  negative results into errno and -1, as POSIX wants; a program that
*  includes this header directly gets the kernel's answer unfiltered, which
*  is what the test programs want: they compare the kernel's own codes, not
*  what the library made of them.
*
*  The names are tos_* so that they never collide with the C library's own
*  open(), read() and the rest, which a program may include in the same
*  file. Five calls share their name with an ABI structure and are called
*  differently here: stat() is tos_path_stat(), win_create() is
*  tos_win_open(), wm_map() is tos_wm_map_window(), and sysinfo() and
*  fsinfo() are tos_sysinfo_get() and tos_fsinfo_get(). The numbers,
*  structures and constants come from abi/tomatos/abi.h, the one header
*  both the kernel and user space build against; nothing is copied here.
*
*  Up to five arguments: ebx, ecx, edx, esi, edi. ebp stays out of it -- GCC
*  cannot hand it to an asm statement in a function that needs a frame
*  pointer -- and nothing in the ABI needs a sixth argument (a call that
*  would take more takes a structure).
*/
#ifndef TOMATOS_SYS_H
#define TOMATOS_SYS_H

#include <tomatos/abi.h>

static __inline__ int tos_syscall0(int num)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num)
	                     : "memory");
	return ret;
}

static __inline__ int tos_syscall1(int num, int a1)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(a1)
	                     : "memory");
	return ret;
}

static __inline__ int tos_syscall2(int num, int a1, int a2)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(a1), "c"(a2)
	                     : "memory");
	return ret;
}

static __inline__ int tos_syscall3(int num, int a1, int a2, int a3)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(a1), "c"(a2), "d"(a3)
	                     : "memory");
	return ret;
}

static __inline__ int tos_syscall4(int num, int a1, int a2, int a3, int a4)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(a1), "c"(a2), "d"(a3), "S"(a4)
	                     : "memory");
	return ret;
}

static __inline__ int tos_syscall5(int num, int a1, int a2, int a3, int a4,
                                   int a5)
{
	int ret;
	__asm__ __volatile__("int $0x80"
	                     : "=a"(ret)
	                     : "a"(num), "b"(a1), "c"(a2), "d"(a3), "S"(a4),
	                       "D"(a5)
	                     : "memory");
	return ret;
}

#define TOS_P(x)  ((int)(uint32_t)(x))      /* a pointer as an argument */

/* --- files and descriptors ------------------------------------------- */

static __inline__ int tos_open(const char *path, int flags, int mode)
{ return tos_syscall3(TOS_SYS_OPEN, TOS_P(path), flags, mode); }

static __inline__ int tos_close(int fd)
{ return tos_syscall1(TOS_SYS_CLOSE, fd); }

static __inline__ int tos_read(int fd, void *buf, uint32_t len)
{ return tos_syscall3(TOS_SYS_READ, fd, TOS_P(buf), (int)len); }

static __inline__ int tos_write(int fd, const void *buf, uint32_t len)
{ return tos_syscall3(TOS_SYS_WRITE, fd, TOS_P(buf), (int)len); }

/* *offset in, the new position out. */
static __inline__ int tos_lseek(int fd, int64_t *offset, int whence)
{ return tos_syscall3(TOS_SYS_LSEEK, fd, TOS_P(offset), whence); }

static __inline__ int tos_fstat(int fd, tos_stat *out)
{ return tos_syscall2(TOS_SYS_FSTAT, fd, TOS_P(out)); }

static __inline__ int tos_path_stat(const char *path, tos_stat *out)
{ return tos_syscall2(TOS_SYS_STAT, TOS_P(path), TOS_P(out)); }

static __inline__ int tos_getdents(int fd, void *buf, uint32_t len)
{ return tos_syscall3(TOS_SYS_GETDENTS, fd, TOS_P(buf), (int)len); }

static __inline__ int tos_mkdir(const char *path, int mode)
{ return tos_syscall2(TOS_SYS_MKDIR, TOS_P(path), mode); }

static __inline__ int tos_rmdir(const char *path)
{ return tos_syscall1(TOS_SYS_RMDIR, TOS_P(path)); }

static __inline__ int tos_unlink(const char *path)
{ return tos_syscall1(TOS_SYS_UNLINK, TOS_P(path)); }

static __inline__ int tos_rename(const char *from, const char *to)
{ return tos_syscall2(TOS_SYS_RENAME, TOS_P(from), TOS_P(to)); }

static __inline__ int tos_ftruncate(int fd, uint32_t length)
{ return tos_syscall2(TOS_SYS_FTRUNCATE, fd, (int)length); }

static __inline__ int tos_fsync(int fd)
{ return tos_syscall1(TOS_SYS_FSYNC, fd); }

static __inline__ int tos_chdir(const char *path)
{ return tos_syscall1(TOS_SYS_CHDIR, TOS_P(path)); }

/* The length of the path without its terminator. */
static __inline__ int tos_getcwd(char *buf, uint32_t size)
{ return tos_syscall2(TOS_SYS_GETCWD, TOS_P(buf), (int)size); }

/* newfd -1: the lowest free one (dup); otherwise exactly newfd (dup2/3). */
static __inline__ int tos_dup(int fd, int newfd, int fdflags)
{ return tos_syscall3(TOS_SYS_DUP, fd, newfd, fdflags); }

static __inline__ int tos_fcntl(int fd, int cmd, int arg)
{ return tos_syscall3(TOS_SYS_FCNTL, fd, cmd, arg); }

static __inline__ int tos_ioctl(int fd, uint32_t request, void *arg)
{ return tos_syscall3(TOS_SYS_IOCTL, fd, (int)request, TOS_P(arg)); }

static __inline__ int tos_poll(tos_pollfd *fds, uint32_t n, int timeout_ms)
{ return tos_syscall3(TOS_SYS_POLL, TOS_P(fds), (int)n, timeout_ms); }

/* flags: TOS_O_NONBLOCK and TOS_O_CLOEXEC, for both ends. */
static __inline__ int tos_pipe(int32_t fds[2], int flags)
{ return tos_syscall2(TOS_SYS_PIPE, TOS_P(fds), flags); }

/* fds[0] the master, fds[1] the slave; ws may be 0. */
static __inline__ int tos_openpty(int32_t fds[2], const tos_winsize *ws)
{ return tos_syscall2(TOS_SYS_OPENPTY, TOS_P(fds), TOS_P(ws)); }

/* --- processes and time ------------------------------------------------ */

static __inline__ int tos_spawnv(const char *path, char *const *argv,
                                 char *const *envp, const tos_spawn_opts *opts)
{ return tos_syscall4(TOS_SYS_SPAWNV, TOS_P(path), TOS_P(argv), TOS_P(envp),
                      TOS_P(opts)); }

static __inline__ int tos_waitpid(int pid, int *status, int options)
{ return tos_syscall3(TOS_SYS_WAITPID, pid, TOS_P(status), options); }

static __inline__ int tos_kill(int pid, int sig)
{ return tos_syscall2(TOS_SYS_KILL, pid, sig); }

static __inline__ int tos_getppid(void)
{ return tos_syscall0(TOS_SYS_GETPPID); }

static __inline__ int tos_clock_gettime(int clock, tos_timespec *out)
{ return tos_syscall2(TOS_SYS_CLOCK_GETTIME, clock, TOS_P(out)); }

static __inline__ int tos_nanosleep(const tos_timespec *req, tos_timespec *rem)
{ return tos_syscall2(TOS_SYS_NANOSLEEP, TOS_P(req), TOS_P(rem)); }

static __inline__ int tos_setpgid(int pid, int pgid)
{ return tos_syscall2(TOS_SYS_SETPGID, pid, pgid); }

static __inline__ int tos_getpgid(int pid)
{ return tos_syscall1(TOS_SYS_GETPGID, pid); }

static __inline__ int tos_setsid(void)
{ return tos_syscall0(TOS_SYS_SETSID); }

/* --- sockets ------------------------------------------------------------ */

static __inline__ int tos_socket(int domain, int type, int protocol)
{ return tos_syscall3(TOS_SYS_SOCKET, domain, type, protocol); }

static __inline__ int tos_connect(int fd, const tos_sockaddr_in *addr,
                                  uint32_t len)
{ return tos_syscall3(TOS_SYS_CONNECT, fd, TOS_P(addr), (int)len); }

static __inline__ int tos_send(int fd, const void *buf, uint32_t len, int flags)
{ return tos_syscall4(TOS_SYS_SEND, fd, TOS_P(buf), (int)len, flags); }

static __inline__ int tos_recv(int fd, void *buf, uint32_t len, int flags)
{ return tos_syscall4(TOS_SYS_RECV, fd, TOS_P(buf), (int)len, flags); }

static __inline__ int tos_shutdown(int fd, int how)
{ return tos_syscall2(TOS_SYS_SHUTDOWN, fd, how); }

static __inline__ int tos_getsockopt(int fd, int level, int name, void *val,
                                     uint32_t *len)
{ return tos_syscall5(TOS_SYS_GETSOCKOPT, fd, level, name, TOS_P(val),
                      TOS_P(len)); }

static __inline__ int tos_setsockopt(int fd, int level, int name,
                                     const void *val, uint32_t len)
{ return tos_syscall5(TOS_SYS_SETSOCKOPT, fd, level, name, TOS_P(val),
                      (int)len); }

/* which: TOS_SOCKNAME_LOCAL or TOS_SOCKNAME_PEER. */
static __inline__ int tos_sockname(int fd, int which, tos_sockaddr_in *addr,
                                   uint32_t *len)
{ return tos_syscall4(TOS_SYS_SOCKNAME, fd, which, TOS_P(addr), TOS_P(len)); }

/* *addr in network byte order. */
static __inline__ int tos_resolve4(const char *name, uint32_t *addr)
{ return tos_syscall2(TOS_SYS_RESOLVE4, TOS_P(name), TOS_P(addr)); }

static __inline__ int tos_bind(int fd, const tos_sockaddr_in *addr, uint32_t len)
{ return tos_syscall3(TOS_SYS_BIND, fd, TOS_P(addr), (int)len); }

static __inline__ int tos_listen(int fd, int backlog)
{ return tos_syscall2(TOS_SYS_LISTEN, fd, backlog); }

/* addr and len may both be 0; flags: TOS_SOCK_NONBLOCK, TOS_SOCK_CLOEXEC. */
static __inline__ int tos_accept(int fd, tos_sockaddr_in *addr, uint32_t *len,
                                 int flags)
{ return tos_syscall4(TOS_SYS_ACCEPT, fd, TOS_P(addr), TOS_P(len), flags); }

/* --- windows ------------------------------------------------------------ */

static __inline__ int tos_win_open(const tos_win_create *req,
                                   tos_win_info *info)
{ return tos_syscall2(TOS_SYS_WIN_CREATE, TOS_P(req), TOS_P(info)); }

static __inline__ int tos_win_ctl(int fd, int op, const void *arg)
{ return tos_syscall3(TOS_SYS_WIN_CTL, fd, op, TOS_P(arg)); }

static __inline__ int tos_wm_poll(tos_wm_notice *out, uint32_t max)
{ return tos_syscall2(TOS_SYS_WM_POLL, TOS_P(out), (int)max); }

static __inline__ int tos_wm_map_window(uint32_t id, tos_wm_map *out)
{ return tos_syscall2(TOS_SYS_WM_MAP, (int)id, TOS_P(out)); }

static __inline__ int tos_wm_unmap(uint32_t id)
{ return tos_syscall1(TOS_SYS_WM_UNMAP, (int)id); }

static __inline__ int tos_wm_post(uint32_t id, const tos_win_event *ev)
{ return tos_syscall2(TOS_SYS_WM_POST, (int)id, TOS_P(ev)); }

/* --- carried over: the system, the screen, the console ------------------ */

static __inline__ void tos_exit(int status)
{
	tos_syscall1(TOS_SYS_EXIT, status);
	for (;;) { }               /* not reached: the kernel never returns */
}

static __inline__ int tos_getpid(void)
{ return tos_syscall0(TOS_SYS_GETPID); }

/* The break after the call (0 asks for the current one); TOS_IS_ERR() on
*  the result tells an error from an address. */
static __inline__ int tos_brk(uint32_t addr)
{ return tos_syscall1(TOS_SYS_BRK, (int)addr); }

static __inline__ int tos_getrandom(void *buf, uint32_t len)
{ return tos_syscall2(TOS_SYS_GETRANDOM, TOS_P(buf), (int)len); }

static __inline__ int tos_sysinfo_get(tos_sysinfo *out, uint32_t size)
{ return tos_syscall2(TOS_SYS_SYSINFO, TOS_P(out), (int)size); }

static __inline__ int tos_fsinfo_get(tos_fsinfo *out)
{ return tos_syscall1(TOS_SYS_FSINFO, TOS_P(out)); }

/* Record index of the list kind (TOS_KI_*) into buf; its size, or
*  -TOS_ENOENT past the end of the list. -TOS_ENOSYS on a kernel that does
*  not know the kind yet. */
static __inline__ int tos_kinfo(uint32_t kind, uint32_t index, void *buf,
                                uint32_t len)
{ return tos_syscall4(TOS_SYS_KINFO, (int)kind, (int)index, TOS_P(buf), (int)len); }

/* A TOS_KC_* change; arg is len bytes, or 0 and 0. */
static __inline__ int tos_kctl(uint32_t op, const void *arg, uint32_t len)
{ return tos_syscall3(TOS_SYS_KCTL, (int)op, TOS_P(arg), (int)len); }

/* One ping; see tos_icmp_echo in abi.h. */
static __inline__ int tos_icmp_echo_once(tos_icmp_echo *echo)
{ return tos_syscall1(TOS_SYS_ICMP_ECHO, TOS_P(echo)); }

static __inline__ int tos_fb_map(tos_fbinfo *out)
{ return tos_syscall1(TOS_SYS_FB_MAP, TOS_P(out)); }

static __inline__ int tos_fb_unmap(void)
{ return tos_syscall0(TOS_SYS_FB_UNMAP); }

/* 1 with an event in *out, 0 when timeout_ms passed without one. */
static __inline__ int tos_input(tos_input_event *out, int timeout_ms)
{ return tos_syscall2(TOS_SYS_INPUT, TOS_P(out), timeout_ms); }

static __inline__ int tos_con_read(uint32_t *pos, void *buf, uint32_t len)
{ return tos_syscall3(TOS_SYS_CON_READ, TOS_P(pos), TOS_P(buf), (int)len); }

static __inline__ int tos_con_write(const void *keys, uint32_t len)
{ return tos_syscall2(TOS_SYS_CON_WRITE, TOS_P(keys), (int)len); }

#endif
