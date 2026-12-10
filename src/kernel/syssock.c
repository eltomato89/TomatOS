/* TomatOS - the network calls
*  Desc: The legacy network handles of SYS_RESOLVE .. SYS_CLOSE, SYS_NETOPT
*        and SYS_NETSTATE, and BSD sockets as descriptors.
*
*  The legacy calls moved here from syscall.c unchanged, comments and all,
*  so that everything a program can do with the network is in one file and
*  shares one set of helpers: the wait (sysnet_pump()), the checks that the
*  network is there at all (sysnet_down()), the identity test that keeps a
*  recycled TCP handle from leaking another program's bytes
*  (sysnet_identity_ok()), and the clean-up when a task ends. They keep
*  their numbers, their SYS_E* answers and their place in syscall.c's
*  table; syssock.h declares them for it.
*/
#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <syscall.h>
#include <net.h>
#include <tcp.h>
#include <dns.h>
#include <dhcp.h>
#include <netdev.h>
#include <uaccess.h>
#include <proc.h>
#include <sysimpl.h>
#include <syssock.h>

/* Longest host name SYS_RESOLVE accepts, terminator included.
*
*  DNS_NAME_MAX is the protocol's own limit on a whole name, so anything
*  longer is not a name the resolver could encode -- dns_lookup() would refuse
*  it after this file had already copied it. Bounding the copy at the same
*  number means a name that is too long is turned down here, for the reason
*  user_string_len() gives: at that point the argument is not a host name, and
*  guessing where it ends is not the kernel's job.
*
*  256 bytes is four times what SYS_PATH_MAX costs and it lands on the same 4
*  KiB kernel stack, which is why it is worth saying that it fits: the deepest
*  this call goes below itself is dns_lookup(), which works out of static
*  buffers of its own and does not recurse. */
#define SYS_HOST_MAX (DNS_NAME_MAX + 1)

/* Most bytes a single SYS_SEND or SYS_RECV may move.
*
*  Same argument as SYS_READ_MAX, and the same number for the same reason: one
*  page is one mapping, one validation walk, and a bound on how long ring 3 can
*  keep the kernel inside a single trap by passing a big length. It also sits at
*  or below both connection buffers -- TCP_SND_BUF is 4096 and TCP_RCV_BUF is
*  8192 -- so it never promises a transfer the stack below could not perform in
*  one call anyway.
*
*  Larger requests are answered short rather than refused. That is what both
*  calls already have to do (tcp_send() takes what fits, tcp_recv() returns what
*  has arrived), so a caller that loops until it has what it wants works without
*  knowing the cap exists. */
#define SYS_NET_XFER_MAX 4096

/* How long a network call waits before it gives up, in milliseconds, and how
*  long it sleeps between two looks.
*
*  Every one of these five calls blocks, so every one of them needs a number
*  here: a task waiting on a machine that answers nothing must end in
*  SYS_ETIMEDOUT rather than never returning at all. The bounds are backstops
*  wherever the layer below has a schedule of its own -- the useful failure is
*  the one the resolver or the TCP retransmission timer reports, because it
*  knows why -- so each is set above that schedule rather than in competition
*  with it.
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
*  SYS_NET_SEND_MS is the wait for room in the send buffer. That buffer only
*  stays full while the peer stops acknowledging, so this is not really a
*  bandwidth limit but a liveness one: ten seconds without a single
*  acknowledgement, on a link that normally answers in under a millisecond, is a
*  peer that is gone.
*
*  SYS_NET_RECV_MS is longer than the rest on purpose, because it is the only
*  one waiting on somebody else's thinking. A server that has taken the request
*  and produced nothing at all for fifteen seconds is not about to; fifteen is
*  chosen to sit above a slow origin and below the point where a user decides
*  the machine has crashed. It bounds silence, not the transfer -- each call
*  brings its own fresh budget, so a download that keeps trickling never trips
*  it.
*
*  There is no bound for close, because close no longer waits: see
*  sys_close().
*
*  NONE OF THESE APPLY to a task that has switched to not waiting
*  (SYS_NETOPT_NOWAIT). Its calls come back at once, and how long it is
*  prepared to keep asking is the program's own business. */
#define SYS_NET_POLL             50
#define SYS_NET_RESOLVE_MS    10000
#define SYS_NET_RESOLVE_BUSY   8000
#define SYS_NET_CONNECT_MS    10000
#define SYS_NET_SEND_MS       10000
#define SYS_NET_RECV_MS       15000

/* Largest port number, and the largest handle ring 3 can be given. A handle is
*  its slot in sysnet_conns[] plus one, so that 0 is never a valid handle --
*  see sysnet_slot_of(). */
#define SYS_PORT_MAX          65535
#define SYS_NET_HANDLE_MAX    TCP_MAX_CONNS

/* ------------------------------------------------------------------ */
/* Network connections owned by ring 3                                 */
/* ------------------------------------------------------------------ */

