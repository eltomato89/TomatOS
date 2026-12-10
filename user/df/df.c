/* TomatOS - df: the mounted volume, and the disks underneath it
*  Desc: fsinfo() for the volume, kinfo(TOS_KI_BLOCK) for the devices and
*        kinfo(TOS_KI_MEM) for the boot RAM disk.
*
*  df is the command one runs when something does not work, so it prints
*  both halves even when the upper one is missing: a volume that is not
*  mounted still leaves the question of which disks the drivers found.
*
*  THE BOOT RAM DISK. A machine whose boot medium the kernel cannot read --
*  a USB stick on xHCI -- runs on ram0, the copy stage 2 loaded into memory
*  (src/fs/ramdisk.c). Everything works on it, and nothing written to it
*  survives a reboot. That is the one fact about this machine a user must
*  not find out by losing a file, so df says it on the device's own line.
*/
#include <stdio.h>
#include <string.h>
#include <tomatos/sys.h>

static void kib(uint32_t k)
{
	if (k >= 10 * 1024)
		iprintf("%7lu MiB", (unsigned long)(k / 1024));
	else
		iprintf("%7lu KiB", (unsigned long)k);
}

int main(int argc, char **argv)
{
	tos_fsinfo f;
	tos_ki_block b;
	tos_ki_mem m;
	const char *on;
	uint32_t i;
	int ram;
	int rc;

	(void)argv;
	if (argc > 1)
	{
		iprintf("Syntax: df\n");
		iprintf("          show the mounted volume and the disks the drivers found\n");
		return 2;
	}

	/* Which device the volume is on, named the way the boot names it. */
	on = "?";
	ram = 0;
	for (i = 0; tos_kinfo(TOS_KI_BLOCK, i, &b, sizeof(b)) >= 0; i++)
	{
		if (b.flags & TOS_KI_BLK_MOUNTED)
		{
			static char name[sizeof(b.name)];
			memcpy(name, b.name, sizeof(name));
			name[sizeof(name) - 1] = '\0';
			on = name;
			ram = (b.flags & TOS_KI_BLK_RAM) != 0;
		}
	}

	rc = tos_fsinfo_get(&f);
	if (rc < 0 || f.type[0] == '\0')
	{
		iprintf("Filesystem: nothing is mounted -- no path can be read.\n");
	}
	else
	{
		iprintf("Filesystem: %s on %s", f.type, on);
		if (f.label[0] != '\0') iprintf(", label %s", f.label);
		iprintf("\n");
		iprintf("  size "); kib(f.total_kib);
		iprintf("   used "); kib(f.total_kib - f.free_kib);
		iprintf("   free "); kib(f.free_kib);
		iprintf("   cluster %lu bytes\n", (unsigned long)f.cluster_bytes);
		if (ram)
			iprintf("  This is the boot RAM disk: changes are lost at reboot.\n");
	}

	iprintf("\nDevices:\n");
	for (i = 0; ; i++)
	{
		rc = tos_kinfo(TOS_KI_BLOCK, i, &b, sizeof(b));
		if (rc < 0) break;

		iprintf("  %-5s", b.name);
		kib(b.sectors / 2);
		iprintf("  %-28s", b.model);
		if (b.flags & TOS_KI_BLK_MOUNTED) iprintf(" mounted");
		if (b.flags & TOS_KI_BLK_RAM)
		{
			iprintf(" -- changes are lost at reboot");
			if (tos_kinfo(TOS_KI_MEM, 0, &m, sizeof(m)) >= 0 && m.overlay_kib)
				iprintf(" (%lu KiB written)", (unsigned long)m.overlay_kib);
		}
		iprintf("\n");
	}

	if (rc == -TOS_ENOSYS)
	{
		iprintf("  this kernel does not list its devices.\n");
		return 1;
	}
	if (i == 0)
		iprintf("  none -- booting without a disk is a normal case here.\n");
	return 0;
}
