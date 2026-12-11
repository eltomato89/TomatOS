/* TomatOS - the network calls
*  Desc: BSD sockets as descriptors, and the name lookup behind
*        getaddrinfo().
*
*  Everything a program can do with the network is in this file. Until v0.8
*  that included a second, older interface: the handles of SYS_RESOLVE ..
*  SYS_CLOSE, SYS_NETOPT and SYS_NETSTATE, small numbers indexing a table
*  of this file's own. Every program moved to sockets, and those calls were
*  retired -- their numbers answer SYS_ENOSYS and are never given out again.
*  What the two had in common stays at the top, shared by the calls below:
*  the wait (sysnet_pump()), the check that the network is there at all
*  (sysnet_down()) and the lookup (sysnet_resolve()).
*
*  Nothing here needs a clean-up of its own when a task ends. A socket is a
*  descriptor, proc.c releases a program's descriptors when it ends however
*  it ends, and sock_release() decides how the connection behind one goes.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <net.h>
#include <tcp.h>
#include <dns.h>
#include <dhcp.h>
#include <netdev.h>
#include <uaccess.h>
#include <proc.h>
#include <sysimpl.h>

/* Longest host name resolve4() takes, terminator included.
*
*  DNS_NAME_MAX is the protocol's own limit on a whole name, so anything
*  longer is not a name the resolver could encode -- dns_lookup() would refuse
*  it after this file had already copied it. Bounding the copy at the same
*  number means a name that is too long is turned down here, for the reason
*  user_string_len() gives: at that point the argument is not a host name, and
*  guessing where it ends is not the kernel's job.
*
*  256 bytes land on a 4 KiB kernel stack, which is why it is worth saying
*  that they fit: the deepest this call goes below itself is dns_lookup(),
*  which works out of static buffers of its own and does not recurse. */
#define SOCK_HOST_MAX (DNS_NAME_MAX + 1)

/* How long a network call waits before it gives up, in milliseconds, and how
*  long it sleeps between two looks.
*
*  A task waiting on a machine that answers nothing must end in ETIMEDOUT
*  rather than never returning at all, wherever POSIX does not let it wait as
*  long as it likes -- send() and recv() may, see WAITING at the head of the
*  sockets. The bounds are backstops wherever the layer below has a schedule
*  of its own -- the useful failure is the one the resolver or the TCP
*  retransmission timer reports, because it knows why -- so each is set above
*  that schedule rather than in competition with it.
*
*  SYS_NET_POLL is the LONGEST one wait may last, not the interval between two
*  looks -- a frame that arrives sooner wakes the wait and the look happens at
*  once. It is still the shell's 50 ms from main.c, and it is still a real
*  number rather than a formality: it is what drives dns_poll() and tcp_poll(),
*  and those two retransmit for connections nobody is waiting on. Nothing wakes
*  a retransmission timer, so this bound is the timer's tick and may not grow
*  into one. See sysnet_pump() for the whole of that argument.
*
*  SYS_NET_RESOLVE_MS covers our own lookup. dns.c sends at most
*  DNS_MAX_ATTEMPTS = 3 queries with a timeout that starts at 1000 ms and
*  doubles, so it concludes on its own after 1 + 2 + 4 = 7 seconds; ten leaves
*  that schedule room to finish and report DNS_STATE_FAILED, which is the answer
*  worth having.
*
*  SYS_NET_RESOLVE_BUSY covers the wait for the resolver to be free at all,
*  which is a separate thing to wait for because dns.c serves one lookup at a
*  time for the whole machine -- see dns_lookup(). Eight seconds tolerates
*  exactly one other lookup running its schedule out in front of us. The two
*  phases add up to eighteen seconds in the worst case, and that case needs a
*  second task resolving at the same moment; a lookup that has the resolver to
*  itself is bounded by the ten.
*
*  SYS_NET_CONNECT_MS covers the handshake. A SYN that is dropped rather than
*  refused is retransmitted on the classic 1/2/4 second schedule, so ten seconds
*  is three attempts plus room for the ARP exchange that has to resolve the
*  gateway before the very first segment of the first connection after boot can
*  leave. Short enough that a wrong address reads as a failure rather than as a
*  hung shell, which a minute would not.
*
*  A socket in non-blocking mode does not wait for its handshake at all: its
*  connect() comes back at once, and how long it is prepared to keep asking
*  is the program's own business. */
#define SYS_NET_POLL             50
#define SYS_NET_RESOLVE_MS    10000
#define SYS_NET_RESOLVE_BUSY   8000
#define SYS_NET_CONNECT_MS    10000

/* ------------------------------------------------------------------ */
/* What every call shares: waiting, the network, names                */
/* ------------------------------------------------------------------ */

/* Milliseconds elapsed since a timer_get_ticks() snapshot.
*
*  Unsigned subtraction, like timer_wait()'s own loop, and for the same reason:
*  timer_get_ticks() counts milliseconds in an int and eventually wraps, but
*  the difference between two snapshots stays right across the wrap. A plain
*  "now > start + limit" would be false forever on the wrong side of it, which
*  is a timeout that never fires -- precisely the failure these bounds exist to
*  prevent. */
static uint32_t sysnet_ms_since(uint32_t start)
{
	return (uint32_t)timer_get_ticks() - start;
}

/* Interrupts off, and back to what the caller had.
*
*  Every task_wait() in this file is wrapped in these two, because the idiom
*  system.h spells out only closes the lost wakeup race if the condition is
*  tested with interrupts already off. net.c and kb.c have a pair of these
*  each and both are static to their file; there is no global one, so this
*  file carries its own rather than inventing a cross-file interface for six
*  lines of inline assembly.
*
*  pushfl before cli, so a caller that already held interrupts off gets them
*  back off and one that did not gets them back on. */
static unsigned long sysnet_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void sysnet_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* One turn of every waiting loop below: drive the state machines, then block
*  until a frame has been processed or the poll interval is up.
*
*  Both polls are called from every wait, not just from the wait that cares
*  about them. Neither does anything when it has nothing to do -- dns_poll()
*  returns at once unless a query is in flight, tcp_poll() walks sixteen slots --
*  and calling both means a task blocked in recv() keeps another task's
*  handshake and retransmission timers running rather than freezing them for
*  as long as it waits. The drain task runs them too (net.c, NET_TIMER_MS),
*  and nothing else does: the receive path only reacts to segments that do
*  arrive, and the interesting failure is the one where none does.
*
*  WAKING AND POLLING ARE NOT THE SAME WAIT, and reconciling them is the whole
*  design of this function. A wake says "a frame was processed, look again"; it
*  says nothing about the timers above, and nothing ever will -- a
*  retransmission is due precisely when NOTHING arrived. So the wait is bounded
*  by SYS_NET_POLL and the bound is not a formality: it is the interval at
*  which the two polls run, unchanged from the sleep it replaces. A wait with
*  no timeout would stop retransmitting on a silent link, which is the one case
*  the timers exist for.
*
*  What the wake buys is the other side of the same interval. Before, a reply
*  that landed one millisecond after a look was not noticed for another
*  forty-nine; now it wakes the task and is noticed at once. The bound is
*  therefore an upper limit that only quiet links reach, and the polls run at
*  least as often as they used to -- never less, which is what would break a
*  timer -- and more often when the network is busy, which costs two cheap
*  calls per frame.
*
*  THE DRAIN COMES FIRST, and when it did something this returns without
*  blocking at all. The caller's loop tested its condition BEFORE calling here,
*  so a frame this call parses has not been looked at by anybody yet -- and
*  blocking on the strength of a wake that already happened is exactly the lost
*  wakeup the idiom exists to prevent, arrived at from inside. Handing the
*  caller back to its own test is both the correct answer and the fast one.
*
*  THE WINDOW AFTER THE DRAIN is closed with a counter rather than left open.
*  A frame that arrives once this call has drained is parsed by the drain task,
*  which wakes the channel while this task is still RUNNING -- a wake that
*  reaches nobody, and a wait that then sits out its whole interval although
*  its answer has already been parsed. net_rx_packets() is incremented by the
*  card's interrupt before anything is parsed, so reading it after the drain
*  and comparing it with interrupts off is exactly the "test the condition
*  again, with interrupts off" that system.h asks for, standing in for a
*  condition this function cannot see. It cannot spin: a turn that skips the
*  wait has a frame to show for it and the caller re-tests at once.
*
*  What stays open is the window before this call -- between the caller's own
*  test and the drain below. A frame parsed in there was parsed by somebody,
*  so the caller's next test sees it; the cost is one turn of the loop and not
*  a wait.
*
*  NOT EVERY CALLER CAN BLOCK. task_wait() answers a caller with no current
*  task with "timed out" immediately, which would turn this into a spin rather
*  than a wait, so that case keeps the sleep it always had. It should not be
*  reachable -- everything here runs on behalf of a ring 3 task -- and it costs
*  one comparison to make sure. */
static void sysnet_pump(void)
{
	unsigned long flags;
	uint32_t seen;
	int handled;

	/* Drain the receive queue ourselves rather than waiting for the task that
	*  normally does it.
	*
	*  Since the protocol work moved out of the card's interrupt, a frame is
	*  copied into a queue and handled later -- and "later" is one full trip
	*  round the scheduler, because every task holds its slice even while it
	*  sleeps. Measured, that turned a ping's round trip from 0 ms into 34 ms.
	*  No sleep interval fixes it; the cost is in tasks.c.
	*
	*  But a task that is sitting here is a task waiting for exactly the packet
	*  in that queue, so it may as well take it out itself. net_queue_drain()
	*  is written for task context and refuses re-entry, so two tasks calling
	*  it is not a problem -- the second gets 0 and carries on. The dedicated
	*  drain task stays: it is what handles everything nobody is waiting for,
	*  an ARP request to answer or a peer's retransmission arriving while this
	*  machine has nothing open. */
	handled = net_queue_drain();

	/* Read after the drain and before anything else: see the window above. */
	seen = net_rx_packets();

	dns_poll();
	tcp_poll();

	/* Something was parsed that the caller has not seen. Its condition may be
	*  true already, so the only right thing to do is let it look. */
	if(handled > 0) return;

	if(taskmgr_get_currpid() < 0)
	{
		sleep(SYS_NET_POLL);
		return;
	}

	flags = sysnet_irq_save();

	if(net_rx_packets() == seen)
		task_wait(net_wait_channel(), SYS_NET_POLL);

	sysnet_irq_restore(flags);
}