/* What one open connection is, from this gate's point of view.
*
*  The table exists because a TCP handle from tcp.c is a number and nothing
*  else. Handing that number straight to ring 3 would make every one of the
*  eight connections on the machine reachable by every program, since a handle
*  another task obtained is a small integer and guessing it takes a few tries.
*  So the number ring 3 is given indexes THIS table, the table records who
*  opened the entry, and the kernel handle never crosses the gate in either
*  direction.
*
*  owner is the pid that called SYS_CONNECT. sysnet_slot_of() refuses an entry
*  whose owner is not the caller, which is what makes the answer to "can a
*  program reach a connection another task opened" a no rather than a hope.
*
*  peer, peer_port and local_port are not bookkeeping for the shell -- they are
*  an identity. See sysnet_identity_ok() for what they defend against. */
typedef struct
{
	int      used;
	int      khandle;      /* the handle tcp.c gave us                     */
	int      owner;        /* pid that opened it                           */
	uint32_t peer;         /* host order, as passed to tcp_connect()       */
	uint16_t peer_port;
	uint16_t local_port;   /* 0 if tcp_conn_get() would not say            */
} sysnet_conn;

/* One entry per connection tcp.c can hold, so the table is never the tighter
*  limit of the two and a refusal always means the same thing. */
static sysnet_conn sysnet_conns[SYS_NET_HANDLE_MAX];

/* sysnet_conns[] is read and written under the network lock (net.h), like
*  everything below it: two tasks connecting at once would otherwise both find
*  the same free entry, since the timer can stop either between the test and
*  the claim.
*
*  There used to be a second lock here, around SYS_RESOLVE, because dns.c has
*  one resolver for the machine and its answer could be taken by whoever
*  started the next lookup before the first task had read it. dns.c now hands
*  the resolver to one task at a time itself (dns_lookup()), which covers the
*  shell's lookups too -- this lock never did. */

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
*  returns at once unless a query is in flight, tcp_poll() walks eight slots --
*  and calling both means a task blocked in SYS_RECV keeps another task's
*  handshake and retransmission timers running rather than freezing them for
*  fifteen seconds. Nothing else moves them: the receive path only reacts to
*  segments that do arrive, and the interesting failure is the one where none
*  does.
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

/* Drops everything a task owns: its connections, and the resolver if it was
*  holding it.
*
*  Called from sys_exit() so that a program which returns without closing does
*  not leak a connection -- there are eight on the machine, and a shell that has
*  run "fetch" eight times would otherwise have none left. tcp_abort() rather
*  than tcp_close() is deliberate and is what tcp.h describes it for: this is a
*  caller that has given up, the peer should learn the connection failed rather
*  than ended, and the slot has to come back now rather than after TIME_WAIT.
*
*  The resolver is dns.c's to give back, and it is told.
*
*  Also called from sys_spawn() on the pid it was just handed. Task slots are
*  reused -- find_free_slot() in tasks.c takes an aborted one -- so a pid is not
*  unique over time, and an entry left behind by a task that died without
*  reaching sys_exit() would otherwise be inherited by whoever next gets that
*  number. Clearing at the moment a pid is issued is the one point where that
*  can be done without a death notification tasks.c does not offer. */
void sysnet_release_task(int pid)
{
	int i;

	if(pid < 0) return;

	net_lock();

	for(i = 0; i < SYS_NET_HANDLE_MAX; i++)
	{
		if(!sysnet_conns[i].used) continue;
		if(sysnet_conns[i].owner != pid) continue;

		tcp_abort(sysnet_conns[i].khandle);
		sysnet_conns[i].used = 0;
	}

	dns_release_task(pid);

	net_unlock();
}

/* Collects after tasks that died without saying so.
*
*  sys_exit() is the polite path and it is not the only one: a task aborted by
*  a page fault, or by taskmgr_killall(), never runs another instruction, so
*  whatever it held is held forever unless somebody notices. Every network call
*  starts with this sweep, which costs a state lookup per connection.
*
*  ABORTED and NULL only. A SUSPENDED task is alive -- the shell suspends
*  tasks, and exec.c creates them suspended -- and taking its connections away
*  would be a bug of this file's own making. */
void sysnet_reap(void)
{
	int i;
	int state;

	net_lock();

	for(i = 0; i < SYS_NET_HANDLE_MAX; i++)
	{
		if(!sysnet_conns[i].used) continue;

		/* Both endings release: a task that exited normally holds a
		*  connection no less firmly than one that was aborted, and it is the
		*  ordinary case -- a program that returns without closing. */
		state = taskmgr_task_state(sysnet_conns[i].owner);
		if(state != TASK_STATE_ABORTED && state != TASK_STATE_EXITED
		   && state != TASK_STATE_NULL) continue;

		tcp_abort(sysnet_conns[i].khandle);
		sysnet_conns[i].used = 0;
	}

	/* The resolver needs nothing from here: dns.c notices an owner that has
	*  ended by itself, at the next lookup anybody makes. */

	net_unlock();
}

/* The table slot a handle from ring 3 names, or -1.
*
*  This is the hostile-input check for the one argument of three of these five
*  calls, and it asks three things in order.
*
*  Is it in range. The handle is the slot plus one, so 0 -- the value an
*  uninitialised variable in a user program holds, and the value a failed
*  connect() left in it -- names nothing and is refused rather than quietly
*  meaning the first connection. Everything outside 1..TCP_MAX_CONNS is refused
*  on arithmetic, before the table is touched.
*
*  Is it open. A handle that was closed, or was never opened, indexes an entry
*  with used = 0.
*
*  Is it the caller's. This is the one that matters. Without it the check above
*  would be satisfied by any of the eight small integers, and a program could
*  read from -- or write into -- a connection a different task opened simply by
*  counting to eight. With it, a handle is only ever usable by the pid that
*  obtained it, and a program that guesses learns nothing but SYS_EINVAL: the
*  same answer it gets for a handle that does not exist, so guessing does not
*  even reveal that somebody else's connection is there.
*
*  A pid of -1 (no task running, i.e. the kernel called this itself) matches no
*  entry, because every entry is owned by a task that called SYS_CONNECT. */
static int sysnet_slot_of(int handle)
{
	int slot;

	if(handle < 1 || handle > SYS_NET_HANDLE_MAX) return -1;

	slot = handle - 1;
	if(!sysnet_conns[slot].used) return -1;
	if(sysnet_conns[slot].owner != taskmgr_get_currpid()) return -1;

	return slot;
}

