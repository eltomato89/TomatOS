# The small commands a person types at the prompt -- hello, ls, cat, rm, cp
# -- built against newlib (see mk/newlib.mk and docs/libc.md).
#
# They are listed in USER_PROGS in the Makefile, not here, because that list
# is also the boot image's module table, and tools/smoke-test.py reads it
# out of the Makefile to check what the kernel reports. What lives here is
# the one thing particular to them: their C library.
#
# They print with newlib's iprintf() rather than printf(): the same
# conversions without %e, %f and %g, and without the floating point
# formatter's 22 KB, which would be half of each of them. They are boot
# modules, and the module area pays for every byte (user/hello/hello.c
# explains it where the code is).
USER_FLAVOR_hello   := newlib
USER_FLAVOR_ls      := newlib
USER_FLAVOR_cat     := newlib
USER_FLAVOR_rm      := newlib
USER_FLAVOR_cp      := newlib