/* Why a network call cannot even be attempted -- -TOS_ENETDOWN -- or 0 if
*  it can.
*
*  Three separate things have to be true before any of this works and none of
*  them is a program's fault: a card was found, an address was configured, and
*  -- for a name -- a resolver was learned. They collapse to one error code
*  because to a program they are one, but they are asked in order so that the
*  earliest missing piece is the one that decides, and they are asked BEFORE
*  anything is attempted so that "there is no network" comes back immediately
*  instead of after a ten second timeout.
*
*  That immediacy is the point of the whole function. ENETDOWN and ETIMEDOUT
*  are the two answers a program most needs to tell apart: the first means
*  asking again later is pointless until something is configured, the second
*  means this particular host did not answer and another one might. A machine
*  with no card that timed out would look exactly like a network with a dead
*  server. */
static int sysnet_down(int need_dns)
{
	if(!net_up()) return -TOS_ENETDOWN;
	if(net_ip() == IP_ADDR_ANY) return -TOS_ENETDOWN;
	if(need_dns && dhcp_dns() == IP_ADDR_ANY) return -TOS_ENETDOWN;

	return 0;
}

/* The lookup behind resolve4(): name to *result, host order. 0, or -TOS_E*.
*
*  The cache is asked first even though dns_lookup() would consult it too.
*  That is not a duplicated optimisation -- it is what keeps a cached name
*  from having to queue behind another task's lookup for the resolver dns.c
*  only has one of. A hit answers without blocking at all, which is the
*  common case for the second and third connection a program makes.
*
*  The two waits are separate and bounded separately: getting the resolver,
*  and then getting an answer out of it. See the SYS_NET_RESOLVE_* comments
*  for the numbers. Every way out of the loop leaves the resolver free -- an
*  answer or a failure gives it back in dns.c, running out of time abandons
*  it here -- so a program that is done asking never holds it.
*
*  DNS_STATE_FAILED is answered with ENOENT rather than ETIMEDOUT, and the
*  distinction is worth keeping even though dns.c cannot make it fully.
*  ETIMEDOUT is reserved for OUR bound running out, so a caller can tell "the
*  resolver reached a conclusion and it was no" from "nobody concluded
*  anything in the time allowed". What dns.c collapses into that one state is
*  a name that does not exist and a server that never answered; separating
*  those needs an error code dns.h does not have, and only dns_last_error()
*  has the words. */
static int sysnet_resolve(const char *name, uint32_t *result)
{
	uint32_t ip;
	uint32_t start;
	uint32_t asked;
	int down;
	int state;
	int ours;

	if(name[0] == '\0') return -TOS_EINVAL;

	down = sysnet_down(1);
	if(down != 0) return down;

	ip = dns_lookup_cached(name);
	if(ip != IP_ADDR_ANY)
	{
		/* Gives the resolver back if it was ours for this very name -- a
		*  lookup whose answer the drain task cached before anybody came
		*  back for it. A comparison when it was not. */
		dns_lookup_collected(name);
		*result = ip;
		return 0;
	}

	/* Two waits, bounded separately: for the resolver to be free at all
	*  (DNS_BUSY, another task's lookup), and then for our own answer. dns.c
	*  decides which one we are in, so the second clock only starts once a
	*  step has come back as ours. */
	ip    = IP_ADDR_ANY;
	ours  = 0;
	asked = 0;
	start = (uint32_t)timer_get_ticks();

	for(;;)
	{
		state = dns_lookup(name, &ip, 0);

		if(state == DNS_STATE_DONE) break;
		if(state == DNS_STATE_FAILED) return -TOS_ENOENT;

		if(state == -1)
		{
			/* Not contention: dns.c refused this name or has nowhere to ask.
			*  The configuration is re-tested because it can have changed
			*  while we waited -- a lease can expire. */
			down = sysnet_down(1);
			if(down != 0) return down;

			return -TOS_EINVAL;
		}

		if(state == DNS_BUSY)
		{
			if(sysnet_ms_since(start) >= SYS_NET_RESOLVE_BUSY)
				return -TOS_ETIMEDOUT;
		}
		else
		{
			if(!ours)
			{
				ours  = 1;
				asked = (uint32_t)timer_get_ticks();
			}

			if(sysnet_ms_since(asked) >= SYS_NET_RESOLVE_MS)
			{
				/* Given up rather than left in flight: a lookup nobody waits
				*  for would hold the resolver against the next caller for
				*  the rest of its own schedule. */
				dns_lookup_abandon();
				return -TOS_ETIMEDOUT;
			}
		}

		sysnet_pump();
	}

	if(ip == IP_ADDR_ANY) return -TOS_ENOENT;

	*result = ip;
	return 0;
}

/* ------------------------------------------------------------------ */
/* BSD sockets                                                         */
/* ------------------------------------------------------------------ */

