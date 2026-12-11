/* TomatOS - socktest: BSD sockets, from ring 3
*  Desc: socket(), connect(), poll(), send(), recv() and the rest, against
*        the smoke test's HTTP server and against a port nobody listens on.
*
*  Usage: socktest <http port> <closed port>
*
*  Both ports are on the host, which QEMU's user network makes 10.0.2.2.
*  The smoke test (tools/smoke_steps/proc.py) passes the port of its own
*  HTTP server and one it has just found free and closed again.
*
*    - a non-blocking connect: EINPROGRESS, then poll(POLLOUT), SO_ERROR 0,
*      both names; a request with write(), the page with read() and poll()
*      until the end of the stream
*    - a blocking connect, send(), shutdown(SHUT_WR) and recv() to the end
*    - the same, with the page left unread until the server has closed and
*      every other connection slot is taken: the slot is still the
*      socket's, ENOBUFS for the one too many, and the page reads whole
*    - a connection the server resets: POLLERR and SO_ERROR ECONNRESET,
*      both once, then the end of the stream from recv() and EPIPE from
*      send()
*    - the closed port: ECONNREFUSED from a blocking connect, and from a
*      non-blocking one POLLOUT with POLLERR and SO_ERROR ECONNREFUSED --
*      or ECONNREFUSED from connect() again, once, after which the next
*      connect() starts a new handshake
*    - the errors for descriptors that are not sockets, families and types
*      there are none of, and options nobody knows
*
*  Uses newlib for printf and the string functions, and talks to the
*  kernel through tomatos/sys.h directly rather than through the C
*  library's socket calls, so every result is the raw -TOS_Exxx, with no
*  errno in between. Prints "socktest: OK" at the end, or
*  "socktest: FAIL ...".
*/
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tomatos/sys.h>

/* 10.0.2.2 and 10.0.2.15, QEMU's user network: the host and this guest. */
#define HOST_ADDR    0x0A000202u
#define GUEST_ADDR   0x0A00020Fu

/* What the smoke test's server sends for /page: 120 numbered lines. */
#define PAGE_LAST    "line 120 of the smoke test page"
#define REQUEST      "GET /page HTTP/1.0\r\n\r\n"

/* What the server answers with a reset instead of a page. */
#define RESET_REQUEST "GET /reset HTTP/1.0\r\n\r\n"

#define WAIT_MS      10000

/* Connections the kernel keeps at once: tcp.h's TCP_MAX_CONNS. */
#define TCP_SLOTS    16

static int failures;

/* Everything the server sent, for looking at once the stream has ended. */
static char page[16384];

static void check(int ok, const char *what, int got)
{
	if (ok) return;
	printf("socktest: FAIL %s (got %d)\n", what, got);
	failures++;
}

