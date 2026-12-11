# Booting TomatOS from a USB stick

This is the procedure for putting TomatOS on a stick and starting a real
machine from it, written for a **ThinkPad T430** because that is the machine
it was developed against. Nothing in the boot chain is Lenovo specific — any
BIOS with a working CSM should behave the same — but the BIOS settings below
are named the way Lenovo names them, and the port advice is about that
chassis.

Read *The boot RAM disk* before you start, because the single most
surprising thing about this is that **on a T430 the running kernel cannot
read the stick it booted from**, and still has every program, font, picture
and setting on it. It gets them from a copy of the whole volume that stage 2
put into memory before the kernel started. Everything works on that copy —
and everything written to it is gone at the next boot. Knowing that in
advance saves both an hour of debugging and a lost file.

There is no GRUB here and no EFI stub. `build/tomatos_boot.img` carries the
whole chain itself: stage 1 in the boot sector, stage 2 and a flat kernel in
the FAT volume's reserved sectors, the programs and their files in the
volume proper, and an MBR partition table so that a BIOS is willing to call
the stick a hard disk. See *Booting without GRUB* in the README for what each
of those pieces does.


## Writing the stick

Two commands:

```sh
make bootdisk
make usb-boot DEV=/dev/sdX
```

`make bootdisk` produces `build/tomatos_boot.img`, a 32 MB image, and prints
the layout as it writes it. A good build ends like this (the sizes are those
of one build; yours will differ):

```
  IMG     build/tomatos_boot.img  (32 MB, FAT16, 1040 reserved sectors)
  BOOT    LBA 0        stage 1  (jump + code, BPB preserved)
  BOOT    off 446  partition 1  active, type 0x0e, LBA 0 + 65520, CHS 0/0/1 - 64/15/63
  BOOT    LBA 1        stage 2  (4608 bytes)
  BOOT    off 524   s2_kernel_sectors = 448 (stage2.bin itself keeps its 1023 default)
  BOOT    LBA 17       kernel   (229376 bytes, flat)
  BOOT    RAM disk 2948 KiB of 8192 KiB  (sector 0, FATs, root, used data)
  Boot image ready: build/tomatos_boot.img   (BPB intact, 0x55AA present)
```

The reserved area — LBA 0 to 1039 — is exactly the boot chain. The FAT16
volume starts behind it and holds everything else: `/BIN` with every
program, `/SHARE` with the fonts, pictures, texts, app descriptions and TLS
root certificates, `/ETC` with the settings.

The `RAM disk` line is the one worth reading. It is the size of what stage 2
will copy into memory on every boot, measured by `tools/fat-extent.sh` the
way stage 2 measures it, and the build fails if it would pass 8 MiB
(`RAMDISK_BUDGET` in the Makefile). The budget is about time, not memory:
every one of those sectors is an int 13h read from the stick, and BIOS reads
from USB are slow.

### Finding the right device

```sh
lsblk -o NAME,SIZE,MODEL,TRAN,MOUNTPOINTS
```

You want the row where `TRAN` is `usb` and the size matches the stick you just
plugged in, and you want the **whole disk** — `sdc`, not `sdc1`. Pass it as
`DEV=/dev/sdc`.

Get this wrong and `tools/usb-boot.sh` will tell you so. It refuses six
different mistakes, all of them **before** it asks for confirmation, because
the prompt is the weakest check in the list — somebody who has decided to type
`yes` will type `yes`. What each refusal looks like:

| If you pass | It says | Why it is refused |
|---|---|---|
| nothing | *no target device given* | there is deliberately no default device |
| a path that is not a block device | *dd would create it as an ordinary file and report success* | the write would "succeed" and the stick would still be empty |
| `/dev/sdc1` | *is a partition, not a whole disk* | the boot sector would land at the start of the partition, and the BIOS reads LBA 0 of the **disk** |
| an internal disk | *is not a removable device* | `/sys/block/<name>/removable` says 0; this one is not overridable |
| a card reader or a hot-swap bay | *is not on the USB bus* | removable and USB are not the same thing, and a hot-swap bay can hold the machine's own disk |
| a stick with something mounted | *has mounted partitions* | writing under a live mount corrupts it in both directions; it prints the `udisksctl unmount -b …` line and stops rather than unmounting somebody else's open files |