/* A socket is a descriptor of kind KF_SOCKET whose object is a ksock: one
*  TCP connection of tcp.c, seen the way the BSD calls see it.
*
*  STATES. A socket starts NEW, and connect() moves it to CONNECTING when the
*  SYN is out -- or listen() moves it to LISTENING, see LISTENING below. From there it becomes OPEN when the handshake completes or
*  FAILED when it does not -- refused, or nothing answered -- and an OPEN
*  socket becomes FAILED once recv() or send() has reported that its
*  connection was reset; until then what arrived before the reset can still
*  be read. Nothing tells a socket that its connection changed: tcp.c works
*  from the card and from timers, and the socket looks (sock_update())
*  whenever somebody asks it anything. A socket that failed can be
*  connected again, as on Linux.
*
*  ERRORS THAT HAPPEN WHILE NOBODY ASKS -- a non-blocking connect() refused
*  while the program was in poll(), a reset while it waited for data -- are
*  kept in error, which is SO_ERROR and what POLLERR stands for. Whichever
*  call reports one first clears it -- getsockopt(SO_ERROR), recv(),
*  send(), or for a connect() that failed, connect() again. Each error is
*  told once, as on Linux, and after it the stream has simply ended.
*
*  THE TCP HANDLE is tcp.c's own number, and its slot is the socket's until
*  the socket gives it back -- sock_fail() or the last close. tcp.c never
*  frees a held slot nor hands it to another connection (see tcp_connect()
*  in tcp.h), so a connection that has ended still answers for itself: the
*  data that arrived before the end, then the end, an orderly one or a
*  reset. A half-closed socket waits for its peer as long as it likes, as
*  an open one does. The handle carries a generation all the same, so one
*  that outlived its slot would stop resolving rather than name somebody
*  else's connection; every "the connection is gone" answer below that is
*  not a reset comes from tcp.c saying TCP_ENOCONN.
*
*  WAITING. Every blocking call waits in sysnet_pump(), which also drives
*  the TCP timers. connect() keeps its ten second bound, resolve4() its
*  two (SYS_NET_RESOLVE_*). send() and recv() have none: a peer that stops
*  acknowledging is given up on by tcp.c, which resets the connection, and a
*  peer that simply sends nothing is something POSIX lets a program wait for
*  as long as it likes -- poll() is how it waits for less. The shell's Ctrl+C
*  still ends a program that waits too long.
*
*  LOCKING. A socket can be shared -- a descriptor handed to a child, or
*  dup()ed -- so two tasks may use one ksock. Every field is read and
*  written under the network lock, which also covers the TCP handle's
*  state, and the lock is never held across a wait.
*
*  CLOSING is graceful: the last close of the descriptor hands the
*  connection to tcp_disown(), which finishes it with a FIN -- or with a
*  reset if the program left data unread, as on other systems. A program
*  that exits without closing gets the same, which is what POSIX does and
*  what lets a program write its answer and exit. Only a program that was
*  aborted -- a fault, kill(), Ctrl+C -- has its connections reset, because
*  a FIN would tell the peer that the transfer went well. proc.c says which
*  it was in kfile.aborted, from how the program ended. Which task runs the
*  release is no sign of it (rule 3 in proc.h): usually the reaper, a kernel
*  task, releases an aborted program's descriptors, but a spawn that reuses
*  the slot first releases them in the spawning program.
*
*  BINDING (v0.10) records a port and an address on a NEW socket and claims
*  the port against every other bind() -- sockets bound and not yet
*  listening are on sock_bound, which is the only place they exist, since
*  tcp.c only hears of a port when listen() gives it one. A bound socket is
*  for listen(): connect() from a chosen port would need tcp.c to take its
*  source port from the caller, which no program here asks for, so it is
*  EOPNOTSUPP rather than a port silently ignored. Binding port 0 claims
*  nothing and leaves the choice to listen(), as on Linux.
*
*  SO_REUSEADDR is what decides whether the port's old connections count.
*  Without it a port is in use while any connection of ours on it has not
*  ended -- one a previous server accepted and is still closing in FIN_WAIT
*  or TIME_WAIT included -- so a server restarted at once is told
*  EADDRINUSE. With it only another bound or listening socket counts, which
*  is what every server sets it for. tcp_port_in_use() is the test.
*
*  LISTENING. listen() turns a socket into a listener: tcp.c's handle is a
*  listener's then, which owns the port and a backlog of reserved slots
*  (tcp_listen() says what that costs and why it is paid up front), and the
*  socket can only accept(). accept() makes a new socket, OPEN from the
*  start, for the oldest connection whose handshake has completed; it waits
*  for one without a bound, as POSIX lets it, unless the listener is
*  non-blocking (EAGAIN). poll() says POLLIN while one is waiting. Closing
*  the listener resets every connection it has not handed over; the ones it
*  has are sockets of their own and live on. */

#define SOCK_NEW         0
#define SOCK_CONNECTING  1
#define SOCK_OPEN        2
#define SOCK_FAILED      3
#define SOCK_LISTENING   4

/* The two numbers for one limit (tcp.h says why there are two): a program
*  reads TOS_LISTEN_MAX and tcp.c clips to TCP_LISTEN_MAX, so a difference
*  would be a backlog the program was promised and does not get. */
typedef char sock_listen_max_agrees
             [(TOS_LISTEN_MAX == TCP_LISTEN_MAX) ? 1 : -1];

#define SOCK_SHUT_RD     0x01
#define SOCK_SHUT_WR     0x02

/* Most bytes one recv() hands over: the whole receive buffer, copied straight
*  into the program's own, so no reason to ask the program to come back for
*  each page of it. Sends are capped at TOS_IO_MAX by the call itself. */
#define SOCK_RECV_MAX    TCP_RCV_BUF

typedef struct ksock_s
{
	int      state;        /* SOCK_*                                       */
	int      khandle;      /* tcp.c's handle, -1 for none                  */
	uint32_t peer;         /* host order                                   */
	uint16_t peer_port;
	uint16_t local_port;
	int      error;        /* SO_ERROR: a positive TOS_E* number, or 0     */
	int      shut;         /* SOCK_SHUT_* bits                             */
	int      reset_seen;   /* OPEN: the reset is in error, or was told     */

	/* Options a program may set and read back. Only SO_REUSEADDR changes
	*  anything (BINDING above): tcp.c has no keepalive and never delays a
	*  segment to coalesce it. */
	int      keepalive;
	int      nodelay;
	int      reuseaddr;

	/* bind() and listen(). local_port above is the bound port once bound
	*  is set; bound_ip is the address, host order, IP_ADDR_ANY for any. */
	int      bound;
	uint32_t bound_ip;
	struct ksock_s *next_bound;   /* sock_bound, while bound              */
} ksock;

static const kfile_ops sock_ops;

/* Every bound socket, listening or not, under the network lock. A handful
*  at most -- one per server -- so a list walked in full is the whole
*  structure. */
static ksock *sock_bound = 0;

/* Takes s off sock_bound, if it is there. Under the network lock. */
static void sock_unbind(ksock *s)
{
	ksock **pp;

	if(!s->bound) return;

	for(pp = &sock_bound; *pp != 0; pp = &(*pp)->next_bound)
	{
		if(*pp == s)
		{
			*pp = s->next_bound;
			break;
		}
	}
	s->next_bound = 0;
	s->bound      = 0;
}

/* The port tcp.c picked for khandle's end, or 0 if it will not say. */
static uint16_t sock_local_port(int khandle)
{
	uint16_t local_port;
	int found;
	int i;

	for(i = 0; i < TCP_MAX_CONNS; i++)
	{
		found      = -1;
		local_port = 0;

		if(tcp_conn_get(i, &found, 0, 0, &local_port, 0, 0, 0) != 0) continue;
		if(found == khandle) return local_port;
	}
	return 0;
}

/* The connection is over, with err for SO_ERROR (0 for none). tcp.c's slot
*  is given back now -- tcp_abort() on a handle that no longer resolves does
*  nothing. Under the network lock. */
static void sock_fail(ksock *s, int err)
{
	if(s->khandle >= 0) tcp_abort(s->khandle);

	s->khandle = -1;
	s->state   = SOCK_FAILED;
	s->error   = err;
}