static uint16_t net16(uint16_t v)
{
	return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t net32(uint32_t v)
{
	return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

static void host_addr(tos_sockaddr_in *sa, int port)
{
	memset(sa, 0, sizeof(*sa));
	sa->family = TOS_AF_INET;
	sa->port   = net16((uint16_t)port);
	sa->addr   = net32(HOST_ADDR);
}

static int so_error(int fd)
{
	int32_t value;
	uint32_t len;
	int rc;

	value = -1;
	len = sizeof(value);
	rc = tos_getsockopt(fd, TOS_SOL_SOCKET, TOS_SO_ERROR, &value, &len);
	check(rc == 0 && len == sizeof(value), "getsockopt(SO_ERROR)", rc);
	return rc == 0 ? (int)value : rc;
}

static int wait_for(int fd, int events)
{
	tos_pollfd pfd;
	int rc;

	pfd.fd = fd;
	pfd.events = (int16_t)events;
	pfd.revents = 0;
	rc = tos_poll(&pfd, 1, WAIT_MS);
	if (rc != 1) return rc < 0 ? rc : 0;
	return pfd.revents;
}

/* Checks a whole response: a 200 at the top and the page's last line. */
static void check_page(int len, const char *how)
{
	page[len] = '\0';
	check(len > 0 && strncmp(page, "HTTP/1.", 7) == 0 &&
	      strstr(page, " 200 ") != 0, how, len);
	check(strstr(page, PAGE_LAST) != 0, "the whole page arrived", len);
}

static void test_nonblocking(int port)
{
	tos_sockaddr_in sa;
	tos_stat st;
	uint32_t len;
	int revents;
	int total;
	int fd;
	int rc;
	int n;

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM | TOS_SOCK_NONBLOCK, 0);
	check(fd >= 3, "socket(SOCK_NONBLOCK)", fd);
	if (fd < 0) return;

	rc = tos_fstat(fd, &st);
	check(rc == 0 && (st.mode & TOS_S_IFMT) == TOS_S_IFSOCK,
	      "fstat() says socket", (int)st.mode);

	len = sizeof(sa);
	rc = tos_sockname(fd, TOS_SOCKNAME_PEER, &sa, &len);
	check(rc == -TOS_ENOTCONN, "getpeername() before connect()", rc);

	host_addr(&sa, port);
	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == -TOS_EINPROGRESS, "a non-blocking connect()", rc);

	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == -TOS_EALREADY || rc == -TOS_EISCONN,
	      "connect() again while it connects", rc);

	revents = wait_for(fd, TOS_POLLOUT);
	check(revents == TOS_POLLOUT, "poll(POLLOUT) once connected", revents);
	check(so_error(fd) == 0, "SO_ERROR after a good connect", 0);

	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == -TOS_EISCONN, "connect() when connected", rc);

	len = sizeof(sa);
	rc = tos_sockname(fd, TOS_SOCKNAME_PEER, &sa, &len);
	check(rc == 0 && len == sizeof(sa) && sa.addr == net32(HOST_ADDR) &&
	      net16(sa.port) == port, "getpeername()", rc);

	len = sizeof(sa);
	rc = tos_sockname(fd, TOS_SOCKNAME_LOCAL, &sa, &len);
	check(rc == 0 && sa.addr == net32(GUEST_ADDR) && sa.port != 0,
	      "getsockname()", rc);

	n = tos_write(fd, REQUEST, (uint32_t)strlen(REQUEST));
	check(n == (int)strlen(REQUEST), "write() of the request", n);

	n = tos_recv(fd, page, 16, TOS_MSG_PEEK);
	check(n == -TOS_EOPNOTSUPP, "MSG_PEEK", n);

	/* read() until the end of the stream, waiting with poll() whenever
	*  there is nothing yet. */
	total = 0;
	for (;;)
	{
		n = tos_read(fd, page + total, (uint32_t)(sizeof(page) - 1 - total));
		if (n > 0)
		{
			total += n;
			if (total >= (int)sizeof(page) - 1) break;
			continue;
		}
		if (n == 0) break;
		if (n != -TOS_EAGAIN)
		{
			check(0, "read() from the socket", n);
			break;
		}
		revents = wait_for(fd, TOS_POLLIN);
		if (!(revents & TOS_POLLIN))
		{
			check(0, "poll(POLLIN) while the page arrives", revents);
			break;
		}
	}
	check_page(total, "a 200 response, read with poll()");

	revents = wait_for(fd, TOS_POLLIN);
	check(revents & TOS_POLLIN, "poll() at the end of the stream", revents);
	n = tos_read(fd, page, 16);
	check(n == 0, "read() at the end of the stream", n);

	rc = tos_close(fd);
	check(rc == 0, "close() of the socket", rc);

	printf("socktest: non-blocking: %d bytes\n", total);
}

static void test_blocking(int port)
{
	tos_sockaddr_in sa;
	int32_t value;
	uint32_t len;
	int total;
	int fd;
	int rc;
	int n;

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM, TOS_IPPROTO_TCP);
	check(fd >= 3, "socket()", fd);
	if (fd < 0) return;

	value = 1;
	rc = tos_setsockopt(fd, TOS_IPPROTO_TCP, TOS_TCP_NODELAY, &value,
	                    sizeof(value));
	check(rc == 0, "setsockopt(TCP_NODELAY)", rc);
	value = 0;
	len = sizeof(value);
	rc = tos_getsockopt(fd, TOS_IPPROTO_TCP, TOS_TCP_NODELAY, &value, &len);
	check(rc == 0 && value == 1, "TCP_NODELAY reads back", (int)value);

	rc = tos_getsockopt(fd, TOS_SOL_SOCKET, 999, &value, &len);
	check(rc == -TOS_ENOPROTOOPT, "an option nobody knows", rc);

	rc = tos_shutdown(fd, TOS_SHUT_WR);
	check(rc == -TOS_ENOTCONN, "shutdown() before connect()", rc);

	host_addr(&sa, port);
	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == 0, "a blocking connect()", rc);

	n = tos_send(fd, REQUEST, (uint32_t)strlen(REQUEST), 0);
	check(n == (int)strlen(REQUEST), "send() of the request", n);

	rc = tos_shutdown(fd, TOS_SHUT_WR);
	check(rc == 0, "shutdown(SHUT_WR)", rc);

	n = tos_send(fd, "x", 1, 0);
	check(n == -TOS_EPIPE, "send() after shutdown(SHUT_WR)", n);

	total = 0;
	for (;;)
	{
		n = tos_recv(fd, page + total, (uint32_t)(sizeof(page) - 1 - total), 0);
		if (n <= 0)
		{
			check(n == 0, "recv() to the end of the stream", n);
			break;
		}
		total += n;
		if (total >= (int)sizeof(page) - 1) break;
	}
	check_page(total, "a 200 response, read blocking");

	tos_close(fd);
	printf("socktest: blocking: %d bytes\n", total);
}

