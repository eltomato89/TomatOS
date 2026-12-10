/* TomatOS - the console's line discipline
*  Desc: Canonical and raw input for the console descriptor, termios.
*
*  Not written yet: stream B of v0.8 (docs/posix-milestone.md). Until then
*  fdcon.c reads one key per call, and there are no settings to undo when
*  a program ends.
*/
#include <system.h>
#include <proc.h>

void tty_task_gone(int pid)
{
	(void)pid;
}