Only then does it show `lsblk` for the device, the image size, and ask. The
answer has to be exactly `yes` — not `y`, not `Y`, not a bare Return. Those
three extra keystrokes are the point.

The write itself is `sudo dd … bs=4M oflag=sync conv=fsync` followed by a
`sync`, so when it says *It is safe to remove*, it is: `oflag=sync` is also
what makes `status=progress` tell the truth instead of racing to 100 % and
then sitting in `close()`.

### What the host tools will say about the finished stick afterwards

Do not be alarmed by any of this — it is all expected:

```
$ blkid -p build/tomatos_boot.img
… LABEL="TOMATOS" VERSION="FAT16" TYPE="vfat" USAGE="filesystem"

$ partx --show build/tomatos_boot.img
partx: … cannot read partition table

$ fdisk -l build/tomatos_boot.img
Device                   Boot Start   End Sectors Size Id Type
build/tomatos_boot.img1  *        0 65519   65520  32M  e W95 FAT16 (LBA)
```

The FAT boot sector **is** the MBR here, so the one partition starts at LBA 0
and contains its own table. `blkid` and `partx` refuse to see a partition
table on anything whose first sector is a filesystem; `fdisk` reads the entry
and prints it. The BIOS is the one consumer whose opinion matters, and it
looks at bytes 446..509 without asking Linux what it thinks.

### Keep the stick clean

The stick is an ordinary FAT16 volume, and plugging it into another computer
to copy a file onto it is fine — a file added after the build is copied into
memory at boot like any other, and the settings in `/ETC/SYSTEM.CFG` are meant
to be edited that way. But stage 2 copies **up to the last cluster in use**,
wherever that is, not just the files TomatOS shipped. An operating system that
writes its own housekeeping onto every stick it sees — a search index, a
trash folder, `._` resource files — can put a cluster near the end of the
volume, and then the copy is nearly the whole 32 MB however little is in
use: ten times the reading at every boot, and that much less memory for
programs, since a copy on `ram0` is never given back. On a machine with
little RAM it is also what turns `ramdisk ok` into `ramdisk skipped, too
big` (see below). Delete such files, or rewrite the stick from the image.


## What the ThinkPad's BIOS has to be set to

Power on and press **F1** at the ThinkPad splash for setup. **F12** at the
same moment gives a one-shot boot menu instead, which is what you want once
the settings are right — it avoids changing the boot order permanently.

The settings below and their menu paths are taken from `t430-risks.md`, which
another agent wrote against this machine. **I could not verify any Lenovo menu
name or its behaviour** — there is no T430 attached to the machine this was
tested on, and QEMU's SeaBIOS has none of these options. Where a claim is
mine and checkable, it says so.

### `Startup` → `UEFI/Legacy Boot` = **Legacy Only**

This is the setting to change first, and the one that makes the difference
between "it boots" and "nothing at all happens".

TomatOS has no EFI stub of any kind. Stage 1 is a 512 byte MBR-style boot
sector that expects to be loaded at `0x7C00` in real mode with the boot drive
in `DL` (`boot/stage1.asm`). Under **UEFI Only** the firmware does not look at
that sector at all — it looks for an EFI system partition and an
`\EFI\BOOT\BOOTX64.EFI`, finds neither, and moves on.

The interesting choice is **Legacy Only** versus **Both**, and the argument
for Legacy Only is about *diagnosis*, not capability. With `Both` a second
setting appears, `UEFI/Legacy Boot Priority`, and the firmware is then free to
prefer an EFI path it finds somewhere — including on the internal disk. The
failure that produces is: the machine boots Windows or Linux from the internal
drive, silently, with no error and nothing that looks like TomatOS having been
tried. That is indistinguishable from a dozen other faults. With **Legacy
Only** there is no UEFI path to be preferred, so a stick that is not offered
is genuinely not being seen, and you are debugging the right problem.

Some BIOS levels also expose `Startup` → `CSM Support`; if it is there, it
must be **Yes**. The CSM is what provides int 13h, and int 13h is the entire
mechanism by which stage 1, stage 2, the kernel and the copy of the volume
reach memory.

