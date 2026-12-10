# Files, directories and long names (v0.8): their test program.
# On the disk only -- see USER_DISK_PROGS in the Makefile. Built against
# newlib for printf; it talks to the kernel through <tomatos/sys.h>.
USER_DISK_PROGS += fstest
USER_FLAVOR_fstest := newlib
