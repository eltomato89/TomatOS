; TomatOS - shared layout for the boot chain
;
; The kernel is handed over exactly the way GRUB would hand it over: eax
; holds 0x2BADB002 and ebx points at a multiboot info structure. That is a
; deliberate choice -- the kernel already understands it, and keeping the
; contract means GRUB stays a working alternative rather than being
; replaced by something only we can boot.
;
; Disk layout. Stage 2 and the kernel live in the FAT16 volume's RESERVED
; sectors, the area the filesystem sets aside before its first FAT. That
; way the boot chain needs no FAT reader in assembly, while the filesystem
; the kernel mounts stays a perfectly ordinary FAT16 volume.
;
;   LBA 0            stage 1, in the boot sector, sharing it with the BPB
;                    and, since the image became bootable from USB, with an
;                    MBR partition table at 446
;   LBA 1  .. 16     stage 2                       (8 KiB)
;   LBA 17 .. 1039   kernel image, raw             (511 KiB)
;   LBA 1040 ..      the FAT16 filesystem proper: every program, font,
;                    picture and setting
;
; mformat is told to reserve RESERVED_SECTORS, so nothing above ever overlaps
; the filesystem. The kernel is written as a flat image, not as ELF: stage 2
; would otherwise have to parse program headers in real mode, and the
; Makefile can do that with objcopy instead.

STAGE2_LBA          equ 1
STAGE2_SECTORS      equ 16
KERNEL_LBA          equ 17
; 511 KiB. It was 255 KiB until the file descriptors, the long file names, the
; line discipline and the program windows arrived together: the kernel stood at
; 236 KiB before them, and the rest would not have held even one of the four.
; Doubling it costs nothing at boot -- stage 2 reads only as many sectors as
; the Makefile patches into s2_kernel_sectors -- and the 0x100000 + 511 KiB
; this allows still ends well below RAMDISK_PHYS, which the Makefile checks
; against the kernel's real end, .bss included, on every build.
KERNEL_MAX_SECTORS  equ 1023
; --- The boot RAM disk -----------------------------------------------------
;
; WHY IT EXISTS. On the machine this boot chain is aimed at -- a ThinkPad
; T430, and anything else built after about 2010 -- the kernel cannot read the
; stick it booted from. Its ATA driver speaks to IDE controllers through the
; legacy ports and a USB stick is not one, and its USB mass storage driver
; reaches the bus through UHCI, which Panther Point and everything after it
; dropped in favour of EHCI and xHCI. Every program lives on the FAT volume,
; so a kernel left to itself would come up with nothing to run.
;
; The BIOS has no such problem: it reads the stick through int 13h, which is
; how stage 1 and stage 2 got here in the first place. So stage 2 copies the
; used part of the volume into memory and hands it over as one multiboot
; module named "ramdisk" -- see s2_load_ramdisk for the format, which the
; GRUB ISO and QEMU's -initrd deliver too. The kernel mounts the copy when it
; cannot reach the real volume and gives the memory back when it can.
;
; Until v0.9 this area of the disk held the programs themselves, one module
; each, and the volume started 4096 sectors later. Programs, fonts and
; settings are files now, and the module area is gone.
;
; WHERE. At 2 MiB: above the kernel's .bss with room (the Makefile checks the
; kernel's real end against this on every build), and an address pmm.c no
; longer has to place anything behind -- its frame bitmap is static.
RAMDISK_PHYS        equ 0x00200000

; HOW BIG AT MOST: the whole 32 MB volume. The build refuses an image whose
; compact form is larger than 8 MiB (that bounds how long a BIOS spends
; reading it); this is the run-time ceiling for a stick somebody else filled.
RAMDISK_MAX_BYTES   equ 0x02000000

; The multiboot_module array and the command line string it points at. Both
; live in low memory next to the rest of the multiboot structures, because the
; kernel reads them through the direct mapping and they must survive until
; rd_init() looks. See the map above MB_INFO for what is where.
;
;   MB_INFO   0x7000 .. 0x7074   the structure itself
;   MB_MMAP   0x7200 .. 0x7500   32 entries of 24 bytes
;   MB_MODS   0x7500 .. 0x7510   one entry of 16 bytes
;   MB_MODSTR 0x7600 .. 0x7608   "ramdisk", NUL terminated
;                     .. 0x7C00  stack, growing down from STAGE2_STACK
MB_MODS             equ 0x7500
MB_MOD_SIZE         equ 16          ; mod_start, mod_end, cmdline, reserved
MB_MODSTR           equ 0x7600

