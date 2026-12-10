# ============================================================================
#  newlib -- the C library of the "newlib" flavoured programs
#
#  Included by the Makefile right after the program lists. A program becomes
#  a newlib program with one line,
#
#      USER_FLAVOR_<name> := newlib
#
#  and is then compiled against newlib's headers instead of user/include and
#  linked with crt0, libtomatos.a and newlib instead of lib.o and the legacy
#  libc.a. Every program without that line stays "legacy" and is built
#  exactly as before. The flavour switch itself -- which flags, which link
#  line -- is in the Makefile, next to the user link rule; this file has
#  what is particular to newlib. docs/libc.md is the user's guide.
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
# Searched before newlib's own include directory.
USER_LIBC_INC_DIR := $(USER_DIR)/libc-include

# The program side of the system: the startup code every newlib program
# begins with, and libtomatos.a, the system calls newlib calls (read, write,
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

# How a newlib program is compiled. Lazy (=), because GCC_INC is defined
# further down the Makefile. The flags are the legacy programs' where the
# reason is the same -- see the comment over USER_CFLAGS -- and differ where
# a hosted C library changes the answer:
#
#   no -ffreestanding, no -fno-builtin
#       There is a C library now, a complete one, so the compiler may treat
#       printf, memcpy and strlen as what the standard says they are:
#       inline a short memcpy, turn printf("x\n") into puts("x"), fold
#       strlen("abc") to 3.
#   -std=gnu11
#       The legacy programs are gnu89 for the sake of 2011 sources; new
#       code and ported code is C11 at least.
#   -nostdinc, then the directories in the order GCC searches them:
#       -I abi                       The kernel's ABI, <tomatos/abi.h>, and
#                                    nothing else, so first costs nothing.
#       -isystem user/libc-include   TomatOS's additions to newlib's
#                                    headers: what the generic target lacks
#                                    (sockets, poll, termios ...) and a few
#                                    that stand in front of newlib's own and
#                                    #include_next it (time.h, stdio.h, and
#                                    sys/dirent.h, which replaces newlib's
#                                    "#error" stub).
#       -isystem <newlib>/include    The C library.
#       -isystem $(GCC_INC)          What only the compiler has: stddef.h,
#                                    stdarg.h, float.h, the intrinsics.
#       -idirafter user/include      The legacy program headers, LAST. They
#                                    include a string.h, stdlib.h, stdint.h,
#                                    ctype.h and limits.h of their own, which
#                                    must never stand in for newlib's -- and
#                                    searched last, they cannot, because
#                                    newlib or GCC has every one of those
#                                    names. What is found there is only what
#                                    nobody else has: <tomatos/sys.h>, the
#                                    kernel's calls for programs that want
#                                    them raw, and the legacy syscall.h that
#                                    libtomatos still needs for exit, brk,
#                                    getpid and getrandom. (-iquote would
#                                    hide the legacy copies too, but only
#                                    from <> includes, and <tomatos/sys.h>
#                                    is a <> include.)
#       No /usr/include: the host's glibc headers describe the host.
#   -U__linux__ ... -Uunix
#       The host GCC announces Linux, newlib's headers believe it and
#       change structure layouts. newlib itself is built with the same list
#       (tools/build-newlib.sh has the details); the two must agree.
#   -fno-stack-protector -U_FORTIFY_SOURCE -fcf-protection=none
#   -fno-stack-clash-protection
#       Ubuntu's defaults, off: the canary is read from %gs:0x14 and a
#       program here has no %gs, and the others want a run time or a CPU
#       feature TomatOS does not have. Arch's GCC has fewer of them on; the
#       flags make both produce the same code.
#   -ffunction-sections -fdata-sections, and --gc-sections at the link
#       One section per function and per object, and the linker drops what
#       nothing calls. newlib is built the same way; that is most of what
#       keeps a newlib hello world in the tens of kilobytes rather than the
#       hundreds.
NEWLIB_HOST_UNDEFS := -U__linux__ -U__linux -Ulinux -U__gnu_linux__ \
                      -U__unix__ -U__unix -Uunix

NEWLIB_USER_CFLAGS = \
	-m32 \
	-std=gnu11 \
	-msse2 -mfpmath=sse \
	-fno-pic -fno-pie \
	-fno-stack-protector -U_FORTIFY_SOURCE -fcf-protection=none \
	-fno-stack-clash-protection \
	-fno-asynchronous-unwind-tables \
	-ffunction-sections -fdata-sections \
	-O1 \
	-Wall \
	-nostdinc \
	-I $(ABI_DIR) \
	-isystem $(USER_LIBC_INC_DIR) \
	-isystem $(NEWLIB_SYSROOT)/include \
	-isystem $(GCC_INC) \
	-idirafter $(USER_INC_DIR) \
	$(NEWLIB_HOST_UNDEFS)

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
USER_FLAVOR_nltest := newlib
