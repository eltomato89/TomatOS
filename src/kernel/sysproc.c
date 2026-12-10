/* TomatOS - processes and time
*  Desc: spawnv, waitpid, kill, getppid, clock_gettime, nanosleep.
*
*  The clocks and getppid are here from the start; spawnv, waitpid and kill
*  answer -TOS_ENOSYS until stream B of v0.8 (docs/posix-milestone.md),
*  which also fills in sysproc_task_gone() -- the exit record a parent's
*  waitpid() reads.
*/
#include <system.h>
#include <string.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>

int sys_spawnv(struct regs *r)  { (void)r; return -TOS_ENOSYS; }
int sys_waitpid(struct regs *r) { (void)r; return -TOS_ENOSYS; }
int sys_kill(struct regs *r)    { (void)r; return -TOS_ENOSYS; }

void sysproc_task_gone(proc *p)
{
	(void)p;
}

/* getppid() -- the parent while it still runs, else 0. A Unix would answer
*  1, the process that adopts orphans; there is no such process here, and 0
*  is what a program started by the kernel shell gets anyway. */
int sys_getppid(struct regs *r)
{
	unsigned long flags;
	proc *p;
	proc *parent;
	int answer;

	(void)r;

	p = proc_self();
	if (p == 0 || p->parent < 0) return 0;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	parent = proc_of(p->parent);
	answer = (parent != 0 && parent->gen == p->parent_gen) ? p->parent : 0;
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");

	return answer;
}

/* clock_gettime(clock, tos_timespec *out). Millisecond resolution: that is
*  what the timer ticks at, and claiming nanoseconds would be inventing
*  digits. */
int sys_clock_gettime(struct regs *r)
{
	tos_timespec ts;
	uint32_t out;
	int64_t ms;

	out = (uint32_t)r->ecx;

	switch ((int)r->ebx)
	{
	case TOS_CLOCK_REALTIME:  ms = clock_realtime_ms();     break;
	case TOS_CLOCK_MONOTONIC: ms = (int64_t)timer_ms64();   break;
	default:                  return -TOS_EINVAL;
	}

	if (!user_range_ok(out, sizeof(ts), 1)) return -TOS_EFAULT;

	memset(&ts, 0, sizeof(ts));
	ts.sec  = ms / 1000;
	ts.nsec = (int32_t)(ms % 1000) * 1000000;
	copy_to_user(out, &ts, sizeof(ts));
	return 0;
}

/* nanosleep(const tos_timespec *req, tos_timespec *rem). Rounded up to the
*  next millisecond, the timer's resolution -- never down, which would let a
*  program that sleeps "a little" not sleep at all. There are no signals to
*  cut a sleep short, so rem is always zero. */
#define NANOSLEEP_CHUNK_MS  60000

int sys_nanosleep(struct regs *r)
{
	tos_timespec req;
	tos_timespec zero;
	uint32_t urem;
	int64_t ms;
	int chunk;

	if (copy_from_user(&req, (uint32_t)r->ebx, sizeof(req)) != 0)
		return -TOS_EFAULT;
	if (req.sec < 0 || req.nsec < 0 || req.nsec > 999999999)
		return -TOS_EINVAL;

	urem = (uint32_t)r->ecx;
	if (urem != 0 && !user_range_ok(urem, sizeof(zero), 1))
		return -TOS_EFAULT;

	ms = req.sec * 1000 + ((int64_t)req.nsec + 999999) / 1000000;

	/* sleep() caps one wait at ten minutes; a longer request is a series
	*  of shorter ones. */
	while (ms > 0)
	{
		chunk = ms > NANOSLEEP_CHUNK_MS ? NANOSLEEP_CHUNK_MS : (int)ms;
		sleep(chunk);
		ms -= chunk;
	}

	if (urem != 0)
	{
		memset(&zero, 0, sizeof(zero));
		copy_to_user(urem, &zero, sizeof(zero));
	}
	return 0;
}
