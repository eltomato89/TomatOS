/* TomatOS - TCP
*  Desc: A stream between two machines, built out of packets that may be lost,
*        duplicated or reordered.
*
*  Everything in this stack so far has been a message: an ARP request, an echo,
*  a DHCP offer, a DNS answer. Each was one packet, and losing one meant asking
*  again. TCP is different in kind, and the difference is what makes it the
*  largest piece here by some margin: the two ends have to agree on what has
*  been received, keep agreeing while packets go missing, and take the
*  connection down in a way that survives the last message being lost.
*
*  SEQUENCE NUMBERS WRAP, and that shapes every comparison in the
*  implementation. A 32 bit counter passes 4 GB and starts again, so "is this
*  byte newer than that one" cannot be written as a > b. It is written as
*  (int32_t)(a - b) > 0, which is correct as long as the two are less than 2 GB
*  apart -- and they always are, because a window is at most 64 KB. Every
*  comparison in this file must use that form. A plain > is a bug that will not
*  show up for hours of transfer and then corrupts a stream.
*
*  WHAT IS SENT IS NOT WHAT IS ACKNOWLEDGED. Data has to be kept after it goes
*  out, because the only evidence it arrived is an acknowledgement that may
*  never come. A send buffer is therefore not a queue that empties when the
*  card takes the bytes; it empties when the peer admits to having them.
*
*  CLOSING IS NOT ONE EVENT. Each side closes its own direction, so a
*  connection can be half open -- we have said everything and are still
*  listening, which is exactly what an HTTP client does after sending its
*  request. And the side that closes first has to wait afterwards, in TIME_WAIT,
*  because its last acknowledgement may have been lost and the peer may resend
*  a FIN that would otherwise be answered by a machine that has forgotten the
*  connection ever existed.
*
*  Scope, deliberately: both opens, active (tcp_connect()) and passive
*  (tcp_listen(), tcp_accept()), but not the simultaneous open in which two
*  ends send each other a SYN at once -- that needs a SYN_SENT connection to
*  turn into a SYN_RECEIVED one, and no program on this machine asks for it.
*  No out of order reassembly: a segment that arrives early is dropped and
*  the peer resends it, which is legal, simple, and slow only on a lossy
*  link. No Nagle, no delayed acknowledgement, no window scaling, no
*  selective acknowledgement, no urgent data, no congestion control beyond a
*  retransmission timer -- a hobby kernel fetching a page over a virtual
*  network is not where any of those earn their complexity.
*/
#ifndef __TCP_H
#define __TCP_H

#include "typedefs.h"

/* Slots in the connection table. Each connection costs its buffers, and
*  those come from the heap when it opens rather than from .bss, so this is a
*  limit on simultaneous use and not a permanent cost.
*
*  Sixteen, which is the ceiling: the handle packs the index into four bits.
*  It was four, then eight -- a web page is a document plus its pictures, a
*  browser fetches several at once, and connections a program has closed stay
*  in the table for a while to finish the protocol (FIN, then TIME_WAIT).
*  Listening (v0.10) is what took it to sixteen. A listening socket costs a
*  slot of its own and one more for every connection its backlog may hold,
*  reserved from listen() on (see tcp_listen()), and every connection it
*  accepts is a slot like any other: an SSH server with its backlog full and
*  two sessions open is already eight. */
#define TCP_MAX_CONNS      16

/* The largest backlog tcp_listen() reserves. abi.h promises programs the
*  same number as TOS_LISTEN_MAX, and syssock.c refuses to compile if the
*  two ever differ; this header does not include abi.h, which is why the
*  number is written twice. Four is a listener and four spares, five of the
*  sixteen slots and 144 KiB of heap, held for as long as it listens. */
#define TCP_LISTEN_MAX      4

/* The largest segment we will send or advertise. 1460 = the 1500 byte ethernet
*  MTU less 20 bytes of IP and 20 of TCP header. There is no fragmentation in
*  this stack, so a segment larger than this could not be sent at all -- the
*  number is a consequence, not a preference. The peer states its own in the
*  SYN and we must respect it; it may be smaller and often is. */
#define TCP_MSS         1460

/* Per connection buffers. The send buffer holds what has gone out and is not
*  yet acknowledged, so it bounds how much can be in flight; the receive buffer
*  is what the window advertises. Both are heap allocated on connect.
*
*  The receive buffer is 32 KiB, up from 8: the window is the most a peer may
*  send before it hears from us, so with 8 KiB a transfer across the internet
*  moved at most 8 KiB per round trip -- 80 KiB/s at 100 ms. 32 KiB is still
*  below 64 KiB, the largest window a 16-bit field can state, so no window
*  scaling is needed. Both must stay powers of two (tcp.c checks). */
#define TCP_SND_BUF     4096
#define TCP_RCV_BUF     32768