/* A half-closed connection whose whole answer, FIN and all, has arrived
*  and sits unread, while every other connection slot fills up. tcp.c has
*  TCP_SLOTS of them, and the finished connection -- in TIME_WAIT once the
*  server's FIN is in -- is still this socket's: the next connection must
*  not take its slot over, and the page must still be there to read, with
*  the end of the stream after it. */
static void test_held(int port)
{
	tos_sockaddr_in sa;
	int extra[TCP_SLOTS];
	int opened;
	int revents;
	int total;
	int full;
	int fd;
	int rc;
	int n;
	int i;

	host_addr(&sa, port);

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM, 0);
	check(fd >= 0, "socket() for the held connection", fd);
	if (fd < 0) return;

	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == 0, "connect() for the held connection", rc);
	n = tos_send(fd, REQUEST, (uint32_t)strlen(REQUEST), 0);
	check(n == (int)strlen(REQUEST), "send() on the held connection", n);
	rc = tos_shutdown(fd, TOS_SHUT_WR);
	check(rc == 0, "shutdown(SHUT_WR) on the held connection", rc);

	/* No events asked for, so only POLLHUP ends the wait: both directions
	*  are over, and everything the server sent is in front of its FIN. */
	revents = wait_for(fd, 0);
	check(revents & TOS_POLLHUP, "poll() sees the server's FIN", revents);

	/* Every other slot. Whatever the tests before left behind was closed,
	*  and those slots are free to take; this one is not, so the last
	*  attempt finds the table full. */
	opened = 0;
	full = 0;
	for (i = 0; i < TCP_SLOTS; i++)
	{
		extra[opened] = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM, 0);
		if (extra[opened] < 0)
		{
			check(0, "socket() to fill the table", extra[opened]);
			break;
		}
		rc = tos_connect(extra[opened], &sa, sizeof(sa));
		if (rc == -TOS_ENOBUFS)
		{
			full = 1;
			tos_close(extra[opened]);
			break;
		}
		check(rc == 0, "connect() to fill the table", rc);
		opened++;
	}
	check(full, "connect() with every slot held says ENOBUFS", opened);

	total = 0;
	for (;;)
	{
		n = tos_recv(fd, page + total, (uint32_t)(sizeof(page) - 1 - total), 0);
		if (n <= 0)
		{
			check(n == 0, "recv() of the held connection to its end", n);
			break;
		}
		total += n;
		if (total >= (int)sizeof(page) - 1) break;
	}
	check_page(total, "the page of the held connection");

	tos_close(fd);
	for (i = 0; i < opened; i++)
		tos_close(extra[i]);

	printf("socktest: held: %d bytes, %d more connections\n", total, opened);
}

/* A connection the server ends with a reset rather than an answer.
*  poll() says POLLERR and SO_ERROR says why; after that the reset has been
*  told, so POLLERR is gone, recv() reports the end of the stream and
*  send() EPIPE, as on Linux. */
static void test_reset(int port)
{
	tos_sockaddr_in sa;
	int revents;
	int fd;
	int rc;
	int n;

	host_addr(&sa, port);

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM, 0);
	check(fd >= 0, "socket() for the reset", fd);
	if (fd < 0) return;

	rc = tos_connect(fd, &sa, sizeof(sa));
	check(rc == 0, "connect() for the reset", rc);
	n = tos_send(fd, RESET_REQUEST, (uint32_t)strlen(RESET_REQUEST), 0);
	check(n == (int)strlen(RESET_REQUEST), "send() of the request to reset",
	      n);

	revents = wait_for(fd, TOS_POLLIN);
	check(revents & TOS_POLLERR, "poll() says POLLERR after the reset",
	      revents);
	rc = so_error(fd);
	check(rc == TOS_ECONNRESET, "SO_ERROR says ECONNRESET", rc);

	revents = wait_for(fd, TOS_POLLIN);
	check((revents & TOS_POLLHUP) && !(revents & TOS_POLLERR),
	      "POLLERR is gone once SO_ERROR told it", revents);

	n = tos_recv(fd, page, 16, 0);
	check(n == 0, "recv() after the reset was told", n);
	n = tos_send(fd, "x", 1, 0);
	check(n == -TOS_EPIPE, "send() after the reset was told", n);

	tos_close(fd);
}

