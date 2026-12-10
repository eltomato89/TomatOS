/* TomatOS - how the network gets its addresses
*  Desc: netcfg.h. The one place the interface's configuration is set from:
*        at boot as /ETC/SYSTEM.CFG says ("dhcp", the default; "static" with
*        the four addresses from the file; "off"), and later through kctl()
*        -- TOS_KC_NET_SET from "ifconfig", TOS_KC_DHCP from "dhcp" -- so
*        that a program changes the network the same way the boot does.
*
*  THE DHCP TASK lives here, and it is the only thing that ever drives the
*  client. Until v0.9 the shell's "dhcp" drove it too, from its own loop,
*  and two tasks taking turns at one exchange needed a rule about who wins
*  (the shell, always) and a counter to tell the task to step aside. "dhcp"
*  is a program now, and a program that waits on a loop in the kernel would
*  only bring that rule back across the user boundary. So the program asks
*  -- kctl(TOS_KC_DHCP) starts an exchange, synchronously, so that kinfo()
*  says ASKING by the time the call returns -- and then watches kinfo(DHCP)
*  until the state moves on. The task does the polling for both, the one it
*  started and the one it was asked for.
*
*  The task's schedule is the one it had in main.c:
*
*  - BOUND: renew at half the lease, from scratch -- dhcp.c knows only the
*    four message exchange, and the address stays configured all the way
*    through it, because net_configure() is called on an ACK and nowhere
*    else. A lease of 0xFFFFFFFF never needs renewing, and neither does one
*    whose length the server did not say.
*  - Not bound but a lease still running: try again in a minute, silently,
*    until it is renewed or has run out.
*  - No lease at all: say why once, then try again at 30 s, 1, 2, 4 and
*    from then on every 5 minutes -- the cable that is plugged in after
*    boot.
*
*  What it says is one line per thing worth knowing: the address when it is
*  obtained, the reason when there is none, and the address again only when
*  it changed or a line of bad news has to be taken back. An exchange a
*  program asked for is reported by that program, so the task says nothing
*  about it. The boot's line, "DHCP: 10.0.2.15 from 10.0.2.2, lease ...",
*  is what the smoke test waits for, byte for byte.
*
*  "static" and "off" -- from the file or from "ifconfig" -- are the user
*  saying no: the task renews nothing and asks for nothing until a program
*  asks for DHCP again.
*/
#include <system.h>
#include <stdio.h>
#include <net.h>
#include <dhcp.h>
#include <dns.h>
#include <config.h>
#include <netcfg.h>
#include <tomatos/abi.h>

/* The intervals of the background task. The retries grow because the two
*  reasons for silence want opposite things: a cable plugged in a minute
*  after boot wants the next attempt soon, a network without a DHCP server
*  wants to be left alone. Doubling from thirty seconds catches the first
*  within a minute or two and settles the second at one attempt every five
*  minutes. A renewal that fails is not backed off: the address still
*  works, and half the lease is all the time there is to reach the server.
*  NAP is the longest one wait may last -- what keeps a lease of weeks from
*  becoming a timeout the millisecond clock cannot hold. */
#define NETCFG_RETRY_FIRST  30000   /* ms after the first failed exchange   */
#define NETCFG_RETRY_MAX   300000   /* ms, where the back-off stops growing */
#define NETCFG_RENEW_RETRY  60000   /* ms between two failed renewals       */
#define NETCFG_NAP          60000   /* ms one wait may last at most         */
#define NETCFG_POLL            50   /* ms between two looks at an exchange  */

/* The earliest and the latest a renewal may fall due, in seconds after the
*  lease was granted; in between it is half the lease (RFC 2131's T1). The
*  ceiling is the clock again: timer_get_ticks() can only order two moments
*  less than about 24 days apart. */
#define NETCFG_T1_MIN          10
#define NETCFG_T1_MAX     2000000

#define NETCFG_LEASE_FOREVER 0xFFFFFFFFUL

/* "255.255.255.255" and the terminator. */
#define NETCFG_IP_TEXT         16

/* Where the configuration came from: TOS_KI_NET_DHCP, _STATIC or _OFF. Set
*  by the boot and by every change through kctl(), each under net_lock(). */
static int netcfg_cfg = TOS_KI_NET_OFF;

