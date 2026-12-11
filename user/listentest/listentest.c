/* TomatOS - listentest: a TCP server, from ring 3
*  Desc: bind(), listen(), accept() and poll() on a listener, against
*        connections the smoke test makes from the host.
*
*  Usage: listentest [port]          (7 when none is given)
*
*  Port 7 because it is the one the smoke test's QEMU forwards for this
*  test: a connection to 127.0.0.1:<guest_listen_port> on the host arrives
*  here from 10.0.2.2 (tools/smoke_steps/listen.py, which says what the
*  host side does). Until sshd arrived this was port 22, the forward the
*  host's ssh uses; with "sshd = on" the guest's sshd holds 22 from the
*  boot on, and a second bind() of it is EADDRINUSE -- which is what this
*  test checks a second listener gets. Seven is the old echo service's
*  port, and nothing on TomatOS listens there. Run by hand it waits for a
*  connection from anywhere -- "nc localhost <port>" on the host of a QEMU
*  started with the same forward.
*
*  What it checks, in the order it runs:
*
*    - bind() and listen() with a backlog of 2, getsockname() 0.0.0.0:port
*    - a second socket's bind() of the same port: EADDRINUSE, with
*      SO_REUSEADDR as well -- a listener is never shared
*    - accept() on the non-blocking listener: EAGAIN, and poll() 0
*    - one connection accepted and echoed: getpeername() is what accept()
*      said, getsockname() is this machine's address and the port; every
*      byte is sent back until the peer sends "quit", and then this end
*      closes first, so the connection is left finishing (FIN_WAIT, then
*      TIME_WAIT)
*    - the listener closed and the port bound again: EADDRINUSE without
*      SO_REUSEADDR while that connection finishes, success with it --
*      which is what the option is for
*    - the backlog: nothing is accepted for a while, the peer opens more
*      connections than the backlog holds, poll() sees POLLIN, and
*      non-blocking accept() then hands over exactly the backlog's worth;
*      each gets "queued N" and is closed
*
*  The connections beyond the backlog are never answered; when this program
*  exits its listener is closed, and they are reset with it. Prints
*  "listentest: OK" at the end, or "listentest: FAIL ..." for each check
*  that did not hold.
*/
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BACKLOG     2

/* How long the backlog is left alone once the first connection is waiting:
*  long enough for the host to open all of its connections -- it opens them
*  a third of a second apart -- and short against the smoke test's patience. */
#define HOLD_S      4

/* How long to wait for the host at all. */
#define WAIT_MS     60000

static int failures;

/* One line of progress, out at once: the smoke test acts on these lines
*  while this program is still waiting for it. */
static void say(const char *what, const char *detail)
{
	printf("listentest: %s%s\n", what, detail);
	fflush(stdout);
}

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("listentest: FAIL %s (got %d, errno %d)\n", what, got, errno);
	fflush(stdout);
	failures++;
}

static void any_addr(struct sockaddr_in *sa, int port)
{
	memset(sa, 0, sizeof(*sa));
	sa->sin_family      = AF_INET;
	sa->sin_port        = htons((uint16_t)port);
	sa->sin_addr.s_addr = htonl(INADDR_ANY);
}

static const char *endpoint(const struct sockaddr_in *sa, char *out)
{
	sprintf(out, "%s:%u", inet_ntoa(sa->sin_addr),
	        (unsigned)ntohs(sa->sin_port));
	return out;
}

/* A listener on port, with or without SO_REUSEADDR; -1 if bind() refused,
*  with errno saying why. */
static int listener(int port, int reuse)
{
	struct sockaddr_in sa;
	int one;
	int fd;
	int e;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) return -1;

	one = 1;
	if (reuse)
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

	any_addr(&sa, port);
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	    listen(fd, BACKLOG) != 0)
	{
		e = errno;
		close(fd);
		errno = e;
		return -1;
	}
	return fd;
}

static void set_nonblock(int fd, int on)
{
	int fl;

	fl = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
}

/* Echoes until the peer sends "quit" (then closes first) or closes. */
static void echo(int c)
{
	char buf[256];
	char tail[5];
	int total;
	int n;
	int i;

	total = 0;
	memset(tail, 0, sizeof(tail));

	for (;;)
	{
		n = (int)read(c, buf, sizeof(buf));
		if (n <= 0)
		{
			check(n == 0, "read() of the echo connection", n);
			break;
		}
		check(write(c, buf, (size_t)n) == n, "write() of the echo", n);
		total += n;

		/* The last five bytes seen, across reads. */
		for (i = 0; i < n; i++)
		{
			memmove(tail, tail + 1, 4);
			tail[4] = buf[i];
		}
		if (memcmp(tail, "quit\n", 5) == 0)
			break;
	}

	printf("listentest: echoed %d bytes, closing first\n", total);
	fflush(stdout);
	close(c);
}