static void test_refused(int port)
{
	tos_sockaddr_in sa;
	int revents;
	int fd;
	int rc;

	host_addr(&sa, port);

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM, 0);
	check(fd >= 0, "socket() for the closed port", fd);
	if (fd >= 0)
	{
		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_ECONNREFUSED, "a blocking connect() refused", rc);
		tos_close(fd);
	}

	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM | TOS_SOCK_NONBLOCK, 0);
	if (fd >= 0)
	{
		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_EINPROGRESS, "a non-blocking connect() to it", rc);

		revents = wait_for(fd, TOS_POLLOUT);
		check((revents & TOS_POLLOUT) && (revents & TOS_POLLERR),
		      "poll() says POLLOUT and POLLERR", revents);

		rc = so_error(fd);
		check(rc == TOS_ECONNREFUSED, "SO_ERROR says ECONNREFUSED", rc);
		rc = so_error(fd);
		check(rc == 0, "SO_ERROR is cleared by reading it", rc);

		tos_close(fd);
	}

	/* The other way to learn the outcome: connect() again, which says
	*  what SO_ERROR would have, and clears it. The connect() after that
	*  starts a new handshake, refused in its turn. */
	fd = tos_socket(TOS_AF_INET, TOS_SOCK_STREAM | TOS_SOCK_NONBLOCK, 0);
	if (fd >= 0)
	{
		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_EINPROGRESS, "a non-blocking connect(), to ask twice",
		      rc);

		revents = wait_for(fd, TOS_POLLOUT);
		check(revents & TOS_POLLOUT, "poll(POLLOUT) once refused", revents);

		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_ECONNREFUSED, "connect() again says ECONNREFUSED", rc);
		rc = so_error(fd);
		check(rc == 0, "SO_ERROR is cleared by that connect()", rc);

		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_EINPROGRESS, "the connect() after it starts afresh",
		      rc);
		revents = wait_for(fd, TOS_POLLOUT);
		check((revents & TOS_POLLOUT) && (revents & TOS_POLLERR),
		      "poll() says the new one was refused too", revents);
		rc = tos_connect(fd, &sa, sizeof(sa));
		check(rc == -TOS_ECONNREFUSED, "and connect() says so again", rc);

		tos_close(fd);
	}
}

static void test_errors(void)
{
	tos_sockaddr_in sa;
	uint32_t addr;
	int rc;

	host_addr(&sa, 80);

	rc = tos_connect(1, &sa, sizeof(sa));
	check(rc == -TOS_ENOTSOCK, "connect() on the console", rc);

	rc = tos_send(29, "x", 1, 0);
	check(rc == -TOS_EBADF, "send() on a closed descriptor", rc);

	rc = tos_socket(10, TOS_SOCK_STREAM, 0);
	check(rc == -TOS_EAFNOSUPPORT, "socket(AF_INET6)", rc);

	rc = tos_socket(TOS_AF_INET, TOS_SOCK_DGRAM, 0);
	check(rc == -TOS_EPROTONOSUPPORT, "socket(SOCK_DGRAM)", rc);

	addr = 0;
	rc = tos_resolve4("10.0.2.2", &addr);
	check(rc == 0 && addr == net32(HOST_ADDR), "resolve4() of a dotted quad",
	      rc);

	rc = tos_resolve4("", &addr);
	check(rc == -TOS_EINVAL, "resolve4() of nothing", rc);
}

/* A TCP port, the whole string and nothing else: strtol() alone would take
*  "80x" as 80 and "" as 0. */
static int parse_port(const char *s, int *out)
{
	char *end;
	long v;

	errno = 0;
	v = strtol(s, &end, 10);
	if (end == s || *end != '\0' || errno != 0 || v < 1 || v > 65535)
		return 0;
	*out = (int)v;
	return 1;
}

int main(int argc, char **argv)
{
	int http_port;
	int closed_port;

	if (argc != 3 || !parse_port(argv[1], &http_port) ||
	    !parse_port(argv[2], &closed_port))
	{
		printf("usage: socktest <http port> <closed port>\n");
		return 2;
	}

	test_errors();
	test_nonblocking(http_port);
	test_blocking(http_port);
	test_held(http_port);
	test_reset(http_port);
	test_refused(closed_port);

	if (failures != 0)
	{
		printf("socktest: %d checks failed\n", failures);
		return 1;
	}

	printf("socktest: OK\n");
	return 0;
}