### `Security` → `Secure Boot` = **Disabled**

Secure Boot only applies to UEFI booting, and on this machine it is only
offered while UEFI is enabled — so setting `Legacy Only` normally settles it
by itself. Check it anyway. A machine left half-configured can end up with
Secure Boot on and legacy boot quietly refused, and that failure looks exactly
like the `UEFI Only` one above.

### `Config` → `USB` → `USB UEFI BIOS Support` = **Enabled**

The name varies by BIOS level; on older ones it is `USB Legacy Support`. On
many machines this would be the first thing to check for a dead keyboard, and
**on a T430 it is not**, which is worth being precise about: the built-in
keyboard and TrackPoint are not USB. They hang off the embedded controller and
appear as genuine 8042 PS/2 devices at ports `0x60`/`0x64`, which is what the
kernel's own keyboard driver talks to. The console works whether this setting
is on or off.

Leave it **Enabled** anyway, for a different reason: on many BIOSes the same
firmware feature that emulates a PS/2 keyboard for a USB one is also the one
that publishes USB mass storage as an int 13h drive. Turn it off and the stick
can vanish from the boot menu entirely. There is no upside to disabling it and
one plausible way for it to break the boot.

One genuine hazard it creates, and the only reason to touch it: while SMM is
emulating a PS/2 keyboard for a USB one, an SMI fires on accesses to port
`0x60`. If an **external USB keyboard** is plugged in, the kernel's 8042
driver and the firmware's SMM handler are both driving the same controller.
Nobody has tested what that does here. If the keyboard behaves erratically,
unplug everything except the boot stick before suspecting the kernel.


## Which port to use

The T430 has three USB-A ports: **two on the left, which are USB 3.0**
(one of them the yellow Always-On port), and **one on the right**, next to the
VGA and eSATA connectors, **which is USB 2.0**. Internally the QM77 chipset
has one xHCI controller and two EHCI controllers, and the firmware decides
which one owns which port.

**Use the right-hand USB 2.0 port first.** For int 13h this should not matter
— the CSM initialises both controllers and implements int 13h against whichever
one the stick turned up on — but "should not matter" and "does not matter" are
different claims about a 2012 Lenovo CSM, and a stick that boots from one port
and not another is a known class of bug of that generation, usually on the
xHCI side. The USB 2.0 port is the better-tested path and it is also the one
whose controller a future EHCI driver would target.

If it boots from the right and not from the left, the setting that tells you
so is `Config` → `USB` → `USB 3.0 Mode`, which offers **Auto**, **Enabled**
and **Disabled**. Setting it to **Disabled** makes the firmware route the
left-hand ports through EHCI instead of xHCI. If that turns "boots on the
right only" into "boots from any port", the problem was the CSM's xHCI path,
which is a useful thing to know even if `Disabled` is not the setting you want
to keep. (Cited from `t430-risks.md`; not verified here.)

Once the kernel is running, the port makes no difference at all, because the
kernel drives neither controller. See below.


## The boot RAM disk

### Why it exists

**The kernel cannot read the medium it booted from**, for two independent
reasons, both of them permanent facts about this machine:

- The kernel's `ata.c` speaks **legacy IDE ports** over programmed I/O. The
  T430's SATA controller runs in AHCI and does not decode those ports at all,
  so reads return `0xFF` and the driver gives up. There is nothing wrong and
  nothing to fix by fiddling with the BIOS.
- The kernel's USB mass storage driver reaches the bus through **UHCI**, and
  the QM77 chipset has EHCI and xHCI and no UHCI whatsoever. Panther Point
  dropped it. So the stick the machine just booted from is, to the running
  kernel, unreachable.

The BIOS has no such trouble — int 13h is how stage 1 and stage 2 got into
memory in the first place. So stage 2, while int 13h is still callable, reads
the volume too (`s2_load_ramdisk` in `boot/stage2.asm`) and hands it to the
kernel as one Multiboot module named `ramdisk`, at physical `0x200000`
(`RAMDISK_PHYS` in `boot/layout.inc`). It is the same module GRUB's ISO
(`module /boot/ramdisk.img ramdisk`) and `make run` (`-initrd`) hand over, so
the kernel has one way of receiving it.

