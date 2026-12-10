/* TomatOS - windows for programs
*  Desc: Pixel buffers shared between a program and the desktop, and the
*        events that go from the desktop to the program.
*
*  Not written yet: every call answers -TOS_ENOSYS until stream D of v0.8
*  (docs/posix-milestone.md).
*/
#include <system.h>
#include <proc.h>
#include <sysimpl.h>

int sys_win_create(struct regs *r) { (void)r; return -TOS_ENOSYS; }
int sys_win_ctl(struct regs *r)    { (void)r; return -TOS_ENOSYS; }
int sys_wm_poll(struct regs *r)    { (void)r; return -TOS_ENOSYS; }
int sys_wm_map(struct regs *r)     { (void)r; return -TOS_ENOSYS; }
int sys_wm_unmap(struct regs *r)   { (void)r; return -TOS_ENOSYS; }
int sys_wm_post(struct regs *r)    { (void)r; return -TOS_ENOSYS; }

void syswin_task_gone(int pid)
{
	(void)pid;
}
