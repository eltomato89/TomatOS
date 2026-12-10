/* TomatOS - the boot RAM disk
*  Desc: The copy of the boot volume a bootloader left in memory, as a block
*        device the filesystem can mount when the real medium is out of reach.
*
*  WHERE IT COMES FROM. One multiboot module whose command line starts with
*  the word "ramdisk": stage 2 builds it from the medium it booted from
*  (boot/stage2.asm, s2_load_ramdisk), GRUB loads it from the ISO, QEMU's
*  -initrd from build/ramdisk.img. All three deliver the same "compact image":
*
*      bytes 0 .. 511    LBA 0 of the volume (the BPB)
*      then              LBA RsvdSecCnt onward, up to the last cluster in use
*
*  Everything else -- the reserved sectors between, which are the boot chain,
*  and the free space at the end -- reads as zeros here.
*
*  WHEN IT IS USED. Only when the kernel cannot reach the volume itself. The
*  disk drivers come up first, and a drive whose sector 0 names the same
*  volume (serial, label, size) is the boot medium: it is mounted, and
*  rd_release() hands the copy's memory back. Otherwise the copy is
*  registered as block device BLK_RAM ("ram0") and mounted. Writes to it
*  work and are lost at reboot.
*/
#ifndef __RAMDISK_H
#define __RAMDISK_H

#include "typedefs.h"
#include "multiboot.h"

/* Looks for the module, checks its BPB, prints one boot line. Must run after
*  heap_init() and before anything frees memory the pmm locked for modules. */
extern void rd_init(multiboot_info *mbi);

/* Whether there is a copy at all, and whether it has been mounted. */
extern int rd_present(void);
extern int rd_registered(void);

/* Whether block device dev holds the volume the copy was cut from: same
*  serial, label and size in its sector 0. 0 when there is no copy. */
extern int rd_same_volume(int dev);

/* Registers the copy as BLK_RAM. 0 on success. */
extern int rd_register(void);

/* Gives the copy's memory back -- the real medium was found. Only before
*  rd_register(); afterwards the filesystem may be using it. */
extern void rd_release(void);

/* For df and the like: bytes loaded at boot, bytes written past them since,
*  and the volume serial. */
extern uint32_t rd_loaded_bytes(void);
extern uint32_t rd_overlay_bytes(void);
extern uint32_t rd_serial(void);

#endif
