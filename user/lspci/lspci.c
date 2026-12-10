/* TomatOS - lspci: what the PCI enumeration found
*  Desc: One row per function from kinfo(TOS_KI_PCI).
*
*  The first command to type on a new machine: it says what the kernel saw
*  before any driver had a say, so a card that does not work is either not
*  in this list (the bus never showed it) or in it with no driver (the
*  kernel drives an Intel e1000 or an RTL8139 network card and UHCI USB,
*  nothing else).
*/
#include <stdio.h>
#include <tomatos/sys.h>

/* The classes a machine this kernel boots on shows; anything else is
*  printed as its number. */
static const char *class_name(uint8_t cls, uint8_t sub, uint8_t prog_if)
{
	switch (cls)
	{
	case 0x01: return sub == 0x01 ? "IDE controller"
	                : sub == 0x06 ? "SATA controller" : "storage";
	case 0x02: return "network";
	case 0x03: return "display";
	case 0x04: return "multimedia";
	case 0x05: return "memory";
	case 0x06: return sub == 0x00 ? "host bridge"
	                : sub == 0x01 ? "ISA bridge"
	                : sub == 0x04 ? "PCI bridge" : "bridge";
	case 0x0C:
		if (sub != 0x03) return "serial bus";
		switch (prog_if)
		{
		case 0x00: return "USB UHCI";
		case 0x10: return "USB OHCI";
		case 0x20: return "USB EHCI";
		case 0x30: return "USB xHCI";
		default:   return "USB";
		}
	default:   return "";
	}
}

int main(int argc, char **argv)
{
	tos_ki_pci p;
	uint32_t i;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: lspci\n");
		iprintf("          list the devices the PCI enumeration found\n");
		return 2;
	}

	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_PCI, i, &p, sizeof(p));
		if (rc < 0) break;
		if (i == 0)
			iprintf("%-8s %-9s %-8s %-4s %s\n", "Slot", "ID", "Class", "IRQ",
			        "Kind");
		iprintf("%02x:%02x.%x  %04x:%04x %02x:%02x:%02x ", p.bus, p.dev,
		        p.func, p.vendor, p.device, p.class_code, p.subclass, p.prog_if);
		if (p.irq != 0 && p.irq != 0xFF) iprintf("%-4u ", p.irq);
		else                             iprintf("%-4s ", "-");
		iprintf("%s\n", class_name(p.class_code, p.subclass, p.prog_if));
	}

	if (rc != -TOS_ENOENT)
	{
		iprintf("lspci: the kernel does not say (%d).\n", rc);
		return 1;
	}
	if (i == 0) iprintf("lspci: no device on the bus answered.\n");
	return 0;
}
