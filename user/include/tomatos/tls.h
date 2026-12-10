/* TomatOS - TLS for programs
*  Desc: A TLS 1.2 client connection on top of a TCP socket, without waiting.
*
*  The library is user/lib/tls/tls.c, built on BearSSL (third_party/bearssl).
*  A connection is opaque: everything BearSSL needs -- its engine, the
*  certificate checker and 33 KB of record buffers -- lives in one block from
*  malloc(), and a program only ever holds the pointer.
*
*  Nothing here waits. Every call does what can be done with the bytes that
*  are already there, moves whatever the network will take, and comes back:
*  TLS_AGAIN where a blocking library would have slept. The socket must
*  therefore be non-blocking -- SOCK_NONBLOCK when it was made, or O_NONBLOCK
*  set with fcntl() -- and connected before tls_open(): poll() said POLLOUT
*  and getsockopt(SO_ERROR) said 0. In between two calls, tls_wants() says
*  what to poll() the socket for.
*
*  Errors are negative numbers in three ranges: -errno when the socket
*  failed underneath (-ECONNRESET, -EPIPE ...), TLS_ERROR(x) for BearSSL's
*  error x (a refused certificate, a broken record, an alert from the
*  server), and TLS_ENOMEM. tls_strerror() turns the last two into a
*  sentence. The ranges cannot meet: errno values stay far below 1000.
*/
#ifndef TOMATOS_TLS_H
#define TOMATOS_TLS_H

#include <errno.h>
#include <stddef.h>

/* "Not yet, ask again" -- the same number a non-blocking socket call's
*  -errno would be, so a caller that handles both sockets and TLS needs one
*  test. */
#define TLS_AGAIN           (-EAGAIN)

/* Errors of the TLS layer itself. TLS_ERROR(x) holds BearSSL's error x, which
*  is below 1024 (a received alert is 256 + its number, a sent one 512 +). */
#define TLS_ERROR_BASE      1000
#define TLS_ERROR(x)        (-(TLS_ERROR_BASE + (x)))
#define TLS_IS_ERROR(e)     ((e) <= -TLS_ERROR_BASE && (e) > -(TLS_ERROR_BASE + 1024))
#define TLS_ENOMEM          (-(TLS_ERROR_BASE + 1023))

/* tls_open() flags. */
#define TLS_INSECURE        0x01   /* accept ANY certificate. For a test
                                   *  server with a self-made certificate,
                                   *  nothing else: it lets anybody between
                                   *  here and the server read and change
                                   *  everything. */

typedef struct tls_conn tls_conn;

/* The roots a certificate chain must end in are read from files the first
*  time a connection checks one: /SHARE/TLS/CACERTS.PEM (Mozilla's list,
*  shipped) and, if there is one, /ETC/TLS/CACERTS.PEM (the user's own).
*  tls_use_roots() makes path the only file read instead; it must be called
*  before that first connection. 0, or -1 when it is too late or path is
*  empty. */
int tls_use_roots(const char *path);

/* Starts a client handshake on a connected, non-blocking socket. host is the
*  name the certificate must be issued for, and is sent to the server (SNI)
*  so it can pick the right one; it may not be empty unless TLS_INSECURE is
*  set. Returns the connection, or 0 with *err set. The connection owns the
*  socket from here on: tls_close() closes both. */
tls_conn *tls_open(int sock, const char *host, unsigned flags, int *err);

/* Moves the handshake along. 0 once it is complete and the certificate was
*  accepted, TLS_AGAIN while it is still going, or a negative error. */
int tls_handshake(tls_conn *t);

/* Decrypted bytes into buf. Returns how many (at most len, which must not be
*  0), 0 at the end of the stream, TLS_AGAIN when nothing is there yet, or a
*  negative error. The
*  end of the stream is the server's close_notify or the TCP connection
*  ending -- many servers skip the former, and HTTP's own framing is what says
*  whether a body is complete. */
int tls_read(tls_conn *t, void *buf, unsigned long len);

/* Encrypts and queues up to len bytes. Returns how many were taken (fewer is
*  normal; send the rest afterwards), TLS_AGAIN when there is no room yet
*  (also during the handshake), or a negative error. */
int tls_write(tls_conn *t, const void *buf, unsigned long len);

/* What the connection is waiting for after a call answered TLS_AGAIN, as
*  poll() events for its socket: POLLOUT while records are waiting to go out
*  and the socket would take no more, POLLIN while the engine wants records
*  from the server, both at once, or 0 when the socket has nothing more to
*  give -- the next call then reports what that means. */
int tls_wants(tls_conn *t);

/* Says goodbye if it can do so without waiting, closes the socket and frees
*  everything. t may be 0. */
void tls_close(tls_conn *t);

/* Bytes taken from the TCP stream so far, handshake and record headers
*  included. A record of 16 KiB arrives in pieces and yields nothing to
*  tls_read() until it is whole; this count is what shows it is coming, for a
*  caller that times out a connection on which nothing moves. */
unsigned long tls_received(tls_conn *t);

/* What was agreed, for a person: "TLS 1.2, ECDHE-RSA, AES-128-GCM, X25519".
*  Meaningful once tls_handshake() returned 0. */
void tls_describe(tls_conn *t, char *buf, size_t len);

/* A TLS error as a sentence without a full stop, e.g. "the certificate has
*  expired, or is not valid yet". 0 for a number that is not a TLS error. */
const char *tls_strerror(int err);

#endif
