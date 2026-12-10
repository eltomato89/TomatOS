/* TomatOS - what the kernel knows, and changing what it does
*  Desc: kinfo(), kctl() and icmp_echo(), as abi.h describes them.
*
*  THE STUBS. Phase 0 of v0.9 fixed the numbers and the record layouts so
*  that the programs that replace the kernel shell's commands ("ps", "df",
*  "ifconfig" ...) and the settings program can be written against them
*  before the kernel side exists. Until then every call answers
*  -TOS_ENOSYS, which the programs print as "not available yet" rather
*  than failing on. Stream A fills in kinfo() for kinds 1 to 14, kctl()
*  for the network and reboot, and icmp_echo(); stream D kinfo(SYSTEM) and
*  the settings in kctl().
*
*  Every record is at most TOS_KINFO_MAX bytes and is built on the kernel
*  stack, which is 4 KiB per task; the checks below keep it that way.
*/
#include <system.h>
#include <sysimpl.h>
#include <tomatos/abi.h>

#define KINFO_FITS(t) typedef char kinfo_fits_##t[(sizeof(t) <= TOS_KINFO_MAX) ? 1 : -1]

KINFO_FITS(tos_ki_task);
KINFO_FITS(tos_ki_mem);
KINFO_FITS(tos_ki_block);
KINFO_FITS(tos_ki_pci);
KINFO_FITS(tos_ki_usb_hc);
KINFO_FITS(tos_ki_usb_dev);
KINFO_FITS(tos_ki_netif);
KINFO_FITS(tos_ki_netstat);
KINFO_FITS(tos_ki_arp);
KINFO_FITS(tos_ki_tcp);
KINFO_FITS(tos_ki_dns);
KINFO_FITS(tos_ki_dhcp);
KINFO_FITS(tos_ki_mouse);
KINFO_FITS(tos_ki_fb);
KINFO_FITS(tos_ki_system);

/* kinfo(kind, index, buf, len) -> bytes copied */
int sys_kinfo(struct regs *r)
{
	(void)r;
	return -TOS_ENOSYS;
}

/* kctl(op, arg, len) */
int sys_kctl(struct regs *r)
{
	(void)r;
	return -TOS_ENOSYS;
}

/* icmp_echo(tos_icmp_echo *) */
int sys_icmp_echo(struct regs *r)
{
	(void)r;
	return -TOS_ENOSYS;
}
