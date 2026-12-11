/* TomatOS - the kernel's last task
*  Desc: The banner, the status bar task, and the shell's loop: a line is
*        read, a built-in runs, anything else is a program (shell.c).
*
*  The built-ins are what a program cannot do: the self-tests (selftest.c),
*  the task manager, cd and pwd on the shell's own working directory, and
*  reboot. Everything else that used to be here is in /BIN since v0.9 --
*  docs/commands.md says what went where.
*/
#include <system.h>
#include <string.h>
#include <stdio.h>
#include <config.h>
#include <shell.h>

void taskmanager(char *cmd);

void update_infobar() {
	while(1)
	{
		display_update_statusbar();
		sleep(10);
	}
}

const char *tomatos_version(void)
{
	return TOMATOS_VERSION;
}

const char *tomatos_build(void)
{
	return TOMATOS_BUILD;
}

void main()
{
	char cmd[256];
	char word[100];

	/* TOMATOS_VERSION and TOMATOS_BUILD come from the Makefile. The build
	*  stamp is the date of the commit being built rather than today's date,
	*  which is what keeps two builds of the same source byte-identical --
	*  and it is also the more useful of the two answers, since it says what
	*  is in the image rather than when somebody happened to compile it. The
	*  defaults below only apply to a build from outside a git checkout. */
	printf("eltomato's TomatOS %s [Build %s]\n",
	       TOMATOS_VERSION, TOMATOS_BUILD);
	printf("(c) Copyright 2006-2026 Jens Köhler\n\n");

	taskmgr_task_start(taskmgr_add_task( update_infobar, "Statusbar Update Task", TASK_PRIORITY_HIGH ));

	/* The SSH server, if /ETC/SYSTEM.CFG asks for it -- in the background,
	   screen or no screen. Then straight into the desktop when there is a
	   screen for it. That returns as soon as the desktop has the screen,
	   and the prompt below is then the one its Terminal shows. */
	scan_prompt(SHELL_PROMPT);
	run_sshd();
	run_autostart(config_autostart());

	do{
		printf("\n%s", SHELL_PROMPT);

		scan(cmd);
		shell_command_starts();

		/* prmv() returns a pointer to a static buffer -- the first word is
		   therefore saved away before prmv() is called again anywhere else
		   (e.g. in taskmanager()). */
		strcpy(word, prmv(0, cmd));

		/* strcmp() now returns 0 on equality (the usual C semantics). */
		if(strcmp(word, "taskmgr") == 0) taskmanager(cmd);
		else if(strcmp(word, "mem") == 0) memory(cmd);
		else if(strcmp(word, "page") == 0) paging(cmd);
		else if(strcmp(word, "user") == 0) usermode(cmd);
		else if(strcmp(word, "reboot") == 0) reboot();
		else if(strcmp(word, "help") == 0) help();
		else if(strcmp(word, "cd") == 0) shell_cd(cmd);
		else if(strcmp(word, "pwd") == 0) shell_pwd();
		else if(strcmp(word, "exit") == 0) ; /* handled by the loop condition */
		/* Only an empty input silently brings up a new prompt. Everything
		   else is not necessarily a mistake: a word this list does not know
		   may be the name of a program on the disk, and run_program() is
		   what looks. "Unknown command" is what it says when there is no
		   such program either. */
		else if(word[0] != EOS) run_program(word, cmd);

	} while(strcmp(cmd, "exit") != 0);

	//taskmgr_killall();

	cls();
	printf("It is now safe to turn off your computer!");

	/* main() runs as a task and must not return. */
	for(;;);
}

void taskmanager(char *cmd)
{
	if(prmc(cmd)==0)
	{
		printf("Syntax: taskmgr [-l] [-k pid] [-s pid] [-r pid]\n");
		printf("\t-l        List tasks\n");
		printf("\t-k PID    Kill task\n");
		printf("\t-s PID    Suspend task\n");
		printf("\t-r PID    Resume task\n");
	}

	/* strcmp() returns 0 on equality -- the return value must therefore no
	   longer be used directly as a truth value. */
	if(strcmp(prmv(1, cmd), "-l") == 0) //List tasks
	{
		taskmgr_list_tasks();
	}

	if(strcmp(prmv(1, cmd), "-k") == 0) //Kill PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_kill(atoi(prmv(2, cmd)), 0, "Canceled by user");
		}
	}

	if(strcmp(prmv(1, cmd), "-s") == 0) //Suspend PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_suspend(atoi(prmv(2, cmd)));
		}
	}
	if(strcmp(prmv(1, cmd), "-r") == 0) //Resume PID
	{
		if(prmc(cmd) < 2)
		{
			printf("No PID given!\n");
		} else {
			taskmgr_task_start(atoi(prmv(2, cmd)));
		}
	}

}