/* Non-zero if the kernel handle in this slot is still the connection we opened.
*
*  The ownership test above settles who may name a slot. It does not settle
*  what the slot still points at, and those are different questions, because
*  the kernel handle inside it can be recycled underneath us. A connection that
*  the peer resets reaches TCP_CLOSED and its slot in tcp.c becomes free; if
*  another task connects before this one wakes from its fifty millisecond sleep,
*  the same small integer now names that task's connection -- and a tcp_recv()
*  on it would hand this program the other program's bytes. Nothing in the
*  ownership check sees that, because our table entry never changed.
*
*  So identity is checked rather than assumed, out of what tcp.h already
*  publishes: tcp_conn_get() reports the peer address, the peer port and the
*  local port of every open connection. The local port is the strong part -- it
*  is ephemeral and a new connection picks a different one -- and the peer pair
*  catches the rest. A tuple that does not match the one recorded at connect
*  time means the handle is not ours any more, whatever it is.
*
*  The enumeration walks TCP_MAX_CONNS indices and trusts tcp_conn_get()'s
*  return value rather than tcp_conn_count(), so it is right whether that count
*  is the number of live connections or the size of the table.
*
*  Not being listed at all is deliberately NOT treated as proof. It is the
*  ordinary answer for a connection that has been freed, and it is also what a
*  stack that does not fill the enumeration in would say about every connection
*  there is -- and this test failing wrongly would break every transfer. So the
*  fallback is the weaker question tcp_state() answers, which is the check this
*  file would have had without any of the above: gone if the handle is closed or
*  refused, still ours otherwise. The strong test costs nothing when it works
*  and costs nothing when it does not. */
static int sysnet_identity_ok(int slot)
{
	int i;
	int found;
	int state;
	uint32_t peer;
	uint16_t peer_port;
	uint16_t local_port;

	for(i = 0; i < TCP_MAX_CONNS; i++)
	{
		found     = -1;
		peer      = 0;
		peer_port = 0;
		local_port = 0;

		if(tcp_conn_get(i, &found, &peer, &peer_port, &local_port, 0, 0, 0) != 0)
			continue;
		if(found != sysnet_conns[slot].khandle) continue;

		if(peer != sysnet_conns[slot].peer) return 0;
		if(peer_port != sysnet_conns[slot].peer_port) return 0;
		if(sysnet_conns[slot].local_port != 0 &&
		   local_port != sysnet_conns[slot].local_port) return 0;

		return 1;
	}

	state = tcp_state(sysnet_conns[slot].khandle);
	if(state < 0 || state == TCP_CLOSED) return 0;

	return 1;
}

/* Records what the connection just opened is, so that sysnet_identity_ok() has
*  something to compare against. The local port is asked of tcp.c rather than
*  guessed; a stack that will not say leaves it 0, which the comparison then
*  skips rather than failing on. */
static void sysnet_remember(int slot, int khandle, uint32_t ip, uint16_t port)
{
	int i;
	int found;
	uint16_t local_port;

	sysnet_conns[slot].khandle    = khandle;
	sysnet_conns[slot].peer       = ip;
	sysnet_conns[slot].peer_port  = port;
	sysnet_conns[slot].local_port = 0;

	for(i = 0; i < TCP_MAX_CONNS; i++)
	{
		found      = -1;
		local_port = 0;

		if(tcp_conn_get(i, &found, 0, 0, &local_port, 0, 0, 0) != 0) continue;
		if(found != khandle) continue;

		sysnet_conns[slot].local_port = local_port;
		return;
	}
}


/* Why a network call cannot even be attempted, or 0 if it can.
*
*  Three separate things have to be true before any of this works and none of
*  them is a program's fault: a card was found, an address was configured, and
*  -- for a name -- a resolver was learned. They collapse to one error code
*  because syscall.h offers one, but they are asked in order so that the
*  earliest missing piece is the one that decides, and they are asked BEFORE
*  anything is attempted so that "there is no network" comes back immediately
*  instead of after a ten second timeout.
*
*  That immediacy is the point of the whole function. SYS_ENETDOWN and
*  SYS_ETIMEDOUT are the two answers a program most needs to tell apart: the
*  first means asking again later is pointless until something is configured,
*  the second means this particular host did not answer and another one might.
*  A machine with no card that timed out would look exactly like a network with
*  a dead server. */
static int sysnet_down(int need_dns)
{
	if(!net_up()) return SYS_ENETDOWN;
	if(net_ip() == IP_ADDR_ANY) return SYS_ENETDOWN;
	if(need_dns && dhcp_dns() == IP_ADDR_ANY) return SYS_ENETDOWN;

	return 0;
}

/* Non-zero when the calling task asked for its network calls not to wait. */
static int sysnet_nowait(void)
{
	return (taskmgr_uflags() & TASK_UFLAG_NET_NOWAIT) != 0;
}

/* For a caller that will not wait: parse whatever has arrived, once, so the
*  answer it gets is as fresh as it can be. The drain task would do the same
*  within a few milliseconds; a program asking every 20 ms would otherwise be
*  that much behind on every question. Never blocks. */
static void sysnet_fresh(void)
{
	net_queue_drain();
}