Until v0.8 only the programs made this trip, as one module each, and
everything else on the stick was out of reach. Since the fonts, pictures,
texts and settings became files too, the whole volume has to come along, and
it does.

### What is copied

Not the whole 32 MB: a *compact image* of the volume.

- sector 0, the BPB;
- both FATs and the root directory;
- the data area up to the last sector of the **highest cluster in use** —
  found by scanning FAT #1 downward for the first non-zero entry.

The reserved sectors in between are the boot chain itself, and nobody needs
a second copy of them; free space past the last used cluster is not copied
either. With today's volume that is some 3 MB, which int 13h reads in a
second or two.

Because the end is "last cluster in use" and not "the files TomatOS shipped",
a file somebody copies onto the stick after the build is in the copy just the
same — and so is junk another operating system left behind, which is how a
stick's copy grows (see *Keep the stick clean*).

### Which volume the kernel mounts

The kernel (`src/fs/ramdisk.c`, `rd_init()` and `rd_settle()` in
`src/kernel/kernel.c`) registers the copy and then looks at every disk it
*can* reach — IDE drives first, then a USB stick on UHCI. A disk whose sector
0 has the copy's **serial, label and size** is the boot medium itself,
readable after all: it is mounted, and the copy's memory goes back to the
allocator:

```
Boot RAM disk: hd0 is the boot volume -- 2948 KiB given back
```

That is what happens under QEMU with the image as an IDE disk, and on a
machine whose controller runs in legacy IDE mode. A FAT volume with a
different serial is never mounted while there is a copy: a stray FAT
partition on the internal disk would otherwise hide the system the machine
just booted.

When no disk matches — on a T430, always — the copy itself is mounted as
block device `ram0`:

```
Filesystem: FAT16 on ram0 (boot RAM disk), … KiB of … KiB free
  The boot medium is out of reach: changes are lost at reboot
```

### "Changes are lost at reboot"

That line means exactly what it says. On `ram0` everything works — programs
run, the desktop draws with its fonts and pictures, `sysconf -w` writes the
settings file, `cp` and `rm` and Files do what they always do — but all of it
happens in memory. **Nothing is written back to the stick**, and the next
boot starts from what is on the stick, not from what the session did. A
change meant to last — a setting, a file — has to be made on the stick from
another computer.

`df` says so in two places:

```
@TomatOS> df
Filesystem: FAT16 on ram0, label TOMATOS
  size  … MiB   used  … MiB   free  … MiB   cluster 2048 bytes
  This is the boot RAM disk: changes are lost at reboot.

Devices:
  ram0  …  boot RAM disk   mounted -- changes are lost at reboot (… KiB written)
```

The volume has its full size even though only its used part was loaded: a
read past the copy returns zeros, and a write there takes a fresh page frame,
eight sectors at a time. That is the `KiB written` in the device line. To
keep a busy session from eating every frame, such a write is refused once
fewer than 2048 frames (8 MiB) are free, and the filesystem reports a full
disk.

### Size limits, and the two ways stage 2 skips it

Stage 2 prints one line for the RAM disk, between `load` and `vbe`. It is one
of three:

| Line | Means |
|---|---|
| `ramdisk ok` | the copy is in memory and the kernel will get it |
| `ramdisk skipped, not FAT16` | the volume's sector 0 is not a FAT16 boot sector stage 2 can load: no `0x55AA`, not 512-byte sectors, a FAT32 or FAT12 cluster count. A stick that was reformatted, or written from something other than `tomatos_boot.img` |
| `ramdisk skipped, too big` | the copy would not fit: it may be at most 32 MiB (`RAMDISK_MAX_BYTES`), and it must end at least 16 MiB below the top of the machine's RAM, so the kernel has room to live |

The 32 MiB cap is more than the shipped 32 MB volume can ever need — its
copy leaves out the 1040 reserved sectors — so with the image as built,
`too big` means *not enough RAM*: under about 50 MiB, with a copy grown by
files from elsewhere (*Keep the stick clean*). On a machine with gigabytes
it means the stick no longer holds the image's volume, but a larger one
somebody formatted or grew, with clusters in use past 32 MiB.

