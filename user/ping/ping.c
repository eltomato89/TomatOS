/* TomatOS - ping: is that host there, and how far away
*  Desc: Echo requests through icmp_echo(), one at a time.
*
*      ping HOST          four requests
*      ping -c N HOST     N of them
*
*  HOST is an address or a name; a name is looked up first. Every request is
*  one call to icmp_echo(), which sends it, resolves the MAC on the way if
*  the ARP cache does not know it yet, and waits up to a second for the
*  reply -- the loop the kernel shell's "ping" ran in itself until v0.9.
*
*  CTRL+C ends it. The shell kills the program while it is waiting in the
*  kernel; nothing is held across that wait, so nothing is left behind, and
*  the statistics of a run cut short are simply not printed -- the lines
*  above them already say what came back.
*
*  The identifier is made of the pid and a random number, so a reply to
*  somebody else's ping, or a late one to an earlier run of this one, is
*  never counted: the kernel's mailbox matches identifier and sequence.
*/
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <tomatos/sys.h>

#define PING_COUNT     4
#define PING_COUNT_MAX 1000
#define PING_WAIT_MS   1000
#define PING_GAP_MS    500

static void ip_text(uint32_t host, char *out)
{
	siprintf(out, "%lu.%lu.%lu.%lu", (unsigned long)(host >> 24),
	        (unsigned long)((host >> 16) & 0xFF),
	        (unsigned long)((host >> 8) & 0xFF), (unsigned long)(host & 0xFF));
}

static void usage(void)
{
	iprintf("Syntax: ping [-c N] HOST\n");
	iprintf("          send echo requests and time the replies\n");
	iprintf("  -c N    send N requests rather than %d\n", PING_COUNT);
	iprintf("  HOST    an address, ping 10.0.2.2, or a name to look up first\n");
}

static void nap(long ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000;
	nanosleep(&ts, 0);
}

int main(int argc, char **argv)
{
	tos_icmp_echo e;
	struct in_addr a;
	const char *host;
	char text[16];
	uint32_t dst;
	uint32_t netaddr;
	uint16_t id;
	unsigned long best;
	unsigned long worst;
	unsigned long total;
	unsigned long ms;
	int count;
	int received;
	int rc;
	int i;

	count = PING_COUNT;
	host = 0;
	for (i = 1; i < argc; i++)
	{
		if (strcmp(argv[i], "-c") == 0 && i + 1 < argc)
		{
			count = atoi(argv[++i]);
			if (count < 1 || count > PING_COUNT_MAX)
			{
				iprintf("ping: -c takes 1 to %d.\n", PING_COUNT_MAX);
				return 2;
			}
		}
		else if (host == 0 && argv[i][0] != '-')
			host = argv[i];
		else
		{
			usage();
			return 2;
		}
	}
	if (host == 0)
	{
		usage();
		return 2;
	}

	if (inet_pton(AF_INET, host, &a) == 1)
		dst = ntohl(a.s_addr);
	else
	{
		iprintf("ping: looking up %s ...\n", host);
		rc = tos_resolve4(host, &netaddr);
		if (rc < 0)
		{
			iprintf("ping: %s could not be looked up (%d) -- \"nslookup %s\"\n"
			       "      says more.\n", host, rc, host);
			return 1;
		}
		dst = ntohl(netaddr);
	}
	ip_text(dst, text);

	if (tos_getrandom(&id, sizeof(id)) != (int)sizeof(id)) id = 0;
	id = (uint16_t)(id ^ (uint16_t)(getpid() << 8));

	iprintf("PING %s (%s): %d request%s, %d ms for each reply.\n", host, text,
	       count, count == 1 ? "" : "s", PING_WAIT_MS);

	received = 0;
	best = worst = total = 0;
	for (i = 1; i <= count; i++)
	{
		memset(&e, 0, sizeof(e));
		e.addr = dst;
		e.id = id;
		e.seq = (uint16_t)i;
		e.timeout_ms = PING_WAIT_MS;

		rc = tos_icmp_echo_once(&e);
		if (rc == 0)
		{
			ms = e.rtt_us / 1000;
			ip_text(e.from, text);
			iprintf("  seq %d: reply from %s, %lu ms\n", i, text, ms);
			if (received == 0 || ms < best) best = ms;
			if (ms > worst) worst = ms;
			total += ms;
			received++;
		}
		else if (rc == -TOS_ETIMEDOUT)
			iprintf("  seq %d: no reply within %d ms\n", i, PING_WAIT_MS);
		else if (rc == -TOS_EHOSTUNREACH)
			iprintf("  seq %d: no ARP reply -- unreachable\n", i);
		else if (rc == -TOS_ENXIO)
		{
			iprintf("ping: the interface has no address -- \"ifconfig\" says why.\n");
			return 1;
		}
		else if (rc == -TOS_ENOSYS)
		{
			iprintf("ping: this kernel cannot send an echo request.\n");
			return 1;
		}
		else
			iprintf("  seq %d: failed (%d)\n", i, rc);

		if (i < count) nap(PING_GAP_MS);
	}

	iprintf("  --- %s ping statistics ---\n", host);
	iprintf("  %d sent, %d received, %d%% loss\n", count, received,
	       (count - received) * 100 / count);
	if (received > 0)
		iprintf("  round trip min/avg/max = %lu/%lu/%lu ms\n", best,
		       total / (unsigned long)received, worst);
	return received > 0 ? 0 : 1;
}