/* Brings a socket up to date with its connection. Under the network lock.
*
*  A connecting socket becomes OPEN or FAILED. An open one whose connection
*  was reset gets ECONNRESET in error at the first look that sees it --
*  whatever call that is, so that SO_ERROR, POLLERR and the next recv() or
*  send() all say the same thing -- and only once: a program that has read
*  SO_ERROR has been told, and the next look must not tell it again. The
*  socket stays OPEN, so what arrived before the reset can still be read;
*  recv() or send() makes it FAILED when they reach the end. A handle that
*  no longer resolves counts as a reset: tcp.c does not free a slot a
*  socket holds, so that is a connection taken away, not one that ended. */
static void sock_update(ksock *s)
{
	uint16_t port;
	int reset;
	int st;

	if(s->state == SOCK_OPEN)
	{
		if(s->reset_seen) return;

		reset = 0;
		st = tcp_conn_info(s->khandle, 0, 0, &reset);
		if(st < 0 || (st == TCP_CLOSED && reset))
		{
			s->reset_seen = 1;
			s->error      = TOS_ECONNRESET;
		}
		return;
	}

	if(s->state != SOCK_CONNECTING) return;

	reset = 0;
	st = tcp_conn_info(s->khandle, 0, 0, &reset);

	if(st == TCP_SYN_SENT) return;

	/* The handle stopped resolving: tcp.c gave up on the handshake and
	*  freed the slot. CLOSED with a reset is a refusal -- the port is
	*  closed -- and CLOSED without one is tcp.c giving up as well. */
	if(st < 0)
	{
		sock_fail(s, TOS_ETIMEDOUT);
		return;
	}
	if(st == TCP_CLOSED)
	{
		sock_fail(s, reset ? TOS_ECONNREFUSED : TOS_ETIMEDOUT);
		return;
	}

	s->state = SOCK_OPEN;
	port = sock_local_port(s->khandle);
	if(port != 0) s->local_port = port;
}

/* Takes the pending error, for a call that reports it. Under the lock. */
static int sock_take_error(ksock *s)
{
	int e;

	e = s->error;
	s->error = 0;
	return e;
}

/* The socket behind descriptor fd of the caller, or 0 with *err set:
*  EBADF for no descriptor, ENOTSOCK for one of another kind. */
static ksock *sock_of(int fd, kfile **fp, int *err)
{
	proc *p;
	kfile *f;

	p = proc_self();
	f = (p != 0) ? proc_file(p, fd) : 0;
	if(f == 0)
	{
		*err = -TOS_EBADF;
		return 0;
	}
	if(f->kind != KF_SOCKET || f->ops != &sock_ops)
	{
		*err = -TOS_ENOTSOCK;
		return 0;
	}

	if(fp != 0) *fp = f;
	return (ksock *)f->obj;
}

/* ------------------------------------------------------------------ */
/* Moving bytes                                                        */
/* ------------------------------------------------------------------ */

/* recv() and read(): bytes, 0 at the end of the stream, or -TOS_E*. The
*  buffer has been checked writable. */
static int sock_recv_k(kfile *f, uint32_t ubuf, uint32_t len, int nonblock)
{
	ksock *s;
	int reset;
	int got;
	int e;

	s = (ksock *)f->obj;

	if(len == 0) return 0;
	if(len > SOCK_RECV_MAX) len = SOCK_RECV_MAX;

	for(;;)
	{
		net_lock();
		sock_update(s);

		if(s->shut & SOCK_SHUT_RD)
		{
			net_unlock();
			return 0;
		}

		switch(s->state)
		{
		case SOCK_NEW:
		case SOCK_LISTENING:
			net_unlock();
			return -TOS_ENOTCONN;

		case SOCK_FAILED:
			/* The error once, then the end of the stream. */
			e = sock_take_error(s);
			net_unlock();
			return e != 0 ? -e : 0;

		case SOCK_OPEN:
			got = tcp_recv(s->khandle, (void *)ubuf, len);
			if(got > 0)
			{
				net_unlock();
				return got;
			}

			/* tcp_recv() says TCP_ECLOSED for the end of the stream and for
			*  a reset alike, and only after everything that arrived first
			*  has been read. The reset flag tells them apart. A reset is
			*  told once (sock_update()): ECONNRESET if nobody has asked for
			*  it yet, and if SO_ERROR already said so, the end of the
			*  stream. */
			if(got == TCP_ECLOSED)
			{
				reset = 0;
				tcp_conn_info(s->khandle, 0, 0, &reset);
				if(!reset)
				{
					net_unlock();
					return 0;
				}
				e = sock_take_error(s);
				sock_fail(s, 0);
				net_unlock();
				return e != 0 ? -e : 0;
			}

			/* The handle stopped resolving: the connection, and whatever
			*  it still held, is gone. */
			if(got < 0)
			{
				sock_fail(s, 0);
				net_unlock();
				return -TOS_ECONNRESET;
			}
			break;

		default:                /* SOCK_CONNECTING: wait for it */
			break;
		}

		net_unlock();

		if(nonblock) return -TOS_EAGAIN;
		sysnet_pump();
	}
}

/* send() and write(): bytes taken, or -TOS_E*. A blocking send takes all
*  of it before it returns, as on other systems; a non-blocking one takes
*  what fits. The buffer has been checked readable. */
static int sock_send_k(kfile *f, uint32_t ubuf, uint32_t len, int nonblock)
{
	ksock *s;
	uint32_t done;
	int took;
	int st;
	int e;

	s = (ksock *)f->obj;

	if(len == 0) return 0;
	if(len > TOS_IO_MAX) len = TOS_IO_MAX;

	done = 0;

	for(;;)
	{
		net_lock();
		sock_update(s);

		if(s->shut & SOCK_SHUT_WR)
		{
			net_unlock();
			return done > 0 ? (int)done : -TOS_EPIPE;
		}

		switch(s->state)
		{
		case SOCK_NEW:
		case SOCK_LISTENING:
			net_unlock();
			return -TOS_ENOTCONN;

		case SOCK_FAILED:
			e = sock_take_error(s);
			net_unlock();
			if(done > 0) return (int)done;
			return -(e != 0 ? e : TOS_EPIPE);

		case SOCK_OPEN:
			/* CLOSE_WAIT is the peer having finished, which leaves our
			*  direction open; anything past it is a connection that is
			*  over. CLOSED without our own FIN -- SOCK_SHUT_WR is tested
			*  above -- is a reset, which sock_update() has put in error.
			*  It is told here unless SO_ERROR told it already, and then
			*  this is a write to a stream that has ended. Bytes already
			*  taken are answered first; the error stays for the next
			*  call. */
			st = tcp_state(s->khandle);
			if(st < 0 || st == TCP_CLOSED)
			{
				e = sock_take_error(s);
				sock_fail(s, done > 0 ? e : 0);
				net_unlock();
				if(done > 0) return (int)done;
				return -(e != 0 ? e : TOS_EPIPE);
			}
			if(st != TCP_ESTABLISHED && st != TCP_CLOSE_WAIT)
			{
				net_unlock();
				return done > 0 ? (int)done : -TOS_EPIPE;
			}

			took = tcp_send(s->khandle, (const void *)(ubuf + done),
			                len - done);
			if(took < 0)
			{
				sock_fail(s, 0);
				net_unlock();
				return done > 0 ? (int)done : -TOS_ECONNRESET;
			}

			done += (uint32_t)took;
			if(done == len)
			{
				net_unlock();
				return (int)done;
			}
			break;

		default:                /* SOCK_CONNECTING: wait for it */
			break;
		}

		net_unlock();

		if(nonblock) return done > 0 ? (int)done : -TOS_EAGAIN;
		sysnet_pump();
	}
}

/* ------------------------------------------------------------------ */
/* The descriptor's operations                                         */
/* ------------------------------------------------------------------ */

static int sock_read(kfile *f, void *ubuf, uint32_t len)
{
	return sock_recv_k(f, (uint32_t)ubuf, len,
	                   (f->flags & TOS_O_NONBLOCK) != 0);
}