**Neither skip stops the boot.** Stage 2 refuses rather than truncates: a cut
copy would be a FAT whose files read back as zeros, garbage the kernel cannot
tell from data, whereas a missing copy is a boot message and an empty
filesystem, which it can. The kernel then comes up with no volume — the
shell's built-ins (`help`, `taskmgr`, `mem`, `page`) work, and every program
says it is not found because there is no `/BIN` to look in.

The 8 MiB build budget is a separate, stricter limit: it is what `make
bootdisk` lets the shipped image grow to, so the boot from a stick stays
quick. Stage 2 itself accepts a copy up to the 32 MiB above.


## What a successful boot looks like

There are four things on the screen, in this order.

### 1. The firmware, then a moment of nothing

The CSM loads LBA 0 and jumps to it. **Stage 1 prints nothing when it
succeeds** — it has exactly one message, `S1 disk error`, and 384 bytes to
work in between the end of the BPB at offset 62 and the partition table at
446, so silence is the success case. Expect a blink and then stage 2.

### 2. Stage 2, six short lines

```
TomatOS stage2 (hold shift for text mode)
a20 ok
e820 ok
load ok
ramdisk ok
vbe
```

Each word is printed *before* the step it names and the result after it, so
if the machine stops here the last word on the screen is the step that failed
— that is the whole design of the progress output. `ramdisk` is the slow one
on a stick: it is where the volume is read. `vbe` has no `ok`, because a
successful mode set replaces the text screen with a framebuffer and the
teletype output disappears with it.

The other things those lines can say:

| Line | Means |
|---|---|
| `e820 none` | the BIOS gave no memory map; the kernel falls back to the two sizes int 15h reported. Not fatal |
| `ramdisk skipped, …` | see *Size limits, and the two ways stage 2 skips it* |
| `vbe text` | there is no usable VBE at all; the kernel comes up on 80x25 |
| `vbe safe` | there *is* a usable VBE and you told stage 2 not to use it — you held shift |

**Read the banner once and remember it**, because it is the only place the
escape hatch is ever advertised, and the day you need it the screen will be
black. Holding **either shift key down while the machine powers on** makes
stage 2 skip the VBE mode set entirely and hand the kernel an ordinary 80x25
text screen. It is sampled from the BIOS keyboard shift-state byte at
`0040:0017` at the very top of stage 2, before the kernel and the volume are
read, so it catches the state you set up before pressing the power button —
nobody holds a key for the whole of a USB load. It also **beeps**: the
confirmation message opens with a BEL, which the BIOS teletype call sounds on
the PC speaker, and on a machine whose panel shows nothing that beep is the
entire user interface.

*(These lines are quoted from the message strings in `boot/stage2.asm`. They
are on screen for a fraction of a second before the mode switch wipes them,
and the shift-held path in particular could not be exercised at all: QEMU
has no way to hold a key down through POST.)*

### 3. The kernel

`make run-usbboot` boots the image the way a T430 does — from a
`usb-storage` device behind `qemu-xhci`, with no IDE disk — and the smoke
test's `--boot usb` run, which CI does on every push, checks it. The lines
that matter, taken from the kernel's own message formats:

```
Boot RAM disk: 2948 KiB, volume TOMATOS XXXX-XXXX
...
USB: 1x xHCI found, this kernel drives UHCI only
...
Filesystem: FAT16 on ram0 (boot RAM disk), … KiB of … KiB free
  The boot medium is out of reach: changes are lost at reboot
Settings: /ETC/SYSTEM.CFG -- host tomatos, keyboard de, zone CET-1CEST,M3.5.0,M10.5.0/3
```

**`Boot RAM disk: … KiB, volume …`** comes first, before any driver: the
kernel found stage 2's copy and it holds a FAT boot sector. The size should
be the `RAM disk` size `make bootdisk` printed, plus whatever was added to
the stick since. No such line means stage 2 skipped the copy — scroll up for
its reason, if the mode switch left any — and `Boot RAM disk: ignored, …`
means the copy arrived but was unusable.

