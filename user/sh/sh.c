/* TomatOS - sh: a shell of its own, in ring 3
*  Desc: What the desktop's Terminal and an SSH login run: a command line
*        with a line editor, pipelines, redirections and job control on a
*        terminal -- the kernel shell's job, done the POSIX way by an
*        ordinary program.
*
*  WHY A SECOND SHELL. The kernel shell (src/kernel/shell.c) belongs to the
*  console: it reads the keyboard itself, waits for one program at a time
*  and ends it with Ctrl+C by pid. A terminal that is not the console -- a
*  pty, behind a window or a network connection -- needs a shell that is a
*  program on it, reading its terminal with read() and handing it to one
*  job after another. That is this one; it runs at the console just as
*  well, as "sh".
*
*  WHAT IT UNDERSTANDS
*    - words, 'single' and "double" quotes, backslash, $VAR, ${VAR}, $?,
*      $$ and ~ -- expanded when the command runs, not when the line is
*      read, so "false; echo $?" prints 1. A variable's value is one word:
*      there is no field splitting, and no wildcards.
*    - ; && || between pipelines, | inside one, and < > >> 2> 2>> 2>&1.
*    - builtins: cd pwd exit export unset echo help type. Every variable is
*      exported: there is one kind, the environment.
*    - "sh -c COMMANDS" and "sh FILE" run commands and exit; "sh" on a
*      terminal reads lines with the editor, and from anything else reads
*      lines plainly.
*    - "&" is refused, with the reason: a job here cannot be stopped and
*      resumed, so a background job could never be brought back.
*
*  JOB CONTROL. On a terminal every pipeline is a process group of its own
*  (spawnv() with TOS_SPAWN_PGROUP, so that the group exists before the
*  first instruction of the job) and becomes the terminal's foreground
*  group for as long as it runs. Ctrl+C typed then reaches the job and
*  nothing else (src/kernel/pty.c, tty.c); the shell gets the terminal
*  back when the job is over. A job that puts up a window -- calc, files --
*  is left running beside the shell, as the kernel shell does: the prompt
*  comes back, and the window stays.
*
*  THE LINE EDITOR draws with nothing but the characters it was given,
*  backspace and spaces, so that it works the same on a pty and on the
*  console, which knows no escape sequences. Arrows, Home, End and Delete
*  arrive as xterm sequences on a pty; on the console there are the
*  Emacs keys Ctrl+A E B F P N K U W D. Tab completes command names (/BIN,
*  the builtins) and paths.
*/
#define _GNU_SOURCE 1         /* pipe2() */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <tomatos/sys.h>

extern char **environ;

#define LINE_MAX_SH    1024
#define TOK_MAX         128
#define ARG_MAX_SH       64
#define PIPE_MAX          8
#define STORE_MAX      4096
#define HIST_MAX         32
#define POLL_MS          50

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

static void put(int fd, const char *s, int n)
{
	int w;

	while (n > 0)
	{
		w = (int)write(fd, s, (size_t)n);
		if (w <= 0) return;
		s += w;
		n -= w;
	}
}

static void puts_fd(int fd, const char *s)
{
	put(fd, s, (int)strlen(s));
}

static void say(int fd, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
	put(fd, buf, n);
}

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

static int last_status;
static int interactive;      /* reading lines from a terminal with the editor */
static int job_control;      /* and the terminal takes foreground groups      */
static int tty_ok;           /* saved_tio holds the terminal's settings       */
static int tty_leader;       /* we lead the terminal's session: Ctrl+C spares us */
static struct termios saved_tio;
static pid_t shell_pgrp;

static const char *const builtin_names[] = {
	"cd", "echo", "exit", "export", "help", "pwd", "type", "unset", 0
};

/* ------------------------------------------------------------------ */
/* Tokens                                                              */
/* ------------------------------------------------------------------ */

enum
{
	T_WORD, T_PIPE, T_AND, T_OR, T_SEMI, T_AMP,
	T_IN, T_OUT, T_APPEND, T_ERR, T_ERRAPP, T_ERR2OUT
};

struct tok
{
	int   type;
	char *text;      /* T_WORD: the word as typed, quotes and all */
};

struct line
{
	struct tok tok[TOK_MAX];
	int        n;
	char       store[STORE_MAX];
};

static int is_redir(int type)
{
	return type >= T_IN;
}

static int is_sep(int type)
{
	return type == T_AND || type == T_OR || type == T_SEMI || type == T_AMP;
}

/* Splits s into tokens. Words are kept as typed -- expansion happens when
*  the command runs. 0, or -1 with a message on fd 2. */
static int lex(const char *s, struct line *l)
{
	int used;
	int q;
	char c;

	l->n = 0;
	used = 0;

	for (;;)
	{
		while (*s == ' ' || *s == '\t' || *s == '\r') s++;
		if (*s == '\0') return 0;
		if (*s == '#')
		{
			while (*s != '\0' && *s != '\n') s++;
			continue;
		}
		if (l->n >= TOK_MAX)
		{
			puts_fd(2, "sh: the line has too many words\n");
			return -1;
		}

		l->tok[l->n].text = 0;
		c = *s;
		if (c == '\n' || c == ';') { l->tok[l->n++].type = T_SEMI; s++; continue; }
		if (c == '|')
		{
			if (s[1] == '|') { l->tok[l->n++].type = T_OR; s += 2; }
			else             { l->tok[l->n++].type = T_PIPE; s++; }
			continue;
		}
		if (c == '&')
		{
			if (s[1] == '&') { l->tok[l->n++].type = T_AND; s += 2; }
			else             { l->tok[l->n++].type = T_AMP; s++; }
			continue;
		}
		if (c == '<') { l->tok[l->n++].type = T_IN; s++; continue; }
		if (c == '>')
		{
			if (s[1] == '>') { l->tok[l->n++].type = T_APPEND; s += 2; }
			else             { l->tok[l->n++].type = T_OUT; s++; }
			continue;
		}
		if (c == '2' && s[1] == '>')
		{
			if (s[2] == '>')                    { l->tok[l->n++].type = T_ERRAPP; s += 3; }
			else if (s[2] == '&' && s[3] == '1') { l->tok[l->n++].type = T_ERR2OUT; s += 4; }
			else                                 { l->tok[l->n++].type = T_ERR; s += 2; }
			continue;
		}

		/* A word: up to unquoted blank or operator. */
		l->tok[l->n].type = T_WORD;
		l->tok[l->n].text = l->store + used;
		q = 0;
		while (*s != '\0')
		{
			c = *s;
			if (q == 0 && (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
			               c == ';' || c == '|' || c == '&' || c == '<' ||
			               c == '>'))
				break;
			if (used >= STORE_MAX - 3)
			{
				puts_fd(2, "sh: the line is too long\n");
				return -1;
			}
			if (c == '\\' && q != '\'' && s[1] != '\0')
			{
				l->store[used++] = *s++;
				l->store[used++] = *s++;
				continue;
			}
			if (q == 0 && (c == '\'' || c == '"')) q = c;
			else if (q == c) q = 0;
			l->store[used++] = *s++;
		}
		if (q != 0)
		{
			say(2, "sh: a %c quote is not closed\n", q);
			return -1;
		}
		l->store[used++] = '\0';
		l->n++;
	}
}