static int sock_write(kfile *f, const void *ubuf, uint32_t len)
{
	return sock_send_k(f, (uint32_t)ubuf, len,
	                   (f->flags & TOS_O_NONBLOCK) != 0);
}

static int sock_stat(kfile *f, tos_stat *st)
{
	(void)f;
	st->mode    = TOS_S_IFSOCK | 0777;
	st->blksize = TCP_SND_BUF;
	return 0;
}

/* FIONREAD: what recv() would hand over now. FIONBIO is proc.c's. */
static int sock_ioctl(kfile *f, uint32_t request, uint32_t arg)
{
	ksock *s;
	uint32_t readable;
	int32_t n;

	if(request != TOS_FIONREAD) return -TOS_ENOTTY;
	if(!user_range_ok(arg, sizeof(n), 1)) return -TOS_EFAULT;

	s = (ksock *)f->obj;
	readable = 0;

	net_lock();
	sock_update(s);
	if(s->state == SOCK_OPEN)
		tcp_conn_info(s->khandle, &readable, 0, 0);
	net_unlock();

	n = (int32_t)readable;
	copy_to_user(arg, &n, sizeof(n));
	return 0;
}

/* poll(): readable when recv() would not wait -- bytes, the end of the
*  stream, or an error to report -- or, on a listener, when accept() would
*  not; writable when send() would take something; POLLHUP when both
*  directions are over, POLLERR with an error pending. A connecting socket is neither, so a non-blocking connect() is
*  waited for with POLLOUT and its outcome read from SO_ERROR. Woken by the
*  network's channel, which every processed frame wakes; a change that comes
*  from a TCP timer is seen within poll()'s own 50 ms. */
static int sock_poll(kfile *f, int events, const void **chan)
{
	ksock *s;
	uint32_t readable;
	uint32_t writable;
	int peer_done;
	int ours_done;
	int reset;
	int mask;
	int st;

	(void)events;

	s = (ksock *)f->obj;
	*chan = net_wait_channel();

	net_lock();
	sock_update(s);

	switch(s->state)
	{
	case SOCK_NEW:
		mask = TOS_POLLOUT | TOS_POLLHUP;
		break;

	case SOCK_CONNECTING:
		mask = 0;
		break;

	case SOCK_LISTENING:
		/* A connection past its handshake is waiting: accept() would hand
		*  it over at once. A listener tcp.c no longer knows cannot happen
		*  while the socket holds it, and says POLLERR if it ever does. */
		readable = 0;
		st = tcp_conn_info(s->khandle, &readable, 0, 0);
		if(st != TCP_LISTEN)
			mask = TOS_POLLERR | TOS_POLLHUP;
		else
			mask = readable > 0 ? TOS_POLLIN : 0;
		break;

	case SOCK_OPEN:
		readable = 0;
		writable = 0;
		reset    = 0;
		st = tcp_conn_info(s->khandle, &readable, &writable, &reset);

		if(st < 0 || (st == TCP_CLOSED && reset))
		{
			/* Reset. recv() and send() will not wait, and POLLERR stands
			*  for the ECONNRESET sock_update() put in error -- for as long
			*  as it is there, so that SO_ERROR says what POLLERR said. */
			mask = TOS_POLLIN | TOS_POLLOUT | TOS_POLLHUP;
			if(s->error != 0) mask |= TOS_POLLERR;
			break;
		}

		/* The peer has sent its FIN: every state after it but our own
		*  closing ones (FIN_WAIT_1 and _2, where only we have finished). */
		peer_done = (st == TCP_CLOSE_WAIT || st == TCP_LAST_ACK ||
		             st == TCP_CLOSING || st == TCP_TIME_WAIT ||
		             st == TCP_CLOSED);
		ours_done = (st != TCP_ESTABLISHED && st != TCP_CLOSE_WAIT) ||
		            (s->shut & SOCK_SHUT_WR);

		mask = 0;
		if(readable > 0 || peer_done || (s->shut & SOCK_SHUT_RD))
			mask |= TOS_POLLIN;
		if(writable > 0 && !ours_done)
			mask |= TOS_POLLOUT;
		if(peer_done && ours_done)
			mask |= TOS_POLLHUP;
		break;

	default:                    /* SOCK_FAILED */
		mask = TOS_POLLIN | TOS_POLLOUT | TOS_POLLHUP;
		if(s->error != 0) mask |= TOS_POLLERR;
		break;
	}

	net_unlock();
	return mask;
}

/* The last descriptor is gone; see CLOSING at the head of this part. May
*  run in the reaper, in the kernel's address space (rule 3): nothing here
*  touches the program's memory. */
static void sock_release(kfile *f)
{
	ksock *s;

	s = (ksock *)f->obj;
	if(s == 0) return;

	net_lock();
	sock_unbind(s);
	net_unlock();

	/* A listener ends the same way either way: tcp.c resets what it has not
	*  handed over (tcp_listen_close()), since a FIN to a peer nobody ever
	*  accepted would say the opposite of what happened. */
	if(s->khandle >= 0)
	{
		if(f->aborted)
			tcp_abort(s->khandle);
		else
			tcp_disown(s->khandle);
	}

	free(s);
}

static const kfile_ops sock_ops =
{
	sock_read,      /* read     */
	sock_write,     /* write    */
	0,              /* lseek    */
	sock_stat,      /* stat     */
	0,              /* getdents */
	0,              /* truncate */
	0,              /* fsync    */
	sock_ioctl,     /* ioctl    */
	sock_poll,      /* poll     */
	sock_release    /* release  */
};

/* ------------------------------------------------------------------ */
/* The calls                                                           */
/* ------------------------------------------------------------------ */

/* socket(domain, type, protocol) -> fd. AF_INET and SOCK_STREAM, the
*  protocol 0 or IPPROTO_TCP; SOCK_NONBLOCK and SOCK_CLOEXEC or'ed into the
*  type. */
int sys_socket(struct regs *r)
{
	uint32_t type;
	uint32_t flags;
	ksock *s;
	kfile *f;
	proc *p;
	int protocol;
	int fd;

	type     = (uint32_t)r->ecx;
	protocol = (int)r->edx;

	if((int)r->ebx != TOS_AF_INET) return -TOS_EAFNOSUPPORT;

	flags = type & (TOS_SOCK_NONBLOCK | TOS_SOCK_CLOEXEC);
	type &= ~(uint32_t)(TOS_SOCK_NONBLOCK | TOS_SOCK_CLOEXEC);

	if(type != TOS_SOCK_STREAM)
		return type == TOS_SOCK_DGRAM ? -TOS_EPROTONOSUPPORT : -TOS_EINVAL;
	if(protocol != 0 && protocol != TOS_IPPROTO_TCP)
		return -TOS_EPROTONOSUPPORT;

	p = proc_self();
	if(p == 0) return -TOS_ENOMEM;

	s = (ksock *)malloc(sizeof(ksock));
	if(s == 0) return -TOS_ENOMEM;
	memset(s, 0, sizeof(ksock));
	s->state   = SOCK_NEW;
	s->khandle = -1;

	f = kfile_new(KF_SOCKET, &sock_ops, s,
	              TOS_O_RDWR | ((flags & TOS_SOCK_NONBLOCK) ? TOS_O_NONBLOCK : 0));
	if(f == 0)
	{
		free(s);
		return -TOS_ENOMEM;
	}

	fd = proc_fd_install(p, f, 0,
	                     (flags & TOS_SOCK_CLOEXEC) ? PROC_FD_CLOEXEC : 0);
	if(fd < 0) kfile_put(f);        /* sock_release() frees s */

	return fd;
}