**`USB: 1x xHCI found, this kernel drives UHCI only`**, or its EHCI twin, is
the kernel correctly reporting USB hardware that is not hardware this driver
speaks. It is a limit of the driver, not a fault of the machine, and `lsusb`
says the same at greater length with the controller's PCI address and ID.
**If you instead see a UHCI controller, you are not on a T430** — that is the
QEMU control configuration, and the kernel will mount the stick itself and
give the copy back.

**`Filesystem: FAT16 on ram0 (boot RAM disk)`** is the line that decides
whether the machine is usable, and on a T430 it is the expected one: every
file on the stick is there, and the next line is the warning about
reboots. `Settings:` follows once `/ETC/SYSTEM.CFG` has been read from it.

The resolution in the kernel's `Framebuffer:` line will be whatever the panel
asked for, not a fixed number: stage 2 reads the display's EDID and refuses
modes larger than the preferred timing it reports. (QEMU's std VGA reports
1280x800 unless it is given `-global VGA.xres=1920 -global VGA.yres=1080`,
which `make run-bootdisk` and the smoke test do.) On the T430 expect the
panel's own 1366x768 or 1600x900.

**The boot does not stop at the prompt.** The shell starts what the
`autostart` setting names — the desktop, by default — as soon as it is up,
with `Starting the desktop -- Ctrl+Shift+Backspace returns to the` /
`console.`, and a moment later the screen shows a menu bar, a
dock and a Welcome window. Nothing above is lost — the console keeps its
scrollback while the desktop has the screen. Press **Ctrl+Shift+Backspace** and
the console is back with the boot log and the prompt under it; `gui` starts the desktop
again.

The desktop adapts to the mode rather than needing 1920x1080: at 1366x768
the windows open smaller relative to the screen and overlap more, but
everything is reachable. A boot that must not start the desktop — to read the
log with nothing in the way, say — is a shift-held boot (text mode never
starts it, there is nothing to draw on), `autostart = none` in
`/ETC/SYSTEM.CFG` (see [configuration.md](configuration.md)), or the GRUB
ISO's second menu entry, which passes `nogui`.

### 4. Something that actually does something

`hello` is the one to type, because it needs nothing from the outside world:

```
@TomatOS> hello
Hello from user space! This is a real ELF with its own address space.
  ...
Goodbye - exiting with status 42.
```

That program was read off `/BIN/HELLO.ELF` on `ram0` — off the copy stage 2
made — given its own address space and run. `df` shows `ram0` mounted, `ls
/bin` lists every program, and `help` lists the shell's built-ins and the
programs in `/BIN`. See [commands.md](commands.md) for what each is.


## When it does not work

Organised by what you see, because that is what you have.

### Nothing happens — no TomatOS text, the machine boots as usual

The stick was never started. Almost always the BIOS boot mode.

1. F1 → `Startup` → `UEFI/Legacy Boot`. It must read **Legacy Only**. If it
   reads `Both`, the firmware may have preferred an EFI path on the internal
   disk and never looked at the stick.
2. `Security` → `Secure Boot` = Disabled.
3. If the BIOS level has it, `Startup` → `CSM Support` = Yes.
4. Then F12 and pick the stick explicitly rather than relying on the boot
   order.

### The stick is not offered as a boot device at all

Now it is about how the CSM classifies the device, not about boot mode.

1. In F12, look at **which heading** the stick is listed under. `USB HDD` is
   what the partition table is there to produce. `USB FDD` means the CSM
   decided it is a floppy; that should still boot, because stage 1 stashes
   whatever `DL` the BIOS handed it (`mov [drive], dl` in `boot/stage1.asm`)
   and reloads it before every int 13h call rather than assuming `0x80` — but
   this specific case has never been exercised on real hardware, because QEMU
   always presents a `usb-storage` device as a hard disk.
2. Move the port. Right-hand USB 2.0 first, then a left-hand one. Then set
   `Config` → `USB` → `USB 3.0 Mode` = `Disabled` and try the left ports
   again.
3. Check `Config` → `USB` → `USB UEFI BIOS Support` is **Enabled**. If
   somebody turned it off, the firmware may have stopped publishing USB mass
   storage as an int 13h drive, and the stick disappears from the menu.
4. `Startup` → `Boot` — make sure `USB HDD` is in the list and enabled, and
   move it above the internal drive.