static int sysnet_resolve(const char *name, uint32_t *result, int nowait);

/* resolve(name, uint32_t *ip) -- a host name to an address, in host order.
*
*  The address is written through a user pointer, so both arguments are checked
*  before anything reaches the wire, and for the reason sys_stat() gives: a bad
*  pointer should cost the caller an error code, not a lookup.
*
*  The cache is asked first even though dns_lookup() would consult it too.
*  That is not a duplicated optimisation -- it is what keeps a cached name from
*  having to queue behind another task's lookup for the resolver dns.c only has
*  one of. A hit answers without blocking at all, which is the common case for
*  the second and third connection a program makes.
*
*  The two waits are separate and bounded separately: getting the resolver, and
*  then getting an answer out of it. See the SYS_NET_RESOLVE_* comments for the
*  numbers.
*
*  DNS_STATE_FAILED is answered with SYS_ENOENT rather than SYS_ETIMEDOUT, and
*  the distinction is worth keeping even though dns.c cannot make it fully.
*  SYS_ETIMEDOUT is reserved for OUR bound running out, so a caller can tell
*  "the resolver reached a conclusion and it was no" from "nobody concluded
*  anything in the time allowed". What dns.c collapses into that one state is a
*  name that does not exist and a server that never answered; separating those
*  needs an error code dns.h does not have, and only dns_last_error() has the
*  words. */
int sys_resolve(struct regs *r)
{
	char name[SYS_HOST_MAX];
	uint32_t out;
	uint32_t ip;
	int rc;

	out = (uint32_t)r->ecx;

	if(copy_string_from_user((uint32_t)r->ebx, name, SYS_HOST_MAX) < 0)
		return SYS_EFAULT;
	if(!user_range_ok(out, (uint32_t)sizeof(uint32_t), 1)) return SYS_EFAULT;

	rc = sysnet_resolve(name, &ip, sysnet_nowait());
	if(rc != 0) return rc;

	/* Checked once on the way in and once here. The invariant that makes one
	*  check enough elsewhere in this file -- only the caller edits the caller's
	*  half, and the caller is parked inside this call -- still holds, but it is
	*  being leaned on for up to eighteen seconds rather than for the length of
	*  a disk read, and the re-test is two compares and a page table walk. */
	if(!user_range_ok(out, (uint32_t)sizeof(ip), 1)) return SYS_EFAULT;

	copy_to_user(out, &ip, (uint32_t)sizeof(ip));
	return 0;
}

/* The lookup itself, for SYS_RESOLVE above and resolve4() below: name to
*  *ip, host order. 0, or a SYS_E* code. nowait is the SYS_NETOPT_NOWAIT
*  behaviour: one step, SYS_EAGAIN while the answer is still out. */
static int sysnet_resolve(const char *name, uint32_t *result, int nowait)
{
	uint32_t ip;
	uint32_t start;
	uint32_t asked;
	int down;
	int state;
	int ours;

	if(name[0] == '\0') return SYS_EINVAL;

	sysnet_reap();

	down = sysnet_down(1);
	if(down != 0) return down;

	ip = dns_lookup_cached(name);
	if(ip != IP_ADDR_ANY)
	{
		/* Usually how a no-wait lookup ends: the drain task parsed the
		*  answer into the cache, and the resolver is still ours. */
		dns_lookup_collected(name);
		*result = ip;
		return 0;
	}

	/* Not waiting: one step. The lookup goes on without us -- the drain task
	*  polls the resolver -- and the next call collects it. */
	if(nowait)
	{
		sysnet_fresh();

		state = dns_lookup(name, &ip, 0);

		if(state == DNS_STATE_FAILED) return SYS_ENOENT;
		if(state == DNS_STATE_QUERY || state == DNS_BUSY) return SYS_EAGAIN;
		if(state != DNS_STATE_DONE)
		{
			down = sysnet_down(1);
			if(down != 0) return down;
			return SYS_EINVAL;
		}
		if(ip == IP_ADDR_ANY) return SYS_ENOENT;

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
		if(state == DNS_STATE_FAILED) return SYS_ENOENT;

		if(state == -1)
		{
			/* Not contention: dns.c refused this name or has nowhere to ask.
			*  The configuration is re-tested because it can have changed
			*  while we waited -- a lease can expire. */
			down = sysnet_down(1);
			if(down != 0) return down;

			return SYS_EINVAL;
		}

		if(state == DNS_BUSY)
		{
			if(sysnet_ms_since(start) >= SYS_NET_RESOLVE_BUSY)
				return SYS_ETIMEDOUT;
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
				return SYS_ETIMEDOUT;
			}
		}

		sysnet_pump();
	}

	if(ip == IP_ADDR_ANY) return SYS_ENOENT;

	*result = ip;
	return 0;
}