/* connect(fd, const tos_sockaddr_in *, len). Blocking: until the handshake
*  is done, refused (ECONNREFUSED) or ten seconds have passed (ETIMEDOUT).
*  Non-blocking: EINPROGRESS once the SYN is out, and the outcome later
*  through poll(POLLOUT) and SO_ERROR -- or through connect() again, which
*  says EALREADY while the handshake runs, EISCONN once it is done, and
*  the error if it failed. */
int sys_sock_connect(struct regs *r)
{
	tos_sockaddr_in sa;
	uint32_t start;
	uint32_t ip;
	uint16_t port;
	kfile *f;
	ksock *s;
	int khandle;
	int down;
	int err;
	int e;

	s = sock_of((int)r->ebx, &f, &err);
	if(s == 0) return err;

	if((uint32_t)r->edx < sizeof(sa)) return -TOS_EINVAL;
	if(copy_from_user(&sa, (uint32_t)r->ecx, sizeof(sa)) != 0)
		return -TOS_EFAULT;
	if(sa.family != TOS_AF_INET) return -TOS_EAFNOSUPPORT;

	ip   = ntohl(sa.addr);
	port = ntohs(sa.port);

	/* Neither is a host: address zero is "no address", and the broadcast
	*  address reaches every station on the wire, where a handshake means
	*  nothing. Port 0 is nobody. Every other address is tried -- one that
	*  never answers is what the timeout is for. */
	if(ip == IP_ADDR_ANY || ip == IP_ADDR_BROADCAST) return -TOS_ENETUNREACH;
	if(port == 0) return -TOS_ECONNREFUSED;

	down = sysnet_down(0);
	if(down != 0) return down;

	net_lock();
	sock_update(s);

	if(s->state == SOCK_CONNECTING)
	{
		net_unlock();
		return -TOS_EALREADY;
	}
	if(s->state == SOCK_OPEN)
	{
		net_unlock();
		return -TOS_EISCONN;
	}
	if(s->state == SOCK_LISTENING)
	{
		net_unlock();
		return -TOS_EINVAL;
	}
	if(s->bound && s->local_port != 0)
	{
		/* See BINDING: a source port of the program's choosing is not
		*  something tcp_connect() can be given. */
		net_unlock();
		return -TOS_EOPNOTSUPP;
	}

	/* A non-blocking connect() that failed while nobody asked. Calling
	*  connect() again is the other way programs ask -- "connect, wait for
	*  POLLOUT, connect again: EISCONN means it worked" -- and the answer
	*  is the failure, told here and cleared like any pending error, as on
	*  Linux. Starting a new handshake instead would answer EINPROGRESS,
	*  and the program would wait for a connection to a port that has
	*  just refused it. Once the error has been told, by this or by
	*  SO_ERROR, the next connect() does start afresh. */
	if(s->state == SOCK_FAILED && s->error != 0)
	{
		e = sock_take_error(s);
		net_unlock();
		return -e;
	}

	khandle = tcp_connect(ip, port);
	if(khandle < 0)
	{
		net_unlock();
		return khandle == TCP_ENOCONN ? -TOS_ENOBUFS : -TOS_ENETDOWN;
	}

	s->state      = SOCK_CONNECTING;
	s->khandle    = khandle;
	s->peer       = ip;
	s->peer_port  = port;
	s->local_port = sock_local_port(khandle);
	s->error      = 0;
	s->shut       = 0;
	s->reset_seen = 0;

	net_unlock();

	if(f->flags & TOS_O_NONBLOCK) return -TOS_EINPROGRESS;

	start = (uint32_t)timer_get_ticks();

	for(;;)
	{
		net_lock();
		sock_update(s);

		if(s->state == SOCK_OPEN)
		{
			net_unlock();
			return 0;
		}
		if(s->state != SOCK_CONNECTING)
		{
			/* Reported here, so not again through SO_ERROR. */
			e = sock_take_error(s);
			net_unlock();
			return -(e != 0 ? e : TOS_ECONNREFUSED);
		}
		if(sysnet_ms_since(start) >= SYS_NET_CONNECT_MS)
		{
			sock_fail(s, 0);
			net_unlock();
			return -TOS_ETIMEDOUT;
		}

		net_unlock();
		sysnet_pump();
	}
}

/* send(fd, buf, len, flags). MSG_DONTWAIT for this call only; MSG_NOSIGNAL
*  is what every send is anyway, since there is no SIGPIPE. */
int sys_sock_send(struct regs *r)
{
	uint32_t buf;
	uint32_t len;
	uint32_t flags;
	kfile *f;
	ksock *s;
	int err;

	buf   = (uint32_t)r->ecx;
	len   = (uint32_t)r->edx;
	flags = (uint32_t)r->esi;

	s = sock_of((int)r->ebx, &f, &err);
	if(s == 0) return err;

	if(flags & ~(uint32_t)(TOS_MSG_DONTWAIT | TOS_MSG_NOSIGNAL))
		return -TOS_EOPNOTSUPP;

	if(len > TOS_IO_MAX) len = TOS_IO_MAX;
	if(!user_range_ok(buf, len, 0)) return -TOS_EFAULT;

	return sock_send_k(f, buf, len, (f->flags & TOS_O_NONBLOCK) ||
	                                (flags & TOS_MSG_DONTWAIT));
}

/* recv(fd, buf, len, flags). MSG_DONTWAIT for this call only. MSG_PEEK is
*  refused: tcp.c can only hand bytes over by taking them. */
int sys_sock_recv(struct regs *r)
{
	uint32_t buf;
	uint32_t len;
	uint32_t flags;
	kfile *f;
	ksock *s;
	int err;

	buf   = (uint32_t)r->ecx;
	len   = (uint32_t)r->edx;
	flags = (uint32_t)r->esi;

	s = sock_of((int)r->ebx, &f, &err);
	if(s == 0) return err;

	if(flags & ~(uint32_t)(TOS_MSG_DONTWAIT | TOS_MSG_NOSIGNAL))
		return -TOS_EOPNOTSUPP;

	if(len > SOCK_RECV_MAX) len = SOCK_RECV_MAX;
	if(!user_range_ok(buf, len, 1)) return -TOS_EFAULT;

	return sock_recv_k(f, buf, len, (f->flags & TOS_O_NONBLOCK) ||
	                                (flags & TOS_MSG_DONTWAIT));
}

/* shutdown(fd, how). SHUT_WR sends our FIN and leaves the other direction
*  open; SHUT_RD only makes recv() answer the end of the stream, since TCP
*  has no way to tell the peer to stop. */
int sys_sock_shutdown(struct regs *r)
{
	ksock *s;
	int how;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	how = (int)r->ecx;
	if(how != TOS_SHUT_RD && how != TOS_SHUT_WR && how != TOS_SHUT_RDWR)
		return -TOS_EINVAL;

	net_lock();
	sock_update(s);

	if(s->state != SOCK_OPEN)
	{
		net_unlock();
		return -TOS_ENOTCONN;
	}

	if(how != TOS_SHUT_WR) s->shut |= SOCK_SHUT_RD;

	if(how != TOS_SHUT_RD && !(s->shut & SOCK_SHUT_WR))
	{
		s->shut |= SOCK_SHUT_WR;
		tcp_close(s->khandle);
	}

	net_unlock();
	return 0;
}

/* The int an option is stored in, or 0 for one this file does not know. */
static int *sock_option(ksock *s, int level, int name)
{
	if(level == TOS_SOL_SOCKET)
	{
		if(name == TOS_SO_KEEPALIVE) return &s->keepalive;
		if(name == TOS_SO_REUSEADDR) return &s->reuseaddr;
	}
	if(level == TOS_IPPROTO_TCP && name == TOS_TCP_NODELAY) return &s->nodelay;
	return 0;
}

