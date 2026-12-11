/* TomatOS - the kernel shell
*  Desc: What main.c's loop calls in shell.c and selftest.c.
*/
#ifndef __SHELL_H
#define __SHELL_H

/* What the shell prints before each command. Given to scan() as well,
*  which prints it again when the screen comes back to the console with a
*  line half typed in the desktop's Terminal (scan_prompt() in kb.c). */
#define SHELL_PROMPT "@TomatOS> "

/* shell.c */
extern void run_program(const char *word, char *cmd);  /* /BIN/WORD.ELF   */
extern void run_autostart(const char *line);  /* the desktop, at boot     */
extern void run_sshd(void);                   /* sshd = on, at boot       */
extern void shell_command_starts(void);
extern void shell_cd(char *cmd);
extern void shell_pwd(void);
extern void help(void);

/* selftest.c */
extern void memory(char *cmd);                /* mem [-t]                 */
extern void paging(char *cmd);                /* page [-t|-f]             */
extern void usermode(char *cmd);              /* user [-t|-i]             */

#endif
