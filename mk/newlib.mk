# ============================================================================
#  newlib -- the C library every program is built against
#
#  Included by the Makefile right after the program lists. Every program in
#  USER_PROGS and USER_DISK_PROGS is compiled against newlib's headers and
#  linked with crt0, libtomatos.a and newlib; there is no other way to build
#  one. The compile flags (USER_CFLAGS) and the link line are in the
#  Makefile, with the rest of how a program is built; this file has what is
#  particular to the library: which release, how it gets built, and the
#  layer between it and the kernel. docs/libc.md is the user's guide.
#
#  third_party/newlib/TOMATOS.txt says which release this is, where it comes
#  from, why newlib, and why it is configured the way it is.
# ============================================================================

# The release, pinned by version AND by checksum. Raising it is a change to
# these two lines and to TOMATOS.txt; the SHA-256 is checked before anything
# in the tarball is unpacked, so a tampered or truncated download stops the
# build instead of becoming part of every program. It was verified against
# the SHA-512 list sourceware publishes next to the releases
# (https://sourceware.org/pub/newlib/sha512.sum).
NEWLIB_VERSION := 4.6.0.20260123
NEWLIB_SHA256  := 6ff27e3bf022666f43f7802255be680eeff722ac181b1725d21e2e8318604ee3

# A copy of the tarball already on disk, for a machine without network:
#     make NEWLIB_TARBALL=/path/to/newlib-4.6.0.20260123.tar.gz
# It is held to the same checksum as a download.
NEWLIB_TARBALL ?=

# Everything newlib's build makes lands under here, and nothing of newlib's
# source is in the repository: tools/build-newlib.sh downloads the release,
# checks it, and builds it into $(NEWLIB_DIR)/install. "make clean" removes
# it with the rest of build/, and the next build costs a download and about
# a minute.
NEWLIB_DIR     := $(BUILD_DIR)/newlib
NEWLIB_SYSROOT := $(NEWLIB_DIR)/install/i686-elf
NEWLIB_LIBS    := $(NEWLIB_SYSROOT)/lib/libc.a $(NEWLIB_SYSROOT)/lib/libm.a

# THE FILE MAKE WATCHES, and the reason it is this one rather than libc.a.
# tools/build-newlib.sh writes it last, after a successful install, and
# rewrites it only when it actually rebuilt -- it decides that from the
# content of the build (release, checksum, flags, compiler), not from
# timestamps, because a CI cache restores the install with old timestamps
# onto a checkout with new ones. So the rule below runs the script every
# time (FORCE), the script returns at once when there is nothing to do, and
# the file's timestamp moves exactly when newlib changed -- which is when
# every object compiled against its headers and every program linked with
# it has to be redone, and the only time.
NEWLIB_STAMP   := $(NEWLIB_DIR)/install/TOMATOS-KEY

$(NEWLIB_STAMP): FORCE
	@NEWLIB_VERSION='$(NEWLIB_VERSION)' NEWLIB_SHA256='$(NEWLIB_SHA256)' \
	 NEWLIB_DIR='$(NEWLIB_DIR)' NEWLIB_TARBALL='$(NEWLIB_TARBALL)' CC='$(CC)' \
	 sh tools/build-newlib.sh

.PHONY: FORCE newlib
FORCE:

# "make newlib" builds the library and nothing else.
newlib: $(NEWLIB_STAMP)

# Headers newlib's generic i686-elf target does not have and a POSIX
# program expects -- sockets, poll, termios, ioctl, uname, statvfs -- or has
# as a stub that says "not supported" (<sys/dirent.h>), or has with less in
# it than TomatOS provides (<time.h> without clock_gettime, <stdio.h>
# without getline; those two #include_next newlib's and add to it).
# Searched before newlib's own include directory (USER_CFLAGS in the
# Makefile).
USER_LIBC_INC_DIR := $(USER_DIR)/libc-include

# The program side of the system: the startup code every program begins
# with, and libtomatos.a, the system calls newlib calls (read, write,
# sbrk, ...) plus the POSIX functions newlib does not provide. An archive,
# so a program carries only what it calls.
NEWLIB_CRT0       := $(USER_OBJ_DIR)/lib/crt/crt0.o
LIBTOMATOS_SRCS   := $(sort $(wildcard $(USER_LIB_DIR)/tomatos/*.c))
LIBTOMATOS_OBJS   := $(patsubst $(USER_DIR)/%.c,$(USER_OBJ_DIR)/%.o,$(LIBTOMATOS_SRCS))
LIBTOMATOS_A      := $(USER_OBJ_DIR)/libtomatos.a

$(LIBTOMATOS_A): $(LIBTOMATOS_OBJS)
	@echo "  AR/U    $@"
	@rm -f $@
	@$(AR) rcs $@ $^

# --start-group because the three libraries call each other in both
# directions: newlib calls read() and sbrk() in libtomatos.a, libtomatos.a
# calls memcpy() and free() in newlib, and libm and libgcc are reached from
# both. A group is searched until nothing new is found, so the order inside
# it stops mattering.
NEWLIB_LINK_LIBS = --start-group $(LIBTOMATOS_A) $(NEWLIB_LIBS) $(LIBGCC) --end-group

# --- the test program -------------------------------------------------------
#
# nltest exercises the whole stack -- startup, printf with floating point,
# the heap, the time zone, atexit -- and tools/smoke_steps/libc.py runs it at
# the console prompt on every smoke test. A disk program: it is for testing,
# and the boot image's module area is for commands.
USER_DISK_PROGS += nltest