static const char *tok_name(int type)
{
	switch (type)
	{
		case T_PIPE:    return "|";
		case T_AND:     return "&&";
		case T_OR:      return "||";
		case T_SEMI:    return ";";
		case T_AMP:     return "&";
		case T_IN:      return "<";
		case T_OUT:     return ">";
		case T_APPEND:  return ">>";
		case T_ERR:     return "2>";
		case T_ERRAPP:  return "2>>";
		case T_ERR2OUT: return "2>&1";
		default:        return "word";
	}
}

/* The whole line is checked before any of it runs: a typo at its end must
*  not leave the beginning done. */
static int check_syntax(const struct line *l)
{
	int words;
	int i;
	int t;

	words = 0;
	for (i = 0; i < l->n; i++)
	{
		t = l->tok[i].type;
		if (t == T_AMP)
		{
			puts_fd(2, "sh: & is not supported: a job cannot be stopped "
			           "and brought back on TomatOS, so it could never be "
			           "waited for again. Programs with a window run "
			           "beside the shell by themselves.\n");
			return -1;
		}
		if (t == T_WORD) { words++; continue; }
		if (is_redir(t))
		{
			if (t == T_ERR2OUT) continue;
			if (i + 1 >= l->n || l->tok[i + 1].type != T_WORD)
			{
				say(2, "sh: %s needs a file name\n", tok_name(t));
				return -1;
			}
			i++;
			words++;
			continue;
		}
		/* | && || ; */
		if (words == 0 && !(t == T_SEMI && (i == 0 || l->tok[i - 1].type == T_SEMI)))
		{
			say(2, "sh: nothing before %s\n", tok_name(t));
			return -1;
		}
		if (t != T_SEMI && (i + 1 >= l->n || is_sep(l->tok[i + 1].type) ||
		                    l->tok[i + 1].type == T_PIPE))
		{
			say(2, "sh: nothing after %s\n", tok_name(t));
			return -1;
		}
		words = 0;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Expansion                                                           */
/* ------------------------------------------------------------------ */

static int name_char(char c, int first)
{
	if (c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
		return 1;
	return !first && c >= '0' && c <= '9';
}

static void add(char *out, int *n, int size, const char *s)
{
	while (*s != '\0' && *n < size - 1) out[(*n)++] = *s++;
}

/* The word as the program gets it. Returns 1 if there is a word -- an
*  unquoted $UNSET is none, "" is one -- and 0 if not. */
static int expand(const char *w, char *out, int size)
{
	char name[64];
	char num[16];
	const char *v;
	int quoted;
	int n;
	int k;
	int q;

	n = 0;
	q = 0;
	quoted = 0;

	if (w[0] == '~' && (w[1] == '\0' || w[1] == '/'))
	{
		v = getenv("HOME");
		add(out, &n, size, (v != 0 && v[0] != '\0') ? v : "/");
		w++;
	}

	while (*w != '\0')
	{
		if (q != '"' && *w == '\'' && q == 0) { q = '\''; quoted = 1; w++; continue; }
		if (q == '\'' && *w == '\'') { q = 0; w++; continue; }
		if (q == '\'')
		{
			if (n < size - 1) out[n++] = *w;
			w++;
			continue;
		}
		if (*w == '"') { q = (q == '"') ? 0 : '"'; quoted = 1; w++; continue; }
		if (*w == '\\' && w[1] != '\0')
		{
			if (q == '"' && strchr("$`\"\\", w[1]) == 0)
			{
				if (n < size - 1) out[n++] = '\\';
			}
			w++;
			if (n < size - 1) out[n++] = *w;
			w++;
			continue;
		}
		if (*w == '$')
		{
			if (w[1] == '?')
			{
				snprintf(num, sizeof(num), "%d", last_status);
				add(out, &n, size, num);
				w += 2;
				continue;
			}
			if (w[1] == '$')
			{
				snprintf(num, sizeof(num), "%d", (int)getpid());
				add(out, &n, size, num);
				w += 2;
				continue;
			}
			if (w[1] == '{')
			{
				k = 0;
				w += 2;
				while (*w != '\0' && *w != '}')
				{
					if (k < (int)sizeof(name) - 1) name[k++] = *w;
					w++;
				}
				if (*w == '}') w++;
				name[k] = '\0';
				v = getenv(name);
				if (v != 0) add(out, &n, size, v);
				continue;
			}
			if (name_char(w[1], 1))
			{
				k = 0;
				w++;
				while (name_char(*w, k == 0))
				{
					if (k < (int)sizeof(name) - 1) name[k++] = *w;
					w++;
				}
				name[k] = '\0';
				v = getenv(name);
				if (v != 0) add(out, &n, size, v);
				continue;
			}
		}
		if (n < size - 1) out[n++] = *w;
		w++;
	}
	out[n] = '\0';
	return n > 0 || quoted;
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

struct cmd
{
	char *argv[ARG_MAX_SH + 1];
	int   argc;
	char *in;
	char *out;
	char *err;
	int   out_append;
	int   err_append;
	int   err_to_out;
};

static char *dup_word(const char *raw, int *had)
{
	char buf[LINE_MAX_SH];
	char *s;

	*had = expand(raw, buf, sizeof(buf));
	if (!*had) return 0;
	s = malloc(strlen(buf) + 1);
	if (s != 0) strcpy(s, buf);
	return s;
}

static void cmd_free(struct cmd *c)
{
	int i;

	for (i = 0; i < c->argc; i++) free(c->argv[i]);
	free(c->in);
	free(c->out);
	free(c->err);
	memset(c, 0, sizeof(*c));
}

/* One command of a pipeline, tokens [*pos, ...) up to | or a separator,
*  expanded now. 0, or -1 with a message. */
static int cmd_build(const struct line *l, int *pos, struct cmd *c)
{
	char **slot;
	char *w;
	int had;
	int t;

	memset(c, 0, sizeof(*c));
	while (*pos < l->n)
	{
		t = l->tok[*pos].type;
		if (t == T_PIPE || is_sep(t)) break;
		(*pos)++;

		if (t == T_WORD)
		{
			w = dup_word(l->tok[*pos - 1].text, &had);
			if (!had) continue;
			if (w == 0 || c->argc >= ARG_MAX_SH)
			{
				free(w);
				puts_fd(2, "sh: too many words in a command\n");
				return -1;
			}
			c->argv[c->argc++] = w;
			continue;
		}
		if (t == T_ERR2OUT)
		{
			/* "2>f 2>&1": the later one wins, and the file is not
			*  opened at all. It used to be opened and then replaced by
			*  stdout, and a builtin run in the shell itself never
			*  closed it -- one descriptor lost per command. */
			c->err_to_out = 1;
			free(c->err);
			c->err = 0;
			c->err_append = 0;
			continue;
		}

		w = dup_word(l->tok[*pos].text, &had);
		(*pos)++;
		if (w == 0)
		{
			puts_fd(2, "sh: a redirection without a file name\n");
			return -1;
		}
		slot = (t == T_IN) ? &c->in :
		       (t == T_OUT || t == T_APPEND) ? &c->out : &c->err;
		free(*slot);
		*slot = w;
		if (t == T_OUT) c->out_append = 0;
		if (t == T_APPEND) c->out_append = 1;
		if (t == T_ERR) { c->err_append = 0; c->err_to_out = 0; }
		if (t == T_ERRAPP) { c->err_append = 1; c->err_to_out = 0; }
	}
	c->argv[c->argc] = 0;
	return 0;
}

static int find_builtin(const char *name)
{
	int i;

	for (i = 0; builtin_names[i] != 0; i++)
		if (strcmp(builtin_names[i], name) == 0) return i;
	return -1;
}

static int is_file(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* The file a command name runs: a name with a slash as it is, any other
*  looked for in each directory of PATH (/BIN if unset), as NAME and then
*  as NAME.ELF -- the name programs have on the volume. 1 and out, or 0. */
static int find_program(const char *name, char *out, int size)
{
	const char *dirs;
	const char *end;
	int dlen;
	int nlen;
	int i;

	if (strchr(name, '/') != 0)
	{
		if ((int)strlen(name) >= size) return 0;
		strcpy(out, name);
		return is_file(out);
	}

	dirs = getenv("PATH");
	if (dirs == 0 || dirs[0] == '\0') dirs = "/BIN";
	nlen = (int)strlen(name);

	for (;;)
	{
		end = strchr(dirs, ':');
		dlen = end != 0 ? (int)(end - dirs) : (int)strlen(dirs);
		if (dlen > 0 && dlen + nlen + 6 < size)
		{
			memcpy(out, dirs, (size_t)dlen);
			out[dlen] = '/';
			strcpy(out + dlen + 1, name);
			if (is_file(out)) return 1;
			if (strchr(name, '.') == 0)
			{
				for (i = dlen + 1; out[i] != '\0'; i++)
					if (out[i] >= 'a' && out[i] <= 'z') out[i] -= 'a' - 'A';
				strcat(out, ".ELF");
				if (is_file(out)) return 1;
			}
		}
		if (end == 0) return 0;
		dirs = end + 1;
	}
}

/* ------------------------------------------------------------------ */
/* Builtins                                                            */
/* ------------------------------------------------------------------ */

static void restore_tty(void)
{
	if (tty_ok) tcsetattr(0, TCSANOW, &saved_tio);
}

/* CTRL+C AND THE SHELL. A signal here only ever ends a program -- there
*  are no handlers, and SIG_IGN changes nothing (docs/processes.md) -- so
*  the shell cannot catch Ctrl+C; it can only make sure Ctrl+C never
*  means it. Ctrl+C ends the terminal's foreground group when ISIG is on,
*  so the rule is: whenever the shell's own group is in front, ISIG is
*  off. The terminal is given to a job with ISIG still off and switched
*  on only once the job's group is in front (give_terminal()); it is
*  switched off again before the shell takes the terminal back
*  (take_terminal()). Ctrl+C typed while the shell is in front is then a
*  byte, 3, which the line editor reads as "drop this line". The old
*  order -- the job's settings first, ISIG on, then spawn, then
*  tcsetpgrp() -- left the length of a spawn, and after every job the
*  time until the next prompt, in which Ctrl+C ended the shell, and with
*  it an SSH login or the Terminal's session.
*
*  THE LEADER IS SPARED. Since the end of v0.10 a pty never ends its
*  session's leader on Ctrl+C (pty_sig() in the kernel) -- the stand-in
*  for a Unix shell ignoring SIGINT. The shell the Terminal or sshd starts
*  is that leader (tty_leader), so it keeps ISIG on throughout, and the
*  dance above is only for a shell that is not: one started from another
*  shell, in a job's group. The dance had a hole the leader no longer
*  has: a job runs before give_terminal() switches ISIG on, and one that
*  read the settings at once -- ttytest did, and so does any program that
*  saves them to restore later -- got them without ISIG, and kept Ctrl+C
*  off for its whole run.
*
*  Without job control (a terminal that refuses tcsetpgrp()) nothing can
*  be done: Ctrl+C there is for the shell's own group, and the job gets
*  the plain settings as before. */
static void shell_tty(void)
{
	struct termios t;

	if (!tty_ok) return;
	if (!job_control || tty_leader)
	{
		restore_tty();
		return;
	}
	t = saved_tio;
	t.c_lflag &= ~(tcflag_t)ISIG;
	tcsetattr(0, TCSANOW, &t);
}

static int same_tio(const struct termios *a, const struct termios *b)
{
	return a->c_iflag == b->c_iflag && a->c_oflag == b->c_oflag &&
	       a->c_cflag == b->c_cflag && a->c_lflag == b->c_lflag &&
	       memcmp(a->c_cc, b->c_cc, sizeof(a->c_cc)) == 0;
}

/* The job's group in front, then ISIG on -- but only if the settings are
*  still the shell's quiet ones: the job is already running, and one that
*  has set its own (ssh's raw mode, a password prompt without echo) must
*  keep them. A group that has ended already cannot be put in front; the
*  shell then stays there, quiet, and the next program of the pipeline
*  founds the job's group anew (run_pipeline()). */
static void give_terminal(pid_t pgid)
{
	struct termios now, quiet;

	if (tcsetpgrp(0, pgid) != 0) return;
	if (tty_ok && tcgetattr(0, &now) == 0)
	{
		quiet = saved_tio;
		quiet.c_lflag &= ~(tcflag_t)ISIG;
		if (same_tio(&now, &quiet)) tcsetattr(0, TCSANOW, &saved_tio);
	}
}

/* ISIG off first, then the shell's group in front. */
static void take_terminal(void)
{
	shell_tty();
	tcsetpgrp(0, shell_pgrp);
}

static void set_pwd(void)
{
	char cwd[TOS_PATH_MAX];

	if (getcwd(cwd, sizeof(cwd)) != 0) setenv("PWD", cwd, 1);
}

static int bi_cd(struct cmd *c, int out, int err)
{
	const char *dir;

	(void)out;
	dir = c->argc > 1 ? c->argv[1] : getenv("HOME");
	if (dir == 0 || dir[0] == '\0') dir = "/";
	if (chdir(dir) != 0)
	{
		say(err, "cd: %s: %s\n", dir, strerror(errno));
		return 1;
	}
	set_pwd();
	return 0;
}

static int bi_pwd(struct cmd *c, int out, int err)
{
	char cwd[TOS_PATH_MAX];

	(void)c;
	if (getcwd(cwd, sizeof(cwd)) == 0)
	{
		say(err, "pwd: %s\n", strerror(errno));
		return 1;
	}
	say(out, "%s\n", cwd);
	return 0;
}

static int bi_exit(struct cmd *c, int out, int err)
{
	(void)out;
	(void)err;
	restore_tty();
	exit(c->argc > 1 ? atoi(c->argv[1]) & 0xff : last_status);
	return 0;
}

static int bi_export(struct cmd *c, int out, int err)
{
	char **e;
	char *eq;
	int rc;
	int i;

	if (c->argc == 1)
	{
		for (e = environ; e != 0 && *e != 0; e++) say(out, "%s\n", *e);
		return 0;
	}
	rc = 0;
	for (i = 1; i < c->argc; i++)
	{
		eq = strchr(c->argv[i], '=');
		if (eq == 0) continue;           /* already exported: there is one kind */
		*eq = '\0';
		if (c->argv[i][0] == '\0' || setenv(c->argv[i], eq + 1, 1) != 0)
		{
			say(err, "export: %s: not a name\n", c->argv[i]);
			rc = 1;
		}
		*eq = '=';
	}
	return rc;
}

static int bi_unset(struct cmd *c, int out, int err)
{
	int i;

	(void)out;
	(void)err;
	for (i = 1; i < c->argc; i++) unsetenv(c->argv[i]);
	return 0;
}

static int bi_echo(struct cmd *c, int out, int err)
{
	int nl;
	int i;

	(void)err;
	nl = 1;
	i = 1;
	if (c->argc > 1 && strcmp(c->argv[1], "-n") == 0) { nl = 0; i = 2; }
	for (; i < c->argc; i++)
	{
		puts_fd(out, c->argv[i]);
		if (i + 1 < c->argc) put(out, " ", 1);
	}
	if (nl) put(out, "\n", 1);
	return 0;
}

static int bi_help(struct cmd *c, int out, int err)
{
	(void)c;
	(void)err;
	puts_fd(out,
		"sh, the TomatOS shell (docs/terminal.md)\n"
		"  builtins:  cd [dir]  pwd  exit [n]  export [NAME=value]...\n"
		"             unset NAME...  echo [-n] words  type name...  help\n"
		"  programs:  any NAME in $PATH (/BIN), as NAME or NAME.ELF\n"
		"  between:   a | b   a ; b   a && b   a || b\n"
		"  files:     < in   > out   >> out   2> err   2>> err   2>&1\n"
		"  words:     'as is'  \"with $VAR\"  \\x  $VAR ${VAR} $? $$  ~\n"
		"  keys:      arrows, Home, End, Del; Ctrl+A E B F K U W P N D;\n"
		"             Tab completes; Ctrl+C ends the job in front\n");
	return 0;
}

static int bi_type(struct cmd *c, int out, int err)
{
	char path[TOS_PATH_MAX];
	int rc;
	int i;

	rc = 0;
	for (i = 1; i < c->argc; i++)
	{
		if (find_builtin(c->argv[i]) >= 0)
			say(out, "%s is a shell builtin\n", c->argv[i]);
		else if (find_program(c->argv[i], path, sizeof(path)))
			say(out, "%s is %s\n", c->argv[i], path);
		else
		{
			say(err, "type: %s: not found\n", c->argv[i]);
			rc = 1;
		}
	}
	return rc;
}

static int run_builtin(int which, struct cmd *c, int out, int err)
{
	switch (which)
	{
		case 0:  return bi_cd(c, out, err);
		case 1:  return bi_echo(c, out, err);
		case 2:  return bi_exit(c, out, err);
		case 3:  return bi_export(c, out, err);
		case 4:  return bi_help(c, out, err);
		case 5:  return bi_pwd(c, out, err);
		case 6:  return bi_type(c, out, err);
		default: return bi_unset(c, out, err);
	}
}

/* ------------------------------------------------------------------ */
/* Running a pipeline                                                  */
/* ------------------------------------------------------------------ */

/* Opens a redirection's file. Close-on-exec, like every descriptor the
*  shell opens for itself: a child gets it only as its 0, 1 or 2. */
static int open_redir(const char *path, int flags, int err)
{
	int fd;

	fd = open(path, flags | O_CLOEXEC, 0666);
	if (fd < 0) say(err, "sh: %s: %s\n", path, strerror(errno));
	return fd;
}

/* Whether pid has a window or the screen (kinfo's TOS_KI_TASK_WINDOW): a
*  job like that runs beside the shell. */
static int has_window(int pid)
{
	tos_ki_task t;
	int i;

	for (i = 0; tos_kinfo(TOS_KI_TASK, (uint32_t)i, &t, sizeof(t)) >= 0; i++)
		if (t.pid == pid) return (t.flags & TOS_KI_TASK_WINDOW) != 0;
	return 0;
}

static void nap(int ms)
{
	tos_timespec ts;

	ts.sec = 0;
	ts.nsec = ms * 1000000;
	ts.reserved = 0;
	tos_nanosleep(&ts, 0);
}

static int status_of(int st)
{
	if (WIFEXITED(st)) return WEXITSTATUS(st);
	if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
	return 1;
}

/* Waits for the job's programs; the status of the last one, or `own` if
*  the last one was never started (a builtin's status, 127 for a command
*  not found). A job whose programs still running include one with a
*  window is left running. */
static int wait_job(pid_t *pids, int n, int own)
{
	int st[PIPE_MAX];
	int left;
	int beside;
	int tick;
	int sig;
	int r;
	int i;

	left = 0;
	for (i = 0; i < n; i++)
	{
		st[i] = -1;
		if (pids[i] > 0) left++;
	}

	beside = 0;
	for (tick = 0; left > 0; tick++)
	{
		for (i = 0; i < n; i++)
		{
			if (pids[i] <= 0 || st[i] != -1) continue;
			r = (int)waitpid(pids[i], &st[i], WNOHANG);
			if (r == pids[i]) left--;
			else if (r < 0) { st[i] = 0; left--; }
			else st[i] = -1;
		}
		if (left == 0) break;

		/* A window: the job runs beside the shell from now on. Its
		*  programs are collected at the next prompt (reap()). */
		if (interactive && (tick % 4) == 0)
		{
			for (i = 0; i < n; i++)
				if (pids[i] > 0 && st[i] == -1 && has_window(pids[i]))
					beside = 1;
			if (beside) break;
		}
		nap(POLL_MS);
	}

	if (beside) return 0;

	/* Ctrl+C ended it. The terminal echoed ^C if the settings the job
	*  left -- the ones in force when the key came -- have ECHO and
	*  ECHOCTL, as a pty's do; the console's do not, and a job that turned
	*  echo off (fetch does, to see a key) has none either. Then it is
	*  said here. Either way the line it was on is finished. */
	sig = 0;
	for (i = 0; i < n; i++)
		if (pids[i] > 0 && st[i] != -1 && WIFSIGNALED(st[i]) &&
		    WTERMSIG(st[i]) == SIGINT)
			sig = 1;
	if (sig && interactive)
	{
		struct termios now;

		if (tcgetattr(0, &now) == 0 &&
		    (now.c_lflag & (ECHO | ECHOCTL)) == (ECHO | ECHOCTL))
			puts_fd(2, "\n");
		else
			puts_fd(2, "^C\n");
	}

	if (pids[n - 1] <= 0) return own;
	return status_of(st[n - 1]);
}

/* Programs left running beside the shell that have ended since. */
static void reap(void)
{
	int st;

	while (waitpid(-1, &st, WNOHANG) > 0)
		;
}

static void close_fd(int *fd)
{
	if (*fd >= 0) close(*fd);
	*fd = -1;
}

/* Runs one pipeline, cmds[0..n). The status of its last command. */
static int run_pipeline(struct cmd *cmds, int n)
{
	char path[TOS_PATH_MAX];
	pid_t pids[PIPE_MAX];
	tos_spawn_opts o;
	pid_t pgid;
	int fds[3];
	int pipefd[2];
	int prev_rd;
	int status;
	int which;
	int bad;
	int rc;
	int i;
	int k;
	int ndef;
	struct
	{
		int which, cmd, out, err;
	} defer[PIPE_MAX];

	status = 0;

	/* A builtin on its own runs in the shell -- "cd" has to -- with its
	*  redirections as descriptors of its own. */
	if (n == 1 && cmds[0].argc > 0 && find_builtin(cmds[0].argv[0]) >= 0)
	{
		fds[0] = -1;
		fds[1] = 1;
		fds[2] = 2;
		bad = 0;
		if (cmds[0].out != 0)
		{
			fds[1] = open_redir(cmds[0].out, O_WRONLY | O_CREAT |
			                    (cmds[0].out_append ? O_APPEND : O_TRUNC), 2);
			if (fds[1] < 0) bad = 1;
		}
		if (!bad && cmds[0].err != 0)
		{
			fds[2] = open_redir(cmds[0].err, O_WRONLY | O_CREAT |
			                    (cmds[0].err_append ? O_APPEND : O_TRUNC), 2);
			if (fds[2] < 0) bad = 1;
		}
		if (!bad && cmds[0].err_to_out) fds[2] = fds[1];
		if (!bad && cmds[0].in != 0)
		{
			fds[0] = open_redir(cmds[0].in, O_RDONLY, 2);
			if (fds[0] < 0) bad = 1;
		}
		status = bad ? 1 : run_builtin(find_builtin(cmds[0].argv[0]),
		                               &cmds[0], fds[1], fds[2]);
		if (fds[0] >= 0) close(fds[0]);
		if (fds[1] > 2) close(fds[1]);
		if (fds[2] > 2 && fds[2] != fds[1]) close(fds[2]);
		return status;
	}

	/* The terminal's own settings for the job, whatever the editor left
	*  -- without ISIG while the shell is still in front (shell_tty()). */
	shell_tty();

	pgid = 0;
	ndef = 0;
	prev_rd = -1;
	for (i = 0; i < n; i++) pids[i] = -1;

	for (i = 0; i < n; i++)
	{
		struct cmd *c = &cmds[i];

		pipefd[0] = pipefd[1] = -1;
		if (i + 1 < n && pipe2(pipefd, O_CLOEXEC) != 0)
		{
			say(2, "sh: pipe: %s\n", strerror(errno));
			break;
		}

		fds[0] = prev_rd;
		fds[1] = pipefd[1];
		fds[2] = -1;
		prev_rd = -1;
		bad = 0;

		if (c->in != 0)
		{
			close_fd(&fds[0]);
			fds[0] = open_redir(c->in, O_RDONLY, 2);
			if (fds[0] < 0) bad = 1;
		}
		if (!bad && c->out != 0)
		{
			close_fd(&fds[1]);
			fds[1] = open_redir(c->out, O_WRONLY | O_CREAT |
			                    (c->out_append ? O_APPEND : O_TRUNC), 2);
			if (fds[1] < 0) bad = 1;
		}
		if (!bad && c->err != 0)
		{
			fds[2] = open_redir(c->err, O_WRONLY | O_CREAT |
			                    (c->err_append ? O_APPEND : O_TRUNC), 2);
			if (fds[2] < 0) bad = 1;
		}

		/* status: what this command ends with if no program runs it. */
		if (bad)
			status = 1;
		else if (c->argc == 0)
			status = 0;
		else if ((which = find_builtin(c->argv[0])) >= 0 && i + 1 < n)
		{
			/* A builtin with something to its right runs in the shell,
			*  but last: its output is a pipe, and what reads the pipe is
			*  not started yet. Run now, a builtin writing more than the
			*  pipe's 4 KiB ("export | cat" with a big environment) waited
			*  for a reader that would never come -- the shell itself was
			*  the one to start it. So it keeps its descriptors and runs
			*  once every program of the pipeline is running; its status
			*  is not the pipeline's, which is the last command's. */
			defer[ndef].which = which;
			defer[ndef].cmd   = i;
			defer[ndef].out   = fds[1];
			defer[ndef].err   = fds[2];
			ndef++;
			fds[1] = fds[2] = -1;
			status = 0;
		}
		else if (which >= 0)
		{
			/* The last command: its output is not a pipe of ours. */
			status = run_builtin(which, c, fds[1] >= 0 ? fds[1] : 1,
			                     c->err_to_out ? (fds[1] >= 0 ? fds[1] : 1) :
			                     (fds[2] >= 0 ? fds[2] : 2));
		}
		else if (!find_program(c->argv[0], path, sizeof(path)))
		{
			say(2, "sh: %s: command not found\n", c->argv[0]);
			status = 127;
		}
		else
		{
			memset(&o, 0, sizeof(o));
			o.fd_in  = fds[0];
			o.fd_out = fds[1];
			o.fd_err = c->err_to_out ? (fds[1] >= 0 ? fds[1] : 1) : fds[2];
			if (job_control)
			{
				o.flags = TOS_SPAWN_PGROUP;
				o.pgid  = (int32_t)pgid;
			}
			rc = tos_spawnv(path, c->argv, environ, &o);
			if (rc == -EPERM && job_control && pgid != 0)
			{
				/* The group is gone: every program in it has ended
				*  already ("ls | cat", and ls was quick), and the kernel
				*  lets nobody join a group that no longer exists. This one
				*  founds a new group instead, which becomes the job's --
				*  the old one has nobody left in it for Ctrl+C to end. */
				o.pgid = 0;
				pgid = 0;
				rc = tos_spawnv(path, c->argv, environ, &o);
			}
			status = 126;
			if (rc < 0)
				say(2, "sh: %s: %s\n", c->argv[0], strerror(-rc));
			else
			{
				pids[i] = (pid_t)rc;
				if (job_control && pgid == 0)
				{
					pgid = (pid_t)rc;
					give_terminal(pgid);
				}
			}
		}

		close_fd(&fds[0]);
		close_fd(&fds[1]);
		close_fd(&fds[2]);
		prev_rd = pipefd[0];
	}
	close_fd(&prev_rd);

	/* The builtins that were waiting for their readers. A reader that
	*  has ended already makes their writes fail (EPIPE), which put()
	*  takes as the end. */
	for (k = 0; k < ndef; k++)
	{
		struct cmd *c = &cmds[defer[k].cmd];
		int out = defer[k].out >= 0 ? defer[k].out : 1;

		run_builtin(defer[k].which, c, out,
		            c->err_to_out ? out : (defer[k].err >= 0 ? defer[k].err : 2));
		close_fd(&defer[k].out);
		close_fd(&defer[k].err);
	}

	k = 0;
	for (i = 0; i < n; i++)
		if (pids[i] > 0) k++;

	/* status is the last command's, if it was not a program. */
	if (k > 0) status = wait_job(pids, n, status);

	if (job_control) take_terminal();
	return status;
}

/* Runs a line: every pipeline in it, with ; && || between them. */
static void run_line(const char *text)
{
	static struct line l;
	static struct cmd cmds[PIPE_MAX];
	int run;
	int pos;
	int n;
	int t;
	int i;

	if (lex(text, &l) != 0 || check_syntax(&l) != 0)
	{
		last_status = 2;
		return;
	}

	run = 1;
	pos = 0;
	while (pos < l.n)
	{
		/* Separators with nothing between them: ";;" or a leading ";". */
		if (l.tok[pos].type == T_SEMI) { pos++; run = 1; continue; }

		n = 0;
		for (;;)
		{
			if (n >= PIPE_MAX)
			{
				say(2, "sh: more than %d commands in a pipeline\n", PIPE_MAX);
				for (i = 0; i < n; i++) cmd_free(&cmds[i]);
				last_status = 2;
				return;
			}
			if (cmd_build(&l, &pos, &cmds[n]) != 0)
			{
				for (i = 0; i <= n; i++) cmd_free(&cmds[i]);
				last_status = 2;
				return;
			}
			n++;
			if (pos < l.n && l.tok[pos].type == T_PIPE) { pos++; continue; }
			break;
		}

		if (run)
		{
			/* A pipeline whose only command expanded to nothing. */
			if (n == 1 && cmds[0].argc == 0 && cmds[0].in == 0 &&
			    cmds[0].out == 0 && cmds[0].err == 0)
				;
			else
				last_status = run_pipeline(cmds, n);
		}
		for (i = 0; i < n; i++) cmd_free(&cmds[i]);

		if (pos >= l.n) break;
		t = l.tok[pos++].type;
		if (t == T_AND)      run = (last_status == 0);
		else if (t == T_OR)  run = (last_status != 0);
		else                 run = 1;
	}
}

/* ------------------------------------------------------------------ */
/* The line editor                                                     */
/* ------------------------------------------------------------------ */

static char hist[HIST_MAX][LINE_MAX_SH];
static int hist_n;          /* entries in hist, oldest first */

static void hist_add(const char *s)
{
	if (s[0] == '\0') return;
	if (hist_n > 0 && strcmp(hist[hist_n - 1], s) == 0) return;
	if (hist_n == HIST_MAX)
	{
		memmove(hist[0], hist[1], sizeof(hist[0]) * (HIST_MAX - 1));
		hist_n--;
	}
	strcpy(hist[hist_n++], s);
}

struct ed
{
	char buf[LINE_MAX_SH];
	int  len;
	int  pos;
};

static void ed_back(int k)
{
	while (k-- > 0) put(1, "\b", 1);
}

/* Draws buf[from..len), blanks over `extra` old cells behind it, and goes
*  back to pos. Every change is a redraw of the tail and nothing more. */
static void ed_tail(struct ed *e, int from, int extra)
{
	int i;

	put(1, e->buf + from, e->len - from);
	for (i = 0; i < extra; i++) put(1, " ", 1);
	ed_back(e->len - from + extra - (e->pos - from));
}

static void ed_insert(struct ed *e, const char *s, int k)
{
	/* Nothing to insert is nothing to do -- and a negative k, which a
	*  completion shorter than what was typed once produced, would be a
	*  memcpy() of four gigabytes. */
	if (k <= 0 || e->len + k >= LINE_MAX_SH - 1) return;
	memmove(e->buf + e->pos + k, e->buf + e->pos, (size_t)(e->len - e->pos));
	memcpy(e->buf + e->pos, s, (size_t)k);
	e->len += k;
	e->pos += k;
	put(1, s, k);
	ed_tail(e, e->pos, 0);
}

/* Removes [a, b) and leaves the cursor at a. */
static void ed_cut(struct ed *e, int a, int b)
{
	if (a >= b) return;
	ed_back(e->pos - a);
	memmove(e->buf + a, e->buf + b, (size_t)(e->len - b));
	e->len -= b - a;
	e->pos = a;
	ed_tail(e, a, b - a);
}

static void ed_replace(struct ed *e, const char *s)
{
	int old;

	ed_back(e->pos);
	old = e->len;
	strncpy(e->buf, s, LINE_MAX_SH - 1);
	e->buf[LINE_MAX_SH - 1] = '\0';
	e->len = (int)strlen(e->buf);
	e->pos = e->len;
	put(1, e->buf, e->len);
	if (old > e->len)
	{
		int i;

		for (i = 0; i < old - e->len; i++) put(1, " ", 1);
		ed_back(old - e->len);
	}
}

static void ed_move(struct ed *e, int to)
{
	if (to < 0) to = 0;
	if (to > e->len) to = e->len;
	if (to < e->pos) ed_back(e->pos - to);
	else put(1, e->buf + e->pos, to - e->pos);
	e->pos = to;
}

static int ci_prefix(const char *s, const char *p, int n)
{
	int i;
	char a;
	char b;

	for (i = 0; i < n; i++)
	{
		a = s[i];
		b = p[i];
		if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
		if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
		if (a != b || a == '\0') return 0;
	}
	return 1;
}

/* Tab: the matches for the word before the cursor. */
#define COMP_MAX  64
#define COMP_LEN  40

static char comp[COMP_MAX][COMP_LEN];
static int comp_dir[COMP_MAX];
static int comp_n;

static void comp_add(const char *name, int len, int dir, int lower)
{
	int i;

	if (comp_n >= COMP_MAX || len >= COMP_LEN) return;
	memcpy(comp[comp_n], name, (size_t)len);
	comp[comp_n][len] = '\0';
	if (lower)
		for (i = 0; i < len; i++)
			if (comp[comp_n][i] >= 'A' && comp[comp_n][i] <= 'Z')
				comp[comp_n][i] += 'a' - 'A';
	for (i = 0; i < comp_n; i++)
		if (strcmp(comp[i], comp[comp_n]) == 0) return;
	comp_dir[comp_n] = dir;
	comp_n++;
}

static void comp_scan(const char *dir, const char *prefix, int plen, int cmds)
{
	char full[TOS_PATH_MAX];
	struct dirent *d;
	struct stat st;
	DIR *dp;
	int len;
	int isdir;

	dp = opendir(dir);
	if (dp == 0) return;
	while ((d = readdir(dp)) != 0)
	{
		if (d->d_name[0] == '.' && plen == 0) continue;
		if (!ci_prefix(d->d_name, prefix, plen)) continue;
		len = (int)strlen(d->d_name);
		snprintf(full, sizeof(full), "%s/%s", dir, d->d_name);
		isdir = stat(full, &st) == 0 && S_ISDIR(st.st_mode);
		if (cmds)
		{
			if (isdir) continue;
			/* LS.ELF is offered as "ls" -- unless what was typed already
			*  goes past the name, "ls." or "ls.e": the match is then the
			*  whole file name, which the shell runs just as well. Cut,
			*  it would be shorter than the word it completes, and the
			*  editor would have been asked to insert a negative number
			*  of characters. */
			if (len > 4 && strcmp(d->d_name + len - 4, ".ELF") == 0 &&
			    plen <= len - 4)
				len -= 4;
			comp_add(d->d_name, len, 0, 1);
		}
		else
			comp_add(d->d_name, len, isdir, 0);
	}
	closedir(dp);
}

static void ed_complete(struct ed *e, const char *prompt)
{
	char dir[TOS_PATH_MAX];
	const char *word;
	const char *slash;
	const char *base;
	const char *path;
	int start;
	int first;
	int plen;
	int common;
	int i;
	int j;

	start = e->pos;
	while (start > 0 && e->buf[start - 1] != ' ' && e->buf[start - 1] != '|' &&
	       e->buf[start - 1] != ';' && e->buf[start - 1] != '&' &&
	       e->buf[start - 1] != '<' && e->buf[start - 1] != '>')
		start--;
	first = 1;
	for (i = start - 1; i >= 0; i--)
	{
		if (e->buf[i] == ' ') continue;
		first = (e->buf[i] == '|' || e->buf[i] == ';' || e->buf[i] == '&');
		break;
	}

	word = e->buf + start;
	e->buf[e->len] = '\0';
	comp_n = 0;

	{
		char w[LINE_MAX_SH];
		int wl;

		wl = e->pos - start;
		memcpy(w, word, (size_t)wl);
		w[wl] = '\0';

		slash = strrchr(w, '/');
		if (first && slash == 0)
		{
			for (i = 0; builtin_names[i] != 0; i++)
				if (ci_prefix(builtin_names[i], w, wl))
					comp_add(builtin_names[i], (int)strlen(builtin_names[i]), 0, 0);
			path = getenv("PATH");
			if (path == 0 || path[0] == '\0') path = "/BIN";
			while (*path != '\0')
			{
				const char *end = strchr(path, ':');
				int dl = end != 0 ? (int)(end - path) : (int)strlen(path);

				if (dl > 0 && dl < (int)sizeof(dir))
				{
					memcpy(dir, path, (size_t)dl);
					dir[dl] = '\0';
					comp_scan(dir, w, wl, 1);
				}
				if (end == 0) break;
				path = end + 1;
			}
			base = w;
		}
		else
		{
			if (slash == 0) { strcpy(dir, "."); base = w; }
			else
			{
				int dl = (int)(slash - w);

				if (dl == 0) strcpy(dir, "/");
				else { memcpy(dir, w, (size_t)dl); dir[dl] = '\0'; }
				base = slash + 1;
			}
			comp_scan(dir, base, (int)strlen(base), 0);
		}
		plen = (int)strlen(base);
	}

	if (comp_n == 0) return;
	if (comp_n == 1)
	{
		ed_insert(e, comp[0] + plen, (int)strlen(comp[0]) - plen);
		ed_insert(e, comp_dir[0] ? "/" : " ", 1);
		return;
	}

	/* Several: as much as they share, and the list if that is nothing. */
	common = (int)strlen(comp[0]);
	for (i = 1; i < comp_n; i++)
	{
		for (j = 0; j < common && ci_prefix(comp[i] + j, comp[0] + j, 1); j++)
			;
		common = j;
	}
	if (common > plen)
	{
		ed_insert(e, comp[0] + plen, common - plen);
		return;
	}

	put(1, "\n", 1);
	for (i = 0; i < comp_n; i++)
		say(1, "%s%s%s", comp[i], comp_dir[i] ? "/" : "",
		    (i + 1 < comp_n) ? "  " : "\n");
	puts_fd(1, prompt);
	put(1, e->buf, e->len);
	ed_back(e->len - e->pos);
}

static int read_key(void)
{
	unsigned char c;
	int n;

	n = (int)read(0, &c, 1);
	if (n <= 0) return -1;
	return c;
}

/* After ESC: an xterm key, as a code below, or 0. */
enum { K_UP = 0x100, K_DOWN, K_LEFT, K_RIGHT, K_HOME, K_END, K_DEL };

static int read_escape(void)
{
	int c;
	int num;

	c = read_key();
	if (c != '[' && c != 'O') return 0;
	c = read_key();
	num = 0;
	while (c >= '0' && c <= '9')
	{
		/* Kept small: the numbers that mean something are below 10, and
		*  a long run of digits -- pasted, or sent by a program -- must
		*  not overflow an int. */
		if (num < 1000) num = num * 10 + (c - '0');
		c = read_key();
	}
	/* Modifiers ("1;5C") are read and ignored. */
	if (c == ';')
	{
		do c = read_key(); while (c >= '0' && c <= '9');
	}
	switch (c)
	{
		case 'A': return K_UP;
		case 'B': return K_DOWN;
		case 'C': return K_RIGHT;
		case 'D': return K_LEFT;
		case 'H': return K_HOME;
		case 'F': return K_END;
		case '~':
			if (num == 1 || num == 7) return K_HOME;
			if (num == 4 || num == 8) return K_END;
			if (num == 3) return K_DEL;
			return 0;
		default:  return 0;
	}
}

/* One line from the terminal, edited. 1 and the line in out, 0 at the end
*  of input (Ctrl+D on an empty line). */
static int edit_line(const char *prompt, char *out)
{
	static struct ed e;
	struct termios raw;
	int hpos;
	int c;
	int i;

	e.len = 0;
	e.pos = 0;
	hpos = hist_n;

	raw = saved_tio;
	raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG | IEXTEN);
	raw.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IXON);
	raw.c_cc[VMIN] = 1;
	raw.c_cc[VTIME] = 0;
	tcsetattr(0, TCSANOW, &raw);

	puts_fd(1, prompt);
	for (;;)
	{
		c = read_key();
		if (c < 0)
		{
			shell_tty();
			return 0;
		}
		if (c == 27) c = read_escape();

		switch (c)
		{
			case '\r':
			case '\n':
				ed_move(&e, e.len);
				put(1, "\n", 1);
				e.buf[e.len] = '\0';
				strcpy(out, e.buf);
				shell_tty();
				return 1;
			case 3:                               /* Ctrl+C */
				ed_move(&e, e.len);
				puts_fd(1, "^C\n");
				out[0] = '\0';
				shell_tty();
				return 1;
			case 4:                               /* Ctrl+D */
				if (e.len == 0)
				{
					put(1, "\n", 1);
					shell_tty();
					return 0;
				}
				ed_cut(&e, e.pos, e.pos < e.len ? e.pos + 1 : e.pos);
				break;
			case K_DEL:
				ed_cut(&e, e.pos, e.pos < e.len ? e.pos + 1 : e.pos);
				break;
			case 8:
			case 127:
				if (e.pos > 0) ed_cut(&e, e.pos - 1, e.pos);
				break;
			case 1:  case K_HOME:  ed_move(&e, 0); break;
			case 5:  case K_END:   ed_move(&e, e.len); break;
			case 2:  case K_LEFT:  ed_move(&e, e.pos - 1); break;
			case 6:  case K_RIGHT: ed_move(&e, e.pos + 1); break;
			case 11: ed_cut(&e, e.pos, e.len); break;             /* Ctrl+K */
			case 21: ed_cut(&e, 0, e.pos); break;                 /* Ctrl+U */
			case 23:                                              /* Ctrl+W */
				i = e.pos;
				while (i > 0 && e.buf[i - 1] == ' ') i--;
				while (i > 0 && e.buf[i - 1] != ' ') i--;
				ed_cut(&e, i, e.pos);
				break;
			case 16: case K_UP:                                   /* Ctrl+P */
				if (hpos > 0) ed_replace(&e, hist[--hpos]);
				break;
			case 14: case K_DOWN:                                 /* Ctrl+N */
				if (hpos < hist_n)
				{
					hpos++;
					ed_replace(&e, hpos < hist_n ? hist[hpos] : "");
				}
				break;
			case '\t':
				ed_complete(&e, prompt);
				break;
			default:
				if (c >= 32 && c < 256 && c != 127)
				{
					char ch = (char)c;

					ed_insert(&e, &ch, 1);
				}
				break;
		}
	}
}

/* ------------------------------------------------------------------ */
/* Reading lines                                                       */
/* ------------------------------------------------------------------ */

/* One line from fd without the editor: 1, or 0 at the end of input. */
static int plain_line(int fd, char *out)
{
	static char buf[512];
	static int have;
	static int at;
	int n;
	char c;

	n = 0;
	for (;;)
	{
		if (at >= have)
		{
			have = (int)read(fd, buf, sizeof(buf));
			at = 0;
			if (have <= 0)
			{
				have = 0;
				out[n] = '\0';
				return n > 0;
			}
		}
		c = buf[at++];
		if (c == '\n')
		{
			out[n] = '\0';
			return 1;
		}
		if (n < LINE_MAX_SH - 1) out[n++] = c;
	}
}

static void make_prompt(char *p, int size)
{
	char cwd[TOS_PATH_MAX];

	if (getcwd(cwd, sizeof(cwd)) == 0) strcpy(cwd, "?");
	snprintf(p, (size_t)size, "%s @TomatOS> ", cwd);
}

static int run_fd(int fd)
{
	static char line[LINE_MAX_SH];

	while (plain_line(fd, line))
		run_line(line);
	return last_status;
}

static void interactive_loop(void)
{
	static char line[LINE_MAX_SH];
	char prompt[TOS_PATH_MAX + 16];

	for (;;)
	{
		reap();
		make_prompt(prompt, sizeof(prompt));
		if (!edit_line(prompt, line)) break;
		hist_add(line);
		run_line(line);
	}
}

int main(int argc, char **argv)
{
	int fd;

	if (getenv("PATH") == 0) setenv("PATH", "/BIN", 1);
	set_pwd();
	shell_pgrp = getpgrp();

	if (argc > 2 && strcmp(argv[1], "-c") == 0)
	{
		run_line(argv[2]);
		return last_status;
	}
	if (argc > 1 && argv[1][0] == '-')
	{
		say(2, "usage: sh [-c COMMANDS | FILE]\n");
		return 2;
	}
	if (argc > 1)
	{
		fd = open(argv[1], O_RDONLY | O_CLOEXEC);
		if (fd < 0)
		{
			say(2, "sh: %s: %s\n", argv[1], strerror(errno));
			return 127;
		}
		run_fd(fd);
		close(fd);
		return last_status;
	}

	if (!isatty(0)) return run_fd(0);

	interactive = 1;
	tty_ok = tcgetattr(0, &saved_tio) == 0;
	job_control = tcsetpgrp(0, shell_pgrp) == 0;
	tty_leader = job_control && tcgetsid(0) == getpid();
	shell_tty();                     /* in front: no ISIG unless spared */
	interactive_loop();
	restore_tty();
	return last_status;
}
