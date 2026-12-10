/* TomatOS - ttytest: the console's line discipline, from ring 3
*  Desc: Reads the console the POSIX way -- read(0, ...) in canonical and in
*        raw mode, termios, poll() -- while the smoke test types the keys.
*
*  Every step that needs keys prints "ttytest: step N: ..." first and then
*  reads; the smoke test (tools/smoke_steps/proc.py) waits for that line and
*  types what the step asks for. The keys and the answers:
*
*    1  a b d Backspace c Enter      line [abc]
*    2  x x Ctrl+U o k Enter         line [ok]
*    3  h e l o Enter, read 3 at a time   pieces [hel] [lo]
*    4  Ctrl+D                       end of input
*    5  raw: q Ctrl+C Enter          raw bytes 71 03 0d
*    6  raw, poll(): k               poll saw k
*
*  Step 5 is the one that matters most: with ISIG off, Ctrl+C is byte 3 and
*  the shell must not stop the program for it. Steps without keys check
*  VMIN and VTIME, O_NONBLOCK, FIONREAD, TIOCGWINSZ and poll() on a console
*  with nothing typed. The settings are put back at the end, and the kernel
*  would put them back anyway when the program ends.
*
*  The same program runs twice: at the console, where the keys come from
*  the keyboard, and in the desktop's Terminal, where they come through the
*  window's queue. Prints "ttytest: OK" at the end, or "ttytest: FAIL ...".
*
*  Uses newlib for printf, and reads and sets the terminal through
*  tomatos/sys.h directly rather than through read() and tcsetattr(), so
*  every result is the kernel's own. stdin's FILE is never touched: its
*  buffer would take keys a later step is waiting for.
*/
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

#define KEY_CTRL_C   3