/* How many exchanges a program has asked for. The task keeps the value it
*  last saw, and a change is how it learns that it has an exchange to drive
*  that it did not start. A count rather than a flag, because the task may
*  be asleep for hours; its address is also the channel the task waits on.
*  Volatile because it is read in a loop the compiler cannot see the other
*  writer of. */
static volatile int netcfg_asks = 0;

/* The DHCP task's pid, -1 while there is none. */
static int netcfg_task_pid = -1;

int netcfg_mode(void)
{
	return netcfg_cfg;
}

/* Interrupts off and back, as every file that waits has them. */
static unsigned long netcfg_irq_save(void)
{
	unsigned long flags;

	__asm__ __volatile__ ("pushfl; popl %0; cli" : "=r" (flags) : : "memory");
	return flags;
}

static void netcfg_irq_restore(unsigned long flags)
{
	__asm__ __volatile__ ("pushl %0; popfl" : : "r" (flags) : "memory", "cc");
}

/* "a.b.c.d", host order in. */
static void netcfg_ip_text(uint32_t ip, char *text)
{
	int i;
	int n;
	uint32_t b;

	n = 0;
	for (i = 3; i >= 0; i--)
	{
		b = (ip >> (i * 8)) & 0xFF;
		if (b >= 100) text[n++] = (char)('0' + b / 100);
		if (b >= 10)  text[n++] = (char)('0' + (b / 10) % 10);
		text[n++] = (char)('0' + b % 10);
		if (i > 0) text[n++] = '.';
	}
	text[n] = '\0';
}

/* A lease in the units it is worth reading in: the seconds, and the same in
*  days, hours and minutes where it is a minute or more -- the boot's line
*  as the shell printed it before v0.9, "lease 86400 s (1 d)". */
static void netcfg_duration(uint32_t seconds)
{
	uint32_t days;
	uint32_t hours;
	uint32_t minutes;
	int written;

	if (seconds == (uint32_t)NETCFG_LEASE_FOREVER)
	{
		printf("infinite");
		return;
	}

	printf("%u s", seconds);
	if (seconds < 60) return;

	days = seconds / 86400;
	hours = (seconds / 3600) % 24;
	minutes = (seconds / 60) % 60;

	printf(" (");
	written = 0;
	if (days > 0)
	{
		printf("%u d", days);
		written = 1;
	}
	if (hours > 0)
	{
		if (written) printf(" ");
		printf("%u h", hours);
		written = 1;
	}
	if (minutes > 0)
	{
		if (written) printf(" ");
		printf("%u min", minutes);
	}
	printf(")");
}

/* Blocks until the stack has processed a frame or ms are up. seen is
*  net_rx_packets() read right after the caller's drain; if it moved since,
*  a frame came in during the turn and the caller must look again rather
*  than wait for a wake that was already spent. */
static void netcfg_wait_turn(uint32_t seen, int ms)
{
	unsigned long flags;

	flags = netcfg_irq_save();
	if (net_rx_packets() == seen)
		task_wait(net_wait_channel(), ms);
	netcfg_irq_restore(flags);
}

/* Drives the exchange under way until it ends, BOUND or FAILED (IDLE when
*  "ifconfig" abandoned it). Drain, look, poll, wait. A program asking
*  meanwhile restarts the client under the lock; the loop simply drives the
*  new exchange, and *gen is moved on to the count it saw last, so that the
*  caller can tell the result belongs to somebody who will report it. */
static int netcfg_drive(int *gen)
{
	uint32_t seen;
	int state;

	for (;;)
	{
		net_queue_drain();
		seen = net_rx_packets();

		net_lock();
		*gen = netcfg_asks;
		state = dhcp_poll();
		net_unlock();

		if (state != DHCP_STATE_DISCOVER && state != DHCP_STATE_REQUEST)
			return state;

		netcfg_wait_turn(seen, NETCFG_POLL);
	}
}