/* connect(ip, port) -- opens a connection and waits for the handshake.
*
*  tcp_connect() does not wait: it puts a SYN on the wire and the handshake
*  finishes from the card's interrupt. So the kernel side of this call is the
*  loop tcp.h describes -- watch tcp_state(), call tcp_poll(), sleep -- with a
*  bound on it, because the interesting failure is a port that is filtered
*  rather than refused and therefore answers nothing at all.
*
*  The table entry is reserved BEFORE tcp_connect() rather than after. A
*  connection that is opened and then has nowhere to be recorded would have to
*  be torn down again, and doing that in the window where the peer may already
*  have answered is more moving parts than reserving a slot that costs nothing
*  to give back.
*
*  Address zero and the broadcast address are refused. Neither is a host: one
*  is "no address" and the other is delivered to every station on the wire,
*  where a TCP handshake means nothing. Everything else is passed through,
*  including addresses that will never answer -- that is what the timeout is
*  for, and it is not this file's business to have opinions about which parts
*  of the address space are worth talking to. */
int sys_connect(struct regs *r)
{
	uint32_t ip;
	uint32_t start;
	int port;
	int slot;
	int khandle;
	int state;
	int down;
	int i;

	ip   = (uint32_t)r->ebx;
	port = (int)r->ecx;

	if(ip == IP_ADDR_ANY || ip == IP_ADDR_BROADCAST) return SYS_EINVAL;
	if(port <= 0 || port > SYS_PORT_MAX) return SYS_EINVAL;

	sysnet_reap();

	down = sysnet_down(0);
	if(down != 0) return down;

	net_lock();

	slot = -1;
	for(i = 0; i < SYS_NET_HANDLE_MAX; i++)
	{
		if(!sysnet_conns[i].used)
		{
			slot = i;
			break;
		}
	}
	if(slot < 0)
	{
		net_unlock();
		return SYS_ENOMEM;
	}

	memset(&sysnet_conns[slot], 0, sizeof(sysnet_conns[slot]));
	sysnet_conns[slot].used  = 1;
	sysnet_conns[slot].owner = taskmgr_get_currpid();

	khandle = tcp_connect(ip, (uint16_t)port);
	if(khandle < 0)
	{
		sysnet_conns[slot].used = 0;
		net_unlock();

		/* TCP_ENOCONN is "all of them are in use", which is the same shape of
		*  failure as a full task table and is what SYS_ENOMEM says here.
		*  Anything else out of tcp_connect() means the stack below is not in a
		*  state to open anything, since the arguments were checked above. */
		if(khandle == TCP_ENOCONN) return SYS_ENOMEM;
		return SYS_ENETDOWN;
	}

	sysnet_remember(slot, khandle, ip, (uint16_t)port);

	net_unlock();

	/* Not waiting: the SYN is out and the handle is the program's. Whether
	*  the handshake completes, is refused or times out (tcp.c gives up on its
	*  own after its SYN retries) is what SYS_NETSTATE answers from now on. */
	if(sysnet_nowait()) return slot + 1;

	start = (uint32_t)timer_get_ticks();

	for(;;)
	{
		state = tcp_state(khandle);

		if(state == TCP_ESTABLISHED) break;

		/* Reaching TCP_CLOSED during a handshake is a refusal: a RST came
		*  back, or tcp.c gave up on its own. The slot is dropped without
		*  calling tcp_abort(), and that is deliberate rather than an
		*  omission. tcp.h says a handle stays valid until TCP_CLOSED, so at
		*  TCP_CLOSED it is already tcp.c's to reuse -- and aborting a number
		*  that has since been handed to another task's connect() would tear
		*  down a stranger's connection. Not reclaiming something that is
		*  already free is the safe side of that trade. */
		if(state < 0 || state == TCP_CLOSED)
		{
			net_lock();
			sysnet_conns[slot].used = 0;
			net_unlock();
			return SYS_ECONNRESET;
		}

		if(sysnet_ms_since(start) >= SYS_NET_CONNECT_MS)
		{
			/* Half open on this side and unknown on the other. tcp_abort()
			*  frees the slot at once and tells a peer that did hear the SYN
			*  that the connection failed, rather than leaving it to time out
			*  a connection we have already given up on. */
			net_lock();
			tcp_abort(khandle);
			sysnet_conns[slot].used = 0;
			net_unlock();
			return SYS_ETIMEDOUT;
		}

		sysnet_pump();
	}

	/* The local port is only final once the connection exists, so identity is
	*  recorded again now that it does. */
	net_lock();
	sysnet_remember(slot, khandle, ip, (uint16_t)port);
	net_unlock();

	return slot + 1;
}

