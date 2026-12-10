/* TomatOS - nslookup: a name into an address, and the cache of answers
*  Desc: The kernel's resolver, asked through resolve4(), and its cache,
*        read through kinfo(TOS_KI_DNS).
*
*      nslookup           the server and the cached answers
*      nslookup NAME      the address of NAME
*      nslookup -f        forget every cached answer
*
*  The resolver asks for A records only, name to address. An argument that
*  is already an address is therefore refused rather than sent: the server
*  would answer that there is no such name, which reads like a broken
*  network when it is only the wrong question.
*/
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <tomatos/sys.h>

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

static void server(void)
{
	tos_ki_netif n;
	char text[16];

	if (tos_kinfo(TOS_KI_NETIF, 0, &n, sizeof(n)) < 0 || n.dns == 0)
	{
		iprintf("Server:  none -- \"dhcp\" asks for one, \"ifconfig\" sets one\n");
		return;
	}
	ip_text(n.dns, text);
	iprintf("Server:  %s\n", text);
}

static int cache(void)
{
	tos_ki_dns d;
	char text[16];
	uint32_t i;
	int rc;

	server();
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_DNS, i, &d, sizeof(d));
		if (rc < 0) break;
		if (i == 0) iprintf("  %-32s %-16s %s\n", "Name", "Address", "TTL left");
		ip_text(d.addr, text);
		iprintf("  %-32s %-16s %lu s\n", d.name, text, (unsigned long)d.ttl_s);
	}
	if (i == 0) iprintf("Cache:   empty\n");
	return 0;
}

static void usage(void)
{
	iprintf("Syntax: nslookup [NAME | -f]\n");
	iprintf("          alone, show the server and the cached answers\n");
	iprintf("  NAME    ask the server for the address of NAME\n");
	iprintf("  -f      forget every cached answer\n");
}

int main(int argc, char **argv)
{
	struct in_addr a;
	uint32_t addr;
	char text[16];
	long start;
	int rc;

	if (argc == 1) return cache();
	if (argc != 2)
	{
		usage();
		return 2;
	}

	if (strcmp(argv[1], "-f") == 0)
	{
		rc = tos_kctl(TOS_KC_DNS_FLUSH, 0, 0);
		if (rc < 0)
		{
			iprintf("nslookup: the cache could not be emptied (%d).\n", rc);
			return 1;
		}
		iprintf("nslookup: the cache is empty; the next lookup asks the server.\n");
		return 0;
	}
	if (argv[1][0] == '-')
	{
		usage();
		return 2;
	}

	if (inet_pton(AF_INET, argv[1], &a) == 1)
	{
		iprintf("nslookup: %s is already an address.\n", argv[1]);
		iprintf("  This resolver asks for names only and has no reverse lookup;\n");
		iprintf("  \"ping %s\" is what an address is for.\n", argv[1]);
		return 1;
	}

	server();
	start = now_ms();
	rc = tos_resolve4(argv[1], &addr);
	if (rc < 0)
	{
		iprintf("nslookup: %s could not be looked up (%d) after %ld ms.\n",
		       argv[1], rc, now_ms() - start);
		return 1;
	}
	ip_text(ntohl(addr), text);
	iprintf("Name:    %s\n", argv[1]);
	iprintf("Address: %s  (%ld ms)\n", text, now_ms() - start);
	return 0;
}
