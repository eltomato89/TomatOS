# The small commands a person types at the prompt -- hello, ls, cat, rm, cp
# -- and fputest, built against newlib (see mk/newlib.mk and docs/libc.md).
#
# The five commands are listed in USER_PROGS in the Makefile, not here,
# because that list is also the boot image's module table, and
# tools/smoke-test.py reads it out of the Makefile to check what the kernel
# reports. fputest is listed in USER_DISK_PROGS there, from before there
# were fragments, and has none of its own. What lives here is the one thing
# particular to all six: their C library.
#
# The five commands print with newlib's iprintf() rather than printf(): the
# same conversions without %e, %f and %g, and without the floating point
# formatter's 22 KB, which would be half of each of them. They are boot
# modules, and the module area pays for every byte (user/hello/hello.c
# explains it where the code is). fputest is on the disk only and uses
# printf().
USER_FLAVOR_hello   := newlib
USER_FLAVOR_ls      := newlib
USER_FLAVOR_cat     := newlib
USER_FLAVOR_rm      := newlib
USER_FLAVOR_cp      := newlib
USER_FLAVOR_fputest := newlib
