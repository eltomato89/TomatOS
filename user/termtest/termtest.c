/* TomatOS - termtest: a picture for the Terminal
*  Desc: Draws a test pattern with the escape sequences a full-screen
*        program uses, so that a screenshot of the Terminal shows whether
*        its screen does what xterm's would, and asks the Terminal where
*        its cursor is.
*
*  On the screen, top to bottom:
*
*    row 1     "termtest" in bold, and "reverse" in reverse video
*    rows 3-4  the 16 colours as backgrounds, then as foregrounds
*    rows 6-8  the 216 colours of the cube and the 24 greys (38;5 / 48;5)
*    rows 10-13  a box in UTF-8 box-drawing characters, its corners put
*              there by cursor addressing, "inside" in the middle
*    rows 15-18  a scroll region with six lines written into four rows:
*              "line 3" to "line 6" are left
*    row 20    "abcdef" with two characters deleted (DCH) and two blanks
*              inserted (ICH) at the third column: "ab  ef"
*
*  Then the cursor goes to row 5, column 10, and DSR 6 asks the Terminal
*  where it is; the answer (ESC [ 5 ; 10 R) is read in raw mode and
*  printed as "termtest: cursor at 5,10" below the pattern. The smoke test
*  waits for that line and "termtest: OK" (tools/smoke_steps/term.py) and
*  takes the screenshot. At the console, which answers nothing, it says
*  so and fails.
*/
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static void out(const char *s)
{
	write(1, s, strlen(s));
}

static void outf(const char *fmt, int a, int b)
{
	char buf[64];

	snprintf(buf, sizeof buf, fmt, a, b);
	out(buf);
}

/* The reply to DSR 6, within a second: 1 and row, col, or 0. */
static int cursor_report(int *row, int *col)
{
	struct pollfd p;
	char buf[32];
	int n;
	int got;

	out("\033[6n");
	n = 0;
	while(n < (int)sizeof buf - 1)
	{
		p.fd = 0;
		p.events = POLLIN;
		p.revents = 0;
		if(poll(&p, 1, 1000) <= 0)
			return 0;
		got = (int)read(0, buf + n, 1);
		if(got <= 0)
			return 0;
		n++;
		if(buf[n - 1] == 'R')
			break;
	}
	buf[n] = '\0';
	return sscanf(buf, "\033[%d;%dR", row, col) == 2;
}

int main(void)
{
	struct termios saved;
	struct termios raw;
	int have_tty;
	int row;
	int col;
	int ok;
	int i;

	have_tty = tcgetattr(0, &saved) == 0;
	if(have_tty)
	{
		raw = saved;
		raw.c_lflag &= ~(tcflag_t)(ICANON | ECHO);
		raw.c_cc[VMIN] = 1;
		raw.c_cc[VTIME] = 0;
		tcsetattr(0, TCSANOW, &raw);
	}

	out("\033[2J\033[H");
	out("\033[1mtermtest\033[0m  \033[7mreverse\033[0m  \033[4munderline\033[0m");

	/* The 16 colours. */
	out("\033[3;1H");
	for(i = 0; i < 16; i++)
		outf("\033[48;5;%dm %X", i, i);
	out("\033[0m");
	out("\033[4;1H");
	for(i = 0; i < 16; i++)
		outf("\033[38;5;%dm#%X", i, i);
	out("\033[0m");

	/* The cube and the greys, 80 to a row. */
	for(i = 16; i < 256; i++)
	{
		if((i - 16) % 80 == 0)
			outf("\033[%d;1H", 6 + (i - 16) / 80, 0);
		outf("\033[48;5;%dm ", i, 0);
	}
	out("\033[0m");

	/* A box, corner by corner. */
	out("\033[10;10H\xE2\x94\x8C\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80"
	    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x90");
	for(i = 11; i <= 12; i++)
	{
		outf("\033[%d;10H\xE2\x94\x82", i, 0);
		outf("\033[%d;19H\xE2\x94\x82", i, 0);
	}
	out("\033[13;10H\xE2\x94\x94\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80"
	    "\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x80\xE2\x94\x98");
	out("\033[11;12H\033[32minside\033[0m");

	/* A scroll region of four rows, six lines written into it. */
	out("\033[15;18r\033[15;1H");
	for(i = 1; i <= 6; i++)
	{
		if(i > 1)
			out("\r\n");
		outf("line %d", i, 0);
	}
	out("\033[r");

	/* Delete two, insert two. */
	out("\033[20;1Habcdef\033[20;3H\033[2P\033[2@");

	/* Where is the cursor? */
	out("\033[5;10H");
	ok = have_tty && cursor_report(&row, &col);

	if(have_tty)
		tcsetattr(0, TCSANOW, &saved);
	out("\033[22;1H");
	if(!ok)
	{
		printf("termtest: FAIL no answer to DSR 6 -- not a terminal "
		       "emulator\n");
		return 1;
	}
	printf("termtest: cursor at %d,%d\n", row, col);
	if(row != 5 || col != 10)
	{
		printf("termtest: FAIL the cursor is not where it was put\n");
		return 1;
	}
	printf("termtest: OK\n");
	return 0;
}
