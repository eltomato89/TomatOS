/* TomatOS - Network stack
*  Desc: Ethernet, ARP, IP, ICMP and UDP -- enough to ping, and enough for a
*        DHCP client to ask for the address the rest of it needs.
*
*  Layering, and where the boundary sits: the card driver and this stack are
*  kernel code because they need interrupts, port I/O and memory the card can
*  reach by physical address. The tools that use them -- ping, ifconfig --
*  are ordinary programs' work and only live in the shell until there are
*  system calls for them.
*
*  Byte order is the thing to keep straight throughout. Everything on the
*  wire is big endian; the machine is little endian. Values are converted at
*  the edges, and every field in the packed headers below is stored in
*  NETWORK order -- read it with ntohs/ntohl, never directly.
*/
#ifndef __NET_H
#define __NET_H

#include "typedefs.h"

#define ETH_ALEN          6      /* MAC address length            */
#define ETH_HDR_LEN      14
#define ETH_MTU        1500
#define ETH_FRAME_MAX  1518

#define ETH_TYPE_IP    0x0800
#define ETH_TYPE_ARP   0x0806

#define IP_PROTO_ICMP     1
#define IP_PROTO_TCP      6
#define IP_PROTO_UDP     17

#define ICMP_ECHO_REPLY   0
#define ICMP_ECHO_REQUEST 8

#define ARP_CACHE_SIZE   16

#define UDP_HDR_LEN       8

/* The two addresses that are not a host.
*
*  IP_ADDR_ANY is "no address": what a machine puts in the source field before
*  it has one, which is exactly the situation a DHCP client starts in.
*  IP_ADDR_BROADCAST is the limited broadcast, delivered to every station on
*  the wire and routed nowhere. Both are needed before configuration, and
*  neither can be reached by asking ARP -- arp_lookup() answers a broadcast
*  address with the broadcast MAC directly, because nobody replies to a
*  request for it. */
#define IP_ADDR_ANY        0x00000000UL
#define IP_ADDR_BROADCAST  0xFFFFFFFFUL

/* How many ports can be listened on at once. Two is already enough for DHCP
*  plus one more; eight leaves room without costing anything worth counting. */
#define UDP_MAX_BINDINGS  8

typedef struct
{
    uint8_t  dst[ETH_ALEN];
    uint8_t  src[ETH_ALEN];
    uint16_t type;
} __attribute__((packed)) eth_header;

typedef struct
{
    uint8_t  version_ihl;     /* 4 bits each: version, header length in words */
    uint8_t  tos;
    uint16_t total_length;
    uint16_t id;
    uint16_t flags_fragment;
    uint8_t  ttl;
    uint8_t  protocol;
    uint16_t checksum;
    uint32_t src;
    uint32_t dst;
} __attribute__((packed)) ip_header;

typedef struct
{
    uint8_t  type;
    uint8_t  code;
    uint16_t checksum;
    uint16_t id;
    uint16_t sequence;
} __attribute__((packed)) icmp_header;

typedef struct
{
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;          /* header AND payload, unlike IP's total_length */
    uint16_t checksum;        /* 0 means "not computed" -- see below          */
} __attribute__((packed)) udp_header;

/* Byte order helpers. Named as everywhere else so the code reads familiar. */
extern uint16_t htons(uint16_t v);
extern uint16_t ntohs(uint16_t v);
extern uint32_t htonl(uint32_t v);
extern uint32_t ntohl(uint32_t v);

/* The one's complement checksum IP and ICMP both use. Fold carries, and
*  mind that an odd-length buffer pads with a zero byte -- not with the
*  next byte in memory. */
extern uint16_t net_checksum(const void *data, uint32_t len);

/* The checksum UDP and TCP use. Same one's complement sum, but it covers a
*  PSEUDO HEADER that never appears on the wire -- source address, destination
*  address, a zero byte, the protocol and the payload length -- before the real
*  header and data. Summing only the visible bytes produces a packet that looks
*  correct in a hex dump and is discarded by every peer, which is a slow way to
*  find out. The addresses are passed in host order and converted here.
*
*  UDP has one further quirk this returns ready for: a checksum field of zero
*  means "sender did not compute one", so a computed result of zero has to go
*  on the wire as 0xFFFF -- the two are the same value in one's complement. */
extern uint16_t net_checksum_pseudo(uint32_t src, uint32_t dst,
                                    uint8_t protocol,
                                    const void *data, uint32_t len);

/* Brings the stack up on whatever card the driver found. Safe to call with
*  no card present; net_up() then stays false. */
extern void net_init(void);
extern int net_up(void);