/* The states, in the order a client passes through them, then the two only
*  a server's end of a connection has. The names are the ones in RFC 793
*  because every description of TCP in the world uses them, and a private
*  vocabulary here would only make this file harder to check against the
*  specification. The numbers are this file's own (abi.h numbers them for
*  programs, see syskinfo.c), and the two passive states are appended rather
*  than slotted in so that none of the older ones moved. */
#define TCP_CLOSED         0   /* no connection                                */
#define TCP_SYN_SENT       1   /* our SYN is out, waiting for SYN,ACK          */
#define TCP_ESTABLISHED    2   /* both directions open                         */
#define TCP_FIN_WAIT_1     3   /* we closed, our FIN is not acknowledged yet   */
#define TCP_FIN_WAIT_2     4   /* our FIN is acknowledged, peer still sending  */
#define TCP_CLOSING        5   /* both closed at once, our FIN unacknowledged  */
#define TCP_TIME_WAIT      6   /* waiting in case our last ACK was lost        */
#define TCP_CLOSE_WAIT     7   /* peer closed, we may still send              */
#define TCP_LAST_ACK       8   /* we closed after the peer, waiting for its ACK*/
#define TCP_LISTEN         9   /* a port waiting for SYNs, no peer at all      */
#define TCP_SYN_RECEIVED  10   /* a peer's SYN answered, waiting for its ACK   */

/* Header flags, in the order they sit in the byte. */
#define TCP_FIN         0x01
#define TCP_SYN         0x02
#define TCP_RST         0x04
#define TCP_PSH         0x08
#define TCP_ACK         0x10
#define TCP_URG         0x20

typedef struct
{
    uint16_t src_port;
    uint16_t dst_port;
    uint32_t seq;
    uint32_t ack;
    uint8_t  offset;          /* header length in 32 bit words, high 4 bits   */
    uint8_t  flags;
    uint16_t window;
    uint16_t checksum;
    uint16_t urgent;
} __attribute__((packed)) tcp_header;

/* Errors. Negative, so a byte count stays distinguishable. */
#define TCP_ENOCONN      (-1)   /* no free connection, or the handle is not one */
#define TCP_ECLOSED      (-2)   /* the connection is gone, or was reset         */
#define TCP_EWOULDBLOCK  (-3)   /* nothing to read yet, or no room to write     */
#define TCP_EFAILED      (-4)   /* the stack is down, or an argument is wrong   */
#define TCP_EINUSE       (-5)   /* something already listens on that port       */

/* Called once when the stack comes up. Safe with no card present. */
extern void tcp_init(void);

/* Opens a connection. Returns a handle, or a negative error. It does NOT wait:
*  the handshake completes from the card's interrupt, so a caller watches
*  tcp_state() and calls tcp_poll() while it does -- the same shape as the DHCP
*  and DNS clients.
*
*  The slot behind the handle is the caller's until it gives it back with
*  tcp_abort() or tcp_disown(), whatever becomes of the connection meanwhile:
*  the stack never frees a held slot or hands it to another connection, so a
*  held handle never stops resolving. A connection that has ended stays in
*  TCP_CLOSED with whatever arrived before the end, and nothing times out a
*  held connection for being half open. */
extern int tcp_connect(uint32_t dst, uint16_t port);

/* Listens on a port: a handle for the listener, or a negative error.
*
*  local_ip is the address the listener answers on, host order, or
*  IP_ADDR_ANY for whichever address the machine has; port 0 picks one from
*  the ephemeral range. backlog (1 .. TOS_LISTEN_MAX, clipped) is how many
*  connections may be in the handshake or waiting for tcp_accept() at once.
*
*  EVERY ONE OF THOSE IS PAID FOR NOW. The receive path may not allocate
*  (rule 3 in tcp.c), and a SYN arrives on the receive path, so the slots and
*  the buffers of the backlog are taken here, in task context, before any
*  SYN can need them: a listener holds 1 + backlog slots and backlog times
*  36 KiB of heap for as long as it listens. A SYN that finds them all in use
*  is dropped without an answer, and the peer's own retransmission asks
*  again a second or so later -- the same as Linux with a full queue.
*  TCP_ENOCONN when the table or the heap cannot cover the backlog,
*  TCP_EINUSE when another listener has the port.
*
*  The listener's handle is the caller's like a connection's. tcp_abort(),
*  tcp_disown() and tcp_close() all end it, and with it every connection that
*  has not been accepted yet: those are reset. Accepted ones are not the
*  listener's any more and live on. */
extern int tcp_listen(uint32_t local_ip, uint16_t port, int backlog);

/* The oldest connection that has completed its handshake on this listener,
*  as a handle of its own -- held by the caller exactly as one from
*  tcp_connect() is -- or TCP_EWOULDBLOCK when there is none yet, or
*  TCP_ENOCONN when the handle is not a listener. Never waits. The peer's
*  address and port (host order) are stored where the pointers say; either
*  may be 0.
*
*  The accepted connection keeps the slot and the buffers it was given at
*  listen(), and the listener takes a new slot for its backlog in their
*  place -- here, in task context. When the table is full that cannot
*  happen at once and the backlog is one short until a later tcp_poll()
*  finds room. */
extern int tcp_accept(int listener, uint32_t *peer_ip, uint16_t *peer_port);

