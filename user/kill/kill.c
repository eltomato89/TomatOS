/* TomatOS - kill: end a program
*  Desc: kill() on one or more pids.
*
*      kill PID...          end each program (SIGTERM)
*      kill -SIG PID...     with that signal: a number, or TERM, KILL, INT,
*                           HUP
*
*  A program is ended, never stopped: TomatOS has no stopped state, so the
*  signals that would stop one are refused by the kernel. A kernel task --
*  the shell, the DHCP task, the status bar -- is no process and cannot be
*  signalled; the console's "taskmgr -k" is the rescue tool for those.
*/
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tomatos/sys.h>

static int signal_number(const char *name)
{
	static const struct { const char *name; int sig; } names[] = {
		{ "HUP", SIGHUP }, { "INT", SIGINT }, { "KILL", SIGKILL },
		{ "TERM", SIGTERM }
	};
	unsigned i;
	char *end;
	long n;

	if (strncmp(name, "SIG", 3) == 0) name += 3;
	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (strcasecmp(name, names[i].name) == 0) return names[i].sig;

	n = strtol(name, &end, 10);
	if (*name != '\0' && *end == '\0' && n > 0 && n < 32) return (int)n;
	return -1;
}

static void usage(void)
{
	iprintf("Syntax: kill [-SIG] PID...\n");
	iprintf("          end each program; \"ps\" lists the pids\n");
	iprintf("  -SIG    a signal number, or TERM (the default), KILL, INT, HUP\n");
}

int main(int argc, char **argv)
{
	tos_ki_task t;
	char *end;
	long pid;
	int status;
	int found;
	int first;
	int sig;
	int i;
	uint32_t k;

	sig = SIGTERM;
	first = 1;
	if (argc > 1 && argv[1][0] == '-' && argv[1][1] != '\0')
	{
		sig = signal_number(argv[1] + 1);
		if (sig < 0)
		{
			iprintf("kill: %s is not a signal.\n", argv[1]);
			usage();
			return 2;
		}
		first = 2;
	}
	if (first >= argc)
	{
		usage();
		return 2;
	}

	status = 0;
	for (i = first; i < argc; i++)
	{
		pid = strtol(argv[i], &end, 10);
		if (*argv[i] == '\0' || *end != '\0' || pid <= 0)
		{
			iprintf("kill: %s is not a pid.\n", argv[i]);
			status = 1;
			continue;
		}

		if (kill((pid_t)pid, sig) == 0)
			continue;

		status = 1;
		if (errno != ESRCH)
		{
			iprintf("kill: %ld: %s\n", pid, strerror(errno));
			continue;
		}

		/* No process -- but perhaps a kernel task, which is worth telling
		*  apart from a pid that is simply not there. */
		found = 0;
		for (k = 0; tos_kinfo(TOS_KI_TASK, k, &t, sizeof(t)) >= 0; k++)
		{
			if (t.pid != pid) continue;
			found = 1;
			break;
		}
		if (found)
			iprintf("kill: %ld is the kernel task \"%s\", not a program --\n"
			        "      \"taskmgr -k %ld\" at the console stops it.\n",
			        pid, t.name, pid);
		else
			iprintf("kill: there is no task %ld.\n", pid);
	}
	return status;
}
