/* TomatOS - sockets as descriptors
*  Desc: BSD sockets (TCP, IPv4) on top of the kernel's TCP stack.
*
*  Not written yet: every call answers -TOS_ENOSYS until stream B of v0.8
*  moves the network handles of syscall.c here (see
*  docs/posix-milestone.md).
*/
#include <system.h>
#include <proc.h>
#include <sysimpl.h>

int sys_socket(struct regs *r)        { (void)r; return -TOS_ENOSYS; }
int sys_sock_connect(struct regs *r)  { (void)r; return -TOS_ENOSYS; }
int sys_sock_send(struct regs *r)     { (void)r; return -TOS_ENOSYS; }
int sys_sock_recv(struct regs *r)     { (void)r; return -TOS_ENOSYS; }
int sys_sock_shutdown(struct regs *r) { (void)r; return -TOS_ENOSYS; }
int sys_sock_getopt(struct regs *r)   { (void)r; return -TOS_ENOSYS; }
int sys_sock_setopt(struct regs *r)   { (void)r; return -TOS_ENOSYS; }
int sys_sock_name(struct regs *r)     { (void)r; return -TOS_ENOSYS; }
int sys_resolve4(struct regs *r)      { (void)r; return -TOS_ENOSYS; }
