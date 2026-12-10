# The kernel shell's commands as programs (v0.9).
#
# Until v0.9 these were built into src/kernel/main.c and printed what they
# found themselves. They are ordinary programs in /BIN now, on newlib, and
# ask the kernel through kinfo(), kctl() and icmp_echo() (abi.h;
# src/kernel/syskinfo.c). docs/commands.md says what moved where and what
# was left behind.
USER_PROGS += ifconfig dhcp arp netstat ping nslookup
USER_PROGS += ps kill df mkdir rmdir mv uname
USER_PROGS += lspci lsusb mouse
USER_PROGS += gfx
USER_LIBS_gfx = $(LIBGFX_A)