5. **Try a different stick.** Some Lenovo CSMs of this era refuse USB 3.0
   flash controllers in legacy mode outright. An old, small, slow USB 2.0
   stick is the best thing to test with.
6. Re-verify the write. Read the first megabyte back off the stick and
   compare it with the image:
   `sudo cmp -n 1048576 build/tomatos_boot.img /dev/sdX`. Silence means they
   match. A difference at byte 1 means the write went to the wrong device or
   to a partition rather than to the disk.

### It starts, then the screen goes black

**This is the most likely way a fully working boot looks like a hang.** The
first thing to do is not to reboot but to get the picture back, and there is
a one-key way to do that.

**Power the machine off, hold either shift key down, and switch it back on.**
Keep it held until you hear a beep or see text. Stage 2 samples the BIOS
shift-state byte before it does anything else and, if a shift key is down,
skips the VBE mode set entirely and hands the kernel a plain 80x25 text
screen. If the machine comes up in text mode, **the kernel was fine all along
and the problem is the video mode**. That is the diagnosis and the workaround
in the same gesture.

Why this happens at all: `boot/vbe.inc` does not request a particular mode. It
enumerates whatever the video BIOS lists, scores each one, and takes the
winner. It also reads the display's EDID with `int 10h AX=4F15h` and refuses
any mode larger than the preferred timing the panel reports. But an Intel HD
4000 legacy VBIOS lists 1920x1080 because the machine has VGA and DisplayPort
outputs that can drive it, the internal LVDS panel is 1366x768 or 1600x900
and cannot, and the EDID is exactly the thing a machine in this state is most
likely to be lying about or not providing at all. When that happens `4F02h`
succeeds, the kernel boots perfectly, and the panel shows black or an "input
not supported" message. The shift hatch exists because the EDID filter cannot
be trusted to save every machine.

Two more things worth trying in the same session:

- **Plug an external monitor into the VGA or DisplayPort socket before you
  power on.** If the picture is there, the kernel is fine and only the panel
  is out of range — the same conclusion the shift key gives you, reached
  differently, and useful as a cross-check.
- A black screen with **no** stage 2 text before it is a different fault
  entirely — see *nothing happens* above.

If shift-held text mode works, say so: that is the fix for this machine, and
the long-term answer is then to look at why the EDID path did not catch the
mode rather than to keep holding shift.

If the console came up and showed the boot log, and the screen changed only
when the desktop started — black, garbled, or frozen — **press Ctrl+Shift+Backspace**. The
desktop draws into the very mode the console was already using, so a mode the
panel cannot show would have been black from the start; a fault that appears
only with the desktop is the desktop's, and Ctrl+Shift+Backspace hands the screen back to
the console for as long as the program is still reading the keyboard. If
that does nothing, power off and boot with shift held, which never starts
it.

If the screen went black **before** `vbe`, so you saw `a20`/`e820`/`load`/
`ramdisk` and then nothing, that is not the video path. Read the last word
printed: it names the step that did not finish. `load` or `ramdisk` followed
by `disk error` (stage 2 halts there, after retrying) means the BIOS
stopped answering int 13h partway through the kernel or the volume, which
points at the port or the stick, not at the
kernel. A `ramdisk` that takes much longer than a few seconds is a slow stick
or a copy grown by junk files.

### It boots to a prompt, but there are no commands

Typing `ls` says *Unknown command* and `help` lists no programs under
`/BIN`. The kernel has no volume. Scroll up in the boot log:

- **No `Boot RAM disk:` line at all.** Stage 2 did not hand over a copy. Boot
  again and watch its `ramdisk` line, or hold shift so the text stays on
  screen: `skipped, too big` means the machine has too little RAM for the
  copy (*Keep the stick clean*) or the stick holds a larger volume than the
  image's;
  `skipped, not FAT16` means the stick is not the image any more — rewrite
  it.
- **`Boot RAM disk: ignored, …` or `… too short to hold a volume`.** The
  copy arrived but is not a FAT volume. With stage 2 that should not happen;
  rebuild with `make bootdisk` and rewrite the stick.
- **`Filesystem: none (the boot RAM disk would not mount: …)`.** The copy
  looked like FAT in its boot sector and was not one past it; the reason is
  in the parentheses. Rewrite the stick.