/* Is the port taken, as bind() asks it? A listener on it always counts;
*  with "any_connection", so does every connection of ours whose local end
*  is that port and that has not ended -- closing ones in FIN_WAIT or
*  TIME_WAIT included, which is what SO_REUSEADDR exists to step past. */
extern int tcp_port_in_use(uint16_t port, int any_connection);

/* Queues data. Returns how many bytes were taken, which can be fewer than
*  offered when the send buffer is full -- a caller has to look at the number
*  and send the rest later. Nothing is taken before the connection is
*  established. */
extern int tcp_send(int handle, const void *data, uint32_t len);

/* Takes delivered data out of the receive buffer. Returns how many bytes were
*  copied, 0 when there is nothing right now, and TCP_ECLOSED once the peer has
*  closed AND everything it sent has been read -- the ordering matters: data
*  that arrived before the FIN is still there to be read afterwards, and a
*  reader that stops at the FIN loses the end of the stream. */
extern int tcp_recv(int handle, void *buf, uint32_t len);

/* Closes our direction. The peer may still send, for as long as it likes, and
*  tcp_recv() keeps working until it closes too and after -- through
*  TIME_WAIT, which exists so that a lost final acknowledgement can be resent,
*  and TCP_CLOSED, until everything that arrived has been read. The handle
*  stays the caller's all the while; see tcp_connect(). */
extern int tcp_close(int handle);

/* Tears the connection down with a RST and frees the handle at once. For a
*  caller that has given up; a peer that receives this knows the connection
*  failed rather than ended. */
extern void tcp_abort(int handle);

/* Closes and lets go: the caller will never use this handle again, and the
*  stack finishes the close on its own -- our FIN and its retransmissions,
*  the peer's FIN, TIME_WAIT -- from tcp_poll(). The handle stops resolving
*  for the caller's purposes at once; the slot is freed when the protocol is
*  done with it, or taken over by tcp_connect() when it needs one.
*
*  Two cases end in a reset rather than a FIN, as on other systems: data the
*  caller never read is still in the receive buffer, and data arriving
*  afterwards. Either way there is a peer sending into a connection nobody
*  will read, and a FIN would tell it the transfer went fine. */
extern void tcp_disown(int handle);

/* What a program waiting on a connection needs to know without blocking:
*  the state (returned, or a negative error), bytes tcp_recv() would hand over
*  now, bytes tcp_send() would take now, and whether the connection ended in
*  a reset or a refusal rather than an orderly close. Any pointer may be 0.
*
*  For a listener the state is TCP_LISTEN and "readable" is the number of
*  connections tcp_accept() would hand over now -- which is what poll()'s
*  POLLIN on a listening socket means. */
extern int tcp_conn_info(int handle, uint32_t *readable, uint32_t *writable,
                         int *reset);

/* Non-zero while any connection is in a state whose timers have to run --
*  anything but CLOSED and LISTEN, which has none (its handshakes in
*  SYN_RECEIVED do, and count). The drain task polls faster while it is. */
extern int tcp_busy(void);

/* Drives every connection's timers: retransmission, the handshake timeout,
*  TIME_WAIT. The network's drain task calls it whenever it runs and at least
*  every NET_TIMER_MS while tcp_busy(), and anybody waiting on a connection
*  may call it too -- the receive path only reacts to segments that do
*  arrive, and the interesting failure is the one where none does. */
extern void tcp_poll(void);

extern int tcp_state(int handle);
extern const char *tcp_state_name(int state);

/* Why the last call failed, in words, for a caller that wants to say so. */
extern const char *tcp_last_error(void);

/* For a shell that wants to show what is open: how many connections exist and
*  what each one is. Fills in nothing it is passed a null pointer for.
*  Listeners are listed (TCP_LISTEN, peer 0) and so are their connections in
*  the handshake or waiting to be accepted; the spare slots a listener holds
*  for its backlog are not connections and are not. */
extern int tcp_conn_count(void);
extern int tcp_conn_get(int index, int *handle, uint32_t *peer, uint16_t *peer_port,
                        uint16_t *local_port, int *state,
                        uint32_t *sent, uint32_t *received);

/* Counters, for the shell to show what actually moved. */
extern uint32_t tcp_segments_sent(void);
extern uint32_t tcp_segments_received(void);
extern uint32_t tcp_segments_dropped(void);
extern uint32_t tcp_retransmits(void);

/* Called by the IP layer for protocol 6. Both addresses, because the checksum
*  covers them -- the same pseudo header UDP uses. */
extern void tcp_receive(uint32_t src_ip, uint32_t dst_ip,
                        const uint8_t *segment, uint32_t len);

#endif