/* The lease, obtained at boot and kept. A task of its own because an
*  exchange is a conversation with something outside the machine -- a few
*  milliseconds on QEMU, fifteen seconds to give up on a network without a
*  server -- and nothing about the rest of the boot depends on which. */
static void netcfg_dhcp_task(void)
{
	char ip_text[NETCFG_IP_TEXT];
	char server_text[NETCFG_IP_TEXT];
	unsigned long flags;
	uint32_t told_ip;
	uint32_t expires;
	uint32_t due;
	uint32_t t1;
	int32_t left;
	int gen;
	int before;
	int state;
	int asked;
	int idle;
	int held;
	int told_bad;
	int retry;

	gen = netcfg_asks;
	due = (uint32_t)timer_get_ticks();
	expires = 0;
	told_ip = 0;
	told_bad = 0;
	held = 0;
	idle = (netcfg_cfg != TOS_KI_NET_DHCP);
	retry = NETCFG_RETRY_FIRST;

	for (;;)
	{
		/* Asleep until the next exchange is due or a program asks. Idle,
		*  only the ask can end it. Unsigned differences read as signed, so
		*  the clock's wrap is a moment like any other. */
		flags = netcfg_irq_save();
		while (gen == netcfg_asks)
		{
			left = NETCFG_NAP;
			if (!idle) left = (int32_t)(due - (uint32_t)timer_get_ticks());
			if (left <= 0) break;
			if (left > NETCFG_NAP) left = NETCFG_NAP;
			task_wait((const void *)&netcfg_asks, (int)left);
		}
		netcfg_irq_restore(flags);

		before = gen;
		if (gen != netcfg_asks)
		{
			/* netcfg_dhcp_now() has started it already. */
			state = netcfg_drive(&gen);
		}
		else
		{
			/* Due. Started under the lock, and not at all while the
			*  interface carries an address typed by hand. */
			net_lock();
			state = DHCP_STATE_IDLE;
			if (netcfg_cfg == TOS_KI_NET_DHCP)
				state = (dhcp_start() == 0) ? DHCP_STATE_DISCOVER
				                            : DHCP_STATE_FAILED;
			net_unlock();

			if (state == DHCP_STATE_DISCOVER) state = netcfg_drive(&gen);
		}

		/* An exchange a program asked for is the program's to report, and
		*  one asked for after the last look is still to be driven. */
		asked = (gen != before);
		if (gen != netcfg_asks) continue;

		idle = (state == DHCP_STATE_IDLE || netcfg_cfg != TOS_KI_NET_DHCP);
		if (idle) continue;

		if (state == DHCP_STATE_BOUND)
		{
			if (!asked && (told_bad || net_ip() != told_ip))
			{
				netcfg_ip_text(net_ip(), ip_text);
				netcfg_ip_text(dhcp_server(), server_text);
				printf("DHCP: %s from %s, lease ", ip_text, server_text);
				netcfg_duration(dhcp_lease_seconds());
				printf("\n");
			}
			told_ip = net_ip();
			told_bad = 0;
			retry = NETCFG_RETRY_FIRST;

			t1 = dhcp_lease_seconds();
			idle = (t1 == 0 || t1 == (uint32_t)NETCFG_LEASE_FOREVER);
			held = !idle;
			expires = dhcp_lease_expires();

			t1 /= 2;
			if (t1 < NETCFG_T1_MIN) t1 = NETCFG_T1_MIN;
			if (t1 > NETCFG_T1_MAX) t1 = NETCFG_T1_MAX;
			due = (uint32_t)timer_get_ticks() + t1 * 1000;
			continue;
		}

		if (held && (int32_t)(expires - (uint32_t)timer_get_ticks()) > 0)
		{
			due = (uint32_t)timer_get_ticks() + NETCFG_RENEW_RETRY;
			continue;
		}

		due = (uint32_t)timer_get_ticks() + (uint32_t)retry;
		retry *= 2;
		if (retry > NETCFG_RETRY_MAX) retry = NETCFG_RETRY_MAX;

		if (!asked && !told_bad)
		{
			if (held)
			{
				netcfg_ip_text(net_ip(), ip_text);
				printf("DHCP: lease on %s ran out, %s -- retrying\n",
				       ip_text, dhcp_last_error());
			}
			else
			{
				printf("DHCP: %s, retrying -- or \"dhcp\" now, "
				       "or \"ifconfig\" by hand\n", dhcp_last_error());
			}
		}
		told_bad = 1;
		held = 0;
	}
}

