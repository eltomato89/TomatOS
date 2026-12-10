/* TomatOS - the network calls
*  Desc: What syscall.c needs from syssock.c.
*
*  The calls themselves -- the BSD sockets of v0.8 as well as the legacy
*  handles programs used before -- live in syssock.c. The legacy handlers
*  are still entered in syscall.c's table under their old numbers, and the
*  two clean-ups below are still called from where a task ends; this header
*  is what lets them stay there.
*/
#ifndef __SYSSOCK_H
#define __SYSSOCK_H

#include <system.h>

/* The legacy calls, SYS_RESOLVE .. SYS_CLOSE (15 .. 19), SYS_NETOPT (31) and
*  SYS_NETSTATE (32) in syscall.h. */
extern int sys_resolve(struct regs *r);
extern int sys_connect(struct regs *r);
extern int sys_send(struct regs *r);
extern int sys_recv(struct regs *r);
extern int sys_close(struct regs *r);
extern int sys_netopt(struct regs *r);
extern int sys_netstate(struct regs *r);

/* Drops every legacy handle pid holds, and the resolver if it holds it.
*  From sys_exit(), and from SYS_SPAWN and spawnv() on the pid they have
*  just handed out. */
extern void sysnet_release_task(int pid);

/* The same for every task that has ended; from the reaper. */
extern void sysnet_reap(void);

#endif
