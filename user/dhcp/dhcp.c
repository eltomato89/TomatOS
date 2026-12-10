/* TomatOS - dhcp: ask the network for an address
*  Desc: Starts a DHCP exchange now and watches it to the end.
*
*      dhcp        ask again
*      dhcp -f     the same when the address was set by hand
*
*  The address is asked for at boot without this, by the DHCP task in
*  src/net/netcfg.c, and the task renews the lease at half its length. So
*  by the time anybody types "dhcp" it is usually asking AGAIN: to see the
*  exchange, to renew now, or because the cable went in after the boot.
*
*  Until v0.9 the kernel shell drove the client itself, from its own loop,
*  beside the task, with a rule about which of the two wins. Now the task
*  is the only thing that drives it, and this program asks and watches:
*  kctl(TOS_KC_DHCP) starts the exchange before it returns, so kinfo(DHCP)
*  says ASKING from that moment until the exchange ends, BOUND or FAILED.
*  Watching for "no longer ASKING" therefore cannot mistake an older lease
*  for this one's.
*
*  An address typed with "ifconfig" is the one case that needs -f: a run
*  that succeeds REPLACES numbers somebody chose on purpose.
*
*  Ctrl+C stops the watching, not the exchange: the task finishes it and
*  keeps whatever comes of it. "ifconfig" shows the result later.
*/
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <tomatos/sys.h>

#define DHCP_OK       0
#define DHCP_FAILED   1
#define DHCP_USAGE    2

/* The program's patience, not the client's: dhcp.c gives up on its own
*  after four attempts and fifteen seconds, and that failure says why. This
*  only keeps a client that never concludes from holding the prompt. */
#define DHCP_WAIT_MS  25000
#define DHCP_LOOK_MS     10

#define DHCP_FOREVER  0xFFFFFFFFu

static void ip_text(uint32_t host, char *out)
{
	siprintf(out, "%lu.%lu.%lu.%lu", (unsigned long)(host >> 24),
	        (unsigned long)((host >> 16) & 0xFF),
	        (unsigned long)((host >> 8) & 0xFF), (unsigned long)(host & 0xFF));
}

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void nap(long ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (ms % 1000) * 1000000;
	nanosleep(&ts, 0);
}

static void row(const char *label, uint32_t ip)
{
	char text[16];

	if (ip == 0) { iprintf("  %-12s none offered\n", label); return; }
	ip_text(ip, text);
	iprintf("  %-12s %s\n", label, text);
}

static void usage(void)
{
	iprintf("Syntax: dhcp [-f]\n");
	iprintf("          ask the network for an address, netmask, gateway and\n");
	iprintf("          DNS server. Done at boot by itself; this asks again.\n");
	iprintf("  -f      replace an address set by hand with \"ifconfig\"\n");
}

int main(int argc, char **argv)
{
	tos_ki_netif n;
	tos_ki_dhcp d;
	char text[16];
	long start;
	int force;
	int rc;

	force = (argc == 2 && strcmp(argv[1], "-f") == 0);
	if (argc > 2 || (argc == 2 && !force))
	{
		usage();
		return DHCP_USAGE;
	}

	rc = tos_kinfo(TOS_KI_NETIF, 0, &n, sizeof(n));
	if (rc < 0)
	{
		iprintf("dhcp: no network card is driven -- nothing to ask with.\n");
		return DHCP_FAILED;
	}

	if (n.config == TOS_KI_NET_STATIC && n.ip != 0 && !force)
	{
		ip_text(n.ip, text);
		iprintf("dhcp: the interface has %s, set by hand.\n", text);
		iprintf("      \"dhcp -f\" replaces it with what the network offers.\n");
		iprintf("      Nothing was sent.\n");
		return DHCP_FAILED;
	}

	iprintf("DHCP on %s: asking the network for an address.\n", n.name);
	start = now_ms();

	rc = tos_kctl(TOS_KC_DHCP, 0, 0);
	if (rc < 0)
	{
		iprintf("dhcp: the exchange could not be started (%d).\n", rc);
		return DHCP_FAILED;
	}

	/* Zeroed, so that a kernel that cannot say reads as "off" below. */
	memset(&d, 0, sizeof(d));
	for (;;)
	{
		if (tos_kinfo(TOS_KI_DHCP, 0, &d, sizeof(d)) < 0)
		{
			memset(&d, 0, sizeof(d));
			break;
		}
		if (d.state != TOS_KI_DHCP_ASKING) break;
		if (now_ms() - start >= DHCP_WAIT_MS) break;
		nap(DHCP_LOOK_MS);
	}

	if (d.state == TOS_KI_DHCP_BOUND)
	{
		iprintf("  Bound in %ld ms.\n", now_ms() - start);
		tos_kinfo(TOS_KI_NETIF, 0, &n, sizeof(n));
		row("Address:", n.ip);
		row("Netmask:", n.mask);
		row("Gateway:", n.gateway);
		row("DNS server:", n.dns);
		row("DHCP server:", d.server);
		if (d.lease_s == DHCP_FOREVER)
			iprintf("  %-12s forever\n", "Lease:");
		else
			iprintf("  %-12s %lu s, renewed in the background at half\n",
			       "Lease:", (unsigned long)d.lease_s);
		return DHCP_OK;
	}

	iprintf("dhcp: no address after %ld ms", now_ms() - start);
	if (d.state == TOS_KI_DHCP_ASKING)
		iprintf(" -- the client is still asking; \"ifconfig\" shows\n"
		       "      whether it got one later.\n");
	else
		iprintf(".\n      A network with no DHCP server is not broken, just not\n"
		       "      answering: \"ifconfig IP NETMASK GATEWAY\" sets it by hand.\n");
	return DHCP_FAILED;
}
