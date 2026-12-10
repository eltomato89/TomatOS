/* TomatOS - ps: the tasks
*  Desc: One row per task from kinfo(TOS_KI_TASK).
*
*  Kernel tasks and programs share one table and one pid space -- a pid is
*  a slot of the task manager -- so they are listed together; the KIND
*  column says which is which. A program's memory is the frames its own
*  address space maps; a kernel task has none of its own and shows "-".
*
*  Until v0.9 the kernel shell's "ps" asked the task manager to print its
*  table, which had no columns, no parent and no time. The time is new:
*  the scheduler charges every tick to the task it interrupted (tasks.c),
*  so CPU is milliseconds on the processor, sampled once a millisecond.
*/
#include <stdio.h>
#include <tomatos/sys.h>

static const char *state_name(uint32_t s)
{
	switch (s)
	{
	case TOS_KI_TASK_READY:     return "ready";
	case TOS_KI_TASK_RUNNING:   return "running";
	case TOS_KI_TASK_BLOCKED:   return "waiting";
	case TOS_KI_TASK_SUSPENDED: return "stopped";
	case TOS_KI_TASK_ZOMBIE:    return "ended";
	default:                    return "?";
	}
}

int main(int argc, char **argv)
{
	tos_ki_task t;
	char mem[12];
	uint32_t i;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: ps\n");
		iprintf("          list the tasks: kernel tasks and programs alike\n");
		return 2;
	}

	iprintf("%5s %5s  %-8s %-7s %4s %9s %8s  %s\n", "PID", "PPID", "STATE",
	        "KIND", "PRI", "CPU ms", "MEM KiB", "NAME");
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_TASK, i, &t, sizeof(t));
		if (rc < 0) break;

		if ((t.flags & TOS_KI_TASK_USER) && t.state != TOS_KI_TASK_ZOMBIE)
			siprintf(mem, "%lu", (unsigned long)t.mem_kib);
		else
			siprintf(mem, "-");
		iprintf("%5ld %5ld  %-8s %-7s %4lu %9lu %8s  %s\n", (long)t.pid,
		        (long)t.ppid, state_name(t.state),
		        (t.flags & TOS_KI_TASK_USER) ? "program" : "kernel",
		        (unsigned long)t.priority, (unsigned long)t.cpu_ms, mem,
		        t.name);
	}

	if (rc != -TOS_ENOENT)
	{
		iprintf("ps: the kernel does not say (%d).\n", rc);
		return 1;
	}
	return 0;
}
