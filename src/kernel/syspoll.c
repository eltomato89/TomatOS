/* TomatOS - poll()
*  Desc: Waiting for several descriptors at once.
*
*  poll(fds, n, timeout_ms) asks every descriptor's kind what is true about
*  it right now (its kfile_ops poll(), rule 4 in proc.h), writes the answers
*  back, and returns how many descriptors have one. When none has, it waits
*  for something that may change an answer, and asks again.
*
*  THE WAIT IS THE HARD PART, and it is harder here than anywhere else in the
*  kernel. Every other waiter tests its condition with interrupts off and
*  then blocks, which is what closes the lost-wakeup race (system.h). poll()
*  cannot: a socket's answer comes from the network stack, which is behind a
*  sleeping lock (net.h), and a sleeping lock with interrupts off is a
*  machine that never wakes up. So the descriptors are asked with interrupts
*  on, and a wake that lands while they are being asked would be lost --
*  the descriptor answered "no" a moment before, and the task then blocks
*  for an event that has already happened.
*
*  The wake counter closes that window instead (tasks.c, task_wake_count()):
*
*    1. read the counter;
*    2. ask every descriptor, interrupts on, collecting the channels they
*       name -- up to four distinct ones, which is what task_wait_any() takes;
*    3. write the answers out;
*    4. if nothing was ready: interrupts off, and block only if the counter
*       has not moved since step 1. Any task_wake() in between, on any
*       channel, means some answer may have changed, so the loop goes round
*       again instead.
*
*  Two things bound what that costs. A wake that has nothing to do with
*  these descriptors sends the loop round once more, which is a few calls
*  to poll() operations. And a descriptor whose channel did not make the
*  four -- or a change nobody wakes for, like a TCP timer giving up -- is
*  seen within POLL_STEP_MS anyway, because no single wait lasts longer.
*
*  The timeout is in milliseconds: any negative value waits for ever, as on
*  Linux -- POSIX names only -1, and a program ported from Linux may pass
*  another -- 0 does not wait at all, and anything else is measured from the
*  start of the call. There are no signals, so poll() never ends with EINTR.
*/
#include <system.h>
#include <proc.h>
#include <sysimpl.h>
#include <uaccess.h>

/* The longest one wait lasts; see the head of this file. */
#define POLL_STEP_MS     50

/* What task_wait_any() takes at most. */
#define POLL_CHANNELS     4

/* Where revents sits in a tos_pollfd. Only revents is written back: fd and
*  events are the caller's, and stay exactly as the caller left them. */
#define POLL_REVENTS_OFF  6

/* The bits a descriptor reports whether asked for them or not, as POSIX
*  says: an error, a hang-up and a descriptor that is not open. */
#define POLL_ALWAYS  (TOS_POLLERR | TOS_POLLHUP | TOS_POLLNVAL)

static unsigned long irq_save_poll(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void irq_restore_poll(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* Asks every descriptor once and writes revents. Answers how many are
*  ready; the channels to wait on go into chans, *nch of them. */
static int poll_scan(proc *p, uint32_t ufds, uint32_t n,
                     const void **chans, int *nch)
{
	tos_pollfd pfd;
	const void *chan;
	kfile *f;
	int16_t revents;
	int ready;
	int mask;
	int known;
	uint32_t i;
	int j;

	ready = 0;
	*nch  = 0;

	for (i = 0; i < n; i++)
	{
		/* The whole array was checked writable on the way in, and only
		*  this task edits its own half of the address space. */
		copy_from_user(&pfd, ufds + i * sizeof(pfd), sizeof(pfd));

		revents = 0;

		/* A negative descriptor is a hole the caller left on purpose:
		*  POSIX says it is skipped and reports nothing. */
		if (pfd.fd >= 0)
		{
			f = proc_file(p, pfd.fd);
			if (f == 0)
			{
				revents = TOS_POLLNVAL;
			}
			else if (f->ops->poll == 0)
			{
				/* A kind whose answer never changes: a file is always
				*  readable and always writable. */
				revents = (int16_t)(pfd.events & (TOS_POLLIN | TOS_POLLOUT));
			}
			else
			{
				chan = 0;
				mask = f->ops->poll(f, pfd.events, &chan);
				revents = (int16_t)(mask & (pfd.events | POLL_ALWAYS));

				if (revents == 0 && chan != 0)
				{
					known = 0;
					for (j = 0; j < *nch; j++)
						if (chans[j] == chan) known = 1;
					if (!known && *nch < POLL_CHANNELS)
						chans[(*nch)++] = chan;
				}
			}
		}

		pfd.revents = revents;
		copy_to_user(ufds + i * sizeof(pfd) + POLL_REVENTS_OFF, &pfd.revents,
		             sizeof(pfd.revents));

		if (revents != 0) ready++;
	}

	return ready;
}

/* poll(tos_pollfd *fds, n, timeout_ms) -> ready descriptors, 0 on timeout */
int sys_poll(struct regs *r)
{
	const void *chans[POLL_CHANNELS];
	unsigned long irq;
	uint32_t ufds;
	uint32_t n;
	uint32_t start;
	uint32_t elapsed;
	uint32_t seen;
	proc *p;
	int timeout;
	int ready;
	int nch;
	int wait;

	ufds    = (uint32_t)r->ebx;
	n       = (uint32_t)r->ecx;
	timeout = (int)r->edx;

	if (n > TOS_POLL_MAX) return -TOS_EINVAL;
	if (n > 0 && !user_range_ok(ufds, n * (uint32_t)sizeof(tos_pollfd), 1))
		return -TOS_EFAULT;

	p = proc_self();
	if (p == 0) return -TOS_ENOMEM;

	/* Milliseconds whatever the timer's rate, in 32 bits: differences
	*  stay right across the wrap, which is all a timeout needs. */
	start = (uint32_t)timer_ms64();

	for (;;)
	{
		seen  = task_wake_count();
		ready = poll_scan(p, ufds, n, chans, &nch);

		if (ready > 0 || timeout == 0) return ready;

		wait = POLL_STEP_MS;
		if (timeout > 0)
		{
			elapsed = (uint32_t)timer_ms64() - start;
			if (elapsed >= (uint32_t)timeout) return 0;
			if ((uint32_t)timeout - elapsed < (uint32_t)wait)
				wait = (int)((uint32_t)timeout - elapsed);
		}

		irq = irq_save_poll();
		if (task_wake_count() == seen)
			task_wait_any(chans, nch, wait);
		irq_restore_poll(irq);
	}
}