; KERNEL_LBA + KERNEL_MAX_SECTORS: the volume's reserved area is exactly the
; boot chain. The 32 MB image keeps about 16100 clusters of 2 KiB after it,
; comfortably FAT16 (which needs at least 4085).
RESERVED_SECTORS    equ 1040

; Real mode load addresses. Everything below 0x7C00 up to 0x0500 is free,
; and 0x7E00 upward is free until the BIOS data at 0x9FC00.
; BIOS data area, the keyboard shift-state byte. Bit 0 is right shift and bit
; 1 is left shift, and they read as "held right now" rather than as something
; buffered -- which is exactly why the text mode escape hatch uses them: a
; person looking at a black screen can hold shift through POST and find out
; nothing about whether it worked until the machine comes up in 80x25.
BIOS_KBD_FLAGS      equ 0x0417

STAGE1_ORG          equ 0x7C00      ; where the BIOS puts us
STAGE2_ORG          equ 0x8000      ; stage 1 loads stage 2 here
STAGE2_STACK        equ 0x7C00      ; grows down, below stage 2

; The kernel is linked for 0xC0100000 but loaded at physical 0x00100000 --
; above the 1 MiB line, which real mode cannot address. Stage 2 therefore
; switches the data segment limits to 4 GiB ("unreal mode") so it can copy
; there with a 32-bit offset while BIOS calls still work.
KERNEL_PHYS         equ 0x00100000

; Buffer stage 2 reads disk sectors into before copying them up. Must sit
; below 1 MiB and not cross a 64 KiB boundary.
;
; Placed directly ABOVE stage 2's own 8 KiB, not inside it: stage 2 is
; loaded at 0x8000 and may occupy STAGE2_SECTORS * 512 = 8 KiB, i.e. up to
; 0xA000. An earlier value of 0x9000 sat in the middle of that and would
; have had stage 2 read sectors over its own code and buffers -- with the
; damage appearing only once it grew past 4 KiB.
;   0xA000 .. 0xC000 is free, and 8 KiB from 0xA000 crosses no 64 KiB
;   boundary, which the BIOS disk services require.
DISK_BUFFER         equ 0xA000
DISK_BUFFER_SECTORS equ 16

; Multiboot info structure, built by stage 2 and pointed at by ebx.
MB_INFO             equ 0x7000      ; the structure itself
MB_MMAP             equ 0x7200      ; E820 entries, multiboot format
MB_MMAP_MAX         equ 32          ; entries we are willing to record

MULTIBOOT_MAGIC_EAX equ 0x2BADB002

; Bits stage 2 sets in the info structure's flags field.
MB_FLAG_MEMORY      equ 0x001
MB_FLAG_BOOTDEV     equ 0x002
MB_FLAG_MODS        equ 0x008
MB_FLAG_MMAP        equ 0x040
MB_FLAG_FRAMEBUFFER equ 0x1000

; Offsets inside the multiboot info structure (see src/include/multiboot.h,
; where the same offsets are asserted against the specification).
MBI_FLAGS           equ 0
MBI_MEM_LOWER       equ 4
MBI_MEM_UPPER       equ 8
MBI_BOOT_DEVICE     equ 12
MBI_MODS_COUNT      equ 20
MBI_MODS_ADDR       equ 24
MBI_MMAP_LENGTH     equ 44
MBI_MMAP_ADDR       equ 48
MBI_FB_ADDR_LOW     equ 88
MBI_FB_ADDR_HIGH    equ 92
MBI_FB_PITCH        equ 96
MBI_FB_WIDTH        equ 100
MBI_FB_HEIGHT       equ 104
MBI_FB_BPP          equ 108
MBI_FB_TYPE         equ 109
MBI_FB_RED_POS      equ 110
MBI_FB_RED_SIZE     equ 111
MBI_FB_GREEN_POS    equ 112
MBI_FB_GREEN_SIZE   equ 113
MBI_FB_BLUE_POS     equ 114
MBI_FB_BLUE_SIZE    equ 115
MBI_SIZE            equ 116

MB_FB_TYPE_INDEXED  equ 0
MB_FB_TYPE_RGB      equ 1
MB_FB_TYPE_TEXT     equ 2