/* send(handle, buf, len) -- queues data, returns how many bytes were taken.
*
*  A short return is the contract, not a failure: tcp_send() takes what fits in
*  a send buffer that only empties when the peer acknowledges, so a caller
*  loops. What this call adds is that it does not return ZERO -- it waits until
*  at least one byte could be taken, or until the bound runs out. A send that
*  could return 0 would leave a user program with nothing to do but call again
*  immediately, which is a busy loop in ring 3, and ring 3 has no way to sleep
*  between attempts that is any better than the one this loop already uses.
*
*  The user buffer is handed to tcp_send() directly rather than bounced through
*  the kernel stack, for the reason sys_read() gives about fat_read(): every
*  page of it has just been validated as readable from ring 3, tcp_send() copies
*  it into the connection's own buffer synchronously, and the only code that
*  could invalidate the mapping is the caller -- which is parked in this call. */
int sys_send(struct regs *r)
{
	uint32_t buf;
	uint32_t len;
	uint32_t start;
	int slot;
	int khandle;
	int state;
	int took;

	buf = (uint32_t)r->ecx;
	len = (uint32_t)r->edx;

	slot = sysnet_slot_of((int)r->ebx);
	if(slot < 0) return SYS_EINVAL;

	if(len > SYS_NET_XFER_MAX) len = SYS_NET_XFER_MAX;
	if(!user_range_ok(buf, len, 0)) return SYS_EFAULT;

	/* Nothing to take, and no reason to wait for room to put it in. Zero is
	*  unambiguous here in a way it is not for SYS_RECV: this call's zero means
	*  "no bytes moved", which is exactly what happened. */
	if(len == 0) return 0;

	if(sysnet_nowait()) sysnet_fresh();

	khandle = sysnet_conns[slot].khandle;
	start   = (uint32_t)timer_get_ticks();

	for(;;)
	{
		/* The identity test and the send are one step under the network
		*  lock, so the handle cannot change hands between them. */
		net_lock();

		if(!sysnet_identity_ok(slot))
		{
			net_unlock();
			return SYS_ECONNRESET;
		}

		/* TCP_CLOSE_WAIT is not an error to send in: the peer has closed its
		*  direction and ours is still open, which is a half open connection
		*  and a legal one. TCP_SYN_SENT is "not yet", which only a program
		*  that did not wait for its connect can see. Anything else means the
		*  stream is finished. */
		state = tcp_state(khandle);
		if(state != TCP_ESTABLISHED && state != TCP_CLOSE_WAIT &&
		   state != TCP_SYN_SENT)
		{
			net_unlock();
			return SYS_ECONNRESET;
		}

		took = 0;
		if(state != TCP_SYN_SENT)
			took = tcp_send(khandle, (const void *)buf, len);

		net_unlock();

		if(took > 0) return took;
		if(took < 0) return SYS_ECONNRESET;

		if(sysnet_nowait()) return SYS_EAGAIN;

		if(sysnet_ms_since(start) >= SYS_NET_SEND_MS) return SYS_ETIMEDOUT;

		sysnet_pump();
	}
}

/* recv(handle, buf, len) -- bytes read, or 0 once the stream has ended.
*
*  This call exists to map two different kernel answers onto one user-visible
*  convention, and getting that mapping backwards is the difference between a
*  program that hangs forever and one that truncates every page it fetches.
*
*  tcp_recv() says three things with numbers that look alike:
*    - a positive count: this much arrived and was copied.
*    - 0: nothing RIGHT NOW. The connection is open, the peer simply has not
*      sent anything yet. This is not an answer to give back to ring 3 -- a
*      program that read 0 as "the stream ended" would stop at the first pause
*      in the transfer and truncate whatever it was fetching.
*    - TCP_ECLOSED: the peer has closed AND everything it sent has been read.
*      This is the end, and it is deliberately the LAST thing tcp_recv() says
*      rather than the first: data that arrived before the FIN is still handed
*      over first, so the tail of the stream is not lost to the close.
*
*  So the loop below returns the count for a count, waits when told 0, and
*  returns 0 only for TCP_ECLOSED. The zero that crosses the gate means the
*  stream ended -- the one thing a caller can loop on until it stops -- and the
*  zero that comes up from tcp.c never does.
*
*  A zero LENGTH request is refused with SYS_EINVAL rather than answered with
*  0, which is the one place this call departs from read(). Here 0 is not "no
*  bytes moved", it is "there will never be any more", and a call that returned
*  it for an empty buffer would be telling a caller the connection is finished
*  when it is not. read() has the same ambiguity and lives with it because its
*  0 is rarer; this one is the whole signal.
*
*  What this cannot distinguish is an orderly close from a reset that arrived
*  after everything readable had been read: tcp.h reports both as TCP_ECLOSED,
*  so both end the stream here. SYS_NETSTATE tells them apart (SYS_NET_RESET),
*  which is the separate query this needed rather than a fourth meaning for
*  this return value.
*
*  A task that does not wait gets SYS_EAGAIN where this would have waited,
*  which keeps 0 meaning the end of the stream in both modes. */
int sys_recv(struct regs *r)
{
	uint32_t buf;
	uint32_t len;
	uint32_t start;
	int slot;
	int khandle;
	int got;

	buf = (uint32_t)r->ecx;
	len = (uint32_t)r->edx;

	slot = sysnet_slot_of((int)r->ebx);
	if(slot < 0) return SYS_EINVAL;

	if(len == 0) return SYS_EINVAL;
	if(len > SYS_NET_XFER_MAX) len = SYS_NET_XFER_MAX;
	if(!user_range_ok(buf, len, 1)) return SYS_EFAULT;

	if(sysnet_nowait()) sysnet_fresh();

	khandle = sysnet_conns[slot].khandle;
	start   = (uint32_t)timer_get_ticks();

	for(;;)
	{
		/* Asked before the read, not after. A handle that has been recycled
		*  under us would otherwise have already copied somebody else's bytes
		*  into this program's buffer by the time we noticed. A connection the
		*  peer has merely closed is still listed and still ours, so this does
		*  not swallow the end of the stream -- tcp.c only frees the slot once
		*  we close as well. */
		net_lock();

		if(!sysnet_identity_ok(slot))
		{
			net_unlock();
			return SYS_ECONNRESET;
		}

		got = tcp_recv(khandle, (void *)buf, len);

		net_unlock();

		if(got > 0) return got;
		if(got == TCP_ECLOSED) return 0;
		if(got < 0) return SYS_ECONNRESET;

		if(sysnet_nowait()) return SYS_EAGAIN;

		if(sysnet_ms_since(start) >= SYS_NET_RECV_MS) return SYS_ETIMEDOUT;

		sysnet_pump();
	}
}

