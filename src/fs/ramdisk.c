/* TomatOS
*  Desc: The boot RAM disk - the boot volume's copy in memory, as a block device
*
*  ramdisk.h says what the copy is and when it is used. This file is the block
*  device behind "ram0" and the one decision that comes before it: whether a
*  disk the kernel can read is the volume the copy was cut from.
*
*  FOUR KINDS OF SECTOR. The copy covers only part of the volume, and every
*  LBA a filesystem asks for falls into exactly one of these:
*
*    LBA 0               the BPB, at the start of the copy
*    LBA 1 .. R-1        the reserved sectors. On the boot image that is the
*                        boot chain itself; nobody reads it through the
*                        filesystem, and it reads as zeros. Writes are
*                        refused: a FAT driver that wrote there would be
*                        broken, and zeros would hide it.
*    LBA R .. loaded     in the copy, read and written in place
*    beyond              free space when the boot happened. Reads are zeros
*                        until something writes; a write gets a page frame of
*                        its own, eight sectors at a time, found again through
*                        a map with one entry per eight sectors.
*
*  The last kind is what makes the copy a full-size volume while only the
*  used part was loaded: a 32 MB stick costs the megabytes it holds plus
*  whatever is written during the session, not 32 MB of RAM up front.
*
*  WRITES STOP BEFORE MEMORY DOES. A filesystem on a RAM disk can eat every
*  free frame the machine has, and then the next program fails to start for
*  a reason nobody would connect with a copied file. Below RD_RESERVE_FRAMES
*  free frames a write past the copy is refused, which the filesystem reports
*  as a full disk -- the honest description of what happened.
*
*  Notes: No warranty expressed or implied. Use at own risk.
*/

#include <system.h>
#include <stdio.h>
#include <string.h>
#include <mm.h>
#include <vmm.h>
#include <blockdev.h>
#include <ramdisk.h>

#define RD_SECTOR          512u
#define RD_PAGE_SECTORS    8u               /* sectors per overlay frame     */
#define RD_RESERVE_FRAMES  2048u            /* 8 MiB that writes never take  */

/* BPB offsets, FAT12/16 layout. The copy is only ever FAT16 (stage 2 refuses
*  anything else), but GRUB and -initrd do not check, so every field this file
*  relies on is checked once in rd_init(). */
#define BPB_BYTES_PER_SEC  11
#define BPB_RSVD_SECS      14
#define BPB_TOTSEC16       19
#define BPB_TOTSEC32       32
#define BPB_VOLID          39
#define BPB_VOLLAB         43
#define BPB_VOLLAB_LEN     11

static uint32_t  rd_phys;          /* where the module starts, physical     */
static uint32_t  rd_bytes;         /* its length                            */
static uint8_t  *rd_base;          /* the same through the direct mapping   */
static uint32_t  rd_rsvd;          /* reserved sectors of the volume: R     */
static uint32_t  rd_total;         /* sectors the volume says it has        */
static uint32_t  rd_loaded;        /* sectors of the volume in the copy, LBA 0 excluded */
static uint32_t  rd_vol_serial;
static char      rd_vol_label[BPB_VOLLAB_LEN + 1];
static int       rd_have;          /* a usable copy was found               */
static int       rd_reg;           /* registered as BLK_RAM                 */

static uint32_t *rd_overlay;       /* physical frame per 8 sectors, or 0    */
static uint32_t  rd_overlay_pages; /* entries in that map                   */
static uint32_t  rd_overlay_used;  /* frames allocated in it                */

/* "XXXX-XXXX", the way DOS and every system since print a volume serial.
*  The kernel's printf has no field widths, so the digits are made here. */
static void rd_serial_text(uint32_t v, char *out)
{
	const char *hex = "0123456789ABCDEF";
	int i;
	int o = 0;

	for (i = 7; i >= 0; i--)
	{
		out[o++] = hex[(v >> (i * 4)) & 15];
		if (i == 4) out[o++] = '-';
	}
	out[o] = 0;
}

static uint32_t rd_u16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd_u32(const uint8_t *p)
{
	return rd_u16(p) | (rd_u16(p + 2) << 16);
}

/* The first word of a module's command line, compared with "ramdisk". GRUB
*  passes only what follows the file name; QEMU's -initrd passes its whole
*  entry, which the Makefile keeps to the bare word by running QEMU in the
*  directory the file is in. Both arrive here as "ramdisk". */
static int rd_is_named(uint32_t cmdline)
{
	const char *s;
	const char *want = "ramdisk";
	int i;

	if (cmdline == 0 || cmdline > DIRECT_MAP_LIMIT) return 0;
	s = (const char *)P2V(cmdline);
	for (i = 0; want[i] != 0; i++)
		if (s[i] != want[i]) return 0;
	return s[i] == 0 || s[i] == ' ';
}