/* getsockopt(fd, level, name, void *val, uint32_t *len). Every option is an
*  int. SO_ERROR hands out the pending error and clears it; the buffer sizes
*  are tcp.c's, which no program can change. */
int sys_sock_getopt(struct regs *r)
{
	uint32_t uval;
	uint32_t ulen;
	uint32_t len;
	int32_t value;
	int level;
	int name;
	int *opt;
	ksock *s;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	level = (int)r->ecx;
	name  = (int)r->edx;
	uval  = (uint32_t)r->esi;
	ulen  = (uint32_t)r->edi;

	if(copy_from_user(&len, ulen, sizeof(len)) != 0) return -TOS_EFAULT;
	if(!user_range_ok(ulen, sizeof(len), 1)) return -TOS_EFAULT;
	if(len < sizeof(value)) return -TOS_EINVAL;
	if(!user_range_ok(uval, sizeof(value), 1)) return -TOS_EFAULT;

	net_lock();
	sock_update(s);

	opt = sock_option(s, level, name);
	if(opt != 0)
		value = *opt;
	else if(level == TOS_SOL_SOCKET && name == TOS_SO_ERROR)
		value = sock_take_error(s);
	else if(level == TOS_SOL_SOCKET && name == TOS_SO_SNDBUF)
		value = TCP_SND_BUF;
	else if(level == TOS_SOL_SOCKET && name == TOS_SO_RCVBUF)
		value = TCP_RCV_BUF;
	else
	{
		net_unlock();
		return -TOS_ENOPROTOOPT;
	}

	net_unlock();

	len = sizeof(value);
	copy_to_user(uval, &value, sizeof(value));
	copy_to_user(ulen, &len, sizeof(len));
	return 0;
}

/* setsockopt(fd, level, name, const void *val, len). The options of
*  sock_option() are kept and read back; the buffer sizes are accepted and
*  stay what tcp.c makes them, as a system is free to do. */
int sys_sock_setopt(struct regs *r)
{
	int32_t value;
	int level;
	int name;
	int *opt;
	ksock *s;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	level = (int)r->ecx;
	name  = (int)r->edx;

	if((uint32_t)r->edi < sizeof(value)) return -TOS_EINVAL;
	if(copy_from_user(&value, (uint32_t)r->esi, sizeof(value)) != 0)
		return -TOS_EFAULT;

	net_lock();
	opt = sock_option(s, level, name);
	if(opt != 0) *opt = (value != 0);
	net_unlock();

	if(opt != 0) return 0;
	if(level == TOS_SOL_SOCKET &&
	   (name == TOS_SO_SNDBUF || name == TOS_SO_RCVBUF)) return 0;
	return -TOS_ENOPROTOOPT;
}

/* sockname(fd, which, tos_sockaddr_in *, uint32_t *len): this end
*  (getsockname()) or the other (getpeername()). *len is how much room
*  there is going in and the size of the address coming out; an address
*  that does not fit is cut short, as POSIX says. */
int sys_sock_name(struct regs *r)
{
	tos_sockaddr_in sa;
	uint32_t uaddr;
	uint32_t ulen;
	uint32_t len;
	int which;
	ksock *s;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	which = (int)r->ecx;
	uaddr = (uint32_t)r->edx;
	ulen  = (uint32_t)r->esi;

	if(which != TOS_SOCKNAME_LOCAL && which != TOS_SOCKNAME_PEER)
		return -TOS_EINVAL;
	if(copy_from_user(&len, ulen, sizeof(len)) != 0) return -TOS_EFAULT;
	if(!user_range_ok(ulen, sizeof(len), 1)) return -TOS_EFAULT;
	if(len > sizeof(sa)) len = sizeof(sa);
	if(!user_range_ok(uaddr, len, 1)) return -TOS_EFAULT;

	memset(&sa, 0, sizeof(sa));
	sa.family = TOS_AF_INET;

	net_lock();
	sock_update(s);

	if(which == TOS_SOCKNAME_PEER)
	{
		if(s->state != SOCK_OPEN)
		{
			net_unlock();
			return -TOS_ENOTCONN;
		}
		sa.addr = htonl(s->peer);
		sa.port = htons(s->peer_port);
	}
	else if(s->state == SOCK_CONNECTING || s->state == SOCK_OPEN)
	{
		/* The one address this machine has -- an accepted socket's too,
		*  whatever its listener was bound to: a connection has one local
		*  address, and it is the one the peer reached. */
		sa.addr = htonl(net_ip());
		sa.port = htons(s->local_port);
	}
	else if(s->bound || s->state == SOCK_LISTENING)
	{
		/* What bind() recorded, 0.0.0.0 for any address, as on Linux --
		*  and the port listen() picked if bind() left that to it. */
		sa.addr = htonl(s->bound_ip);
		sa.port = htons(s->local_port);
	}

	net_unlock();

	copy_to_user(uaddr, &sa, len);
	len = sizeof(sa);
	copy_to_user(ulen, &len, sizeof(len));
	return 0;
}

/* bind(fd, const tos_sockaddr_in *, len): a port and an address for a new
*  socket, to listen() on. The address is 0.0.0.0 or this machine's own
*  (EADDRNOTAVAIL otherwise); port 0 leaves the port to listen(). A port
*  another socket has bound is EADDRINUSE, and so -- without SO_REUSEADDR --
*  is one a connection of ours still uses. See BINDING above. */
int sys_sock_bind(struct regs *r)
{
	tos_sockaddr_in sa;
	uint32_t ip;
	uint16_t port;
	ksock *other;
	ksock *s;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	if((uint32_t)r->edx < sizeof(sa)) return -TOS_EINVAL;
	if(copy_from_user(&sa, (uint32_t)r->ecx, sizeof(sa)) != 0)
		return -TOS_EFAULT;
	if(sa.family != TOS_AF_INET) return -TOS_EAFNOSUPPORT;

	ip   = ntohl(sa.addr);
	port = ntohs(sa.port);

	net_lock();

	/* Once, and before anything else happened to it -- Linux's EINVAL for
	*  a socket that is bound or connected already. */
	if(s->state != SOCK_NEW || s->bound)
	{
		net_unlock();
		return -TOS_EINVAL;
	}

	/* The machine's address is asked for under the lock, where DHCP
	*  cannot be halfway through changing it. With no address yet, only
	*  0.0.0.0 can be bound -- which is what a server started at boot
	*  wants anyway. */
	if(ip != IP_ADDR_ANY && (net_ip() == IP_ADDR_ANY || ip != net_ip()))
	{
		net_unlock();
		return -TOS_EADDRNOTAVAIL;
	}

	if(port != 0)
	{
		for(other = sock_bound; other != 0; other = other->next_bound)
		{
			if(other->local_port == port)
			{
				net_unlock();
				return -TOS_EADDRINUSE;
			}
		}

		if(tcp_port_in_use(port, !s->reuseaddr))
		{
			net_unlock();
			return -TOS_EADDRINUSE;
		}
	}

	s->bound      = 1;
	s->bound_ip   = ip;
	s->local_port = port;
	s->next_bound = sock_bound;
	sock_bound    = s;

	net_unlock();
	return 0;
}