/* close(handle) -- closes our direction and gives the handle back.
*
*  Two things end here and they end at different times. The HANDLE ends now:
*  the entry is released and the number ring 3 was holding stops naming
*  anything. The CONNECTION ends when TCP says so -- our FIN has to be
*  acknowledged, the peer has to close its side, and TIME_WAIT runs after
*  that so a lost final acknowledgement can still be resent.
*
*  This call used to wait for the first of those, up to two seconds, and then
*  abort -- which meant every connection whose peer kept its side open (an
*  HTTP server with keep-alive is exactly that) cost two seconds and ended in
*  a reset. It did not have a choice: nothing outside a network system call
*  drove the TCP timers, so a connection left behind would never have
*  finished. The drain task drives them now, so the connection is handed to
*  tcp_disown() and the call returns at once, in either mode. tcp.c finishes
*  the close, resets a peer that keeps sending into it, and gives the slot
*  back when it is done or when a new connection needs it.
*
*  The return is 0 whatever happens. The caller closed; the close happened.
*  How gracefully it ends is information no program could act on -- there is
*  no handle left to retry with. */
int sys_close(struct regs *r)
{
	int slot;

	slot = sysnet_slot_of((int)r->ebx);
	if(slot < 0) return SYS_EINVAL;

	net_lock();

	if(sysnet_identity_ok(slot))
		tcp_disown(sysnet_conns[slot].khandle);

	sysnet_conns[slot].used = 0;

	net_unlock();

	return 0;
}

/* netopt(option, value) -- sets one of the calling task's network options and
*  answers what it was before. There is one: SYS_NETOPT_NOWAIT, 0 or 1. It
*  belongs to the task and goes with it; the next program to get the pid
*  starts with everything off (tasks.c clears it with the slot). */
int sys_netopt(struct regs *r)
{
	uint32_t was;

	if((int)r->ebx != SYS_NETOPT_NOWAIT) return SYS_EINVAL;
	if((int)r->ecx != 0 && (int)r->ecx != 1) return SYS_EINVAL;

	was = taskmgr_uflags() & TASK_UFLAG_NET_NOWAIT;
	taskmgr_uflags_set(TASK_UFLAG_NET_NOWAIT,
	                   r->ecx ? TASK_UFLAG_NET_NOWAIT : 0);

	return was ? 1 : 0;
}

/* netstate(handle, sys_connstate *out) -- what a connection is doing, without
*  waiting for anything.
*
*  The question an event loop asks before it decides whether to call send or
*  recv at all, and the only way a program that did not wait for its connect
*  learns how the handshake went. The tcp.c state is folded into four answers
*  a program can act on; a connection whose handle no longer names it -- see
*  sysnet_identity_ok() -- is SYS_NET_CLOSED, which is the truth from the
*  program's side. */
int sys_netstate(struct regs *r)
{
	sys_connstate st;
	uint32_t out;
	uint32_t readable;
	uint32_t writable;
	int slot;
	int state;
	int reset;

	out = (uint32_t)r->ecx;

	slot = sysnet_slot_of((int)r->ebx);
	if(slot < 0) return SYS_EINVAL;
	if(!user_range_ok(out, (uint32_t)sizeof(st), 1)) return SYS_EFAULT;

	sysnet_fresh();

	memset(&st, 0, sizeof(st));
	readable = 0;
	writable = 0;
	reset    = 1;
	state    = TCP_ENOCONN;

	net_lock();
	if(sysnet_identity_ok(slot))
		state = tcp_conn_info(sysnet_conns[slot].khandle, &readable,
		                      &writable, &reset);
	net_unlock();

	switch(state)
	{
	case TCP_SYN_SENT:    st.state = SYS_NET_CONNECTING;  break;
	case TCP_ESTABLISHED: st.state = SYS_NET_OPEN;        break;
	case TCP_CLOSE_WAIT:  st.state = SYS_NET_PEER_CLOSED; break;
	default:              st.state = SYS_NET_CLOSED;      break;
	}

	st.readable = readable;
	st.writable = writable;
	st.flags    = reset ? SYS_NET_RESET : 0;

	copy_to_user(out, &st, (uint32_t)sizeof(st));
	return 0;
}

/* ------------------------------------------------------------------ */
/* BSD sockets                                                         */
/* ------------------------------------------------------------------ */

/* A socket is a descriptor of kind KF_SOCKET whose object is a ksock: one
*  TCP connection of tcp.c, seen the way the BSD calls see it.
*
*  STATES. A socket starts NEW, and connect() moves it to CONNECTING when the
*  SYN is out. From there it becomes OPEN when the handshake completes or
*  FAILED when it does not -- refused, or nothing answered -- and an OPEN
*  socket becomes FAILED if the connection is reset. Nothing tells a socket
*  that its connection changed: tcp.c works from the card and from timers,
*  and the socket looks (sock_update()) whenever somebody asks it anything.
*  A socket that failed can be connected again, as on Linux.
*
*  ERRORS THAT HAPPEN WHILE NOBODY ASKS -- a non-blocking connect() refused
*  while the program was in poll() -- are kept in error, which is SO_ERROR:
*  getsockopt() hands it out and clears it, and so does the next call that
*  reports it.
*
*  THE TCP HANDLE is tcp.c's own number. It carries a generation, so one
*  that outlived its connection stops resolving rather than naming somebody
*  else's: the identity test the legacy handles need (sysnet_identity_ok())
*  is not needed here, and every "the connection is gone" answer below comes
*  from tcp.c saying TCP_ENOCONN.
*
*  WAITING. Every blocking call waits the way the legacy calls do, in
*  sysnet_pump(), which also drives the TCP timers. connect() keeps its ten
*  second bound. send() and recv() have none: a peer that stops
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
*  a FIN would tell the peer that the transfer went well. The reaper, a
*  kernel task, is what releases an aborted program's descriptors, so a
*  release in a kernel task is the sign of that (rule 3 in proc.h). */