int netcfg_dhcp_now(void)
{
	int rc;

	if (!net_up()) return -TOS_ENXIO;
	if (netcfg_task_pid < 0) return -TOS_EAGAIN;

	net_lock();
	rc = dhcp_start();
	if (rc == 0)
	{
		netcfg_cfg = TOS_KI_NET_DHCP;
		netcfg_asks++;
	}
	net_unlock();

	if (rc != 0) return -TOS_EIO;

	task_wake((const void *)&netcfg_asks);
	return 0;
}

/* A netmask is a run of ones followed by a run of zeroes. Worth checking,
*  because 255.0.255.0 does not fail loudly later: it makes "is this on my
*  subnet" answer nonsense, and packets go to the wrong next hop. */
static int netcfg_mask_ok(uint32_t mask)
{
	return (~mask & (~mask + (uint32_t)1)) == 0;
}

int netcfg_set(uint32_t config, uint32_t ip, uint32_t mask, uint32_t gateway,
               uint32_t dns)
{
	if (!net_up()) return -TOS_ENXIO;

	switch (config)
	{
	case TOS_KI_NET_STATIC:
		if (ip == 0 || !netcfg_mask_ok(mask)) return -TOS_EINVAL;
		/* dns 0 keeps the server in use, as the ABI says -- the hand-set
		*  one, or the lease's, which would otherwise go with the lease. */
		netcfg_apply(ip, mask, gateway, dns != 0 ? dns : dns_server());
		break;

	case TOS_KI_NET_OFF:
		/* Abandoned first and under the lock: an ACK landing after this
		*  would put a leased address straight back. */
		net_lock();
		dhcp_stop();
		net_configure(0, 0, 0);
		netcfg_cfg = TOS_KI_NET_OFF;
		net_unlock();
		break;

	case TOS_KI_NET_DHCP:
		if (dns != 0) dns_set_server(dns);
		return netcfg_dhcp_now();

	default:
		return -TOS_EINVAL;
	}

	/* The task finds the new configuration and goes quiet. */
	task_wake((const void *)&netcfg_asks);
	return 0;
}

void netcfg_apply(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns)
{
	/* A renewal in flight is abandoned under the same lock that sets the
	*  typed numbers, so no lease can land between the two and claim them. */
	net_lock();
	dhcp_stop();
	net_configure(ip, mask, gateway);
	netcfg_cfg = TOS_KI_NET_STATIC;
	net_unlock();
	dns_set_server(dns);
}

/* Starts the task. No card, no task: nothing could ever be asked. A task
*  that cannot be had is said once -- the machine still works, it only has
*  to be configured by hand. */
static void netcfg_start_task(void)
{
	int pid;

	pid = taskmgr_add_task(netcfg_dhcp_task, "DHCP", TASK_PRIORITY_LOW);
	if (pid < 0)
	{
		printf("DHCP: no task to ask with -- \"ifconfig\" sets the address by hand\n");
		return;
	}
	netcfg_task_pid = pid;
	taskmgr_task_start(pid);
}

void netcfg_boot(void)
{
	uint32_t ip, mask, gateway, dns;

	if (!net_up()) return;

	switch (config_net_mode())
	{
	case CONFIG_NET_STATIC:
		config_net_static(&ip, &mask, &gateway, &dns);
		/* A missing netmask line leaves 0, which would put every
		*  address on the link and never use the gateway; 255.0.255.0
		*  answers "on my subnet" with nonsense. Either way the file is
		*  not followed, and DHCP is asked as for no network line. */
		if (mask == 0 || !netcfg_mask_ok(mask))
		{
			printf("Network: /ETC/SYSTEM.CFG has no usable netmask -- asking DHCP instead\n");
			netcfg_cfg = TOS_KI_NET_DHCP;
			break;
		}
		netcfg_apply(ip, mask, gateway, dns);
		printf("Network: static, as /ETC/SYSTEM.CFG says\n");
		break;

	case CONFIG_NET_OFF:
		netcfg_cfg = TOS_KI_NET_OFF;
		printf("Network: off, as /ETC/SYSTEM.CFG says -- \"dhcp\" asks by hand\n");
		break;

	default:
		netcfg_cfg = TOS_KI_NET_DHCP;
		break;
	}

	/* Started whatever the file says: it is also what drives an exchange
	*  "dhcp" asks for later. Like every start on the boot path it is held
	*  until taskmgr_boot_complete(). */
	netcfg_start_task();
}