/* listen(fd, backlog): the socket becomes a listener, with a backlog
*  clipped to 1 .. TOS_LISTEN_MAX -- every one of them reserved now, see
*  tcp_listen(). An unbound socket gets a port from the ephemeral range,
*  as on Linux. ENOBUFS when the connection table or the heap cannot hold
*  the backlog. A listener asked again keeps the backlog it has. */
int sys_sock_listen(struct regs *r)
{
	uint16_t port;
	ksock *other;
	ksock *s;
	int attempt;
	int backlog;
	int handle;
	int err;

	s = sock_of((int)r->ebx, 0, &err);
	if(s == 0) return err;

	backlog = (int)r->ecx;
	if(backlog < 1) backlog = 1;
	if(backlog > TOS_LISTEN_MAX) backlog = TOS_LISTEN_MAX;

	net_lock();

	if(s->state == SOCK_LISTENING)
	{
		net_unlock();
		return 0;
	}
	if(s->state != SOCK_NEW)
	{
		net_unlock();
		return -TOS_EINVAL;
	}

	/* A port tcp.c picks is one no slot of its uses, but a socket that is
	*  bound and not listening yet has no slot -- only this file knows of
	*  it -- and may hold the very port drawn. Drawn again, then; with a
	*  handful of bound sockets among 16384 ports the second draw is the
	*  last one. */
	for(attempt = 0; ; attempt++)
	{
		handle = tcp_listen(s->bound ? s->bound_ip : IP_ADDR_ANY,
		                    s->bound ? s->local_port : 0, backlog);
		if(handle < 0)
		{
			net_unlock();
			if(handle == TCP_EINUSE) return -TOS_EADDRINUSE;
			return -TOS_ENOBUFS;
		}

		port = sock_local_port(handle);
		if(s->local_port != 0) break;

		for(other = sock_bound; other != 0; other = other->next_bound)
		{
			if(other != s && other->local_port == port) break;
		}
		if(other == 0) break;

		tcp_abort(handle);
		if(attempt == 3)
		{
			net_unlock();
			return -TOS_EADDRINUSE;
		}
	}

	s->state      = SOCK_LISTENING;
	s->khandle    = handle;
	s->local_port = port;
	s->error      = 0;

	/* Unbound until now: the port tcp.c picked is this socket's claim
	*  from here on, like a bind()'s. */
	if(!s->bound)
	{
		s->bound      = 1;
		s->bound_ip   = IP_ADDR_ANY;
		s->next_bound = sock_bound;
		sock_bound    = s;
	}

	net_unlock();
	return 0;
}

/* accept(fd, tos_sockaddr_in * or 0, uint32_t *len, flags) -> fd: the
*  oldest connection whose handshake has completed, as a new socket, open
*  from the start. Waits for one without a bound, or answers EAGAIN on a
*  non-blocking listener. flags are TOS_O_NONBLOCK and TOS_O_CLOEXEC for
*  the new descriptor. The peer's address is copied the way sockname()
*  does it: cut to *len, the full length stored back. */
int sys_sock_accept(struct regs *r)
{
	tos_sockaddr_in sa;
	uint32_t uaddr;
	uint32_t ulen;
	uint32_t len;
	uint32_t flags;
	uint32_t peer;
	uint16_t peer_port;
	uint16_t local_port;
	kfile *f;
	kfile *nf;
	ksock *s;
	ksock *ns;
	proc *p;
	int handle;
	int err;
	int fd;

	s = sock_of((int)r->ebx, &f, &err);
	if(s == 0) return err;

	uaddr = (uint32_t)r->ecx;
	ulen  = (uint32_t)r->edx;
	flags = (uint32_t)r->esi;

	if(flags & ~(uint32_t)(TOS_O_NONBLOCK | TOS_O_CLOEXEC)) return -TOS_EINVAL;

	len = 0;
	if(uaddr != 0)
	{
		if(copy_from_user(&len, ulen, sizeof(len)) != 0) return -TOS_EFAULT;
		if(!user_range_ok(ulen, sizeof(len), 1)) return -TOS_EFAULT;
		if(len > sizeof(sa)) len = sizeof(sa);
		if(!user_range_ok(uaddr, len, 1)) return -TOS_EFAULT;
	}

	p = proc_self();
	if(p == 0) return -TOS_ENOMEM;

	/* From the moment tcp_accept() takes a connection off the listener to
	*  the moment its descriptor is in the table, the connection -- a
	*  ROLE_CONN slot and its 36 KiB of buffers -- is known to nobody but
	*  this function's locals. A kill in that stretch (Ctrl+C, or sshd
	*  ended while a client connects) would leave it allocated for good, so
	*  the stretch waits for a kill (task_nokill_begin(), as pipe() and
	*  openpty() do). It is opened for each look at the listener and closed
	*  again before the wait: a server waiting in accept() must stay
	*  killable, and holds nothing then.
	*
	*  The new socket's memory is only asked for once there is a
	*  connection for it. Allocated up front, it was lost whenever a kill
	*  ended the wait -- once per stopped server. Running out of it now
	*  costs the connection, which is reset (tcp_abort()): the peer learns
	*  at once, rather than waiting on a connection nobody will serve. */
	for(;;)
	{
		task_nokill_begin();
		net_lock();

		if(s->state != SOCK_LISTENING)
		{
			net_unlock();
			task_nokill_end();
			return -TOS_EINVAL;
		}

		peer      = 0;
		peer_port = 0;
		handle    = tcp_accept(s->khandle, &peer, &peer_port);
		if(handle > 0) break;

		net_unlock();
		task_nokill_end();

		if(handle != TCP_EWOULDBLOCK) return -TOS_EINVAL;
		if(f->flags & TOS_O_NONBLOCK) return -TOS_EAGAIN;
		sysnet_pump();
	}

	local_port = s->local_port;
	net_unlock();

	ns = (ksock *)malloc(sizeof(ksock));
	if(ns == 0)
	{
		tcp_abort(handle);
		task_nokill_end();
		return -TOS_ENOMEM;
	}
	memset(ns, 0, sizeof(ksock));
	ns->state      = SOCK_OPEN;
	ns->khandle    = handle;
	ns->peer       = peer;
	ns->peer_port  = peer_port;
	ns->local_port = local_port;

	nf = kfile_new(KF_SOCKET, &sock_ops, ns,
	               TOS_O_RDWR | (flags & TOS_O_NONBLOCK));
	if(nf == 0)
	{
		tcp_abort(handle);
		free(ns);
		task_nokill_end();
		return -TOS_ENOMEM;
	}

	fd = proc_fd_install(p, nf, 0,
	                     (flags & TOS_O_CLOEXEC) ? PROC_FD_CLOEXEC : 0);
	if(fd < 0)
	{
		kfile_put(nf);          /* sock_release() lets the connection go */
		task_nokill_end();
		return fd;
	}
	task_nokill_end();

	if(uaddr != 0)
	{
		memset(&sa, 0, sizeof(sa));
		sa.family = TOS_AF_INET;
		sa.addr   = htonl(peer);
		sa.port   = htons(peer_port);
		copy_to_user(uaddr, &sa, len);
		len = sizeof(sa);
		copy_to_user(ulen, &len, sizeof(len));
	}

	return fd;
}

/* "a.b.c.d" to an address in host order; 0 if name is not one. */
static int sock_dotted_quad(const char *name, uint32_t *ip)
{
	uint32_t value;
	uint32_t part;
	int digits;
	int parts;

	value  = 0;
	parts  = 0;

	for(;;)
	{
		part   = 0;
		digits = 0;
		while(*name >= '0' && *name <= '9' && digits < 4)
		{
			part = part * 10 + (uint32_t)(*name - '0');
			name++;
			digits++;
		}
		if(digits == 0 || digits > 3 || part > 255) return 0;

		value = (value << 8) | part;
		parts++;

		if(parts == 4) break;
		if(*name != '.') return 0;
		name++;
	}

	if(*name != '\0') return 0;
	*ip = value;
	return 1;
}

/* resolve4(name, uint32_t *addr) -- a host name to its IPv4 address, in
*  network order, for getaddrinfo(). A dotted quad answers itself; anything
*  else is a DNS lookup, which waits. ENOENT: no such name, or the server
*  would not say. */
int sys_resolve4(struct regs *r)
{
	char name[SOCK_HOST_MAX];
	uint32_t out;
	uint32_t ip;
	int rc;

	out = (uint32_t)r->ecx;

	rc = copy_string_from_user((uint32_t)r->ebx, name, SOCK_HOST_MAX);
	if(rc < 0)
	{
		/* Readable but too long is a name DNS could not carry. */
		return user_range_ok((uint32_t)r->ebx, 1, 0) ? -TOS_ENAMETOOLONG
		                                              : -TOS_EFAULT;
	}
	if(!user_range_ok(out, sizeof(ip), 1)) return -TOS_EFAULT;

	if(!sock_dotted_quad(name, &ip))
	{
		rc = sysnet_resolve(name, &ip);
		if(rc != 0) return rc;
	}

	ip = htonl(ip);
	copy_to_user(out, &ip, sizeof(ip));
	return 0;
}