/* Our addresses. Set by hand from the shell, or by the DHCP client. */
extern void net_configure(uint32_t ip, uint32_t netmask, uint32_t gateway);
extern uint32_t net_ip(void);
extern uint32_t net_netmask(void);
extern uint32_t net_gateway(void);
extern const uint8_t *net_mac(void);

/* Called by the driver for every frame that arrives, from INTERRUPT context.
*
*  It no longer does the protocol work. It checks that the frame is addressed
*  to us, copies it into the receive queue, and returns -- everything else
*  happens later, in a task, with interrupts on. The frame it is given belongs
*  to the driver's ring and is reused the moment this returns, which is
*  precisely why it has to be copied rather than remembered.
*
*  The reason for the split is written up at net_queue_drain(). */
extern void net_receive(const uint8_t *frame, uint32_t len);

/* Processes the frames the queue holds: ARP, IP, ICMP, UDP, TCP, all the work
*  net_receive() used to do inline. Runs in TASK context, with interrupts on,
*  and returns how many frames it handled.
*
*  Why this exists. Every protocol added since the first ping ran inside the
*  card's interrupt handler, and that held only because each path was short.
*  It stopped being true: a DHCP option walk, a DNS name with compression
*  pointers and a TCP state machine are not "short and finite" in the sense
*  that argument needed, and a bug in any of them is a hung MACHINE rather than
*  a hung process, because the handler runs with the whole system waiting.
*
*  The TCP work made the cost concrete. Acknowledgements were being discarded
*  because the card's interrupt ran INSIDE ip_send(), between the send and the
*  bookkeeping that follows it. That is a class of bug the queue removes: the
*  receive path can no longer preempt a send half way through.
*
*  What the queue does NOT remove is concurrency. The draining task can still
*  be preempted by the timer while a shell task is inside ip_send(), so every
*  guard that exists for that reason -- ip_tx_busy, the ordering discipline in
*  tcp.c -- is still needed and still correct. The change is which kind of
*  preemption has to be reasoned about, not whether any does. */
extern int net_queue_drain(void);

/* THE NETWORK LOCK. One for the whole stack, held by a task for as long as
*  it is inside any of it.
*
*  The stack was written for one caller at a time and grew several: the drain
*  task, the shell, and every program in a network system call, each of which
*  the timer can stop anywhere. tcp.c builds its segments in one static
*  buffer and moves snd_nxt in read-modify-write steps, dns.c tests and
*  clears its mailbox in two, and the connection table is searched and
*  claimed in two. Two tasks in any of those at once was always possible and
*  is routine once the drain task runs the timers. So every public entry of
*  ip.c, udp.c, tcp.c, dns.c and dhcp.c, and the drain, takes this.
*
*  RECURSIVE, by pid. The drain parses a segment, tcp.c answers it, ip.c
*  sends the answer -- three layers each with public entries, called from
*  each other. A lock that refused its own holder would deadlock on the first
*  ACK; tracking which internal call may reach which public one is exactly
*  the bookkeeping a depth counter makes unnecessary.
*
*  SLEEPING, not spinning: a waiter blocks until the holder lets go, and the
*  holder is never made to wait for the processor by somebody spinning on it.
*
*  NEVER HELD ACROSS A WAIT. Nothing in the stack sleeps, and every waiting
*  loop above it (the system calls, the shell) waits outside. That is the
*  rule that makes the lock deadlock free: a holder only ever waits for the
*  processor, never for another task.
*
*  A holder that is aborted -- the shell's "taskmgr -k" on a task in the
*  middle of a send -- never lets go, so a waiter that finds the owner ended
*  takes the lock over. The stack may then hold a half-made change; that is
*  the cost, and the alternative is a network that is gone until reboot. The
*  two transmit guards, ip_tx_busy and udp_tx_busy, are only ever set under
*  this lock, and the takeover clears them: a dead sender's guard left set
*  would refuse every send that followed. The drain's own flag is set
*  before the lock and is taken over the same way, in net_queue_drain().
*
*  A SUSPENDED holder is not ended, and keeps the lock until it is resumed --
*  "taskmgr -s" on a task inside the stack stops the network with it.
*
*  No task running (the boot path) takes nothing: there is nobody to exclude.
*  Never from interrupt context. */
extern void net_lock(void);
extern void net_unlock(void);

/* The channel everything waiting for the network blocks on, for task_wait().
*
*  Deliberately ONE channel for the whole stack rather than one per connection
*  or per protocol. A wake here means no more than "something arrived, look
*  again", which is exactly what the waiting idiom in system.h already
*  requires: the condition is re-tested after every wake, so a waiter that was
*  not the intended recipient simply blocks again. Finer channels would buy
*  fewer spurious wakes at the cost of every layer having to know which waiter
*  cares about which packet -- and getting that wrong is a task that waits
*  forever, whereas getting this wrong costs a loop.
*
*  net_queue_drain() wakes it after it has processed a batch, in TASK context.
*  Waking from the card's interrupt instead would be finer grained and wrong:
*  the frame has been queued at that point but not yet parsed, so a waiter
*  woken then would re-test a condition that nothing has updated. */
extern const void *net_wait_channel(void);

