/* TomatOS - lsusb: the USB controllers and what is plugged into them
*  Desc: kinfo(TOS_KI_USB_HC) for the controllers, kinfo(TOS_KI_USB_DEV)
*        for the devices.
*
*  Every host controller on the bus is listed, driven or not, because the
*  question lsusb is typed for is usually "why does my stick not show up",
*  and the answer is most often a controller the kernel has no driver for:
*  it drives UHCI only, and a machine whose ports sit on EHCI or xHCI shows
*  its devices to the BIOS and not to TomatOS. That is also why a machine
*  booted from such a stick runs on the boot RAM disk (df).
*/
#include <stdio.h>
#include <tomatos/sys.h>

static const char *hc_kind(uint32_t type)
{
	switch (type)
	{
	case TOS_KI_USB_UHCI: return "UHCI";
	case TOS_KI_USB_OHCI: return "OHCI";
	case TOS_KI_USB_EHCI: return "EHCI";
	case TOS_KI_USB_XHCI: return "xHCI";
	default:              return "?";
	}
}

static const char *speed(uint8_t s)
{
	switch (s)
	{
	case 0:  return "full";
	case 1:  return "low";
	case 2:  return "high";
	default: return "super";
	}
}

int main(int argc, char **argv)
{
	tos_ki_usb_hc h;
	tos_ki_usb_dev d;
	uint32_t i;
	int driven;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: lsusb\n");
		iprintf("          show the USB controllers and the devices on them\n");
		return 2;
	}

	iprintf("Controllers:\n");
	driven = 0;
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_USB_HC, i, &h, sizeof(h));
		if (rc < 0) break;
		iprintf("  hc%lu  %02x:%02x.%x  %-4s  ", (unsigned long)i, h.bus, h.dev,
		        h.func, hc_kind(h.type));
		if (h.driven)
		{
			driven++;
			iprintf("driven, %lu root ports\n", (unsigned long)h.ports);
		}
		else
			iprintf("no driver -- its devices are not seen\n");
	}
	if (rc == -TOS_ENOSYS)
	{
		iprintf("  this kernel does not say.\n");
		return 1;
	}
	if (i == 0) iprintf("  none on the bus\n");

	iprintf("Devices:\n");
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_USB_DEV, i, &d, sizeof(d));
		if (rc < 0) break;
		iprintf("  hc%lu port %lu  addr %-3lu %04x:%04x  %02x:%02x:%02x  %-5s %s\n",
		        (unsigned long)d.hc, (unsigned long)d.port,
		        (unsigned long)d.address, d.vendor, d.product, d.class_code,
		        d.subclass, d.protocol, speed(d.speed),
		        d.driver[0] ? d.driver : "(no driver)");
	}
	if (i == 0)
		iprintf("  none%s\n", driven ? "" : " -- no controller is driven");
	return 0;
}