- **`Boot RAM disk: … is the boot volume -- … KiB given back`**, and still no
  programs. The kernel found a disk it can read with the same serial, label
  and size and mounted that instead of the copy. On a T430 it cannot have
  been the stick; report the line.

### It boots, but the keyboard does nothing

First establish whether the machine is alive at all: **look at the clock in
the status bar at the top right of the screen.**

- **Clock ticking, keyboard dead** — the kernel is running and scheduling; the
  input path is what is broken. The T430's built-in keyboard is a real 8042
  PS/2 device, so this is `src/drivers/input/` talking to the controller and
  not any USB setting. Unplug every USB device except the boot stick: if an
  external USB keyboard is attached, the firmware's SMM PS/2 emulation is
  driving the same 8042 the kernel is, and neither of them knows about the
  other.
- **Clock frozen** — the kernel is not running. The timer interrupt or the
  scheduler died, and this is a kernel fault rather than an input one. It is
  worth noting the last line printed before it stopped.
- **No status bar at all** — you are probably in text mode (`vbe text` or
  `vbe safe` in stage 2's output) or the console never came up. Different problem.

The keys typing the wrong characters is a different matter: the layout is the
`keyboard` setting in `/ETC/SYSTEM.CFG`, `de` unless it says `us`, and the
kernel decides it, not the BIOS. `sysconf keyboard us` switches for the
session; see [configuration.md](configuration.md).


## What is still untested, and can only be tested on the laptop

Everything in this document about the boot chain itself was verified against
the built image and against QEMU. These are the things that were not, and
cannot be from here:

1. **Every Lenovo BIOS setting named above.** The menu paths, the exact option
   names and the behaviour of `Both` versus `Legacy Only` come from
   `t430-risks.md` and from the machine's documentation, not from a test.
2. **Whether the CSM offers the stick as `USB HDD` or as `USB FDD`.** The MBR
   partition table is there to make it the former. QEMU's SeaBIOS does classify
   the finished image as a hard disk — it prints `Booting from Hard Disk...`
   — but SeaBIOS is not a 2012 Lenovo CSM, and the `USB FDD` path (where the
   BIOS hands stage 1 `DL = 0x00`) has never been executed anywhere.
3. **Which physical port works.** Untestable without the chassis.
4. **The video mode, and both of its safety nets.** Whether the HD 4000's
   VBIOS returns a usable EDID for the internal panel, and whether it lists
   modes the panel cannot display, is the single largest remaining risk — it
   is the one that produces a black screen on a machine that is working
   perfectly. QEMU's std VGA does answer `AX=4F15h` with a real EDID, and the
   filter demonstrably works there (1280x800 chosen over an available
   1920x1080), but that says nothing about a 2012 Intel VBIOS.
   **The shift-held text mode escape hatch is entirely untested**, and cannot
   be tested here: QEMU offers no way to hold a key down through POST, so the
   byte at `0040:0017` is never non-zero when stage 2 samples it. The code
   path is one compare and a branch and it builds, and that is all that is
   known about it. The first person to hold shift at power-on will be finding
   out whether it works.
5. **The E820 memory map.** SeaBIOS with 64 MB returns two usable regions; a
   T430 returns ten to fifteen, broken up by the Intel graphics stolen memory,
   the ME region and ACPI ranges. `MB_MMAP_MAX` is 32, which is comfortably
   above that, and stage 2 truncates cleanly rather than overrunning. What was
   *not* tested is a region **above 4 GiB**, which a 8 or 16 GB T430 will
   report: `qemu-system-i386` clamps low memory at about 3071 MiB and never
   presented such an entry in any run here. Stage 2 checks the RAM disk
   against the RAM size only, not against the map; the kernel gives back only
   what the map calls available when it releases the copy, but a reserved
   range between 2 and 34 MiB that stage 2 copies over has not been seen.
6. **How long the `ramdisk` step takes on the real CSM.** Under QEMU the copy
   is read in a second or two; a 2012 CSM reading a USB stick through int 13h
   may be several times slower. The 8 MiB build budget is a guess at what
   stays bearable.
7. **An external USB keyboard against the firmware's SMM PS/2 emulation.**