void rd_init(multiboot_info *mbi)
{
	multiboot_module *mods;
	const uint8_t *bpb;
	uint32_t i;

	rd_have = 0;
	if (mbi == 0 || !(mbi->flags & MULTIBOOT_INFO_MODS) ||
	    mbi->mods_count == 0 || mbi->mods_addr == 0 ||
	    mbi->mods_addr > DIRECT_MAP_LIMIT)
		return;

	/* pmm_init() locked every module. The one that is the RAM disk stays
	*  locked until rd_release(); any other -- a module from a GRUB entry
	*  written for an older kernel, a second -initrd file -- is nothing
	*  the kernel reads any more, and is given straight back. */
	mods = (multiboot_module *)P2V(mbi->mods_addr);
	rd_bytes = 0;
	for (i = 0; i < mbi->mods_count; i++)
	{
		if (mods[i].mod_end <= mods[i].mod_start) continue;
		if (mods[i].mod_end > DIRECT_MAP_LIMIT)
		{
			if (rd_is_named(mods[i].cmdline))
				printf("Boot RAM disk: ignored, the loader put it above %i MiB, "
				       "outside the kernel's reach\n",
				       (int)((DIRECT_MAP_LIMIT >> 20) + 1));
			continue;
		}
		if (rd_bytes == 0 && rd_is_named(mods[i].cmdline))
		{
			rd_phys  = mods[i].mod_start;
			rd_bytes = mods[i].mod_end - mods[i].mod_start;
			continue;
		}
		pmm_release(mods[i].mod_start, mods[i].mod_end - mods[i].mod_start);
	}
	if (rd_bytes == 0) return;

	if (rd_bytes < RD_SECTOR)
	{
		printf("Boot RAM disk: %i bytes, too short to hold a volume\n", (int)rd_bytes);
		pmm_release(rd_phys, rd_bytes);
		return;
	}

	rd_base = (uint8_t *)P2V(rd_phys);
	bpb     = rd_base;

	rd_rsvd  = rd_u16(bpb + BPB_RSVD_SECS);
	rd_total = rd_u16(bpb + BPB_TOTSEC16);
	if (rd_total == 0) rd_total = rd_u32(bpb + BPB_TOTSEC32);

	if (bpb[510] != 0x55 || bpb[511] != 0xAA ||
	    rd_u16(bpb + BPB_BYTES_PER_SEC) != RD_SECTOR ||
	    rd_rsvd == 0 || rd_total <= rd_rsvd)
	{
		printf("Boot RAM disk: ignored, its sector 0 is not a FAT boot sector\n");
		pmm_release(rd_phys, rd_bytes);
		return;
	}

	/* What the copy covers past sector 0, clipped to the volume: a module
	*  longer than the volume it claims to hold is believed only as far as
	*  the volume goes. */
	rd_loaded = (rd_bytes - RD_SECTOR) / RD_SECTOR;
	if (rd_loaded > rd_total - rd_rsvd) rd_loaded = rd_total - rd_rsvd;

	rd_vol_serial = rd_u32(bpb + BPB_VOLID);
	memcpy(rd_vol_label, bpb + BPB_VOLLAB, BPB_VOLLAB_LEN);
	rd_vol_label[BPB_VOLLAB_LEN] = 0;
	for (i = BPB_VOLLAB_LEN; i > 0 && rd_vol_label[i - 1] == ' '; i--)
		rd_vol_label[i - 1] = 0;

	rd_have = 1;
	{
		char serial[10];

		rd_serial_text(rd_vol_serial, serial);
		printf("Boot RAM disk: %i KiB, volume %s %s\n",
		       (int)((rd_bytes + 1023) / 1024), rd_vol_label, serial);
	}
}

int rd_present(void)    { return rd_have; }
int rd_registered(void) { return rd_reg; }

uint32_t rd_loaded_bytes(void)  { return rd_have ? rd_bytes : 0; }
uint32_t rd_overlay_bytes(void) { return rd_overlay_used * PMM_FRAME_SIZE; }
uint32_t rd_serial(void)        { return rd_have ? rd_vol_serial : 0; }