int main(int argc, char **argv)
{
	struct sockaddr_in sa;
	struct sockaddr_in peer;
	struct sockaddr_in other;
	struct pollfd p;
	socklen_t len;
	char text[32];
	char text2[32];
	char line[32];
	int port;
	int fd;
	int fd2;
	int c;
	int n;
	int r;

	port = (argc > 1) ? atoi(argv[1]) : 7;

	/* --- listening ------------------------------------------------- */
	fd = listener(port, 1);
	check(fd >= 0, "bind() and listen()", fd);
	if (fd < 0) return 1;

	len = sizeof(sa);
	r = getsockname(fd, (struct sockaddr *)&sa, &len);
	check(r == 0 && sa.sin_addr.s_addr == htonl(INADDR_ANY) &&
	      ntohs(sa.sin_port) == port, "getsockname() of the listener", r);

	/* --- the port is taken ----------------------------------------- */
	fd2 = listener(port, 0);
	check(fd2 < 0 && errno == EADDRINUSE, "second bind() is EADDRINUSE", fd2);
	fd2 = listener(port, 1);
	check(fd2 < 0 && errno == EADDRINUSE,
	      "second bind() with SO_REUSEADDR is EADDRINUSE", fd2);
	if (fd2 >= 0) close(fd2);
	say("second bind EADDRINUSE ", "ok");

	/* --- nothing there yet ----------------------------------------- */
	set_nonblock(fd, 1);
	r = accept(fd, 0, 0);
	check(r < 0 && errno == EAGAIN, "non-blocking accept() is EAGAIN", r);
	p.fd = fd;
	p.events = POLLIN;
	p.revents = 0;
	r = poll(&p, 1, 0);
	check(r == 0, "poll() of a listener with nothing waiting", r);
	set_nonblock(fd, 0);
	say("non-blocking accept EAGAIN ", "ok");

	/* --- one connection, echoed ------------------------------------ */
	say("listening on 0.0.0.0:", argc > 1 ? argv[1] : "7");

	len = sizeof(peer);
	c = accept(fd, (struct sockaddr *)&peer, &len);
	check(c >= 0 && len == sizeof(peer), "accept()", c);
	if (c < 0) return 1;
	say("accepted ", endpoint(&peer, text));

	len = sizeof(other);
	r = getpeername(c, (struct sockaddr *)&other, &len);
	check(r == 0 && other.sin_addr.s_addr == peer.sin_addr.s_addr &&
	      other.sin_port == peer.sin_port, "getpeername() is accept()'s", r);

	len = sizeof(other);
	r = getsockname(c, (struct sockaddr *)&other, &len);
	check(r == 0 && ntohs(other.sin_port) == port &&
	      other.sin_addr.s_addr != htonl(INADDR_ANY),
	      "getsockname() of the accepted socket", r);
	say("local ", endpoint(&other, text2));

	echo(c);

	/* --- the port again -------------------------------------------- */
	close(fd);

	fd = listener(port, 0);
	check(fd < 0 && errno == EADDRINUSE,
	      "bind() while our connection finishes is EADDRINUSE", fd);
	if (fd >= 0) close(fd);

	fd = listener(port, 1);
	check(fd >= 0, "bind() with SO_REUSEADDR while it finishes", fd);
	if (fd < 0) return 1;
	say("rebind: EADDRINUSE without SO_REUSEADDR, ok with it", "");

	/* --- the backlog ----------------------------------------------- */
	say("holding the backlog", "");

	p.fd = fd;
	p.events = POLLIN;
	p.revents = 0;
	r = poll(&p, 1, WAIT_MS);
	check(r == 1 && (p.revents & POLLIN), "poll() sees a connection waiting",
	      r);
	say("poll sees a connection waiting", "");

	sleep(HOLD_S);

	set_nonblock(fd, 1);
	n = 0;
	for (;;)
	{
		c = accept(fd, 0, 0);
		if (c < 0)
		{
			check(errno == EAGAIN, "accept() of the backlog ends in EAGAIN",
			      c);
			break;
		}
		n++;
		r = sprintf(line, "queued %d\n", n);
		check(write(c, line, (size_t)r) == r, "write() to a queued one", r);
		close(c);
	}
	printf("listentest: %d connections were waiting (backlog %d)\n", n,
	       BACKLOG);
	fflush(stdout);
	check(n == BACKLOG, "the backlog's worth was waiting", n);

	close(fd);

	if (failures == 0)
		printf("listentest: OK\n");
	else
		printf("listentest: %d checks FAILED\n", failures);
	fflush(stdout);
	return failures == 0 ? 0 : 1;
}
