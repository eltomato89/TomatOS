# Sockets

TomatOS v0.8 has BSD sockets for TCP clients, and v0.10 adds TCP servers:
`bind()`, `listen()` and `accept()`. A socket is a descriptor like
any other: `read()`, `write()`, `close()`, `poll()`, `dup()` and
inheritance by a spawned program work on it unchanged (see
[processes.md](processes.md)). This file describes what is there, how it
behaves, and what is reserved for later. Files are in [files.md](files.md)
and windows in [windows.md](windows.md). Which C library functions exist is
listed in [libc.md](libc.md).

The kernel side is `src/kernel/syssock.c`, on the TCP stack in
`src/net/tcp.c`. The calls are numbers 80 to 91 in `abi/tomatos/abi.h`.
The constants are Linux's, and `tos_sockaddr_in` is `struct sockaddr_in`
byte for byte (`user/lib/tomatos/abi_check.c` checks both at compile time),
so libtomatos (`user/lib/tomatos/socket.c`, `netdb.c`) mostly passes calls
through.

## What there is

| Call | Supported |
|---|---|
| `socket()` | `AF_INET` with `SOCK_STREAM`, protocol 0 or `IPPROTO_TCP`. `SOCK_NONBLOCK` and `SOCK_CLOEXEC` may be or'ed into the type. |
| `connect()` | Blocking or non-blocking, to an IPv4 address. |
| `send()`, `recv()`, `read()`, `write()` | Yes. `sendto()` without an address and `recvfrom()` work on a connected socket. |
| `shutdown()` | `SHUT_RD`, `SHUT_WR`, `SHUT_RDWR`. |
| `getsockopt()`, `setsockopt()` | The options below. |
| `getsockname()`, `getpeername()` | Yes. |
| `ioctl(FIONREAD)`, `ioctl(FIONBIO)` | Yes. |
| `getaddrinfo()`, `gethostbyname()` | Numeric addresses, and one IPv4 address per name from DNS. |
| `bind()`, `listen()`, `accept()`, `accept4()` | Yes, for TCP servers. See [Listening](#listening). |
| UDP, IPv6, Unix domain sockets, `socketpair()` | No. |

Other families are `EAFNOSUPPORT`. `SOCK_DGRAM` is `EPROTONOSUPPORT`, any
other type `EINVAL`. A socket call on a descriptor that is not a socket is
`ENOTSOCK`.

There are at most sixteen TCP slots in the whole system
(`TCP_MAX_CONNS` in `src/include/tcp.h`), shared by every program: one
per connection, and for a listening socket one plus its backlog (see
[The slot budget](#the-slot-budget)). A `connect()` that finds none free
fails with `ENOBUFS`. A connection
belongs to its socket until the socket is closed, finished or not: after
`shutdown()` and the peer's FIN it still holds whatever the program has not
read, and only `close()` gives the slot back. A connection that is closing
after its socket was closed (`TIME_WAIT`, or waiting for the peer's FIN)
does not block a new one: its slot is taken over when needed.

## Connecting

A socket starts **new**. `connect()` sends the SYN and makes it
**connecting**. It then becomes **open** when the handshake completes, or
**failed** when the connection is refused or nothing answers. An open
socket becomes failed when the connection is reset. A failed socket can be
connected again, as on Linux.

**Blocking** `connect()` waits until the handshake is done, the peer
refuses (`ECONNREFUSED`), or 10 seconds have passed (`ETIMEDOUT`).

**Non-blocking** `connect()` returns `EINPROGRESS` once the SYN is out. The
program then waits for `POLLOUT` and reads the outcome from `SO_ERROR`. A
connecting socket reports nothing to `poll()`. Once it is open it reports
`POLLOUT`. Once it has failed it reports `POLLOUT`, `POLLIN`, `POLLHUP`
and `POLLERR`, and `SO_ERROR` gives `ECONNREFUSED` or `ETIMEDOUT`. There
is no 10-second bound on this path. TCP gives up after its own
retransmissions, and the program's `poll()` timeout is how it waits for
less.

Other answers from `connect()`:

| Error | When |
|---|---|
| `EALREADY` | The socket is already connecting. |
| `EISCONN` | The socket is already open. |
| `ENETUNREACH` | The address is `0.0.0.0` or `255.255.255.255`. |
| `ECONNREFUSED` | Port 0, or the peer refused. |
| `ENETDOWN` | No network card, or no address from DHCP yet. |
| `ENOBUFS` | All sixteen TCP slots are in use. |
| `EINVAL` | The socket is listening. |
| `EOPNOTSUPP` | The socket was bound to a port (`bind()` is for servers here). |
| `EINVAL` | The address length is shorter than `struct sockaddr_in`. |
| `EAFNOSUPPORT` | The address is not `AF_INET`. |

A connect with a time limit, using a name:

```c
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* A socket connected to host:port within timeout_ms, non-blocking, or -1
*  with errno set. */
int connect_within(const char *host, const char *port, int timeout_ms)
{
    struct addrinfo hints, *ai;
    struct pollfd p;
    socklen_t len;
    int fd, r, err;

    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    r = getaddrinfo(host, port, &hints, &ai);   /* may wait for DNS */
    if (r != 0) {
        fprintf(stderr, "%s: %s\n", host, gai_strerror(r));
        errno = EHOSTUNREACH;
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        freeaddrinfo(ai);
        return -1;
    }
    r = connect(fd, ai->ai_addr, ai->ai_addrlen);
    freeaddrinfo(ai);
    if (r == 0)
        return fd;
    if (errno != EINPROGRESS)
        goto fail;

    p.fd = fd;
    p.events = POLLOUT;
    p.revents = 0;
    r = poll(&p, 1, timeout_ms);
    if (r < 0)
        goto fail;
    if (r == 0) {
        errno = ETIMEDOUT;
        goto fail;
    }

    len = sizeof err;
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0)
        goto fail;
    if (err != 0) {
        errno = err;
        goto fail;
    }
    return fd;

fail:
    err = errno;
    close(fd);
    errno = err;
    return -1;
}
```

## Sending and receiving

**`recv()`** (and `read()`) returns:

- the bytes that have arrived, up to 32 KiB per call (the whole receive
  buffer, `TCP_RCV_BUF`);
- 0 at the end of the stream, after everything that arrived before the
  peer's FIN has been read, and always after `shutdown(SHUT_RD)`;
- `ECONNRESET` once the connection has been reset, again only after the
  data that arrived before the reset has been read;
- `ENOTCONN` on a socket that was never connected;
- for a failed socket, its pending error once, then 0;
- `EAGAIN` when nothing is there and the socket is non-blocking or
  `MSG_DONTWAIT` was given. A blocking `recv()` on a connecting socket waits
  for the handshake.

**`send()`** (and `write()`) takes at most 64 KiB per call (`TOS_IO_MAX`).
A blocking `send()` returns only when it has handed all of it to TCP, as on
other systems. A non-blocking one takes what fits into the send buffer
(4 KiB, `TCP_SND_BUF`) and returns that count, or `EAGAIN` if nothing fits.
After our side is closed (`shutdown(SHUT_WR)`, or a closing state) `send()`
is `EPIPE`. On a reset connection it is `ECONNRESET`. If some bytes were
taken before the failure, the count is returned, and the next call reports
the failure.

There is no `SIGPIPE`, because there are no signals. `MSG_NOSIGNAL` is
accepted and is what every send does anyway. `MSG_DONTWAIT` applies to the
one call. Every other flag, including `MSG_PEEK`, is `EOPNOTSUPP`.

**No timeouts.** `send()` and `recv()` have no time limit, and
`SO_SNDTIMEO`/`SO_RCVTIMEO` are not supported. A peer that stops
acknowledging is given up on by TCP, which resets the connection. A peer
that simply sends nothing is something POSIX lets a program wait for as
long as it likes. A program that wants to wait for less uses `poll()` with
a timeout. The Terminal's Ctrl+C still ends a program that waits too long.

## Closing

`shutdown(SHUT_WR)` sends our FIN: the peer sees the end of the stream,
and the program can still read the answer. `shutdown(SHUT_RD)` is local:
`recv()` returns 0 from then on. Both are `ENOTCONN` on a socket that is not
open, and an unknown `how` is `EINVAL`.

`close()` of the last descriptor finishes the connection **gracefully**,
with a FIN. The TCP stack completes the close on its own (retransmissions,
the peer's FIN, `TIME_WAIT`) after the descriptor is gone. Two cases end in
a reset instead, as on other systems: data the program never read is still
in the receive buffer, or more data arrives afterwards. Either way a peer
is sending into a connection nobody will read, and a FIN would tell it the
transfer went fine.

A program that **exits** without closing its sockets gets the same
graceful close, so a program can write its answer and exit, as POSIX
allows. A program that is **aborted** (a fault, `kill()`, Ctrl+C) has its
connections **reset**, because a FIN would tell the peer that the transfer
went well when it was cut off. The kernel tells the two apart by how the
program ended: one that called `exit()` (or returned from `main`) recorded
a status, and an aborted one did not. Which task happens to release the
descriptors makes no difference (rule 3 in `src/include/proc.h`). What
counts is the program that drops the **last** reference. A socket a parent
shares with an aborted child is still closed gracefully when the parent
closes it.

## Listening

A server binds a port, listens on it and accepts connections:

```c
struct sockaddr_in sa = { 0 };
int one = 1, fd, c;

fd = socket(AF_INET, SOCK_STREAM, 0);
setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
sa.sin_family = AF_INET;
sa.sin_port = htons(22);
sa.sin_addr.s_addr = htonl(INADDR_ANY);
if (bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fd, 4) != 0)
    return -1;
for (;;) {
    c = accept(fd, NULL, NULL);     /* waits for a connection */
    ...
}
```

**`bind()`** takes a new socket, once. The address is `INADDR_ANY` or the
machine's own address. Anything else is `EADDRNOTAVAIL`, and so is the
machine's address before DHCP has given it one. Port 0 leaves the choice to
`listen()`. A port that another socket has bound (listening or not) is
`EADDRINUSE`, with or without `SO_REUSEADDR`. Without `SO_REUSEADDR`, a
port that any connection of ours still uses is `EADDRINUSE` too,
connections a previous server accepted and is still closing included. A
socket that is bound already, or connecting or connected, is `EINVAL`.

A bound socket is for `listen()`. `connect()` on a socket bound to a port
is `EOPNOTSUPP`, because the TCP stack picks a client's port itself.

**`listen()`** makes the socket a listener. The backlog is clipped to 1 ..
`TOS_LISTEN_MAX` (4). A negative one is 1, which libtomatos arranges. Every
place in the backlog is **reserved when `listen()` is called**: a slot in
the connection table and the connection's buffers (36 KiB). The TCP
stack's receive path may not allocate, and a connection starts there with
the peer's SYN. So `listen()` is `ENOBUFS` when the table or the memory
cannot hold the whole backlog. A socket that was never bound gets a port
from the ephemeral range (49152 to 65535), as on Linux, and
`getsockname()` tells which. `listen()` on a listener changes nothing and
returns 0. On a connecting or connected socket it is `EINVAL`.

The backlog counts connections in the handshake and connections that have
completed it and wait for `accept()`. A SYN that arrives when the backlog
is full is **dropped without an answer**, as Linux does. The client sends
it again on its own schedule (about a second later at first), and by then
`accept()` may have made room. A handshake whose last ACK never comes is
given up after 15 seconds (the SYN,ACK sent at 1, 2, 4 and 8 seconds), and
its place goes back to the backlog. So does one the client resets. A
connection waiting for `accept()` has no time limit. Data the client sends
meanwhile is received and acknowledged, up to the 32 KiB window.

**`accept()`** and **`accept4()`** return a new socket for the oldest
connection that has completed its handshake. It is open from the start,
and `getpeername()` and `getsockname()` on it give the client's address
and this machine's address with the listener's port. `accept()` waits
without a time limit. On a non-blocking listener it is `EAGAIN` when
nothing is waiting. `poll()` reports `POLLIN` on the listener when
`accept()` would not wait. `accept4()` takes `SOCK_NONBLOCK` and
`SOCK_CLOEXEC` for the new descriptor. Other flags are `EINVAL`. The
peer's address is copied the way `getpeername()` copies it: cut short to
the caller's buffer, the full length reported. `accept()` on a socket that
is not listening is `EINVAL`.

`recv()` and `send()` on a listener are `ENOTCONN`. `connect()` is `EINVAL`.

**Closing the listener** resets every connection it has not handed over
yet. Their clients have done nothing wrong, but nobody will accept them,
and a FIN would say the transfer went fine. Connections already accepted
are sockets of their own and are not affected. The port is free again at
once for a socket with `SO_REUSEADDR`. Without it, it is free once the
accepted connections have finished closing.

There is no simultaneous open (two ends sending each other a SYN at the
same moment). A connecting socket that receives a bare SYN resets the
connection.

### The slot budget

The sixteen slots of the connection table are shared by everything:

| What | Slots |
|---|---|
| A connection (client or accepted) | 1, until its socket is closed and the close has finished |
| A listener | 1 for itself, plus 1 per place in its backlog, held from `listen()` to `close()` |
| A closing connection whose socket is gone (`FIN_WAIT`, `TIME_WAIT`) | 1, but taken over when a slot is needed |

A listener with the full backlog of 4 holds 5 slots and 144 KiB. When
`accept()` hands a connection over, that connection keeps its slot and
buffers, and the listener takes a new slot for its backlog. If the table is
full at that moment, the backlog is one smaller until a slot is free again.
The stack retries after every received frame. A listener's slots are never
taken over by `connect()`, so a busy client cannot starve a server's
backlog. A server that has accepted many connections can starve clients,
though. A full table is `ENOBUFS` for `connect()` and `listen()` alike.

`netstat` lists listeners (`LISTEN`) and their connections, including
those in the handshake (`SYN_RECEIVED`). The spare slots reserved for a
backlog are not connections and are not listed.

## Options

| Option | Behaviour |
|---|---|
| `SO_ERROR` | The pending error of a connect or connection that failed while nobody asked. Reading it clears it, and so does the next call that reports it. |
| `SO_REUSEADDR` | Stored and read back as 0 or 1. Set before `bind()`, it lets a port be bound while connections of ours on it are still finishing (`FIN_WAIT`, `TIME_WAIT`), as a restarted server needs. It never lets two sockets bind one port. |
| `SO_KEEPALIVE`, `TCP_NODELAY` | Stored and read back as 0 or 1. They change nothing: the TCP stack has no keepalive and never delays a segment to coalesce it. |
| `SO_SNDBUF`, `SO_RCVBUF` | Read back as 4096 and 32768, the real buffer sizes. Setting them is accepted and ignored. |
| anything else | `ENOPROTOOPT` |

An option value shorter than 4 bytes is `EINVAL`.

## Addresses and names

`getsockname()` gives the machine's address and the local port while the
socket is connecting or open (an accepted socket included). A bound or
listening socket gives the address it was bound to (`0.0.0.0` for any) and
its port. Otherwise it gives zeros. `getpeername()` gives
the peer's address and port when the socket is open, and `ENOTCONN`
otherwise. Both copy as much as fits into the caller's buffer and report
the full length, as POSIX says.

Names are resolved by the kernel's DNS client, through `resolve4(name,
&addr)` (call 88). It answers one question: the first IPv4 address of a
name, in network order.

- A dotted quad (`10.0.2.2`) is answered at once, without the network.
- A name in the DNS cache is answered at once too.
- Anything else is a lookup, and it **blocks**: up to 8 seconds to get the
  resolver (there is one, shared by every program) and up to 10 seconds
  for the answer. There is no non-blocking lookup. A program that must
  not block resolves before it starts waiting on other descriptors.
- `ENOENT`: no such name, or the server did not answer usefully.
  `ETIMEDOUT`: the kernel's own time limit ran out. `ENETDOWN`: no network
  or no DNS server from DHCP. `ENAMETOOLONG`: longer than 255 bytes.

libtomatos builds on it (`user/lib/tomatos/netdb.c`):

- `getaddrinfo()` returns one entry, `AF_INET` only (another family is
  `EAI_FAMILY`). The port is a number or one of a few well-known service
  names (`http`, `https`, `ssh`, `smtp` ...), since there is no
  `/etc/services`. `AI_NUMERICHOST`, `AI_NUMERICSERV`, `AI_PASSIVE` and
  `AI_CANONNAME` are honoured. A missing name is `EAI_NONAME`, a timeout or
  missing network `EAI_AGAIN`.
- `getnameinfo()` is numeric only. There is no reverse lookup, so
  `NI_NAMEREQD` fails.
- `gethostbyname()` returns one address in a static result.

## How poll sees a socket

| State | `revents` (of what was asked, plus `POLLERR`/`POLLHUP`) |
|---|---|
| New (never connected) | `POLLOUT`, `POLLHUP` |
| Listening, a connection waiting for `accept()` | `POLLIN` |
| Listening, nothing waiting | nothing |
| Connecting | nothing |
| Open, data or end of stream waiting, or `SHUT_RD` | `POLLIN` |
| Open, room in the send buffer, our side not closed | `POLLOUT` |
| Open, both directions finished | `POLLHUP` |
| Reset | `POLLIN`, `POLLOUT`, `POLLERR`, `POLLHUP` |
| Failed | `POLLIN`, `POLLOUT`, `POLLHUP`, and `POLLERR` while an error is pending |

`POLLIN` means a `recv()` would not wait: it returns bytes, 0 or an error.
A socket wakes `poll()` through the network's wait channel, which every
received frame wakes. A change caused by a TCP timer (a retransmission
giving up) wakes nobody, and is seen within `poll()`'s 50 ms step (see
[processes.md](processes.md)).

`select()` from libtomatos reports `POLLHUP` and `POLLERR` as readable,
which is what `select()` does everywhere.

## Reserved for later

- **UDP**: numbers 92 to 95 are reserved. `socket(AF_INET, SOCK_DGRAM, 0)`
  is `EPROTONOSUPPORT`. `getaddrinfo()` still returns an address for a
  datagram hint, so the refusal comes from `socket()`.
- **IPv6, Unix domain sockets, `socketpair()`, pipes**: not planned for
  v0.8.
