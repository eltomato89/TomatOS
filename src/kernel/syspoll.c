/* TomatOS - poll()
*  Desc: Waiting for several descriptors at once.
*
*  Not written yet: answers -TOS_ENOSYS until stream B of v0.8 (see
*  docs/posix-milestone.md for the rule it follows: task_wake_count(), the
*  kinds' poll() operations, task_wait_any()).
*/
#include <system.h>
#include <proc.h>
#include <sysimpl.h>

int sys_poll(struct regs *r) { (void)r; return -TOS_ENOSYS; }
