"""Smoke steps for listening sockets (v0.10): bind(), listen(), accept().

user/listentest is the server; this file is the client, on the host, with
Python's sockets. QEMU forwards 127.0.0.1:<servers.guest_listen_port> on
the host to the guest's port 7, which is where listentest listens -- so
every connection below goes host -> QEMU's user network -> the guest's
TCP, and arrives from 10.0.2.2. (Port 22 has a forward of its own, for the
guest's sshd, which holds that port from the boot on when the image says
"sshd = on" -- as the smoke test's image does, tools/smoke_steps/sshd.py.)

ONE THING TO KNOW ABOUT THE FORWARD. QEMU's user network (slirp) accepts
the host's connection itself, at once, and only then opens its own
connection to the guest. A host connect() therefore always succeeds; what
the guest did is seen afterwards, in what the socket reads: data, or the
end of the stream when the guest refused or reset its side. "Refused" below
means exactly that -- the stream ends without a byte.

What is checked, in listentest's order (its header says the guest's half):

  listening      listentest's own lines: the port bound and listening, a
                 second bind() EADDRINUSE, a non-blocking accept() EAGAIN
  echo           one connection: a line sent comes back byte for byte, the
                 guest prints the peer accept() gave it (10.0.2.2) and its
                 own end (10.0.2.15:7); "quit" makes the guest close first,
                 and the host reads the end of the stream
  rebind         the guest binds port 7 again while that connection
                 finishes: EADDRINUSE without SO_REUSEADDR, fine with it
  backlog        the guest stops accepting; the host opens four connections
                 against a backlog of two. poll() on the listener has to
                 wake, and once the guest drains it with non-blocking
                 accept() exactly two were waiting -- the first two, which
                 read "queued 1" and "queued 2". The other two never read a
                 byte: their SYNs found no room and were dropped, and when
                 listentest exits and its listener closes they are refused
                 (or, if a retransmitted SYN made it into the backlog after
                 the drain, reset with the listener) -- the stream ends
                 empty either way.
  refused        after listentest has exited, a new connection reads the
                 end of the stream without a byte: nothing listens on 7.
"""

import socket
import time

ECHO = b"hello from the host, through the forward\n"
QUIT = b"quit\n"

# Connections opened against listentest's backlog of 2, and how far apart.
EXTRA = 4
APART = 0.3


def _connect(ctx):
    s = socket.create_connection(("127.0.0.1", ctx.servers.guest_listen_port),
                                 timeout=20)
    s.settimeout(20)
    return s


def _read_until(sock, wanted, what, ctx):
    """Reads until wanted has arrived; fails on the end of the stream."""
    got = b""
    deadline = time.time() + 20
    while not got.endswith(wanted):
        if time.time() >= deadline:
            raise ctx.failure("%s: only %r arrived" % (what, got))
        chunk = sock.recv(4096)
        if not chunk:
            raise ctx.failure("%s: the stream ended after %r" % (what, got))
        got += chunk
    return got


def _read_to_end(sock, seconds):
    """Everything until the end of the stream, a reset or seconds. Returns
    (bytes, how): how is "eof", "reset" or "timeout"."""
    got = b""
    sock.settimeout(1.0)
    deadline = time.time() + seconds
    while time.time() < deadline:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            continue
        except (ConnectionResetError, ConnectionAbortedError):
            return got, "reset"
        if not chunk:
            return got, "eof"
        got += chunk
    return got, "timeout"


def console_session(ctx):
    mark = ctx.mark()
    ctx.monitor.type_line("listentest 7")
    for needle in ("listentest: second bind EADDRINUSE ok",
                   "listentest: non-blocking accept EAGAIN ok",
                   "listentest: listening on 0.0.0.0:7"):
        ctx.expect("listentest to say \"%s\"" % needle, needle, since=mark)
    ctx.report("listen", "port 7, EADDRINUSE and EAGAIN as expected")

    # --- echo ------------------------------------------------------------
    s = _connect(ctx)
    s.sendall(ECHO)
    got = _read_until(s, ECHO, "the echo", ctx)
    if got != ECHO:
        raise ctx.failure("the echo came back as %r, not %r" % (got, ECHO))
    ctx.expect("listentest to name the peer it accepted",
               "listentest: accepted 10.0.2.2:", since=mark)
    ctx.expect("listentest to name its own end",
               "listentest: local 10.0.2.15:7", since=mark)
    s.sendall(QUIT)
    _read_until(s, QUIT, "the echo of quit", ctx)
    rest, how = _read_to_end(s, 20)
    s.close()
    if rest or how != "eof":
        raise ctx.failure("after quit the guest should close: read %r, then "
                          "%s" % (rest, how))
    ctx.expect("listentest to have echoed everything",
               "listentest: echoed %d bytes" % (len(ECHO) + len(QUIT)),
               since=mark)
    ctx.report("accept/echo", "%d bytes both ways, the guest closed first"
               % (len(ECHO) + len(QUIT)))

    ctx.expect("listentest to bind the port again",
               "listentest: rebind: EADDRINUSE without SO_REUSEADDR, ok with "
               "it", since=mark)
    ctx.report("SO_REUSEADDR", "needed while the echo connection finishes")

    # --- backlog ---------------------------------------------------------
    ctx.expect("listentest to stop accepting", "listentest: holding the "
               "backlog", since=mark)
    conns = []
    for _ in range(EXTRA):
        conns.append(_connect(ctx))
        time.sleep(APART)
    ctx.expect("poll() on the listener to see a connection waiting",
               "listentest: poll sees a connection waiting", since=mark)
    match = ctx.wait_line("listentest to count the connections that were "
                          "waiting", r"listentest: (\d+) connections were "
                          r"waiting", since=mark, seconds=30)
    if int(match.group(1)) != 2:
        raise ctx.failure("%s connections were waiting for a backlog of 2"
                          % match.group(1))

    # The first two were queued and answered; their streams end after the
    # line. The other two end without a byte once listentest is gone.
    for i, sock in enumerate(conns):
        got, how = _read_to_end(sock, 30)
        sock.close()
        if i < 2:
            wanted = b"queued %d\n" % (i + 1)
            if got != wanted or how != "eof":
                raise ctx.failure("connection %d of the backlog read %r, "
                                  "then %s -- wanted %r and the end"
                                  % (i + 1, got, how, wanted))
        elif got or how == "timeout":
            raise ctx.failure("connection %d, beyond the backlog, read %r, "
                              "then %s -- it should never have been "
                              "answered, and should end when the listener "
                              "does" % (i + 1, got, how))
    ctx.expect("listentest to pass", "listentest: OK", since=mark)
    ctx.expect("the prompt after listentest", ctx.prompt, since=mark)
    ctx.report("backlog", "2 of %d queued, the rest dropped, then refused"
               % EXTRA)

    # --- refused ---------------------------------------------------------
    s = _connect(ctx)
    try:
        s.sendall(b"anyone?\n")
    except OSError:
        pass
    got, how = _read_to_end(s, 20)
    s.close()
    if got or how == "timeout":
        raise ctx.failure("with nothing listening a connection read %r, then "
                          "%s -- it should have been refused" % (got, how))
    ctx.report("refused", "nothing listens on 7 any more (%s)" % how)