/* What the queue is doing, for the shell to show. "used" and "peak" are in
*  bytes; the peak is the number worth watching, because a queue that never
*  fills is the only evidence that the drain keeps up with the wire. */
extern uint32_t net_queue_capacity(void);
extern uint32_t net_queue_used(void);
extern uint32_t net_queue_peak(void);
extern int net_queue_frames(void);

/* Frames the interrupt had to throw away because the queue was full. Distinct
*  from net_rx_dropped(), which counts frames the protocol layers rejected --
*  a frame that was not for us, or that failed a check. This one means the
*  machine could not keep up, which is a different problem with a different
*  answer. */
extern uint32_t net_rx_overrun(void);

/* Sends one frame, filling in the ethernet header. Returns 0 on success. */
extern int net_send(const uint8_t dst_mac[ETH_ALEN], uint16_t type,
                    const void *payload, uint32_t len);

/* ARP. arp_lookup() returns a cached MAC or 0 and sends a request when it
*  misses -- resolution is not instant, so a caller has to retry. */
extern const uint8_t *arp_lookup(uint32_t ip);
extern void arp_request(uint32_t ip);
extern int arp_cache_entries(void);
extern int arp_cache_get(int index, uint32_t *ip, uint8_t mac[ETH_ALEN]);

/* Sends an IP packet, resolving the next hop through ARP -- the gateway
*  when the destination is outside our subnet. Returns 0 on success, and a
*  negative value when the address is not resolved yet. */
extern int ip_send(uint32_t dst, uint8_t protocol, const void *payload, uint32_t len);

/* The same, with the source address spelled out instead of taken from
*  net_ip(). Exists for exactly one situation and should not be used for
*  others: a DHCP client has no address yet and has to send from IP_ADDR_ANY,
*  which is the one case where the source is legitimately not ours. */
extern int ip_send_from(uint32_t src, uint32_t dst, uint8_t protocol,
                        const void *payload, uint32_t len);

/* ICMP echo. The reply arrives asynchronously, so the caller polls
*  icmp_last_reply() for the id and sequence number it sent. */
extern int icmp_send_echo(uint32_t dst, uint16_t id, uint16_t sequence);
extern int icmp_last_reply(uint32_t *from, uint16_t *id, uint16_t *sequence);

/* UDP.
*
*  A handler is called for every datagram that arrives on the port it was
*  bound to. That used to be interrupt context; since the receive queue it is
*  the drain TASK, with interrupts on -- so a handler that takes a moment no
*  longer stops the machine, only the drain. It must still be short and must
*  still not print: a busy segment would bury the console, and frames pile up
*  in the queue behind it either way.
*
*  The buffer it is given belongs to the drain and is reused the moment the
*  handler returns; anything worth keeping has to be copied out.
*
*  There are no sockets. A bound port and a callback is the smallest thing
*  that lets two protocols share UDP, and it is what a DHCP client needs. */
typedef void (*udp_handler)(uint32_t src_ip, uint16_t src_port,
                            const uint8_t *data, uint32_t len);

extern int udp_bind(uint16_t port, udp_handler fn);
extern int udp_unbind(uint16_t port);

extern int udp_send(uint32_t dst, uint16_t src_port, uint16_t dst_port,
                    const void *payload, uint32_t len);

/* With the source address spelled out, for a sender that has none yet. */
extern int udp_send_from(uint32_t src, uint32_t dst,
                         uint16_t src_port, uint16_t dst_port,
                         const void *payload, uint32_t len);

/* For net_lock() alone, when it takes the lock over from a task that ended
*  inside the stack: the transmit buffer a dead sender held is free. */
extern void ip_tx_reset(void);
extern void udp_tx_reset(void);

/* Called by the IP layer for protocol 17. Both addresses are needed because
*  the checksum covers them. */
extern void udp_receive(uint32_t src_ip, uint32_t dst_ip,
                        const uint8_t *packet, uint32_t len);

/* Counters, for the shell to show what actually moved. */
extern uint32_t net_rx_packets(void);
extern uint32_t net_tx_packets(void);
extern uint32_t net_rx_dropped(void);
extern uint32_t udp_rx_packets(void);
extern uint32_t udp_tx_packets(void);
extern uint32_t udp_rx_dropped(void);

#endif
