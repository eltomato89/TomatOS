/* TomatOS - ifconfig: the network interface
*  Desc: Shows eth0, and sets how it gets its addresses.
*
*      ifconfig                         show the interface
*      ifconfig IP NETMASK GATEWAY [DNS]
*                                       set the addresses by hand
*      ifconfig dhcp                    ask the network for them again
*      ifconfig off                     take the address away
*
*  Until v0.9 this was netconfig() in the kernel shell. It is a program now,
*  and it reads what the shell used to look at directly through kinfo():
*  TOS_KI_NETIF for the interface, TOS_KI_DHCP for the lease. A change goes
*  through kctl(TOS_KC_NET_SET), which is netcfg_set() in src/net/netcfg.c
*  -- the same function the boot uses for "network = static" in
*  /ETC/SYSTEM.CFG, so a change made here and one made by the file cannot
*  disagree about what "static" means. A change holds until the next boot;
*  making it permanent is the settings file's job.
*
*  The receive queue ("ifconfig -q") did not move: it was a view of the
*  driver's ring for debugging the interrupt path, and no record carries it.
*/
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

/* Exit statuses: 0 done, 1 the kernel refused, 2 the command line. */
#define IFC_OK      0
#define IFC_FAILED  1
#define IFC_USAGE   2

#define IFC_FOREVER 0xFFFFFFFFu

static void ip_text(uint32_t host, char *out)
{
	siprintf(out, "%lu.%lu.%lu.%lu", (unsigned long)(host >> 24),
	        (unsigned long)((host >> 16) & 0xFF),
	        (unsigned long)((host >> 8) & 0xFF), (unsigned long)(host & 0xFF));
}

/* "a.b.c.d" into host order; 0 when it is not one. */
static int ip_parse(const char *text, uint32_t *out)
{
	struct in_addr a;

	if (inet_pton(AF_INET, text, &a) != 1) return 0;
	*out = ntohl(a.s_addr);
	return 1;
}

static void usage(void)
{
	iprintf("Syntax: ifconfig [IP NETMASK GATEWAY [DNS] | dhcp | off]\n");
	iprintf("          show the interface, its addresses and counters\n");
	iprintf("  IP ...  set them by hand, for example\n");
	iprintf("          ifconfig 10.0.2.15 255.255.255.0 10.0.2.2\n");
	iprintf("  dhcp    ask the network for them again\n");
	iprintf("  off     take the address away\n");
	iprintf("  Holds until the next boot; /ETC/SYSTEM.CFG has the default.\n");
}

/* A number of seconds in the units it is worth reading in. */
static void duration(uint32_t s)
{
	if (s == IFC_FOREVER) { iprintf("forever"); return; }
	if (s >= 86400)      iprintf("%lu d %lu h", (unsigned long)(s / 86400),
	                            (unsigned long)(s / 3600 % 24));
	else if (s >= 3600)  iprintf("%lu h %lu min", (unsigned long)(s / 3600),
	                            (unsigned long)(s / 60 % 60));
	else if (s >= 60)    iprintf("%lu min", (unsigned long)(s / 60));
	else                 iprintf("%lu s", (unsigned long)s);
}

static void row(const char *label, uint32_t ip)
{
	char text[16];

	if (ip == 0) { iprintf("  %-10s none\n", label); return; }
	ip_text(ip, text);
	iprintf("  %-10s %s\n", label, text);
}

static int show(void)
{
	tos_ki_netif n;
	tos_ki_dhcp d;
	int rc;

	rc = tos_kinfo(TOS_KI_NETIF, 0, &n, sizeof(n));
	if (rc == -TOS_ENOENT)
	{
		iprintf("ifconfig: no network card is driven -- \"lspci\" shows what\n");
		iprintf("          the bus has (the kernel drives an RTL8139, 10ec:8139).\n");
		return IFC_FAILED;
	}
	if (rc < 0)
	{
		iprintf("ifconfig: the kernel does not say (%d).\n", rc);
		return IFC_FAILED;
	}

	iprintf("%s  %s  %02x:%02x:%02x:%02x:%02x:%02x  %s\n", n.name, n.card,
	       n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5],
	       (n.flags & TOS_NET_UP) ? "up" : "down");
	row("address", n.ip);
	row("netmask", n.ip ? n.mask : 0);
	row("gateway", n.gateway);
	row("dns", n.dns);

	iprintf("  %-10s ", "config");
	switch (n.config)
	{
	case TOS_KI_NET_STATIC:
		iprintf("static, set by hand or by /ETC/SYSTEM.CFG\n");
		break;
	case TOS_KI_NET_OFF:
		iprintf("off -- \"ifconfig dhcp\" or \"dhcp\" asks for an address\n");
		break;
	default:
		iprintf("dhcp");
		if (tos_kinfo(TOS_KI_DHCP, 0, &d, sizeof(d)) >= 0)
		{
			if (d.state == TOS_KI_DHCP_BOUND && d.lease_s != 0)
			{
				iprintf(", lease ");
				duration(d.lease_s);
				if (d.lease_s != IFC_FOREVER)
				{
					iprintf(", ");
					duration(d.remaining_s);
					iprintf(" left");
				}
			}
			else if (d.state == TOS_KI_DHCP_ASKING)
				iprintf(", asking");
			else if (d.state == TOS_KI_DHCP_FAILED)
				iprintf(", no server answered yet");
		}
		iprintf("\n");
		break;
	}

	iprintf("  %-10s rx %lu (%lu dropped), tx %lu, mtu %lu\n", "packets",
	       (unsigned long)n.rx_packets, (unsigned long)n.rx_dropped,
	       (unsigned long)n.tx_packets, (unsigned long)n.mtu);
	return IFC_OK;
}

static int set(const tos_kc_net *net)
{
	int rc;

	rc = tos_kctl(TOS_KC_NET_SET, net, sizeof(*net));
	if (rc == 0) return show();

	if (rc == -TOS_EINVAL)
		iprintf("ifconfig: refused -- the address is 0 or the netmask is not\n"
		       "          a run of ones followed by zeroes.\n");
	else if (rc == -TOS_ENXIO)
		iprintf("ifconfig: no network card is driven.\n");
	else if (rc == -TOS_ENOSYS)
		iprintf("ifconfig: this kernel cannot change the network.\n");
	else
		iprintf("ifconfig: the kernel refused (%d).\n", rc);
	return IFC_FAILED;
}

int main(int argc, char **argv)
{
	tos_kc_net net;
	const char *what[4] = { "address", "netmask", "gateway", "DNS server" };
	uint32_t v[4];
	int i;

	memset(&net, 0, sizeof(net));

	if (argc == 1) return show();

	if (argc == 2 && strcmp(argv[1], "dhcp") == 0)
	{
		net.config = TOS_KI_NET_DHCP;
		return set(&net);
	}
	if (argc == 2 && strcmp(argv[1], "off") == 0)
	{
		net.config = TOS_KI_NET_OFF;
		return set(&net);
	}
	if (argc != 4 && argc != 5)
	{
		usage();
		return IFC_USAGE;
	}

	v[3] = 0;
	for (i = 1; i < argc; i++)
	{
		if (!ip_parse(argv[i], &v[i - 1]))
		{
			iprintf("ifconfig: %s is not a valid %s.\n", argv[i], what[i - 1]);
			return IFC_USAGE;
		}
	}

	net.config = TOS_KI_NET_STATIC;
	net.ip = v[0];
	net.mask = v[1];
	net.gateway = v[2];
	net.dns = v[3];
	return set(&net);
}
