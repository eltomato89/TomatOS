# The kernel skeleton of v0.8 (descriptors, clocks): its test program.
# On the disk only -- see USER_DISK_PROGS in the Makefile. Built against
# newlib for printf; it talks to the kernel through <tomatos/sys.h>.
USER_DISK_PROGS += fdtest
USER_FLAVOR_fdtest := newlib
