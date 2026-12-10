#!/bin/sh
# TomatOS - how long the compact image of a FAT16 volume is
#
# Usage: tools/fat-extent.sh IMAGE
# Prints one number: the length, in 512-byte sectors, of the boot RAM disk
# that stage 2 builds from IMAGE at boot (boot/stage2.asm, s2_load_ramdisk):
#
#   sector 0 (the BPB)
#   + the FATs and the root directory
#   + the data area up to the last sector of the highest cluster in use
#
# The reserved sectors between the BPB and the first FAT are not part of it;
# on the boot image they are the boot chain, on $(DISK) there are none.
#
# The same arithmetic exists three times on purpose: in stage 2's assembly,
# here, and in tools/smoke-test.py. The build uses this one to cut the RAM
# disk for GRUB and QEMU's -initrd and to bound the boot image; the smoke test
# uses its own to check that the kernel reports what stage 2 really loaded.
# Two implementations agreeing is a test; one shared one would not be.
#
# POSIX sh, od and awk only -- the build needs no Python. od reads in the
# host's byte order; every machine this builds on (x86, arm64) is little
# endian, which is also the order FAT stores its fields in.

set -e

img=$1
[ -n "$img" ] && [ -r "$img" ] || { echo "usage: $0 IMAGE" >&2; exit 2; }

u8()  { od -An -tu1 -j "$1" -N 1 "$img" | tr -d ' \n'; }
u16() { od -An -tu2 -j "$1" -N 2 "$img" | tr -d ' \n'; }
u32() { od -An -tu4 -j "$1" -N 4 "$img" | tr -d ' \n'; }

bps=$(u16 11)
spc=$(u8 13)
rsvd=$(u16 14)
nfats=$(u8 16)
rootent=$(u16 17)
tot=$(u16 19)
fatsz=$(u16 22)
[ "$tot" -ne 0 ] || tot=$(u32 32)

if [ "$bps" -ne 512 ] || [ "$spc" -eq 0 ] || [ "$rsvd" -eq 0 ] ||
   [ "$fatsz" -eq 0 ] || [ "$nfats" -lt 1 ] || [ "$nfats" -gt 2 ]; then
	echo "$0: $img is not a FAT16 volume this boot chain can load" >&2
	exit 1
fi

rootsecs=$(( (rootent * 32 + 511) / 512 ))
first=$(( rsvd + nfats * fatsz + rootsecs ))
clusters=$(( (tot - first) / spc ))
entries=$(( clusters + 2 ))
[ $entries -le $(( fatsz * 256 )) ] || entries=$(( fatsz * 256 ))

# Highest FAT entry below "entries" that is not zero. Entries 0 and 1 are the
# media byte and the clean-shutdown flags, never zero, so "last" starts at 1
# at worst, which means "no cluster in use".
last=$(od -An -tu2 -v -j $(( rsvd * 512 )) -N $(( entries * 2 )) "$img" |
       awk '{ for (i = 1; i <= NF; i++) { if ($i != 0) last = n; n++ } }
            END { print last + 0 }')
[ "$last" -ge 2 ] || last=1

echo $(( 1 + nfats * fatsz + rootsecs + (last - 1) * spc ))