static int failures;

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("ttytest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static int64_t now_ms(void)
{
	tos_timespec ts;

	tos_clock_gettime(TOS_CLOCK_MONOTONIC, &ts);
	return ts.sec * 1000 + ts.nsec / 1000000;
}

/* One read() of a line, printed without its newline. */
static void read_line(const char *step, const char *want)
{
	char buf[64];
	int n;

	printf("ttytest: %s\n", step);

	n = tos_read(0, buf, sizeof(buf) - 1);
	check(n > 0 && buf[n - 1] == '\n', "a canonical read ends in a newline", n);
	if (n <= 0) return;

	buf[n - 1] = '\0';
	printf("ttytest: line [%s]\n", buf);
	check(strcmp(buf, want) == 0, "the line as edited", n);
}

static void test_canonical(void)
{
	char a[8];
	char b[8];
	int n;
	int m;

	read_line("step 1: type a line", "abc");
	read_line("step 2: type a line to kill", "ok");

	/* One line, read three bytes at a time: the rest stays for the next
	*  read, and that read stops at the end of the line. */
	printf("ttytest: step 3: type a line to read in pieces\n");
	n = tos_read(0, a, 3);
	m = tos_read(0, b, sizeof(b) - 1);
	check(n == 3, "the first piece is as long as asked", n);
	check(m == 3 && b[2] == '\n', "the second piece is the rest", m);
	if (n == 3 && m == 3)
	{
		a[3] = '\0';
		b[2] = '\0';
		printf("ttytest: pieces [%s] [%s]\n", a, b);
	}

	printf("ttytest: step 4: end the input\n");
	n = tos_read(0, a, sizeof(a));
	check(n == 0, "Ctrl+D at the start of a line is the end", n);
	if (n == 0) printf("ttytest: end of input\n");
}

/* Raw: no echo, no line, no signals, Enter as '\r'. */
static int set_raw(const tos_termios *orig, int vmin, int vtime)
{
	tos_termios t;

	t = *orig;
	t.lflag &= ~(uint32_t)(TOS_ICANON | TOS_ECHO | TOS_ISIG | TOS_IEXTEN);
	t.iflag &= ~(uint32_t)TOS_ICRNL;
	t.cc[TOS_VMIN]  = (uint8_t)vmin;
	t.cc[TOS_VTIME] = (uint8_t)vtime;
	return tos_ioctl(0, TOS_TCSETSF, &t);
}

static void test_raw(const tos_termios *orig)
{
	unsigned char buf[8];
	unsigned char got[3];
	tos_termios back;
	tos_pollfd pfd;
	int64_t start;
	int64_t took;
	int32_t avail;
	int one;
	int have;
	int rc;
	int n;
	int i;

	rc = set_raw(orig, 1, 0);
	check(rc == 0, "TCSETSF into raw mode", rc);

	rc = tos_ioctl(0, TOS_TCGETS, &back);
	check(rc == 0 && (back.lflag & (TOS_ICANON | TOS_ISIG)) == 0,
	      "TCGETS reads the raw mode back", (int)back.lflag);

	printf("ttytest: step 5: raw, type q ctrl+c enter\n");
	have = 0;
	while (have < 3)
	{
		n = tos_read(0, buf, sizeof(buf));
		check(n > 0, "a raw read with VMIN 1", n);
		if (n <= 0) break;
		for (i = 0; i < n && have < 3; i++) got[have++] = buf[i];
	}
	if (have == 3)
	{
		printf("ttytest: raw bytes %02x %02x %02x\n", got[0], got[1], got[2]);
		check(got[0] == 'q' && got[1] == KEY_CTRL_C && got[2] == '\r',
		      "q, Ctrl+C and Enter arrive as they are", got[1]);
	}

	/* Nothing typed from here until step 6. */

	rc = set_raw(orig, 0, 2);
	start = now_ms();
	n = tos_read(0, buf, sizeof(buf));
	took = now_ms() - start;
	check(n == 0, "VMIN 0, VTIME 2 with nothing typed", n);
	check(took >= 150 && took < 2000, "VTIME 2 waits 200 ms", (int)took);

	rc = set_raw(orig, 0, 0);
	start = now_ms();
	n = tos_read(0, buf, sizeof(buf));
	took = now_ms() - start;
	check(n == 0 && took < 100, "VMIN 0, VTIME 0 does not wait", n);

	rc = set_raw(orig, 1, 0);

	avail = -1;
	rc = tos_ioctl(0, TOS_FIONREAD, &avail);
	check(rc == 0 && avail == 0, "FIONREAD with nothing typed", avail);

	one = 1;
	tos_ioctl(0, TOS_FIONBIO, &one);
	n = tos_read(0, buf, sizeof(buf));
	check(n == -TOS_EAGAIN, "O_NONBLOCK with nothing typed", n);
	one = 0;
	tos_ioctl(0, TOS_FIONBIO, &one);

	pfd.fd = 0;
	pfd.events = TOS_POLLIN;
	pfd.revents = -1;
	rc = tos_poll(&pfd, 1, 0);
	check(rc == 0 && pfd.revents == 0, "poll(POLLIN) with nothing typed", rc);

	pfd.events = TOS_POLLOUT;
	rc = tos_poll(&pfd, 1, 0);
	check(rc == 1 && pfd.revents == TOS_POLLOUT, "the console is writable",
	      pfd.revents);

	pfd.events = TOS_POLLIN;
	start = now_ms();
	rc = tos_poll(&pfd, 1, 100);
	took = now_ms() - start;
	check(rc == 0 && took >= 100, "poll() times out after 100 ms", (int)took);

	/* And a key that poll() has to wake up for. */
	printf("ttytest: step 6: raw, press k\n");
	rc = tos_poll(&pfd, 1, 20000);
	check(rc == 1 && (pfd.revents & TOS_POLLIN), "poll() sees the key", rc);

	avail = -1;
	tos_ioctl(0, TOS_FIONREAD, &avail);
	check(avail == 1, "FIONREAD counts it", avail);

	n = tos_read(0, buf, sizeof(buf));
	check(n == 1 && buf[0] == 'k', "the key poll() saw", n);
	if (n == 1 && buf[0] == 'k') printf("ttytest: poll saw k\n");
}

int main(int argc, char **argv)
{
	tos_termios orig;
	tos_termios back;
	tos_winsize ws;
	tos_pollfd bad;
	int rc;

	(void)argc;
	(void)argv;

	rc = tos_ioctl(0, TOS_TCGETS, &orig);
	check(rc == 0, "TCGETS on the console", rc);
	check((orig.lflag & (TOS_ICANON | TOS_ECHO | TOS_ISIG)) ==
	      (TOS_ICANON | TOS_ECHO | TOS_ISIG), "canonical mode by default",
	      (int)orig.lflag);

	rc = tos_ioctl(0, TOS_TIOCGWINSZ, &ws);
	check(rc == 0 && ws.cols > 0 && ws.rows > 0, "TIOCGWINSZ", rc);
	if (rc == 0) printf("ttytest: window %dx%d\n", ws.cols, ws.rows);

	rc = tos_ioctl(0, 0x1234, &ws);
	check(rc == -TOS_ENOTTY, "an ioctl the console does not know", rc);

	rc = tos_ioctl(0, TOS_TCGETS, (void *)0xC0001000u);
	check(rc == -TOS_EFAULT, "TCGETS into the kernel", rc);

	bad.fd = 25;
	bad.events = TOS_POLLIN;
	bad.revents = 0;
	rc = tos_poll(&bad, 1, 0);
	check(rc == 1 && bad.revents == TOS_POLLNVAL, "poll() of a closed fd",
	      bad.revents);

	/* Any negative timeout waits for ever, as on Linux, and a descriptor
	*  that answers at once means no wait at all. */
	bad.revents = 0;
	rc = tos_poll(&bad, 1, -5);
	check(rc == 1 && bad.revents == TOS_POLLNVAL, "poll() with a timeout of -5",
	      rc);

	test_canonical();
	test_raw(&orig);

	rc = tos_ioctl(0, TOS_TCSETS, &orig);
	check(rc == 0, "TCSETS back to the start", rc);
	tos_ioctl(0, TOS_TCGETS, &back);
	check(back.lflag == orig.lflag && back.iflag == orig.iflag,
	      "the settings are back", (int)back.lflag);

	if (failures != 0)
	{
		printf("ttytest: %d checks failed\n", failures);
		return 1;
	}

	printf("ttytest: OK\n");
	return 0;
}