#define SOCK_NEW         0
#define SOCK_CONNECTING  1
#define SOCK_OPEN        2
#define SOCK_FAILED      3

#define SOCK_SHUT_RD     0x01
#define SOCK_SHUT_WR     0x02

/* Most bytes one recv() hands over: the whole receive buffer, copied straight
*  into the program's own, so no reason to ask the program to come back for
*  each page of it. Sends are capped at TOS_IO_MAX by the call itself. */
#define SOCK_RECV_MAX    TCP_RCV_BUF

/* Longest host name resolve4() takes, terminator included -- SYS_HOST_MAX,
*  for SYS_HOST_MAX's reasons. */
#define SOCK_HOST_MAX    SYS_HOST_MAX

typedef struct
{
	int      state;        /* SOCK_*                                       */
	int      khandle;      /* tcp.c's handle, -1 for none                  */
	uint32_t peer;         /* host order                                   */
	uint16_t peer_port;
	uint16_t local_port;
	int      error;        /* SO_ERROR: a positive TOS_E* number, or 0     */
	int      shut;         /* SOCK_SHUT_* bits                             */

	/* Options a program may set and read back. None of them changes what
	*  tcp.c does: it has no keepalive, never delays a segment to coalesce
	*  it, and has no listening sockets an address could be reused by. */
	int      keepalive;
	int      nodelay;
	int      reuseaddr;
} ksock;

static const kfile_ops sock_ops;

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

/* Brings a connecting socket up to date with its connection. Under the
*  network lock. */
static void sock_update(ksock *s)
{
	uint16_t port;
	int reset;
	int st;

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

/* A legacy SYS_E* answer from the shared helpers, as a TOS_E* one. */
static int sock_errno_of(int sys_code)
{
	switch(sys_code)
	{
	case 0:              return 0;
	case SYS_EFAULT:     return -TOS_EFAULT;
	case SYS_ENOENT:     return -TOS_ENOENT;
	case SYS_EINVAL:     return -TOS_EINVAL;
	case SYS_ENOMEM:     return -TOS_ENOMEM;
	case SYS_ENETDOWN:   return -TOS_ENETDOWN;
	case SYS_ETIMEDOUT:  return -TOS_ETIMEDOUT;
	case SYS_ECONNRESET: return -TOS_ECONNRESET;
	case SYS_EAGAIN:     return -TOS_EAGAIN;
	default:             return -TOS_EIO;
	}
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
			*  has been read. The reset flag tells them apart. */
			if(got == TCP_ECLOSED)
			{
				reset = 0;
				tcp_conn_info(s->khandle, 0, 0, &reset);
				if(!reset)
				{
					net_unlock();
					return 0;
				}
				sock_fail(s, 0);
				net_unlock();
				return -TOS_ECONNRESET;
			}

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
			*  over, ending in a reset if it was one. */
			st = tcp_state(s->khandle);
			if(st < 0 || st == TCP_CLOSED)
			{
				sock_fail(s, 0);
				net_unlock();
				return done > 0 ? (int)done : -TOS_ECONNRESET;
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
*  stream, or an error to report; writable when send() would take
*  something; POLLHUP when both directions are over, POLLERR with an error
*  pending. A connecting socket is neither, so a non-blocking connect() is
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

	case SOCK_OPEN:
		readable = 0;
		writable = 0;
		reset    = 0;
		st = tcp_conn_info(s->khandle, &readable, &writable, &reset);

		if(st < 0 || (st == TCP_CLOSED && reset))
		{
			/* recv() and send() will say ECONNRESET. */
			mask = TOS_POLLIN | TOS_POLLOUT | TOS_POLLERR | TOS_POLLHUP;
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
	int pid;

	s = (ksock *)f->obj;
	if(s == 0) return;

	if(s->khandle >= 0)
	{
		pid = taskmgr_get_currpid();
		if(pid < 0 || taskmgr_task_space(pid) == 0)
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
*  through poll(POLLOUT) and SO_ERROR. */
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

	/* Neither is a host -- see sys_connect() -- and port 0 is nobody. */
	if(ip == IP_ADDR_ANY || ip == IP_ADDR_BROADCAST) return -TOS_ENETUNREACH;
	if(port == 0) return -TOS_ECONNREFUSED;

	/* Dead tasks' legacy handles hold TCP slots this may need. */
	sysnet_reap();

	down = sysnet_down(0);
	if(down != 0) return sock_errno_of(down);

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
		/* The one address this machine has; unbound, a socket has none. */
		sa.addr = htonl(net_ip());
		sa.port = htons(s->local_port);
	}

	net_unlock();

	copy_to_user(uaddr, &sa, len);
	len = sizeof(sa);
	copy_to_user(ulen, &len, sizeof(len));
	return 0;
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
*  else is a DNS lookup, which waits -- SYS_NETOPT_NOWAIT is the legacy
*  calls' option and does not apply. ENOENT: no such name, or the server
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
		rc = sysnet_resolve(name, &ip, 0);
		if(rc != 0) return sock_errno_of(rc);
	}

	ip = htonl(ip);
	copy_to_user(out, &ip, sizeof(ip));
	return 0;
}