int rd_same_volume(int dev)
{
	uint8_t *buf;
	uint32_t total;
	int same;

	if (!rd_have || !blk_present(dev) || dev == BLK_RAM) return 0;

	/* From the heap, not the stack: kernel stacks are 4 KiB. */
	buf = (uint8_t *)malloc(RD_SECTOR);
	if (buf == 0) return 0;

	same = 0;
	if (blk_read(dev, 0, 1, buf) == 0)
	{
		int i;

		total = rd_u16(buf + BPB_TOTSEC16);
		if (total == 0) total = rd_u32(buf + BPB_TOTSEC32);

		same = rd_u32(buf + BPB_VOLID) == rd_vol_serial && total == rd_total;
		for (i = 0; same && i < BPB_VOLLAB_LEN; i++)
			if (buf[BPB_VOLLAB + i] != rd_base[BPB_VOLLAB + i]) same = 0;
	}
	free(buf);
	return same;
}

/* --- The block device ------------------------------------------------------ */

/* Where sector lba lives right now: in the copy, in an overlay frame, or
*  nowhere (null) -- free space that reads as zeros. With alloc set, nowhere
*  becomes a fresh zeroed frame, or null if memory is short. */
static uint8_t *rd_sector(uint32_t lba, int alloc)
{
	uint32_t page;
	void *frame;

	if (lba == 0) return rd_base;
	if (lba < rd_rsvd) return 0;
	if (lba - rd_rsvd < rd_loaded)
		return rd_base + RD_SECTOR + (lba - rd_rsvd) * RD_SECTOR;

	page = lba / RD_PAGE_SECTORS;
	if (rd_overlay == 0 || page >= rd_overlay_pages) return 0;

	if (rd_overlay[page] == 0)
	{
		if (!alloc) return 0;
		if (pmm_free_frames_count() < RD_RESERVE_FRAMES) return 0;
		frame = pmm_alloc_frame();
		if (frame == 0) return 0;
		memset(P2V((uint32_t)frame), 0, PMM_FRAME_SIZE);
		rd_overlay[page] = (uint32_t)frame;
		rd_overlay_used++;
	}
	return (uint8_t *)P2V(rd_overlay[page]) + (lba % RD_PAGE_SECTORS) * RD_SECTOR;
}

static int rd_read(int dev, uint32_t lba, uint32_t count, void *buf)
{
	uint8_t *out = (uint8_t *)buf;
	uint8_t *src;

	(void)dev;
	while (count-- > 0)
	{
		src = rd_sector(lba++, 0);
		if (src != 0) memcpy(out, src, RD_SECTOR);
		else          memset(out, 0, RD_SECTOR);
		out += RD_SECTOR;
	}
	return 0;
}

static int rd_write(int dev, uint32_t lba, uint32_t count, const void *buf)
{
	const uint8_t *in = (const uint8_t *)buf;
	uint8_t *dst;

	(void)dev;
	while (count-- > 0)
	{
		if (lba > 0 && lba < rd_rsvd) return -1;   /* the boot chain's sectors */
		dst = rd_sector(lba++, 1);
		if (dst == 0) return -1;                    /* out of memory to spare   */
		memcpy(dst, in, RD_SECTOR);
		in += RD_SECTOR;
	}
	return 0;
}

static uint32_t rd_sectors(int dev)
{
	(void)dev;
	return rd_reg ? rd_total : 0;
}

static const char *rd_describe(int dev)
{
	(void)dev;
	return "boot RAM disk";
}

/* flush stays null: a write here is in memory when it returns, which is as
*  far as it will ever get. See blockdev.h. */
static const blk_ops rd_ops =
{
	"RAM",
	rd_read,
	rd_write,
	rd_sectors,
	rd_describe,
	0
};

int rd_register(void)
{
	if (!rd_have || rd_reg) return -1;

	rd_overlay_pages = (rd_total + RD_PAGE_SECTORS - 1) / RD_PAGE_SECTORS;
	rd_overlay = (uint32_t *)malloc(rd_overlay_pages * sizeof(uint32_t));
	if (rd_overlay == 0) return -1;
	memset(rd_overlay, 0, rd_overlay_pages * sizeof(uint32_t));
	rd_overlay_used = 0;

	rd_reg = 1;
	if (blk_register(BLK_RAM, &rd_ops) != 0)
	{
		rd_reg = 0;
		free(rd_overlay);
		rd_overlay = 0;
		return -1;
	}
	return 0;
}

void rd_release(void)
{
	if (!rd_have || rd_reg) return;

	pmm_release(rd_phys, rd_bytes);
	rd_have = 0;
	rd_base = 0;
}
