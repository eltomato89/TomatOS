/* TomatOS - how the network gets its addresses
*  Desc: netcfg.h. At boot it does what /ETC/SYSTEM.CFG's "network" says:
*        "dhcp" (the default) starts the task that asks for a lease, which
*        still lives with the shell's "dhcp" in main.c because the two share
*        one client and a rule about who wins (see net_dhcp_task()); "static"
*        sets the four addresses from the file; "off" leaves the interface
*        without an address. kctl() will set them later through
*        netcfg_apply() as well, so that a program changes the network the
*        same way the boot does.
*/
#include <system.h>
#include <stdio.h>
#include <net.h>
#include <dns.h>
#include <config.h>
#include <netcfg.h>

void netcfg_apply(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns)
{
	net_lock();
	net_configure(ip, mask, gateway);
	net_unlock();
	dns_set_server(dns);
}

void netcfg_boot(void)
{
	uint32_t ip, mask, gateway, dns;

	if (!net_up()) return;

	switch (config_net_mode())
	{
	case CONFIG_NET_STATIC:
		config_net_static(&ip, &mask, &gateway, &dns);
		netcfg_apply(ip, mask, gateway, dns);
		printf("Network: static, as /ETC/SYSTEM.CFG says\n");
		break;

	case CONFIG_NET_OFF:
		printf("Network: off, as /ETC/SYSTEM.CFG says -- \"dhcp\" asks by hand\n");
		break;

	default:
		net_dhcp_boot();
		break;
	}
}
