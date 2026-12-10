/* TomatOS - arp: which addresses have been resolved to a MAC
*  Desc: The ARP cache, one row per entry, from kinfo(TOS_KI_ARP).
*
*  The cache is what makes the first packet to an address slow and every
*  later one fast, and it is the first place to look when one host on the
*  link answers and another does not: an address that never shows up here
*  never answered the question "who has". Until v0.9 the kernel shell's
*  "arp" printed it; this is the same table, read one record per call.
*/
#include <stdio.h>
#include <tomatos/sys.h>

int main(int argc, char **argv)
{
	tos_ki_arp a;
	char ip[16];
	uint32_t i;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: arp\n");
		iprintf("          show which addresses have been resolved to a MAC\n");
		return 2;
	}

	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_ARP, i, &a, sizeof(a));
		if (rc < 0) break;

		if (i == 0) iprintf("  %-16s %s\n", "Address", "Hardware address");
		siprintf(ip, "%lu.%lu.%lu.%lu", (unsigned long)(a.ip >> 24),
		        (unsigned long)((a.ip >> 16) & 0xFF),
		        (unsigned long)((a.ip >> 8) & 0xFF),
		        (unsigned long)(a.ip & 0xFF));
		iprintf("  %-16s %02x:%02x:%02x:%02x:%02x:%02x\n", ip, a.mac[0],
		       a.mac[1], a.mac[2], a.mac[3], a.mac[4], a.mac[5]);
	}

	if (rc != -TOS_ENOENT)
	{
		iprintf("arp: the kernel does not say (%d).\n", rc);
		return 1;
	}
	if (i == 0)
		iprintf("arp: the cache is empty -- nothing has been sent on the link yet.\n");
	else
		iprintf("  %lu entr%s.\n", (unsigned long)i, i == 1 ? "y" : "ies");
	return 0;
}
